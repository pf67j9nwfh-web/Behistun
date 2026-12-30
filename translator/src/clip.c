/* clip.c - the clipboard between the PowerPC apps and this Mac.

   The PowerPC apps share a guest clipboard served by the translated pboard agent. Each GUI app runs
   a guest thread of ours that watches whether the app is front:
     - becoming front: what this Mac's clipboard holds that no PowerPC app put there goes into the
       guest clipboard (import);
     - while front: a copy (the guest clipboard modified) goes out at once, as on Snow Leopard where
       one pasteboard server served everyone;
     - resigning front: what the guest clipboard holds that this Mac's does not goes out (export).
   Common flavors only (text, RTF, RTFD, HTML, images, PDF, URLs); UTF-16 text is byte-swapped on the
   way; Classic text ('TEXT', Mac Roman) goes out as UTF-8. /tmp/oah_clip.<uid> (_snow, _leopard, _classic) keeps the
   hash of the last synced content so that apps do not bounce it back and forth.

   A Cocoa app's sync runs on its main thread where it asks for its next event (the copying app's
   own code may answer a read); a Carbon app's on the sync thread, with promised flavors made by
   PasteboardResolvePromises on the main thread first (the app's promise keepers run there). Data
   a Cocoa app only promised (a lazy NSPasteboard provider) is left out.
       +0 bcl 20,31,.+4 ; +4 (H_CLIPTICK: one look, after 250 ms) ; +8 b +4
   PPCX_NO_CLIPSYNC=1 turns it off; PPCX_CLIPTRACE=1 logs. */
#include <sys/time.h>
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <libproc.h>
#include <ApplicationServices/ApplicationServices.h>
#include <objc/runtime.h>
#include <objc/message.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define H_CLIPTICK 0x2ff6u
#define MAXE 64

static int cliptr(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_CLIPTRACE") ? atoi(getenv("PPCX_CLIPTRACE")) : 0;
    if (t < 0) t = 0;
    return t;
}

static const char *g_flavors[] = {"public.utf8-plain-text", "public.utf16-plain-text",
    "public.utf16-external-plain-text", "public.rtf", "com.apple.flat-rtfd", "public.html", "public.tiff", "public.png",
    "public.jpeg", "com.adobe.pdf", "public.file-url", "public.url", "public.url-name", 0};

typedef struct {
    ga_t item;
    const char *flavor;
    unsigned char *data;
    ga_t len;
    int conv;
    unsigned char *l1;
    u32 l1len;
} ent_t;

static const char *known_flavor(const char *f) {
    int i;
    for (i = 0; g_flavors[i]; i++)
        if (!strcmp(g_flavors[i], f)) return g_flavors[i];
    return 0;
}

/* the same for any order of the flavors: CoreFoundation lists them in another one in a 64-bit program. Two programs of
   a subsystem then took each other's export for a new copy and put the old text on this Mac's clipboard for 10 s, over
   what was copied there meanwhile */
static unsigned long long hash(ent_t *e, int n) {
    unsigned long long all = 1469598103934665603ULL;
    int i;
    u32 k;
    const char *s;
    for (i = 0; i < n; i++) {
        unsigned long long h = 1469598103934665603ULL;
        for (s = e[i].flavor; *s; s++) {
            h ^= (unsigned char)*s;
            h *= 1099511628211ULL;
        }
        for (k = 0; k < e[i].len; k++) {
            h ^= e[i].data[k];
            h *= 1099511628211ULL;
        }
        h ^= e[i].item;
        h *= 1099511628211ULL;
        all += h;
    }
    return all;
}

static void entries_free(ent_t *e, int n) {
    int i;
    for (i = 0; i < n; i++) free(e[i].data);
}

static int is_u16(const char *f) {
    return !strcmp(f, "public.utf16-plain-text");
}

static void swap16(unsigned char *d, u32 len) {
    u32 k;
    unsigned char t;
    for (k = 0; k + 1 < len; k += 2) {
        t = d[k];
        d[k] = d[k + 1];
        d[k + 1] = t;
    }
}

static void clip_file_path(char *p, size_t sz, const char *what) {
    snprintf(p, sz, "/tmp/oah_clip%s.%d", what, (int)getuid());
}

/* (each subsystem has a guest clipboard of its own, so a note of its own: with one for all, what Classic had taken over
 * counted as known to the others, whose apps then pasted the copy before) */
static const char *clip_note(void) {
    return guest_tiger() ? "_classic" : guest_leopard() ? "_leopard" : "_snow";
}

static unsigned long long shared_hash(void) {
    char p[64];
    unsigned long long h = 0;
    FILE *f;
    clip_file_path(p, sizeof p, clip_note());
    if ((f = fopen(p, "r"))) {
        if (fscanf(f, "%llx", &h) != 1) h = 0;
        fclose(f);
    }
    return h;
}

static void set_shared(unsigned long long h) {
    char p[64], t[80];
    FILE *f;
    clip_file_path(p, sizeof p, clip_note());
    snprintf(t, sizeof t, "%s.%d", p, (int)getpid());
    if ((f = fopen(t, "w"))) {
        fprintf(f, "%016llx\n", h);
        fclose(f);
        rename(t, p);
    }
}

static void set_busy_marker(int on) {
    char p[64];
    FILE *f;
    clip_file_path(p, sizeof p, "_busy");
    if (!on) {
        unlink(p);
        return;
    }
    if ((f = fopen(p, "w"))) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }
}

static void wait_busy(void) {
    char p[64];
    struct stat st;
    int i;
    clip_file_path(p, sizeof p, "_busy");
    for (i = 0; i < 40 && !stat(p, &st) && time(0) - st.st_mtime < 5; i++) usleep(100000);
}

/* ---- the guest's Pasteboard Manager ---- */
enum {
    GP_CREATE,
    GP_SYNC,
    GP_COUNT,
    GP_ITEMID,
    GP_FLAVORS,
    GP_FFLAGS,
    GP_DATA,
    GP_CLEAR,
    GP_PUT,
    GP_ACOUNT,
    GP_AGET,
    GP_DLEN,
    GP_DPTR,
    GP_DNEW,
    GP_SNEW,
    GP_SGET,
    GP_REL,
    GP_N
};

static u32 g_pasteboard_fns[GP_N];
static ga_t g_pasteboard_ref;

static int guest_pasteboard_load(void) {
    static const char *nm[GP_N] = {"_PasteboardCreate", "_PasteboardSynchronize", "_PasteboardGetItemCount",
        "_PasteboardGetItemIdentifier", "_PasteboardCopyItemFlavors", "_PasteboardGetItemFlavorFlags",
        "_PasteboardCopyItemFlavorData", "_PasteboardClear", "_PasteboardPutItemFlavor", "_CFArrayGetCount",
        "_CFArrayGetValueAtIndex", "_CFDataGetLength", "_CFDataGetBytePtr", "_CFDataCreate",
        "_CFStringCreateWithCString", "_CFStringGetCString", "_CFRelease"};
    int i;
    for (i = 0; i < GP_N; i++)
        if (!g_pasteboard_fns[i] &&
            !(g_pasteboard_fns[i] = guest_sym(i < GP_ACOUNT ? "HIServices" : "CoreFoundation", nm[i])))
            return 0;
    return 1;
}

static ga_t pasteboard_call(cpu_t *c, int f, int n, ga_t a0, ga_t a1, ga_t a2, ga_t a3, u32 a4) {
    ga_t a[5] = {a0, a1, a2, a3, a4};
    return guest_call(c, g_pasteboard_fns[f], n, a);
}

static int g_cocoa = -1, g_skipped;
static volatile int g_resolve;

/* the app's pasteboards with promise keepers; kind: the object's first words as it was given, which a released one's
   memory does not keep (the app does not tell when it releases one) */
static struct {
    ga_t ref;
    u32 kind[2];
} g_keepers[16];

static int g_nkeep;

static void keeper_kind(ga_t ref, u32 *kind) {
    kind[0] = kind[1] = 0;
    if (mem_mapped(ref, 2 * WSZ)) {
        kind[0] = (u32)ldp(ref);
        kind[1] = (u32)ldp(ref + WSZ) & 0x0000ff00u;
    }
}

static void keepers_prune(void) {
    int i, n = 0;
    u32 kind[2];
    for (i = 0; i < g_nkeep; i++) {
        keeper_kind(g_keepers[i].ref, kind);
        if (kind[0] && !memcmp(kind, g_keepers[i].kind, sizeof kind)) g_keepers[n++] = g_keepers[i];
    }
    g_nkeep = n;
}

/* a Cocoa app: its bundle names an NSPrincipalClass (AppKit alone is no sign: Carbon apps load it for
   their Open and Save dialogs) */
static int cocoa_app(cpu_t *c) {
    (void)c;
    if (g_cocoa < 0) {
        char p[1100], *m;
        CFURLRef u;
        CFDataRef d = 0;
        CFPropertyListRef pl = 0;
        g_cocoa = 0;
        snprintf(p, sizeof p, "%s", g_exe_path);
        if ((m = strrstr(p, ".app/Contents/"))) {
            snprintf(m + 14, sizeof p - (size_t)(m + 14 - p), "Info.plist");
            if ((u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)p, (CFIndex)strlen(p), false))) {
                CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
                if (rs && CFReadStreamOpen(rs)) {
                    pl = CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0);
                    CFReadStreamClose(rs);
                }
                if (rs) CFRelease(rs);
                CFRelease(u);
            }
            if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID() && CFDictionaryGetValue(pl, CFSTR("NSPrincipalClass")))
                g_cocoa = 1;
            if (pl) CFRelease(pl);
        }
        (void)d;
        if (cliptr()) fprintf(stderr, "[clip] %s app\n", g_cocoa ? "Cocoa" : "Carbon");
    }
    return g_cocoa;
}

/* A Cocoa app's copy is mostly promises its NSPasteboard owner keeps (Keynote: 14 flavors declared, 3
   with data). Read in the copying process, CoreFoundation resolves a promise by calling the owner
   in place, and Keynote's owner, asking its own pasteboard for another flavor from there, got a
   null provider (a guest jump to 0, the main thread hung). Snow Leopard's own readers are other
   processes: CF then asks the owner through pboard, and the app's main thread answers from its run
   loop. So the sync thread reads a Cocoa app's clipboard as another process would: CF's owner test
   (getpid() against the item's owner) sees another pid while it reads (clip_fix_getpid). */
static __thread int t_fakepid;
/* promises answered "no data" (clip_fix_resolvelocal): a flavor read meanwhile is left out */
static volatile int g_nullcb;
void hook_skip(ga_t);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);

/* (only CoreFoundation's own calls: CarbonCore, reached from the same read through LaunchServices, compares
   getpid() with the pid its File Manager started in, took the other pid for a fork without exec and
   aborted - xACT died with its folder panel open) */
void clip_fix_getpid(cpu_t *c) {
    const char *guest_where(u32 a, char *buf, int n);
    char w[96];
    if (t_fakepid && !strncmp(guest_where(c->lr, w, sizeof w), "CoreFoundation", 14)) hook_skip(0x7ffffff0u);
}

static int gread1(cpu_t *c, ent_t *e, int onmain);
static void ring_log(int what, int a, int b);

/* __CFPasteboardResolvePromiseForItemLocal(pasteboard, slot): CF calls the promise callback kept in the
   slot (shared memory: ReservedBase + 0x2000 + the table's offset, 64 bytes a slot, the callback at
   0x38, little-endian) without testing it. Keynote's owner, answering a request for its RTFD, asks
   its own pasteboard for another of its flavors, whose slot has none here: the guest jumped to 0 and
   spun there. Such a call is answered "no data" instead. */
void clip_fix_resolvelocal(cpu_t *c) {
    static u32 rb;
    ga_t pb = ga_of(c->gpr[3]);
    u32 h, x, ent, cb;
    if (!rb && !(rb = guest_sym("CoreFoundation", "___CFPasteboardReservedBase"))) return;
    if (WSZ == 8 || !mem_mapped(pb + 0x20, 4) || !(h = ld32(pb + 0x20)) || !mem_mapped(h + 0x30, 4)) return;
    x = __builtin_bswap32(ld32(h + 0x30));
    if ((int)x <= 0 || !mem_mapped(rb, 4)) return;
    ent = ld32(rb) + 0x2000 + x + (c->gpr[4] << 6);
    if (!mem_mapped(ent + 0x38, 4)) return;
    cb = __builtin_bswap32(ld32(ent + 0x38));
    if (cliptr())
        fprintf(stderr, "[clip] promise resolved in place: pasteboard %08llx slot %llu callback %08x\n", (u64)pb,
            (u64)c->gpr[4], cb);
    if (getenv("PPCX_CLIPSLOTS")) {
        u32 k, j, b0 = ld32(rb) + 0x2000 + x;
        fprintf(stderr, "[clip]   table at %08x (offset %#x), header %08x:", b0, x, h);
        for (j = 0; j < 16; j++) fprintf(stderr, " %08x", __builtin_bswap32(ld32(h + 4 * j)));
        fprintf(stderr, "\n");
        for (k = 0; k < 6; k++) {
            fprintf(stderr, "[clip]   slot %u:", k);
            for (j = 0; j < 16; j++)
                fprintf(stderr, " %08x",
                    mem_mapped(b0 + k * 64 + 4 * j, 4) ? __builtin_bswap32(ld32(b0 + k * 64 + 4 * j)) : 0xdeadu);
            fprintf(stderr, "\n");
        }
    }
    if (!cb && !getenv("PPCX_CLIP_NULLCB")) {
        g_nullcb++;
        hook_skip(0);
    }
}

static int guest_read(cpu_t *c, ent_t *e, int onmain) {
    int n, fake = !onmain && cocoa_app(c) && !getenv("PPCX_CLIP_INPROC");
    t_fakepid = fake;
    n = gread1(c, e, onmain);
    t_fakepid = 0;
    return n;
}

/* What is on the guest's pasteboard, as entries (item, type, data) in e, 16 items at most; the number of entries.
   What the app itself has only promised is left out (g_skipped, g_resolve: the main thread asks for it). onmain:
   called on the guest's main thread. */
static int gread1(cpu_t *c, ent_t *e, int onmain) {
    u32 m = guest_scratch_mark(), bp = guest_scratch(8), sb = guest_scratch(256), cnt, i, n = 0;
    int cocoa = cocoa_app(c), own = (cocoa && !t_fakepid) || onmain;
    pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
    if (pasteboard_call(c, GP_COUNT, 2, g_pasteboard_ref, bp, 0, 0, 0)) {
        guest_scratch_release(m);
        return 0;
    }
    cnt = (u32)ldl(bp);
    ring_log(7, (int)cnt, onmain);
    if (cliptr()) fprintf(stderr, "[clip]   guest read: %u items%s\n", cnt, onmain ? " (main)" : "");
    if (cnt > 16) cnt = 16;
    for (i = 1; i <= cnt; i++) {
        ga_t id, arr;
        u32 fc, k;
        if (pasteboard_call(c, GP_ITEMID, 3, g_pasteboard_ref, i, bp, 0, 0)) continue;
        id = ldp(bp);
        if (pasteboard_call(c, GP_FLAVORS, 3, g_pasteboard_ref, id, bp, 0, 0) || !(arr = ldp(bp))) continue;
        fc = pasteboard_call(c, GP_ACOUNT, 1, arr, 0, 0, 0, 0);
        for (k = 0; k < fc && k < 64 && n < MAXE; k++) {
            ga_t fl = pasteboard_call(c, GP_AGET, 2, arr, k, 0, 0, 0);
            u32 flags = 0;
            ga_t d, len;
            char buf[256];
            const char *kn;
            int trad;
            if (!fl || !(pasteboard_call(c, GP_SGET, 4, fl, sb, 256, 0x08000100u, 0) & 0xff)) continue;
            mem_copyin(buf, sb, sizeof buf);
            buf[255] = 0;
            {
                u32 fe = pasteboard_call(c, GP_FFLAGS, 4, g_pasteboard_ref, id, fl, bp, 0);
                if (!fe) flags = ld32(bp);
                if (cliptr())
                    fprintf(stderr, "[clip]   guest item %u flavor %s flags %x (err %d)\n", i, buf, flags, (int)fe);
                /* (flags unknown: may be promised) */
                if (fe && own) {
                    g_skipped = 1;
                    continue;
                }
            }
            trad = !strcmp(buf, "com.apple.traditional-mac-plain-text");
            if (!(kn = known_flavor(buf)) && !trad) continue;
            if (flags & (1 | 8)) continue; /* sender-only, request-only */
            /* (QuickDraw translations of a PICT) */
            if (!cocoa && (flags & 0x100) &&
                (!strcmp(buf, "public.png") || !strcmp(buf, "public.tiff") || !strcmp(buf, "public.jpeg")))
                continue;
            if ((flags & 0x300) == 0x200) { /* promised: the keeper runs on the main thread */
                if (own) {
                    g_skipped = 1;
                    continue;
                }
                g_skipped = 1;
                g_resolve = 1;
                ring_log(6, (int)i, 0);
                continue;
            }
            {
                int nb = g_nullcb;
                if (pasteboard_call(c, GP_DATA, 4, g_pasteboard_ref, id, fl, bp, 0) || !(d = ldp(bp))) continue;
                if (g_nullcb != nb) { /* made without the data it is made from (empty) */
                    if (cliptr())
                        fprintf(stderr, "[clip]   guest item %u %s: its owner could not make it, left out\n", i, buf);
                    pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0);
                    continue;
                }
            }
            len = pasteboard_call(c, GP_DLEN, 1, d, 0, 0, 0, 0);
            /* (an empty flavor would hide the others in a paste) */
            if (!len) {
                pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0);
                continue;
            }
            if (len < 64u << 20 && (e[n].data = malloc(len + 1))) {
                ga_t src = pasteboard_call(c, GP_DPTR, 1, d, 0, 0, 0, 0);
                if (len) mem_copyin(e[n].data, src, len);
                e[n].len = len;
                e[n].item = i;
                e[n].flavor = kn;
                e[n].conv = 0;
                e[n].l1 = 0;
                e[n].l1len = 0;
                if (trad) { /* Classic text: Mac Roman, CR line ends -> UTF-8 */
                    CFStringRef s = CFStringCreateWithBytes(0, e[n].data, len, kCFStringEncodingMacRoman, false);
                    CFIndex ul = 0, L = s ? CFStringGetLength(s) : 0;
                    unsigned char *u, *l1 = 0;
                    u32 l1n = 0, hi = 0, q2;
                    for (q2 = 0; q2 < len; q2++)
                        if (e[n].data[q2] >= 0x80) {
                            hi = 1;
                            break;
                        }
                    if (hi && (l1 = malloc((size_t)len * 2 + 1))) {
                        for (q2 = 0; q2 < len; q2++) {
                            unsigned char ch = e[n].data[q2] == '\r' ? '\n' : e[n].data[q2];
                            if (ch < 0x80)
                                l1[l1n++] = ch;
                            else {
                                l1[l1n++] = (unsigned char)(0xc0 | (ch >> 6));
                                l1[l1n++] = (unsigned char)(0x80 | (ch & 0x3f));
                            }
                        }
                    }
                    free(e[n].data);
                    e[n].data = 0;
                    if (s && (u = malloc((size_t)L * 4 + 1))) {
                        CFIndex q;
                        CFStringGetBytes(s, CFRangeMake(0, L), kCFStringEncodingUTF8, '?', false, u, L * 4, &ul);
                        for (q = 0; q < ul; q++)
                            if (u[q] == '\r') u[q] = '\n';
                        e[n].data = u;
                        e[n].len = (ga_t)ul;
                        e[n].flavor = g_flavors[0];
                        e[n].conv = 1;
                        e[n].l1 = l1;
                        e[n].l1len = l1n;
                        l1 = 0;
                    }
                    free(l1);
                    if (s) CFRelease(s);
                }
                if (e[n].data && !trad && is_u16(e[n].flavor)) swap16(e[n].data, e[n].len);
                if (e[n].data) n++;
            }
            pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0);
        }
        pasteboard_call(c, GP_REL, 1, arr, 0, 0, 0, 0);
    }
    /* converted Classic text only where no real Unicode text came */
    {
        u32 a, b, k2 = 0;
        for (a = 0; a < n; a++) {
            if (!e[a].conv || !e[a].l1) continue;
            for (b = 0; b < n; b++)
                if (!e[b].conv && e[b].item == e[a].item && !strcmp(e[b].flavor, "public.utf8-plain-text") &&
                    e[b].len == e[a].l1len && !memcmp(e[b].data, e[a].l1, e[b].len)) {
                    /* Broken Latin-1 translation of MacRoman (prebuilt tbeshim with TextEncoding variant bits): drop
                     * mangled Unicode flavors */
                    u32 q;
                    for (q = 0; q < n; q++)
                        if (!e[q].conv && e[q].item == e[a].item && strstr(e[q].flavor, "plain-text")) {
                            free(e[q].data);
                            e[q].data = 0;
                        }
                    break;
                }
        }
        for (a = 0; a < n; a++) {
            int drop = !e[a].data;
            free(e[a].l1);
            e[a].l1 = 0;
            if (!drop && e[a].conv)
                for (b = 0; b < n; b++)
                    if (b != a && e[b].data && !e[b].conv && e[b].item == e[a].item &&
                        strstr(e[b].flavor, "plain-text"))
                        drop = 1;
            if (drop) {
                free(e[a].data);
                continue;
            }
            e[k2++] = e[a];
        }
        n = k2;
    }
    guest_scratch_release(m);
    return (int)n;
}

static void gwrite(cpu_t *c, ent_t *e, int n) {
    int i;
    pasteboard_call(c, GP_CLEAR, 1, g_pasteboard_ref, 0, 0, 0, 0);
    pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
    for (i = 0; i < n; i++) {
        /* (not the scratch space: it holds 256 KB, and a larger picture was left out) */
        u32 m = guest_scratch_mark();
        ga_t b = mem_alloc(0, e[i].len + 1, MEM_ANYWHERE), fl, d;
        u32 err;
        if (!b) continue;
        mem_copyout(b, e[i].data, e[i].len);
        if (is_u16(e[i].flavor)) swap16(GPTR(b), e[i].len);
        fl = pasteboard_call(c, GP_SNEW, 3, 0, guest_strdup(e[i].flavor), 0x08000100u, 0, 0);
        d = pasteboard_call(c, GP_DNEW, 3, 0, b, gint(e[i].len), 0, 0);
        err = fl && d ? pasteboard_call(c, GP_PUT, 5, g_pasteboard_ref, e[i].item, fl, d, 0) : 1;
        if (cliptr())
            fprintf(stderr, "[clip]   guest put item %llu %s (%llu bytes) -> %d\n", (u64)(e[i].item), e[i].flavor,
                (u64)(e[i].len), (int)err);
        if (fl) pasteboard_call(c, GP_REL, 1, fl, 0, 0, 0, 0);
        if (d) pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0);
        mem_free(b, e[i].len + 1);
        guest_scratch_release(m);
    }
}

/* ---- this Mac's Pasteboard Manager ---- */
static PasteboardRef g_host_pasteboard;

/* What is on this Mac's pasteboard, as entries in e; the number of entries. */
static int native_read(ent_t *e) {
    ItemCount cnt = 0, i;
    int n = 0;
    PasteboardSynchronize(g_host_pasteboard);
    if (PasteboardGetItemCount(g_host_pasteboard, &cnt)) return 0;
    if (cnt > 16) cnt = 16;
    for (i = 1; i <= cnt; i++) {
        PasteboardItemID id;
        CFArrayRef arr;
        CFIndex k, fc;
        if (PasteboardGetItemIdentifier(g_host_pasteboard, i, &id) ||
            PasteboardCopyItemFlavors(g_host_pasteboard, id, &arr) || !arr)
            continue;
        fc = CFArrayGetCount(arr);
        for (k = 0; k < fc && n < MAXE; k++) {
            CFStringRef fl = CFArrayGetValueAtIndex(arr, k);
            char buf[256];
            const char *kn;
            PasteboardFlavorFlags flags = 0;
            CFDataRef d = 0;
            if (!CFStringGetCString(fl, buf, sizeof buf, kCFStringEncodingUTF8) || !(kn = known_flavor(buf))) continue;
            if (!PasteboardGetItemFlavorFlags(g_host_pasteboard, id, fl, &flags) && (flags & (1 | 8 | 0x100))) continue;
            if (PasteboardCopyItemFlavorData(g_host_pasteboard, id, fl, &d) || !d) continue;
            if (CFDataGetLength(d) < (64 << 20) && (e[n].data = malloc((size_t)CFDataGetLength(d) + 1))) {
                e[n].len = (ga_t)CFDataGetLength(d);
                memcpy(e[n].data, CFDataGetBytePtr(d), e[n].len);
                e[n].item = ga_of(i);
                e[n].flavor = kn;
                e[n].conv = 0;
                n++;
            }
            CFRelease(d);
        }
        CFRelease(arr);
    }
    return n;
}

static void nwrite(ent_t *e, int n) {
    int i;
    PasteboardClear(g_host_pasteboard);
    PasteboardSynchronize(g_host_pasteboard);
    for (i = 0; i < n; i++) {
        CFStringRef fl = CFStringCreateWithCString(0, e[i].flavor, kCFStringEncodingUTF8);
        CFDataRef d = CFDataCreate(0, e[i].data, e[i].len);
        OSStatus err = PasteboardPutItemFlavor(g_host_pasteboard, (PasteboardItemID)(uintptr_t)e[i].item, fl, d, 0);
        if (cliptr())
            fprintf(stderr, "[clip]   native put item %llu %s (%llu bytes) -> %d\n", (u64)(e[i].item), e[i].flavor,
                (u64)(e[i].len), (int)err);
        CFRelease(fl);
        CFRelease(d);
    }
}

/* Mac OS 9's programs take a picture only as a PICT, and nothing makes one any more: version 2, one DirectBitsRect with
 * PackBits rows (red, green, blue) */
unsigned char *pict_make(const unsigned char *data, u32 len, ga_t *outlen) {
    static const unsigned char head[] = {
        0x00, 0x11, 0x02, 0xff, 0x0c, 0x00, 0xff, 0xfe, 0, 0, 0, 0x48, 0, 0, 0, 0x48, 0, 0};
    CFDataRef d = CFDataCreate(0, data, len);
    CGImageSourceRef src = d ? CGImageSourceCreateWithData(d, 0) : 0;
    CGImageRef im = src ? CGImageSourceCreateImageAtIndex(src, 0, 0) : 0;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef cx;
    unsigned char *px = 0, *out = 0, *p, *row = 0;
    size_t w, h, x, y, k;
#define P16(v) (*p++ = (unsigned char)((v) >> 8), *p++ = (unsigned char)(v))
#define P32(v) (P16((v) >> 16), P16(v))
#define PRECT (P16(0), P16(0), P16(h), P16(w))
    if (im) {
        w = CGImageGetWidth(im);
        h = CGImageGetHeight(im);
        /* (a PICT's rows have at most 16 KB) */
        while (w > 4000 || h > 4000 || w * h > 4 << 20) {
            w = w * 7 / 8;
            h = h * 7 / 8;
        }
        if (!w) w = 1;
        if (!h) h = 1;
        if ((px = malloc(w * h * 4)) && (row = malloc(w * 3)) && (out = malloc(256 + h * (w * 3 + w * 3 / 64 + 8))) &&
            (cx = CGBitmapContextCreate(px, w, h, 8, w * 4, cs, kCGImageAlphaNoneSkipLast))) {
            CGContextSetRGBFillColor(cx, 1, 1, 1, 1);
            CGContextFillRect(cx, CGRectMake(0, 0, w, h));
            CGContextDrawImage(cx, CGRectMake(0, 0, w, h), im);
            CGContextRelease(cx);
            p = out;
            P16(0);
            PRECT;
            memcpy(p, head, sizeof head);
            p += sizeof head;
            PRECT;
            P32(0);
            /* the clip region */
            P16(1);
            P16(10);
            PRECT;
            P16(0x9a);
            P32(0xff);
            P16(w * 4 | 0x8000);
            PRECT;
            P16(0);
            P16(4);
            P32(0);
            P32(0x480000);
            P32(0x480000);
            P16(16);
            P16(32);
            P16(3);
            P16(8);
            P32(0);
            P32(0);
            P32(0);
            PRECT;
            PRECT;
            P16(0);
            for (y = 0; y < h; y++) {
                unsigned char *n = p;
                size_t len3 = w * 3, i = 0;
                for (x = 0; x < w; x++)
                    for (k = 0; k < 3; k++) row[x + k * w] = px[(y * w + x) * 4 + k];
                p += w * 4 > 250 ? 2 : 1;
                while (i < len3) { /* PackBits: runs from three equal bytes on */
                    size_t e = i + 1;
                    while (e < len3 && e - i < 128 && row[e] == row[i]) e++;
                    if (e - i >= 3) {
                        *p++ = (unsigned char)(257 - (e - i));
                        *p++ = row[i];
                        i = e;
                        continue;
                    }
                    for (e = i;
                        e < len3 && e - i < 128 && !(e + 2 < len3 && row[e] == row[e + 1] && row[e] == row[e + 2]);
                        e++);
                    *p++ = (unsigned char)(e - i - 1);
                    memcpy(p, row + i, e - i);
                    p += e - i;
                    i = e;
                }
                k = (size_t)(p - n) - (w * 4 > 250 ? 2 : 1);
                if (w * 4 > 250) *n++ = (unsigned char)(k >> 8);
                *n = (unsigned char)k;
            }
            if ((p - out) & 1) *p++ = 0;
            P16(0xff);
            *outlen = (u32)(p - out);
            out[0] = (unsigned char)(*outlen >> 8);
            out[1] = (unsigned char)*outlen;
        } else {
            free(out);
            out = 0;
        }
        CGImageRelease(im);
    }
#undef P16
#undef P32
#undef PRECT
    free(px);
    free(row);
    CGColorSpaceRelease(cs);
    if (src) CFRelease(src);
    if (d) CFRelease(d);
    return out;
}

static int guest_filled(cpu_t *c) {
    /* (no PasteboardSynchronize: it would take the "modified" the export waits for) */
    u32 m = guest_scratch_mark(), bp = guest_scratch(8);
    int r;
    r = !pasteboard_call(c, GP_COUNT, 2, g_pasteboard_ref, bp, 0, 0, 0) && ldp(bp);
    guest_scratch_release(m);
    return r;
}

/* This Mac's clipboard changed: its contents go to the guest's pasteboard, unless they are what is there already. */
static void do_import(cpu_t *c, int onmain) {
    ent_t ne[MAXE], ge[MAXE];
    int nn, gn;
    unsigned long long nh, gh;
    wait_busy();
    if (!(nn = native_read(ne))) return;
    nh = hash(ne, nn);
    /* (the note outlives pboard: a new login, with nothing in the guest's yet) */
    if (nh == shared_hash() && guest_filled(c)) {
        entries_free(ne, nn);
        return;
    }
    gn = guest_read(c, ge, onmain);
    gh = hash(ge, gn);
    entries_free(ge, gn);
    if (gh != nh && g_blue && nn < MAXE) {
        static const char *pic[] = {"public.png", "public.tiff", "public.jpeg", "com.adobe.pdf"};
        int t, i, have = nn;
        for (t = 0; t < 4 && nn == have; t++)
            for (i = 0; i < have && nn == have; i++)
                if (!strcmp(ne[i].flavor, pic[t]) && (ne[nn].data = pict_make(ne[i].data, ne[i].len, &ne[nn].len))) {
                    ne[nn].item = ne[i].item;
                    ne[nn].flavor = "com.apple.pict";
                    ne[nn].conv = 0;
                    nn++;
                }
    }
    if (gh != nh) {
        if (cliptr()) fprintf(stderr, "[clip] import: %d flavors from this Mac\n", nn);
        gwrite(c, ne, nn);
    }
    set_shared(nh);
    entries_free(ne, nn);
}

/* a ring of what the sync thread decided (timing-neutral: no output until SIGUSR2, prof.c) */
static struct {
    double t;
    int what, a, b;
} g_ring[1024];

static volatile unsigned g_ringn;
static double now_seconds(void);

static void ring_log(int what, int a, int b) {
    unsigned k = __sync_fetch_and_add(&g_ringn, 1) % 1024;
    g_ring[k].t = now_seconds();
    g_ring[k].what = what;
    g_ring[k].a = a;
    g_ring[k].b = b;
}

/* (cgs_win.h: events passed to the guest) */
void clip_ring_note(int what, int a, int b) {
    ring_log(what, a, b);
}

void clip_ring_dump(FILE *o) {
    unsigned n = g_ringn, k, i = n > 1024 ? n - 1024 : 0;
    static const char *w[] = {"?", "look sync", "export read", "export skip settling", "run r", "front", "resolve",
        "guest items", "resolved on main", "guest (de)activation", "guest key down", "guest event taken"};
    for (k = i; k < n; k++)
        fprintf(o, "[clipring] %.3f %s %d %d\n", g_ring[k % 1024].t,
            w[g_ring[k % 1024].what < 12 ? g_ring[k % 1024].what : 0], g_ring[k % 1024].a, g_ring[k % 1024].b);
}

/* PPCX_CLIPRING=file: the ring at exit (timing-neutral until then) */
void ring_atexit(void) {
    FILE *o = fopen(getenv("PPCX_CLIPRING"), "a");
    if (o) {
        fprintf(o, "---- pid %d\n", (int)getpid());
        clip_ring_dump(o);
        fclose(o);
    }
}

static void do_export(cpu_t *c, int onmain) {
    ent_t ge[MAXE];
    int gn;
    unsigned long long gh;
    set_busy_marker(1);
    gn = guest_read(c, ge, onmain);
    gh = hash(ge, gn);
    ring_log(2, gn, gh != shared_hash());
    if (gn && gh != shared_hash()) {
        if (cliptr()) fprintf(stderr, "[clip] export: %d flavors to this Mac\n", gn);
        nwrite(ge, gn);
        set_shared(gh);
    }
    entries_free(ge, gn);
    set_busy_marker(0);
}

/* A copy isn't read at once: a Cocoa app (Keynote) declares its flavors and makes most of them on a
   later pass of its run loop; read in between, a flavor still being made resolved to a null provider
   (a guest jump to 0). The export waits until the guest pasteboard has stayed unchanged for a second. */
static double g_changed_at;

static double now_seconds(void) {
    struct timeval tv;
    gettimeofday(&tv, 0);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static int g_settle;
/* this Mac's clipboard has changed, and that isn't in the guest's yet */
static volatile int want_import;
static volatile double g_readt; /* when Mac OS 9 last read the guest clipboard (clip_guard) */

static void sync_run(cpu_t *c, int r, int onmain) { /* r: 1 export, 2 import, 4 look for a change */
    if (r & 4) {
        u32 sy = pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
        {
            static u32 lastsy = 0xffffffffu;
            if (sy != lastsy || g_settle) ring_log(1, (int)sy, g_settle);
            lastsy = sy;
        }
        if (cliptr() == 1 || (cliptr() > 1 && sy)) fprintf(stderr, "[clip] look: guest sync %#x\n", sy);
        if (sy & 1) {
            g_changed_at = now_seconds();
            g_settle = 1;
        } else if (g_settle && now_seconds() - g_changed_at >= 1.0) {
            g_settle = 0;
            r |= 1;
        }
        /* (8: in the background: no import) */
        else if (!g_settle && !(r & 8) && (PasteboardSynchronize(g_host_pasteboard) & kPasteboardModified))
            r |= 2;
    }
    /* (switched away right after a copy: the late exports take it) */
    if ((r & 1) && g_settle && now_seconds() - g_changed_at < 1.0) {
        if (cliptr()) fprintf(stderr, "[clip] export: the copy is still settling\n");
        ring_log(3, 0, 0);
        r &= ~1;
    } else if (r & 1)
        g_settle = 0;
    /* not under Mac OS 9's hands */
    if ((r & 2) && now_seconds() - g_readt < 1.0) {
        want_import = 1;
        r &= ~2;
    }
    if (r & 3) ring_log(4, r, onmain);
    if (r & 1) do_export(c, onmain);
    if ((r & 2) && !getenv("PPCX_CLIP_NOIMPORT")) do_import(c, onmain);
}

/* ---- the threads ---- */
static pthread_mutex_t g_sync_lock = PTHREAD_MUTEX_INITIALIZER;
/* g_state: 0 not started, 1 starting, 2 running, 3 off */
static volatile int g_sync_requested, g_state;
static u32 g_stub;
static __thread int g_syncing; /* this thread is the sync thread, with the lock */

/* the main thread, where it asks for its next event (cgs_win.h ev_next_guest) */
void clip_service(cpu_t *c) {
    static u32 frp;
    if (g_state != 2 || !pthread_main_np()) return;
    /* Carbon: the app's promise keepers make the promised data here */
    if (g_resolve && g_nkeep) {
        int k;
        g_resolve = 0;
        if (!frp) frp = guest_sym("HIServices", "_PasteboardResolvePromises");
        if (frp && !pthread_mutex_trylock(&g_sync_lock)) {
            keepers_prune();
            for (k = 0; k < g_nkeep; k++) {
                ga_t a[1] = {g_keepers[k].ref};
                u32 r = guest_call(c, frp, 1, a);
                ring_log(8, k, (int)r);
            }
            pthread_mutex_unlock(&g_sync_lock);
            g_sync_requested |= 1;
        }
    }
    if (!g_sync_requested || !cocoa_app(c) || pthread_mutex_trylock(&g_sync_lock)) return;
    {
        int r = g_sync_requested;
        g_sync_requested = 0;
        if (cliptr() > 0) fprintf(stderr, "[clip] main thread: %d\n", r);
        sync_run(c, r, 1);
    }
    pthread_mutex_unlock(&g_sync_lock);
}

/* Mac OS 9 (the shim, tbeshim.c) uses the guest clipboard on its own threads. Emptied by an import in the middle of a
   read, it gave the text of the copy before, or Tiger's CFPasteboard aborted and Classic was gone. op 1: a read begins,
   with this Mac's latest copy in place; 2: a call begins; 3: it has ended. */
void clip_guard(cpu_t *c, int op) {
    static __thread int depth;
    static __thread int held;
    int k;
    if (g_state != 2 || !g_host_pasteboard) return; /* (depth stays 0: the state doesn't go back) */
    if (op == 3) {
        if (depth && !--depth && held) {
            held = 0;
            pthread_mutex_unlock(&g_sync_lock);
        }
        return;
    }
    if (g_syncing) return; /* a promise that is kept for our own export */
    /* (an export may wait for Mac OS 9 meanwhile) */
    if (!depth++)
        for (k = 0; k < 300 && !(held = !pthread_mutex_trylock(&g_sync_lock)); k++) usleep(10000);
    if (op == 1 && held && ((PasteboardSynchronize(g_host_pasteboard) & kPasteboardModified) || want_import)) {
        want_import = 0;
        do_import(c, 0);
    }
    g_readt = now_seconds();
}

void cgs_ev_wake(void);

static void sync_request(cpu_t *c, int r) {
    /* (on the main thread, as before) */
    if (cocoa_app(c) && getenv("PPCX_CLIP_COCOAMAIN")) {
        g_sync_requested |= r;
        cgs_ev_wake();
        return;
    }
    pthread_mutex_lock(&g_sync_lock);
    r |= g_sync_requested;
    g_sync_requested = 0;
    g_syncing = 1;
    sync_run(c, r, 0);
    g_syncing = 0;
    pthread_mutex_unlock(&g_sync_lock);
    if (g_resolve) cgs_ev_wake();
}

/* H_CLIPTICK, the loop of the clipboard's guest thread: a few times a second, sees whether this Mac's clipboard or
   the guest's changed and copies it to the other. n: the host call's number; -1 for any other. */
int clip_hostcall(cpu_t *c, u32 n) {
    static int was, late, tick, ready, lost, slept;
    static ProcessSerialNumber self;
    ProcessSerialNumber f;
    Boolean now = 0;
    if (n != H_CLIPTICK) return -1;
    /* Classic in the background: a copy is noticed at once (Command-C and a quick switch) */
    if (g_blue && g_state == 2 && ready && !was) {
        int k;
        for (k = 0; k < 5 && !want_import; k++) {
            usleep(50000);
            want_import = (PasteboardSynchronize(g_host_pasteboard) & kPasteboardModified) != 0;
        }
    } else
        usleep(250000);
    if (!ready) {
        u32 m = guest_scratch_mark(), bp = guest_scratch(8);
        ga_t name;
        ready = 1;
        if (!guest_pasteboard_load() || PasteboardCreate(kPasteboardClipboard, &g_host_pasteboard) ||
            !g_host_pasteboard || GetCurrentProcess(&self)) {
            g_state = 3;
        } else {
            name = pasteboard_call(c, GP_SNEW, 3, 0,
                guest_strdup(getenv("PPCX_CLIPNAME") ? getenv("PPCX_CLIPNAME") : "com.apple.pasteboard.clipboard"),
                0x08000100u, 0, 0);
            if (!name || pasteboard_call(c, GP_CREATE, 2, name, bp, 0, 0, 0) || !(g_pasteboard_ref = ldp(bp)))
                g_state = 3;
        }
        guest_scratch_release(m);
        if (cliptr())
            fprintf(stderr, "[clip] sync thread %s (guest ref %08llx)\n", g_state == 3 ? "could not start" : "running",
                (u64)g_pasteboard_ref);
    }
    if (g_state == 3) {
        usleep(5000000);
        return 0;
    }
    if (GetFrontProcess(&f) || SameProcess(&f, &self, &now)) return 0;
    if (g_blue && now != was) lost = was;
    /* displays asleep (or locked): loginwindow is in front, and afterwards macOS brings back the last program with a
     * Dock icon, which Classic isn't */
    if (g_blue && !now && (was || lost)) {
        char nm[64] = "";
        pid_t pid = 0;
        if (!GetProcessPID(&f, &pid)) proc_name(pid, nm, sizeof nm);
        if (!strcmp(nm, "loginwindow"))
            slept = 1;
        else {
            if (slept) SetFrontProcess(&self);
            lost = slept = 0;
        }
    }
    if (cliptr() && now != was) fprintf(stderr, "[clip] %s\n", now ? "front" : "not front");
    if (now != was) ring_log(5, now, 0);
    if (!now && want_import) {
        want_import = 0;
        sync_request(c, 2);
    } else if (now && !was) {
        late = 0;
        usleep(300000);
        wait_busy();
        want_import = 0;
        sync_request(c, 2);
        tick = 0;
    } else if (now && want_import) {
        want_import = 0;
        sync_request(c, 2);
    } else if (now && !(++tick % 2))
        sync_request(c, 4);
    /* (Mac OS 9 fills the clipboard just after the switch: an export in the middle of that read nothing, and took the
     * "modified" with it) */
    else if (!now && was) {
        sync_request(c, g_blue ? 4 : 1);
        late = getenv("PPCX_CLIP_LATE") ? atoi(getenv("PPCX_CLIP_LATE")) : 40;
    }
    /* (Classic apps convert their scrap after the switch; Photoshop
       CS2's promised text, with 4 processors, came after the 3 s this was) */
    else if (!now && late > 0 && !g_blue) {
        if (!(--late % 2)) sync_request(c, 1);
        if (!late && getenv("PPCX_CLIPRING")) ring_atexit();
    }
    /* Mac OS 9 reads the clipboard the moment it comes to the front: have it there already (a copy just before that:
       clip_guard) */
    else if (!now && g_blue)
        sync_request(c, 4);
    /* (a copy made in the background goes out too) */
    else if (!now && !(++tick % 4) && !getenv("PPCX_CLIP_NOBGLOOK"))
        sync_request(c, 4 | 8);
    was = now;
    return 0;
}

/* PasteboardSetPromiseKeeper(ref, keeper, context): the app's pasteboards with promises */
void clip_fix_setkeeper(cpu_t *c) {
    ga_t ref = ga_of(c->gpr[3]);
    int k;
    keepers_prune();
    for (k = 0; k < g_nkeep; k++)
        if (g_keepers[k].ref == ref) return;
    if (g_nkeep == 16) memmove(g_keepers, g_keepers + 1, 15 * sizeof *g_keepers), g_nkeep--; /* (the oldest goes) */
    g_keepers[g_nkeep].ref = ref;
    keeper_kind(ref, g_keepers[g_nkeep++].kind);
}

int clip_on(void) {
    return !getenv("PPCX_NO_CLIPSYNC");
}

/* once the app has a menu bar (main thread) */
void clip_start(cpu_t *c) {
    u32 pc;
    ga_t a[4];
    if (g_state || !clip_on()) return;
    g_state = 3;
    if (getenv("PPCX_CLIPRING")) {
        static int once;
        void ring_atexit(void);
        if (!once++) atexit(ring_atexit);
    }
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) || !(g_stub = (u32)mem_alloc(0, 0x1000, MEM_LOW)))
        return;
    st32(g_stub, 0x429f0005u);
    st32(g_stub + 4, 0x04000000u | H_CLIPTICK);
    st32(g_stub + 8, 0x4bfffffcu);
    a[0] = g_stub + 0x100;
    a[1] = 0;
    a[2] = g_stub;
    a[3] = 0;
    g_state = 2;
    if (guest_call(c, pc, 4, a)) g_state = 3;
    if (cliptr()) fprintf(stderr, "[clip] sync thread %s\n", g_state == 2 ? "started" : "not started");
}

/* ---- a command line program ----
   It has no menu bar and is never in front, so no sync thread runs: it saw only what PowerPC apps had copied, and its
   own copy stayed with them. This Mac's clipboard is taken over when it first asks for the general pasteboard (the
   Pasteboard Manager's and NSPasteboard's are both CFPasteboard's), and what it copied goes out when it exits.
   ponytail: one look at the start; one that runs for long and looks again needs a check in CFPasteboardSynchronize */
static int g_cli_state;
static unsigned long long g_cli_hash;
static ga_t g_cli_name;

static int cli_read(cpu_t *c, unsigned long long *h) {
    ent_t e[MAXE];
    int n = guest_read(c, e, pthread_main_np());
    *h = hash(e, n);
    entries_free(e, n);
    return n;
}

int clip_cli_on(void) {
    return clip_on() && !getenv("OAH_AGENT") && !strstr(g_exe_path, ".app/Contents/");
}

int clip_pbcreate_on(void) {
    return !getenv("OAH_AGENT");
}

static __thread ga_t g_pbc_alloc, g_pbc_name;
static __thread int g_pbc_again;

void clip_fix_cfpbcreate(cpu_t *c) {
    g_cli_name = !clip_cli_on() || g_cli_state || g_state ? 0 : ga_of(c->gpr[4]);
    if (!g_pbc_again) {
        g_pbc_alloc = ga_of(c->gpr[3]);
        g_pbc_name = ga_of(c->gpr[4]);
    }
}

/* pboard is started by the first program that wants it, and CoreFoundation gives up if the shared memory isn't set up
   yet (as it was native code, that took no time): the first copy or paste after login failed. Asked again, for 3 s at
   most */
static void pbcreate_again(cpu_t *c) {
    static volatile int gave_up;
    static u32 f;
    int k;
    ga_t a[2] = {g_pbc_alloc, g_pbc_name}, r = 0, cli = g_cli_name;
    if (g_pbc_again || gave_up || (!f && !(f = guest_sym("CoreFoundation", "_CFPasteboardCreate")))) return;
    g_pbc_again = 1;
    for (k = 0; k < 30 && !r; k++) {
        usleep(100000);
        r = guest_call(c, f, 2, a);
    }
    g_pbc_again = 0;
    if (!r) gave_up = 1;
    if (cliptr()) fprintf(stderr, "[clip] CFPasteboardCreate again: %08llx after %d\n", (u64)r, k);
    c->gpr[3] = r;
    g_cli_name = cli;
}

/* After CFPasteboardCreate: the pasteboard server that this one works with is noted, and asked again if it wasn't
   ready yet. */
void clip_fixret_cfpbcreate(cpu_t *c, ga_t a0) {
    CFStringRef s;
    char b[96] = "";
    reg_t r3;
    u32 m, bp;
    ga_t name;
    (void)a0;
    if (g_pbc_again) return;
    if (!c->gpr[3]) pbcreate_again(c);
    r3 = c->gpr[3];
    name = g_cli_name;
    g_cli_name = 0;
    if (!name || !r3 || g_cli_state || g_state) return;
    if ((s = guest_cfstring_native(c, name))) {
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(s);
    }
    if (strcmp(b, "Apple CFPasteboard general")) return;
    g_cli_state = 1; /* (the calls below come here again) */
    m = guest_scratch_mark();
    bp = guest_scratch(8);
    if (guest_pasteboard_load() && !PasteboardCreate(kPasteboardClipboard, &g_host_pasteboard) && g_host_pasteboard &&
        (name = pasteboard_call(c, GP_SNEW, 3, 0, guest_strdup("com.apple.pasteboard.clipboard"), 0x08000100u, 0, 0)) &&
        !pasteboard_call(c, GP_CREATE, 2, name, bp, 0, 0, 0) && (g_pasteboard_ref = ldp(bp))) {
        g_cli_state = 2;
        do_import(c, pthread_main_np());
        cli_read(c, &g_cli_hash);
    }
    guest_scratch_release(m);
    if (cliptr()) fprintf(stderr, "[clip] a command line program: %s\n", g_cli_state == 2 ? "synced" : "no clipboard");
    c->gpr[3] = r3;
}

void clip_cli_exit(cpu_t *c) {
    unsigned long long h;
    reg_t r3 = c->gpr[3];
    if (g_cli_state != 2 || g_state) return;
    g_cli_state = 1;
    pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
    if (cli_read(c, &h) && h != g_cli_hash) do_export(c, pthread_main_np());
    c->gpr[3] = r3;
}

/* ---- a lazy Cocoa owner's text (liboah oah_gtrace.h: eager text) ----
   A Cocoa app that copies through a lazy pasteboard owner (declareTypes:owner:, the data made when
   asked) leaves promises only. Its plain text is asked for at once, inside the app's own copy, on
   its main thread, as a paste in the app would: it becomes real data, exported like any other.
   Inside a menu action (Copy) the owner is asked when the action returns: Pages and Keynote declare
   first and record what they copied after. PPCX_NO_EAGERTEXT=1 disables. */
static ga_t g_et_pb, g_et_types, g_et_owner, g_pend_pb, g_pend_owner, g_pend_str;
static int g_actdepth, g_pend_at;

int clip_want_eagertext(void) {
    return clip_on() && !getenv("PPCX_NO_EAGERTEXT");
}

static ga_t objc_sel(cpu_t *c, const char *n) {
    static u32 f;
    u32 m = guest_scratch_mark();
    ga_t a[1], r;
    if (!f && !(f = guest_sym("libobjc.A.dylib", "_sel_registerName"))) return 0;
    a[0] = guest_strdup(n);
    r = guest_call(c, f, 1, a);
    guest_scratch_release(m);
    return r;
}

static void et_ask(cpu_t *c, ga_t owner, ga_t pb, ga_t str) {
    static u32 msg;
    ga_t a[4];
    if (!msg && !(msg = guest_sym("libobjc.A.dylib", "_objc_msgSend"))) return;
    a[0] = owner;
    a[1] = objc_sel(c, "pasteboard:provideDataForType:");
    a[2] = pb;
    a[3] = str;
    if (cliptr()) fprintf(stderr, "[clip] asking the lazy owner %08llx for its text\n", (u64)owner);
    guest_call(c, msg, 4, a);
}

void clip_fix_declare(cpu_t *c) {
    if (cliptr())
        fprintf(stderr, "[clip] declareTypes on %s thread (owner %08llx)\n", pthread_main_np() ? "the main" : "another",
            (u64)c->gpr[6]);
    if (pthread_main_np()) {
        g_et_pb = ga_of(c->gpr[3]);
        g_et_types = ga_of(c->gpr[5]);
        g_et_owner = ga_of(c->gpr[6]);
    }
}

/* After -[NSPasteboard declareTypes:owner:] on the main thread: an owner that promises its text is asked for it at
   once, for the copy to this Mac. */
void clip_fixret_declare(cpu_t *c, ga_t a0) {
    static u32 fcnt, fget, msg;
    ga_t pb = g_et_pb, types = g_et_types, owner = g_et_owner;
    u32 n, i;
    ga_t str = 0, a[3];
    reg_t r3 = c->gpr[3];
    (void)a0;
    g_et_pb = g_et_types = g_et_owner = 0;
    if (!pb || !types || !owner || !pthread_main_np()) return;
    if (!fcnt) {
        fcnt = guest_sym("CoreFoundation", "_CFArrayGetCount");
        fget = guest_sym("CoreFoundation", "_CFArrayGetValueAtIndex");
        msg = guest_sym("libobjc.A.dylib", "_objc_msgSend");
    }
    if (!fcnt || !fget || !msg) return;
    { /* only the general pasteboard (the clipboard): an app's own pasteboards keep their promises */
        ga_t nm;
        CFStringRef ns;
        char b[96] = "";
        a[0] = pb;
        a[1] = objc_sel(c, "name");
        nm = guest_call(c, msg, 2, a);
        if (nm && (ns = guest_cfstring_native(c, nm))) {
            CFStringGetCString(ns, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(ns);
        }
        if (strcmp(b, "Apple CFPasteboard general")) {
            c->gpr[3] = r3;
            return;
        }
    }
    a[0] = types;
    n = guest_call(c, fcnt, 1, a);
    for (i = 0; i < n && i < 64 && !str; i++) {
        ga_t t;
        CFStringRef s;
        char b[64] = "";
        a[0] = types;
        a[1] = i;
        t = guest_call(c, fget, 2, a);
        if (t && (s = guest_cfstring_native(c, t))) {
            CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(s);
        }
        if (cliptr() > 0) fprintf(stderr, "[clip]   declared %s\n", b);
        if (!strcmp(b, "NSStringPboardType") || !strcmp(b, "public.utf8-plain-text")) str = t;
    }
    if (!str) return;
    a[0] = owner;
    a[1] = objc_sel(c, "respondsToSelector:");
    a[2] = objc_sel(c, "pasteboard:provideDataForType:");
    if (!(guest_call(c, msg, 3, a) & 0xff)) {
        if (cliptr()) fprintf(stderr, "[clip] the owner makes no data on request\n");
        return;
    }
    if (g_actdepth > 0) {
        g_pend_pb = pb;
        g_pend_owner = owner;
        g_pend_str = str;
        g_pend_at = g_actdepth;
    } else
        et_ask(c, owner, pb, str);
    if (cliptr())
        fprintf(stderr, "[clip] lazy owner %08llx: its text %s\n", (u64)owner,
            g_actdepth > 0 ? "when the action returns" : "asked now");
    c->gpr[3] = r3;
}

/* -[NSApplication sendAction:to:from:] (menus, key equivalents, buttons): the depth on the main thread */
void clip_fix_sendaction(cpu_t *c) {
    (void)c;
    if (pthread_main_np()) g_actdepth++;
}

void clip_fixret_sendaction(cpu_t *c, ga_t a0) {
    reg_t r3 = c->gpr[3];
    (void)a0;
    if (!pthread_main_np()) return;
    if (g_actdepth > 0) g_actdepth--;
    if (g_pend_owner && g_actdepth < g_pend_at) {
        ga_t o = g_pend_owner, pb = g_pend_pb, st = g_pend_str;
        g_pend_owner = 0;
        et_ask(c, o, pb, st);
        c->gpr[3] = r3;
    }
}

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

/* ---- the Services menu ----
   10.6's AppKit lists services with CFServiceControllerCopyServicesEntries(ForLocalizations), which asks pbs over
   "com.apple.pbs.fetch_services" (unknown here: the menu was empty), and performs one with
   CFServiceControllerPerformService(identifier, provider, message, pasteboard name, user data, timeouts,
   activate, ..., CFStringRef *error), sending a message to the provider's port. Both are answered from this Mac:
     - the entries are this Mac's own (CoreFoundation still has CFServiceControllerCopyServicesEntries), those with
       a port, a message and a menu title, without the spelling servers and the data blobs;
     - performing one: the guest pasteboard's data goes to a pasteboard of this Mac's (common flavors, as the
       clipboard sync), NSPerformService runs the service by its menu title, and what the service wrote back goes
       into the guest pasteboard for AppKit to read.
   PPCX_NO_SERVICES=1 turns this off; PPCX_SVCLOG=1 logs. */
static int svclog(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SVCLOG") != 0;
    return t;
}

int svcm_on(void) {
    return !getenv("PPCX_NO_SERVICES");
}

int svcm_leopard_on(void) {
    return guest_leopard() && svcm_on();
}

static CFArrayRef g_svc; /* the entries handed out (this Mac's, filtered) */

static CFStringRef dict_string(CFDictionaryRef d, CFStringRef k) {
    CFTypeRef v = d ? CFDictionaryGetValue(d, k) : 0;
    return v && CFGetTypeID(v) == CFStringGetTypeID() ? (CFStringRef)v : 0;
}

static CFStringRef svc_title(CFDictionaryRef d) {
    CFTypeRef mi = CFDictionaryGetValue(d, CFSTR("NSMenuItem"));
    return mi && CFGetTypeID(mi) == CFDictionaryGetTypeID() ? dict_string((CFDictionaryRef)mi, CFSTR("default")) : 0;
}

/* "Search With %WebSearchProvider@" with this Mac's web search provider (NSPreferredWebServices, as the menus here
   show it), or 0 for any other title */
static CFStringRef svc_websearch(CFStringRef t) {
    CFRange r = CFStringFind(t, CFSTR("%WebSearchProvider@"), 0);
    CFStringRef name = 0;
    CFMutableStringRef m;
    CFPropertyListRef p;
    if (!r.length) return 0;
    p = CFPreferencesCopyAppValue(CFSTR("NSPreferredWebServices"), kCFPreferencesAnyApplication);
    if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
        CFTypeRef w = CFDictionaryGetValue((CFDictionaryRef)p, CFSTR("NSWebServicesProviderWebSearch"));
        if (w && CFGetTypeID(w) == CFDictionaryGetTypeID())
            name = dict_string((CFDictionaryRef)w, CFSTR("NSDefaultDisplayName"));
    }
    m = CFStringCreateMutableCopy(0, 0, t);
    CFStringReplace(m, r, name && CFStringGetLength(name) ? name : CFSTR("Google"));
    if (p) CFRelease(p);
    return m;
}

/* This Mac's entries of the Services menu, with the keys 10.6 knows. Kept for 30 seconds. */
static CFArrayRef svc_entries(void) {
    static double at;
    double t = now_seconds();
    if (g_svc && t - at < 30) return g_svc;
    {
        CFArrayRef (*f)(void) = (CFArrayRef (*)(void))dlsym(RTLD_DEFAULT, "CFServiceControllerCopyServicesEntries");
        CFArrayRef a = f ? f() : 0;
        CFMutableArrayRef out;
        CFIndex i, n = a ? CFArrayGetCount(a) : 0;
        static const CFStringRef keep[] = {CFSTR("NSMenuItem"), CFSTR("NSMessage"), CFSTR("NSPortName"),
            CFSTR("NSSendTypes"), CFSTR("NSReturnTypes"), CFSTR("NSKeyEquivalent"), CFSTR("NSRequiredContext"),
            CFSTR("NSUserData"), CFSTR("NSTimeout"), CFSTR("NSBundleIdentifier"), CFSTR("NSBundlePath"),
            CFSTR("NSSendFileTypes")};
        if (!a) return g_svc;
        out = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        for (i = 0; i < n; i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(a, i);
            CFMutableDictionaryRef e;
            size_t k;
            if (CFGetTypeID(d) != CFDictionaryGetTypeID() || CFDictionaryGetValue(d, CFSTR("NSSpellChecker")) ||
                !dict_string(d, CFSTR("NSPortName")) || !dict_string(d, CFSTR("NSMessage")) || !svc_title(d) ||
                !CFStringGetLength(svc_title(d)))
                continue;
            /* titles this Mac fills in itself ("Search With %WebSearchProvider@") or leaves as a key
               (SEARCH_WITH_SPOTLIGHT): no title to show */
            /* "Search With %WebSearchProvider@": this Mac's search provider */
            {
                CFStringRef ws = svc_websearch(svc_title(d));
                if (ws) {
                    CFMutableDictionaryRef mi = CFDictionaryCreateMutable(
                        0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                    e = CFDictionaryCreateMutable(
                        0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                    for (k = 0; k < sizeof keep / sizeof keep[0]; k++) {
                        CFTypeRef v = CFDictionaryGetValue(d, keep[k]);
                        if (v) CFDictionarySetValue(e, keep[k], v);
                    }
                    CFDictionarySetValue(mi, CFSTR("default"), ws);
                    CFDictionarySetValue(e, CFSTR("NSMenuItem"), mi);
                    CFDictionarySetValue(e, CFSTR("PPCXServiceTitle"), svc_title(d));
                    CFArrayAppendValue(out, e);
                    CFRelease(e);
                    CFRelease(mi);
                    CFRelease(ws);
                    continue;
                }
            }
            if (CFStringFind(svc_title(d), CFSTR("%"), 0).length ||
                !CFStringFindCharacterFromSet(svc_title(d), CFCharacterSetGetPredefined(kCFCharacterSetLowercaseLetter),
                    CFRangeMake(0, CFStringGetLength(svc_title(d))), 0, NULL))
                continue;
            e = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            for (k = 0; k < sizeof keep / sizeof keep[0]; k++) {
                CFTypeRef v = CFDictionaryGetValue(d, keep[k]);
                if (v) CFDictionarySetValue(e, keep[k], v);
            }
            CFArrayAppendValue(out, e);
            CFRelease(e);
        }
        CFRelease(a);
        if (g_svc) CFRelease(g_svc);
        g_svc = out;
        at = t;
        if (svclog())
            fprintf(stderr, "[svc] %ld services from this Mac (of %ld)\n", (long)CFArrayGetCount(out), (long)n);
    }
    return g_svc;
}

/* CFServiceControllerCopyServicesEntriesForLocalizations(locs, flag) -> CFArrayRef (copied) */
void svcm_fix_entries(cpu_t *c) {
    CFArrayRef a = svc_entries();
    hook_skip(a ? guest_cf_from_native(c, a) : 0);
}

/* the subsystem's own spelling server, as an entry: 10.5's list, kept by its pasteboard server, is often empty */
static CFArrayRef svc_spell(void) {
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    char p[1100];
    CFMutableArrayRef out = 0;
    CFURLRef u;
    CFBundleRef b;
    CFArrayRef v;
    CFStringRef path;
    CFIndex i;
    snprintf(p, sizeof p, "%s/System/Library/Services/AppleSpell.service", root);
    if (!(u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)p, (CFIndex)strlen(p), true))) return 0;
    if ((b = CFBundleCreate(0, u)) && (v = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("NSServices"))) &&
        CFGetTypeID(v) == CFArrayGetTypeID()) {
        out = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        path = CFStringCreateWithFileSystemRepresentation(0, p);
        for (i = 0; i < CFArrayGetCount(v); i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(v, i);
            CFMutableDictionaryRef e;
            if (CFGetTypeID(d) != CFDictionaryGetTypeID() || !CFDictionaryGetValue(d, CFSTR("NSSpellChecker")))
                continue;
            e = CFDictionaryCreateMutableCopy(0, 0, d);
            CFDictionarySetValue(e, CFSTR("NSBundlePath"), path);
            /* (its maker, where AppKit reads it) */
            CFDictionarySetValue(e, CFSTR("NSMessage"), CFDictionaryGetValue(d, CFSTR("NSSpellChecker")));
            if (CFBundleGetIdentifier(b))
                CFDictionarySetValue(e, CFSTR("NSBundleIdentifier"), CFBundleGetIdentifier(b));
            CFArrayAppendValue(out, e);
            CFRelease(e);
        }
        CFRelease(path);
    }
    if (b) CFRelease(b);
    CFRelease(u);
    return out;
}

/* 10.5: CFServiceControllerCopyServicesEntries() has returned its own disc's entries. NSSpellChecker finds the spelling
   servers there too, so those stay; the others make way for this Mac's (svcm_fix_perform can only perform those). */
void svcm_ret_entries(cpu_t *c, ga_t a0) {
    static const char *const cf = "CoreFoundation";
    (void)a0;
    CFArrayRef a = svc_entries();
    ga_t own = ga_of(c->gpr[3]), g = a ? guest_cf_from_native(c, a) : 0, x[3], out, key;
    u32 i, n, spell = 0;
    if (!g) return;
    key = guest_cf_from_native(c, CFSTR("NSSpellChecker"));
    x[0] = 0;
    x[1] = 0;
    x[2] = g;
    out = guest_call(c, guest_sym(cf, "_CFArrayCreateMutableCopy"), 3, x);
    x[0] = own;
    n = own && out ? guest_call(c, guest_sym(cf, "_CFArrayGetCount"), 1, x) : 0;
    for (i = 0; i < n; i++) {
        x[0] = own;
        x[1] = gint(i);
        ga_t d = guest_call(c, guest_sym(cf, "_CFArrayGetValueAtIndex"), 2, x);
        x[0] = d;
        x[1] = key;
        if (guest_call(c, guest_sym(cf, "_CFDictionaryContainsKey"), 2, x) & 0xff) {
            x[0] = out;
            x[1] = d;
            guest_call(c, guest_sym(cf, "_CFArrayAppendValue"), 2, x);
            spell = 1;
        }
    }
    if (!spell && out && (a = svc_spell())) {
        ga_t sp = guest_cf_from_native(c, a);
        CFIndex k, m = CFArrayGetCount(a);
        CFRelease(a);
        for (k = 0; sp && k < m; k++) {
            x[0] = sp;
            x[1] = gint(k);
            x[1] = guest_call(c, guest_sym(cf, "_CFArrayGetValueAtIndex"), 2, x);
            x[0] = out;
            guest_call(c, guest_sym(cf, "_CFArrayAppendValue"), 2, x);
        }
        x[0] = sp;
        if (sp) guest_call(c, guest_sym(cf, "_CFRelease"), 1, x);
    }
    x[0] = g;
    guest_call(c, guest_sym(cf, "_CFRelease"), 1, x);
    x[0] = key;
    guest_call(c, guest_sym(cf, "_CFRelease"), 1, x);
    if (own && out) {
        x[0] = own;
        guest_call(c, guest_sym(cf, "_CFRelease"), 1, x);
    }
    if (out) c->gpr[3] = out;
}

static int cfeq(CFStringRef a, CFStringRef b) {
    return a && b && CFStringCompare(a, b, 0) == kCFCompareEqualTo;
}

/* NSPerformService in the guest, for a service of this Mac's list: performed here, with the guest's pasteboard
   taken there and the result brought back. The answer is NO for any other. */
void svcm_fix_perform(cpu_t *c) {
    ga_t errp = ldp(c->gpr[1] + 6 * WSZ + 11 * WSZ);
    u32 m = guest_scratch_mark(), bp;
    ga_t gref = 0, saved;
    CFStringRef sid = c->gpr[3] ? guest_cfstring_native(c, ga_of(c->gpr[3])) : 0,
                prov = c->gpr[4] ? guest_cfstring_native(c, ga_of(c->gpr[4])) : 0,
                msg = c->gpr[5] ? guest_cfstring_native(c, ga_of(c->gpr[5])) : 0,
                pbn = c->gpr[6] ? guest_cfstring_native(c, ga_of(c->gpr[6])) : 0;
    CFArrayRef a = svc_entries();
    CFStringRef title = 0, alt = 0;
    CFIndex i;
    int ok = 0, n = 0, nn = 0;
    ent_t e[MAXE], ne[MAXE];
    PasteboardRef h = 0, savedn = g_host_pasteboard;
    CFStringRef hname = 0;
    for (i = 0; a && i < CFArrayGetCount(a) && !title; i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(a, i);
        CFStringRef port = dict_string(d, CFSTR("NSPortName"));
        if (cfeq(dict_string(d, CFSTR("NSMessage")), msg) &&
            (cfeq(port, prov) || cfeq(port, sid) || cfeq(dict_string(d, CFSTR("NSBundleIdentifier")), sid)))
            title = svc_title(d), alt = dict_string(d, CFSTR("PPCXServiceTitle"));
    }
    if (svclog()) {
        char b1[128] = "", b2[128] = "", b3[128] = "", b4[256] = "", t[256] = "";
        if (sid) CFStringGetCString(sid, b1, sizeof b1, kCFStringEncodingUTF8);
        if (prov) CFStringGetCString(prov, b2, sizeof b2, kCFStringEncodingUTF8);
        if (msg) CFStringGetCString(msg, b3, sizeof b3, kCFStringEncodingUTF8);
        if (pbn) CFStringGetCString(pbn, b4, sizeof b4, kCFStringEncodingUTF8);
        if (title) CFStringGetCString(title, t, sizeof t, kCFStringEncodingUTF8);
        fprintf(
            stderr, "[svc] perform id '%s' provider '%s' message '%s' pasteboard '%s' -> '%s'\n", b1, b2, b3, b4, t);
    }
    if (!title || !pbn || !guest_pasteboard_load()) goto done;
    bp = guest_scratch(8);
    if (pasteboard_call(c, GP_CREATE, 2, ga_of(c->gpr[6]), bp, 0, 0, 0) || !(gref = ldp(bp))) goto done;
    pthread_mutex_lock(&g_sync_lock);
    saved = g_pasteboard_ref;
    g_pasteboard_ref = gref;
    n = gread1(c, e, 1);
    g_pasteboard_ref = saved;
    if (PasteboardCreate(kPasteboardUniqueName, &h) || !h) {
        pthread_mutex_unlock(&g_sync_lock);
        goto done;
    }
    g_host_pasteboard = h;
    nwrite(e, n);
    g_host_pasteboard = savedn;
    pthread_mutex_unlock(&g_sync_lock);
    PasteboardCopyName(h, &hname);
    {
        void *pool = objc_autoreleasePoolPush();
        BOOL (*perform)(id, id) = (BOOL (*)(id, id))dlsym(RTLD_DEFAULT, "NSPerformService");
        Class pbc = objc_getClass("NSPasteboard");
        id pb = pbc && hname
                    ? ((id (*)(id, SEL, id))objc_msgSend)((id)pbc, sel_registerName("pasteboardWithName:"), (id)hname)
                    : 0;
        ok = perform && pb ? perform((id)title, pb) : 0;
        if (!ok && alt && perform && pb) ok = perform((id)alt, pb); /* (the title as this Mac lists it, unfilled) */
        objc_autoreleasePoolPop(pool);
    }
    pthread_mutex_lock(&g_sync_lock);
    g_host_pasteboard = h;
    nn = native_read(ne);
    g_host_pasteboard = savedn;
    if (svclog())
        fprintf(stderr, "[svc] sent %d flavors, performed %d, %d flavors back%s\n", n, ok, nn,
            nn && hash(ne, nn) == hash(e, n) ? " (unchanged)" : "");
    if (ok && nn && hash(ne, nn) != hash(e, n)) {
        saved = g_pasteboard_ref;
        g_pasteboard_ref = gref;
        gwrite(c, ne, nn);
        g_pasteboard_ref = saved;
    }
    pthread_mutex_unlock(&g_sync_lock);
    entries_free(ne, nn);
done:
    entries_free(e, n);
    if (gref) pasteboard_call(c, GP_REL, 1, gref, 0, 0, 0, 0);
    if (h) CFRelease(h);
    if (hname) CFRelease(hname);
    if (sid) CFRelease(sid);
    if (prov) CFRelease(prov);
    if (msg) CFRelease(msg);
    if (pbn) CFRelease(pbn);
    guest_scratch_release(m);
    if (errp) stp(errp, 0);
    hook_skip(ok ? 1 : 0);
}
