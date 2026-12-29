/* guest.c - native code working with guest code: nested calls into the guest (callbacks), guest
   symbol lookup, scratch memory, and hooks on guest functions (liboah's gtrace fixes: an entry
   callback that may adjust or skip the call, and a return callback that may adjust the result).

   A nested call runs on the calling thread's cpu: its registers are saved, the call returns to a
   stub (host call H_GRET) that ends the nested run, and the registers come back. A hooked function's
   first two instructions are replaced by a host call (H_HOOK + i) and a blr; its trampoline holds
   the two original instructions and a host call that continues at fn + 8. */
#include "ppcx.h"
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

#define H_GRET    0x2fffu
#define H_HOOK    0x10000u
#define H_HOOKRET 0x14000u
#define H_HOOKGO  0x18000u
/* (4096 since Dec 11: HOOK 0x10000-0x10fff, HOOKRET 0x14000-0x14fff, HOOKGO 0x18000-0x18fff, above every other
   host-call range (the call number has 25 bits; only commpage calls under 32 are compiled inline by the JIT);
   up to 0x4000 each fits. GarageBand used 728 of 1024. Before, 1024 at 0x3000-0x3fff. With 512 the
   table was full by the time GarageBand loaded CoreMIDI (512 hooks attached, among them today's Spotlight, image
   and audio ones): none of CoreMIDI's were made, the guest's own MIDIClientCreate found no MIDIServer, Logic's
   CoreMidiInit returned before ReInstallFastTimer installed the sequencer's Time Manager tasks, and the
   sequencer stalled - "Sequencer engine timed out after 800 milliseconds", a "MIDI or audio drivers" alert.) */
#define NHOOK     4096

static u32 g_codepage, g_codeused;                /* guest page(s) holding our stubs and trampolines */
static pthread_mutex_t g_code_lock = PTHREAD_MUTEX_INITIALIZER;
void guest_fork(int ph) { if (ph == 0) pthread_mutex_lock(&g_code_lock); else if (ph == 1) pthread_mutex_unlock(&g_code_lock); else pthread_mutex_init(&g_code_lock, 0); }
static u32 code_alloc(u32 nwords) {
    u32 a;
    pthread_mutex_lock(&g_code_lock);
    if (!g_codepage || g_codeused + 4 * nwords > 0x10000) { g_codepage = mem_alloc(0x8f000000u, 0x10000, MEM_ANYWHERE); g_codeused = 0; }
    a = g_codepage ? g_codepage + g_codeused : 0;
    g_codeused += 4 * nwords;
    pthread_mutex_unlock(&g_code_lock);
    return a;
}
static u32 g_gret;                                 /* the nested-call return stub */

/* ---- scratch: per-thread guest memory for a native helper's arguments (a stack, reset by mark) ---- */
static __thread u32 t_scr, t_scr_top;
u32 guest_scratch(u32 n) {
    u32 a;
    if (!t_scr) { t_scr = mem_alloc(0x80000000u, 0x40000, MEM_ANYWHERE); t_scr_top = 0; }
    n = (n + 15) & ~15u;
    if (!t_scr || t_scr_top + n > 0x40000) return 0;
    a = t_scr + t_scr_top; t_scr_top += n;
    memset(GPTR(a), 0, n);
    return a;
}
u32 guest_scratch_mark(void) { return t_scr_top; }
void guest_scratch_release(u32 mark) { t_scr_top = mark; }
u32 guest_strdup(const char *s) { u32 n = (u32)strlen(s) + 1, a = guest_scratch(n); if (a) mem_copyout(a, s, n); return a; }

/* ---- nested calls ---- */
u32 guest_call(cpu_t *c, u32 fn, int n, const u32 *args) {
    cpu_t save = *c;
    int k;
    if (!g_gret) { u32 a = code_alloc(2); st32(a, 0x04000000u | H_GRET); st32(a + 4, 0x4e800020u); g_gret = a; }
    for (k = 0; k < n && k < 8; k++) c->gpr[3 + k] = args[k];
    if (n > 8) {                                   /* (more arguments go in the caller's parameter area at r1 + 24 + 4k) */
        c->gpr[1] = (c->gpr[1] - 64 - 4 * (u32)n) & ~15u;
        for (k = 8; k < n; k++) st32(c->gpr[1] + 24 + 4 * (u32)k, args[k]);
    } else c->gpr[1] = (c->gpr[1] - 256) & ~15u;   /* below the red zone */
    st32(c->gpr[1], save.gpr[1]);                  /* back chain */
    c->lr = g_gret; c->pc = fn;
    c->nest++;
    {   int depth = c->nest;
        cpu_run_until(c, depth);
    }
    {   u32 r3 = c->gpr[3], r4 = c->gpr[4]; u64 f1 = c->fpr[1];
        int stop = c->stop, code = c->exit_code;
        u64 ninsn = c->ninsn;
        *c = save;
        c->ninsn = ninsn; c->stop = stop; bb_rekick(c); c->exit_code = code;
        c->ret_r4 = r4; c->ret_f1 = f1;
        return r3;
    }
}

/* ---- guest images and their symbols ---- */
static struct { char key[64], path[1024]; u32 text, off; } g_images[512];
static int g_nimages;
void guest_note_image(const char *path, u32 text, u32 off) {
    const char *b = strrchr(path, '/');
    char k[64], *d;
    if (g_nimages >= 512) return;
    snprintf(k, sizeof k, "%s", b ? b + 1 : path);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    pthread_mutex_lock(&g_code_lock);
    snprintf(g_images[g_nimages].key, sizeof g_images[0].key, "%s", k);
    snprintf(g_images[g_nimages].path, sizeof g_images[0].path, "%s", path);
    g_images[g_nimages].text = text; g_images[g_nimages].off = off;
    g_nimages++;
    pthread_mutex_unlock(&g_code_lock);
}
u32 guest_image_text(const char *key) { int i; for (i = 0; i < g_nimages; i++) if (!strcmp(g_images[i].key, key)) return g_images[i].text; return 0; }
/* where a guest address is: "image+offset from its text" (for traces) */
const char *guest_where(u32 a, char *buf, int n) {
    int i, best = -1;
    for (i = 0; i < g_nimages; i++) if (g_images[i].text <= a && (best < 0 || g_images[i].text > g_images[best].text)) best = i;
    if (best < 0) snprintf(buf, (size_t)n, "%08x", a); else snprintf(buf, (size_t)n, "%s+%#x", g_images[best].key, a - g_images[best].text);
    return buf;
}
/* lib: the image's file name ("CarbonCore", "libSystem.B.dylib"); 0 if not loaded or not found */
u32 guest_sym(const char *lib, const char *sym) {
    int i;
    for (i = g_nimages - 1; i >= 0; i--) if (!strcmp(g_images[i].key, lib)) {
        int fd = open(g_images[i].path, O_RDONLY); u32 v;
        if (fd < 0) return 0;
        v = sys_macho_sym(fd, g_images[i].off, sym);
        close(fd);
        return v ? g_images[i].text + v : 0;
    }
    return 0;
}

extern void iosurf_create(cpu_t *), iosurf_lookup(cpu_t *), iosurf_get_id(cpu_t *),
    iosurf_get_width(cpu_t *), iosurf_get_height(cpu_t *), iosurf_get_bpr(cpu_t *),
    iosurf_get_bpe(cpu_t *), iosurf_get_alloc_size(cpu_t *), iosurf_get_pixfmt(cpu_t *),
    iosurf_get_base(cpu_t *), iosurf_get_seed(cpu_t *), iosurf_lock(cpu_t *), iosurf_unlock(cpu_t *),
    iosurf_inc_use(cpu_t *), iosurf_dec_use(cpu_t *), iosurf_is_in_use(cpu_t *),
    iosurf_prop_max(cpu_t *), iosurf_prop_align(cpu_t *), iosurf_align_prop(cpu_t *),
    iosurf_copy_val(cpu_t *), iosurf_set_val(cpu_t *), iosurf_rem_val(cpu_t *),
    iosurf_plane_count(cpu_t *), iosurf_ok_zero(cpu_t *);
extern int iosurf_enabled(void);
/* ---- hooks ---- */
typedef struct { const char *lib, *sym; hook_fix_t fix; hook_ret_t fixret; int (*want)(void); } hook_def_t;
static const hook_def_t *g_defs; static int g_ndefs;
int hook_wants(const char *file) {
    char k[64], *d; int i;
    snprintf(k, sizeof k, "%s", file);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    for (i = 0; i < g_ndefs; i++) if (!strcmp(g_defs[i].lib, k)) return 1;
    return 0;
}
static struct { int def; u32 fn, tramp, w0, w1; } g_hooks[NHOOK];
static int g_nhooks;
typedef struct { u32 lr[256], a0[256], id[256]; int sp; } hstack_t;
static __thread hstack_t *t_hs;
static __thread int t_skip; static __thread u32 t_skip_ret; static __thread int t_passthru;
static __thread const hook_def_t *t_cur;   /* the hook being run (PPCX_HOOKLOG) */

void hook_skip(u32 ret) { t_skip = 1; t_skip_ret = ret; }
void hook_passthru(void) { t_passthru = 1; }

/* hook the function at fn with definition i; 0 when it cannot be */
static int hook_at(int i, u32 fn, const char *k) {
    u32 t, w0, w1;
    if (g_nhooks >= NHOOK) {            /* (said once, whatever the trace level: hooks missing are hard to see) */
        static int said; if (!said++) fprintf(stderr, "ppcx: the hook table is full (%d): %s %s and later ones not hooked\n", NHOOK, k, g_defs[i].sym);
        return -1;
    }
    w0 = ld32(fn); w1 = 0;
    /* only the first instruction is replaced. It runs from the trampoline, then the function goes
       on at fn + 4; an unconditional branch or the PIC "bcl 20,31,$+4" is done by the hook itself */
    if ((w0 >> 26) == 16 || ((w0 >> 26) == 18 && (w0 & 1))) { TR(1, "[hook] %s %s: starts with a call or conditional branch, not hooked\n", k, g_defs[i].sym); return -1; }
    if ((w0 >> 26) == 18 || w0 == 0x429f0005u) t = 0;
    else { t = code_alloc(2); st32(t, w0); st32(t + 4, 0x04000000u | (H_HOOKGO + (u32)g_nhooks)); }
    g_hooks[g_nhooks].def = i; g_hooks[g_nhooks].fn = fn; g_hooks[g_nhooks].tramp = t; g_hooks[g_nhooks].w0 = w0; g_hooks[g_nhooks].w1 = w1;
    st32(fn, 0x04000000u | (H_HOOK + (u32)g_nhooks));
    {   void jit_invalidate(u32, u32); jit_invalidate(fn, 4); }   /* (PPCX_HOOKADDR: code that may have run already) */
    TR(1, "[hook] %s %s at %08x\n", k, g_defs[i].sym, fn);
    g_nhooks++;
    if (g_nhooks == NHOOK - NHOOK / 8) fprintf(stderr, "ppcx: the hook table is 7/8 full (%d of %d)\n", g_nhooks, NHOOK);
    if (getenv("PPCX_HOOKCOUNT")) fprintf(stderr, "[hooks] %d: %s %s\n", g_nhooks, k, g_defs[i].sym);
    return 0;
}
/* PPCX_HOOKADDR=hex,...: log calls of the functions at those guest addresses (CFM code, say), hooked
   once their code is there (checked at each hooked call: add a PPCX_HOOKLOG function called before) */
static u32 g_haddr[16]; static int g_nhaddr, g_haddr_def0;
static void hookaddr_try(void) {
    int k;
    for (k = 0; k < g_nhaddr; k++) {
        u32 a = g_haddr[k];
        if (!a || !mem_mapped(a, 4) || !ld32(a)) continue;
        {   int r = hook_at(g_haddr_def0 + k, a, "addr"); fprintf(stderr, "[hooklog] PPCX_HOOKADDR %08x (%08x): %s\n", a, ld32(a), r ? "not hooked" : "hooked"); }
        g_haddr[k] = 0;
    }
}
/* the image at text (key: its file name) has been mapped: hook what the tables name */
void hook_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    char k[64], *d; int i;
    snprintf(k, sizeof k, "%s", file);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    for (i = 0; i < g_ndefs; i++) {
        u32 v;
        if (strcmp(g_defs[i].lib, k) || (g_defs[i].want && !g_defs[i].want()) || !(v = lookup(ctx, g_defs[i].sym))) continue;
        hook_at(i, text + v, k);
    }
}

/* a guest function done by the host: its address (a host call and a blr). fn reads the arguments from the
   registers and leaves the result in r3; it returns to LR. For the function tables of plug-in
   interfaces the guest calls through (hidold.c). 0 when all NHFN are used. */
#define H_HFN 0x8000u
#define NHFN 256
static void (*g_hfn[NHFN])(cpu_t *); static int g_nhfn;
u32 guest_hostfn(void (*fn)(cpu_t *)) {
    u32 a; int i;
    pthread_mutex_lock(&g_code_lock);
    if (g_nhfn >= NHFN) { pthread_mutex_unlock(&g_code_lock); return 0; }
    i = g_nhfn++; g_hfn[i] = fn;
    pthread_mutex_unlock(&g_code_lock);
    a = code_alloc(2); st32(a, 0x04000000u | (H_HFN + (u32)i)); st32(a + 4, 0x4e800020u);
    return a;
}

/* host calls of this file; 0 when handled (c->pc set), -1 if not ours */
int guest_hostcall(cpu_t *c, u32 n) {
    if (n == H_GRET) { c->nest--; return 0; }
    if (n >= H_HFN && n < H_HFN + NHFN) { g_hfn[n - H_HFN](c); c->pc = c->lr; return 0; }
    if (n >= H_HOOK && n < H_HOOK + NHOOK) {
        int h = (int)(n - H_HOOK); const hook_def_t *d = &g_defs[g_hooks[h].def];
        u32 a0 = c->gpr[3];
        if (g_nhaddr) hookaddr_try();
        t_skip = 0; t_passthru = 0;
        t_cur = d;
        if (d->fix) d->fix(c);
        if (t_skip) { t_skip = 0; c->gpr[3] = t_skip_ret; c->pc = c->lr; return 0; }
        if (d->fixret && !t_passthru) {
            static u32 rstub[NHOOK];
            if (!t_hs) t_hs = calloc(1, sizeof *t_hs);
            if (t_hs->sp < 256) {
                if (!rstub[h]) { u32 a = code_alloc(2); st32(a, 0x04000000u | (H_HOOKRET + (u32)h)); st32(a + 4, 0x4e800020u); rstub[h] = a; }
                t_hs->lr[t_hs->sp] = c->lr; t_hs->a0[t_hs->sp] = a0; t_hs->id[t_hs->sp] = (u32)h; t_hs->sp++;
                c->lr = rstub[h];
            }
        }
        {   u32 w0 = g_hooks[h].w0, fn = g_hooks[h].fn;
            if (g_hooks[h].tramp) c->pc = g_hooks[h].tramp;
            else if (w0 == 0x429f0005u) { c->lr = fn + 4; c->pc = fn + 4; }   /* bcl 20,31,$+4 */
            else { s32 li = (s32)(w0 & 0x03fffffcu); if (li & 0x02000000) li -= 0x04000000; c->pc = ((w0 & 2) ? 0 : fn) + (u32)li; }
        }
        return 0;
    }
    if (n >= H_HOOKGO && n < H_HOOKGO + NHOOK) { c->pc = g_hooks[n - H_HOOKGO].fn + 4; return 0; }
    if (n >= H_HOOKRET && n < H_HOOKRET + NHOOK) {
        u32 lr, a0;
        if (!t_hs || !t_hs->sp) fatal(c, "hook return without a call");
        t_hs->sp--; lr = t_hs->lr[t_hs->sp]; a0 = t_hs->a0[t_hs->sp];
        t_cur = &g_defs[g_hooks[t_hs->id[t_hs->sp]].def];
        t_cur->fixret(c, a0);
        c->pc = lr;
        return 0;
    }
    return -1;
}

/* ================= the fixes (ported from liboah's oah_gtrace.h) ================= */

/* GetScriptManagerVariable(smKCHRCache = 38): 10.6 filled the KCHR cache when HIToolbox initialised the
   Script Manager's keyboard hooks; a program that asks before any HIToolbox call got NULL. Answer the
   current keyboard layout's KCHR data, as 10.6 did (Office 2004 reads it at launch). PPCX_NO_KCHRFIX=1. */
static void fixret_smvar(cpu_t *c, u32 sel) {
    static u32 getcur, getprop;
    u32 m = guest_scratch_mark(), klp, datap, kl, a[3];
    if (sel != 38 || c->gpr[3]) return;
    if (!getcur) { getcur = guest_sym("HIToolbox", "_KLGetCurrentKeyboardLayout"); getprop = guest_sym("HIToolbox", "_KLGetKeyboardLayoutProperty"); }
    if (!getcur || !getprop) return;
    klp = guest_scratch(4); datap = guest_scratch(4);
    a[0] = klp;
    if (!guest_call(c, getcur, 1, a) && (kl = ld32(klp))) {
        a[0] = kl; a[1] = 0 /* kKLKCHRData */; a[2] = datap;
        if (!guest_call(c, getprop, 3, a) && ld32(datap)) c->gpr[3] = ld32(datap);
    }
    guest_scratch_release(m);
}
static int want_kchrfix(void) { return !getenv("PPCX_NO_KCHRFIX"); }

/* ATS FOApplyEncoding fallback for MacHebrew PostScript Type 1 fonts whose /Encoding uses
   Adobe Hebrew glyph names (alefhebrew..tavhebrew, e.g. Fontbit Agas/Eleganti):
   10.6 QuickDraw StdText calls FOFindEncoding(font, Mac, smHebrew) + FOApplyEncoding, which
   returns glyph 0 (.notdef) for 0xE0..0xFA. Resolve via FOGetFontID + CGFontGetGlyphWithGlyphName.
   PPCX_NO_FOHEBFIX=1: off. */
static struct { u32 fo, enc; u16 g[27]; int init; } g_fo_scr[64];
static int g_fo_scr_n;
static __thread int t_in_fo;
static __thread u32 t_ff_fo, t_ff_plat, t_ff_scr;
static __thread u32 t_fa_fo, t_fa_enc, t_fa_in, t_fa_n, t_fa_out;
static __thread u32 t_fau_fo, t_fau_in, t_fau_n, t_fau_out;
static int want_fohebfix(void) { return !getenv("PPCX_NO_FOHEBFIX"); }
static void foheb_ensure(cpu_t *c, int idx) {
    static const char *const heb[27] = {
        "alefhebrew", "bethebrew", "gimelhebrew", "dalethebrew", "hehebrew",
        "vavhebrew", "zayinhebrew", "hethebrew", "tethebrew", "yodhebrew",
        "finalkafhebrew", "kafhebrew", "lamedhebrew", "finalmemhebrew", "memhebrew",
        "finalnunhebrew", "nunhebrew", "samekhhebrew", "ayinhebrew", "finalpehebrew",
        "pehebrew", "finaltsadihebrew", "tsadihebrew", "qofhebrew", "reshhebrew",
        "shinhebrew", "tavhebrew"
    };
    static u32 f_fid, f_cgf, f_gname, f_cgrel, f_cstr, f_rel;
    u32 r3 = c->gpr[3], a[3], m, gs, fid, cgf = 0, fp; int k;
    if (g_fo_scr[idx].init) return;
    if (!f_fid) {
        f_fid = guest_sym("ATS", "_FOGetFontID");
        f_cgf = guest_sym("CoreGraphics", "_CGFontCreateWithPlatformFont");
        f_gname = guest_sym("CoreGraphics", "_CGFontGetGlyphWithGlyphName");
        f_cgrel = guest_sym("CoreGraphics", "_CGFontRelease");
        f_cstr = guest_sym("CoreFoundation", "_CFStringCreateWithCString");
        f_rel = guest_sym("CoreFoundation", "_CFRelease");
    }
    g_fo_scr[idx].init = 1;
    if (!(f_fid && f_cgf && f_gname && f_cgrel && f_cstr && f_rel)) return;
    t_in_fo = 1;
    m = guest_scratch_mark();
    a[0] = g_fo_scr[idx].fo; fid = guest_call(c, f_fid, 1, a);
    fp = guest_scratch(4);
    if (fid && fp) {
        st32(fp, fid);
        a[0] = fp; cgf = guest_call(c, f_cgf, 1, a);
        if (cgf) {
            for (k = 0; k < 27; k++) {
                u32 pbuf = guest_scratch((u32)strlen(heb[k]) + 1);
                if (!pbuf) break;
                mem_copyout(pbuf, heb[k], strlen(heb[k]) + 1);
                a[0] = 0; a[1] = pbuf; a[2] = 0x0600u /* kCFStringEncodingASCII */;
                gs = guest_call(c, f_cstr, 3, a);
                if (gs) {
                    a[0] = cgf; a[1] = gs;
                    g_fo_scr[idx].g[k] = (u16)guest_call(c, f_gname, 2, a);
                    a[0] = gs; guest_call(c, f_rel, 1, a);
                }
            }
            a[0] = cgf; guest_call(c, f_cgrel, 1, a);
        }
    }
    guest_scratch_release(m);
    t_in_fo = 0;
    c->gpr[3] = r3;
}
static void fix_fofind(cpu_t *c) {
    if (t_in_fo) return;
    t_ff_fo = c->gpr[3]; t_ff_plat = c->gpr[4]; t_ff_scr = c->gpr[5];
}
static void fixret_fofind(cpu_t *c, u32 a0) {
    u32 enc; int i; (void)a0;
    if (t_in_fo || t_ff_plat != 1 || t_ff_scr != 5) return;
    enc = c->gpr[3];
    if ((s32)enc < 0) return;
    int n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++)
        if (g_fo_scr[i].fo == t_ff_fo && g_fo_scr[i].enc == enc) return;
    i = g_fo_scr_n < 64 ? g_fo_scr_n++ : (g_fo_scr_n++ & 63);
    memset(&g_fo_scr[i], 0, sizeof g_fo_scr[i]);
    g_fo_scr[i].fo = t_ff_fo; g_fo_scr[i].enc = enc;
}
static void fix_foapply(cpu_t *c) {
    if (t_in_fo) return;
    t_fa_fo = c->gpr[3]; t_fa_enc = c->gpr[4]; t_fa_in = c->gpr[6]; t_fa_n = c->gpr[7]; t_fa_out = c->gpr[8];
}
static void fixret_foapply(cpu_t *c, u32 a0) {
    int i, idx = -1, n; u32 r3 = c->gpr[3]; (void)a0;
    if (t_in_fo || (s32)r3 <= 0 || !t_fa_in || !t_fa_out || t_fa_n == 0 || t_fa_n > 4096) return;
    n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++) if (g_fo_scr[i].fo == t_fa_fo && g_fo_scr[i].enc == t_fa_enc) { idx = i; break; }
    if (idx < 0) return;
    for (i = 0; i < (int)t_fa_n; i++) {
        UInt8 b = ld8(t_fa_in + (u32)i);
        if (ld16(t_fa_out + 2 * (u32)i) == 0 && b >= 0xe0 && b <= 0xfa) break;
    }
    if (i == (int)t_fa_n) return;
    foheb_ensure(c, idx);
    for (; i < (int)t_fa_n; i++) {
        UInt8 b = ld8(t_fa_in + (u32)i);
        if (ld16(t_fa_out + 2 * (u32)i) == 0 && b >= 0xe0 && b <= 0xfa) {
            u16 g = g_fo_scr[idx].g[b - 0xe0];
            if (g) st16(t_fa_out + 2 * (u32)i, g);
        }
    }
}
/* ATSU callers (e.g. FreeHand MX Convert to Paths) decode MacHebrew bytes 0xE0..0xFA as MacRoman
   UniChars before calling FOApplyUnicodeEncoding; map missing .notdef glyphs to Adobe Hebrew. */
static void fix_foapplyu(cpu_t *c) {
    if (t_in_fo) return;
    t_fau_fo = c->gpr[3]; t_fau_in = c->gpr[8]; t_fau_n = c->gpr[9]; t_fau_out = c->gpr[10];
}
static void fixret_foapplyu(cpu_t *c, u32 a0) {
    static const u16 mr[27] = {
        0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb,
        0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4, 0xf8ff, 0x00d2,
        0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af, 0x02d8, 0x02d9
    };
    int i, k, idx = -1, n; u32 r3 = c->gpr[3]; (void)a0;
    if (t_in_fo || (s32)r3 <= 0 || !t_fau_in || !t_fau_out || t_fau_n == 0 || t_fau_n > 4096) return;
    n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++) if (g_fo_scr[i].fo == t_fau_fo) { idx = i; break; }
    if (idx < 0) return;
    for (i = 0; i < (int)t_fau_n; i++) {
        u16 u;
        if (ld16(t_fau_out + 2 * (u32)i) != 0) continue;
        u = ld16(t_fau_in + 2 * (u32)i);
        for (k = 0; k < 27; k++) if (mr[k] == u) break;
        if (k < 27) {
            foheb_ensure(c, idx);
            if (g_fo_scr[idx].g[k]) st16(t_fau_out + 2 * (u32)i, g_fo_scr[idx].g[k]);
        }
    }
}


/* Gestalt selectors from CarbonLazyValues. 10.6 CarbonCore installs most framework-owned selectors
   ('qtim' from QuickTime, 'qdrw' from QD, 'appr' and 'menu' from HIToolbox...) from the "Gestalt"
   dictionaries in the frameworks' Info.plists as collected by coreservicesd, which today describes
   macOS's own frameworks: Gestalt('qtim') answered gestaltUndefSelectorErr (AppleWorks 6: "requires
   QuickTime 3.0"). At the first Gestalt call every numeric selector the guest frameworks list that
   the guest does not know is added with its NewGestaltValue; a few function-valued ones get Snow
   Leopard's values, and 'scrx' becomes a selector function (INIT_ScriptHL, the Script Manager's
   keyboard hooks). From liboah (oah_gestalt_register_missing). PPCX_NO_GESTALTCLV=1 disables. */
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <dlfcn.h>
#include <CoreGraphics/CoreGraphics.h>
#include <pthread.h>
static CFDictionaryRef clv_gestalt(const char *plist) {
    CFDictionaryRef out = NULL;
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)plist, (CFIndex)strlen(plist), false);
    CFReadStreamRef rs = u ? CFReadStreamCreateWithFile(NULL, u) : NULL;
    if (rs && CFReadStreamOpen(rs)) {
        CFPropertyListRef pl = CFPropertyListCreateWithStream(NULL, rs, 0, kCFPropertyListImmutable, NULL, NULL);
        if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
            CFDictionaryRef clv = CFDictionaryGetValue(pl, CFSTR("CarbonLazyValues"));
            CFDictionaryRef ge = (clv && CFGetTypeID(clv) == CFDictionaryGetTypeID()) ? CFDictionaryGetValue(clv, CFSTR("Gestalt")) : NULL;
            if (ge && CFGetTypeID(ge) == CFDictionaryGetTypeID()) out = CFRetain(ge);
        }
        if (pl) CFRelease(pl);
        CFReadStreamClose(rs);
    }
    if (rs) CFRelease(rs);
    if (u) CFRelease(u);
    return out;
}
extern char g_root[];
/* the system in the root is Tiger (the Classic subsystem's), not Snow Leopard: fixes for what 10.6 dropped or changed don't apply */
int guest_tiger(void) {
    static int v = -1; char p[1100], b[2048]; int fd; ssize_t n = 0;
    if (v >= 0) return v;
    snprintf(p, sizeof p, "%s/System/Library/CoreServices/SystemVersion.plist", g_root);
    if ((fd = open(p, O_RDONLY)) >= 0) { n = read(fd, b, sizeof b - 1); close(fd); }
    b[n > 0 ? n : 0] = 0;
    return v = strstr(b, "<string>10.4") != 0;
}
static void gestalt_register_missing(cpu_t *c) {
    static int done;
    static const char *umbrellas[] = { "", "Carbon.framework/Versions/A/Frameworks/", "CoreServices.framework/Versions/A/Frameworks/",
                                       "ApplicationServices.framework/Versions/A/Frameworks/" };
    static const struct { const char *k; u32 v; } known[] = { { "otan", 0x33 }, { "scri", 0x1000 }, { "scr#", 7 }, { "kbd ", 0x25 } };
    char dir[2048], gp[2048], key[16];
    u32 fget, fnew, fsel, args[2], m, resp;
    int u, added = 0;
    if (done || guest_tiger() || getenv("PPCX_NO_GESTALTCLV")) return;
    fget = guest_sym("CarbonCore", "_Gestalt"); fnew = guest_sym("CarbonCore", "_NewGestaltValue"); fsel = guest_sym("CarbonCore", "_NewGestalt");
    if (!fget || !fnew) return;
    done = 1;
    m = guest_scratch_mark(); resp = guest_scratch(4);
    for (u = 0; u < 4; u++) {
        DIR *dp; struct dirent *de;
        snprintf(dir, sizeof dir, "%s/System/Library/Frameworks/%s", g_root, umbrellas[u]);
        if (!(dp = opendir(dir))) continue;
        while ((de = readdir(dp))) {
            CFDictionaryRef g; size_t nl = strlen(de->d_name); CFIndex i, cnt;
            if (nl < 11 || strcmp(de->d_name + nl - 10, ".framework")) continue;
            snprintf(gp, sizeof gp, "%s%s/Resources/Info.plist", dir, de->d_name);
            if (!(g = clv_gestalt(gp))) continue;
            cnt = CFDictionaryGetCount(g);
            if (cnt > 0 && cnt < 128) {
                const void *ks[128], *vs[128];
                CFDictionaryGetKeysAndValues(g, ks, vs);
                for (i = 0; i < cnt; i++) {
                    u32 sel, err; SInt64 v = 0;
                    if (CFGetTypeID(ks[i]) != CFStringGetTypeID() || !CFStringGetCString(ks[i], key, sizeof key, kCFStringEncodingMacRoman) || strlen(key) != 4) continue;
                    sel = (u32)(u8)key[0] << 24 | (u32)(u8)key[1] << 16 | (u32)(u8)key[2] << 8 | (u8)key[3];
                    args[0] = sel; args[1] = resp;
                    if ((short)guest_call(c, fget, 2, args) != -5551) continue;   /* already known */
                    if (CFGetTypeID(vs[i]) == CFStringGetTypeID()) {
                        char fn[128], *endp; u32 kk; int found = 0;
                        if (!CFStringGetCString(vs[i], fn, sizeof fn, kCFStringEncodingUTF8)) continue;
                        v = strtoll(fn, &endp, 0);
                        if (*endp || !*fn) {
                            for (kk = 0; kk < sizeof known / sizeof *known; kk++) if (!strcmp(known[kk].k, key)) { v = known[kk].v; found = 1; }
                            if (!found) {
                                u32 fp;
                                if (!strcmp(key, "scrx") && fsel && (fp = guest_sym("HIToolbox", "_INIT_ScriptHL"))) {
                                    args[0] = sel; args[1] = fp; guest_call(c, fsel, 2, args); added++;
                                }
                                continue;
                            }
                        }
                    } else if (CFGetTypeID(vs[i]) == CFNumberGetTypeID()) CFNumberGetValue(vs[i], kCFNumberSInt64Type, &v);
                    else continue;
                    args[0] = sel; args[1] = (u32)(s32)v;
                    err = guest_call(c, fnew, 2, args);
                    TR(1, "[gestalt] '%s' = %#x (%s) -> %d\n", key, (unsigned)v, de->d_name, (int)(short)err);
                    added++;
                }
            }
            CFRelease(g);
        }
        closedir(dp);
    }
    {   /* Gestalt('cput') (gestaltNativeCPUtype) came out 0x100, which names no PowerPC model: AppleWorks 6's
           Installer VISE said "The software to be installed requires a PowerPC CPU, which this computer does not
           have". A G4 (0x10C, gestaltCPUG4), as the processor the guest is told of (hw.cpusubtype 7400, AltiVec)
           and as Snow Leopard on a G4 answers. PPCX_NO_CPUTFIX=1: as it comes. */
        u32 frep = guest_sym("CarbonCore", "_ReplaceGestaltValue"), cur;
        args[0] = 'cput'; args[1] = resp;
        if (frep && !getenv("PPCX_NO_CPUTFIX") && !(short)guest_call(c, fget, 2, args) && (cur = ld32(resp)) < 0x101) {
            args[0] = 'cput'; args[1] = 0x10C; guest_call(c, frep, 2, args);
            TR(1, "[gestalt] 'cput' %#x -> 0x10c\n", cur);
        }
    }
    guest_scratch_release(m);
    TR(1, "[gestalt] added %d selector(s) from the guest frameworks' CarbonLazyValues\n", added);
}
static void fix_gestalt(cpu_t *c) {
    u32 r3 = c->gpr[3], r4 = c->gpr[4];
    gestalt_register_missing(c);
    c->gpr[3] = r3; c->gpr[4] = r4;
}

/* The front process. The guest Process Manager's GetFrontProcess (and HIServices' _GetFrontUIProcess,
   which FindWindow's menu-bar test calls on every null event) go through a Launch Services port that
   does not work here: the answer was procNotFound, HIToolbox took the app for a background one and
   turned every click into an activation click (the mouse-down never reached the app). Answer from
   the window server's front process (native serial numbers, as GetCurrentProcess gives the guest),
   kept for 50 ms (Vue 5's idle loop asks ~1500 times a second). PPCX_NO_FRONTFIX=1 disables. */
static int self_psn(u32 *self) {
    static int (*getcur)(u32 *); static u32 me[2];
    if (!getcur) *(void **)&getcur = dlsym(RTLD_DEFAULT, "SLPSGetCurrentProcess");
    if (getcur && !me[1]) getcur(me);
    self[0] = me[0]; self[1] = me[1];
    return me[1] != 0;
}
static int front_psn(u32 *f) {
    static int (*getfront)(u32 *); static u32 lf[2]; static double at; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    double now = CFAbsoluteTimeGetCurrent(); int ok = 1;
    if (!getfront) *(void **)&getfront = dlsym(RTLD_DEFAULT, "_SLPSGetFrontProcess");   /* asks the server (the plain one answers from a cache) */
    pthread_mutex_lock(&mu);
    if (!(lf[1] && now >= at && now - at < 0.05)) {
        u32 g[2] = { 0, 0 };
        if (!getfront || getfront(g) || !g[1]) ok = 0;
        else { lf[0] = g[0]; lf[1] = g[1]; at = now; }
    }
    f[0] = lf[0]; f[1] = lf[1];
    pthread_mutex_unlock(&mu);
    return ok;
}
/* 1 when this process is the window server's front process (0 not, -1 unknown) */
int guest_is_front(void) { u32 me[2], f[2]; if (!self_psn(me) || !front_psn(f)) return -1; return me[0] == f[0] && me[1] == f[1]; }
static int want_frontfix(void) { return !getenv("PPCX_NO_FRONTFIX"); }
static void fix_frontproc(cpu_t *c) {            /* (ProcessSerialNumber *) */
    u32 psn = c->gpr[3], f[2];
    if (!psn || !mem_mapped(psn, 8) || !front_psn(f)) return;   /* the guest's own code */
    st32(psn, f[0]); st32(psn + 4, f[1]);
    hook_skip(0);
}
/* ShowHideProcess(const PSN *, Boolean visible) on ourselves (Cmd-H, the app menu's Hide): the windows go out
   natively (cgs.c); another process's goes to the native call on a helper thread (Launch Services may be
   waiting on this app). PPCX_NO_APPHIDE=1 leaves it to the guest. */
void cgs_app_hide(int hide);
static int want_apphide(void) { return !getenv("PPCX_NO_APPHIDE"); }
static void *showhide_thread(void *a) {
    u32 *p = a; int (*shp)(const u32 *, unsigned char); *(void **)&shp = dlsym(RTLD_DEFAULT, "ShowHideProcess");
    if (shp) shp(p, (unsigned char)p[2]);
    free(p); return 0;
}
static void fix_showhideprocess(cpu_t *c) {
    u32 psn = c->gpr[3], vis = c->gpr[4] & 0xff, p[2], me[2];
    if (!psn || !mem_mapped(psn, 8)) return;
    p[0] = ld32(psn); p[1] = ld32(psn + 4);
    if ((p[0] == 0 && p[1] == 2) || (self_psn(me) && p[0] == me[0] && p[1] == me[1])) { cgs_app_hide(!vis); hook_skip(0); return; }
    {   u32 *a = malloc(3 * sizeof *a); pthread_t th;
        if (a) { a[0] = p[0]; a[1] = p[1]; a[2] = vis; if (!pthread_create(&th, 0, showhide_thread, a)) pthread_detach(th); else free(a); } }
    hook_skip(0);
}
/* TransformProcessType(const PSN *, ProcessApplicationTransformState) of this process (a menu bar app's "Show in
   Dock" / "Hide from Dock": 1 foreground, 4 UI element): the guest's Process Manager answered -600; done natively,
   with the native NSApplication's activation policy (appkit.c), so the Dock icon comes and goes. Another process's
   goes to the native call. PPCX_NO_TRANSFORMFIX=1 leaves it to the guest. */
static int want_transformfix(void) { return !getenv("PPCX_NO_TRANSFORMFIX"); }
static void fix_transformprocess(cpu_t *c) {
    u32 psn = c->gpr[3], st = c->gpr[4], p[2], me[2]; int (*tpt)(const u32 *, u32); int r;
    if (!psn || !mem_mapped(psn, 8)) return;
    p[0] = ld32(psn); p[1] = ld32(psn + 4);
    *(void **)&tpt = dlsym(RTLD_DEFAULT, "TransformProcessType");
    if (!tpt) return;
    if ((p[0] == 0 && p[1] == 2) || (self_psn(me) && p[0] == me[0] && p[1] == me[1])) {
        extern void appkit_set_ui_element(int);
        u32 cur[2] = { 0, 2 };
        r = tpt(cur, st);
        if (st == 1 || st == 4) appkit_set_ui_element(st == 4);
        TR(1, "[pm] TransformProcessType %u (this process) -> %d\n", st, r);
        hook_skip(r == -50 ? 0 : (u32)r);   /* (-50: already so) */
        return;
    }
    r = tpt(p, st);
    hook_skip((u32)r);
}
/* SameProcess(const PSN *, const PSN *, Boolean *): compared directly, kCurrentProcess standing for
   our own (the guest's way sets up the same failing port every call). PPCX_NO_SAMEPROCFIX=1 disables. */
static int want_sameprocfix(void) { return !getenv("PPCX_NO_SAMEPROCFIX"); }
static void fix_sameprocess(cpu_t *c) {
    u32 a[2], b[2], me[2];
    if (!c->gpr[3] || !c->gpr[4] || !c->gpr[5]) return;
    a[0] = ld32(c->gpr[3]); a[1] = ld32(c->gpr[3] + 4);
    b[0] = ld32(c->gpr[4]); b[1] = ld32(c->gpr[4] + 4);
    if ((a[0] == 0 && a[1] == 2) || (b[0] == 0 && b[1] == 2)) {
        if (!self_psn(me)) return;
        if (a[0] == 0 && a[1] == 2) { a[0] = me[0]; a[1] = me[1]; }
        if (b[0] == 0 && b[1] == 2) { b[0] = me[0]; b[1] = me[1]; }
    }
    st8(c->gpr[5], a[0] == b[0] && a[1] == b[1]);
    hook_skip(0);
}

/* macOS 26+: the system's menu bar (AppKit's, appkit.c) is 30 points high, more with a camera housing;
   with 10.6's 22 the tops of the guest's windows and menus went under it. GetMBarHeight and
   GetThemeMenuBarHeight (HIToolbox's own source: the bar window's bounds and the title rects menus drop
   from) answer the real height. PPCX_MB_GUESTHEIGHT=1 keeps the guest's. */
extern volatile int g_appkit_on;
int appkit_menubar_height(void);
static int menubar_height(void) { static int h; if (!h) { int v = appkit_menubar_height(); h = v >= 22 && v <= 80 ? v : 30; } return h; }
static int want_mbarh(void) { return !getenv("PPCX_MB_GUESTHEIGHT") && !getenv("PPCX_NOAPPKIT") && !getenv("PPCX_MB_WINDOW"); }
static void fixret_mbarh(cpu_t *c, u32 a0) {
    (void)a0;
    if (!g_appkit_on) return;
    if ((s16)c->gpr[3] > 0 && (s16)c->gpr[3] < menubar_height()) c->gpr[3] = (u32)menubar_height();
}
static void fixret_themembh(cpu_t *c, u32 a0) {   /* (SInt16 *out) */
    s16 v;
    if (!g_appkit_on || c->gpr[3] || !a0 || !mem_mapped(a0, 2)) return;
    v = (s16)ld16(a0);
    if (v > 0 && v < menubar_height()) st16(a0, (u16)menubar_height());
}
/* A window an app places just under 10.6's bar from its own numbers (AppleWorks' button bar, Adobe
   CS2's palettes) is shown with its structure top inside today's bar: it is moved down to sit under
   it, unless it is about as tall as the screen. Desktop, help, sheet, overlay, sheet-alert and drawer
   windows are left alone (liboah oah_mbar_nudge). PPCX_NO_MBARNUDGE=1 disables. */
static void mbar_nudge(cpu_t *c, u32 w) {
    static u32 gb, mv, gc; static unsigned scrh;
    u32 a[3], m, p, cls; s16 top, left, bottom; int H;
    if (!w || !g_appkit_on || (H = menubar_height()) <= 22) return;
    if (!gb) { gb = guest_sym("HIToolbox", "_GetWindowBounds"); mv = guest_sym("HIToolbox", "_MoveWindowStructure"); gc = guest_sym("HIToolbox", "_GetWindowClass"); }
    if (!gb || !mv || !gc) return;
    m = guest_scratch_mark(); p = guest_scratch(16);
    a[0] = w; a[1] = p;
    if (guest_call(c, gc, 2, a)) goto out;
    cls = ld32(p);
    if (cls == 7 || cls == 10 || cls == 11 || cls == 14 || cls == 15 || cls == 20) goto out;
    a[0] = w; a[1] = 32 /* kWindowStructureRgn */; a[2] = p;
    if (guest_call(c, gb, 3, a)) goto out;
    top = (s16)ld16(p); left = (s16)ld16(p + 2); bottom = (s16)ld16(p + 4);
    if (top < 1 || top >= H) goto out;
    if (!scrh) { size_t hh = CGDisplayPixelsHigh(CGMainDisplayID()); scrh = hh ? (unsigned)hh : 768; }
    if (bottom - top >= (int)scrh - H) goto out;
    a[0] = w; a[1] = (u32)(int)left; a[2] = (u32)H;
    guest_call(c, mv, 3, a);
    TR(1, "[mbar] window %08x (class %u) structure top %d under the %d-point menu bar: moved\n", w, cls, top, H);
out:
    guest_scratch_release(m);
}
static int want_mbarnudge(void) { return want_mbarh() && !getenv("PPCX_NO_MBARNUDGE"); }
static void fix_showwin_mbar(cpu_t *c) { u32 r3 = c->gpr[3], r4 = c->gpr[4], r5 = c->gpr[5]; mbar_nudge(c, r3); c->gpr[3] = r3; c->gpr[4] = r4; c->gpr[5] = r5; }
void appkit_host_menubar(int hide);
static void fix_hidembar(cpu_t *c) { (void)c; if (g_appkit_on) appkit_host_menubar(1); }
static void fix_showmbar(cpu_t *c) { (void)c; if (g_appkit_on) appkit_host_menubar(0); }
void appkit_set_ui_mode(u32 mode, u32 opts);
static void fix_setuimode(cpu_t *c) { if (g_appkit_on || g_blue) appkit_set_ui_mode(c->gpr[3], c->gpr[4]); }
static void fix_showhide_mbar(cpu_t *c) { u32 r3 = c->gpr[3], r4 = c->gpr[4]; if (r4 & 0xff) mbar_nudge(c, r3); c->gpr[3] = r3; c->gpr[4] = r4; }
static void fix_transwin_mbar(cpu_t *c) {
    u32 r[6], i; for (i = 0; i < 6; i++) r[i] = c->gpr[3 + i];
    if (r[2] == 1 /* kWindowShowTransitionAction */) mbar_nudge(c, r[0]);
    for (i = 0; i < 6; i++) c->gpr[3 + i] = r[i];
}

/* au.c: output AudioUnits played natively */
int au_on(void); void au_fix_hwget(cpu_t *), au_fix_hwinfo(cpu_t *), au_fix_devget(cpu_t *), au_fix_devinfo(cpu_t *), au_fix_devset(cpu_t *),
    au_fix_objhas(cpu_t *), au_fix_objsettable(cpu_t *), au_fix_objsize(cpu_t *), au_fix_objget(cpu_t *), au_fix_objset(cpu_t *), au_fix_objlistener(cpu_t *),
    au_fix_devlis_add(cpu_t *), au_fix_devlis_remove(cpu_t *), au_fix_objlis_add(cpu_t *), au_fix_objlis_remove(cpu_t *);
int au_halio_on(void); void au_fix_dev_addio(cpu_t *), au_fix_dev_createio(cpu_t *), au_fix_dev_removeio(cpu_t *), au_fix_dev_start(cpu_t *), au_fix_dev_stop(cpu_t *);
void au_fix_getprop_save(cpu_t *), au_fix_getinfo_save(cpu_t *), au_ret_getprop(cpu_t *, u32);
void au_fix_addnotify(cpu_t *c), au_fix_rmnotify(cpu_t *c);
void au_fix_render(cpu_t *c), au_fix_getprop(cpu_t *c), au_fix_setprop(cpu_t *c), au_fix_setparam(cpu_t *c), au_fix_start(cpu_t *c), au_fix_stop(cpu_t *c), au_fix_close(cpu_t *c);

/* cvl.c: CVDisplayLink */
int cvl_on(void); void cvl_fix_create_display(cpu_t *), cvl_fix_create_active(cpu_t *), cvl_fix_create_displays(cpu_t *), cvl_fix_create_glmask(cpu_t *),
    cvl_fix_retain(cpu_t *), cvl_fix_release(cpu_t *), cvl_fix_setcallback(cpu_t *), cvl_fix_start(cpu_t *), cvl_fix_stop(cpu_t *), cvl_fix_isrunning(cpu_t *),
    cvl_fix_ok(cpu_t *), cvl_fix_setdisplay(cpu_t *), cvl_fix_getdisplay(cpu_t *), cvl_fix_period(cpu_t *), cvl_fix_latency(cpu_t *),
    cvl_fix_actualperiod(cpu_t *), cvl_fix_gettime(cpu_t *), cvl_fix_translate(cpu_t *);

int snd_on(void); void snd_fix_new(cpu_t *), snd_fix_dispose(cpu_t *), snd_fix_docmd(cpu_t *), snd_fix_doimm(cpu_t *), snd_fix_status(cpu_t *),
    snd_fix_play(cpu_t *), snd_fix_compinfo(cpu_t *), snd_fix_sysbeep(cpu_t *);

int midi_on(void); void midi_fix_CLIENTCREATE(cpu_t *), midi_fix_CLIENTDISPOSE(cpu_t *), midi_fix_INPORT(cpu_t *), midi_fix_OUTPORT(cpu_t *), midi_fix_PORTDISPOSE(cpu_t *), midi_fix_CONNECT(cpu_t *), midi_fix_DISCONNECT(cpu_t *), midi_fix_NDEV(cpu_t *), midi_fix_DEV(cpu_t *), midi_fix_DEV_NENT(cpu_t *), midi_fix_DEV_ENT(cpu_t *), midi_fix_ENT_NSRC(cpu_t *), midi_fix_ENT_SRC(cpu_t *), midi_fix_ENT_NDST(cpu_t *), midi_fix_ENT_DST(cpu_t *), midi_fix_ENT_DEV(cpu_t *), midi_fix_NSRC(cpu_t *), midi_fix_SRC(cpu_t *), midi_fix_NDST(cpu_t *), midi_fix_DST(cpu_t *), midi_fix_EP_ENT(cpu_t *), midi_fix_DSTCREATE(cpu_t *), midi_fix_SRCCREATE(cpu_t *), midi_fix_EPDISPOSE(cpu_t *), midi_fix_NEXT(cpu_t *), midi_fix_EXT(cpu_t *), midi_fix_GETINT(cpu_t *), midi_fix_SETINT(cpu_t *), midi_fix_GETSTR(cpu_t *), midi_fix_SETSTR(cpu_t *), midi_fix_GETDATA(cpu_t *), midi_fix_GETDICT(cpu_t *), midi_fix_GETPROPS(cpu_t *), midi_fix_FINDUID(cpu_t *), midi_fix_SEND(cpu_t *), midi_fix_SYSEX(cpu_t *), midi_fix_RECEIVED(cpu_t *), midi_fix_FLUSH(cpu_t *), midi_fix_RESTART(cpu_t *), midi_fix_GETREFCONS(cpu_t *), midi_fix_SETREFCONS(cpu_t *), midi_fix_THRUCREATE(cpu_t *), midi_fix_THRUDISPOSE(cpu_t *), midi_fix_THRUGET(cpu_t *), midi_fix_THRUSET(cpu_t *), midi_fix_THRUFIND(cpu_t *);

int gexc_on(void); void gexc_fix_thr_set(cpu_t *), gexc_fix_task_set(cpu_t *), gexc_fix_thr_get(cpu_t *), gexc_fix_task_get(cpu_t *), gexc_fix_thr_swap(cpu_t *), gexc_fix_task_swap(cpu_t *);

int fse_on(void); void fse_fix_SETQUEUE(cpu_t *), fse_fix_CREATE(cpu_t *), fse_fix_SCHEDULE(cpu_t *), fse_fix_UNSCHEDULE(cpu_t *), fse_fix_START(cpu_t *), fse_fix_STOP(cpu_t *), fse_fix_INVALIDATE(cpu_t *), fse_fix_RELEASE(cpu_t *), fse_fix_RETAIN(cpu_t *), fse_fix_LATEST(cpu_t *), fse_fix_CURRENT(cpu_t *), fse_fix_PATHS(cpu_t *), fse_fix_FLUSHSYNC(cpu_t *), fse_fix_FLUSHASYNC(cpu_t *), fse_fix_DEVICE(cpu_t *), fse_fix_DESCR(cpu_t *), fse_fix_SHOW(cpu_t *);

int unote_on(void); void unote_fix_notice(cpu_t *), unote_fix_alert(cpu_t *);
void svc_un_create(cpu_t *), svc_un_receive(cpu_t *), svc_un_respdict(cpu_t *), svc_un_respvalue(cpu_t *), svc_un_cancel(cpu_t *), svc_un_update(cpu_t *), svc_un_rlsource(cpu_t *);
int ctime_on(void); void ctime_fix_uptime(cpu_t *), ctime_fix_ident(cpu_t *), ctime_fix_abs2dur(cpu_t *), ctime_fix_dur2abs(cpu_t *), ctime_fix_deltans(cpu_t *), ctime_fix_deltadur(cpu_t *), ctime_fix_microseconds(cpu_t *), div_fix_udivmoddi4(cpu_t *), div_fix_udivdi3(cpu_t *), div_fix_umoddi3(cpu_t *), div_fix_divdi3(cpu_t *), div_fix_moddi3(cpu_t *);
int dns_on(void); void dns_fix_copy(cpu_t *), dns_fix_free(cpu_t *);
int ae_self_on(void); void ae_fix_sendmessage(cpu_t *);
/* bootstrap_look_up2(bp, name, *sp, pid, instance, flags): BOOTSTRAP_PRIVILEGED_SERVER (8) has libSystem check the
   reply's audit trailer for a root server, and the reply comes from this process (our uid): the port was
   dropped. CarbonCore's ServerControl asks so for coreservicesd (Behistun's agent runs as the user), and
   with no session every system service was missing (shared file lists: no sidebar, no volumes to browse).
   The agent (task broker, mach.c; root to itself, sys.c) shares its universe with the clients.
   PPCX_NO_CORESERVICESD=1: no session (each process alone, as before). */
/* CIconStorageEntry::Unload(entry, flag, CFArrayRef *deferred): an entry with a cached CGImage (flag
   0x40000000 at +8, _ISSetCachedCGImageRef) hands its images to *deferred to be released later, and
   SetIconFamilyPtr passes no array: TextWrangler crashed closing its Preferences (a store through NULL).
   With no array the images are released at once. */
static int is_unload_on(void) { return !getenv("PPCX_NO_ISUNLOAD_FIX"); }
static void is_fix_unload(cpu_t *c) { if (!c->gpr[5] && c->gpr[3]) st32(c->gpr[3] + 8, ld32(c->gpr[3] + 8) & ~0x40000000u); }
/* PPCX_UNIVLOG=1: ServerControl universe locking (coreservicesd) */
static int univ_log_on(void) { return getenv("PPCX_UNIVLOG") != 0; }
static void univ_log(cpu_t *c, const char *w) {
    const char *guest_where(u32, char *, int); char b1[96], b2[96]; u32 sp = ld32(c->gpr[1]), l2 = sp ? ld32(sp + 8) : 0;
    fprintf(stderr, "[univ] %s r3 %08x r4 %08x thread %p lr %s < %s\n", w, c->gpr[3], c->gpr[4], (void *)pthread_self(), guest_where(c->lr, b1, sizeof b1), guest_where(l2, b2, sizeof b2));
}
static void univ_log_acq(cpu_t *c) { univ_log(c, "acquire+lock"); }
static void univ_log_rel(cpu_t *c) { univ_log(c, "unlock+release"); }
static void univ_log_sys(cpu_t *c) { univ_log(c, "system universe lock"); }
static int bs_priv_on(void) { return !getenv("PPCX_NO_CORESERVICESD") && !getenv("OAH_AGENT"); }   /* (apps: Behistun's agents stay alone, as before - the guest fontd joined and every app waited on it) */
/* scCreateSystemService(Version)(name, ...): Launch Services stays local (its own database in this process,
   as without the session): the agent's has none of the system's types (every UTI came back dyn.*, and the
   Pasteboard Manager found no flavor) */
static void sc_fix_create(cpu_t *c) {
    const char *n = c->gpr[3] ? (const char *)GPTR(c->gpr[3]) : "";
    TR(1, "[sc] service \"%s\"\n", n);
    if ((!strcmp(n, "LaunchServices") || !strcmp(n, "LaunchApplicationServices")) && !getenv("PPCX_LS_SERVER")) hook_skip(0);
}
/* _LSDatabaseNeedsUpdate(db): the database's generation against the seed the LaunchServices server keeps. With
   the database our own (no server), the two never match: every LS call (98 in xACT's launch) made a new
   database and registered CoreTypes into it again, 65 ms each, and the open panels' folder lists waited on
   it for half a minute. Ours is current. PPCX_NO_LSKEEP: as before. */
/* PPCX_HEAPRING=1: the guest's malloc/calloc/realloc results and frees (and their malloc_zone_ forms) go into a
   ring in memory - address, size or argument, caller, thread - for the SIGUSR2 dump (prof.c): who freed a block
   a hung thread still waits in, without the timing change of printing each call */
#define HR_N (1u << 20)
typedef struct { u32 op, ptr, arg, lr, th, seq; } hr_t;
static hr_t *g_heap_ring; static u32 g_heap_ring_seq;
static __thread u32 t_hr_lr;
static int heap_ring_on(void) { return getenv("PPCX_HEAPRING") != 0; }
static void hr_put(u32 op, u32 ptr, u32 arg, u32 lr, u32 th) {
    u32 s = __atomic_fetch_add(&g_heap_ring_seq, 1, __ATOMIC_RELAXED); hr_t *e;
    if (!g_heap_ring && !(g_heap_ring = calloc(HR_N, sizeof *g_heap_ring))) return;
    e = &g_heap_ring[s & (HR_N - 1)]; e->op = op; e->ptr = ptr; e->arg = arg; e->lr = lr; e->th = th; e->seq = s + 1;
}
static void hr_free(cpu_t *c) { hr_put('F', c->gpr[3], 0, c->lr, c->thread_port); }
static void hr_zfree(cpu_t *c) { hr_put('F', c->gpr[4], 0, c->lr, c->thread_port); }
static void hr_alloc_in(cpu_t *c) { t_hr_lr = c->lr; }
static void hr_alloc_ret(cpu_t *c, u32 a0) { hr_put('A', c->gpr[3], a0, t_hr_lr, c->thread_port); }
/* every entry about addresses near a (the blocks from a - 0x400 up to a): oldest first */
void heapring_dump(FILE *o, u32 a) {
    const char *guest_where(u32 a, char *buf, int n); u32 s, end = g_heap_ring_seq, n = 0; char w[96];
    if (!g_heap_ring) return;
    for (s = end > HR_N ? end - HR_N : 0; s < end; s++) {
        hr_t *e = &g_heap_ring[s & (HR_N - 1)];
        if (e->seq != s + 1 || e->ptr > a || e->ptr + 0x400 < a) continue;
        if (n++ < 400) fprintf(o, "[heap] #%u %c %08x arg %x thread %#x by %s\n", s, (int)e->op, e->ptr, e->arg, e->th, guest_where(e->lr, w, sizeof w));
    }
}
static int ls_keep_on(void) { return !getenv("PPCX_LS_SERVER") && !getenv("OAH_AGENT") && !getenv("PPCX_NO_LSKEEP"); }
static void ls_fix_needsupdate(cpu_t *c) { (void)c; hook_skip(0); }
void vol_touch_all(cpu_t *c);                      /* (bridge.c: every volume known before one is found by its name) */
static void vol_fix_byname(cpu_t *c) { vol_touch_all(c); }
/* (bp, name, *sp, pid, instance, flags). Behistun's agents keep the flag (they stay out of the coreservicesd session),
   except for the distributed-notification server: with the 10.6 distnoted agent loaded, CoreFoundation's client in the
   translated fontd asked for it privileged, got 1100 (BOOTSTRAP_NOT_PRIVILEGED: the reply is ours, not root's) and
   trapped, and every PowerPC app then waited on fonts. PPCX_NO_DNPRIV=1: the agents keep it there too. */
static int bs_lookup2_on(void) { return bs_priv_on() || !getenv("PPCX_NO_DNPRIV"); }
static __thread u32 t_bs2[3];                       /* (bp, name, *sp) of the call */
static void bs_fix_lookup2(cpu_t *c) {
    t_bs2[0] = c->gpr[3]; t_bs2[1] = c->gpr[4]; t_bs2[2] = c->gpr[5];
    if (!bs_priv_on()) {
        const char *n = c->gpr[4] ? (const char *)GPTR(c->gpr[4]) : "";
        if (getenv("PPCX_NO_DNPRIV") || strncmp(n, "com.apple.distributed_notifications", 35)) return;
    }
    c->gpr[8] &= ~8u;
}
/* An answer of 1100 (BOOTSTRAP_NOT_PRIVILEGED) all the same: CoreFoundation traps on it in
   __CFXNotificationSendToServer (the distributed-notification server, asked for at the first observer) - the
   translated fontworker died so in 19 of its 118 starts on GG, coreservicesd once at a login (exit -5), with the
   flag cleared above (launchd answering so while the name's agent is being started for this session, it seems).
   That name (10.6's distnoted ran as root: found) is asked for again with bootstrap_look_up, which asks for no
   privilege. PPCX_NO_LOOKUPRETRY=1: as before. */
static void bs_ret_lookup2(cpu_t *c, u32 a0) {
    static u32 f;
    u32 a[3];
    (void)a0;
    if (c->gpr[3] != 1100 || getenv("PPCX_NO_LOOKUPRETRY") || !t_bs2[1] || !t_bs2[2]) return;
    if (strncmp((const char *)GPTR(t_bs2[1]), "com.apple.distributed_notifications", 35)) return;   /* (only there: 10.6 answers 1100 for a per-user server - the pasteboard's - and callers fall back on it) */
    if (!f) f = guest_sym("libSystem.B.dylib", "_bootstrap_look_up");
    if (!f) return;
    a[0] = t_bs2[0]; a[1] = t_bs2[1]; a[2] = t_bs2[2];
    c->gpr[3] = guest_call(c, f, 3, a);
    fprintf(stderr, "ppcx: bootstrap_look_up2(\"%s\") was refused (not privileged): bootstrap_look_up -> %d\n", (const char *)GPTR(t_bs2[1]), (int)c->gpr[3]);
}
int ls_on(void); void ls_fix_openfromrefspec(cpu_t *), ls_fix_openfsref(cpu_t *), ls_fix_launchapp(cpu_t *), ls_fix_aecreatedesc(cpu_t *);
void ae_fix_processae(cpu_t *); int uti_on(void); void uti_fix_status(cpu_t *), uti_ret_status(cpu_t *, u32); void uti_fix_dynfile(cpu_t *), uti_ret_dynfile(cpu_t *, u32); void sem_fix_rwlock(cpu_t *); void dns_fix_getaddrinfo(cpu_t *), dns_ret_getaddrinfo(cpu_t *, u32), dns_fix_getaddrinfo_async(cpu_t *), dns_fix_gethostbyname(cpu_t *), dns_fix_gethostbyname2(cpu_t *); void dns_fix_getnameinfo(cpu_t *), dns_ret_getnameinfo(cpu_t *, u32); void uti_fix_tag(cpu_t *), uti_fix_id(cpu_t *), uti_fix_allids(cpu_t *), uti_fix_conforms(cpu_t *), uti_fix_desc(cpu_t *), uti_fix_decl(cpu_t *), uti_fix_alltags(cpu_t *);
void uti_ret_tag(cpu_t *, u32), uti_ret_id(cpu_t *, u32), uti_ret_allids(cpu_t *, u32), uti_ret_conforms(cpu_t *, u32), uti_ret_desc(cpu_t *, u32), uti_ret_decl(cpu_t *, u32), uti_ret_alltags(cpu_t *, u32);
void mach_fix_iomasterport(cpu_t *), mach_fix_ioaddinterest(cpu_t *), mach_fix_iosyspower(cpu_t *);
int svcm_on(void); void svcm_fix_entries(cpu_t *), svcm_fix_perform(cpu_t *);
int clip_on(void); void clip_fix_setkeeper(cpu_t *), clip_fix_getpid(cpu_t *), clip_fix_resolvelocal(cpu_t *), clip_fix_declare(cpu_t *), clip_fix_sendaction(cpu_t *);
void clip_fixret_declare(cpu_t *, u32), clip_fixret_sendaction(cpu_t *, u32); int clip_want_eagertext(void);

/* svc.c */
int svc_tls_on(void); void svc_tls_ANYROOT(cpu_t *), svc_tls_BOOL1(cpu_t *), svc_tls_BOOL2(cpu_t *), svc_tls_BUFFERED(cpu_t *), svc_tls_CLOSE(cpu_t *), svc_tls_COPYTRUST(cpu_t *), svc_tls_DISPOSE(cpu_t *), svc_tls_EXPCERTS(cpu_t *), svc_tls_EXPROOTS(cpu_t *), svc_tls_GETCIPH(cpu_t *), svc_tls_GETCONN(cpu_t *), svc_tls_GETNEGPROTO(cpu_t *), svc_tls_GETPEERID(cpu_t *), svc_tls_GETPEERNAME(cpu_t *), svc_tls_GETPEERNAMELEN(cpu_t *), svc_tls_GETPROTO(cpu_t *), svc_tls_GETPROTOEN(cpu_t *), svc_tls_GETVERIFY(cpu_t *), svc_tls_HANDSHAKE(cpu_t *), svc_tls_NEGCIPH(cpu_t *), svc_tls_NEW(cpu_t *), svc_tls_NUMCIPH(cpu_t *), svc_tls_OK(cpu_t *), svc_tls_OPTION(cpu_t *), svc_tls_PEERCERTS(cpu_t *), svc_tls_READ(cpu_t *), svc_tls_SETCONN(cpu_t *), svc_tls_SETIO(cpu_t *), svc_tls_SETPEERID(cpu_t *), svc_tls_SETPEERNAME(cpu_t *), svc_tls_SETPROTO(cpu_t *), svc_tls_SETVERIFY(cpu_t *), svc_tls_STATE(cpu_t *), svc_tls_UNIMPL(cpu_t *), svc_tls_WRITE(cpu_t *), svc_tls_ZERO1(cpu_t *), svc_tls_ZERO123(cpu_t *), svc_tls_SETCERT(cpu_t *);
int svc_cs_on(void); void svc_cs_GETBYAVID(cpu_t *), svc_cs_GETSYS(cpu_t *);
int svc_dev_on(void); void svc_bt_AVAIL(cpu_t *), svc_bt_NHID(cpu_t *), svc_ff_NOIF(cpu_t *), svc_ff_OK(cpu_t *);
int svc_ab_on(void); void svc_ab_SHARED(cpu_t *), svc_ab_PEOPLE(cpu_t *), svc_ab_GROUPS(cpu_t *), svc_ab_GMEMBERS(cpu_t *), svc_ab_GSUBGROUPS(cpu_t *), svc_ab_RECVAL(cpu_t *), svc_ab_RECUID(cpu_t *), svc_ab_RECTYPE(cpu_t *), svc_ab_MVCOUNT(cpu_t *), svc_ab_MVVAL(cpu_t *), svc_ab_MVLABEL(cpu_t *);
int svc_sg_on(void); void svc_sg_INIT(cpu_t *), svc_sg_NEWCHAN(cpu_t *), svc_sg_DATAPROC(cpu_t *), svc_sg_START(cpu_t *), svc_sg_STOP(cpu_t *), svc_sg_IDLE(cpu_t *), svc_sg_OK(cpu_t *), svc_sg_DEVLIST(cpu_t *), svc_sg_DISPDEVLIST(cpu_t *);
int svc_ossl_on(void); void svc_ossl_NEW(cpu_t *), svc_ossl_PEERCERT(cpu_t *), svc_ossl_VERIFYRES(cpu_t *), svc_ossl_FREE(cpu_t *), svc_ossl_SETFD(cpu_t *), svc_ossl_GETFD(cpu_t *), svc_ossl_SETVERIFY(cpu_t *), svc_ossl_CTRL(cpu_t *), svc_ossl_CONNECT(cpu_t *), svc_ossl_READ(cpu_t *), svc_ossl_WRITE(cpu_t *), svc_ossl_SHUTDOWN(cpu_t *), svc_ossl_GETERR(cpu_t *), svc_ossl_PENDING(cpu_t *), svc_ossl_CTXVERIFY(cpu_t *), svc_ossl_SETBIO(cpu_t *), svc_ossl_NOOP(cpu_t *);
int svc_vkext_on(void); void svc_vkext_SERVICE(cpu_t *), svc_vkext_OPEN(cpu_t *), svc_vkext_CLOSE(cpu_t *), svc_vkext_CALLSTRUCT(cpu_t *);
int svc_dbl_on(void), svc_sc_on(void), svc_kc_on(void); void svc_fix_dbltime(cpu_t *), svc_fix_nxclicktime(cpu_t *);
void svc_sc_ACCEPT(cpu_t *), svc_sc_ADDTEMP(cpu_t *), svc_sc_ADDVALUE(cpu_t *), svc_sc_COMPUTER(cpu_t *), svc_sc_CONSOLE(cpu_t *), svc_sc_CREATE(cpu_t *), svc_sc_CREATEOPT(cpu_t *), svc_sc_DHCP(cpu_t *), svc_sc_KEYLIST(cpu_t *), svc_sc_LOCALHOST(cpu_t *), svc_sc_LOCATION(cpu_t *), svc_sc_MULTIPLE(cpu_t *), svc_sc_NOTIFIED(cpu_t *), svc_sc_NOTIFYKEYS(cpu_t *), svc_sc_NOTIFYVALUE(cpu_t *), svc_sc_PROXIES(cpu_t *), svc_sc_REFUSE(cpu_t *), svc_sc_REMOVE(cpu_t *), svc_sc_SETMULTI(cpu_t *), svc_sc_SETVALUE(cpu_t *), svc_sc_SOURCE(cpu_t *), svc_sc_TOUCH(cpu_t *), svc_sc_TYPEID(cpu_t *), svc_sc_VALUE(cpu_t *), svc_sc_NOTIFYFD(cpu_t *);
void svc_kcg_SecKeychainSetDefault(cpu_t *), svc_kcg_SecKeychainSetSettings(cpu_t *), svc_kcg_SecKeychainCopySettings(cpu_t *), svc_kcg_SecKeychainCopyAccess(cpu_t *), svc_kcg_SecKeychainSetAccess(cpu_t *), svc_kcg_SecKeychainGetCSPHandle(cpu_t *), svc_kcg_SecKeychainGetDLDBHandle(cpu_t *), svc_kcg_SecKeychainSetSearchList(cpu_t *), svc_kcg_SecKeychainChangePassword(cpu_t *), svc_kcg_SecKeychainAttributeInfoForItemID(cpu_t *), svc_kcg_SecKeychainItemCopyAccess(cpu_t *), svc_kcg_SecKeychainItemSetAccess(cpu_t *), svc_kcg_SecKeychainItemGetUniqueRecordID(cpu_t *), svc_kcg_SecKeychainItemGetDLDBHandle(cpu_t *), svc_kcg_SecKeychainItemCreatePersistentReference(cpu_t *), svc_kcg_SecKeychainItemCreateCopy(cpu_t *), svc_kcg_SecKeychainItemExport(cpu_t *), svc_kcg_SecKeychainItemImport(cpu_t *), svc_kcg_SecKeyCreatePair(cpu_t *), svc_kcg_SecKeyGenerate(cpu_t *), svc_kcg_SecIdentitySearchCreate(cpu_t *), svc_kcg_SecIdentityCreateWithCertificate(cpu_t *), svc_kcg_SecCertificateAddToKeychain(cpu_t *), svc_kcg_SecCertificateFindByIssuerAndSN(cpu_t *), svc_kcg_SecCertificateFindByEmail(cpu_t *), svc_kcg_SecCertificateFindBySubjectKeyID(cpu_t *), svc_kcg_SecTrustSetKeychains(cpu_t *);
int svc_tr_on(void); void svc_tr_SecTrustCreateWithCertificates(cpu_t *), svc_tr_SecTrustEvaluate(cpu_t *), svc_tr_SecTrustGetResult(cpu_t *), svc_tr_SecTrustSetAnchorCertificates(cpu_t *), svc_tr_SecTrustSetAnchorCertificatesOnly(cpu_t *), svc_tr_SecTrustSetPolicies(cpu_t *), svc_tr_SecTrustCopyPolicies(cpu_t *), svc_tr_SecTrustSetVerifyDate(cpu_t *), svc_tr_SecTrustSetKeychains(cpu_t *), svc_tr_SecTrustGetCssmResultCode(cpu_t *), svc_tr_SecTrustGetCertificateCount(cpu_t *), svc_tr_SecTrustGetCertificateAtIndex(cpu_t *), svc_tr_SecTrustCopyAnchorCertificates(cpu_t *), svc_tr_SecTrustCopyCustomAnchorCertificates(cpu_t *), svc_tr_SecTrustCopyExtendedResult(cpu_t *), svc_tr_SecTrustCopyPublicKey(cpu_t *), svc_tr_SecTrustGetCssmResult(cpu_t *), svc_tr_SecTrustGetTPHandle(cpu_t *), svc_tr_SecTrustSetParameters(cpu_t *), svc_tr_SecTrustGetUserTrust(cpu_t *), svc_tr_SecTrustSetUserTrust(cpu_t *), svc_tr_SecTrustGetCSSMAnchorCertificates(cpu_t *), svc_tr_SecPolicyCreateBasicX509(cpu_t *), svc_tr_SecPolicyCreateSSL(cpu_t *), svc_tr_SecPolicyGetOID(cpu_t *), svc_tr_SecPolicyGetValue(cpu_t *), svc_tr_SecPolicySetValue(cpu_t *), svc_tr_SecPolicyGetTPHandle(cpu_t *), svc_tr_SecCertificateCopyCommonName(cpu_t *), svc_tr_SecCertificateGetCommonName(cpu_t *), svc_tr_SecCertificateCopySubjectSummary(cpu_t *), svc_tr_SecCertificateCopyEmailAddresses(cpu_t *), svc_tr_SecCertificateGetEmailAddress(cpu_t *), svc_tr_SecCertificateIsSelfSigned(cpu_t *);
void svc_kc_COPYDEFAULT(cpu_t *), svc_kc_OPEN(cpu_t *), svc_kc_CREATE(cpu_t *), svc_kc_DELETE(cpu_t *), svc_kc_UNLOCK(cpu_t *), svc_kc_LOCK(cpu_t *), svc_kc_STATUS(cpu_t *), svc_kc_PATH(cpu_t *), svc_kc_ADDGEN(cpu_t *), svc_kc_FINDGEN(cpu_t *), svc_kc_ADDINET(cpu_t *), svc_kc_FINDINET(cpu_t *), svc_kc_FREECONTENT(cpu_t *), svc_kc_MODIFY(cpu_t *), svc_kc_ITEMDELETE(cpu_t *), svc_kc_COPYCONTENT(cpu_t *), svc_kc_COPYATTRDATA(cpu_t *), svc_kc_FREEATTRDATA(cpu_t *), svc_kc_SEARCHCREATE(cpu_t *), svc_kc_SEARCHNEXT(cpu_t *), svc_kc_SETUI(cpu_t *), svc_kc_GETUI(cpu_t *), svc_kc_ITEMKEYCHAIN(cpu_t *), svc_kc_ITEMCREATE(cpu_t *), svc_kc_SEARCHLIST(cpu_t *), svc_kc_ADDCALLBACK(cpu_t *), svc_kc_REMOVECALLBACK(cpu_t *);

int svc_fsmakepath_on(void); void svc_fsmakepath_fix(cpu_t *), svc_fsmakepath_ret(cpu_t *, u32); int svc_mntnotify_on(void); void svc_mntnotify_ret(cpu_t *, u32), svc_mntchg_ret(cpu_t *, u32), svc_volunmount_dev_fix(cpu_t *), svc_rootuniv_fix(cpu_t *); int svc_da_on(void); void svc_da_bsdname(cpu_t *), svc_da_desc(cpu_t *), svc_da_disk(cpu_t *), svc_da_iomedia(cpu_t *), svc_da_noop(cpu_t *), svc_da_unmount(cpu_t *), svc_da_eject(cpu_t *), svc_da_regapp(cpu_t *), svc_da_regidle(cpu_t *), svc_da_sched(cpu_t *), svc_da_session(cpu_t *), svc_da_setq(cpu_t *), svc_da_tramp(cpu_t *), svc_da_unreg(cpu_t *), svc_da_volpath(cpu_t *), svc_da_whole(cpu_t *), svc_da_runspecific(cpu_t *), svc_da_asched(cpu_t *), svc_da_regunappr(cpu_t *), svc_da_unregappr(cpu_t *), svc_da_peek(cpu_t *);

int svc_auth_on(void); void svc_auth_create(cpu_t *), svc_auth_free(cpu_t *), svc_auth_copyrights(cpu_t *), svc_auth_copyinfo(cpu_t *), svc_auth_freeset(cpu_t *), svc_auth_mkext(cpu_t *), svc_auth_fromext(cpu_t *), svc_auth_exec(cpu_t *);

int dnd_guest_on(void), dnd_local_on(void); void dnd_fix_startdragging(cpu_t *), dnd_fix_track(cpu_t *), dnd_fix_recv(cpu_t *), dnd_fix_remove(cpu_t *), dnd_fix_mouse(cpu_t *), dnd_fix_attrs(cpu_t *); void dnd_ret_install(cpu_t *, u32);

int svc_ps_on(void), svc_prt_on(void); void svc_prt_files(cpu_t *); void svc_prt_files_ret(cpu_t *, u32); void svc_ps_adapter(cpu_t *), svc_ps_descr(cpu_t *), svc_ps_info(cpu_t *), svc_ps_list(cpu_t *), svc_ps_notify(cpu_t *), svc_ps_null(cpu_t *), svc_ps_providing(cpu_t *), svc_ps_warning(cpu_t *);

int hidold_on(void); void hidold_fix_createplugin(cpu_t *), hidold_fix_destroyplugin(cpu_t *);
int svc_hid_on(void); void svc_hid_regremoval(cpu_t *), svc_hid_regvalue(cpu_t *), svc_hid_dev_sched(cpu_t *), svc_hid_runspecific(cpu_t *), svc_hid_accept(cpu_t *), svc_hid_dev_close(cpu_t *), svc_hid_dev_conforms(cpu_t *), svc_hid_dev_elements(cpu_t *), svc_hid_dev_getvalue(cpu_t *), svc_hid_dev_open(cpu_t *), svc_hid_dev_service(cpu_t *), svc_hid_dev_setvalue(cpu_t *), svc_hid_el_children(cpu_t *), svc_hid_el_collection(cpu_t *), svc_hid_el_cookie(cpu_t *), svc_hid_el_device(cpu_t *), svc_hid_el_dupindex(cpu_t *), svc_hid_el_hasnull(cpu_t *), svc_hid_el_haspreferred(cpu_t *), svc_hid_el_isarray(cpu_t *), svc_hid_el_isnonlinear(cpu_t *), svc_hid_el_isrelative(cpu_t *), svc_hid_el_isvirtual(cpu_t *), svc_hid_el_iswrapping(cpu_t *), svc_hid_el_lmax(cpu_t *), svc_hid_el_lmin(cpu_t *), svc_hid_el_name(cpu_t *), svc_hid_el_parent(cpu_t *), svc_hid_el_pmax(cpu_t *), svc_hid_el_pmin(cpu_t *), svc_hid_el_reportcount(cpu_t *), svc_hid_el_reportid(cpu_t *), svc_hid_el_reportsize(cpu_t *), svc_hid_el_type(cpu_t *), svc_hid_el_unit(cpu_t *), svc_hid_el_unitexp(cpu_t *), svc_hid_el_usage(cpu_t *), svc_hid_el_usagepage(cpu_t *), svc_hid_getprop(cpu_t *), svc_hid_mgr_close(cpu_t *), svc_hid_mgr_copydevices(cpu_t *), svc_hid_mgr_create(cpu_t *), svc_hid_mgr_match(cpu_t *), svc_hid_mgr_open(cpu_t *), svc_hid_mgr_regmatch(cpu_t *), svc_hid_mgr_sched(cpu_t *), svc_hid_q_add(cpu_t *), svc_hid_q_contains(cpu_t *), svc_hid_q_create(cpu_t *), svc_hid_q_depth(cpu_t *), svc_hid_q_device(cpu_t *), svc_hid_q_next(cpu_t *), svc_hid_q_next0(cpu_t *), svc_hid_q_remove(cpu_t *), svc_hid_q_start(cpu_t *), svc_hid_q_stop(cpu_t *), svc_hid_val_bytes(cpu_t *), svc_hid_val_createint(cpu_t *), svc_hid_val_element(cpu_t *), svc_hid_val_int(cpu_t *), svc_hid_val_len(cpu_t *), svc_hid_val_scaled(cpu_t *), svc_hid_val_ts(cpu_t *);
int bridge_volindex_on(void); void bridge_volindex_fix(cpu_t *), bridge_volindex_ret(cpu_t *, u32);
int svc_dm_on(void), svc_dmid_on(void); void svc_dm_newlist(cpu_t *), svc_dm_getindexed(cpu_t *), svc_dm_dispose(cpu_t *), svc_dm_idbygd(cpu_t *), svc_dm_idbygd_ret(cpu_t *, u32), svc_dm_untag(cpu_t *);
int svc_iok_on(void); void svc_iok_regiter(cpu_t *), svc_iok_conforms(cpu_t *), svc_iok_getclass(cpu_t *); void svc_iok_services(cpu_t *), svc_iok_service(cpu_t *), svc_iok_bsdname(cpu_t *), svc_iok_props(cpu_t *), svc_iok_prop(cpu_t *), svc_iok_addnotif(cpu_t *);
int svc_charpal_on(void); void svc_charpal_fix(cpu_t *), svc_imk_fix(cpu_t *);
int svc_help_on(void); void svc_help_clear(cpu_t *), svc_help_gotopage(cpu_t *), svc_help_lookup(cpu_t *); void svc_help_ret(cpu_t *, u32);

int svc_volicon_on(void); void svc_sfl_icon(cpu_t *); void svc_sfl_icon_ret(cpu_t *, u32); int svc_ql_on(void); void svc_ql_thumb(cpu_t *); void svc_qlt_create(cpu_t *), svc_qlt_create_ret(cpu_t *, u32), svc_qlt_copy(cpu_t *), svc_qlt_rect(cpu_t *);
int svc_kexturl_on(void); void svc_kexturl(cpu_t *);
int cgs_sessiondict_on(void); void cgs_fix_sessiondict(cpu_t *);
int cgs_wincopy_on(void); void cgs_fix_wincopy(cpu_t *);
int svc_icon_on(void); void svc_sc_CONSOLEINFO(cpu_t *), svc_icon_geticonref(cpu_t *), svc_icon_fileinfo(cpu_t *); void svc_icon_ret(cpu_t *, u32);

int ax_on(void); void ax_reg_fix(cpu_t *), ax_post_fix(cpu_t *);
int axc_want(void); void axc_names_fix(cpu_t *), axc_value_fix(cpu_t *), axc_count_fix(cpu_t *), axc_values_fix(cpu_t *), axc_settable_fix(cpu_t *),
    axc_set_fix(cpu_t *), axc_pnames_fix(cpu_t *), axc_pvalue_fix(cpu_t *), axc_actnames_fix(cpu_t *), axc_actdesc_fix(cpu_t *), axc_perform_fix(cpu_t *),
    axc_atpos_fix(cpu_t *), axc_multi_fix(cpu_t *), axc_postkey_fix(cpu_t *), axc_getpid_fix(cpu_t *), axc_timeout_fix(cpu_t *), axc_createapp_fix(cpu_t *),
    axc_createsys_fix(cpu_t *), axc_enabled_fix(cpu_t *), axc_obscreate_fix(cpu_t *), axc_obssrc_fix(cpu_t *), axc_obsadd_fix(cpu_t *), axc_obsrem_fix(cpu_t *);
int ds_on(void); void ds_open(cpu_t *), ds_close(cpu_t *), ds_verify(cpu_t *), ds_nodecount(cpu_t *), ds_findnodes(cpu_t *), ds_nodename(cpu_t *), ds_opennode(cpu_t *), ds_closenode(cpu_t *), ds_recordlist(cpu_t *), ds_releasectx(cpu_t *), ds_recentry(cpu_t *), ds_attrentry(cpu_t *), ds_attrvalue(cpu_t *), ds_closelist(cpu_t *), ds_auth(cpu_t *), ds_unsupported(cpu_t *), ds_nodeinfo(cpu_t *), ds_valsearch(cpu_t *), ds_valsearchd(cpu_t *), ds_mvalsearch(cpu_t *), ds_mvalsearchd(cpu_t *);
int svc_posefix_on(void); void svc_posefix(cpu_t *);
int svc_ica_on(void); void svc_ica_devlist(cpu_t *), svc_ica_copydict(cpu_t *), svc_ica_childcount(cpu_t *), svc_ica_nthchild(cpu_t *), svc_ica_register(cpu_t *), svc_ica_propbytype(cpu_t *);
int svc_recents_on(void), svc_lsfind_on(void), ls_openapp_on(void), svc_wsapps_on(void); int svc_imgx_on(void); void svc_imgx_fix0(cpu_t *), svc_imgx_fix1(cpu_t *), svc_imgx_fix2(cpu_t *), svc_imgx_fix3(cpu_t *), svc_imgx_fix4(cpu_t *), svc_imgx_fix5(cpu_t *), svc_imgx_fix6(cpu_t *), svc_imgx_url_ret(cpu_t *, u32), svc_imgx_data_ret(cpu_t *, u32), svc_imgx_prov_ret(cpu_t *, u32), svc_imgx_types_ret(cpu_t *, u32), svc_imgx_tdata_ret(cpu_t *, u32), svc_imgx_tprov_ret(cpu_t *, u32), svc_imgx_turl_ret(cpu_t *, u32), svc_imgx_text_ret(cpu_t *, u32), svc_imgx_exts_ret(cpu_t *, u32); int svc_audx_on(void); void svc_audx_fix0(cpu_t *), svc_audx_fix1(cpu_t *), svc_audx_fix2(cpu_t *), svc_audx_fix3(cpu_t *), svc_audx_ret0(cpu_t *, u32), svc_audx_ret1(cpu_t *, u32), svc_audx_ret2(cpu_t *, u32), svc_audx_ret3(cpu_t *, u32); void svc_qtgi_fix(cpu_t *), svc_qtgi_ret(cpu_t *, u32), svc_qtgi_flags_ret(cpu_t *, u32); void svc_qtdr_fix(cpu_t *), svc_qtdr_ret(cpu_t *, u32), svc_qtdr_flags_ret(cpu_t *, u32); int cgs_hotkeys_on(void); void cgs_hk_register_fix(cpu_t *), cgs_hk_unregister_fix(cpu_t *), cgs_hk_register_ret(cpu_t *, u32); int svc_coredock_on(void); void svc_cd_min_title(cpu_t *), svc_cd_min_title_async(cpu_t *), svc_cd_restore(cpu_t *), svc_cd_restore_async(cpu_t *), svc_cd_restore_order(cpu_t *), svc_cd_restore_order_async(cpu_t *), svc_hide_others(cpu_t *), svc_show_all(cpu_t *); int svc_qtdrm_on(void); void svc_qtdrm_propinfo(cpu_t *), svc_qtdrm_prop(cpu_t *); int svc_cgwl_on(void); void svc_cgwl_info(cpu_t *), svc_cgwl_create(cpu_t *), svc_cgwl_desc(cpu_t *), svc_cgwl_image(cpu_t *), svc_cgwl_imagearr(cpu_t *); int svc_ahreg_on(void); void svc_ahreg_fsref_fix(cpu_t *), svc_ahreg_url_fix(cpu_t *), svc_ahgo_fix(cpu_t *); int snd_audsvc_on(void); void snd_fix_ss_create(cpu_t *), snd_fix_ss_dispose(cpu_t *), snd_fix_ss_play(cpu_t *), snd_fix_ss_alert(cpu_t *), snd_fix_ss_ok(cpu_t *), snd_fix_ss_getprop(cpu_t *), snd_fix_ss_setprop(cpu_t *); int svc_netauth_on(void); void svc_na_open(cpu_t *), svc_na_enum(cpu_t *), svc_na_mount(cpu_t *), svc_na_close(cpu_t *), svc_na_connect(cpu_t *); int svc_idisk_on(void); void svc_idisk_mount(cpu_t *), svc_idisk_isidisk(cpu_t *), svc_lsdn_fix(cpu_t *), svc_lsdn_ret(cpu_t *, u32); int svc_md_on(void); void svc_md_copyattr(cpu_t *), svc_md_copyattrs(cpu_t *), svc_md_copynames(cpu_t *), svc_md_copyqstr(cpu_t *), svc_md_count(cpu_t *), svc_md_execute(cpu_t *), svc_md_indexof(cpu_t *), svc_md_itemcreate(cpu_t *), svc_md_itemcreateurl(cpu_t *), svc_md_setattr(cpu_t *), svc_md_setattrs(cpu_t *), svc_md_setlocattr(cpu_t *), svc_md_rmattr(cpu_t *), svc_md_rmattrs(cpu_t *), svc_md_noop(cpu_t *), svc_md_supportfiles(cpu_t *), svc_md_maxcount(cpu_t *), svc_md_zero(cpu_t *), svc_md_getbatching(cpu_t *), svc_md_isstopped(cpu_t *), svc_md_itemfsref(cpu_t *), svc_md_itemurl(cpu_t *), svc_md_querycreate(cpu_t *), svc_md_resultat(cpu_t *), svc_md_setcreateresult(cpu_t *), svc_md_setscope(cpu_t *), svc_md_true(cpu_t *), svc_md_valueat(cpu_t *); void svc_lsh_fix(cpu_t *); void svc_lsh_set_url_fix(cpu_t *); void svc_lsh_ret_LSCopyApplicationURLsForURL(cpu_t *, u32), svc_lsh_ret_LSCopyDefaultHandlerForURLScheme(cpu_t *, u32), svc_lsh_ret_LSCopyAllHandlersForURLScheme(cpu_t *, u32), svc_lsh_ret_LSCopyDefaultRoleHandlerForContentType(cpu_t *, u32), svc_lsh_ret_LSCopyAllRoleHandlersForContentType(cpu_t *, u32), svc_lsh_ret_LSCopyApplicationForMIMEType(cpu_t *, u32); void svc_wsapps_ret(cpu_t *, u32), svc_wsactive_ret(cpu_t *, u32); void ls_fix_openapplication(cpu_t *); void svc_lsfind_fix(cpu_t *); void svc_lsfind_ret(cpu_t *, u32); int svc_pmassert_on(void), svc_dispinfo_on(void), svc_useract_on(void); void svc_useract_fix(cpu_t *); void svc_pm_create_fix(cpu_t *), svc_pm_createname_fix(cpu_t *), svc_pm_release_fix(cpu_t *), svc_dispinfo_fix(cpu_t *); void svc_sfl_create_fix(cpu_t *), svc_sfl_insert_fix(cpu_t *), svc_sfl_removeall_fix(cpu_t *); void svc_sfl_create_ret(cpu_t *, u32), svc_sfl_insert_ret(cpu_t *, u32); void svc_intlfc_fix(cpu_t *); int svc_intlfc_on(void); int svc_open_on(void); void svc_fsref_fix(cpu_t *), svc_fsrefopt_fix(cpu_t *), svc_fsref_ret(cpu_t *, u32); int svc_fsref_retry_on(void); void svc_lsappinfo_fix(cpu_t *), svc_lsappurl_fix(cpu_t *), svc_lsappitem_fix(cpu_t *), svc_lsappfor_ret(cpu_t *, u32); int svc_lsappfor_on(void); void svc_open_url_fix(cpu_t *); void svc_open_url_ret(cpu_t *, u32), svc_open_fsref_ret(cpu_t *, u32), svc_open_urlspec_ret(cpu_t *, u32);

/* Spotlight: a 10.6 MDQuery talks to this Mac's mds in a protocol it no longer speaks, and a query never
   completed. ATS's font auto-activation runs one for a font an app asks for and does not have, on a thread it
   waits for: Internet Explorer hung with more than one processor (its GetFNum ran on a cooperative thread
   while the main thread yielded to it). MDQueryExecute fails at once instead, as with Spotlight off.
   PPCX_MDQUERY=1: as before. */
/* exit(): the app's atexit handlers and static destructors run in the guest. 10.6's CoreAudio's, in a game that
   played sound (Zoo Tycoon 2), waits for its HAL's I/O thread, which today's coreaudiod never runs: the app
   stayed in the Dock after Quit, its main thread in a semaphore wait. A watchdog ends the process if exit has not
   finished within PPCX_EXIT_WAIT seconds (default 3; 0: no watchdog). */
static void *exit_watch(void *v) {
    const char *e = getenv("PPCX_EXIT_WAIT"); double s = e ? atof(e) : 3.0;
    usleep((useconds_t)(s * 1e6));
    fprintf(stderr, "ppcx: exit(%d) did not finish within %.0f s (a guest atexit handler waits): ended\n", (int)(intptr_t)v, s);
    fflush(stdout); fflush(stderr);
    _exit((int)(intptr_t)v);
    return 0;
}
static int exitw_on(void) { const char *e = getenv("PPCX_EXIT_WAIT"); return !e || atof(e) > 0; }
static void exit_fix(cpu_t *c) {
    static int once; static u32 f_fflush; pthread_t t; u32 code = c->gpr[3], a[1] = { 0 };
    if (__sync_lock_test_and_set(&once, 1)) return;
    /* the guest's buffered output first (fflush(NULL)): exit runs the atexit handlers before it flushes stdio,
       and when one of them waits (CoreAudio's, now and then, after recording) the watchdog ends the process
       with the output of a program writing to a file or pipe still in its buffers (tests/ppc/sndrec lost
       all of its lines) */
    if (!f_fflush) f_fflush = guest_sym("libSystem.B.dylib", "_fflush");
    if (f_fflush) guest_call(c, f_fflush, 1, a);
    c->gpr[3] = code;
    if (!pthread_create(&t, 0, exit_watch, (void *)(intptr_t)(int)code)) pthread_detach(t);
}
int qdcursor_on(void); void qd_fix_registercursor(cpu_t *), qd_fix_setcursor(cpu_t *);
static int md_on(void) { return !getenv("PPCX_MDQUERY"); }
static void md_fix_execute(cpu_t *c) { (void)c; TR(1, "[md] MDQueryExecute: no Spotlight here\n"); hook_skip(0); }
int retina_on(void), retina_cui_on(void); void retina_reset_ctm_ret(cpu_t *, u32), retina_fix_cuidraw(cpu_t *);   /* cgs_retina.h */
/* Adobe CS2's installer (AMIKit): -[AMIWarningListController setWarningDictArray:] changes the warning list
   under its table and only asks for a redraw (setNeedsDisplay:), but 10.6's NSTableView keeps the number of
   rows it was last told. With Version Cue already installed there are two warnings; checking a component
   takes "select at least one component" away, the table asked for row 1 of a list of one, and the exception
   cut the window's drawing short: the component rows, the space figures and the Continue button vanished.
   The table is reloaded after the list changes (reloadData: its row count asked again).
   PPCX_NO_AMIWARNFIX=1: not. */
static void fixret_amiwarn(cpu_t *c, u32 self) {
    static u32 fsel, fmsg, sreload;
    u32 table, a[2], r3 = c->gpr[3];
    if (!fsel) { fsel = guest_sym("libobjc.A.dylib", "_sel_registerName"); fmsg = guest_sym("libobjc.A.dylib", "_objc_msgSend"); }
    if (!fsel || !fmsg || !self || !mem_mapped(self + 4, 4) || !(table = ld32(self + 4))) return;
    if (!sreload) { u32 m = guest_scratch_mark(); a[0] = guest_strdup("reloadData"); sreload = guest_call(c, fsel, 1, a); guest_scratch_release(m); }
    if (!sreload) return;
    a[0] = table; a[1] = sreload; guest_call(c, fmsg, 2, a);
    c->gpr[3] = r3;
}
static int want_amiwarn(void) { return !getenv("PPCX_NO_AMIWARNFIX"); }
/* NSWindow miniaturize: calls _disablePosting to pause autodisplay while in the Dock; the matching
   _enablePosting relied on a 10.6 CoreDock restore message that modern macOS does not deliver, leaving
   the window permanently unable to schedule displayIfNeeded after deminiaturize:. Re-enable posting
   and mark views dirty once deminiaturize: finishes. PPCX_NO_DEMINPOSTFIX=1: off. */
static void fixret_deminiaturize(cpu_t *c, u32 self) {
    static u32 fsel, fmsg, smin, spdis, sen, svnd;
    u32 a[3], r3 = c->gpr[3];
    int n = 0;
    if (!self) return;
    if (!fsel) { fsel = guest_sym("libobjc.A.dylib", "_sel_registerName"); fmsg = guest_sym("libobjc.A.dylib", "_objc_msgSend"); }
    if (!fsel || !fmsg) return;
    if (!smin) {
        u32 m = guest_scratch_mark();
        a[0] = guest_strdup("isMiniaturized"); smin = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("_postingDisabled"); spdis = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("_enablePosting"); sen = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("setViewsNeedDisplay:"); svnd = guest_call(c, fsel, 1, a);
        guest_scratch_release(m);
    }
    if (!smin || !spdis || !sen || !svnd) return;
    a[0] = self; a[1] = smin;
    if (guest_call(c, fmsg, 2, a) & 0xff) { c->gpr[3] = r3; return; }
    while (n < 8) {
        a[0] = self; a[1] = spdis;
        if (!(guest_call(c, fmsg, 2, a) & 0xff)) break;
        a[0] = self; a[1] = sen;
        guest_call(c, fmsg, 2, a);
        n++;
    }
    if (n) { a[0] = self; a[1] = svnd; a[2] = 1; guest_call(c, fmsg, 3, a); }
    c->gpr[3] = r3;
}
static int want_deminpost(void) { return !getenv("PPCX_NO_DEMINPOSTFIX"); }
/* the text input's work on a typed key: one key-down at a time is handed over (cgs_win.h, ev_pop_gated) */
static void fix_tsmkey(cpu_t *c) { extern void cgs_tsm_key_begin(void); (void)c; cgs_tsm_key_begin(); }
static void fixret_tsmkey(cpu_t *c, u32 a0) { extern void cgs_tsm_key_end(void); (void)c; (void)a0; cgs_tsm_key_end(); }
static int want_tsmkey(void) { extern int cgs_kdgate_on(void); return cgs_kdgate_on(); }
/* (observer: r3 a kind of notice, r4 the event): a key-down, repeat or modifier change taken off HIToolbox's queue */
static void fix_keydeq(cpu_t *c) {
    static u32 fcls, fknd; u32 a[1], ev = c->gpr[4], cls, knd;
    extern void cgs_key_dequeued(void);
    if (!fcls) { fcls = guest_sym("HIToolbox", "_GetEventClass"); fknd = guest_sym("HIToolbox", "_GetEventKind"); }
    if (!fcls || !fknd || !ev) return;
    a[0] = ev; cls = guest_call(c, fcls, 1, a);
    a[0] = ev; knd = guest_call(c, fknd, 1, a);
    if (cls == 0x6b657962 /* keyb */ && (knd == 1 || knd == 2 || knd == 4)) cgs_key_dequeued();
}
void mach_fix_launch_msg(cpu_t *c);
static int lmsg_on(void) { return !getenv("PPCX_NO_LAUNCHMSG"); }   /* (mach.c: an agent's CheckIn, and GetJobs / GetJob for all) */
static const hook_def_t g_fixes[] = {
    { "AMIKit", "-[AMIWarningListController setWarningDictArray:]", 0, fixret_amiwarn, want_amiwarn },
    { "CoreGraphics", "_CGContextResetCTM", 0, retina_reset_ctm_ret, retina_on },
    { "CoreUI", "_CUIDraw", retina_fix_cuidraw, 0, retina_cui_on },
    { "Metadata", "_MDQueryExecute", md_fix_execute, 0, md_on },
    { "libSystem.B.dylib", "_exit", exit_fix, 0, exitw_on },
    { "libSystem.B.dylib", "_launch_msg", mach_fix_launch_msg, 0, lmsg_on },
    { "QD", "_QDRegisterNamedPixMapCursor", qd_fix_registercursor, 0, qdcursor_on },
    { "QD", "_QDSetNamedPixMapCursor", qd_fix_setcursor, 0, qdcursor_on },
    { "LaunchServices", "_LSOpenCFURLRef", svc_open_url_fix, svc_open_url_ret, svc_open_on },
    { "LaunchServices", "_LSOpenFSRef", svc_open_url_fix, svc_open_fsref_ret, svc_open_on },
    { "CarbonCore", "_IntlFCOpenComponentData", svc_intlfc_fix, 0, svc_intlfc_on },
    { "CarbonCore", "_FSPathMakeRef", svc_fsref_fix, svc_fsref_ret, svc_fsref_retry_on },
    { "CarbonCore", "__Z10FSMakePathsmPKcmPc", svc_fsmakepath_fix, svc_fsmakepath_ret, svc_fsmakepath_on },
    { "CarbonCore", "_FSPathMakeRefWithOptions", svc_fsrefopt_fix, svc_fsref_ret, svc_fsref_retry_on },
    { "LaunchServices", "_LSGetApplicationForInfo", svc_lsappinfo_fix, svc_lsappfor_ret, svc_lsappfor_on },
    { "LaunchServices", "_LSGetApplicationForURL", svc_lsappurl_fix, svc_lsappfor_ret, svc_lsappfor_on },
    { "LaunchServices", "_LSGetApplicationForItem", svc_lsappitem_fix, svc_lsappfor_ret, svc_lsappfor_on },
    { "LaunchServices", "_LSFindApplicationForInfo", svc_lsfind_fix, svc_lsfind_ret, svc_lsfind_on },
    { "LaunchServices", "_LSOpenApplication", ls_fix_openapplication, 0, ls_openapp_on },
    { "ImageIO", "_CGImageSourceCreateWithURL", svc_imgx_fix0, svc_imgx_url_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceCreateWithData", svc_imgx_fix1, svc_imgx_data_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceCreateWithDataProvider", svc_imgx_fix2, svc_imgx_prov_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceCopyTypeIdentifiers", 0, svc_imgx_types_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceGetTypeWithData", svc_imgx_fix3, svc_imgx_tdata_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceGetTypeWithDataProvider", svc_imgx_fix4, svc_imgx_tprov_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceGetTypeWithURL", svc_imgx_fix5, svc_imgx_turl_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceGetTypeWithExtension", svc_imgx_fix6, svc_imgx_text_ret, svc_imgx_on },
    { "ImageIO", "_CGImageSourceCopyTypeExtensions", 0, svc_imgx_exts_ret, svc_imgx_on },
    { "QuickTime", "_GetGraphicsImporterForFile", svc_qtgi_fix, svc_qtgi_ret, svc_imgx_on },
    { "AudioToolbox", "_AudioFileOpenURL", svc_audx_fix0, svc_audx_ret0, svc_audx_on },
    { "AudioToolbox", "_AudioFileOpen", svc_audx_fix1, svc_audx_ret1, svc_audx_on },
    { "AudioToolbox", "_ExtAudioFileOpenURL", svc_audx_fix2, svc_audx_ret2, svc_audx_on },
    { "AudioToolbox", "_ExtAudioFileOpen", svc_audx_fix3, svc_audx_ret3, svc_audx_on },
    { "QuickTime", "_GetGraphicsImporterForFileWithFlags", svc_qtgi_fix, svc_qtgi_flags_ret, svc_imgx_on },
    { "QuickTime", "_GetGraphicsImporterForDataRef", svc_qtdr_fix, svc_qtdr_ret, svc_imgx_on },
    { "QuickTime", "_GetGraphicsImporterForDataRefWithFlags", svc_qtdr_fix, svc_qtdr_flags_ret, svc_imgx_on },
    { "HIToolbox", "_RegisterEventHotKey", cgs_hk_register_fix, cgs_hk_register_ret, cgs_hotkeys_on },
    { "HIToolbox", "_UnregisterEventHotKey", cgs_hk_unregister_fix, 0, cgs_hotkeys_on },
    { "CoreGraphics", "_CGWindowListCopyWindowInfo", svc_cgwl_info, 0, svc_cgwl_on },
    { "QuickTime", "_QTGetMoviePropertyInfo", svc_qtdrm_propinfo, 0, svc_qtdrm_on },
    { "QuickTime", "_QTGetMovieProperty", svc_qtdrm_prop, 0, svc_qtdrm_on },
    { "HIServices", "_CoreDockMinimizeItemWithTitle", svc_cd_min_title, 0, svc_coredock_on },
    { "HIServices", "_CoreDockMinimizeItemWithTitleAsync", svc_cd_min_title_async, 0, svc_coredock_on },
    { "HIServices", "_CoreDockRestoreItem", svc_cd_restore, 0, svc_coredock_on },
    { "HIServices", "_CoreDockRestoreItemAsync", svc_cd_restore_async, 0, svc_coredock_on },
    { "HIServices", "_CoreDockRestoreItemWithOrder", svc_cd_restore_order, 0, svc_coredock_on },
    { "HIServices", "_CoreDockRestoreItemWithOrderAsync", svc_cd_restore_order_async, 0, svc_coredock_on },
    { "HIServices", "__HideOtherApplications", svc_hide_others, 0, svc_coredock_on },
    { "HIServices", "__ShowAllApplications", svc_show_all, 0, svc_coredock_on },
    { "CoreGraphics", "_CGWindowListCreate", svc_cgwl_create, 0, svc_cgwl_on },
    { "CoreGraphics", "_CGWindowListCreateDescriptionFromArray", svc_cgwl_desc, 0, svc_cgwl_on },
    { "CoreGraphics", "_CGWindowListCreateImage", svc_cgwl_image, 0, svc_cgwl_on },
    { "CoreGraphics", "_CGWindowListCreateImageFromArray", svc_cgwl_imagearr, 0, svc_cgwl_on },
    { "Help", "_AHRegisterHelpBook", svc_ahreg_fsref_fix, 0, svc_ahreg_on },
    { "Help", "_AHRegisterHelpBookWithURL", svc_ahreg_url_fix, 0, svc_ahreg_on },
    { "Help", "_AHGotoPage", svc_ahgo_fix, 0, svc_ahreg_on },
    { "Help", "_AHGotoMainTOC", svc_ahgo_fix, 0, svc_ahreg_on },
    { "Help", "_AHSearch", svc_ahgo_fix, 0, svc_ahreg_on },
    { "Help", "_AHLookupAnchor", svc_ahgo_fix, 0, svc_ahreg_on },
    { "Help", "_AHGotoApplicationHelp", svc_ahgo_fix, 0, svc_ahreg_on },
    { "Metadata", "_MDItemCreate", svc_md_itemcreate, 0, svc_md_on },
    { "Metadata", "_MDItemCreateWithURL", svc_md_itemcreateurl, 0, svc_md_on },
    { "Metadata", "_MDItemCopyAttribute", svc_md_copyattr, 0, svc_md_on },
    { "Metadata", "_MDItemCopyAttributes", svc_md_copyattrs, 0, svc_md_on },
    { "Metadata", "_MDItemCopyAttributeNames", svc_md_copynames, 0, svc_md_on },
    { "HIServices", "__AXUIElementRegisterServerWithRunLoop", ax_reg_fix, 0, ax_on },
    { "HIServices", "__AXUIElementPostNotificationWithInfo", ax_post_fix, 0, ax_on },
    /* (the guest as a client of this Mac's applications: ax.c) */
    { "HIServices", "_AXUIElementCopyAttributeNames", axc_names_fix, 0, axc_want }, { "HIServices", "_AXUIElementCopyAttributeValue", axc_value_fix, 0, axc_want },
    { "HIServices", "_AXUIElementGetAttributeValueCount", axc_count_fix, 0, axc_want }, { "HIServices", "_AXUIElementCopyAttributeValues", axc_values_fix, 0, axc_want },
    { "HIServices", "_AXUIElementIsAttributeSettable", axc_settable_fix, 0, axc_want }, { "HIServices", "_AXUIElementSetAttributeValue", axc_set_fix, 0, axc_want },
    { "HIServices", "_AXUIElementCopyParameterizedAttributeNames", axc_pnames_fix, 0, axc_want },
    { "HIServices", "_AXUIElementCopyParameterizedAttributeValue", axc_pvalue_fix, 0, axc_want },
    { "HIServices", "_AXUIElementCopyActionNames", axc_actnames_fix, 0, axc_want }, { "HIServices", "_AXUIElementCopyActionDescription", axc_actdesc_fix, 0, axc_want },
    { "HIServices", "_AXUIElementPerformAction", axc_perform_fix, 0, axc_want }, { "HIServices", "_AXUIElementCopyElementAtPosition", axc_atpos_fix, 0, axc_want },
    { "HIServices", "_AXUIElementCopyMultipleAttributeValues", axc_multi_fix, 0, axc_want }, { "HIServices", "_AXUIElementPostKeyboardEvent", axc_postkey_fix, 0, axc_want },
    { "HIServices", "_AXUIElementGetPid", axc_getpid_fix, 0, axc_want }, { "HIServices", "_AXUIElementSetMessagingTimeout", axc_timeout_fix, 0, axc_want },
    { "HIServices", "_AXUIElementCreateApplication", axc_createapp_fix, 0, axc_want }, { "HIServices", "_AXUIElementCreateSystemWide", axc_createsys_fix, 0, axc_want },
    { "HIServices", "_AXAPIEnabled", axc_enabled_fix, 0, axc_want }, { "HIServices", "_AXIsProcessTrusted", axc_enabled_fix, 0, axc_want },
    { "HIServices", "_AXObserverCreate", axc_obscreate_fix, 0, axc_want }, { "HIServices", "_AXObserverGetRunLoopSource", axc_obssrc_fix, 0, axc_want },
    { "HIServices", "_AXObserverAddNotification", axc_obsadd_fix, 0, axc_want }, { "HIServices", "_AXObserverRemoveNotification", axc_obsrem_fix, 0, axc_want },
    /* (messages to NSUndoManager's undo-group ending through a class reference read before iWork posed its own undo manager as it - svc.c) */
    { "Foundation", "+[NSUndoManager(NSPrivate) _endTopLevelGroupings]", svc_posefix, 0, svc_posefix_on },
    { "Foundation", "+[NSUndoManager(NSPrivate) _setEndsTopLevelGroupingsAfterRunLoopIterations:]", svc_posefix, 0, svc_posefix_on },
    /* (Image Capture with no camera or scanner: an empty device list, as 10.6 answered it - svc.c) */
    { "ImageCapture", "_ICAGetDeviceList", svc_ica_devlist, 0, svc_ica_on }, { "ImageCapture", "_ICACopyObjectPropertyDictionary", svc_ica_copydict, 0, svc_ica_on },
    { "ImageCapture", "_ICAGetChildCount", svc_ica_childcount, 0, svc_ica_on }, { "ImageCapture", "_ICAGetNthChild", svc_ica_nthchild, 0, svc_ica_on },
    { "ImageCapture", "_ICARegisterEventNotification", svc_ica_register, 0, svc_ica_on }, { "ImageCapture", "_ICARegisterForEventNotification", svc_ica_register, 0, svc_ica_on },
    { "ImageCapture", "_ICAGetPropertyByType", svc_ica_propbytype, 0, svc_ica_on },
    { "DirectoryService", "_dsOpenDirService", ds_open, 0, ds_on },
    { "DirectoryService", "_dsCloseDirService", ds_close, 0, ds_on },
    { "DirectoryService", "_dsVerifyDirRefNum", ds_verify, 0, ds_on },
    { "DirectoryService", "_dsGetDirNodeCount", ds_nodecount, 0, ds_on },
    { "DirectoryService", "_dsFindDirNodes", ds_findnodes, 0, ds_on },
    { "DirectoryService", "_dsGetDirNodeName", ds_nodename, 0, ds_on },
    { "DirectoryService", "_dsOpenDirNode", ds_opennode, 0, ds_on },
    { "DirectoryService", "_dsCloseDirNode", ds_closenode, 0, ds_on },
    { "DirectoryService", "_dsGetRecordList", ds_recordlist, 0, ds_on },
    { "DirectoryService", "_dsReleaseContinueData", ds_releasectx, 0, ds_on },
    { "DirectoryService", "_dsGetRecordEntry", ds_recentry, 0, ds_on },
    { "DirectoryService", "_dsGetAttributeEntry", ds_attrentry, 0, ds_on },
    { "DirectoryService", "_dsGetAttributeValue", ds_attrvalue, 0, ds_on },
    { "DirectoryService", "_dsCloseAttributeList", ds_closelist, 0, ds_on },
    { "DirectoryService", "_dsCloseAttributeValueList", ds_closelist, 0, ds_on },
    { "DirectoryService", "_dsDoDirNodeAuth", ds_auth, 0, ds_on },
    { "DirectoryService", "_dsDoDirNodeAuthOnRecordType", ds_auth, 0, ds_on },
    { "DirectoryService", "_dsAddAttribute", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsAddAttributeValue", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsAddChildPIDToReference", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsCloseRecord", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsCreateRecord", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsCreateRecordAndOpen", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsDeleteRecord", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsDoAttributeValueSearch", ds_valsearch, 0, ds_on },
    { "DirectoryService", "_dsDoAttributeValueSearchWithData", ds_valsearchd, 0, ds_on },
    { "DirectoryService", "_dsDoMultipleAttributeValueSearch", ds_mvalsearch, 0, ds_on },
    { "DirectoryService", "_dsDoMultipleAttributeValueSearchWithData", ds_mvalsearchd, 0, ds_on },
    { "DirectoryService", "_dsDoPlugInCustomCall", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsFlushRecord", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetDirNodeInfo", ds_nodeinfo, 0, ds_on },
    { "DirectoryService", "_dsGetDirNodeList", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetRecordAttributeInfo", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetRecordAttributeValueByID", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetRecordAttributeValueByIndex", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetRecordAttributeValueByValue", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetRecordReferenceInfo", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsOpenRecord", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsRemoveAttribute", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsRemoveAttributeValue", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsSetAttributeValue", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsSetAttributeValues", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsSetRecordName", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsSetRecordType", ds_unsupported, 0, ds_on },
    { "DirectoryService", "_dsGetDirNodeChildPID", ds_unsupported, 0, ds_on },
    { "Metadata", "_MDItemSetAttribute", svc_md_setattr, 0, svc_md_on },
    { "Metadata", "_MDItemSetAttributes", svc_md_setattrs, 0, svc_md_on },
    { "Metadata", "_MDItemSetLocalizedAttribute", svc_md_setlocattr, 0, svc_md_on },
    { "Metadata", "_MDItemRemoveAttribute", svc_md_rmattr, 0, svc_md_on },
    { "Metadata", "_MDItemRemoveAttributes", svc_md_rmattrs, 0, svc_md_on },
    { "Metadata", "_MDQueryCreate", svc_md_querycreate, 0, svc_md_on },
    { "Metadata", "_MDQuerySetSearchScope", svc_md_setscope, 0, svc_md_on },
    { "Metadata", "_MDQuerySetCreateResultFunction", svc_md_setcreateresult, 0, svc_md_on },
    { "Metadata", "_MDQueryExecute", svc_md_execute, 0, svc_md_on },
    { "Metadata", "_MDQueryGetResultCount", svc_md_count, 0, svc_md_on },
    { "Metadata", "_MDQueryGetResultAtIndex", svc_md_resultat, 0, svc_md_on },
    { "Metadata", "_MDQueryGetAttributeValueOfResultAtIndex", svc_md_valueat, 0, svc_md_on },
    { "Metadata", "_MDQueryGetIndexOfResult", svc_md_indexof, 0, svc_md_on },
    { "Metadata", "_MDQueryIsGatheringComplete", svc_md_true, 0, svc_md_on },
    { "Metadata", "_MDQueryStop", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQuerySetMatchesSupportFiles", svc_md_supportfiles, 0, svc_md_on },
    { "Metadata", "_MDQuerySetMaxCount", svc_md_maxcount, 0, svc_md_on },
    { "Metadata", "_MDQuerySetDispatchQueue", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQuerySetSortComparatorBlock", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryIsStopped", svc_md_isstopped, 0, svc_md_on },
    { "Metadata", "_MDQueryCopySortingAttributes", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryCopyValueListAttributes", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryCopyValuesOfAttribute", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryCreateSubset", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryGetCountOfResultsWithAttributeValue", svc_md_zero, 0, svc_md_on },
    { "Metadata", "_MDQueryGetBatchingParameters", svc_md_getbatching, 0, svc_md_on },
    { "Metadata", "__MDQuerySetMatchesOnlyFinderFiles", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQueryProcessUpdates", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQueryClearIgnoreUpdateList", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQuerySetGroupComparator", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQuerySetMaxCountPerGroup", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQueryGetGroupCount", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQueryCopyDictionary", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDQueryCopyParams", svc_md_zero, 0, svc_md_on },
    { "Metadata", "__MDItemCreateFSRef", svc_md_itemfsref, 0, svc_md_on },
    { "DesktopServicesPriv", "__ZN7TFSInfo10MountiDiskER11TCountedPtrIS_E", svc_idisk_mount, 0, svc_idisk_on },
    { "DesktopServicesPriv", "__ZNK5TNode7IsiDiskEv", svc_idisk_isidisk, 0, svc_idisk_on },
    { "LaunchServices", "__LSCopyDisplayNameForRefInfo", svc_lsdn_fix, svc_lsdn_ret, svc_idisk_on },
    { "OSServices", "__NetAuthOpenSessionSync", svc_na_open, 0, svc_netauth_on },
    { "OSServices", "__NetAuthEnumerateSharesSync", svc_na_enum, 0, svc_netauth_on },
    { "OSServices", "__NetAuthMountSync", svc_na_mount, 0, svc_netauth_on },
    { "OSServices", "__NetAuthCloseSessionSync", svc_na_close, 0, svc_netauth_on },
    { "OSServices", "__NetAuthConnectToServerSync", svc_na_connect, 0, svc_netauth_on },
    { "Metadata", "__MDItemCopyCFURL", svc_md_itemurl, 0, svc_md_on },
    { "Metadata", "_MDQueryDisableUpdates", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQueryEnableUpdates", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQuerySetSortComparator", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQuerySetBatchingParameters", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQuerySetCreateValueFunction", svc_md_noop, 0, svc_md_on },
    { "Metadata", "_MDQueryCopyQueryString", svc_md_copyqstr, 0, svc_md_on },
    { "LaunchServices", "_LSCopyApplicationURLsForURL", svc_lsh_fix, svc_lsh_ret_LSCopyApplicationURLsForURL, svc_lsfind_on },
    { "LaunchServices", "_LSSetDefaultHandlerForURLScheme", svc_lsh_set_url_fix, 0, svc_lsfind_on },
    { "LaunchServices", "_LSCopyDefaultHandlerForURLScheme", svc_lsh_fix, svc_lsh_ret_LSCopyDefaultHandlerForURLScheme, svc_lsfind_on },
    { "LaunchServices", "_LSCopyAllHandlersForURLScheme", svc_lsh_fix, svc_lsh_ret_LSCopyAllHandlersForURLScheme, svc_lsfind_on },
    { "LaunchServices", "_LSCopyDefaultRoleHandlerForContentType", svc_lsh_fix, svc_lsh_ret_LSCopyDefaultRoleHandlerForContentType, svc_lsfind_on },
    { "LaunchServices", "_LSCopyAllRoleHandlersForContentType", svc_lsh_fix, svc_lsh_ret_LSCopyAllRoleHandlersForContentType, svc_lsfind_on },
    { "LaunchServices", "_LSCopyApplicationForMIMEType", svc_lsh_fix, svc_lsh_ret_LSCopyApplicationForMIMEType, svc_lsfind_on },
    { "LaunchServices", "_LSOpenFromURLSpec", svc_open_url_fix, svc_open_urlspec_ret, svc_open_on },
    { "LaunchServices", "_LSSharedFileListCreate", svc_sfl_create_fix, svc_sfl_create_ret, svc_recents_on },
    { "IOKit", "_IOPMAssertionCreate", svc_pm_create_fix, 0, svc_pmassert_on },
    { "OSServices", "_UpdateSystemActivity", svc_useract_fix, 0, svc_useract_on },
    { "IOKit", "_IOPMAssertionCreateWithName", svc_pm_createname_fix, 0, svc_pmassert_on },
    { "IOKit", "_IOPMAssertionRelease", svc_pm_release_fix, 0, svc_pmassert_on },
    { "IOKit", "_IODisplayCreateInfoDictionary", svc_dispinfo_fix, 0, svc_dispinfo_on },
    { "LaunchServices", "_LSSharedFileListInsertItemURL", svc_sfl_insert_fix, svc_sfl_insert_ret, svc_recents_on },
    { "LaunchServices", "_LSSharedFileListRemoveAllItems", svc_sfl_removeall_fix, 0, svc_recents_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyConsoleInformation", svc_sc_CONSOLEINFO, 0, svc_sc_on },
    { "LaunchServices", "_GetIconRefFromFileInfo", svc_icon_fileinfo, svc_icon_ret, svc_icon_on },
    { "LaunchServices", "_GetIconRef", svc_icon_geticonref, 0, svc_icon_on },
    { "LaunchServices", "_LSSharedFileListItemCopyIconRef", svc_sfl_icon, svc_sfl_icon_ret, svc_volicon_on },
    { "IOKit", "_KextManagerCreateURLForBundleIdentifier", svc_kexturl, 0, svc_kexturl_on },
    { "QuickLook", "_QLThumbnailImageCreate", svc_ql_thumb, 0, svc_ql_on },
    { "QuickLook", "_QLThumbnailCreate", svc_qlt_create, svc_qlt_create_ret, svc_ql_on },
    { "QuickLook", "_QLThumbnailCopyImage", svc_qlt_copy, 0, svc_ql_on },
    { "QuickLook", "__QLThumbnailGetContentRect", svc_qlt_rect, 0, svc_ql_on },
    { "CoreGraphics", "_CGSessionCopyCurrentDictionary", cgs_fix_sessiondict, 0, cgs_sessiondict_on },
    { "CoreGraphics", "_CGContextCopyWindowContentsToRect", cgs_fix_wincopy, 0, cgs_wincopy_on },
    { "Help", "_AHGotoApplicationHelp", svc_help_clear, svc_help_ret, svc_help_on },
    { "Help", "_AHGotoMainTOC", svc_help_clear, svc_help_ret, svc_help_on },
    { "Help", "_AHGotoPage", svc_help_gotopage, svc_help_ret, svc_help_on },
    { "Help", "_AHLookupAnchor", svc_help_lookup, svc_help_ret, svc_help_on },
    { "IOKit", "_IOHIDManagerCreate", svc_hid_mgr_create, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerSetDeviceMatching", svc_hid_mgr_match, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerSetDeviceMatchingMultiple", svc_hid_mgr_match, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerOpen", svc_hid_mgr_open, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerClose", svc_hid_mgr_close, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerCopyDevices", svc_hid_mgr_copydevices, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerRegisterDeviceMatchingCallback", svc_hid_mgr_regmatch, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerScheduleWithRunLoop", svc_hid_mgr_sched, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerRegisterDeviceRemovalCallback", svc_hid_regremoval, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerRegisterInputValueCallback", svc_hid_regvalue, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerRegisterInputReportCallback", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerSetInputValueMatching", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerSetInputValueMatchingMultiple", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDManagerGetProperty", svc_hid_getprop, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceGetProperty", svc_hid_getprop, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetProperty", svc_hid_getprop, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceConformsTo", svc_hid_dev_conforms, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceOpen", svc_hid_dev_open, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceClose", svc_hid_dev_close, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceCopyMatchingElements", svc_hid_dev_elements, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceGetValue", svc_hid_dev_getvalue, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceSetValue", svc_hid_dev_setvalue, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceGetService", svc_hid_dev_service, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceScheduleWithRunLoop", svc_hid_dev_sched, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceRegisterInputValueCallback", svc_hid_regvalue, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceRegisterRemovalCallback", svc_hid_regremoval, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceRegisterInputReportCallback", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceSetInputValueMatching", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDDeviceSetInputValueMatchingMultiple", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetDevice", svc_hid_el_device, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetParent", svc_hid_el_parent, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetChildren", svc_hid_el_children, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetName", svc_hid_el_name, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetType", svc_hid_el_type, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetUsage", svc_hid_el_usage, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetUsagePage", svc_hid_el_usagepage, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetCookie", svc_hid_el_cookie, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetLogicalMin", svc_hid_el_lmin, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetLogicalMax", svc_hid_el_lmax, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetPhysicalMin", svc_hid_el_pmin, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetPhysicalMax", svc_hid_el_pmax, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetReportID", svc_hid_el_reportid, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetReportSize", svc_hid_el_reportsize, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetReportCount", svc_hid_el_reportcount, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetUnit", svc_hid_el_unit, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetUnitExponent", svc_hid_el_unitexp, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetCollectionType", svc_hid_el_collection, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementIsArray", svc_hid_el_isarray, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementIsRelative", svc_hid_el_isrelative, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementIsVirtual", svc_hid_el_isvirtual, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementIsWrapping", svc_hid_el_iswrapping, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementIsNonLinear", svc_hid_el_isnonlinear, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementHasNullState", svc_hid_el_hasnull, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementHasPreferredState", svc_hid_el_haspreferred, 0, svc_hid_on },
    { "IOKit", "_IOHIDElementGetDuplicateIndex", svc_hid_el_dupindex, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetElement", svc_hid_val_element, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetIntegerValue", svc_hid_val_int, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetTimeStamp", svc_hid_val_ts, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetLength", svc_hid_val_len, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetBytePtr", svc_hid_val_bytes, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueGetScaledValue", svc_hid_val_scaled, 0, svc_hid_on },
    { "IOKit", "_IOHIDValueCreateWithIntegerValue", svc_hid_val_createint, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueCreate", svc_hid_q_create, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueAddElement", svc_hid_q_add, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueRemoveElement", svc_hid_q_remove, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueContainsElement", svc_hid_q_contains, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueStart", svc_hid_q_start, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueStop", svc_hid_q_stop, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueGetDepth", svc_hid_q_depth, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueGetDevice", svc_hid_q_device, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueCopyNextValueWithTimeout", svc_hid_q_next, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueCopyNextValue", svc_hid_q_next0, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueScheduleWithRunLoop", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on },
    { "IOKit", "_IOHIDQueueRegisterValueAvailableCallback", svc_hid_accept, 0, svc_hid_on },
    { "CarbonCore", "_PBHGetVInfoSync", bridge_volindex_fix, bridge_volindex_ret, bridge_volindex_on },
    { "CarbonCore", "_PBXGetVolInfoSync", bridge_volindex_fix, bridge_volindex_ret, bridge_volindex_on },
        { "IOSurface", "_IOSurfaceCreate", iosurf_create, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceLookup", iosurf_lookup, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetID", iosurf_get_id, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetWidth", iosurf_get_width, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetHeight", iosurf_get_height, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetBytesPerRow", iosurf_get_bpr, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetBytesPerElement", iosurf_get_bpe, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetAllocSize", iosurf_get_alloc_size, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetPixelFormat", iosurf_get_pixfmt, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetBaseAddress", iosurf_get_base, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetSeed", iosurf_get_seed, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceLock", iosurf_lock, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceUnlock", iosurf_unlock, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceIncrementUseCount", iosurf_inc_use, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceDecrementUseCount", iosurf_dec_use, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceIsInUse", iosurf_is_in_use, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetPropertyMaximum", iosurf_prop_max, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetPropertyAlignment", iosurf_prop_align, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceAlignProperty", iosurf_align_prop, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceCopyValue", iosurf_copy_val, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceSetValue", iosurf_set_val, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceRemoveValue", iosurf_rem_val, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceGetPlaneCount", iosurf_plane_count, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceCreateMachPort", iosurf_ok_zero, 0, iosurf_enabled },
    { "IOSurface", "_IOSurfaceLookupFromMachPort", iosurf_ok_zero, 0, iosurf_enabled },
    { "QD", "_DMNewDisplayModeList", svc_dm_newlist, 0, svc_dm_on },
    { "QD", "_DMGetIndexedDisplayModeFromList", svc_dm_getindexed, 0, svc_dm_on },
    { "QD", "_DMDisposeList", svc_dm_dispose, 0, svc_dm_on },
    { "QD", "_DMGetDisplayIDByGDevice", svc_dm_idbygd, svc_dm_idbygd_ret, svc_dmid_on },
    { "QD", "_DMGetGDeviceByDisplayID", svc_dm_untag, 0, svc_dmid_on },
    { "QD", "_DMGetDisplayComponent", svc_dm_untag, 0, svc_dmid_on },
    { "IOKit", "_IOServiceGetMatchingServices", svc_iok_services, 0, svc_iok_on },
    { "IOKit", "_IOCreatePlugInInterfaceForService", hidold_fix_createplugin, 0, hidold_on },
    { "IOKit", "_IODestroyPlugInInterface", hidold_fix_destroyplugin, 0, hidold_on },
    { "IOKit", "_IOServiceGetMatchingService", svc_vkext_SERVICE, 0, svc_iok_on },
    { "IOKit", "_IOServiceOpen", svc_vkext_OPEN, 0, svc_vkext_on },
    { "IOKit", "_IOServiceClose", svc_vkext_CLOSE, 0, svc_vkext_on },
    { "IOKit", "_IOConnectCallStructMethod", svc_vkext_CALLSTRUCT, 0, svc_vkext_on },
    { "IOKit", "_IORegistryEntryCreateIterator", svc_iok_regiter, 0, svc_iok_on },
    { "IOKit", "_IOObjectConformsTo", svc_iok_conforms, 0, svc_iok_on },
    { "IOKit", "_IOObjectGetClass", svc_iok_getclass, 0, svc_iok_on },
    { "IOKit", "_IOBSDNameMatching", svc_iok_bsdname, 0, svc_iok_on },
    { "IOKit", "_IORegistryEntryCreateCFProperties", svc_iok_props, 0, svc_iok_on },
    { "IOKit", "_IORegistryEntryCreateCFProperty", svc_iok_prop, 0, svc_iok_on },
    { "IOKit", "_IOServiceAddMatchingNotification", svc_iok_addnotif, 0, svc_iok_on },
    { "HIToolbox", "_LaunchAppleCharacterPalette", svc_charpal_fix, 0, svc_charpal_on },
    { "HIToolbox", "-[IMKClient _launch:fromBundle:throughPort:]", svc_imk_fix, 0, svc_charpal_on },
    { "IOKit", "_IOPSCopyPowerSourcesInfo", svc_ps_info, 0, svc_ps_on },
    { "IOKit", "_IOPSCopyPowerSourcesList", svc_ps_list, 0, svc_ps_on },
    { "IOKit", "_IOPSGetPowerSourceDescription", svc_ps_descr, 0, svc_ps_on },
    { "IOKit", "_IOPSGetProvidingPowerSourceType", svc_ps_providing, 0, svc_ps_on },
    { "IOKit", "_IOPSGetBatteryWarningLevel", svc_ps_warning, 0, svc_ps_on },
    { "IOKit", "_IOPSCopyExternalPowerAdapterDetails", svc_ps_adapter, 0, svc_ps_on },
    { "IOKit", "_IOPSNotificationCreateRunLoopSource", svc_ps_notify, 0, svc_ps_on },
    { "IOKit", "_IOPSCopyInternalBatteriesArray", svc_ps_null, 0, svc_ps_on },
    { "IOKit", "_IOPSCopyUPSArray", svc_ps_null, 0, svc_ps_on },
    { "IOKit", "_IOPSGetActiveBattery", svc_ps_null, 0, svc_ps_on },
    { "IOKit", "_IOPSGetActiveUPS", svc_ps_null, 0, svc_ps_on },
    { "IOKit", "_IOPSPowerSourceSupported", svc_ps_null, 0, svc_ps_on },
    { "libcups.2.dylib", "_cupsPrintFiles2", svc_prt_files, svc_prt_files_ret, svc_prt_on },
    { "HIServices", "_CoreDragInstallTrackingHandlerOnConnection", dnd_fix_track, dnd_ret_install, dnd_guest_on },
    { "HIServices", "_CoreDragInstallReceiveHandlerOnConnection", dnd_fix_recv, dnd_ret_install, dnd_guest_on },
    { "HIServices", "_CoreDragRemoveTrackingHandlerOnConnection", dnd_fix_remove, 0, dnd_guest_on },
    { "HIServices", "_CoreDragRemoveReceiveHandlerOnConnection", dnd_fix_remove, 0, dnd_guest_on },
    { "HIServices", "_CoreDragGetMouseLocation", dnd_fix_mouse, 0, dnd_guest_on },
    { "HIServices", "_CoreDragGetAttributes", dnd_fix_attrs, 0, dnd_guest_on },
    { "HIServices", "_CoreDragStartDragging", dnd_fix_startdragging, 0, dnd_local_on },
    { "Security", "_AuthorizationCreate", svc_auth_create, 0, svc_auth_on },
    { "Security", "_AuthorizationFree", svc_auth_free, 0, svc_auth_on },
    { "Security", "_AuthorizationCopyRights", svc_auth_copyrights, 0, svc_auth_on },
    { "Security", "_AuthorizationCopyInfo", svc_auth_copyinfo, 0, svc_auth_on },
    { "Security", "_AuthorizationFreeItemSet", svc_auth_freeset, 0, svc_auth_on },
    { "Security", "_AuthorizationMakeExternalForm", svc_auth_mkext, 0, svc_auth_on },
    { "Security", "_AuthorizationCreateFromExternalForm", svc_auth_fromext, 0, svc_auth_on },
    { "Security", "_AuthorizationExecuteWithPrivileges", svc_auth_exec, 0, svc_auth_on },
    { "CarbonCore", "_FileIDTreeServerInitCallbacks", 0, svc_mntnotify_ret, svc_mntnotify_on },
    { "CarbonCore", "_FSNodeServer_MountsChangedCallback", 0, svc_mntchg_ret, svc_mntnotify_on },
    { "CarbonCore", "_FileIDTree_FindVolumeRecordFromDeviceID", svc_volunmount_dev_fix, 0, svc_mntnotify_on },
    { "CarbonCore", "_SCSessionUniverseByUIDAcquire", svc_rootuniv_fix, 0, svc_mntnotify_on },
    { "DiskArbitration", "_DASessionCreate", svc_da_session, 0, svc_da_on },
    { "DiskArbitration", "_DAApprovalSessionCreate", svc_da_session, 0, svc_da_on },
    { "DiskArbitration", "_DADiskCreateFromBSDName", svc_da_disk, 0, svc_da_on },
    { "DiskArbitration", "_DADiskCopyDescription", svc_da_desc, 0, svc_da_on },
    { "DiskArbitration", "_DADiskGetBSDName", svc_da_bsdname, 0, svc_da_on },
    { "DiskArbitration", "_DADiskCopyWholeDisk", svc_da_whole, 0, svc_da_on },
    { "DiskArbitration", "_DADiskCreateFromIOMedia", svc_da_iomedia, 0, svc_da_on },
    { "DiskArbitration", "__DADiskCreateFromVolumePath", svc_da_volpath, 0, svc_da_on },
    { "DiskArbitration", "_DADiskCreateFromVolumePath", svc_da_volpath, 0, svc_da_on },
    { "DiskArbitration", "_DASessionScheduleWithRunLoop", svc_da_sched, 0, svc_da_on },
    { "DiskArbitration", "_DASessionUnscheduleFromRunLoop", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DAApprovalSessionScheduleWithRunLoop", svc_da_asched, 0, svc_da_on },
    { "DiskArbitration", "_DAApprovalSessionUnscheduleFromRunLoop", svc_da_tramp, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskAppearedCallback", svc_da_regapp, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskDisappearedCallback", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskDescriptionChangedCallback", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskMountApprovalCallback", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskUnmountApprovalCallback", svc_da_regunappr, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskEjectApprovalCallback", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DAUnregisterCallback", svc_da_unreg, 0, svc_da_on },
    { "DiskArbitration", "_DAUnregisterApprovalCallback", svc_da_unregappr, 0, svc_da_on },
    { "DiskArbitration", "_DASessionSetDispatchQueue", svc_da_setq, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterIdleCallback", svc_da_regidle, 0, svc_da_on },
    { "DiskArbitration", "_DARegisterDiskPeekCallback", svc_da_peek, 0, svc_da_on },
    { "DiskArbitration", "_DADiskClaim", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DADiskUnclaim", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DADiskSetOptions", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DADiskMount", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DADiskMountWithArguments", svc_da_noop, 0, svc_da_on },
    { "DiskArbitration", "_DADiskUnmount", svc_da_unmount, 0, svc_da_on },
    { "DiskArbitration", "_DADiskEject", svc_da_eject, 0, svc_da_on },
    { "DiskArbitration", "_DADiskRename", svc_da_noop, 0, svc_da_on },
    { "CoreFoundation", "_CFRunLoopRunSpecific", svc_da_runspecific, 0, svc_da_on },
    { "CoreFoundation", "_CFRunLoopRunSpecific", svc_hid_runspecific, 0, svc_hid_on },
    { "HIToolbox", "_GetDblTime", svc_fix_dbltime, 0, svc_dbl_on },
    { "IOKit", "_NXClickTime", svc_fix_nxclicktime, 0, svc_dbl_on },
    { "SystemConfiguration", "_SCDynamicStoreCreate", svc_sc_CREATE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCreateWithOptions", svc_sc_CREATEOPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyValue", svc_sc_VALUE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyMultiple", svc_sc_MULTIPLE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyKeyList", svc_sc_KEYLIST, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyComputerName", svc_sc_COMPUTER, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyLocalHostName", svc_sc_LOCALHOST, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyConsoleUser", svc_sc_CONSOLE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreSetNotificationKeys", svc_sc_NOTIFYKEYS, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCreateRunLoopSource", svc_sc_SOURCE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreAddValue", svc_sc_ADDVALUE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreAddTemporaryValue", svc_sc_ADDTEMP, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreSetValue", svc_sc_SETVALUE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreRemoveValue", svc_sc_REMOVE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyValue", svc_sc_NOTIFYVALUE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreTouchValue", svc_sc_TOUCH, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreSetMultiple", svc_sc_SETMULTI, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyNotifiedKeys", svc_sc_NOTIFIED, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyProxies", svc_sc_PROXIES, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyLocation", svc_sc_LOCATION, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreCopyDHCPInfo", svc_sc_DHCP, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreSetDispatchQueue", svc_sc_ACCEPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreAddWatchedKey", svc_sc_ACCEPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreRemoveWatchedKey", svc_sc_ACCEPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreLock", svc_sc_ACCEPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreUnlock", svc_sc_ACCEPT, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyCallback", svc_sc_REFUSE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyCancel", svc_sc_REFUSE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyFileDescriptor", svc_sc_NOTIFYFD, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyMachPort", svc_sc_REFUSE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifySignal", svc_sc_REFUSE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreNotifyWait", svc_sc_REFUSE, 0, svc_sc_on },
    { "SystemConfiguration", "_SCDynamicStoreGetTypeID", svc_sc_TYPEID, 0, svc_sc_on },
    /* SecureTransport through this Mac's (tls.c) */
    { "Security", "_SSLNewContext", svc_tls_NEW, 0, svc_tls_on },
    { "Security", "_SSLDisposeContext", svc_tls_DISPOSE, 0, svc_tls_on },
    { "Security", "_SSLSetIOFuncs", svc_tls_SETIO, 0, svc_tls_on },
    { "Security", "_SSLSetConnection", svc_tls_SETCONN, 0, svc_tls_on },
    { "Security", "_SSLGetConnection", svc_tls_GETCONN, 0, svc_tls_on },
    { "Security", "_SSLSetPeerDomainName", svc_tls_SETPEERNAME, 0, svc_tls_on },
    { "Security", "_SSLGetPeerDomainNameLength", svc_tls_GETPEERNAMELEN, 0, svc_tls_on },
    { "Security", "_SSLGetPeerDomainName", svc_tls_GETPEERNAME, 0, svc_tls_on },
    { "Security", "_SSLHandshake", svc_tls_HANDSHAKE, 0, svc_tls_on },
    { "Security", "_SSLRead", svc_tls_READ, 0, svc_tls_on },
    { "Security", "_SSLWrite", svc_tls_WRITE, 0, svc_tls_on },
    { "Security", "_SSLClose", svc_tls_CLOSE, 0, svc_tls_on },
    { "Security", "_SSLGetSessionState", svc_tls_STATE, 0, svc_tls_on },
    { "Security", "_SSLGetBufferedReadSize", svc_tls_BUFFERED, 0, svc_tls_on },
    { "Security", "_SSLSetProtocolVersionEnabled", svc_tls_SETPROTO, 0, svc_tls_on },
    { "Security", "_SSLSetProtocolVersion", svc_tls_SETPROTO, 0, svc_tls_on },
    { "Security", "_SSLGetProtocolVersionEnabled", svc_tls_GETPROTOEN, 0, svc_tls_on },
    { "Security", "_SSLGetNegotiatedProtocolVersion", svc_tls_GETNEGPROTO, 0, svc_tls_on },
    { "Security", "_SSLGetProtocolVersion", svc_tls_GETPROTO, 0, svc_tls_on },
    { "Security", "_SSLSetEnableCertVerify", svc_tls_SETVERIFY, 0, svc_tls_on },
    { "Security", "_SSLGetEnableCertVerify", svc_tls_GETVERIFY, 0, svc_tls_on },
    { "Security", "_SSLSetAllowsAnyRoot", svc_tls_ANYROOT, 0, svc_tls_on },
    { "Security", "_SSLSetAllowsExpiredCerts", svc_tls_EXPCERTS, 0, svc_tls_on },
    { "Security", "_SSLSetAllowsExpiredRoots", svc_tls_EXPROOTS, 0, svc_tls_on },
    { "Security", "_SSLSetSessionOption", svc_tls_OPTION, 0, svc_tls_on },
    { "Security", "_SSLGetSessionOption", svc_tls_BOOL2, 0, svc_tls_on },
    { "Security", "_SSLSetPeerID", svc_tls_SETPEERID, 0, svc_tls_on },
    { "Security", "_SSLGetPeerID", svc_tls_GETPEERID, 0, svc_tls_on },
    { "Security", "_SSLCopyPeerCertificates", svc_tls_PEERCERTS, 0, svc_tls_on },
    { "Security", "_SSLGetPeerCertificates", svc_tls_PEERCERTS, 0, svc_tls_on },
    { "Security", "_SSLCopyPeerTrust", svc_tls_COPYTRUST, 0, svc_tls_on },
    { "Security", "_SSLGetPeerSecTrust", svc_tls_COPYTRUST, 0, svc_tls_on },
    { "Security", "_SSLSetAllowAnonymousCiphers", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetTrustedLeafCertificates", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetCertificate", svc_tls_SETCERT, 0, svc_tls_on },
    { "Security", "_SSLSetClientSideAuthenticate", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLAddDistinguishedName", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetCertificateAuthorities", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetDiffieHellmanParams", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetECDSACurves", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetEnabledCiphers", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetEncryptionCertificate", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetRsaBlinding", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetSessionCacheTimeout", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLSetTrustedRoots", svc_tls_OK, 0, svc_tls_on },
    { "Security", "_SSLGetCertificate", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLCopyDistinguishedNames", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLCopyCertificateAuthorities", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLCopyTrustedLeafCertificates", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLCopyTrustedRoots", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetTrustedRoots", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetEncryptionCertificate", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetClientSideAuthenticate", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetClientCertificateState", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetNumberOfClientAuthTypes", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetNegotiatedClientAuthType", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetNumberOfECDSACurves", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetNegotiatedCurve", svc_tls_ZERO1, 0, svc_tls_on },
    { "Security", "_SSLGetCipherSizes", svc_tls_ZERO123, 0, svc_tls_on },
    { "Security", "_SSLGetClientAuthTypes", svc_tls_ZERO123, 0, svc_tls_on },
    { "Security", "_SSLGetECDSACurves", svc_tls_ZERO123, 0, svc_tls_on },
    { "Security", "_SSLGetDiffieHellmanParams", svc_tls_ZERO123, 0, svc_tls_on },
    { "Security", "_SSLGetResumableSessionInfo", svc_tls_ZERO123, 0, svc_tls_on },
    { "Security", "_SSLGetAllowAnonymousCiphers", svc_tls_BOOL1, 0, svc_tls_on },
    { "Security", "_SSLGetAllowsAnyRoot", svc_tls_BOOL1, 0, svc_tls_on },
    { "Security", "_SSLGetAllowsExpiredCerts", svc_tls_BOOL1, 0, svc_tls_on },
    { "Security", "_SSLGetAllowsExpiredRoots", svc_tls_BOOL1, 0, svc_tls_on },
    { "Security", "_SSLGetRsaBlinding", svc_tls_BOOL1, 0, svc_tls_on },
    { "Security", "_SSLGetNumberEnabledCiphers", svc_tls_NUMCIPH, 0, svc_tls_on },
    { "Security", "_SSLGetNumberSupportedCiphers", svc_tls_NUMCIPH, 0, svc_tls_on },
    { "Security", "_SSLGetEnabledCiphers", svc_tls_GETCIPH, 0, svc_tls_on },
    { "Security", "_SSLGetSupportedCiphers", svc_tls_GETCIPH, 0, svc_tls_on },
    { "Security", "_SSLGetNegotiatedCipher", svc_tls_NEGCIPH, 0, svc_tls_on },
    { "Security", "_SSLInternalClientRandom", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SSLInternalMasterSecret", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SSLInternalServerRandom", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SSLInternalSetMasterSecretFunction", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SSLInternalSetSessionTicket", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SSLInternal_PRF", svc_tls_UNIMPL, 0, svc_tls_on },
    { "Security", "_SecKeychainCopyDefault", svc_kc_COPYDEFAULT, 0, svc_kc_on },
    { "Security", "_SecKeychainOpen", svc_kc_OPEN, 0, svc_kc_on },
    { "Security", "_SecKeychainCreate", svc_kc_CREATE, 0, svc_kc_on },
    { "Security", "_SecKeychainDelete", svc_kc_DELETE, 0, svc_kc_on },
    { "Security", "_SecKeychainUnlock", svc_kc_UNLOCK, 0, svc_kc_on },
    { "Security", "_SecKeychainLock", svc_kc_LOCK, 0, svc_kc_on },
    { "Security", "_SecKeychainGetStatus", svc_kc_STATUS, 0, svc_kc_on },
    { "Security", "_SecKeychainGetPath", svc_kc_PATH, 0, svc_kc_on },
    { "Security", "_SecKeychainAddGenericPassword", svc_kc_ADDGEN, 0, svc_kc_on },
    { "Security", "_SecKeychainFindGenericPassword", svc_kc_FINDGEN, 0, svc_kc_on },
    { "Security", "_SecKeychainAddInternetPassword", svc_kc_ADDINET, 0, svc_kc_on },
    { "Security", "_SecKeychainFindInternetPassword", svc_kc_FINDINET, 0, svc_kc_on },
    { "Security", "_SecKeychainItemFreeContent", svc_kc_FREECONTENT, 0, svc_kc_on },
    { "Security", "_SecKeychainItemModifyAttributesAndData", svc_kc_MODIFY, 0, svc_kc_on },
    { "Security", "_SecKeychainItemDelete", svc_kc_ITEMDELETE, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCopyContent", svc_kc_COPYCONTENT, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCopyAttributesAndData", svc_kc_COPYATTRDATA, 0, svc_kc_on },
    { "Security", "_SecKeychainItemFreeAttributesAndData", svc_kc_FREEATTRDATA, 0, svc_kc_on },
    { "Security", "_SecKeychainSearchCreateFromAttributes", svc_kc_SEARCHCREATE, 0, svc_kc_on },
    { "Security", "_SecKeychainSearchCopyNext", svc_kc_SEARCHNEXT, 0, svc_kc_on },
    { "Security", "_SecKeychainSetUserInteractionAllowed", svc_kc_SETUI, 0, svc_kc_on },
    { "Security", "_SecKeychainGetUserInteractionAllowed", svc_kc_GETUI, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCopyKeychain", svc_kc_ITEMKEYCHAIN, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCreateFromContent", svc_kc_ITEMCREATE, 0, svc_kc_on },
    { "Security", "_SecKeychainCopySearchList", svc_kc_SEARCHLIST, 0, svc_kc_on },
    { "Security", "_SecKeychainAddCallback", svc_kc_ADDCALLBACK, 0, svc_kc_on },
    { "Security", "_SecKeychainRemoveCallback", svc_kc_REMOVECALLBACK, 0, svc_kc_on },
    { "Security", "_SecTrustCreateWithCertificates", svc_tr_SecTrustCreateWithCertificates, 0, svc_tr_on },
    { "Security", "_SecTrustEvaluate", svc_tr_SecTrustEvaluate, 0, svc_tr_on },
    { "Security", "_SecTrustGetResult", svc_tr_SecTrustGetResult, 0, svc_tr_on },
    { "Security", "_SecTrustSetAnchorCertificates", svc_tr_SecTrustSetAnchorCertificates, 0, svc_tr_on },
    { "Security", "_SecTrustSetAnchorCertificatesOnly", svc_tr_SecTrustSetAnchorCertificatesOnly, 0, svc_tr_on },
    { "Security", "_SecTrustSetPolicies", svc_tr_SecTrustSetPolicies, 0, svc_tr_on },
    { "Security", "_SecTrustCopyPolicies", svc_tr_SecTrustCopyPolicies, 0, svc_tr_on },
    { "Security", "_SecTrustSetVerifyDate", svc_tr_SecTrustSetVerifyDate, 0, svc_tr_on },
    { "Security", "_SecTrustSetKeychains", svc_tr_SecTrustSetKeychains, 0, svc_tr_on },
    { "Security", "_SecTrustGetCssmResultCode", svc_tr_SecTrustGetCssmResultCode, 0, svc_tr_on },
    { "Security", "_SecTrustGetCertificateCount", svc_tr_SecTrustGetCertificateCount, 0, svc_tr_on },
    { "Security", "_SecTrustGetCertificateAtIndex", svc_tr_SecTrustGetCertificateAtIndex, 0, svc_tr_on },
    { "Security", "_SecTrustCopyAnchorCertificates", svc_tr_SecTrustCopyAnchorCertificates, 0, svc_tr_on },
    { "Security", "_SecTrustCopyCustomAnchorCertificates", svc_tr_SecTrustCopyCustomAnchorCertificates, 0, svc_tr_on },
    { "Security", "_SecTrustCopyExtendedResult", svc_tr_SecTrustCopyExtendedResult, 0, svc_tr_on },
    { "Security", "_SecTrustCopyPublicKey", svc_tr_SecTrustCopyPublicKey, 0, svc_tr_on },
    { "Security", "_SecTrustGetCssmResult", svc_tr_SecTrustGetCssmResult, 0, svc_tr_on },
    { "Security", "_SecTrustGetTPHandle", svc_tr_SecTrustGetTPHandle, 0, svc_tr_on },
    { "Security", "_SecTrustSetParameters", svc_tr_SecTrustSetParameters, 0, svc_tr_on },
    { "Security", "_SecTrustGetUserTrust", svc_tr_SecTrustGetUserTrust, 0, svc_tr_on },
    { "Security", "_SecTrustSetUserTrust", svc_tr_SecTrustSetUserTrust, 0, svc_tr_on },
    { "Security", "_SecTrustGetCSSMAnchorCertificates", svc_tr_SecTrustGetCSSMAnchorCertificates, 0, svc_tr_on },
    { "Security", "_SecPolicyCreateBasicX509", svc_tr_SecPolicyCreateBasicX509, 0, svc_tr_on },
    { "Security", "_SecPolicyCreateSSL", svc_tr_SecPolicyCreateSSL, 0, svc_tr_on },
    { "Security", "_SecPolicyGetOID", svc_tr_SecPolicyGetOID, 0, svc_tr_on },
    { "Security", "_SecPolicyGetValue", svc_tr_SecPolicyGetValue, 0, svc_tr_on },
    { "Security", "_SecPolicySetValue", svc_tr_SecPolicySetValue, 0, svc_tr_on },
    { "Security", "_SecPolicyGetTPHandle", svc_tr_SecPolicyGetTPHandle, 0, svc_tr_on },
    { "Security", "_SecCertificateCopyCommonName", svc_tr_SecCertificateCopyCommonName, 0, svc_tr_on },
    { "Security", "_SecCertificateGetCommonName", svc_tr_SecCertificateGetCommonName, 0, svc_tr_on },
    { "Security", "_SecCertificateCopySubjectSummary", svc_tr_SecCertificateCopySubjectSummary, 0, svc_tr_on },
    { "Security", "_SecCertificateCopyEmailAddresses", svc_tr_SecCertificateCopyEmailAddresses, 0, svc_tr_on },
    { "Security", "_SecCertificateGetEmailAddress", svc_tr_SecCertificateGetEmailAddress, 0, svc_tr_on },
    { "Security", "_SecCertificateIsSelfSigned", svc_tr_SecCertificateIsSelfSigned, 0, svc_tr_on },
    { "Security", "_SecKeychainItemModifyContent", svc_kc_MODIFY, 0, svc_kc_on },
    { "Security", "_SecKeychainSetDefault", svc_kcg_SecKeychainSetDefault, 0, svc_kc_on },
    { "Security", "_SecKeychainSetSettings", svc_kcg_SecKeychainSetSettings, 0, svc_kc_on },
    { "Security", "_SecKeychainCopySettings", svc_kcg_SecKeychainCopySettings, 0, svc_kc_on },
    { "Security", "_SecKeychainCopyAccess", svc_kcg_SecKeychainCopyAccess, 0, svc_kc_on },
    { "Security", "_SecKeychainSetAccess", svc_kcg_SecKeychainSetAccess, 0, svc_kc_on },
    { "Security", "_SecKeychainGetCSPHandle", svc_kcg_SecKeychainGetCSPHandle, 0, svc_kc_on },
    { "Security", "_SecKeychainGetDLDBHandle", svc_kcg_SecKeychainGetDLDBHandle, 0, svc_kc_on },
    { "Security", "_SecKeychainSetSearchList", svc_kcg_SecKeychainSetSearchList, 0, svc_kc_on },
    { "Security", "_SecKeychainChangePassword", svc_kcg_SecKeychainChangePassword, 0, svc_kc_on },
    { "Security", "_SecKeychainAttributeInfoForItemID", svc_kcg_SecKeychainAttributeInfoForItemID, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCopyAccess", svc_kcg_SecKeychainItemCopyAccess, 0, svc_kc_on },
    { "Security", "_SecKeychainItemSetAccess", svc_kcg_SecKeychainItemSetAccess, 0, svc_kc_on },
    { "Security", "_SecKeychainItemGetUniqueRecordID", svc_kcg_SecKeychainItemGetUniqueRecordID, 0, svc_kc_on },
    { "Security", "_SecKeychainItemGetDLDBHandle", svc_kcg_SecKeychainItemGetDLDBHandle, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCreatePersistentReference", svc_kcg_SecKeychainItemCreatePersistentReference, 0, svc_kc_on },
    { "Security", "_SecKeychainItemCreateCopy", svc_kcg_SecKeychainItemCreateCopy, 0, svc_kc_on },
    { "Security", "_SecKeychainItemExport", svc_kcg_SecKeychainItemExport, 0, svc_kc_on },
    { "Security", "_SecKeychainItemImport", svc_kcg_SecKeychainItemImport, 0, svc_kc_on },
    { "Security", "_SecKeyCreatePair", svc_kcg_SecKeyCreatePair, 0, svc_kc_on },
    { "Security", "_SecKeyGenerate", svc_kcg_SecKeyGenerate, 0, svc_kc_on },
    { "Security", "_SecIdentitySearchCreate", svc_kcg_SecIdentitySearchCreate, 0, svc_kc_on },
    { "Security", "_SecIdentityCreateWithCertificate", svc_kcg_SecIdentityCreateWithCertificate, 0, svc_kc_on },
    { "Security", "_SecCertificateAddToKeychain", svc_kcg_SecCertificateAddToKeychain, 0, svc_kc_on },
    { "Security", "_SecCertificateFindByIssuerAndSN", svc_kcg_SecCertificateFindByIssuerAndSN, 0, svc_kc_on },
    { "Security", "_SecCertificateFindByEmail", svc_kcg_SecCertificateFindByEmail, 0, svc_kc_on },
    { "Security", "_SecCertificateFindBySubjectKeyID", svc_kcg_SecCertificateFindBySubjectKeyID, 0, svc_kc_on },
    { "HIServices", "_PasteboardSetPromiseKeeper", clip_fix_setkeeper, 0, clip_on },
    { "CoreFoundation", "_CFUserNotificationDisplayNotice", unote_fix_notice, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationDisplayAlert", unote_fix_alert, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationCreate", svc_un_create, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationReceiveResponse", svc_un_receive, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationGetResponseDictionary", svc_un_respdict, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationGetResponseValue", svc_un_respvalue, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationCancel", svc_un_cancel, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationUpdate", svc_un_update, 0, unote_on },
    { "CoreFoundation", "_CFUserNotificationCreateRunLoopSource", svc_un_rlsource, 0, unote_on },
    { "libSystem.B.dylib", "_getpid", clip_fix_getpid, 0, clip_on },
    { "IOKit", "_IOMasterPort", mach_fix_iomasterport, 0, 0 },
    { "AE", "_AESendMessage", ae_fix_sendmessage, 0, ae_self_on },
    { "CarbonCore", "__SCSessionUniverseAcquireAndLock", univ_log_acq, 0, univ_log_on },
    { "CarbonCore", "__SCSessionUniverseUnlockAndRelease", univ_log_rel, 0, univ_log_on },
    { "CarbonCore", "_FSNodeServer_GetLockedAndRetainedSystemUniverse", univ_log_sys, 0, univ_log_on },
    { "OSServices", "__ZN17CIconStorageEntry6UnloadEhPPK9__CFArray", is_fix_unload, 0, is_unload_on },
    { "libSystem.B.dylib", "_bootstrap_look_up2", bs_fix_lookup2, bs_ret_lookup2, bs_lookup2_on },
    { "libSystem.B.dylib", "_free", hr_free, 0, heap_ring_on },
    { "libSystem.B.dylib", "_malloc_zone_free", hr_zfree, 0, heap_ring_on },
    { "libSystem.B.dylib", "_malloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "libSystem.B.dylib", "_calloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "libSystem.B.dylib", "_realloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "libSystem.B.dylib", "_malloc_zone_malloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "libSystem.B.dylib", "_malloc_zone_calloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "libSystem.B.dylib", "_malloc_zone_realloc", hr_alloc_in, hr_alloc_ret, heap_ring_on },
    { "LaunchServices", "__ZL22_LSDatabaseNeedsUpdateP10LSDatabase", ls_fix_needsupdate, 0, ls_keep_on },
    { "CarbonCore", "_FileIDTreeGetVRefNumFromVolumeStringPtr", vol_fix_byname, 0, 0 },
    { "CarbonCore", "_scCreateSystemServiceVersion", sc_fix_create, 0, bs_priv_on },
    { "CarbonCore", "_scCreateSystemService", sc_fix_create, 0, bs_priv_on },
    { "libSystem.B.dylib", "_dns_configuration_copy", dns_fix_copy, 0, dns_on },
    { "libSystem.B.dylib", "_dns_configuration_free", dns_fix_free, 0, dns_on },
    /* SystemConfiguration has its own copy of the same code (SCNetworkReachability's name lookups, and apps that
       link dns_configuration_copy from it): the same answer. */
    { "SystemConfiguration", "_dns_configuration_copy", dns_fix_copy, 0, dns_on },
    { "SystemConfiguration", "_dns_configuration_free", dns_fix_free, 0, dns_on },
    { "libSystem.B.dylib", "___udivmoddi4", div_fix_udivmoddi4, 0, ctime_on },
    { "libSystem.B.dylib", "___udivdi3", div_fix_udivdi3, 0, ctime_on },
    { "libSystem.B.dylib", "___umoddi3", div_fix_umoddi3, 0, ctime_on },
    { "libSystem.B.dylib", "___divdi3", div_fix_divdi3, 0, ctime_on },
    { "libSystem.B.dylib", "___moddi3", div_fix_moddi3, 0, ctime_on },
    { "CarbonCore", "_UpTime", ctime_fix_uptime, 0, ctime_on },
    { "CarbonCore", "_AbsoluteToNanoseconds", ctime_fix_ident, 0, ctime_on },
    { "CarbonCore", "_NanosecondsToAbsolute", ctime_fix_ident, 0, ctime_on },
    { "CarbonCore", "_AbsoluteToDuration", ctime_fix_abs2dur, 0, ctime_on },
    { "CarbonCore", "_DurationToAbsolute", ctime_fix_dur2abs, 0, ctime_on },
    { "CarbonCore", "_AbsoluteDeltaToNanoseconds", ctime_fix_deltans, 0, ctime_on },
    { "CarbonCore", "_AbsoluteDeltaToDuration", ctime_fix_deltadur, 0, ctime_on },
    { "CarbonCore", "_Microseconds", ctime_fix_microseconds, 0, ctime_on },
    { "LaunchServices", "_UTTypeCopyPreferredTagWithClass", uti_fix_tag, uti_ret_tag, uti_on },
    { "LaunchServices", "_UTTypeCreatePreferredIdentifierForTag", uti_fix_id, uti_ret_id, uti_on },
    { "LaunchServices", "_UTTypeCreateAllIdentifiersForTag", uti_fix_allids, uti_ret_allids, uti_on },
    { "LaunchServices", "_UTTypeConformsTo", uti_fix_conforms, uti_ret_conforms, uti_on },
    { "LaunchServices", "_UTTypeCopyDescription", uti_fix_desc, uti_ret_desc, uti_on },
    { "LaunchServices", "_UTTypeCopyDeclaration", uti_fix_decl, uti_ret_decl, uti_on },
    { "LaunchServices", "_UTTypeCopyAllTagsWithClass", uti_fix_alltags, uti_ret_alltags, uti_on },
    { "LaunchServices", "__UTTypeGetStatus", uti_fix_status, uti_ret_status, uti_on },
    { "libSystem.B.dylib", "_pthread_rwlock_rdlock", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_rdlock$UNIX2003", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_wrlock", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_wrlock$UNIX2003", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_tryrdlock", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_tryrdlock$UNIX2003", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_trywrlock", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_pthread_rwlock_trywrlock$UNIX2003", sem_fix_rwlock, 0, 0 },
    { "libSystem.B.dylib", "_getaddrinfo", dns_fix_getaddrinfo, dns_ret_getaddrinfo, 0 },
    { "libSystem.B.dylib", "_getaddrinfo_async_start", dns_fix_getaddrinfo_async, 0, 0 },
    { "libSystem.B.dylib", "_gethostbyname", dns_fix_gethostbyname, 0, 0 },
    { "libSystem.B.dylib", "_gethostbyname2", dns_fix_gethostbyname2, 0, 0 },
    { "libSystem.B.dylib", "_getnameinfo", dns_fix_getnameinfo, dns_ret_getnameinfo, 0 },
    { "LaunchServices", "__UTTypeCreateDynamicIdentifierForFileInfo", uti_fix_dynfile, uti_ret_dynfile, uti_on },
    { "HIToolbox", "_AEProcessAppleEvent", ae_fix_processae, 0, 0 },
    { "LaunchServices", "_LSOpenFromRefSpec", ls_fix_openfromrefspec, 0, ls_on },
    { "LaunchServices", "_LSOpenFSRef", ls_fix_openfsref, 0, ls_on },
    { "HIServices", "_LaunchApplication", ls_fix_launchapp, 0, ls_on },
    { "AE", "_AECreateDesc", ls_fix_aecreatedesc, 0, ls_on },
    { "IOKit", "_IOServiceAddInterestNotification", mach_fix_ioaddinterest, 0, 0 },
    { "IOKit", "_IORegisterForSystemPower", mach_fix_iosyspower, 0, 0 },
    { "CoreFoundation", "___CFPasteboardResolvePromiseForItemLocal", clip_fix_resolvelocal, 0, clip_on },
    /* the Services menu from this Mac's services (clip.c) */
    { "CoreFoundation", "_CFServiceControllerCopyServicesEntriesForLocalizations", svcm_fix_entries, 0, svcm_on },
    { "CoreFoundation", "_CFServiceControllerPerformService", svcm_fix_perform, 0, svcm_on },
    { "AppKit", "-[NSPasteboard declareTypes:owner:]", clip_fix_declare, clip_fixret_declare, clip_want_eagertext },
    { "AppKit", "-[NSWorkspace launchedApplications]", 0, svc_wsapps_ret, svc_wsapps_on },
    { "AppKit", "-[NSWorkspace activeApplication]", 0, svc_wsactive_ret, svc_wsapps_on },
    { "AppKit", "-[NSApplication sendAction:to:from:]", clip_fix_sendaction, clip_fixret_sendaction, clip_want_eagertext },
    { "CarbonCore", "_FSEventStreamSetDispatchQueue", fse_fix_SETQUEUE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamCreate", fse_fix_CREATE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamScheduleWithRunLoop", fse_fix_SCHEDULE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamUnscheduleFromRunLoop", fse_fix_UNSCHEDULE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamStart", fse_fix_START, 0, fse_on },
    { "CarbonCore", "_FSEventStreamStop", fse_fix_STOP, 0, fse_on },
    { "CarbonCore", "_FSEventStreamInvalidate", fse_fix_INVALIDATE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamRelease", fse_fix_RELEASE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamRetain", fse_fix_RETAIN, 0, fse_on },
    { "CarbonCore", "_FSEventStreamGetLatestEventId", fse_fix_LATEST, 0, fse_on },
    { "CarbonCore", "_FSEventsGetCurrentEventId", fse_fix_CURRENT, 0, fse_on },
    { "CarbonCore", "_FSEventStreamCopyPathsBeingWatched", fse_fix_PATHS, 0, fse_on },
    { "CarbonCore", "_FSEventStreamFlushSync", fse_fix_FLUSHSYNC, 0, fse_on },
    { "CarbonCore", "_FSEventStreamFlushAsync", fse_fix_FLUSHASYNC, 0, fse_on },
    { "CarbonCore", "_FSEventStreamGetDeviceBeingWatched", fse_fix_DEVICE, 0, fse_on },
    { "CarbonCore", "_FSEventStreamCopyDescription", fse_fix_DESCR, 0, fse_on },
    { "CarbonCore", "_FSEventStreamShow", fse_fix_SHOW, 0, fse_on },
    { "libSystem.B.dylib", "_thread_set_exception_ports", gexc_fix_thr_set, 0, gexc_on },
    { "libSystem.B.dylib", "_task_set_exception_ports", gexc_fix_task_set, 0, gexc_on },
    { "libSystem.B.dylib", "_thread_get_exception_ports", gexc_fix_thr_get, 0, gexc_on },
    { "libSystem.B.dylib", "_task_get_exception_ports", gexc_fix_task_get, 0, gexc_on },
    { "libSystem.B.dylib", "_thread_swap_exception_ports", gexc_fix_thr_swap, 0, gexc_on },
    { "libSystem.B.dylib", "_task_swap_exception_ports", gexc_fix_task_swap, 0, gexc_on },
    { "CoreMIDI", "_MIDIClientCreate", midi_fix_CLIENTCREATE, 0, midi_on },
    { "CoreMIDI", "_MIDIClientDispose", midi_fix_CLIENTDISPOSE, 0, midi_on },
    { "CoreMIDI", "_MIDIInputPortCreate", midi_fix_INPORT, 0, midi_on },
    { "CoreMIDI", "_MIDIOutputPortCreate", midi_fix_OUTPORT, 0, midi_on },
    { "CoreMIDI", "_MIDIPortDispose", midi_fix_PORTDISPOSE, 0, midi_on },
    { "CoreMIDI", "_MIDIPortConnectSource", midi_fix_CONNECT, 0, midi_on },
    { "CoreMIDI", "_MIDIPortDisconnectSource", midi_fix_DISCONNECT, 0, midi_on },
    { "CoreMIDI", "_MIDIGetNumberOfDevices", midi_fix_NDEV, 0, midi_on },
    { "CoreMIDI", "_MIDIGetDevice", midi_fix_DEV, 0, midi_on },
    { "CoreMIDI", "_MIDIDeviceGetNumberOfEntities", midi_fix_DEV_NENT, 0, midi_on },
    { "CoreMIDI", "_MIDIDeviceGetEntity", midi_fix_DEV_ENT, 0, midi_on },
    { "CoreMIDI", "_MIDIEntityGetNumberOfSources", midi_fix_ENT_NSRC, 0, midi_on },
    { "CoreMIDI", "_MIDIEntityGetSource", midi_fix_ENT_SRC, 0, midi_on },
    { "CoreMIDI", "_MIDIEntityGetNumberOfDestinations", midi_fix_ENT_NDST, 0, midi_on },
    { "CoreMIDI", "_MIDIEntityGetDestination", midi_fix_ENT_DST, 0, midi_on },
    { "CoreMIDI", "_MIDIEntityGetDevice", midi_fix_ENT_DEV, 0, midi_on },
    { "CoreMIDI", "_MIDIGetNumberOfSources", midi_fix_NSRC, 0, midi_on },
    { "CoreMIDI", "_MIDIGetSource", midi_fix_SRC, 0, midi_on },
    { "CoreMIDI", "_MIDIGetNumberOfDestinations", midi_fix_NDST, 0, midi_on },
    { "CoreMIDI", "_MIDIGetDestination", midi_fix_DST, 0, midi_on },
    { "CoreMIDI", "_MIDIEndpointGetEntity", midi_fix_EP_ENT, 0, midi_on },
    { "CoreMIDI", "_MIDIDestinationCreate", midi_fix_DSTCREATE, 0, midi_on },
    { "CoreMIDI", "_MIDISourceCreate", midi_fix_SRCCREATE, 0, midi_on },
    { "CoreMIDI", "_MIDIEndpointDispose", midi_fix_EPDISPOSE, 0, midi_on },
    { "CoreMIDI", "_MIDIGetNumberOfExternalDevices", midi_fix_NEXT, 0, midi_on },
    { "CoreMIDI", "_MIDIGetExternalDevice", midi_fix_EXT, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectGetIntegerProperty", midi_fix_GETINT, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectSetIntegerProperty", midi_fix_SETINT, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectGetStringProperty", midi_fix_GETSTR, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectSetStringProperty", midi_fix_SETSTR, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectGetDataProperty", midi_fix_GETDATA, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectGetDictionaryProperty", midi_fix_GETDICT, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectGetProperties", midi_fix_GETPROPS, 0, midi_on },
    { "CoreMIDI", "_MIDIObjectFindByUniqueID", midi_fix_FINDUID, 0, midi_on },
    { "CoreMIDI", "_MIDISend", midi_fix_SEND, 0, midi_on },
    { "CoreMIDI", "_MIDISendSysex", midi_fix_SYSEX, 0, midi_on },
    { "CoreMIDI", "_MIDIReceived", midi_fix_RECEIVED, 0, midi_on },
    { "CoreMIDI", "_MIDIFlushOutput", midi_fix_FLUSH, 0, midi_on },
    { "CoreMIDI", "_MIDIRestart", midi_fix_RESTART, 0, midi_on },
    { "CoreMIDI", "_MIDIEndpointGetRefCons", midi_fix_GETREFCONS, 0, midi_on },
    { "CoreMIDI", "_MIDIEndpointSetRefCons", midi_fix_SETREFCONS, 0, midi_on },
    { "CoreMIDI", "_MIDIThruConnectionCreate", midi_fix_THRUCREATE, 0, midi_on },
    { "CoreMIDI", "_MIDIThruConnectionDispose", midi_fix_THRUDISPOSE, 0, midi_on },
    { "CoreMIDI", "_MIDIThruConnectionGetParams", midi_fix_THRUGET, 0, midi_on },
    { "CoreMIDI", "_MIDIThruConnectionSetParams", midi_fix_THRUSET, 0, midi_on },
    { "CoreMIDI", "_MIDIThruConnectionFind", midi_fix_THRUFIND, 0, midi_on },
    { "ColorSync", "_CMGetProfileByAVID", svc_cs_GETBYAVID, 0, svc_cs_on },
    { "ColorSync", "_CMGetSystemProfile", svc_cs_GETSYS, 0, svc_cs_on },
    { "IOBluetooth", "_IOBluetoothLocalDeviceAvailable", svc_bt_AVAIL, 0, svc_dev_on },
    { "IOBluetooth", "_IOBluetoothNumberOfAvailableHIDDevices", svc_bt_NHID, 0, svc_dev_on },
    { "ForceFeedback", "_FFIsForceFeedback", svc_ff_NOIF, 0, svc_dev_on },
    { "ForceFeedback", "_FFCreateDevice", svc_ff_NOIF, 0, svc_dev_on },
    { "ForceFeedback", "_FFReleaseDevice", svc_ff_OK, 0, svc_dev_on },
    { "AddressBook", "_ABGetSharedAddressBook", svc_ab_SHARED, 0, svc_ab_on },
    { "AddressBook", "_ABCopyArrayOfAllPeople", svc_ab_PEOPLE, 0, svc_ab_on },
    { "AddressBook", "_ABCopyArrayOfAllGroups", svc_ab_GROUPS, 0, svc_ab_on },
    { "AddressBook", "_ABGroupCopyArrayOfAllMembers", svc_ab_GMEMBERS, 0, svc_ab_on },
    { "AddressBook", "_ABGroupCopyArrayOfAllSubgroups", svc_ab_GSUBGROUPS, 0, svc_ab_on },
    { "AddressBook", "_ABRecordCopyValue", svc_ab_RECVAL, 0, svc_ab_on },
    { "AddressBook", "_ABRecordCopyUniqueId", svc_ab_RECUID, 0, svc_ab_on },
    { "AddressBook", "_ABRecordCopyRecordType", svc_ab_RECTYPE, 0, svc_ab_on },
    { "AddressBook", "_ABMultiValueCount", svc_ab_MVCOUNT, 0, svc_ab_on },
    { "AddressBook", "_ABMultiValueCopyValueAtIndex", svc_ab_MVVAL, 0, svc_ab_on },
    { "AddressBook", "_ABMultiValueCopyLabelAtIndex", svc_ab_MVLABEL, 0, svc_ab_on },
    { "QuickTime", "_SGInitialize", svc_sg_INIT, 0, svc_sg_on },
    { "QuickTime", "_SGNewChannel", svc_sg_NEWCHAN, 0, svc_sg_on },
    { "QuickTime", "_SGDisposeChannel", svc_sg_OK, 0, svc_sg_on },
    { "QuickTime", "_SGSetChannelBounds", svc_sg_OK, 0, svc_sg_on },
    { "QuickTime", "_SGSetDataProc", svc_sg_DATAPROC, 0, svc_sg_on },
    { "QuickTime", "_SGStartPreview", svc_sg_START, 0, svc_sg_on },
    { "QuickTime", "_SGStartRecord", svc_sg_START, 0, svc_sg_on },
    { "QuickTime", "_SGIdle", svc_sg_IDLE, 0, svc_sg_on },
    { "QuickTime", "_SGGetChannelDeviceList", svc_sg_DEVLIST, 0, svc_sg_on },
    { "QuickTime", "_SGDisposeDeviceList", svc_sg_DISPDEVLIST, 0, svc_sg_on },
    { "QuickTime", "_SGStop", svc_sg_STOP, 0, svc_sg_on },
    { "libssl.0.9.8.dylib", "_SSL_new", svc_ossl_NEW, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_free", svc_ossl_FREE, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_set_fd", svc_ossl_SETFD, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_set_bio", svc_ossl_SETBIO, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_CTX_set_verify", svc_ossl_CTXVERIFY, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_fd", svc_ossl_GETFD, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_set_verify", svc_ossl_SETVERIFY, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_ctrl", svc_ossl_CTRL, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_connect", svc_ossl_CONNECT, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_do_handshake", svc_ossl_CONNECT, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_rbio", svc_ossl_NOOP, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_wbio", svc_ossl_NOOP, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_peer_certificate", svc_ossl_PEERCERT, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_verify_result", svc_ossl_VERIFYRES, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_current_cipher", svc_ossl_NOOP, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_read", svc_ossl_READ, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_write", svc_ossl_WRITE, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_shutdown", svc_ossl_SHUTDOWN, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_get_error", svc_ossl_GETERR, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_pending", svc_ossl_PENDING, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_set_connect_state", svc_ossl_NOOP, 0, svc_ossl_on },
    { "libssl.0.9.8.dylib", "_SSL_set_read_ahead", svc_ossl_NOOP, 0, svc_ossl_on },
    { "CarbonSound", "_SndNewChannel", snd_fix_new, 0, snd_on },
    { "CarbonSound", "_SndDisposeChannel", snd_fix_dispose, 0, snd_on },
    { "CarbonSound", "_SndDoCommand", snd_fix_docmd, 0, snd_on },
    { "CarbonSound", "_SndDoImmediate", snd_fix_doimm, 0, snd_on },
    { "CarbonSound", "_SndChannelStatus", snd_fix_status, 0, snd_on },
    { "CarbonSound", "_SndPlay", snd_fix_play, 0, snd_on },
    { "CarbonSound", "_GetCompressionInfo", snd_fix_compinfo, 0, snd_on },
    { "CarbonSound", "_SysBeep", snd_fix_sysbeep, 0, snd_on },
    { "AudioToolbox", "_AudioServicesCreateSystemSoundID", snd_fix_ss_create, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesDisposeSystemSoundID", snd_fix_ss_dispose, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesPlaySystemSound", snd_fix_ss_play, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesPlayAlertSound", snd_fix_ss_alert, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesAddSystemSoundCompletion", snd_fix_ss_ok, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesRemoveSystemSoundCompletion", snd_fix_ss_ok, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesGetProperty", snd_fix_ss_getprop, 0, snd_audsvc_on },
    { "AudioToolbox", "_AudioServicesSetProperty", snd_fix_ss_setprop, 0, snd_audsvc_on },
    { "CoreVideo", "_CVDisplayLinkCreateWithCGDisplay", cvl_fix_create_display, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkCreateWithActiveCGDisplays", cvl_fix_create_active, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkCreateWithCGDisplays", cvl_fix_create_displays, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkCreateWithOpenGLDisplayMask", cvl_fix_create_glmask, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkRetain", cvl_fix_retain, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkRelease", cvl_fix_release, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkSetOutputCallback", cvl_fix_setcallback, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkStart", cvl_fix_start, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkStop", cvl_fix_stop, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkIsRunning", cvl_fix_isrunning, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkSetPaused", cvl_fix_ok, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext", cvl_fix_ok, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkSetCurrentCGDisplay", cvl_fix_setdisplay, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkGetCurrentCGDisplay", cvl_fix_getdisplay, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkGetNominalOutputVideoRefreshPeriod", cvl_fix_period, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkGetOutputVideoLatency", cvl_fix_latency, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkGetActualOutputVideoRefreshPeriod", cvl_fix_actualperiod, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkGetCurrentTime", cvl_fix_gettime, 0, cvl_on },
    { "CoreVideo", "_CVDisplayLinkTranslateTime", cvl_fix_translate, 0, cvl_on },
    { "AudioUnit", "_AudioUnitSetProperty", au_fix_setprop, 0, au_on },
    { "AudioUnit", "_AudioUnitRender", au_fix_render, 0, au_on },
    { "AudioUnit", "_AudioUnitGetProperty", au_fix_getprop_save, au_ret_getprop, au_on },
    { "AudioUnit", "_AudioUnitGetPropertyInfo", au_fix_getinfo_save, au_ret_getprop, au_on },
    { "CoreAudio", "_AudioHardwareGetProperty", au_fix_hwget, 0, au_on },
    { "CoreAudio", "_AudioHardwareGetPropertyInfo", au_fix_hwinfo, 0, au_on },
    { "CoreAudio", "_AudioDeviceGetProperty", au_fix_devget, 0, au_on },
    { "CoreAudio", "_AudioDeviceGetPropertyInfo", au_fix_devinfo, 0, au_on },
    { "CoreAudio", "_AudioDeviceSetProperty", au_fix_devset, 0, au_on },
    { "CoreAudio", "_AudioDeviceAddIOProc", au_fix_dev_addio, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceCreateIOProcID", au_fix_dev_createio, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceRemoveIOProc", au_fix_dev_removeio, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceDestroyIOProcID", au_fix_dev_removeio, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceStart", au_fix_dev_start, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceStartAtTime", au_fix_dev_start, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceStop", au_fix_dev_stop, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceAddPropertyListener", au_fix_devlis_add, 0, au_halio_on },
    { "CoreAudio", "_AudioDeviceRemovePropertyListener", au_fix_devlis_remove, 0, au_halio_on },
    { "CoreAudio", "_AudioStreamAddPropertyListener", au_fix_objlistener, 0, au_halio_on },
    { "CoreAudio", "_AudioStreamRemovePropertyListener", au_fix_objlistener, 0, au_halio_on },
    { "CoreAudio", "_AudioObjectHasProperty", au_fix_objhas, 0, au_on },
    { "CoreAudio", "_AudioObjectIsPropertySettable", au_fix_objsettable, 0, au_on },
    { "CoreAudio", "_AudioObjectGetPropertyDataSize", au_fix_objsize, 0, au_on },
    { "CoreAudio", "_AudioObjectGetPropertyData", au_fix_objget, 0, au_on },
    { "CoreAudio", "_AudioObjectSetPropertyData", au_fix_objset, 0, au_on },
    { "CoreAudio", "_AudioObjectAddPropertyListener", au_fix_objlis_add, 0, au_on },
    { "CoreAudio", "_AudioObjectRemovePropertyListener", au_fix_objlis_remove, 0, au_on },
    { "AudioUnit", "_AudioUnitSetParameter", au_fix_setparam, 0, au_on },
    { "AudioUnit", "_AudioOutputUnitStart", au_fix_start, 0, au_on },
    { "AudioUnit", "_AudioOutputUnitStop", au_fix_stop, 0, au_on },
    { "AudioUnit", "_AudioUnitAddRenderNotify", au_fix_addnotify, 0, au_on },
    { "AudioUnit", "_AudioUnitRemoveRenderNotify", au_fix_rmnotify, 0, au_on },
    { "AudioUnit", "_AudioComponentInstanceDispose", au_fix_close, 0, au_on },
    { "CarbonCore", "_CloseComponent", au_fix_close, 0, au_on },
    { "HIToolbox", "_GetMBarHeight", 0, fixret_mbarh, want_mbarh },
    { "HIToolbox", "_GetThemeMenuBarHeight", 0, fixret_themembh, want_mbarh },
    { "HIToolbox", "_ShowWindow", fix_showwin_mbar, 0, want_mbarnudge },
    { "HIToolbox", "_HideMenuBar", fix_hidembar, 0, want_mbarh },
    { "HIToolbox", "_SetSystemUIMode", fix_setuimode, 0, want_mbarh },
    { "HIToolbox", "_ShowMenuBar", fix_showmbar, 0, want_mbarh },
    { "HIToolbox", "_ShowHide", fix_showhide_mbar, 0, want_mbarnudge },
    { "HIToolbox", "_TransitionWindow", fix_transwin_mbar, 0, want_mbarnudge },
    { "HIServices", "_GetFrontProcess", fix_frontproc, 0, want_frontfix },
    { "HIServices", "__GetFrontUIProcess", fix_frontproc, 0, want_frontfix },
    { "HIServices", "_SameProcess", fix_sameprocess, 0, want_sameprocfix },
    { "HIServices", "_ShowHideProcess", fix_showhideprocess, 0, want_apphide },
    { "HIServices", "_TransformProcessType", fix_transformprocess, 0, want_transformfix },
    { "HIToolbox", "_TSMProcessRawKeyEvent", fix_tsmkey, fixret_tsmkey, want_tsmkey },
    { "HIToolbox", "_KeyEventDeQueuedObserver", fix_keydeq, 0, want_tsmkey },
    { "CarbonCore", "_Gestalt", fix_gestalt, 0, 0 },
    { "CarbonCore", "_GetScriptManagerVariable", 0, fixret_smvar, want_kchrfix },
    { "ATS", "_FOFindEncoding", fix_fofind, fixret_fofind, want_fohebfix },
    { "ATS", "_FOApplyEncoding", fix_foapply, fixret_foapply, want_fohebfix },
    { "ATS", "_FOApplyUnicodeEncoding", fix_foapplyu, fixret_foapplyu, want_fohebfix },
    { "AppKit", "-[NSWindow deminiaturize:]", 0, fixret_deminiaturize, want_deminpost },
};
#include <sys/time.h>
static double hl_now(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec % 1000 + tv.tv_usec / 1e6; }   /* (seconds, for HOOKLOG) */
/* PPCX_HOOKLOG=lib:sym,lib:sym...: log calls of those guest functions (arguments, caller, result) */
CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
static __thread u32 t_hlargs[8];   /* the arguments of the logged call (PPCX_HOOKMEMRET) */
static void hooklog_fix(cpu_t *c) {
    char w[96];
    memcpy(t_hlargs, &c->gpr[3], sizeof t_hlargs);
    fprintf(stderr, "[hooklog %.3f t%x] %s(%08x %08x %08x %08x %08x %08x) from %s\n", hl_now(), c->thread_port, t_cur->sym + 1, c->gpr[3], c->gpr[4], c->gpr[5], c->gpr[6], c->gpr[7], c->gpr[8], guest_where(c->lr, w, sizeof w));
    if (getenv("PPCX_HOOKCODE")) {   /* the caller's code: 64 words before the return address, 8 after */
        int k, dep = atoi(getenv("PPCX_HOOKCODE")); u32 at = c->lr;   /* (=N > 1: the N-1th caller up the chain) */
        {   u32 sp = c->gpr[1]; for (k = 1; k < dep && sp && sp < 0xfffff000u; k++) { sp = ld32(sp); if (sp) at = ld32(sp + 8); } }
        fprintf(stderr, "[hooklog]   code at %08x:", at - 256);
        for (k = -64; k < 8; k++) fprintf(stderr, "%s%08x", k == 0 ? " | " : " ", ld32(at + 4u * (u32)k));
        fprintf(stderr, "\n[hooklog]   r1 %08x lr-chain", c->gpr[1]);
        {   u32 sp = c->gpr[1]; char wb[96]; for (k = 0; k < 8 && sp && sp < 0xfffff000u; k++) { sp = ld32(sp); if (sp) fprintf(stderr, " %s", guest_where(ld32(sp + 8), wb, sizeof wb)); } }
        fprintf(stderr, "\n");
    }
    if (getenv("PPCX_HOOKCSTR")) {   /* PPCX_HOOKCSTR=r: that argument register as a C string (a syslog format, a path) */
        int r = atoi(getenv("PPCX_HOOKCSTR")); u32 a = r >= 3 && r <= 10 ? c->gpr[r] : 0; char b[200] = ""; int k;
        for (k = 0; a && k < (int)sizeof b - 1 && mem_mapped(a + (u32)k, 1); k++) { b[k] = (char)ld8(a + (u32)k); if (!b[k]) break; }
        fprintf(stderr, "[hooklog]   r%d: \"%s\"\n", r, b);
    }
    if (getenv("PPCX_HOOKSTR")) {   /* PPCX_HOOKSTR=r: that argument register as a CFString */
        int r = atoi(getenv("PPCX_HOOKSTR")); CFStringRef st; char b[200] = "";
        if (r >= 3 && r <= 10 && c->gpr[r] && (st = guest_cfstring_native(c, c->gpr[r]))) { CFStringGetCString(st, b, sizeof b, kCFStringEncodingUTF8); CFRelease(st); }
        fprintf(stderr, "[hooklog]   r%d: \"%s\"\n", r, b);
    }
    if (getenv("PPCX_HOOKFP")) {    /* the floating-point arguments f1-f3 */
        double d[3]; int k; for (k = 0; k < 3; k++) memcpy(&d[k], &c->fpr[k + 1], 8);
        fprintf(stderr, "[hooklog]   f1 %g f2 %g f3 %g\n", d[0], d[1], d[2]);
        if (atoi(getenv("PPCX_HOOKFP")) == 14) {   /* =14: the non-volatile f14-f31 as well */
            double v; int j, o; char b[512]; o = snprintf(b, sizeof b, "[hooklog]   t%x f14-f31:", c->thread_port);
            for (j = 14; j < 32; j++) { memcpy(&v, &c->fpr[j], 8); o += snprintf(b + o, sizeof b - (size_t)o, " %g", v); }
            fprintf(stderr, "%s\n", b);
        }
    }
    if (getenv("PPCX_HOOKMEM")) {   /* PPCX_HOOKMEM=r[+off]:n: n words at the address in that argument register (plus off, hex) */
        int r = atoi(getenv("PPCX_HOOKMEM")), n = 4, k; const char *col = strchr(getenv("PPCX_HOOKMEM"), ':'), *pl = strchr(getenv("PPCX_HOOKMEM"), '+');
        u32 off = pl && (!col || pl < col) ? (u32)strtoul(pl + 1, 0, 16) : 0;
        if (col) n = atoi(col + 1);
        if (r >= 3 && r <= 10) {
            u32 a = c->gpr[r] + off;
            fprintf(stderr, "[hooklog]   *r%d:", r);
            for (k = 0; k < n && k < 64 && mem_mapped(a + 4u * (u32)k, 4); k++) fprintf(stderr, " %08x", ld32(a + 4u * (u32)k));
            fprintf(stderr, "\n");
        }
    }
    {   /* PPCX_HOOKDEREF=image:offset,...: the word there, and the words it points to (two levels) */
        const char *pk = getenv("PPCX_HOOKDEREF");
        while (pk && *pk) {
            char im[64]; const char *col = strchr(pk, ':'), *com = strchr(pk, ','); u32 a, v1 = 0, v2 = 0, v3 = 0;
            if (!col) break;
            snprintf(im, sizeof im, "%.*s", (int)(col - pk), pk);
            a = guest_image_text(im) + (u32)strtoul(col + 1, 0, 16);
            if (mem_mapped(a, 4)) { v1 = ld32(a); if (mem_mapped(v1, 4)) { v2 = ld32(v1); if (mem_mapped(v2, 4)) v3 = ld32(v2); } }
            fprintf(stderr, "[hooklog]   %s: %08x -> %08x -> %08x -> %08x\n", im, a, v1, v2, v3);
            pk = com ? com + 1 : 0;
        }
    }
}
static void hooklog_ret(cpu_t *c, u32 a0) {
    fprintf(stderr, "[hooklog %.3f t%x] %s(%08x) -> %08x\n", hl_now(), c->thread_port, t_cur->sym + 1, a0, c->gpr[3]);
    if (getenv("PPCX_HOOKFP") && atoi(getenv("PPCX_HOOKFP")) == 14) {   /* (the non-volatile FPRs after the call) */
        double v; int j, o; char b[512]; o = snprintf(b, sizeof b, "[hooklog]   t%x after, f14-f31:", c->thread_port);
        for (j = 14; j < 32; j++) { memcpy(&v, &c->fpr[j], 8); o += snprintf(b + o, sizeof b - (size_t)o, " %g", v); }
        fprintf(stderr, "%s\n", b);
    }
    if (getenv("PPCX_HOOKMEMRET")) {   /* PPCX_HOOKMEMRET=n (or r:n): n words at the first argument (or register r at entry), after the call */
        const char *e = getenv("PPCX_HOOKMEMRET"), *col = strchr(e, ':');
        int r = col ? atoi(e) : 3, n = atoi(col ? col + 1 : e), k; u32 p = r == 3 ? a0 : (r >= 4 && r <= 10 ? t_hlargs[r - 3] : 0);
        fprintf(stderr, "[hooklog]   after, *r%d:", r);
        for (k = 0; k < n && k < 64 && mem_mapped(p + 4u * (u32)k, 4); k++) fprintf(stderr, " %08x", ld32(p + 4u * (u32)k));
        fprintf(stderr, "\n");
    }
}
void guest_init(void) {
    const char *e = getenv("PPCX_HOOKLOG");
    int n = (int)(sizeof g_fixes / sizeof g_fixes[0]), k = 0;
    hook_def_t *d;
    char *s, *tok, *save;
    g_defs = g_fixes; g_ndefs = n;
    if (!e || !(d = calloc((size_t)n + 64, sizeof *d)) || !(s = strdup(e))) return;
    for (tok = strtok_r(s, ",", &save); tok && k < 64; tok = strtok_r(0, ",", &save)) {
        char *col = strchr(tok, ':'), *sym;
        if (!col) continue;
        *col = 0;
        if (!(sym = malloc(strlen(col + 1) + 2))) continue;
        sprintf(sym, (col[1] == '-' || col[1] == '+') ? "%s" : "_%s", col + 1);   /* (an Objective-C method: as it is) */
        /* (PPCX_HOOKNORET=1: calls only, the return address left alone - an exception unwinding through a
           frame whose return goes to the result logger finds no unwind information there and terminates) */
        d[k].lib = tok; d[k].sym = sym; d[k].fix = hooklog_fix; d[k].fixret = getenv("PPCX_HOOKNORET") ? 0 : hooklog_ret; k++;
    }
    memcpy(d + k, g_fixes, sizeof g_fixes);       /* (first: a function with a fix of its own is logged too, its fix runs after) */
    g_defs = d; g_ndefs = n + k;
    {   const char *ha = getenv("PPCX_HOOKADDR"); hook_def_t *d2; int j;
        if (!ha || !(d2 = calloc((size_t)g_ndefs + 16, sizeof *d2))) return;
        memcpy(d2, g_defs, (size_t)g_ndefs * sizeof *d2);
        g_haddr_def0 = g_ndefs;
        for (j = 0; *ha && j < 16; j++) {
            char *e, *nm = malloc(16); u32 a = (u32)strtoul(ha, &e, 16);
            if (!nm || e == ha) break;
            snprintf(nm, 16, "_f%08x", a);
            d2[g_ndefs + j].lib = "@"; d2[g_ndefs + j].sym = nm; d2[g_ndefs + j].fix = hooklog_fix; d2[g_ndefs + j].fixret = getenv("PPCX_HOOKNORET") ? 0 : hooklog_ret;
            g_haddr[j] = a; ha = *e == ',' ? e + 1 : e;
        }
        g_nhaddr = j; g_defs = d2; g_ndefs += j;
    }
}

/* ================= CF objects across the boundary (liboah oah_cf_to_guest, oah_guest_str_native) =================
   The guest has its own CoreFoundation: a native CF object is rebuilt with the guest's CF functions
   (strings, numbers, booleans, arrays, dictionaries; anything else becomes NULL). */
enum { G_DICT_NEW, G_DICT_SET, G_ARR_NEW, G_ARR_ADD, G_NUM_NEW, G_STR_NEW, G_RELEASE, G_DKEYCB, G_DVALCB, G_ACB, G_TRUE, G_FALSE, G_DATE_NEW, G_NCF };
static const char *g_cf_fn_names[G_NCF] = { "_CFDictionaryCreateMutable", "_CFDictionarySetValue", "_CFArrayCreateMutable", "_CFArrayAppendValue",
    "_CFNumberCreate", "_CFStringCreateWithCString", "_CFRelease", "_kCFTypeDictionaryKeyCallBacks", "_kCFTypeDictionaryValueCallBacks",
    "_kCFTypeArrayCallBacks", "_kCFBooleanTrue", "_kCFBooleanFalse", "_CFDateCreate" };
static u32 g_cf_fns[G_NCF]; static int g_cf_state;
static int gcf_load(void) {
    int i, st = 1;       /* (g_cf_state last: another thread may ask meanwhile) */
    if (g_cf_state) return g_cf_state == 1;
    if (!guest_sym("CoreFoundation", "_CFRelease")) return 0;   /* not loaded yet: try again later */
    for (i = 0; i < G_NCF; i++) if (!(g_cf_fns[i] = guest_sym("CoreFoundation", g_cf_fn_names[i]))) st = 2;
    __atomic_store_n(&g_cf_state, st, __ATOMIC_RELEASE);
    return st == 1;
}
static u32 guest_cf_call(cpu_t *c, int f, int n, u32 a0, u32 a1, u32 a2, u32 a3) { u32 a[4] = { a0, a1, a2, a3 }; return guest_call(c, g_cf_fns[f], n, a); }
void guest_cf_release(cpu_t *c, u32 o) { if (o && gcf_load()) guest_cf_call(c, G_RELEASE, 1, o, 0, 0, 0); }
u32 ls_asn_from_native(cpu_t *c, CFTypeRef o);
u32 guest_cf_from_native(cpu_t *c, CFTypeRef o) {
    CFTypeID t;
    u32 m, r = 0;
    if (!o || !gcf_load()) return 0;
    t = CFGetTypeID(o);
    m = guest_scratch_mark();
    if (t == CFStringGetTypeID()) {
        char buf[4096];
        if (CFStringGetCString((CFStringRef)o, buf, sizeof buf, kCFStringEncodingUTF8)) r = guest_cf_call(c, G_STR_NEW, 3, 0, guest_strdup(buf), 0x08000100u, 0);
    } else if (t == CFBooleanGetTypeID()) r = ld32(g_cf_fns[o == kCFBooleanTrue ? G_TRUE : G_FALSE]);
    else if (t == CFNumberGetTypeID()) {
        u32 be = guest_scratch(8);
        if (CFNumberIsFloatType((CFNumberRef)o)) { double d; u64 u; CFNumberGetValue((CFNumberRef)o, kCFNumberFloat64Type, &d); memcpy(&u, &d, 8); st64(be, u); r = guest_cf_call(c, G_NUM_NEW, 3, 0, kCFNumberFloat64Type, be, 0); }
        else { long long v; CFNumberGetValue((CFNumberRef)o, kCFNumberSInt64Type, &v); st64(be, (u64)v); r = guest_cf_call(c, G_NUM_NEW, 3, 0, kCFNumberSInt64Type, be, 0); }
    } else if (t == CFDateGetTypeID()) {
        double d = CFDateGetAbsoluteTime((CFDateRef)o); u64 f1 = c->fpr[1];
        memcpy(&c->fpr[1], &d, 8); r = guest_cf_call(c, G_DATE_NEW, 1, 0, 0, 0, 0); c->fpr[1] = f1;
    } else if (t == CFArrayGetTypeID()) {
        CFIndex i, n = CFArrayGetCount((CFArrayRef)o);
        r = guest_cf_call(c, G_ARR_NEW, 3, 0, 0, g_cf_fns[G_ACB], 0);
        for (i = 0; r && i < n; i++) { u32 gv = guest_cf_from_native(c, CFArrayGetValueAtIndex((CFArrayRef)o, i)); if (gv) { guest_cf_call(c, G_ARR_ADD, 2, r, gv, 0, 0); guest_cf_call(c, G_RELEASE, 1, gv, 0, 0, 0); } }
    } else if (t == CFURLGetTypeID()) {               /* (by its absolute string: file URLs as they are, paths of this Mac) */
        static u32 fstr, furl; CFURLRef ab = CFURLCopyAbsoluteURL((CFURLRef)o); char buf[4096];
        if (!fstr) { fstr = guest_sym("CoreFoundation", "_CFStringCreateWithCString"); furl = guest_sym("CoreFoundation", "_CFURLCreateWithString"); }
        if (ab && fstr && furl && CFStringGetCString(CFURLGetString(ab), buf, sizeof buf, kCFStringEncodingUTF8)) {
            u32 a[3] = { 0, guest_strdup(buf), 0x08000100u }, gs = guest_call(c, fstr, 3, a);
            if (gs) { u32 b2[3] = { 0, gs, 0 }; r = guest_call(c, furl, 3, b2); guest_cf_call(c, G_RELEASE, 1, gs, 0, 0, 0); }
        }
        if (ab) CFRelease(ab);
    } else if (t == CFDictionaryGetTypeID()) {
        CFIndex i, n = CFDictionaryGetCount((CFDictionaryRef)o);
        const void **k = malloc((size_t)n * 2 * sizeof(void *) + 1), **v = k + n;
        r = guest_cf_call(c, G_DICT_NEW, 4, 0, 0, g_cf_fns[G_DKEYCB], g_cf_fns[G_DVALCB]);
        CFDictionaryGetKeysAndValues((CFDictionaryRef)o, k, v);
        for (i = 0; r && i < n; i++) {
            u32 gk = guest_cf_from_native(c, k[i]), gv = gk ? guest_cf_from_native(c, v[i]) : 0;
            if (gk && gv) guest_cf_call(c, G_DICT_SET, 3, r, gk, gv, 0);
            if (gk) guest_cf_call(c, G_RELEASE, 1, gk, 0, 0, 0);
            if (gv) guest_cf_call(c, G_RELEASE, 1, gv, 0, 0, 0);
        }
        free(k);
    } else r = ls_asn_from_native(c, o);      /* (an application's LSASN: bridge.c) */
    guest_scratch_release(m);
    return r;
}
/* a guest CFString as a native one (NULL if not convertible) */
CFStringRef guest_cfstring_native(cpu_t *c, u32 gs) {
    static u32 f;
    u32 m, b, a[4]; char buf[4096]; CFStringRef r = 0;
    if (!gs) return 0;
    if (!f) f = guest_sym("CoreFoundation", "_CFStringGetCString");
    if (!f) return 0;
    m = guest_scratch_mark(); b = guest_scratch(sizeof buf);
    a[0] = gs; a[1] = b; a[2] = sizeof buf; a[3] = 0x08000100u;
    if (guest_call(c, f, 4, a) & 0xff) { mem_copyin(buf, b, sizeof buf); buf[sizeof buf - 1] = 0; r = CFStringCreateWithCString(0, buf, kCFStringEncodingUTF8); }
    guest_scratch_release(m);
    return r;
}
/* a new guest dictionary (CFType callbacks) and setting one of its values */
u32 guest_cf_dict_new(cpu_t *c) { return gcf_load() ? guest_cf_call(c, G_DICT_NEW, 4, 0, 0, g_cf_fns[G_DKEYCB], g_cf_fns[G_DVALCB]) : 0; }
void guest_cf_dict_set(cpu_t *c, u32 d, u32 k, u32 v) { if (gcf_load() && d && k && v) guest_cf_call(c, G_DICT_SET, 3, d, k, v, 0); }
u32 guest_cf_str(cpu_t *c, const char *s) { u32 m = guest_scratch_mark(), r = gcf_load() ? guest_cf_call(c, G_STR_NEW, 3, 0, guest_strdup(s), 0x08000100u, 0) : 0; guest_scratch_release(m); return r; }
u32 guest_cf_bool(int v) { return gcf_load() ? ld32(g_cf_fns[v ? G_TRUE : G_FALSE]) : 0; }
