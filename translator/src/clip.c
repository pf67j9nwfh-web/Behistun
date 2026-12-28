/* clip.c - the clipboard between the PowerPC apps and this Mac (ppcx's port of liboah's oah_clip.h).

   The PowerPC apps share a guest clipboard served by the translated pboard agent. Each GUI app runs
   a guest thread of ours that watches whether the app is front:
     - becoming front: what this Mac's clipboard holds that no PowerPC app put there goes into the
       guest clipboard (import);
     - while front: a copy (the guest clipboard modified) goes out at once, as on Snow Leopard where
       one pasteboard server served everyone;
     - resigning front: what the guest clipboard holds that this Mac's does not goes out (export).
   Common flavors only (text, RTF, RTFD, HTML, images, PDF, URLs); UTF-16 text is byte-swapped on the
   way; Classic text ('TEXT', Mac Roman) goes out as UTF-8. /tmp/oah_clip.<uid> keeps the hash of the
   last synced content so that apps do not bounce it back and forth.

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
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define H_CLIPTICK 0x2ff6u
#define MAXE 64
static int cliptr(void) { static int t = -1; if (t < 0) t = getenv("PPCX_CLIPTRACE") ? atoi(getenv("PPCX_CLIPTRACE")) : 0; if (t < 0) t = 0; return t; }
static const char *g_flavors[] = {
    "public.utf8-plain-text", "public.utf16-plain-text", "public.utf16-external-plain-text",
    "public.rtf", "com.apple.flat-rtfd", "public.html", "public.tiff", "public.png", "public.jpeg",
    "com.adobe.pdf", "public.file-url", "public.url", "public.url-name", 0 };
typedef struct { u32 item; const char *flavor; unsigned char *data; u32 len; int conv; unsigned char *l1; u32 l1len; } ent_t;
static const char *known_flavor(const char *f) { int i; for (i = 0; g_flavors[i]; i++) if (!strcmp(g_flavors[i], f)) return g_flavors[i]; return 0; }
static unsigned long long hash(ent_t *e, int n) {
    unsigned long long h = 1469598103934665603ULL; int i; u32 k; const char *s;
    for (i = 0; i < n; i++) {
        for (s = e[i].flavor; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
        for (k = 0; k < e[i].len; k++) { h ^= e[i].data[k]; h *= 1099511628211ULL; }
        h ^= e[i].item; h *= 1099511628211ULL;
    }
    return h;
}
static void entries_free(ent_t *e, int n) { int i; for (i = 0; i < n; i++) free(e[i].data); }
static int is_u16(const char *f) { return !strcmp(f, "public.utf16-plain-text"); }
static void swap16(unsigned char *d, u32 len) { u32 k; unsigned char t; for (k = 0; k + 1 < len; k += 2) { t = d[k]; d[k] = d[k + 1]; d[k + 1] = t; } }
static void clip_file_path(char *p, size_t sz, const char *what) { snprintf(p, sz, "/tmp/oah_clip%s.%d", what, (int)getuid()); }
static unsigned long long shared_hash(void) { char p[64]; unsigned long long h = 0; FILE *f; clip_file_path(p, sizeof p, ""); if ((f = fopen(p, "r"))) { if (fscanf(f, "%llx", &h) != 1) h = 0; fclose(f); } return h; }
static void set_shared(unsigned long long h) {
    char p[64], t[80]; FILE *f;
    clip_file_path(p, sizeof p, ""); snprintf(t, sizeof t, "%s.%d", p, (int)getpid());
    if ((f = fopen(t, "w"))) { fprintf(f, "%016llx\n", h); fclose(f); rename(t, p); }
}
static void set_busy_marker(int on) { char p[64]; FILE *f; clip_file_path(p, sizeof p, "_busy"); if (!on) { unlink(p); return; } if ((f = fopen(p, "w"))) { fprintf(f, "%d\n", (int)getpid()); fclose(f); } }
static void wait_busy(void) { char p[64]; struct stat st; int i; clip_file_path(p, sizeof p, "_busy"); for (i = 0; i < 40 && !stat(p, &st) && time(0) - st.st_mtime < 5; i++) usleep(100000); }

/* ---- the guest's Pasteboard Manager ---- */
enum { GP_CREATE, GP_SYNC, GP_COUNT, GP_ITEMID, GP_FLAVORS, GP_FFLAGS, GP_DATA, GP_CLEAR, GP_PUT,
       GP_ACOUNT, GP_AGET, GP_DLEN, GP_DPTR, GP_DNEW, GP_SNEW, GP_SGET, GP_REL, GP_N };
static u32 g_pasteboard_fns[GP_N], g_pasteboard_ref;
static int guest_pasteboard_load(void) {
    static const char *nm[GP_N] = { "_PasteboardCreate", "_PasteboardSynchronize", "_PasteboardGetItemCount",
        "_PasteboardGetItemIdentifier", "_PasteboardCopyItemFlavors", "_PasteboardGetItemFlavorFlags",
        "_PasteboardCopyItemFlavorData", "_PasteboardClear", "_PasteboardPutItemFlavor",
        "_CFArrayGetCount", "_CFArrayGetValueAtIndex", "_CFDataGetLength", "_CFDataGetBytePtr", "_CFDataCreate",
        "_CFStringCreateWithCString", "_CFStringGetCString", "_CFRelease" };
    int i;
    for (i = 0; i < GP_N; i++) if (!g_pasteboard_fns[i] && !(g_pasteboard_fns[i] = guest_sym(i < GP_ACOUNT ? "HIServices" : "CoreFoundation", nm[i]))) return 0;
    return 1;
}
static u32 pasteboard_call(cpu_t *c, int f, int n, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4) { u32 a[5] = { a0, a1, a2, a3, a4 }; return guest_call(c, g_pasteboard_fns[f], n, a); }
static int g_cocoa = -1, g_skipped;
static volatile int g_resolve;
static u32 g_keepers[16]; static int g_nkeep;
/* a Cocoa app: its bundle names an NSPrincipalClass (AppKit alone is no sign: Carbon apps load it for
   their Open and Save dialogs) */
static int cocoa_app(cpu_t *c) {
    (void)c;
    if (g_cocoa < 0) {
        char p[1100], *m; CFURLRef u; CFDataRef d = 0; CFPropertyListRef pl = 0;
        g_cocoa = 0;
        snprintf(p, sizeof p, "%s", g_exe_path);
        if ((m = strrstr(p, ".app/Contents/"))) {
            snprintf(m + 14, sizeof p - (size_t)(m + 14 - p), "Info.plist");
            if ((u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)p, (CFIndex)strlen(p), false))) {
                CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
                if (rs && CFReadStreamOpen(rs)) { pl = CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0); CFReadStreamClose(rs); }
                if (rs) CFRelease(rs);
                CFRelease(u);
            }
            if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID() && CFDictionaryGetValue(pl, CFSTR("NSPrincipalClass"))) g_cocoa = 1;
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
static volatile int g_nullcb;   /* promises answered "no data" (clip_fix_resolvelocal): a flavor read meanwhile is left out */
void hook_skip(u32);
CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
/* (only CoreFoundation's own calls: CarbonCore, reached from the same read through LaunchServices, compares
   getpid() with the pid its File Manager started in, took the other pid for a fork without exec and
   aborted - xACT died with its folder panel open) */
void clip_fix_getpid(cpu_t *c) {
    const char *guest_where(u32 a, char *buf, int n); char w[96];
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
    u32 pb = c->gpr[3], h, x, ent, cb;
    if (!rb && !(rb = guest_sym("CoreFoundation", "___CFPasteboardReservedBase"))) return;
    if (!mem_mapped(pb + 0x20, 4) || !(h = ld32(pb + 0x20)) || !mem_mapped(h + 0x30, 4)) return;
    x = __builtin_bswap32(ld32(h + 0x30));
    if ((int)x <= 0 || !mem_mapped(rb, 4)) return;
    ent = ld32(rb) + 0x2000 + x + (c->gpr[4] << 6);
    if (!mem_mapped(ent + 0x38, 4)) return;
    cb = __builtin_bswap32(ld32(ent + 0x38));
    if (cliptr()) fprintf(stderr, "[clip] promise resolved in place: pasteboard %08x slot %u callback %08x\n", pb, c->gpr[4], cb);
    if (getenv("PPCX_CLIPSLOTS")) {
        u32 k, j, b0 = ld32(rb) + 0x2000 + x;
        fprintf(stderr, "[clip]   table at %08x (offset %#x), header %08x:", b0, x, h);
        for (j = 0; j < 16; j++) fprintf(stderr, " %08x", __builtin_bswap32(ld32(h + 4 * j)));
        fprintf(stderr, "\n");
        for (k = 0; k < 6; k++) {
            fprintf(stderr, "[clip]   slot %u:", k);
            for (j = 0; j < 16; j++) fprintf(stderr, " %08x", mem_mapped(b0 + k * 64 + 4 * j, 4) ? __builtin_bswap32(ld32(b0 + k * 64 + 4 * j)) : 0xdeadu);
            fprintf(stderr, "\n");
        }
    }
    if (!cb && !getenv("PPCX_CLIP_NULLCB")) { g_nullcb++; hook_skip(0); }
}
static int guest_read(cpu_t *c, ent_t *e, int onmain) {
    int n, fake = !onmain && cocoa_app(c) && !getenv("PPCX_CLIP_INPROC");
    t_fakepid = fake; n = gread1(c, e, onmain); t_fakepid = 0;
    return n;
}
static int gread1(cpu_t *c, ent_t *e, int onmain) {
    u32 m = guest_scratch_mark(), bp = guest_scratch(4), sb = guest_scratch(256), cnt, i, n = 0;
    int cocoa = cocoa_app(c), own = (cocoa && !t_fakepid) || onmain;
    pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
    if (pasteboard_call(c, GP_COUNT, 2, g_pasteboard_ref, bp, 0, 0, 0)) { guest_scratch_release(m); return 0; }
    cnt = ld32(bp);
    ring_log(7, (int)cnt, onmain);
    if (cliptr()) fprintf(stderr, "[clip]   guest read: %u items%s\n", cnt, onmain ? " (main)" : ""); if (cnt > 16) cnt = 16;
    for (i = 1; i <= cnt; i++) {
        u32 id, arr, fc, k;
        if (pasteboard_call(c, GP_ITEMID, 3, g_pasteboard_ref, i, bp, 0, 0)) continue;
        id = ld32(bp);
        if (pasteboard_call(c, GP_FLAVORS, 3, g_pasteboard_ref, id, bp, 0, 0) || !(arr = ld32(bp))) continue;
        fc = pasteboard_call(c, GP_ACOUNT, 1, arr, 0, 0, 0, 0);
        for (k = 0; k < fc && k < 64 && n < MAXE; k++) {
            u32 fl = pasteboard_call(c, GP_AGET, 2, arr, k, 0, 0, 0), flags = 0, d, len; char buf[256]; const char *kn; int trad;
            if (!fl || !(pasteboard_call(c, GP_SGET, 4, fl, sb, 256, 0x08000100u, 0) & 0xff)) continue;
            mem_copyin(buf, sb, sizeof buf); buf[255] = 0;
            {   u32 fe = pasteboard_call(c, GP_FFLAGS, 4, g_pasteboard_ref, id, fl, bp, 0);
                if (!fe) flags = ld32(bp);
                if (cliptr()) fprintf(stderr, "[clip]   guest item %u flavor %s flags %x (err %d)\n", i, buf, flags, (int)fe);
                if (fe && own) { g_skipped = 1; continue; }   /* (flags unknown: may be promised) */
            }
            trad = !strcmp(buf, "com.apple.traditional-mac-plain-text");
            if (!(kn = known_flavor(buf)) && !trad) continue;
            if (flags & (1 | 8)) continue;                     /* sender-only, request-only */
            if (!cocoa && (flags & 0x100) && (!strcmp(buf, "public.png") || !strcmp(buf, "public.tiff") || !strcmp(buf, "public.jpeg"))) continue;   /* (QuickDraw translations of a PICT) */
            if ((flags & 0x300) == 0x200) {                     /* promised: the keeper runs on the main thread */
                if (own) { g_skipped = 1; continue; }
                g_skipped = 1; g_resolve = 1; ring_log(6, (int)i, 0); continue;
            }
            {   int nb = g_nullcb;
                if (pasteboard_call(c, GP_DATA, 4, g_pasteboard_ref, id, fl, bp, 0) || !(d = ld32(bp))) continue;
                if (g_nullcb != nb) {                          /* made without the data it is made from (empty) */
                    if (cliptr()) fprintf(stderr, "[clip]   guest item %u %s: its owner could not make it, left out\n", i, buf);
                    pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0); continue;
                }
            }
            len = pasteboard_call(c, GP_DLEN, 1, d, 0, 0, 0, 0);
            if (!len) { pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0); continue; }   /* (an empty flavor would hide the others in a paste) */
            if (len < 64u << 20 && (e[n].data = malloc(len + 1))) {
                u32 src = pasteboard_call(c, GP_DPTR, 1, d, 0, 0, 0, 0);
                if (len) mem_copyin(e[n].data, src, len);
                e[n].len = len; e[n].item = i; e[n].flavor = kn; e[n].conv = 0; e[n].l1 = 0; e[n].l1len = 0;
                if (trad) {                                    /* Classic text: Mac Roman, CR line ends -> UTF-8 */
                    CFStringRef s = CFStringCreateWithBytes(0, e[n].data, len, kCFStringEncodingMacRoman, false);
                    CFIndex ul = 0, L = s ? CFStringGetLength(s) : 0; unsigned char *u, *l1 = 0; u32 l1n = 0, hi = 0, q2;
                    for (q2 = 0; q2 < len; q2++) if (e[n].data[q2] >= 0x80) { hi = 1; break; }
                    if (hi && (l1 = malloc((size_t)len * 2 + 1))) {
                        for (q2 = 0; q2 < len; q2++) {
                            unsigned char ch = e[n].data[q2] == '\r' ? '\n' : e[n].data[q2];
                            if (ch < 0x80) l1[l1n++] = ch; else { l1[l1n++] = (unsigned char)(0xc0 | (ch >> 6)); l1[l1n++] = (unsigned char)(0x80 | (ch & 0x3f)); }
                        }
                    }
                    free(e[n].data); e[n].data = 0;
                    if (s && (u = malloc((size_t)L * 4 + 1))) {
                        CFIndex q;
                        CFStringGetBytes(s, CFRangeMake(0, L), kCFStringEncodingUTF8, '?', false, u, L * 4, &ul);
                        for (q = 0; q < ul; q++) if (u[q] == '\r') u[q] = '\n';
                        e[n].data = u; e[n].len = (u32)ul; e[n].flavor = g_flavors[0]; e[n].conv = 1; e[n].l1 = l1; e[n].l1len = l1n; l1 = 0;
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
    {   u32 a, b, k2 = 0;                                  /* converted Classic text only where no real Unicode text came */
        for (a = 0; a < n; a++) {
            if (!e[a].conv || !e[a].l1) continue;
            for (b = 0; b < n; b++) if (!e[b].conv && e[b].item == e[a].item && !strcmp(e[b].flavor, "public.utf8-plain-text") && e[b].len == e[a].l1len && !memcmp(e[b].data, e[a].l1, e[b].len)) {
                /* Broken Latin-1 translation of MacRoman (prebuilt tbeshim with TextEncoding variant bits): drop mangled Unicode flavors */
                u32 q; for (q = 0; q < n; q++) if (!e[q].conv && e[q].item == e[a].item && strstr(e[q].flavor, "plain-text")) { free(e[q].data); e[q].data = 0; }
                break;
            }
        }
        for (a = 0; a < n; a++) {
            int drop = !e[a].data;
            free(e[a].l1); e[a].l1 = 0;
            if (!drop && e[a].conv) for (b = 0; b < n; b++) if (b != a && e[b].data && !e[b].conv && e[b].item == e[a].item && strstr(e[b].flavor, "plain-text")) drop = 1;
            if (drop) { free(e[a].data); continue; }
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
        u32 m = guest_scratch_mark(), b = mem_alloc(0, e[i].len + 1, MEM_ANYWHERE), fl, d, err;   /* (not the scratch space: it holds 256 KB, and a larger picture was left out) */
        if (!b) continue;
        mem_copyout(b, e[i].data, e[i].len);
        if (is_u16(e[i].flavor)) swap16(GPTR(b), e[i].len);
        fl = pasteboard_call(c, GP_SNEW, 3, 0, guest_strdup(e[i].flavor), 0x08000100u, 0, 0);
        d = pasteboard_call(c, GP_DNEW, 3, 0, b, e[i].len, 0, 0);
        err = fl && d ? pasteboard_call(c, GP_PUT, 5, g_pasteboard_ref, e[i].item, fl, d, 0) : 1;
        if (cliptr()) fprintf(stderr, "[clip]   guest put item %u %s (%u bytes) -> %d\n", e[i].item, e[i].flavor, e[i].len, (int)err);
        if (fl) pasteboard_call(c, GP_REL, 1, fl, 0, 0, 0, 0);
        if (d) pasteboard_call(c, GP_REL, 1, d, 0, 0, 0, 0);
        mem_free(b, e[i].len + 1);
        guest_scratch_release(m);
    }
}

/* ---- this Mac's Pasteboard Manager ---- */
static PasteboardRef g_nref;
static int native_read(ent_t *e) {
    ItemCount cnt = 0, i; int n = 0;
    PasteboardSynchronize(g_nref);
    if (PasteboardGetItemCount(g_nref, &cnt)) return 0;
    if (cnt > 16) cnt = 16;
    for (i = 1; i <= cnt; i++) {
        PasteboardItemID id; CFArrayRef arr; CFIndex k, fc;
        if (PasteboardGetItemIdentifier(g_nref, i, &id) || PasteboardCopyItemFlavors(g_nref, id, &arr) || !arr) continue;
        fc = CFArrayGetCount(arr);
        for (k = 0; k < fc && n < MAXE; k++) {
            CFStringRef fl = CFArrayGetValueAtIndex(arr, k); char buf[256]; const char *kn; PasteboardFlavorFlags flags = 0; CFDataRef d = 0;
            if (!CFStringGetCString(fl, buf, sizeof buf, kCFStringEncodingUTF8) || !(kn = known_flavor(buf))) continue;
            if (!PasteboardGetItemFlavorFlags(g_nref, id, fl, &flags) && (flags & (1 | 8 | 0x100))) continue;
            if (PasteboardCopyItemFlavorData(g_nref, id, fl, &d) || !d) continue;
            if (CFDataGetLength(d) < (64 << 20) && (e[n].data = malloc((size_t)CFDataGetLength(d) + 1))) {
                e[n].len = (u32)CFDataGetLength(d); memcpy(e[n].data, CFDataGetBytePtr(d), e[n].len);
                e[n].item = (u32)i; e[n].flavor = kn; e[n].conv = 0; n++;
            }
            CFRelease(d);
        }
        CFRelease(arr);
    }
    return n;
}
static void nwrite(ent_t *e, int n) {
    int i;
    PasteboardClear(g_nref); PasteboardSynchronize(g_nref);
    for (i = 0; i < n; i++) {
        CFStringRef fl = CFStringCreateWithCString(0, e[i].flavor, kCFStringEncodingUTF8);
        CFDataRef d = CFDataCreate(0, e[i].data, e[i].len);
        OSStatus err = PasteboardPutItemFlavor(g_nref, (PasteboardItemID)(uintptr_t)e[i].item, fl, d, 0);
        if (cliptr()) fprintf(stderr, "[clip]   native put item %u %s (%u bytes) -> %d\n", e[i].item, e[i].flavor, e[i].len, (int)err);
        CFRelease(fl); CFRelease(d);
    }
}
/* Mac OS 9's programs take a picture only as a PICT, and nothing makes one any more: version 2, one DirectBitsRect with PackBits rows (red, green, blue) */
unsigned char *pict_make(const unsigned char *data, u32 len, u32 *outlen) {
    static const unsigned char head[] = { 0x00, 0x11, 0x02, 0xff, 0x0c, 0x00, 0xff, 0xfe, 0, 0, 0, 0x48, 0, 0, 0, 0x48, 0, 0 };
    CFDataRef d = CFDataCreate(0, data, len); CGImageSourceRef src = d ? CGImageSourceCreateWithData(d, 0) : 0; CGImageRef im = src ? CGImageSourceCreateImageAtIndex(src, 0, 0) : 0;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); CGContextRef cx; unsigned char *px = 0, *out = 0, *p, *row = 0; size_t w, h, x, y, k;
#define P16(v) (*p++ = (unsigned char)((v) >> 8), *p++ = (unsigned char)(v))
#define P32(v) (P16((v) >> 16), P16(v))
#define PRECT (P16(0), P16(0), P16(h), P16(w))
    if (im) {
        w = CGImageGetWidth(im); h = CGImageGetHeight(im);
        while (w > 4000 || h > 4000 || w * h > 4 << 20) { w = w * 7 / 8; h = h * 7 / 8; }      /* (a PICT's rows have at most 16 KB) */
        if (!w) w = 1; if (!h) h = 1;
        if ((px = malloc(w * h * 4)) && (row = malloc(w * 3)) && (out = malloc(256 + h * (w * 3 + w * 3 / 64 + 8))) && (cx = CGBitmapContextCreate(px, w, h, 8, w * 4, cs, kCGImageAlphaNoneSkipLast))) {
            CGContextSetRGBFillColor(cx, 1, 1, 1, 1); CGContextFillRect(cx, CGRectMake(0, 0, w, h)); CGContextDrawImage(cx, CGRectMake(0, 0, w, h), im); CGContextRelease(cx);
            p = out; P16(0); PRECT; memcpy(p, head, sizeof head); p += sizeof head; PRECT; P32(0);
            P16(1); P16(10); PRECT;                              /* the clip region */
            P16(0x9a); P32(0xff); P16(w * 4 | 0x8000); PRECT; P16(0); P16(4); P32(0); P32(0x480000); P32(0x480000); P16(16); P16(32); P16(3); P16(8); P32(0); P32(0); P32(0); PRECT; PRECT; P16(0);
            for (y = 0; y < h; y++) {
                unsigned char *n = p; size_t len3 = w * 3, i = 0;
                for (x = 0; x < w; x++) for (k = 0; k < 3; k++) row[x + k * w] = px[(y * w + x) * 4 + k];
                p += w * 4 > 250 ? 2 : 1;
                while (i < len3) {                               /* PackBits: runs from three equal bytes on */
                    size_t e = i + 1; while (e < len3 && e - i < 128 && row[e] == row[i]) e++;
                    if (e - i >= 3) { *p++ = (unsigned char)(257 - (e - i)); *p++ = row[i]; i = e; continue; }
                    for (e = i; e < len3 && e - i < 128 && !(e + 2 < len3 && row[e] == row[e + 1] && row[e] == row[e + 2]); e++) ;
                    *p++ = (unsigned char)(e - i - 1); memcpy(p, row + i, e - i); p += e - i; i = e;
                }
                k = (size_t)(p - n) - (w * 4 > 250 ? 2 : 1); if (w * 4 > 250) *n++ = (unsigned char)(k >> 8); *n = (unsigned char)k;
            }
            if ((p - out) & 1) *p++ = 0;
            P16(0xff); *outlen = (u32)(p - out); out[0] = (unsigned char)(*outlen >> 8); out[1] = (unsigned char)*outlen;
        } else { free(out); out = 0; }
        CGImageRelease(im);
    }
#undef P16
#undef P32
#undef PRECT
    free(px); free(row); CGColorSpaceRelease(cs); if (src) CFRelease(src); if (d) CFRelease(d);
    return out;
}
static void do_import(cpu_t *c, int onmain) {
    ent_t ne[MAXE], ge[MAXE]; int nn, gn; unsigned long long nh, gh;
    wait_busy();
    if (!(nn = native_read(ne))) return;
    nh = hash(ne, nn);
    if (nh == shared_hash()) { entries_free(ne, nn); return; }
    gn = guest_read(c, ge, onmain); gh = hash(ge, gn); entries_free(ge, gn);
    if (gh != nh && g_blue && nn < MAXE) {
        static const char *pic[] = { "public.png", "public.tiff", "public.jpeg", "com.adobe.pdf" }; int t, i, have = nn;
        for (t = 0; t < 4 && nn == have; t++) for (i = 0; i < have && nn == have; i++)
            if (!strcmp(ne[i].flavor, pic[t]) && (ne[nn].data = pict_make(ne[i].data, ne[i].len, &ne[nn].len))) { ne[nn].item = ne[i].item; ne[nn].flavor = "com.apple.pict"; ne[nn].conv = 0; nn++; }
    }
    if (gh != nh) { if (cliptr()) fprintf(stderr, "[clip] import: %d flavors from this Mac\n", nn); gwrite(c, ne, nn); }
    set_shared(nh);
    entries_free(ne, nn);
}
/* a ring of what the sync thread decided (timing-neutral: no output until SIGUSR2, prof.c) */
static struct { double t; int what, a, b; } g_ring[1024]; static volatile unsigned g_ringn;
static double now_seconds(void);
static void ring_log(int what, int a, int b) { unsigned k = __sync_fetch_and_add(&g_ringn, 1) % 1024; g_ring[k].t = now_seconds(); g_ring[k].what = what; g_ring[k].a = a; g_ring[k].b = b; }
void clip_ring_note(int what, int a, int b) { ring_log(what, a, b); }   /* (cgs_win.h: events passed to the guest) */
void clip_ring_dump(FILE *o) {
    unsigned n = g_ringn, k, i = n > 1024 ? n - 1024 : 0;
    static const char *w[] = { "?", "look sync", "export read", "export skip settling", "run r", "front", "resolve", "guest items", "resolved on main", "guest (de)activation", "guest key down", "guest event taken" };
    for (k = i; k < n; k++) fprintf(o, "[clipring] %.3f %s %d %d\n", g_ring[k % 1024].t, w[g_ring[k % 1024].what < 12 ? g_ring[k % 1024].what : 0], g_ring[k % 1024].a, g_ring[k % 1024].b);
}
void ring_atexit(void) {                            /* PPCX_CLIPRING=file: the ring at exit (timing-neutral until then) */
    FILE *o = fopen(getenv("PPCX_CLIPRING"), "a");
    if (o) { fprintf(o, "---- pid %d\n", (int)getpid()); clip_ring_dump(o); fclose(o); }
}
static void do_export(cpu_t *c, int onmain) {
    ent_t ge[MAXE]; int gn; unsigned long long gh;
    set_busy_marker(1);
    gn = guest_read(c, ge, onmain); gh = hash(ge, gn);
    ring_log(2, gn, gh != shared_hash());
    if (gn && gh != shared_hash()) { if (cliptr()) fprintf(stderr, "[clip] export: %d flavors to this Mac\n", gn); nwrite(ge, gn); set_shared(gh); }
    entries_free(ge, gn);
    set_busy_marker(0);
}
/* A copy isn't read at once: a Cocoa app (Keynote) declares its flavors and makes most of them on a
   later pass of its run loop; read in between, a flavor still being made resolved to a null provider
   (a guest jump to 0). The export waits until the guest pasteboard has stayed unchanged for a second. */
static double g_modt;
static double now_seconds(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec + tv.tv_usec / 1e6; }
static int g_settle;
static volatile int want_import;                     /* this Mac's clipboard has changed, and that isn't in the guest's yet */
static volatile double g_readt;                      /* when Mac OS 9 last read the guest clipboard (clip_guard) */
static void sync_run(cpu_t *c, int r, int onmain) {               /* r: 1 export, 2 import, 4 look for a change */
    if (r & 4) {
        u32 sy = pasteboard_call(c, GP_SYNC, 1, g_pasteboard_ref, 0, 0, 0, 0);
        {   static u32 lastsy = 0xffffffffu; if (sy != lastsy || g_settle) ring_log(1, (int)sy, g_settle); lastsy = sy; }
        if (cliptr() == 1 || (cliptr() > 1 && sy)) fprintf(stderr, "[clip] look: guest sync %#x\n", sy);
        if (sy & 1) { g_modt = now_seconds(); g_settle = 1; }
        else if (g_settle && now_seconds() - g_modt >= 1.0) { g_settle = 0; r |= 1; }
        else if (!g_settle && !(r & 8) && (PasteboardSynchronize(g_nref) & kPasteboardModified)) r |= 2;   /* (8: in the background: no import) */
    }
    if ((r & 1) && g_settle && now_seconds() - g_modt < 1.0) {      /* (switched away right after a copy: the late exports take it) */
        if (cliptr()) fprintf(stderr, "[clip] export: the copy is still settling\n");
        ring_log(3, 0, 0);
        r &= ~1;
    } else if (r & 1) g_settle = 0;
    if ((r & 2) && now_seconds() - g_readt < 1.0) { want_import = 1; r &= ~2; }     /* not under Mac OS 9's hands */
    if (r & 3) ring_log(4, r, onmain);
    if (r & 1) do_export(c, onmain);
    if ((r & 2) && !getenv("PPCX_CLIP_NOIMPORT")) do_import(c, onmain);
}

/* ---- the threads ---- */
static pthread_mutex_t g_sync_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_sync_requested, g_state;                        /* g_state: 0 not started, 1 starting, 2 running, 3 off */
static u32 g_stub;
static __thread int g_syncing;                       /* this thread is the sync thread, with the lock */
/* the main thread, where it asks for its next event (cgs_win.h ev_next_guest) */
void clip_service(cpu_t *c) {
    static u32 frp;
    if (g_state != 2 || !pthread_main_np()) return;
    if (g_resolve && g_nkeep) {                              /* Carbon: the app's promise keepers make the promised data here */
        int k;
        g_resolve = 0;
        if (!frp) frp = guest_sym("HIServices", "_PasteboardResolvePromises");
        if (frp && !pthread_mutex_trylock(&g_sync_lock)) {
            for (k = 0; k < g_nkeep; k++) { u32 a[1] = { g_keepers[k] }; u32 r = guest_call(c, frp, 1, a); ring_log(8, k, (int)r); }
            pthread_mutex_unlock(&g_sync_lock);
            g_sync_requested |= 1;
        }
    }
    if (!g_sync_requested || !cocoa_app(c) || pthread_mutex_trylock(&g_sync_lock)) return;
    {   int r = g_sync_requested; g_sync_requested = 0; if (cliptr() > 0) fprintf(stderr, "[clip] main thread: %d\n", r); sync_run(c, r, 1); }
    pthread_mutex_unlock(&g_sync_lock);
}
/* Mac OS 9 (the shim, tbeshim.c) uses the guest clipboard on its own threads. Emptied by an import in the middle of a read, it gave the text
   of the copy before, or Tiger's CFPasteboard aborted and Classic was gone. op 1: a read begins, with this Mac's latest copy in place;
   2: a call begins; 3: it has ended. */
void clip_guard(cpu_t *c, int op) {
    static __thread int depth; static __thread int held; int k;
    if (g_state != 2 || !g_nref) return;             /* (depth stays 0: the state doesn't go back) */
    if (op == 3) { if (depth && !--depth && held) { held = 0; pthread_mutex_unlock(&g_sync_lock); } return; }
    if (g_syncing) return;                           /* a promise that is kept for our own export */
    if (!depth++) for (k = 0; k < 300 && !(held = !pthread_mutex_trylock(&g_sync_lock)); k++) usleep(10000);     /* (an export may wait for Mac OS 9 meanwhile) */
    if (op == 1 && held && ((PasteboardSynchronize(g_nref) & kPasteboardModified) || want_import)) { want_import = 0; do_import(c, 0); }
    g_readt = now_seconds();
}
void cgs_ev_wake(void);
static void sync_request(cpu_t *c, int r) {
    if (cocoa_app(c) && getenv("PPCX_CLIP_COCOAMAIN")) { g_sync_requested |= r; cgs_ev_wake(); return; }   /* (on the main thread, as before) */
    pthread_mutex_lock(&g_sync_lock);
    r |= g_sync_requested; g_sync_requested = 0;
    g_syncing = 1; sync_run(c, r, 0); g_syncing = 0;
    pthread_mutex_unlock(&g_sync_lock);
    if (g_resolve) cgs_ev_wake();
}
int clip_hostcall(cpu_t *c, u32 n) {
    static int was, late, tick, ready, lost, slept;
    static ProcessSerialNumber self;
    ProcessSerialNumber f; Boolean now = 0;
    if (n != H_CLIPTICK) return -1;
    if (g_blue && g_state == 2 && ready && !was) {  /* Classic in the background: a copy is noticed at once (Command-C and a quick switch) */
        int k; for (k = 0; k < 5 && !want_import; k++) { usleep(50000); want_import = (PasteboardSynchronize(g_nref) & kPasteboardModified) != 0; }
    } else usleep(250000);
    if (!ready) {
        u32 m = guest_scratch_mark(), bp = guest_scratch(4), name;
        ready = 1;
        if (!guest_pasteboard_load() || PasteboardCreate(kPasteboardClipboard, &g_nref) || !g_nref || GetCurrentProcess(&self)) { g_state = 3; }
        else {
            name = pasteboard_call(c, GP_SNEW, 3, 0, guest_strdup(getenv("PPCX_CLIPNAME") ? getenv("PPCX_CLIPNAME") : "com.apple.pasteboard.clipboard"), 0x08000100u, 0, 0);
            if (!name || pasteboard_call(c, GP_CREATE, 2, name, bp, 0, 0, 0) || !(g_pasteboard_ref = ld32(bp))) g_state = 3;
        }
        guest_scratch_release(m);
        if (cliptr()) fprintf(stderr, "[clip] sync thread %s (guest ref %08x)\n", g_state == 3 ? "could not start" : "running", g_pasteboard_ref);
    }
    if (g_state == 3) { usleep(5000000); return 0; }
    if (GetFrontProcess(&f) || SameProcess(&f, &self, &now)) return 0;
    if (g_blue && now != was) lost = was;
    if (g_blue && !now && (was || lost)) {              /* displays asleep (or locked): loginwindow is in front, and afterwards macOS brings back the last program with a Dock icon, which Classic isn't */
        char nm[64] = ""; pid_t pid = 0;
        if (!GetProcessPID(&f, &pid)) proc_name(pid, nm, sizeof nm);
        if (!strcmp(nm, "loginwindow")) slept = 1; else { if (slept) SetFrontProcess(&self); lost = slept = 0; }
    }
    if (cliptr() && now != was) fprintf(stderr, "[clip] %s\n", now ? "front" : "not front");
    if (now != was) ring_log(5, now, 0);
    if (!now && want_import) { want_import = 0; sync_request(c, 2); }
    else if (now && !was) { late = 0; usleep(300000); wait_busy(); want_import = 0; sync_request(c, 2); tick = 0; }
    else if (now && want_import) { want_import = 0; sync_request(c, 2); }
    else if (now && !(++tick % 2)) sync_request(c, 4);
    else if (!now && was) { sync_request(c, g_blue ? 4 : 1);   /* (Mac OS 9 fills the clipboard just after the switch: an export in the middle of that read nothing, and took the "modified" with it) */
                            late = getenv("PPCX_CLIP_LATE") ? atoi(getenv("PPCX_CLIP_LATE")) : 40; }
    else if (!now && late > 0 && !g_blue) { if (!(--late % 2)) sync_request(c, 1); if (!late && getenv("PPCX_CLIPRING")) ring_atexit(); }   /* (Classic apps convert their scrap after the switch; Photoshop
                                                                      CS2's promised text, with 4 processors, came after the 3 s this was) */
    else if (!now && g_blue) sync_request(c, 4);        /* Mac OS 9 reads the clipboard the moment it comes to the front: have it there already (a copy just before that: clip_guard) */
    else if (!now && !(++tick % 4) && !getenv("PPCX_CLIP_NOBGLOOK")) sync_request(c, 4 | 8);   /* (a copy made in the background goes out too) */
    was = now;
    return 0;
}
/* PasteboardSetPromiseKeeper(ref, keeper, context): the app's pasteboards with promises */
void clip_fix_setkeeper(cpu_t *c) {
    int k;
    for (k = 0; k < g_nkeep; k++) if (g_keepers[k] == c->gpr[3]) return;
    if (g_nkeep < 16) g_keepers[g_nkeep++] = c->gpr[3];
}
int clip_on(void) { return !getenv("PPCX_NO_CLIPSYNC"); }
/* once the app has a menu bar (main thread) */
void clip_start(cpu_t *c) {
    u32 pc, a[4];
    if (g_state || !clip_on()) return;
    g_state = 3;
    if (getenv("PPCX_CLIPRING")) { static int once; void ring_atexit(void); if (!once++) atexit(ring_atexit); }
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) || !(g_stub = mem_alloc(0, 0x1000, MEM_ANYWHERE))) return;
    st32(g_stub, 0x429f0005u); st32(g_stub + 4, 0x04000000u | H_CLIPTICK); st32(g_stub + 8, 0x4bfffffcu);
    a[0] = g_stub + 0x100; a[1] = 0; a[2] = g_stub; a[3] = 0;
    g_state = 2;
    if (guest_call(c, pc, 4, a)) g_state = 3;
    if (cliptr()) fprintf(stderr, "[clip] sync thread %s\n", g_state == 2 ? "started" : "not started");
}

/* ---- a lazy Cocoa owner's text (liboah oah_gtrace.h: eager text) ----
   A Cocoa app that copies through a lazy pasteboard owner (declareTypes:owner:, the data made when
   asked) leaves promises only. Its plain text is asked for at once, inside the app's own copy, on
   its main thread, as a paste in the app would: it becomes real data, exported like any other.
   Inside a menu action (Copy) the owner is asked when the action returns: Pages and Keynote declare
   first and record what they copied after. PPCX_NO_EAGERTEXT=1 disables. */
static u32 g_et_pb, g_et_types, g_et_owner, g_pend_pb, g_pend_owner, g_pend_str;
static int g_actdepth, g_pend_at;
int clip_want_eagertext(void) { return clip_on() && !getenv("PPCX_NO_EAGERTEXT"); }
static u32 objc_sel(cpu_t *c, const char *n) {
    static u32 f; u32 m = guest_scratch_mark(), a[1], r;
    if (!f && !(f = guest_sym("libobjc.A.dylib", "_sel_registerName"))) return 0;
    a[0] = guest_strdup(n); r = guest_call(c, f, 1, a); guest_scratch_release(m); return r;
}
static void et_ask(cpu_t *c, u32 owner, u32 pb, u32 str) {
    static u32 msg; u32 a[4];
    if (!msg && !(msg = guest_sym("libobjc.A.dylib", "_objc_msgSend"))) return;
    a[0] = owner; a[1] = objc_sel(c, "pasteboard:provideDataForType:"); a[2] = pb; a[3] = str;
    if (cliptr()) fprintf(stderr, "[clip] asking the lazy owner %08x for its text\n", owner);
    guest_call(c, msg, 4, a);
}
void clip_fix_declare(cpu_t *c) { if (cliptr()) fprintf(stderr, "[clip] declareTypes on %s thread (owner %08x)\n", pthread_main_np() ? "the main" : "another", c->gpr[6]); if (pthread_main_np()) { g_et_pb = c->gpr[3]; g_et_types = c->gpr[5]; g_et_owner = c->gpr[6]; } }
void clip_fixret_declare(cpu_t *c, u32 a0) {
    static u32 fcnt, fget, msg;
    u32 pb = g_et_pb, types = g_et_types, owner = g_et_owner, n, i, str = 0, a[3], r3 = c->gpr[3];
    (void)a0;
    g_et_pb = g_et_types = g_et_owner = 0;
    if (!pb || !types || !owner || !pthread_main_np()) return;
    if (!fcnt) { fcnt = guest_sym("CoreFoundation", "_CFArrayGetCount"); fget = guest_sym("CoreFoundation", "_CFArrayGetValueAtIndex"); msg = guest_sym("libobjc.A.dylib", "_objc_msgSend"); }
    if (!fcnt || !fget || !msg) return;
    {   /* only the general pasteboard (the clipboard): an app's own pasteboards keep their promises */
        u32 nm; CFStringRef ns; char b[96] = "";
        a[0] = pb; a[1] = objc_sel(c, "name"); nm = guest_call(c, msg, 2, a);
        if (nm && (ns = guest_cfstring_native(c, nm))) { CFStringGetCString(ns, b, sizeof b, kCFStringEncodingUTF8); CFRelease(ns); }
        if (strcmp(b, "Apple CFPasteboard general")) { c->gpr[3] = r3; return; }
    }
    a[0] = types; n = guest_call(c, fcnt, 1, a);
    for (i = 0; i < n && i < 64 && !str; i++) {
        u32 t; CFStringRef s; char b[64] = "";
        a[0] = types; a[1] = i; t = guest_call(c, fget, 2, a);
        if (t && (s = guest_cfstring_native(c, t))) { CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8); CFRelease(s); }
        if (cliptr() > 0) fprintf(stderr, "[clip]   declared %s\n", b);
        if (!strcmp(b, "NSStringPboardType") || !strcmp(b, "public.utf8-plain-text")) str = t;
    }
    if (!str) return;
    a[0] = owner; a[1] = objc_sel(c, "respondsToSelector:"); a[2] = objc_sel(c, "pasteboard:provideDataForType:");
    if (!(guest_call(c, msg, 3, a) & 0xff)) { if (cliptr()) fprintf(stderr, "[clip] the owner makes no data on request\n"); return; }
    if (g_actdepth > 0) { g_pend_pb = pb; g_pend_owner = owner; g_pend_str = str; g_pend_at = g_actdepth; }
    else et_ask(c, owner, pb, str);
    if (cliptr()) fprintf(stderr, "[clip] lazy owner %08x: its text %s\n", owner, g_actdepth > 0 ? "when the action returns" : "asked now");
    c->gpr[3] = r3;
}
/* -[NSApplication sendAction:to:from:] (menus, key equivalents, buttons): the depth on the main thread */
void clip_fix_sendaction(cpu_t *c) { (void)c; if (pthread_main_np()) g_actdepth++; }
void clip_fixret_sendaction(cpu_t *c, u32 a0) {
    u32 r3 = c->gpr[3];
    (void)a0;
    if (!pthread_main_np()) return;
    if (g_actdepth > 0) g_actdepth--;
    if (g_pend_owner && g_actdepth < g_pend_at) {
        u32 o = g_pend_owner, pb = g_pend_pb, st = g_pend_str;
        g_pend_owner = 0;
        et_ask(c, o, pb, st);
        c->gpr[3] = r3;
    }
}

#include <objc/runtime.h>
#include <objc/message.h>
extern void *objc_autoreleasePoolPush(void); extern void objc_autoreleasePoolPop(void *);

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
static int svclog(void) { static int t = -1; if (t < 0) t = getenv("PPCX_SVCLOG") != 0; return t; }
int svcm_on(void) { return !getenv("PPCX_NO_SERVICES"); }
static CFArrayRef g_svc;                               /* the entries handed out (this Mac's, filtered) */
static CFStringRef sget(CFDictionaryRef d, CFStringRef k) { CFTypeRef v = d ? CFDictionaryGetValue(d, k) : 0; return v && CFGetTypeID(v) == CFStringGetTypeID() ? (CFStringRef)v : 0; }
static CFStringRef svc_title(CFDictionaryRef d) {
    CFTypeRef mi = CFDictionaryGetValue(d, CFSTR("NSMenuItem"));
    return mi && CFGetTypeID(mi) == CFDictionaryGetTypeID() ? sget((CFDictionaryRef)mi, CFSTR("default")) : 0;
}
/* "Search With %WebSearchProvider@" with this Mac's web search provider (NSPreferredWebServices, as the menus here
   show it), or 0 for any other title */
static CFStringRef svc_websearch(CFStringRef t) {
    CFRange r = CFStringFind(t, CFSTR("%WebSearchProvider@"), 0); CFStringRef name = 0; CFMutableStringRef m;
    CFPropertyListRef p;
    if (!r.length) return 0;
    p = CFPreferencesCopyAppValue(CFSTR("NSPreferredWebServices"), kCFPreferencesAnyApplication);
    if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
        CFTypeRef w = CFDictionaryGetValue((CFDictionaryRef)p, CFSTR("NSWebServicesProviderWebSearch"));
        if (w && CFGetTypeID(w) == CFDictionaryGetTypeID()) name = sget((CFDictionaryRef)w, CFSTR("NSDefaultDisplayName"));
    }
    m = CFStringCreateMutableCopy(0, 0, t);
    CFStringReplace(m, r, name && CFStringGetLength(name) ? name : CFSTR("Google"));
    if (p) CFRelease(p);
    return m;
}
static CFArrayRef svc_entries(void) {
    static double at; double t = now_seconds();
    if (g_svc && t - at < 30) return g_svc;
    {   CFArrayRef (*f)(void) = (CFArrayRef (*)(void))dlsym(RTLD_DEFAULT, "CFServiceControllerCopyServicesEntries");
        CFArrayRef a = f ? f() : 0; CFMutableArrayRef out; CFIndex i, n = a ? CFArrayGetCount(a) : 0;
        static const CFStringRef keep[] = { CFSTR("NSMenuItem"), CFSTR("NSMessage"), CFSTR("NSPortName"), CFSTR("NSSendTypes"),
            CFSTR("NSReturnTypes"), CFSTR("NSKeyEquivalent"), CFSTR("NSRequiredContext"), CFSTR("NSUserData"), CFSTR("NSTimeout"),
            CFSTR("NSBundleIdentifier"), CFSTR("NSBundlePath"), CFSTR("NSSendFileTypes") };
        if (!a) return g_svc;
        out = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        for (i = 0; i < n; i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(a, i); CFMutableDictionaryRef e; size_t k;
            if (CFGetTypeID(d) != CFDictionaryGetTypeID() || CFDictionaryGetValue(d, CFSTR("NSSpellChecker")) || !sget(d, CFSTR("NSPortName"))
                || !sget(d, CFSTR("NSMessage")) || !svc_title(d) || !CFStringGetLength(svc_title(d))) continue;
            /* titles this Mac fills in itself ("Search With %WebSearchProvider@") or leaves as a key (SEARCH_WITH_SPOTLIGHT):
               no title to show */
            {   CFStringRef ws = svc_websearch(svc_title(d));     /* "Search With %WebSearchProvider@": this Mac's search provider */
                if (ws) {
                    CFMutableDictionaryRef mi = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                    e = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                    for (k = 0; k < sizeof keep / sizeof keep[0]; k++) { CFTypeRef v = CFDictionaryGetValue(d, keep[k]); if (v) CFDictionarySetValue(e, keep[k], v); }
                    CFDictionarySetValue(mi, CFSTR("default"), ws);
                    CFDictionarySetValue(e, CFSTR("NSMenuItem"), mi);
                    CFDictionarySetValue(e, CFSTR("PPCXServiceTitle"), svc_title(d));
                    CFArrayAppendValue(out, e); CFRelease(e); CFRelease(mi); CFRelease(ws);
                    continue;
                }
            }
            if (CFStringFind(svc_title(d), CFSTR("%"), 0).length || !CFStringFindCharacterFromSet(svc_title(d), CFCharacterSetGetPredefined(kCFCharacterSetLowercaseLetter), CFRangeMake(0, CFStringGetLength(svc_title(d))), 0, NULL)) continue;
            e = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            for (k = 0; k < sizeof keep / sizeof keep[0]; k++) { CFTypeRef v = CFDictionaryGetValue(d, keep[k]); if (v) CFDictionarySetValue(e, keep[k], v); }
            CFArrayAppendValue(out, e); CFRelease(e);
        }
        CFRelease(a);
        if (g_svc) CFRelease(g_svc);
        g_svc = out; at = t;
        if (svclog()) fprintf(stderr, "[svc] %ld services from this Mac (of %ld)\n", (long)CFArrayGetCount(out), (long)n);
    }
    return g_svc;
}
/* CFServiceControllerCopyServicesEntriesForLocalizations(locs, flag) -> CFArrayRef (copied) */
void svcm_fix_entries(cpu_t *c) {
    CFArrayRef a = svc_entries();
    hook_skip(a ? guest_cf_from_native(c, a) : 0);
}
static int cfeq(CFStringRef a, CFStringRef b) { return a && b && CFStringCompare(a, b, 0) == kCFCompareEqualTo; }
void svcm_fix_perform(cpu_t *c) {
    u32 errp = ld32(c->gpr[1] + 24 + 44), m = guest_scratch_mark(), bp, gref = 0, saved;
    CFStringRef sid = c->gpr[3] ? guest_cfstring_native(c, c->gpr[3]) : 0, prov = c->gpr[4] ? guest_cfstring_native(c, c->gpr[4]) : 0,
                msg = c->gpr[5] ? guest_cfstring_native(c, c->gpr[5]) : 0, pbn = c->gpr[6] ? guest_cfstring_native(c, c->gpr[6]) : 0;
    CFArrayRef a = svc_entries(); CFStringRef title = 0, alt = 0; CFIndex i; int ok = 0, n = 0, nn = 0; ent_t e[MAXE], ne[MAXE];
    PasteboardRef h = 0, savedn = g_nref; CFStringRef hname = 0;
    for (i = 0; a && i < CFArrayGetCount(a) && !title; i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(a, i); CFStringRef port = sget(d, CFSTR("NSPortName"));
        if (cfeq(sget(d, CFSTR("NSMessage")), msg) && (cfeq(port, prov) || cfeq(port, sid) || cfeq(sget(d, CFSTR("NSBundleIdentifier")), sid)))
            title = svc_title(d), alt = sget(d, CFSTR("PPCXServiceTitle"));
    }
    if (svclog()) {
        char b1[128] = "", b2[128] = "", b3[128] = "", b4[256] = "", t[256] = "";
        if (sid) CFStringGetCString(sid, b1, sizeof b1, kCFStringEncodingUTF8); if (prov) CFStringGetCString(prov, b2, sizeof b2, kCFStringEncodingUTF8);
        if (msg) CFStringGetCString(msg, b3, sizeof b3, kCFStringEncodingUTF8); if (pbn) CFStringGetCString(pbn, b4, sizeof b4, kCFStringEncodingUTF8);
        if (title) CFStringGetCString(title, t, sizeof t, kCFStringEncodingUTF8);
        fprintf(stderr, "[svc] perform id '%s' provider '%s' message '%s' pasteboard '%s' -> '%s'\n", b1, b2, b3, b4, t);
    }
    if (!title || !pbn || !guest_pasteboard_load()) goto done;
    bp = guest_scratch(4);
    if (pasteboard_call(c, GP_CREATE, 2, c->gpr[6], bp, 0, 0, 0) || !(gref = ld32(bp))) goto done;
    pthread_mutex_lock(&g_sync_lock);
    saved = g_pasteboard_ref; g_pasteboard_ref = gref;
    n = gread1(c, e, 1);
    g_pasteboard_ref = saved;
    if (PasteboardCreate(kPasteboardUniqueName, &h) || !h) { pthread_mutex_unlock(&g_sync_lock); goto done; }
    g_nref = h; nwrite(e, n); g_nref = savedn;
    pthread_mutex_unlock(&g_sync_lock);
    PasteboardCopyName(h, &hname);
    {   void *pool = objc_autoreleasePoolPush();
        BOOL (*perform)(id, id) = (BOOL (*)(id, id))dlsym(RTLD_DEFAULT, "NSPerformService");
        Class pbc = objc_getClass("NSPasteboard");
        id pb = pbc && hname ? ((id (*)(id, SEL, id))objc_msgSend)((id)pbc, sel_registerName("pasteboardWithName:"), (id)hname) : 0;
        ok = perform && pb ? perform((id)title, pb) : 0;
        if (!ok && alt && perform && pb) ok = perform((id)alt, pb);     /* (the title as this Mac lists it, unfilled) */
        objc_autoreleasePoolPop(pool);
    }
    pthread_mutex_lock(&g_sync_lock);
    g_nref = h; nn = native_read(ne); g_nref = savedn;
    if (svclog()) fprintf(stderr, "[svc] sent %d flavors, performed %d, %d flavors back%s\n", n, ok, nn, nn && hash(ne, nn) == hash(e, n) ? " (unchanged)" : "");
    if (ok && nn && hash(ne, nn) != hash(e, n)) { saved = g_pasteboard_ref; g_pasteboard_ref = gref; gwrite(c, ne, nn); g_pasteboard_ref = saved; }
    pthread_mutex_unlock(&g_sync_lock);
    entries_free(ne, nn);
done:
    entries_free(e, n);
    if (gref) pasteboard_call(c, GP_REL, 1, gref, 0, 0, 0, 0);
    if (h) CFRelease(h);
    if (hname) CFRelease(hname);
    if (sid) CFRelease(sid); if (prov) CFRelease(prov); if (msg) CFRelease(msg); if (pbn) CFRelease(pbn);
    guest_scratch_release(m);
    if (errp) st32(errp, 0);
    hook_skip(ok ? 1 : 0);
}
