/* guest.c - native code working with guest code: nested calls into the guest (callbacks), guest
   symbol lookup, scratch memory, and hooks on guest functions (an entry
   callback that may adjust or skip the call, and a return callback that may adjust the result).

   A nested call runs on the calling thread's cpu: its registers are saved, the call returns to a
   stub (host call H_GRET) that ends the nested run, and the registers come back. A hooked function's
   first two instructions are replaced by a host call (H_HOOK + i) and a blr; its trampoline holds
   the two original instructions and a host call that continues at fn + 8. */
#include "ppcx.h"
#include <stddef.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <dlfcn.h>
#include <CoreGraphics/CoreGraphics.h>
#include <pthread.h>
#include <time.h>
#include <sys/time.h>

#define H_GRET 0x2fffu
#define H_HOOK 0x10000u
#define H_HOOKRET 0x14000u
#define H_HOOKGO 0x18000u
/* (4096 since Dec 11: HOOK 0x10000-0x10fff, HOOKRET 0x14000-0x14fff, HOOKGO 0x18000-0x18fff, above every other
   host-call range (the call number has 25 bits; only commpage calls under 32 are compiled inline by the JIT);
   up to 0x4000 each fits. GarageBand used 728 of 1024. Before, 1024 at 0x3000-0x3fff. With 512 the
   table was full by the time GarageBand loaded CoreMIDI (512 hooks attached, among them today's Spotlight, image
   and audio ones): none of CoreMIDI's were made, the guest's own MIDIClientCreate found no MIDIServer, Logic's
   CoreMidiInit returned before ReInstallFastTimer installed the sequencer's Time Manager tasks, and the
   sequencer stalled - "Sequencer engine timed out after 800 milliseconds", a "MIDI or audio drivers" alert.) */
#define NHOOK 4096

static u32 g_codepage, g_codeused; /* guest page(s) holding our stubs and trampolines */
static pthread_mutex_t g_code_lock = PTHREAD_MUTEX_INITIALIZER;

void guest_fork(int ph) {
    if (ph == 0)
        pthread_mutex_lock(&g_code_lock);
    else if (ph == 1)
        pthread_mutex_unlock(&g_code_lock);
    else
        pthread_mutex_init(&g_code_lock, 0);
}

static u32 code_alloc(u32 nwords) {
    u32 a;
    pthread_mutex_lock(&g_code_lock);
    if (!g_codepage || g_codeused + 4 * nwords > 0x10000) {
        g_codepage = (u32)mem_alloc(0x8f000000u, 0x10000, MEM_LOW);
        g_codeused = 0;
    }
    a = g_codepage ? g_codepage + g_codeused : 0;
    g_codeused += 4 * nwords;
    pthread_mutex_unlock(&g_code_lock);
    return a;
}

static u32 g_return_stub; /* the nested-call return stub */

/* ---- scratch: per-thread guest memory for a native helper's arguments (a stack, reset by mark) ---- */
static __thread u32 t_scratch, t_scratch_top; /* (always below 4 GB: a u32 holds a scratch address) */

u32 guest_scratch(u32 n) {
    u32 a;
    if (!t_scratch) {
        t_scratch = (u32)mem_alloc(0x80000000u, 0x40000, MEM_LOW);
        t_scratch_top = 0;
    }
    n = (n + 15) & ~15u;
    if (!t_scratch || t_scratch_top + n > 0x40000) return 0;
    a = t_scratch + t_scratch_top;
    t_scratch_top += n;
    memset(GPTR(a), 0, n);
    return a;
}

u32 guest_scratch_mark(void) {
    return t_scratch_top;
}

void guest_scratch_release(u32 mark) {
    t_scratch_top = mark;
}

u32 guest_strdup(const char *s) {
    u32 n = (u32)strlen(s) + 1, a = guest_scratch(n);
    if (a) mem_copyout(a, s, n);
    return a;
}

/* ---- nested calls ---- */
ga_t guest_call(cpu_t *c, u32 fn, int n, const ga_t *args) {
    reg_t a[32];
    int k;
    if (n > 32) n = 32;
    for (k = 0; k < n; k++) a[k] = g2r(args[k]);
    return guest_callr(c, fn, n, a);
}

/* Calls guest function fn with n arguments (whole registers) from host code and runs it to its return; the result
   is r3. The guest's registers are as before afterwards. */
ga_t guest_callr(cpu_t *c, u32 fn, int n, const reg_t *args) {
    cpu_t save = *c;
    int k;
    if (!g_return_stub) {
        u32 a = code_alloc(2);
        st32(a, 0x04000000u | H_GRET);
        st32(a + 4, 0x4e800020u);
        g_return_stub = a;
    }
    for (k = 0; k < n && k < 8; k++) c->gpr[3 + k] = args[k];
    /* (more arguments go in the caller's parameter area at r1 + 24 + 4k) */
    if (n > 8) {
        c->gpr[1] = (reg_t)(ga_of(c->gpr[1]) - 64 - (WSZ == 8 ? 320 : 0) - WSZ * (u32)n) & ~(reg_t)15;
        for (k = 8; k < n; k++) stl(c->gpr[1] + 6 * WSZ + WSZ * (u32)k, args[k]);
    } else
        c->gpr[1] = (reg_t)(ga_of(c->gpr[1]) - (WSZ == 8 ? 512 : 256)) & ~(reg_t)15; /* below the red zone */
    stl(c->gpr[1], save.gpr[1]); /* back chain */
    c->lr = g_return_stub;
    c->pc = fn;
    c->nest++;
    {
        int depth = c->nest;
        cpu_run_until(c, depth);
    }
    {
        reg_t r3 = c->gpr[3], r4 = c->gpr[4];
        u64 f1 = c->fpr[1], f[6];
        memcpy(f, &c->fpr[1], sizeof f);
        int stop = c->stop, code = c->exit_code;
        u64 ninsn = c->ninsn;
        /* (not what other threads write: a garbage collector's thread_suspend, pending at the save and over since, came
           back with it and the thread stopped for good - Xcode 3) */
        memcpy(c, &save, offsetof(cpu_t, setst));
        c->ninsn = ninsn;
        c->stop = stop;
        bb_rekick(c);
        c->exit_code = code;
        c->ret_r4 = ga_of(r4);
        c->ret_f1 = f1;
        memcpy(c->ret_f, f, sizeof f);
        c->ret_w3 = r3;
        c->ret_w4 = r4;
        return ga_of(r3);
    }
}

/* ---- guest images and their symbols ---- */
static struct {
    char key[64], path[1024];
    u32 text, off;
} g_images[2048];

static int g_nimages;

void guest_note_image(const char *path, u32 text, u32 off) {
    const char *b = strrchr(path, '/');
    char k[64], *d;
    if (g_nimages >= (int)(sizeof g_images / sizeof g_images[0])) return;
    snprintf(k, sizeof k, "%s", b ? b + 1 : path);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    pthread_mutex_lock(&g_code_lock);
    snprintf(g_images[g_nimages].key, sizeof g_images[0].key, "%s", k);
    snprintf(g_images[g_nimages].path, sizeof g_images[0].path, "%s", path);
    g_images[g_nimages].text = text;
    g_images[g_nimages].off = off;
    g_nimages++;
    pthread_mutex_unlock(&g_code_lock);
}

u32 guest_image_text(const char *key) {
    int i;
    for (i = 0; i < g_nimages; i++)
        if (!strcmp(g_images[i].key, key)) return g_images[i].text;
    return 0;
}

/* where a guest address is: "image+offset from its text" (for traces) */
const char *guest_where(u32 a, char *buf, int n) {
    int i, best = -1;
    for (i = 0; i < g_nimages; i++)
        if (g_images[i].text <= a && (best < 0 || g_images[i].text > g_images[best].text)) best = i;
    if (best < 0)
        snprintf(buf, (size_t)n, "%08x", a);
    else
        snprintf(buf, (size_t)n, "%s+%#x", g_images[best].key, a - g_images[best].text);
    return buf;
}

/* lib: the image's file name ("CarbonCore", "libSystem.B.dylib"); 0 if not loaded or not found */
u32 guest_sym(const char *lib, const char *sym) {
    int i;
    for (i = g_nimages - 1; i >= 0; i--)
        if (!strcmp(g_images[i].key, lib)) {
            int fd = open(g_images[i].path, O_RDONLY);
            u32 v;
            if (fd < 0) return 0;
            v = sys_macho_sym(fd, g_images[i].off, sym);
            close(fd);
            return v ? g_images[i].text + v : 0;
        }
    return 0;
}

extern void iosurf_create(cpu_t *), iosurf_lookup(cpu_t *), iosurf_get_id(cpu_t *), iosurf_get_width(cpu_t *),
    iosurf_get_height(cpu_t *), iosurf_get_bpr(cpu_t *), iosurf_get_bpe(cpu_t *), iosurf_get_alloc_size(cpu_t *),
    iosurf_get_pixfmt(cpu_t *), iosurf_get_base(cpu_t *), iosurf_get_seed(cpu_t *), iosurf_lock(cpu_t *),
    iosurf_unlock(cpu_t *), iosurf_inc_use(cpu_t *), iosurf_dec_use(cpu_t *), iosurf_is_in_use(cpu_t *),
    iosurf_prop_max(cpu_t *), iosurf_prop_align(cpu_t *), iosurf_align_prop(cpu_t *), iosurf_copy_val(cpu_t *),
    iosurf_set_val(cpu_t *), iosurf_rem_val(cpu_t *), iosurf_plane_count(cpu_t *), iosurf_ok_zero(cpu_t *);
extern int iosurf_enabled(void);

/* ---- hooks ---- */
typedef struct {
    const char *lib, *sym;
    hook_fix_t fix;
    hook_ret_t fixret;
    int (*want)(void);
} hook_def_t;

static const hook_def_t *g_hook_defs;
static int g_ndefs;

int hook_wants(const char *file) {
    char k[64], *d;
    int i;
    snprintf(k, sizeof k, "%s", file);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    for (i = 0; i < g_ndefs; i++)
        if (!strcmp(g_hook_defs[i].lib, k)) return 1;
    return 0;
}

static struct {
    int def;
    u32 fn, tramp, w0, w1;
} g_hooks[NHOOK];

static int g_nhooks;

/* calls whose return is hooked: return address, hook, first argument, stack pointer */
typedef struct {
    u32 lr[256], id[256];
    ga_t a0[256], r1[256];
    int sp;
} hstack_t;

static __thread hstack_t *t_hook_stack;
static __thread int t_skip;
static __thread ga_t t_skip_ret;
static __thread int t_passthru;
static __thread const hook_def_t *t_cur; /* the hook being run (PPCX_HOOKLOG) */

/* a guest thread ends: its scratch memory (256 KB of the guest's 4 GB for every thread that ever used some) and its
 * hook stack go */
void guest_thread_end(void) {
    if (t_scratch) mem_free(t_scratch, 0x40000);
    free(t_hook_stack);
    t_scratch = t_scratch_top = 0;
    t_hook_stack = 0;
}

/* the entry of the call that returns now, through hook h: the last one with this hook and this stack pointer. Not
   simply the last one: a longjmp or an exception out of a hooked function leaves its entry behind, and the next return
   went to that call's caller */
static int hstack_find(const cpu_t *c, u32 h) {
    int k;
    for (k = t_hook_stack->sp - 1; k >= 0; k--)
        if (t_hook_stack->id[k] == h && t_hook_stack->r1[k] == ga_of(c->gpr[1])) return k;
    return t_hook_stack->sp - 1;
}

static void hstack_remove(int k) {
    int n = --t_hook_stack->sp - k;
    memmove(&t_hook_stack->lr[k], &t_hook_stack->lr[k + 1], (size_t)n * sizeof t_hook_stack->lr[0]);
    memmove(&t_hook_stack->id[k], &t_hook_stack->id[k + 1], (size_t)n * sizeof t_hook_stack->id[0]);
    memmove(&t_hook_stack->a0[k], &t_hook_stack->a0[k + 1], (size_t)n * sizeof t_hook_stack->a0[0]);
    memmove(&t_hook_stack->r1[k], &t_hook_stack->r1[k + 1], (size_t)n * sizeof t_hook_stack->r1[0]);
}

void hook_skip(ga_t ret) {
    t_skip = 1;
    t_skip_ret = ret;
}

static __thread u32 t_skip_hi;

void hook_skip64(u64 ret) {
    t_skip = 2;
    t_skip_ret = ga_of(ret);
    t_skip_hi = (u32)(ret >> 32);
}
#ifdef PPCX64
__thread u32 t_gints[8];
__thread unsigned t_ngints;
#endif
void hook_passthru(void) {
    t_passthru = 1;
}

/* hook the function at fn with definition i; 0 when it cannot be */
static int hook_at(int i, u32 fn, const char *k) {
    u32 t, w0, w1;
    if (g_nhooks >= NHOOK) { /* (said once, whatever the trace level: hooks missing are hard to see) */
        static int said;
        if (!said++)
            fprintf(stderr, "ppcx: the hook table is full (%d): %s %s and later ones not hooked\n", NHOOK, k,
                g_hook_defs[i].sym);
        return -1;
    }
    w0 = ld32(fn);
    w1 = 0;
    /* only the first instruction is replaced. It runs from the trampoline, then the function goes
       on at fn + 4; an unconditional branch or the PIC "bcl 20,31,$+4" is done by the hook itself */
    if ((w0 >> 26) == 16 || ((w0 >> 26) == 18 && (w0 & 1))) {
        TR(1, "[hook] %s %s: starts with a call or conditional branch, not hooked\n", k, g_hook_defs[i].sym);
        return -1;
    }
    if ((w0 >> 26) == 18 || w0 == 0x429f0005u)
        t = 0;
    else {
        t = code_alloc(2);
        st32(t, w0);
        st32(t + 4, 0x04000000u | (H_HOOKGO + (u32)g_nhooks));
    }
    g_hooks[g_nhooks].def = i;
    g_hooks[g_nhooks].fn = fn;
    g_hooks[g_nhooks].tramp = t;
    g_hooks[g_nhooks].w0 = w0;
    g_hooks[g_nhooks].w1 = w1;
    st32(fn, 0x04000000u | (H_HOOK + (u32)g_nhooks));
    /* (PPCX_HOOKADDR: code that may have run already) */
    {
        void jit_invalidate(u32, u32);
        jit_invalidate(fn, 4);
    }
    TR(1, "[hook] %s %s at %08x\n", k, g_hook_defs[i].sym, fn);
    g_nhooks++;
    if (g_nhooks == NHOOK - NHOOK / 8)
        fprintf(stderr, "ppcx: the hook table is 7/8 full (%d of %d)\n", g_nhooks, NHOOK);
    if (getenv("PPCX_HOOKCOUNT")) fprintf(stderr, "[hooks] %d: %s %s\n", g_nhooks, k, g_hook_defs[i].sym);
    return 0;
}

/* PPCX_HOOKADDR=hex,...: log calls of the functions at those guest addresses (CFM code, say), hooked
   once their code is there (checked at each hooked call: add a PPCX_HOOKLOG function called before) */
static u32 g_haddr[16];
static int g_nhaddr, g_haddr_def0;

static void hookaddr_try(void) {
    int k;
    for (k = 0; k < g_nhaddr; k++) {
        u32 a = g_haddr[k];
        if (!a || !mem_mapped(a, 4) || !ld32(a)) continue;
        {
            int r = hook_at(g_haddr_def0 + k, a, "addr");
            fprintf(stderr, "[hooklog] PPCX_HOOKADDR %08x (%08x): %s\n", a, ld32(a), r ? "not hooked" : "hooked");
        }
        g_haddr[k] = 0;
    }
}

/* the image at text (key: its file name) has been mapped: hook what the tables name */
void hook_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    char k[64], *d;
    int i;
    snprintf(k, sizeof k, "%s", file);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    for (i = 0; i < g_ndefs; i++) {
        u32 v;
        if (strcmp(g_hook_defs[i].lib, k) || (g_hook_defs[i].want && !g_hook_defs[i].want()) ||
            !(v = lookup(ctx, g_hook_defs[i].sym)))
            continue;
        hook_at(i, text + v, k);
    }
}

/* a guest function done by the host: its address (a host call and a blr). fn reads the arguments from the
   registers and leaves the result in r3; it returns to LR. For the function tables of plug-in
   interfaces the guest calls through (hidold.c). 0 when all NHFN are used. */
#define H_HFN 0x8000u
#define NHFN 256
static void (*g_host_funcs[NHFN])(cpu_t *);
static int g_nhost_funcs;

u32 guest_hostfn(void (*fn)(cpu_t *)) {
    u32 a;
    int i;
    pthread_mutex_lock(&g_code_lock);
    if (g_nhost_funcs >= NHFN) {
        pthread_mutex_unlock(&g_code_lock);
        return 0;
    }
    i = g_nhost_funcs++;
    g_host_funcs[i] = fn;
    pthread_mutex_unlock(&g_code_lock);
    a = code_alloc(2);
    st32(a, 0x04000000u | (H_HFN + (u32)i));
    st32(a + 4, 0x4e800020u);
    return a;
}

/* host calls of this file; 0 when handled (c->pc set), -1 if not ours */
int guest_hostcall(cpu_t *c, u32 n) {
    if (n == H_GRET) {
        c->nest--;
        return 0;
    }
    if (n >= H_HFN && n < H_HFN + NHFN) {
        g_host_funcs[n - H_HFN](c);
        c->pc = c->lr;
        return 0;
    }
    if (n >= H_HOOK && n < H_HOOK + NHOOK) {
        int h = (int)(n - H_HOOK);
        const hook_def_t *d = &g_hook_defs[g_hooks[h].def];
        ga_t a0 = ga_of(c->gpr[3]);
        if (g_nhaddr) hookaddr_try();
        t_skip = 0;
        t_passthru = 0;
        t_cur = d;
        if (d->fix) d->fix(c);
        if (t_skip == 2) {
            u64 v = (u64)t_skip_hi << 32 | (u32)t_skip_ret;
            t_skip = 0;
            if (WSZ == 8)
                c->gpr[3] = (reg_t)v;
            else {
                c->gpr[3] = t_skip_hi;
                c->gpr[4] = ga_of(t_skip_ret);
            }
            c->pc = c->lr;
            return 0;
        }
        if (t_skip) {
            t_skip = 0;
            c->gpr[3] = g2r(t_skip_ret);
            c->pc = c->lr;
            return 0;
        }
        if (d->fixret && !t_passthru) {
            static u32 rstub[NHOOK];
            if (!t_hook_stack) t_hook_stack = calloc(1, sizeof *t_hook_stack);
            if (t_hook_stack &&
                t_hook_stack->sp == 256) { /* full: without those left behind (below this call's stack) */
                int k;
                for (k = 255; k >= 0; k--)
                    if (t_hook_stack->r1[k] < ga_of(c->gpr[1])) hstack_remove(k);
            }
            if (t_hook_stack && t_hook_stack->sp < 256) {
                if (!rstub[h]) {
                    u32 a = code_alloc(2);
                    st32(a, 0x04000000u | (H_HOOKRET + (u32)h));
                    st32(a + 4, 0x4e800020u);
                    rstub[h] = a;
                }
                t_hook_stack->lr[t_hook_stack->sp] = c->lr;
                t_hook_stack->a0[t_hook_stack->sp] = a0;
                t_hook_stack->id[t_hook_stack->sp] = (u32)h;
                t_hook_stack->r1[t_hook_stack->sp] = ga_of(c->gpr[1]);
                t_hook_stack->sp++;
                c->lr = rstub[h];
            }
        }
        {
            u32 w0 = g_hooks[h].w0, fn = g_hooks[h].fn;
            if (g_hooks[h].tramp) c->pc = g_hooks[h].tramp;
            /* bcl 20,31,$+4 */
            else if (w0 == 0x429f0005u) {
                c->lr = canon(fn + 4);
                c->pc = fn + 4;
            } else {
                s32 li = (s32)(w0 & 0x03fffffcu);
                if (li & 0x02000000) li -= 0x04000000;
                c->pc = ((w0 & 2) ? 0 : fn) + (u32)li;
            }
        }
        return 0;
    }
    if (n >= H_HOOKGO && n < H_HOOKGO + NHOOK) {
        c->pc = g_hooks[n - H_HOOKGO].fn + 4;
        return 0;
    }
    if (n >= H_HOOKRET && n < H_HOOKRET + NHOOK) {
        u32 lr;
        ga_t a0;
        int k;
        if (!t_hook_stack || !t_hook_stack->sp) fatal(c, "hook return without a call");
        k = hstack_find(c, n - H_HOOKRET);
        lr = t_hook_stack->lr[k];
        a0 = t_hook_stack->a0[k];
        t_cur = &g_hook_defs[g_hooks[t_hook_stack->id[k]].def];
        hstack_remove(k);
        t_cur->fixret(c, a0);
        c->pc = lr;
        return 0;
    }
    return -1;
}

/* ================= the fixes ================= */

/* GetScriptManagerVariable(smKCHRCache = 38): 10.6 filled the KCHR cache when HIToolbox initialised the
   Script Manager's keyboard hooks; a program that asks before any HIToolbox call got NULL. Answer the
   current keyboard layout's KCHR data, as 10.6 did (Office 2004 reads it at launch). PPCX_NO_KCHRFIX=1. */
static void fixret_smvar(cpu_t *c, ga_t sel) {
    static u32 getcur, getprop;
    u32 m = guest_scratch_mark(), klp, datap, kl;
    ga_t a[3];
    if (sel != 38 || c->gpr[3]) return;
    if (!getcur) {
        getcur = guest_sym("HIToolbox", "_KLGetCurrentKeyboardLayout");
        getprop = guest_sym("HIToolbox", "_KLGetKeyboardLayoutProperty");
    }
    if (!getcur || !getprop) return;
    klp = guest_scratch(4);
    datap = guest_scratch(4);
    a[0] = klp;
    if (!guest_call(c, getcur, 1, a) && (kl = ld32(klp))) {
        a[0] = kl;
        a[1] = 0 /* kKLKCHRData */;
        a[2] = datap;
        if (!guest_call(c, getprop, 3, a) && ld32(datap)) c->gpr[3] = ld32(datap);
    }
    guest_scratch_release(m);
}

static int want_kchrfix(void) {
    return !getenv("PPCX_NO_KCHRFIX");
}

/* ATS FOApplyEncoding fallback for MacHebrew PostScript Type 1 fonts whose /Encoding uses
   Adobe Hebrew glyph names (alefhebrew..tavhebrew, e.g. Fontbit Agas/Eleganti):
   10.6 QuickDraw StdText calls FOFindEncoding(font, Mac, smHebrew) + FOApplyEncoding, which
   returns glyph 0 (.notdef) for 0xE0..0xFA. Resolve via FOGetFontID + CGFontGetGlyphWithGlyphName.
   PPCX_NO_FOHEBFIX=1: off. */
static struct {
    ga_t fo;
    u32 enc;
    u16 g[27];
    int init;
} g_fo_scr[64];

static int g_fo_scr_n;
static __thread int t_in_fo;
static __thread ga_t t_ff_fo;
static __thread u32 t_ff_plat, t_ff_scr;
static __thread ga_t t_fa_fo;
static __thread u32 t_fa_enc;
static __thread ga_t t_fa_in;
static __thread u32 t_fa_n;
static __thread ga_t t_fa_out;
static __thread ga_t t_fau_fo, t_fau_in;
static __thread u32 t_fau_n;
static __thread ga_t t_fau_out;

static int want_fohebfix(void) {
    return !getenv("PPCX_NO_FOHEBFIX");
}

/* Finds the glyphs of the 27 Hebrew letters in the font of entry idx by their Adobe names, once. */
static void foheb_ensure(cpu_t *c, int idx) {
    static const char *const heb[27] = {"alefhebrew", "bethebrew", "gimelhebrew", "dalethebrew", "hehebrew",
        "vavhebrew", "zayinhebrew", "hethebrew", "tethebrew", "yodhebrew", "finalkafhebrew", "kafhebrew", "lamedhebrew",
        "finalmemhebrew", "memhebrew", "finalnunhebrew", "nunhebrew", "samekhhebrew", "ayinhebrew", "finalpehebrew",
        "pehebrew", "finaltsadihebrew", "tsadihebrew", "qofhebrew", "reshhebrew", "shinhebrew", "tavhebrew"};
    static u32 f_fid, f_cgf, f_gname, f_cgrel, f_cstr, f_rel;
    reg_t r3 = c->gpr[3];
    ga_t a[3];
    u32 m;
    ga_t gs;
    u32 fid;
    ga_t cgf = 0;
    u32 fp;
    int k;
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
    a[0] = g_fo_scr[idx].fo;
    fid = guest_call(c, f_fid, 1, a);
    fp = guest_scratch(4);
    if (fid && fp) {
        st32(fp, fid);
        a[0] = fp;
        cgf = guest_call(c, f_cgf, 1, a);
        if (cgf) {
            for (k = 0; k < 27; k++) {
                u32 pbuf = guest_scratch((u32)strlen(heb[k]) + 1);
                if (!pbuf) break;
                mem_copyout(pbuf, heb[k], strlen(heb[k]) + 1);
                a[0] = 0;
                a[1] = pbuf;
                a[2] = 0x0600u /* kCFStringEncodingASCII */;
                gs = guest_call(c, f_cstr, 3, a);
                if (gs) {
                    a[0] = cgf;
                    a[1] = gs;
                    g_fo_scr[idx].g[k] = (u16)guest_call(c, f_gname, 2, a);
                    a[0] = gs;
                    guest_call(c, f_rel, 1, a);
                }
            }
            a[0] = cgf;
            guest_call(c, f_cgrel, 1, a);
        }
    }
    guest_scratch_release(m);
    t_in_fo = 0;
    c->gpr[3] = r3;
}

static void fix_fofind(cpu_t *c) {
    if (t_in_fo) return;
    t_ff_fo = ga_of(c->gpr[3]);
    t_ff_plat = c->gpr[4];
    t_ff_scr = c->gpr[5];
}

static void fixret_fofind(cpu_t *c, ga_t a0) {
    u32 enc;
    int i;
    (void)a0;
    if (t_in_fo || t_ff_plat != 1 || t_ff_scr != 5) return;
    enc = c->gpr[3];
    if ((s32)enc < 0) return;
    int n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++)
        if (g_fo_scr[i].fo == t_ff_fo && g_fo_scr[i].enc == enc) return;
    i = g_fo_scr_n < 64 ? g_fo_scr_n++ : (g_fo_scr_n++ & 63);
    memset(&g_fo_scr[i], 0, sizeof g_fo_scr[i]);
    g_fo_scr[i].fo = t_ff_fo;
    g_fo_scr[i].enc = enc;
}

static void fix_foapply(cpu_t *c) {
    if (t_in_fo) return;
    t_fa_fo = ga_of(c->gpr[3]);
    t_fa_enc = c->gpr[4];
    t_fa_in = ga_of(c->gpr[6]);
    t_fa_n = c->gpr[7];
    t_fa_out = ga_of(c->gpr[8]);
}

static void fixret_foapply(cpu_t *c, ga_t a0) {
    int i, idx = -1, n;
    u32 r3 = c->gpr[3];
    (void)a0;
    if (t_in_fo || (s32)r3 <= 0 || !t_fa_in || !t_fa_out || t_fa_n == 0 || t_fa_n > 4096) return;
    n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++)
        if (g_fo_scr[i].fo == t_fa_fo && g_fo_scr[i].enc == t_fa_enc) {
            idx = i;
            break;
        }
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
    t_fau_fo = ga_of(c->gpr[3]);
    t_fau_in = ga_of(c->gpr[8]);
    t_fau_n = c->gpr[9];
    t_fau_out = ga_of(c->gpr[10]);
}

/* After FOApplyUnicodeEncoding: missing glyphs of Hebrew letters filled in (above). */
static void fixret_foapplyu(cpu_t *c, ga_t a0) {
    static const u16 mr[27] = {0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb, 0x00c8, 0x00cd,
        0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4, 0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af,
        0x02d8, 0x02d9};
    int i, k, idx = -1, n;
    u32 r3 = c->gpr[3];
    (void)a0;
    if (t_in_fo || (s32)r3 <= 0 || !t_fau_in || !t_fau_out || t_fau_n == 0 || t_fau_n > 4096) return;
    n = g_fo_scr_n < 64 ? g_fo_scr_n : 64;
    for (i = 0; i < n; i++)
        if (g_fo_scr[i].fo == t_fau_fo) {
            idx = i;
            break;
        }
    if (idx < 0) return;
    for (i = 0; i < (int)t_fau_n; i++) {
        u16 u;
        if (ld16(t_fau_out + 2 * (u32)i) != 0) continue;
        u = ld16(t_fau_in + 2 * (u32)i);
        for (k = 0; k < 27; k++)
            if (mr[k] == u) break;
        if (k < 27) {
            foheb_ensure(c, idx);
            if (g_fo_scr[idx].g[k]) st16(t_fau_out + 2 * (u32)i, g_fo_scr[idx].g[k]);
        }
    }
}

/* The "Gestalt" dictionary of a framework's Info.plist (in CarbonLazyValues), or NULL. */
static CFDictionaryRef clv_gestalt(const char *plist) {
    CFDictionaryRef out = NULL;
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)plist, (CFIndex)strlen(plist), false);
    CFReadStreamRef rs = u ? CFReadStreamCreateWithFile(NULL, u) : NULL;
    if (rs && CFReadStreamOpen(rs)) {
        CFPropertyListRef pl = CFPropertyListCreateWithStream(NULL, rs, 0, kCFPropertyListImmutable, NULL, NULL);
        if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
            CFDictionaryRef clv = CFDictionaryGetValue(pl, CFSTR("CarbonLazyValues"));
            CFDictionaryRef ge = (clv && CFGetTypeID(clv) == CFDictionaryGetTypeID())
                                     ? CFDictionaryGetValue(clv, CFSTR("Gestalt"))
                                     : NULL;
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

/* the system in the root is Tiger (the Classic subsystem's), not Snow Leopard: fixes for what 10.6 dropped or changed
 * don't apply */
static int guest_version(void) { /* 4, 5 or 6 */
    static int v = -1;
    char p[1100], b[2048];
    int fd;
    ssize_t n = 0;
    if (v >= 0) return v;
    snprintf(p, sizeof p, "%s/System/Library/CoreServices/SystemVersion.plist", g_root);
    if ((fd = open(p, O_RDONLY)) >= 0) {
        n = read(fd, b, sizeof b - 1);
        close(fd);
    }
    b[n > 0 ? n : 0] = 0;
    return v = strstr(b, "<string>10.4") ? 4 : strstr(b, "<string>10.5") ? 5 : 6;
}

int guest_tiger(void) {
    return guest_version() == 4;
}

/* (the Leopard subsystem: 64-bit programs, and 32-bit ones with its libraries) */
int guest_leopard(void) {
    return guest_version() == 5;
}

/* Gestalt selectors from CarbonLazyValues. 10.6 CarbonCore installs most framework-owned selectors
   ('qtim' from QuickTime, 'qdrw' from QD, 'appr' and 'menu' from HIToolbox...) from the "Gestalt"
   dictionaries in the frameworks' Info.plists as collected by coreservicesd, which today describes
   macOS's own frameworks: Gestalt('qtim') answered gestaltUndefSelectorErr (AppleWorks 6: "requires
   QuickTime 3.0"). At the first Gestalt call every numeric selector the guest frameworks list that
   the guest does not know is added with its NewGestaltValue; a few function-valued ones get Snow
   Leopard's values, and 'scrx' becomes a selector function (INIT_ScriptHL, the Script Manager's
   keyboard hooks). From liboah (oah_gestalt_register_missing). PPCX_NO_GESTALTCLV=1 disables. */
static void gestalt_register_missing(cpu_t *c) {
    static int done;
    static const char *umbrellas[] = {"", "Carbon.framework/Versions/A/Frameworks/",
        "CoreServices.framework/Versions/A/Frameworks/", "ApplicationServices.framework/Versions/A/Frameworks/"};

    static const struct {
        const char *k;
        u32 v;
    } known[] = {{"otan", 0x33}, {"scri", 0x1000}, {"scr#", 7}, {"kbd ", 0x25}};

    char dir[2048], gp[2048], key[16];
    u32 fget, fnew, fsel;
    ga_t args[2];
    u32 m, resp;
    int u, added = 0;
    if (done || guest_tiger() || svc_is_agent("ats") || svc_is_agent("coreservicesd") || getenv("PPCX_NO_GESTALTCLV"))
        return;
    /* (10.5's font server: asking 'scri' made it ask itself for fonts, and wait for ever. coreservicesd: the font
       server's first start, on a new install, asks it while it waits for the fonts: every program hung) */
    fget = guest_sym("CarbonCore", "_Gestalt");
    fnew = guest_sym("CarbonCore", "_NewGestaltValue");
    fsel = guest_sym("CarbonCore", "_NewGestalt");
    if (!fget || !fnew) return;
    done = 1;
    m = guest_scratch_mark();
    resp = guest_scratch(4);
    for (u = 0; u < 4; u++) {
        DIR *dp;
        struct dirent *de;
        snprintf(dir, sizeof dir, "%s/System/Library/Frameworks/%s", g_root, umbrellas[u]);
        if (!(dp = opendir(dir))) continue;
        while ((de = readdir(dp))) {
            CFDictionaryRef g;
            size_t nl = strlen(de->d_name);
            CFIndex i, cnt;
            if (nl < 11 || strcmp(de->d_name + nl - 10, ".framework")) continue;
            snprintf(gp, sizeof gp, "%s%s/Resources/Info.plist", dir, de->d_name);
            if (!(g = clv_gestalt(gp))) continue;
            cnt = CFDictionaryGetCount(g);
            if (cnt > 0 && cnt < 128) {
                const void *ks[128], *vs[128];
                CFDictionaryGetKeysAndValues(g, ks, vs);
                for (i = 0; i < cnt; i++) {
                    u32 sel, err;
                    SInt64 v = 0;
                    if (CFGetTypeID(ks[i]) != CFStringGetTypeID() ||
                        !CFStringGetCString(ks[i], key, sizeof key, kCFStringEncodingMacRoman) || strlen(key) != 4)
                        continue;
                    sel = (u32)(u8)key[0] << 24 | (u32)(u8)key[1] << 16 | (u32)(u8)key[2] << 8 | (u8)key[3];
                    args[0] = sel;
                    args[1] = resp;
                    if ((short)guest_call(c, fget, 2, args) != -5551) continue; /* already known */
                    if (CFGetTypeID(vs[i]) == CFStringGetTypeID()) {
                        char fn[128], *endp;
                        u32 kk;
                        int found = 0;
                        if (!CFStringGetCString(vs[i], fn, sizeof fn, kCFStringEncodingUTF8)) continue;
                        v = strtoll(fn, &endp, 0);
                        if (*endp || !*fn) {
                            for (kk = 0; kk < sizeof known / sizeof *known; kk++)
                                if (!strcmp(known[kk].k, key)) {
                                    v = known[kk].v;
                                    found = 1;
                                }
                            if (!found) {
                                u32 fp;
                                if (!strcmp(key, "scrx") && fsel && (fp = guest_sym("HIToolbox", "_INIT_ScriptHL"))) {
                                    args[0] = sel;
                                    args[1] = fp;
                                    guest_call(c, fsel, 2, args);
                                    added++;
                                }
                                continue;
                            }
                        }
                    } else if (CFGetTypeID(vs[i]) == CFNumberGetTypeID())
                        CFNumberGetValue(vs[i], kCFNumberSInt64Type, &v);
                    else
                        continue;
                    args[0] = sel;
                    args[1] = (u32)(s32)v;
                    err = guest_call(c, fnew, 2, args);
                    TR(1, "[gestalt] '%s' = %#x (%s) -> %d\n", key, (unsigned)v, de->d_name, (int)(short)err);
                    added++;
                }
            }
            CFRelease(g);
        }
        closedir(dp);
    }
    { /* Gestalt('cput') (gestaltNativeCPUtype) came out 0x100, which names no PowerPC model: AppleWorks 6's
         Installer VISE said "The software to be installed requires a PowerPC CPU, which this computer does not
         have". A G4 (0x10C, gestaltCPUG4), as the processor the guest is told of (hw.cpusubtype 7400, AltiVec)
         and as Snow Leopard on a G4 answers. PPCX_NO_CPUTFIX=1: as it comes. */
        u32 frep = guest_sym("CarbonCore", "_ReplaceGestaltValue"), cur;
        args[0] = 'cput';
        args[1] = resp;
        if (frep && !getenv("PPCX_NO_CPUTFIX") && !(short)guest_call(c, fget, 2, args) && (cur = ld32(resp)) < 0x101) {
            args[0] = 'cput';
            args[1] = 0x10C;
            guest_call(c, frep, 2, args);
            TR(1, "[gestalt] 'cput' %#x -> 0x10c\n", cur);
        }
    }
    guest_scratch_release(m);
    TR(1, "[gestalt] added %d selector(s) from the guest frameworks' CarbonLazyValues\n", added);
}

static void fix_gestalt(cpu_t *c) {
    reg_t r3 = c->gpr[3], r4 = c->gpr[4];
    gestalt_register_missing(c);
    c->gpr[3] = r3;
    c->gpr[4] = r4;
}

/* The front process. The guest Process Manager's GetFrontProcess (and HIServices' _GetFrontUIProcess,
   which FindWindow's menu-bar test calls on every null event) go through a Launch Services port that
   does not work here: the answer was procNotFound, HIToolbox took the app for a background one and
   turned every click into an activation click (the mouse-down never reached the app). Answer from
   the window server's front process (native serial numbers, as GetCurrentProcess gives the guest),
   kept for 50 ms (Vue 5's idle loop asks ~1500 times a second). PPCX_NO_FRONTFIX=1 disables. */
static int self_psn(u32 *self) {
    static int (*getcur)(u32 *);
    static u32 me[2];
    if (!getcur) *(void **)&getcur = dlsym(RTLD_DEFAULT, "SLPSGetCurrentProcess");
    if (getcur && !me[1]) getcur(me);
    self[0] = me[0];
    self[1] = me[1];
    return me[1] != 0;
}

static int front_psn(u32 *f) {
    static int (*getfront)(u32 *);
    static u32 lf[2];
    static double at;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    double now = CFAbsoluteTimeGetCurrent();
    int ok = 1;
    /* asks the server (the plain one answers from a cache) */
    if (!getfront) *(void **)&getfront = dlsym(RTLD_DEFAULT, "_SLPSGetFrontProcess");
    pthread_mutex_lock(&mu);
    if (!(lf[1] && now >= at && now - at < 0.05)) {
        u32 g[2] = {0, 0};
        if (!getfront || getfront(g) || !g[1])
            ok = 0;
        else {
            lf[0] = g[0];
            lf[1] = g[1];
            at = now;
        }
    }
    f[0] = lf[0];
    f[1] = lf[1];
    pthread_mutex_unlock(&mu);
    return ok;
}

/* 1 when this process is the window server's front process (0 not, -1 unknown) */
int guest_is_front(void) {
    u32 me[2], f[2];
    if (!self_psn(me) || !front_psn(f)) return -1;
    return me[0] == f[0] && me[1] == f[1];
}

static int want_frontfix(void) {
    return !getenv("PPCX_NO_FRONTFIX");
}

static void fix_frontproc(cpu_t *c) { /* (ProcessSerialNumber *) */
    ga_t psn = ga_of(c->gpr[3]);
    u32 f[2];
    if (!psn || !mem_mapped(psn, 8) || !front_psn(f)) return; /* the guest's own code */
    st32(psn, f[0]);
    st32(psn + 4, f[1]);
    hook_skip(0);
}

/* ShowHideProcess(const PSN *, Boolean visible) on ourselves (Cmd-H, the app menu's Hide): the windows go out
   natively (cgs.c); another process's goes to the native call on a helper thread (Launch Services may be
   waiting on this app). PPCX_NO_APPHIDE=1 leaves it to the guest. */
void cgs_app_hide(int hide);

static int want_apphide(void) {
    return !getenv("PPCX_NO_APPHIDE");
}

static void *showhide_thread(void *a) {
    u32 *p = a;
    int (*shp)(const u32 *, unsigned char);
    *(void **)&shp = dlsym(RTLD_DEFAULT, "ShowHideProcess");
    if (shp) shp(p, (unsigned char)p[2]);
    free(p);
    return 0;
}

static void fix_showhideprocess(cpu_t *c) {
    ga_t psn = ga_of(c->gpr[3]);
    u32 vis = c->gpr[4] & 0xff, p[2], me[2];
    if (!psn || !mem_mapped(psn, 8)) return;
    p[0] = ld32(psn);
    p[1] = ld32(psn + 4);
    if ((p[0] == 0 && p[1] == 2) || (self_psn(me) && p[0] == me[0] && p[1] == me[1])) {
        cgs_app_hide(!vis);
        hook_skip(0);
        return;
    }
    {
        u32 *a = malloc(3 * sizeof *a);
        pthread_t th;
        if (a) {
            a[0] = p[0];
            a[1] = p[1];
            a[2] = vis;
            if (!pthread_create(&th, 0, showhide_thread, a))
                pthread_detach(th);
            else
                free(a);
        }
    }
    hook_skip(0);
}

/* TransformProcessType(const PSN *, ProcessApplicationTransformState) of this process (a menu bar app's "Show in
   Dock" / "Hide from Dock": 1 foreground, 4 UI element): the guest's Process Manager answered -600; done natively,
   with the native NSApplication's activation policy (appkit.c), so the Dock icon comes and goes. Another process's
   goes to the native call. PPCX_NO_TRANSFORMFIX=1 leaves it to the guest. */
static int want_transformfix(void) {
    return !getenv("PPCX_NO_TRANSFORMFIX");
}

static void fix_transformprocess(cpu_t *c) {
    ga_t psn = ga_of(c->gpr[3]);
    u32 st = c->gpr[4], p[2], me[2];
    int (*tpt)(const u32 *, u32);
    int r;
    if (!psn || !mem_mapped(psn, 8)) return;
    p[0] = ld32(psn);
    p[1] = ld32(psn + 4);
    *(void **)&tpt = dlsym(RTLD_DEFAULT, "TransformProcessType");
    if (!tpt) return;
    if ((p[0] == 0 && p[1] == 2) || (self_psn(me) && p[0] == me[0] && p[1] == me[1])) {
        extern void appkit_set_ui_element(int);
        u32 cur[2] = {0, 2};
        r = tpt(cur, st);
        if (st == 1 || st == 4) appkit_set_ui_element(st == 4);
        if (r == 0 || r == -50) {
            void ls_self_type(cpu_t *, const char *);
            ls_self_type(c, st == 1 ? "Foreground" : st == 4 ? "UIElement" : "BackgroundOnly");
        }
        TR(1, "[pm] TransformProcessType %u (this process) -> %d\n", st, r);
        hook_skip(r == -50 ? 0 : (u32)r); /* (-50: already so) */
        return;
    }
    r = tpt(p, st);
    hook_skip((u32)r);
}

/* SameProcess(const PSN *, const PSN *, Boolean *): compared directly, kCurrentProcess standing for
   our own (the guest's way sets up the same failing port every call). PPCX_NO_SAMEPROCFIX=1 disables. */
static int want_sameprocfix(void) {
    return !getenv("PPCX_NO_SAMEPROCFIX");
}

static void fix_sameprocess(cpu_t *c) {
    u32 a[2], b[2], me[2];
    if (!c->gpr[3] || !c->gpr[4] || !c->gpr[5]) return;
    a[0] = ld32(c->gpr[3]);
    a[1] = ld32(c->gpr[3] + 4);
    b[0] = ld32(c->gpr[4]);
    b[1] = ld32(c->gpr[4] + 4);
    if ((a[0] == 0 && a[1] == 2) || (b[0] == 0 && b[1] == 2)) {
        if (!self_psn(me)) return;
        if (a[0] == 0 && a[1] == 2) {
            a[0] = me[0];
            a[1] = me[1];
        }
        if (b[0] == 0 && b[1] == 2) {
            b[0] = me[0];
            b[1] = me[1];
        }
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

static int menubar_height(void) {
    static int h;
    if (!h) {
        int v = appkit_menubar_height();
        h = v >= 22 && v <= 80 ? v : 30;
    }
    return h;
}

static int want_mbarh(void) {
    return !getenv("PPCX_MB_GUESTHEIGHT") && !getenv("PPCX_NOAPPKIT") && !getenv("PPCX_MB_WINDOW");
}

static void fixret_mbarh(cpu_t *c, ga_t a0) {
    (void)a0;
    if (!g_appkit_on) return;
    if ((s16)c->gpr[3] > 0 && (s16)c->gpr[3] < menubar_height()) c->gpr[3] = (u32)menubar_height();
}

static void fixret_themembh(cpu_t *c, ga_t a0) { /* (SInt16 *out) */
    s16 v;
    if (!g_appkit_on || c->gpr[3] || !a0 || !mem_mapped(a0, 2)) return;
    v = (s16)ld16(a0);
    if (v > 0 && v < menubar_height()) st16(a0, (u16)menubar_height());
}

/* A window an app places just under 10.6's bar from its own numbers (AppleWorks' button bar, Adobe
   CS2's palettes) is shown with its structure top inside today's bar: it is moved down to sit under
   it, unless it is about as tall as the screen. Desktop, help, sheet, overlay, sheet-alert and drawer
   windows are left alone. PPCX_NO_MBARNUDGE=1 disables. */
static void mbar_nudge(cpu_t *c, ga_t w) {
    static u32 gb, mv, gc;
    static unsigned scrh;
    ga_t a[3];
    u32 m, p, cls;
    s16 top, left, bottom;
    int H;
    if (!w || !g_appkit_on || (H = menubar_height()) <= 22) return;
    if (!gb) {
        gb = guest_sym("HIToolbox", "_GetWindowBounds");
        mv = guest_sym("HIToolbox", "_MoveWindowStructure");
        gc = guest_sym("HIToolbox", "_GetWindowClass");
    }
    if (!gb || !mv || !gc) return;
    m = guest_scratch_mark();
    p = guest_scratch(16);
    a[0] = w;
    a[1] = p;
    if (guest_call(c, gc, 2, a)) goto out;
    cls = ld32(p);
    if (cls == 7 || cls == 10 || cls == 11 || cls == 14 || cls == 15 || cls == 20) goto out;
    a[0] = w;
    a[1] = 32 /* kWindowStructureRgn */;
    a[2] = p;
    if (guest_call(c, gb, 3, a)) goto out;
    top = (s16)ld16(p);
    left = (s16)ld16(p + 2);
    bottom = (s16)ld16(p + 4);
    if (top < 1 || top >= H) goto out;
    if (!scrh) {
        size_t hh = CGDisplayPixelsHigh(CGMainDisplayID());
        scrh = hh ? (unsigned)hh : 768;
    }
    if (bottom - top >= (int)scrh - H) goto out;
    a[0] = w;
    a[1] = (u32)(int)left;
    a[2] = (u32)H;
    guest_call(c, mv, 3, a);
    TR(1, "[mbar] window %08llx (class %u) structure top %d under the %d-point menu bar: moved\n", (u64)w, cls, top, H);
out:
    guest_scratch_release(m);
}

static int want_mbarnudge(void) {
    return want_mbarh() && !getenv("PPCX_NO_MBARNUDGE");
}

static void fix_showwin_mbar(cpu_t *c) {
    reg_t r3 = c->gpr[3], r4 = c->gpr[4], r5 = c->gpr[5];
    mbar_nudge(c, ga_of(r3));
    c->gpr[3] = r3;
    c->gpr[4] = r4;
    c->gpr[5] = r5;
}

void appkit_host_menubar(int hide);
int nm_on(void);
void nm_fix_popup7(cpu_t *), nm_fix_popupsel(cpu_t *), nm_fix_menuselect(cpu_t *), nm_fix_handlesel(cpu_t *);

static void fix_hidembar(cpu_t *c) {
    (void)c;
    if (g_appkit_on) appkit_host_menubar(1);
}

static void fix_showmbar(cpu_t *c) {
    (void)c;
    if (g_appkit_on) appkit_host_menubar(0);
}

void appkit_set_ui_mode(u32 mode, u32 opts);

static void fix_setuimode(cpu_t *c) {
    if (g_appkit_on || g_blue) appkit_set_ui_mode(c->gpr[3], c->gpr[4]);
}

static void fix_showhide_mbar(cpu_t *c) {
    reg_t r3 = c->gpr[3], r4 = c->gpr[4];
    if (r4 & 0xff) mbar_nudge(c, ga_of(r3));
    c->gpr[3] = r3;
    c->gpr[4] = r4;
}

static void fix_transwin_mbar(cpu_t *c) {
    reg_t r[6];
    u32 i;
    for (i = 0; i < 6; i++) r[i] = c->gpr[3 + i];
    if (r[2] == 1 /* kWindowShowTransitionAction */) mbar_nudge(c, ga_of(r[0]));
    for (i = 0; i < 6; i++) c->gpr[3 + i] = r[i];
}

/* au.c: output AudioUnits played natively */
int au_on(void);
void au_fix_hwget(cpu_t *), au_fix_hwinfo(cpu_t *), au_fix_devget(cpu_t *), au_fix_devinfo(cpu_t *),
    au_fix_devset(cpu_t *), au_fix_objhas(cpu_t *), au_fix_objsettable(cpu_t *), au_fix_objsize(cpu_t *),
    au_fix_objget(cpu_t *), au_fix_objset(cpu_t *), au_fix_objlistener(cpu_t *), au_fix_devlis_add(cpu_t *),
    au_fix_devlis_remove(cpu_t *), au_fix_objlis_add(cpu_t *), au_fix_objlis_remove(cpu_t *);
int au_halio_on(void);
void au_fix_dev_addio(cpu_t *), au_fix_dev_createio(cpu_t *), au_fix_dev_removeio(cpu_t *), au_fix_dev_start(cpu_t *),
    au_fix_dev_stop(cpu_t *);
void au_fix_getprop_save(cpu_t *), au_fix_getinfo_save(cpu_t *), au_ret_getprop(cpu_t *, ga_t);
void au_fix_addnotify(cpu_t *c), au_fix_rmnotify(cpu_t *c);
void au_fix_render(cpu_t *c), au_fix_getprop(cpu_t *c), au_fix_setprop(cpu_t *c), au_fix_setparam(cpu_t *c),
    au_fix_start(cpu_t *c), au_fix_stop(cpu_t *c), au_fix_close(cpu_t *c);

/* cvl.c: CVDisplayLink */
int cvl_on(void);
void cvl_fix_create_display(cpu_t *), cvl_fix_create_active(cpu_t *), cvl_fix_create_displays(cpu_t *),
    cvl_fix_create_glmask(cpu_t *), cvl_fix_retain(cpu_t *), cvl_fix_release(cpu_t *), cvl_fix_setcallback(cpu_t *),
    cvl_fix_start(cpu_t *), cvl_fix_stop(cpu_t *), cvl_fix_isrunning(cpu_t *), cvl_fix_ok(cpu_t *),
    cvl_fix_setdisplay(cpu_t *), cvl_fix_getdisplay(cpu_t *), cvl_fix_period(cpu_t *), cvl_fix_latency(cpu_t *),
    cvl_fix_actualperiod(cpu_t *), cvl_fix_gettime(cpu_t *), cvl_fix_translate(cpu_t *);

int snd_on(void);
void snd_fix_new(cpu_t *), snd_fix_dispose(cpu_t *), snd_fix_docmd(cpu_t *), snd_fix_doimm(cpu_t *),
    snd_fix_status(cpu_t *), snd_fix_play(cpu_t *), snd_fix_compinfo(cpu_t *), snd_fix_sysbeep(cpu_t *);

int midi_on(void);
void midi_fix_CLIENTCREATE(cpu_t *), midi_fix_CLIENTDISPOSE(cpu_t *), midi_fix_INPORT(cpu_t *),
    midi_fix_OUTPORT(cpu_t *), midi_fix_PORTDISPOSE(cpu_t *), midi_fix_CONNECT(cpu_t *), midi_fix_DISCONNECT(cpu_t *),
    midi_fix_NDEV(cpu_t *), midi_fix_DEV(cpu_t *), midi_fix_DEV_NENT(cpu_t *), midi_fix_DEV_ENT(cpu_t *),
    midi_fix_ENT_NSRC(cpu_t *), midi_fix_ENT_SRC(cpu_t *), midi_fix_ENT_NDST(cpu_t *), midi_fix_ENT_DST(cpu_t *),
    midi_fix_ENT_DEV(cpu_t *), midi_fix_NSRC(cpu_t *), midi_fix_SRC(cpu_t *), midi_fix_NDST(cpu_t *),
    midi_fix_DST(cpu_t *), midi_fix_EP_ENT(cpu_t *), midi_fix_DSTCREATE(cpu_t *), midi_fix_SRCCREATE(cpu_t *),
    midi_fix_EPDISPOSE(cpu_t *), midi_fix_NEXT(cpu_t *), midi_fix_EXT(cpu_t *), midi_fix_GETINT(cpu_t *),
    midi_fix_SETINT(cpu_t *), midi_fix_GETSTR(cpu_t *), midi_fix_SETSTR(cpu_t *), midi_fix_GETDATA(cpu_t *),
    midi_fix_GETDICT(cpu_t *), midi_fix_GETPROPS(cpu_t *), midi_fix_FINDUID(cpu_t *), midi_fix_SEND(cpu_t *),
    midi_fix_SYSEX(cpu_t *), midi_fix_RECEIVED(cpu_t *), midi_fix_FLUSH(cpu_t *), midi_fix_RESTART(cpu_t *),
    midi_fix_GETREFCONS(cpu_t *), midi_fix_SETREFCONS(cpu_t *), midi_fix_THRUCREATE(cpu_t *),
    midi_fix_THRUDISPOSE(cpu_t *), midi_fix_THRUGET(cpu_t *), midi_fix_THRUSET(cpu_t *), midi_fix_THRUFIND(cpu_t *);

int gexc_on(void);
void gexc_fix_thr_set(cpu_t *), gexc_fix_task_set(cpu_t *), gexc_fix_thr_get(cpu_t *), gexc_fix_task_get(cpu_t *),
    gexc_fix_thr_swap(cpu_t *), gexc_fix_task_swap(cpu_t *);

int fse_on(void);
void fse_fix_SETQUEUE(cpu_t *), fse_fix_CREATE(cpu_t *), fse_fix_SCHEDULE(cpu_t *), fse_fix_UNSCHEDULE(cpu_t *),
    fse_fix_START(cpu_t *), fse_fix_STOP(cpu_t *), fse_fix_INVALIDATE(cpu_t *), fse_fix_RELEASE(cpu_t *),
    fse_fix_RETAIN(cpu_t *), fse_fix_LATEST(cpu_t *), fse_fix_CURRENT(cpu_t *), fse_fix_PATHS(cpu_t *),
    fse_fix_FLUSHSYNC(cpu_t *), fse_fix_FLUSHASYNC(cpu_t *), fse_fix_DEVICE(cpu_t *), fse_fix_DESCR(cpu_t *),
    fse_fix_SHOW(cpu_t *);

int unote_on(void);
void unote_fix_notice(cpu_t *), unote_fix_alert(cpu_t *);
void svc_un_create(cpu_t *), svc_un_receive(cpu_t *), svc_un_respdict(cpu_t *), svc_un_respvalue(cpu_t *),
    svc_un_cancel(cpu_t *), svc_un_update(cpu_t *), svc_un_rlsource(cpu_t *);
int ctime_on(void);
void ctime_fix_uptime(cpu_t *), ctime_fix_ident(cpu_t *), ctime_fix_abs2dur(cpu_t *), ctime_fix_dur2abs(cpu_t *),
    ctime_fix_deltans(cpu_t *), ctime_fix_deltadur(cpu_t *), ctime_fix_microseconds(cpu_t *),
    div_fix_udivmoddi4(cpu_t *), div_fix_udivdi3(cpu_t *), div_fix_umoddi3(cpu_t *), div_fix_divdi3(cpu_t *),
    div_fix_moddi3(cpu_t *);
int dns_on(void);
void dns_fix_copy(cpu_t *), dns_fix_free(cpu_t *);
int ae_self_on(void);
void ae_fix_sendmessage(cpu_t *);

/* CIconStorageEntry::Unload(entry, flag, CFArrayRef *deferred): an entry with a cached CGImage (flag
   0x40000000 at +8, _ISSetCachedCGImageRef) hands its images to *deferred to be released later, and
   SetIconFamilyPtr passes no array: TextWrangler crashed closing its Preferences (a store through NULL).
   With no array the images are released at once. */
static int is_unload_on(void) {
    return !getenv("PPCX_NO_ISUNLOAD_FIX");
}

static void is_fix_unload(cpu_t *c) {
    if (WSZ == 4 && !c->gpr[5] && c->gpr[3]) st32(c->gpr[3] + 8, ld32(c->gpr[3] + 8) & ~0x40000000u);
}

/* PPCX_UNIVLOG=1: ServerControl universe locking (coreservicesd) */
static int univ_log_on(void) {
    return getenv("PPCX_UNIVLOG") != 0;
}

static void univ_log(cpu_t *c, const char *w) {
    const char *guest_where(u32, char *, int);
    char b1[96], b2[96];
    ga_t sp = ldp(c->gpr[1]);
    u32 l2 = sp ? ldp(sp + 2 * WSZ) : 0;
    fprintf(stderr, "[univ] %s r3 %08llx r4 %08llx thread %p lr %s < %s\n", w, (u64)c->gpr[3], (u64)c->gpr[4],
        (void *)pthread_self(), guest_where(c->lr, b1, sizeof b1), guest_where(l2, b2, sizeof b2));
}

static void univ_log_acq(cpu_t *c) {
    univ_log(c, "acquire+lock");
}

static void univ_log_rel(cpu_t *c) {
    univ_log(c, "unlock+release");
}

static void univ_log_sys(cpu_t *c) {
    univ_log(c, "system universe lock");
}

/* bootstrap_look_up2(bp, name, *sp, pid, instance, flags): BOOTSTRAP_PRIVILEGED_SERVER (8) has libSystem check the
   reply's audit trailer for a root server, and the reply comes from this process (our uid): the port was
   dropped. CarbonCore's ServerControl asks so for coreservicesd (Behistun's agent runs as the user), and
   with no session every system service was missing (shared file lists: no sidebar, no volumes to browse).
   The agent (task broker, mach.c; root to itself, sys.c) shares its universe with the clients.
   PPCX_NO_CORESERVICESD=1: no session (each process alone, as before). */
/* (apps: Behistun's agents stay alone, as before - the guest fontd joined and every app waited on it) */
static int bs_priv_on(void) {
    return !getenv("PPCX_NO_CORESERVICESD") && !getenv("OAH_AGENT");
}

/* scCreateSystemService(Version)(name, ...): Launch Services stays local (its own database in this process,
   as without the session): the agent's has none of the system's types (every UTI came back dyn.*, and the
   Pasteboard Manager found no flavor) */
static void sc_fix_create(cpu_t *c) {
    const char *n = c->gpr[3] ? (const char *)GPTR(c->gpr[3]) : "";
    TR(1, "[sc] service \"%s\"\n", n);
    if ((!strcmp(n, "LaunchServices") || !strcmp(n, "LaunchApplicationServices")) && !getenv("PPCX_LS_SERVER"))
        hook_skip(0);
}

/* PPCX_HEAPRING=1: the guest's malloc/calloc/realloc results and frees (and their malloc_zone_ forms) go into a
   ring in memory - address, size or argument, caller, thread - for the SIGUSR2 dump (prof.c): who freed a block
   a hung thread still waits in, without the timing change of printing each call */
#define HR_N (1u << 20)

typedef struct {
    u32 op, ptr, arg, lr, th, seq;
} hr_t;

static hr_t *g_heap_ring;
static u32 g_heap_ring_seq;
static __thread u32 t_hr_lr;

static int heap_ring_on(void) {
    return getenv("PPCX_HEAPRING") != 0;
}

static void hr_put(u32 op, u32 ptr, u32 arg, u32 lr, u32 th) {
    u32 s = __atomic_fetch_add(&g_heap_ring_seq, 1, __ATOMIC_RELAXED);
    hr_t *e;
    if (!g_heap_ring && !(g_heap_ring = calloc(HR_N, sizeof *g_heap_ring))) return;
    e = &g_heap_ring[s & (HR_N - 1)];
    e->op = op;
    e->ptr = ptr;
    e->arg = arg;
    e->lr = lr;
    e->th = th;
    e->seq = s + 1;
}

static void hr_free(cpu_t *c) {
    hr_put('F', c->gpr[3], 0, c->lr, c->thread_port);
}

static void hr_zfree(cpu_t *c) {
    hr_put('F', c->gpr[4], 0, c->lr, c->thread_port);
}

static void hr_alloc_in(cpu_t *c) {
    t_hr_lr = c->lr;
}

static void hr_alloc_ret(cpu_t *c, ga_t a0) {
    hr_put('A', c->gpr[3], a0, t_hr_lr, c->thread_port);
}

/* every entry about addresses near a (the blocks from a - 0x400 up to a): oldest first */
void heapring_dump(FILE *o, u32 a) {
    const char *guest_where(u32 a, char *buf, int n);
    u32 s, end = g_heap_ring_seq, n = 0;
    char w[96];
    if (!g_heap_ring) return;
    for (s = end > HR_N ? end - HR_N : 0; s < end; s++) {
        hr_t *e = &g_heap_ring[s & (HR_N - 1)];
        if (e->seq != s + 1 || e->ptr > a || e->ptr + 0x400 < a) continue;
        if (n++ < 400)
            fprintf(o, "[heap] #%u %c %08x arg %x thread %#x by %s\n", s, (int)e->op, e->ptr, e->arg, e->th,
                guest_where(e->lr, w, sizeof w));
    }
}

static int ls_keep_on(void) {
    return !getenv("PPCX_LS_SERVER") && !getenv("OAH_AGENT") && !getenv("PPCX_NO_LSKEEP");
}

/* _LSDatabaseNeedsUpdate(db): the database's generation against the seed the LaunchServices server keeps. With
   the database our own (no server), the two never match: every LS call (98 in xACT's launch) made a new
   database and registered CoreTypes into it again, 65 ms each, and the open panels' folder lists waited on
   it for half a minute. Ours is current. PPCX_NO_LSKEEP: as before. */
static void ls_fix_needsupdate(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void vol_touch_all(cpu_t *c); /* (bridge.c: every volume known before one is found by its name) */
int vol_service_on(void);

static void vol_fix_byname(cpu_t *c) {
    vol_touch_all(c);
}

/* Leopard's TestVolume(vRefNum, visible, *result) (OSServices: the volumes in the sidebar of the open and save panels)
   asks about the volume with its lock held. Another volume that the File Manager did not know yet was announced in the
   middle of that, the announcement called TestVolume for it on the same thread, and that waited for the lock for ever
   (PowerPoint 2008's save panel, tests/ppc/sflvol). Such a call is now made when the outer one is done.
   PPCX_NO_SFLNEST=1: as before. */
static __thread struct {
    int in, now, n;
    ga_t a[64][2];
} t_sfl;

static int sfl_nest_on(void) {
    return guest_leopard() && !getenv("PPCX_NO_SFLNEST");
}

static void sfl_fix_vol(cpu_t *c) {
    int i;
    if (t_sfl.now) { /* (sfl_ret_vol's own call) */
        t_sfl.now = 0;
        hook_passthru();
        return;
    }
    if (!t_sfl.in) {
        t_sfl.in = 1;
        t_sfl.n = 0;
        return;
    }
    /* each volume once: one that cannot be looked up (something else is mounted over it) is announced at each try.
       ponytail: more than 64 new volumes at once are left out of the sidebar */
    for (i = 0; i < t_sfl.n && t_sfl.a[i][0] != ga_of(c->gpr[3]); i++) {}
    if (i == t_sfl.n && i < 64) {
        t_sfl.a[i][0] = ga_of(c->gpr[3]);
        t_sfl.a[i][1] = ga_of(c->gpr[4]);
        t_sfl.n++;
    }
    hook_skip(0);
}

static void sfl_ret_vol(cpu_t *c, ga_t a0) {
    static u32 f;
    reg_t r3 = c->gpr[3], r4 = c->gpr[4];
    int i;
    (void)a0;
    if (!f) f = guest_sym("OSServices", "__Z10TestVolumeshPh");
    for (i = 0; f && i < t_sfl.n; i++) { /* (n can grow meanwhile) */
        ga_t a[3] = {t_sfl.a[i][0], t_sfl.a[i][1], 0};
        t_sfl.now = 1;
        guest_call(c, f, 3, a);
    }
    t_sfl.in = 0;
    c->gpr[3] = r3;
    c->gpr[4] = r4;
}

/* (bp, name, *sp, pid, instance, flags). Behistun's agents keep the flag (they stay out of the coreservicesd session),
   except for the distributed-notification server: with the 10.6 distnoted agent loaded, CoreFoundation's client in the
   translated fontd asked for it privileged, got 1100 (BOOTSTRAP_NOT_PRIVILEGED: the reply is ours, not root's) and
   trapped, and every PowerPC app then waited on fonts. PPCX_NO_DNPRIV=1: the agents keep it there too. */
static int bs_lookup2_on(void) {
    return bs_priv_on() || !getenv("PPCX_NO_DNPRIV");
}

static __thread ga_t t_bs2[3]; /* (bp, name, *sp) of the call */

static void bs_fix_lookup2(cpu_t *c) {
    t_bs2[0] = ga_of(c->gpr[3]);
    t_bs2[1] = ga_of(c->gpr[4]);
    t_bs2[2] = ga_of(c->gpr[5]);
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
static void bs_ret_lookup2(cpu_t *c, ga_t a0) {
    static u32 f;
    ga_t a[3];
    (void)a0;
    if (c->gpr[3] != 1100 || getenv("PPCX_NO_LOOKUPRETRY") || !t_bs2[1] || !t_bs2[2]) return;
    /* (only there: 10.6 answers 1100 for a per-user server - the pasteboard's - and callers fall back on it) */
    if (strncmp((const char *)GPTR(t_bs2[1]), "com.apple.distributed_notifications", 35)) return;
    if (!f) f = guest_sym("libSystem.B.dylib", "_bootstrap_look_up");
    if (!f) return;
    a[0] = t_bs2[0];
    a[1] = t_bs2[1];
    a[2] = t_bs2[2];
    c->gpr[3] = guest_call(c, f, 3, a);
    fprintf(stderr, "ppcx: bootstrap_look_up2(\"%s\") was refused (not privileged): bootstrap_look_up -> %d\n",
        (const char *)GPTR(t_bs2[1]), (int)c->gpr[3]);
}

int ls_on(void);
void ls_fix_openfromrefspec(cpu_t *), ls_fix_openfsref(cpu_t *), ls_fix_launchapp(cpu_t *),
    ls_fix_aecreatedesc(cpu_t *);
void ae_fix_processae(cpu_t *);
int uti_on(void);
void uti_fix_status(cpu_t *), uti_ret_status(cpu_t *, ga_t);
void uti_fix_dynfile(cpu_t *), uti_ret_dynfile(cpu_t *, ga_t);
void sem_fix_rwlock(cpu_t *);
int dns_native(void);
void dns_fix_gethostbyaddr(cpu_t *), dns_fix_getipnodebyname(cpu_t *), dns_fix_getipnodebyaddr(cpu_t *),
    dns_fix_getnameinfo_async(cpu_t *), dns_fix_async_reply(cpu_t *), dns_fix_async_cancel(cpu_t *);
void dns_fix_getaddrinfo(cpu_t *), dns_ret_getaddrinfo(cpu_t *, ga_t), dns_fix_getaddrinfo_async(cpu_t *),
    dns_fix_gethostbyname(cpu_t *), dns_fix_gethostbyname2(cpu_t *);
int dns_list_on(void);
void dns_fix_res_query(cpu_t *), dns_fix_queryrecord(cpu_t *), dns_fix_dnsaddrinfo(cpu_t *);
void dns_fix_getnameinfo(cpu_t *), dns_ret_getnameinfo(cpu_t *, ga_t);
void uti_fix_tag(cpu_t *), uti_fix_id(cpu_t *), uti_fix_allids(cpu_t *), uti_fix_conforms(cpu_t *),
    uti_fix_desc(cpu_t *), uti_fix_decl(cpu_t *), uti_fix_alltags(cpu_t *);
void uti_ret_tag(cpu_t *, ga_t), uti_ret_id(cpu_t *, ga_t), uti_ret_allids(cpu_t *, ga_t),
    uti_ret_conforms(cpu_t *, ga_t), uti_ret_desc(cpu_t *, ga_t), uti_ret_decl(cpu_t *, ga_t),
    uti_ret_alltags(cpu_t *, ga_t);
int ion_on(void);
void ion_fix_allow(cpu_t *), ion_fix_cancel(cpu_t *), ion_fix_dereg(cpu_t *), ion_fix_portdestroy(cpu_t *);
void cgs_fix_evsecs(cpu_t *), cgs_fix_evcount(cpu_t *);
void mach_fix_iomasterport(cpu_t *), mach_fix_ioaddinterest(cpu_t *), mach_fix_iosyspower(cpu_t *);
int svcm_leopard_on(void), svcm_on(void);
void svcm_ret_entries(cpu_t *, ga_t), svcm_fix_entries(cpu_t *), svcm_fix_perform(cpu_t *);
int clip_on(void);
void clip_fix_setkeeper(cpu_t *), clip_fix_getpid(cpu_t *), clip_fix_resolvelocal(cpu_t *), clip_fix_declare(cpu_t *),
    clip_fix_sendaction(cpu_t *);
void clip_fixret_declare(cpu_t *, ga_t), clip_fixret_sendaction(cpu_t *, ga_t);
int clip_want_eagertext(void);

/* svc.c */
int svc_tls_on(void);
void svc_tls_ANYROOT(cpu_t *), svc_tls_BOOL1(cpu_t *), svc_tls_BOOL2(cpu_t *), svc_tls_BUFFERED(cpu_t *),
    svc_tls_CLOSE(cpu_t *), svc_tls_COPYTRUST(cpu_t *), svc_tls_DISPOSE(cpu_t *), svc_tls_EXPCERTS(cpu_t *),
    svc_tls_EXPROOTS(cpu_t *), svc_tls_GETCIPH(cpu_t *), svc_tls_GETCONN(cpu_t *), svc_tls_GETNEGPROTO(cpu_t *),
    svc_tls_GETPEERID(cpu_t *), svc_tls_GETPEERNAME(cpu_t *), svc_tls_GETPEERNAMELEN(cpu_t *),
    svc_tls_GETPROTO(cpu_t *), svc_tls_GETPROTOEN(cpu_t *), svc_tls_GETVERIFY(cpu_t *), svc_tls_HANDSHAKE(cpu_t *),
    svc_tls_NEGCIPH(cpu_t *), svc_tls_NEW(cpu_t *), svc_tls_NUMCIPH(cpu_t *), svc_tls_OK(cpu_t *),
    svc_tls_OPTION(cpu_t *), svc_tls_PEERCERTS(cpu_t *), svc_tls_READ(cpu_t *), svc_tls_SETCONN(cpu_t *),
    svc_tls_SETIO(cpu_t *), svc_tls_SETPEERID(cpu_t *), svc_tls_SETPEERNAME(cpu_t *), svc_tls_SETPROTO(cpu_t *),
    svc_tls_SETVERIFY(cpu_t *), svc_tls_STATE(cpu_t *), svc_tls_UNIMPL(cpu_t *), svc_tls_WRITE(cpu_t *),
    svc_tls_ZERO1(cpu_t *), svc_tls_ZERO123(cpu_t *), svc_tls_SETCERT(cpu_t *);
int svc_cs_on(void);
void svc_cs_GETBYAVID(cpu_t *), svc_cs_GETSYS(cpu_t *);
int svc_dev_on(void);
void svc_bt_AVAIL(cpu_t *), svc_bt_NHID(cpu_t *), svc_ff_NOIF(cpu_t *), svc_ff_OK(cpu_t *);
/* ff.c */
int ff_on(void);
void ff_is(cpu_t *), ff_create(cpu_t *), ff_release(cpu_t *), ff_mkeffect(cpu_t *), ff_rmeffect(cpu_t *),
    ff_descape(cpu_t *), ff_eescape(cpu_t *), ff_state(cpu_t *), ff_command(cpu_t *), ff_setprop(cpu_t *),
    ff_getprop(cpu_t *), ff_coop(cpu_t *), ff_caps(cpu_t *), ff_download(cpu_t *), ff_unload(cpu_t *), ff_stop(cpu_t *),
    ff_start(cpu_t *), ff_status(cpu_t *), ff_getparam(cpu_t *), ff_setparam(cpu_t *);

static int ff_off(void) {
    return svc_dev_on() && !ff_on();
}

int svc_ab_on(void);
void svc_ab_SHARED(cpu_t *), svc_ab_PEOPLE(cpu_t *), svc_ab_GROUPS(cpu_t *), svc_ab_GMEMBERS(cpu_t *),
    svc_ab_GSUBGROUPS(cpu_t *), svc_ab_RECVAL(cpu_t *), svc_ab_RECUID(cpu_t *), svc_ab_RECTYPE(cpu_t *),
    svc_ab_MVCOUNT(cpu_t *), svc_ab_MVVAL(cpu_t *), svc_ab_MVLABEL(cpu_t *);
int svc_sg_on(void);
void svc_sg_INIT(cpu_t *), svc_sg_NEWCHAN(cpu_t *), svc_sg_DATAPROC(cpu_t *), svc_sg_START(cpu_t *),
    svc_sg_STOP(cpu_t *), svc_sg_IDLE(cpu_t *), svc_sg_OK(cpu_t *), svc_sg_DEVLIST(cpu_t *),
    svc_sg_DISPDEVLIST(cpu_t *);
int svc_ossl_on(void);
void svc_ossl_NEW(cpu_t *, ga_t), svc_ossl_NEW97(cpu_t *, ga_t), svc_ossl_PEERCERT(cpu_t *),
    svc_ossl_VERIFYRES(cpu_t *), svc_ossl_DROP(cpu_t *), svc_ossl_CTRL(cpu_t *), svc_ossl_CONNECT(cpu_t *),
    svc_ossl_READ(cpu_t *), svc_ossl_PEEK(cpu_t *), svc_ossl_WRITE(cpu_t *), svc_ossl_SHUTDOWN(cpu_t *),
    svc_ossl_GETERR(cpu_t *), svc_ossl_WANT(cpu_t *), svc_ossl_STATE(cpu_t *), svc_ossl_PENDING(cpu_t *);
int svc_vkext_on(void);
void svc_vkext_SERVICE(cpu_t *), svc_vkext_OPEN(cpu_t *), svc_vkext_CLOSE(cpu_t *), svc_vkext_CALLSTRUCT(cpu_t *);
int svc_dbl_on(void), svc_sc_on(void), svc_kc_on(void);
void svc_fix_dbltime(cpu_t *), svc_fix_nxclicktime(cpu_t *);
void svc_sc_ACCEPT(cpu_t *), svc_sc_ADDTEMP(cpu_t *), svc_sc_ADDVALUE(cpu_t *), svc_sc_COMPUTER(cpu_t *),
    svc_sc_CONSOLE(cpu_t *), svc_sc_CREATE(cpu_t *), svc_sc_CREATEOPT(cpu_t *), svc_sc_DHCP(cpu_t *),
    svc_sc_KEYLIST(cpu_t *), svc_sc_LOCALHOST(cpu_t *), svc_sc_LOCATION(cpu_t *), svc_sc_MULTIPLE(cpu_t *),
    svc_sc_NOTIFIED(cpu_t *), svc_sc_NOTIFYKEYS(cpu_t *), svc_sc_NOTIFYVALUE(cpu_t *), svc_sc_PROXIES(cpu_t *),
    svc_sc_REFUSE(cpu_t *), svc_sc_REMOVE(cpu_t *), svc_sc_SETMULTI(cpu_t *), svc_sc_SETVALUE(cpu_t *),
    svc_sc_SOURCE(cpu_t *), svc_sc_TOUCH(cpu_t *), svc_sc_TYPEID(cpu_t *), svc_sc_VALUE(cpu_t *),
    svc_sc_NOTIFYFD(cpu_t *);
void svc_kcg_SecKeychainSetDefault(cpu_t *), svc_kcg_SecKeychainSetSettings(cpu_t *),
    svc_kcg_SecKeychainCopySettings(cpu_t *), svc_kcg_SecKeychainCopyAccess(cpu_t *),
    svc_kcg_SecKeychainSetAccess(cpu_t *), svc_kcg_SecKeychainGetCSPHandle(cpu_t *),
    svc_kcg_SecKeychainGetDLDBHandle(cpu_t *), svc_kcg_SecKeychainSetSearchList(cpu_t *),
    svc_kcg_SecKeychainChangePassword(cpu_t *), svc_kcg_SecKeychainAttributeInfoForItemID(cpu_t *),
    svc_kcg_SecKeychainItemCopyAccess(cpu_t *), svc_kcg_SecKeychainItemSetAccess(cpu_t *),
    svc_kcg_SecKeychainItemGetUniqueRecordID(cpu_t *), svc_kcg_SecKeychainItemGetDLDBHandle(cpu_t *),
    svc_kcg_SecKeychainItemCreatePersistentReference(cpu_t *), svc_kcg_SecKeychainItemCreateCopy(cpu_t *),
    svc_kcg_SecKeychainItemExport(cpu_t *), svc_kcg_SecKeychainItemImport(cpu_t *), svc_kcg_SecKeyCreatePair(cpu_t *),
    svc_kcg_SecKeyGenerate(cpu_t *), svc_kcg_SecIdentitySearchCreate(cpu_t *),
    svc_kcg_SecIdentityCreateWithCertificate(cpu_t *), svc_kcg_SecCertificateAddToKeychain(cpu_t *),
    svc_kcg_SecCertificateFindByIssuerAndSN(cpu_t *), svc_kcg_SecCertificateFindByEmail(cpu_t *),
    svc_kcg_SecCertificateFindBySubjectKeyID(cpu_t *), svc_kcg_SecTrustSetKeychains(cpu_t *);
int svc_tr_on(void);
void svc_tr_SecTrustCreateWithCertificates(cpu_t *), svc_tr_SecTrustEvaluate(cpu_t *),
    svc_tr_SecTrustGetResult(cpu_t *), svc_tr_SecTrustSetAnchorCertificates(cpu_t *),
    svc_tr_SecTrustSetAnchorCertificatesOnly(cpu_t *), svc_tr_SecTrustSetPolicies(cpu_t *),
    svc_tr_SecTrustCopyPolicies(cpu_t *), svc_tr_SecTrustSetVerifyDate(cpu_t *), svc_tr_SecTrustSetKeychains(cpu_t *),
    svc_tr_SecTrustGetCssmResultCode(cpu_t *), svc_tr_SecTrustGetCertificateCount(cpu_t *),
    svc_tr_SecTrustGetCertificateAtIndex(cpu_t *), svc_tr_SecTrustCopyAnchorCertificates(cpu_t *),
    svc_tr_SecTrustCopyCustomAnchorCertificates(cpu_t *), svc_tr_SecTrustCopyExtendedResult(cpu_t *),
    svc_tr_SecTrustCopyPublicKey(cpu_t *), svc_tr_SecTrustGetCssmResult(cpu_t *), svc_tr_SecTrustGetTPHandle(cpu_t *),
    svc_tr_SecTrustSetParameters(cpu_t *), svc_tr_SecTrustGetUserTrust(cpu_t *), svc_tr_SecTrustSetUserTrust(cpu_t *),
    svc_tr_SecTrustGetCSSMAnchorCertificates(cpu_t *), svc_tr_SecPolicyCreateBasicX509(cpu_t *),
    svc_tr_SecPolicyCreateSSL(cpu_t *), svc_tr_SecPolicyGetOID(cpu_t *), svc_tr_SecPolicyGetValue(cpu_t *),
    svc_tr_SecPolicySetValue(cpu_t *), svc_tr_SecPolicyGetTPHandle(cpu_t *),
    svc_tr_SecCertificateCopyCommonName(cpu_t *), svc_tr_SecCertificateGetCommonName(cpu_t *),
    svc_tr_SecCertificateCopySubjectSummary(cpu_t *), svc_tr_SecCertificateCopyEmailAddresses(cpu_t *),
    svc_tr_SecCertificateGetEmailAddress(cpu_t *), svc_tr_SecCertificateIsSelfSigned(cpu_t *);
void svc_kc_COPYDEFAULT(cpu_t *), svc_kc_OPEN(cpu_t *), svc_kc_CREATE(cpu_t *), svc_kc_DELETE(cpu_t *),
    svc_kc_UNLOCK(cpu_t *), svc_kc_LOCK(cpu_t *), svc_kc_STATUS(cpu_t *), svc_kc_PATH(cpu_t *), svc_kc_ADDGEN(cpu_t *),
    svc_kc_FINDGEN(cpu_t *), svc_kc_ADDINET(cpu_t *), svc_kc_FINDINET(cpu_t *), svc_kc_FREECONTENT(cpu_t *),
    svc_kc_MODIFY(cpu_t *), svc_kc_ITEMDELETE(cpu_t *), svc_kc_COPYCONTENT(cpu_t *), svc_kc_COPYATTRDATA(cpu_t *),
    svc_kc_FREEATTRDATA(cpu_t *), svc_kc_SEARCHCREATE(cpu_t *), svc_kc_SEARCHNEXT(cpu_t *), svc_kc_SETUI(cpu_t *),
    svc_kc_GETUI(cpu_t *), svc_kc_ITEMKEYCHAIN(cpu_t *), svc_kc_ITEMCREATE(cpu_t *), svc_kc_SEARCHLIST(cpu_t *),
    svc_kc_ADDCALLBACK(cpu_t *), svc_kc_REMOVECALLBACK(cpu_t *);

int svc_fsmakepath_on(void);
void svc_fsmakepath_fix(cpu_t *), svc_fsmakepath_ret(cpu_t *, ga_t);
int svc_mntnotify_on(void);
void svc_mntnotify_ret(cpu_t *, ga_t), svc_mntchg_ret(cpu_t *, ga_t), svc_volunmount_dev_fix(cpu_t *),
    svc_rootuniv_fix(cpu_t *);
int svc_da_on(void);
void svc_da_bsdname(cpu_t *), svc_da_desc(cpu_t *), svc_da_disk(cpu_t *), svc_da_iomedia(cpu_t *), svc_da_noop(cpu_t *),
    svc_da_regdis(cpu_t *), svc_da_regchg(cpu_t *), svc_da_mount(cpu_t *), svc_da_mountargs(cpu_t *),
    svc_da_rename(cpu_t *), svc_da_claim(cpu_t *), svc_da_unsched(cpu_t *), svc_da_copymedia(cpu_t *),
    svc_da_unmount(cpu_t *), svc_da_eject(cpu_t *), svc_da_regapp(cpu_t *), svc_da_regidle(cpu_t *),
    svc_da_sched(cpu_t *), svc_da_session(cpu_t *), svc_da_setq(cpu_t *), svc_da_tramp(cpu_t *), svc_da_unreg(cpu_t *),
    svc_da_volpath(cpu_t *), svc_da_whole(cpu_t *), svc_da_runspecific(cpu_t *), svc_da_asched(cpu_t *),
    svc_da_regunappr(cpu_t *), svc_da_unregappr(cpu_t *), svc_da_peek(cpu_t *);

int svc_auth_on(void);
void svc_auth_create(cpu_t *), svc_auth_free(cpu_t *), svc_auth_copyrights(cpu_t *), svc_auth_copyinfo(cpu_t *),
    svc_auth_freeset(cpu_t *), svc_auth_mkext(cpu_t *), svc_auth_fromext(cpu_t *), svc_auth_exec(cpu_t *);

int dnd_guest_on(void), dnd_local_on(void);
void dnd_fix_startdragging(cpu_t *), dnd_fix_track(cpu_t *), dnd_fix_recv(cpu_t *), dnd_fix_remove(cpu_t *),
    dnd_fix_mouse(cpu_t *), dnd_fix_attrs(cpu_t *);
void dnd_ret_install(cpu_t *, ga_t);

int svc_ps_on(void), svc_prt_on(void);
void svc_prt_files(cpu_t *);
void svc_prt_files_ret(cpu_t *, ga_t);
void svc_ps_adapter(cpu_t *), svc_ps_descr(cpu_t *), svc_ps_info(cpu_t *), svc_ps_list(cpu_t *), svc_ps_notify(cpu_t *),
    svc_ps_null(cpu_t *), svc_ps_providing(cpu_t *), svc_ps_warning(cpu_t *);

int hidold_on(void);
void hidold_fix_createplugin(cpu_t *), hidold_fix_destroyplugin(cpu_t *);
int svc_hid_on(void);
void svc_hid_regremoval(cpu_t *), svc_hid_regvalue(cpu_t *), svc_hid_dev_sched(cpu_t *), svc_hid_runspecific(cpu_t *),
    svc_hid_accept(cpu_t *), svc_hid_dev_close(cpu_t *), svc_hid_dev_conforms(cpu_t *), svc_hid_dev_elements(cpu_t *),
    svc_hid_dev_getvalue(cpu_t *), svc_hid_dev_open(cpu_t *), svc_hid_dev_service(cpu_t *),
    svc_hid_dev_setvalue(cpu_t *), svc_hid_el_children(cpu_t *), svc_hid_el_collection(cpu_t *),
    svc_hid_el_cookie(cpu_t *), svc_hid_el_device(cpu_t *), svc_hid_el_dupindex(cpu_t *), svc_hid_el_hasnull(cpu_t *),
    svc_hid_el_haspreferred(cpu_t *), svc_hid_el_isarray(cpu_t *), svc_hid_el_isnonlinear(cpu_t *),
    svc_hid_el_isrelative(cpu_t *), svc_hid_el_isvirtual(cpu_t *), svc_hid_el_iswrapping(cpu_t *),
    svc_hid_el_lmax(cpu_t *), svc_hid_el_lmin(cpu_t *), svc_hid_el_name(cpu_t *), svc_hid_el_parent(cpu_t *),
    svc_hid_el_pmax(cpu_t *), svc_hid_el_pmin(cpu_t *), svc_hid_el_reportcount(cpu_t *), svc_hid_el_reportid(cpu_t *),
    svc_hid_el_reportsize(cpu_t *), svc_hid_el_type(cpu_t *), svc_hid_el_unit(cpu_t *), svc_hid_el_unitexp(cpu_t *),
    svc_hid_el_usage(cpu_t *), svc_hid_el_usagepage(cpu_t *), svc_hid_getprop(cpu_t *), svc_hid_mgr_close(cpu_t *),
    svc_hid_mgr_copydevices(cpu_t *), svc_hid_mgr_create(cpu_t *), svc_hid_mgr_match(cpu_t *),
    svc_hid_mgr_open(cpu_t *), svc_hid_mgr_regmatch(cpu_t *), svc_hid_mgr_sched(cpu_t *), svc_hid_q_add(cpu_t *),
    svc_hid_q_contains(cpu_t *), svc_hid_q_create(cpu_t *), svc_hid_q_depth(cpu_t *), svc_hid_q_device(cpu_t *),
    svc_hid_q_next(cpu_t *), svc_hid_q_next0(cpu_t *), svc_hid_q_remove(cpu_t *), svc_hid_q_start(cpu_t *),
    svc_hid_q_stop(cpu_t *), svc_hid_val_bytes(cpu_t *), svc_hid_val_createint(cpu_t *), svc_hid_val_element(cpu_t *),
    svc_hid_val_int(cpu_t *), svc_hid_val_len(cpu_t *), svc_hid_val_scaled(cpu_t *), svc_hid_val_ts(cpu_t *);
int bridge_volindex_on(void);
void bridge_volindex_fix(cpu_t *), bridge_volindex_ret(cpu_t *, ga_t);
int svc_dm_on(void), svc_dmid_on(void);
void svc_dm_newlist(cpu_t *), svc_dm_getindexed(cpu_t *), svc_dm_dispose(cpu_t *), svc_dm_idbygd(cpu_t *),
    svc_dm_idbygd_ret(cpu_t *, ga_t), svc_dm_untag(cpu_t *);
int svc_iok_on(void);
void svc_iok_regiter(cpu_t *), svc_iok_conforms(cpu_t *), svc_iok_getclass(cpu_t *);
void svc_iok_services(cpu_t *), svc_iok_service(cpu_t *), svc_iok_bsdname(cpu_t *), svc_iok_props(cpu_t *),
    svc_iok_prop(cpu_t *), svc_iok_addnotif(cpu_t *);
int svc_charpal_on(void);
void svc_charpal_fix(cpu_t *), svc_imk_fix(cpu_t *);
int svc_help_on(void);
void svc_help_clear(cpu_t *), svc_help_gotopage(cpu_t *), svc_help_lookup(cpu_t *);
void svc_help_ret(cpu_t *, ga_t);

int svc_volicon_on(void);
void svc_sfl_icon(cpu_t *);
void svc_sfl_icon_ret(cpu_t *, ga_t);
int svc_ql_on(void);
void svc_ql_thumb(cpu_t *);
void svc_qlt_create(cpu_t *), svc_qlt_create_ret(cpu_t *, ga_t), svc_qlt_copy(cpu_t *), svc_qlt_rect(cpu_t *);
int svc_kexturl_on(void);
void svc_kexturl(cpu_t *);
int cgs_sessiondict_on(void);
void cgs_fix_sessiondict(cpu_t *);
int cgs_wincopy_on(void);
void cgs_fix_wincopy(cpu_t *);
int svc_icon_on(void);
void svc_sc_CONSOLEINFO(cpu_t *), svc_icon_geticonref(cpu_t *), svc_icon_fileinfo(cpu_t *);
void svc_icon_ret(cpu_t *, ga_t);

int ax_on(void);
void ax_reg_fix(cpu_t *), ax_post_fix(cpu_t *);
int axc_want(void);
void axc_names_fix(cpu_t *), axc_value_fix(cpu_t *), axc_count_fix(cpu_t *), axc_values_fix(cpu_t *),
    axc_settable_fix(cpu_t *), axc_set_fix(cpu_t *), axc_pnames_fix(cpu_t *), axc_pvalue_fix(cpu_t *),
    axc_actnames_fix(cpu_t *), axc_actdesc_fix(cpu_t *), axc_perform_fix(cpu_t *), axc_atpos_fix(cpu_t *),
    axc_multi_fix(cpu_t *), axc_postkey_fix(cpu_t *), axc_getpid_fix(cpu_t *), axc_timeout_fix(cpu_t *),
    axc_createapp_fix(cpu_t *), axc_createsys_fix(cpu_t *), axc_enabled_fix(cpu_t *), axc_obscreate_fix(cpu_t *),
    axc_obssrc_fix(cpu_t *), axc_obsadd_fix(cpu_t *), axc_obsrem_fix(cpu_t *);
int ds_on(void);
void ds_open(cpu_t *), ds_close(cpu_t *), ds_verify(cpu_t *), ds_nodecount(cpu_t *), ds_findnodes(cpu_t *),
    ds_nodename(cpu_t *), ds_opennode(cpu_t *), ds_closenode(cpu_t *), ds_recordlist(cpu_t *), ds_releasectx(cpu_t *),
    ds_recentry(cpu_t *), ds_attrentry(cpu_t *), ds_attrvalue(cpu_t *), ds_closelist(cpu_t *), ds_auth(cpu_t *),
    ds_unsupported(cpu_t *), ds_nodeinfo(cpu_t *), ds_valsearch(cpu_t *), ds_valsearchd(cpu_t *),
    ds_mvalsearch(cpu_t *), ds_mvalsearchd(cpu_t *);
int svc_posefix_on(void);
void svc_posefix(cpu_t *);
int svc_ica_on(void);
void svc_ica_devlist(cpu_t *), svc_ica_copydict(cpu_t *), svc_ica_childcount(cpu_t *), svc_ica_nthchild(cpu_t *),
    svc_ica_register(cpu_t *), svc_ica_propbytype(cpu_t *), svc_ica_objinfo(cpu_t *), svc_ica_parent(cpu_t *),
    svc_ica_root(cpu_t *), svc_ica_getrefcon(cpu_t *), svc_ica_setrefcon(cpu_t *), svc_ica_propcount(cpu_t *),
    svc_ica_nthprop(cpu_t *), svc_ica_propinfo(cpu_t *), svc_ica_propdata(cpu_t *), svc_ica_propparent(cpu_t *),
    svc_ica_thumb(cpu_t *), svc_ica_data(cpu_t *), svc_ica_download(cpu_t *), svc_ica_message(cpu_t *),
    svc_ica_open(cpu_t *), svc_ica_close(cpu_t *), svc_ica_registerfor(cpu_t *);
int svc_recents_on(void), svc_lsfind_on(void), ls_openapp_on(void), svc_wsapps_on(void);
int svc_imgx_on(void);
void svc_imgx_fix0(cpu_t *), svc_imgx_fix1(cpu_t *), svc_imgx_fix2(cpu_t *), svc_imgx_fix3(cpu_t *),
    svc_imgx_fix4(cpu_t *), svc_imgx_fix5(cpu_t *), svc_imgx_fix6(cpu_t *), svc_imgx_url_ret(cpu_t *, ga_t),
    svc_imgx_data_ret(cpu_t *, ga_t), svc_imgx_prov_ret(cpu_t *, ga_t), svc_imgx_types_ret(cpu_t *, ga_t),
    svc_imgx_tdata_ret(cpu_t *, ga_t), svc_imgx_tprov_ret(cpu_t *, ga_t), svc_imgx_turl_ret(cpu_t *, ga_t),
    svc_imgx_text_ret(cpu_t *, ga_t), svc_imgx_exts_ret(cpu_t *, ga_t);
int svc_audx_on(void);
void svc_audx_fix0(cpu_t *), svc_audx_fix1(cpu_t *), svc_audx_fix2(cpu_t *), svc_audx_fix3(cpu_t *),
    svc_audx_ret0(cpu_t *, ga_t), svc_audx_ret1(cpu_t *, ga_t), svc_audx_ret2(cpu_t *, ga_t),
    svc_audx_ret3(cpu_t *, ga_t);
void svc_qtgi_fix(cpu_t *), svc_qtgi_ret(cpu_t *, ga_t), svc_qtgi_flags_ret(cpu_t *, ga_t);
void svc_qtdr_fix(cpu_t *), svc_qtdr_ret(cpu_t *, ga_t), svc_qtdr_flags_ret(cpu_t *, ga_t);
int cgs_hotkeys_on(void);
void cgs_hk_register_fix(cpu_t *), cgs_hk_unregister_fix(cpu_t *), cgs_hk_register_ret(cpu_t *, ga_t);
int svc_coredock_on(void);
void svc_cd_min_title(cpu_t *), svc_cd_min_title_async(cpu_t *), svc_cd_restore(cpu_t *), svc_cd_restore_async(cpu_t *),
    svc_cd_restore_order(cpu_t *), svc_cd_restore_order_async(cpu_t *), svc_hide_others(cpu_t *), svc_show_all(cpu_t *);
int svc_qtdrm_on(void);
void svc_qtdrm_propinfo(cpu_t *), svc_qtdrm_prop(cpu_t *);
int svc_cgwl_on(void);
void svc_cgwl_info(cpu_t *), svc_cgwl_create(cpu_t *), svc_cgwl_desc(cpu_t *), svc_cgwl_image(cpu_t *),
    svc_cgwl_imagearr(cpu_t *);
int svc_ahreg_on(void);
void svc_ahreg_fsref_fix(cpu_t *), svc_ahreg_url_fix(cpu_t *), svc_ahgo_fix(cpu_t *);
int snd_audsvc_on(void);
void snd_fix_ss_create(cpu_t *), snd_fix_ss_dispose(cpu_t *), snd_fix_ss_play(cpu_t *), snd_fix_ss_alert(cpu_t *),
    snd_fix_ss_ok(cpu_t *), snd_fix_ss_getprop(cpu_t *), snd_fix_ss_setprop(cpu_t *);
int svc_netauth_on(void);
void svc_na_open(cpu_t *), svc_na_enum(cpu_t *), svc_na_mount(cpu_t *), svc_na_close(cpu_t *), svc_na_connect(cpu_t *);
int svc_idisk_on(void);
void svc_idisk_mount(cpu_t *), svc_idisk_isidisk(cpu_t *), svc_lsdn_fix(cpu_t *), svc_lsdn_ret(cpu_t *, ga_t);
int svc_md_on(void);
void svc_md_copyattr(cpu_t *), svc_md_copyattrs(cpu_t *), svc_md_copynames(cpu_t *), svc_md_copyqstr(cpu_t *),
    svc_md_count(cpu_t *), svc_md_execute(cpu_t *), svc_md_indexof(cpu_t *), svc_md_itemcreate(cpu_t *),
    svc_md_itemcreateurl(cpu_t *), svc_md_setattr(cpu_t *), svc_md_setattrs(cpu_t *), svc_md_setlocattr(cpu_t *),
    svc_md_rmattr(cpu_t *), svc_md_rmattrs(cpu_t *), svc_md_noop(cpu_t *), svc_md_enable(cpu_t *), svc_md_stop(cpu_t *),
    svc_md_setqueue(cpu_t *), svc_md_supportfiles(cpu_t *), svc_md_maxcount(cpu_t *), svc_md_zero(cpu_t *),
    svc_md_getbatching(cpu_t *), svc_md_isstopped(cpu_t *), svc_md_itemfsref(cpu_t *), svc_md_itemurl(cpu_t *),
    svc_md_querycreate(cpu_t *), svc_md_resultat(cpu_t *), svc_md_setcreateresult(cpu_t *), svc_md_setscope(cpu_t *),
    svc_md_true(cpu_t *), svc_md_valueat(cpu_t *);
void svc_lsh_fix(cpu_t *);
void svc_lsh_set_url_fix(cpu_t *);
void svc_lsh_ret_LSCopyApplicationURLsForURL(cpu_t *, ga_t),
    svc_lsh_ret_LSCopyDefaultHandlerForURLScheme(cpu_t *, ga_t),
    svc_lsh_ret_LSCopyAllHandlersForURLScheme(cpu_t *, ga_t),
    svc_lsh_ret_LSCopyDefaultRoleHandlerForContentType(cpu_t *, ga_t),
    svc_lsh_ret_LSCopyAllRoleHandlersForContentType(cpu_t *, ga_t),
    svc_lsh_ret_LSCopyApplicationForMIMEType(cpu_t *, ga_t);
void svc_wsapps_ret(cpu_t *, ga_t), svc_wsactive_ret(cpu_t *, ga_t);
void ls_fix_openapplication(cpu_t *);
void svc_lsfind_fix(cpu_t *);
void svc_lsfind_ret(cpu_t *, ga_t);
int svc_pmassert_on(void), svc_dispinfo_on(void), svc_useract_on(void);
void svc_useract_fix(cpu_t *);
void svc_pm_create_fix(cpu_t *), svc_pm_createname_fix(cpu_t *), svc_pm_release_fix(cpu_t *), svc_dispinfo_fix(cpu_t *);
void svc_sfl_create_fix(cpu_t *), svc_sfl_insert_fix(cpu_t *), svc_sfl_removeall_fix(cpu_t *);
void svc_sfl_create_ret(cpu_t *, ga_t), svc_sfl_insert_ret(cpu_t *, ga_t);
void svc_intlfc_fix(cpu_t *);
int svc_intlfc_on(void);
int svc_open_on(void);
void svc_fsref_fix(cpu_t *), svc_fsrefopt_fix(cpu_t *), svc_fsref_ret(cpu_t *, ga_t);
int svc_fsref_retry_on(void);
void svc_lsappinfo_fix(cpu_t *), svc_lsappurl_fix(cpu_t *), svc_lsappitem_fix(cpu_t *), svc_lsappfor_ret(cpu_t *, ga_t);
int svc_lsappfor_on(void);
void svc_open_url_fix(cpu_t *), svc_open_urlspec_fix(cpu_t *);
void svc_open_url_ret(cpu_t *, ga_t), svc_open_fsref_ret(cpu_t *, ga_t), svc_open_urlspec_ret(cpu_t *, ga_t);

/* exit(): the app's atexit handlers and static destructors run in the guest. 10.6's CoreAudio's, in a game that
   played sound (Zoo Tycoon 2), waits for its HAL's I/O thread, which today's coreaudiod never runs: the app
   stayed in the Dock after Quit, its main thread in a semaphore wait. A watchdog ends the process if exit has not
   finished within PPCX_EXIT_WAIT seconds (default 3; 0: no watchdog). */
static void *exit_watch(void *v) {
    const char *e = getenv("PPCX_EXIT_WAIT");
    double s = e ? atof(e) : 3.0;
    usleep((useconds_t)(s * 1e6));
    fprintf(stderr, "ppcx: exit(%d) did not finish within %.0f s (a guest atexit handler waits): ended\n",
        (int)(intptr_t)v, s);
    fflush(stdout);
    fflush(stderr);
    _exit((int)(intptr_t)v);
    return 0;
}

static int exitw_on(void) {
    const char *e = getenv("PPCX_EXIT_WAIT");
    return !e || atof(e) > 0;
}

static void exit_fix(cpu_t *c) {
    static int once;
    static u32 f_fflush;
    pthread_t t;
    ga_t code = ga_of(c->gpr[3]), a[1] = {0};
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

int qdcursor_on(void);
void qd_fix_registercursor(cpu_t *), qd_fix_setcursor(cpu_t *);

/* Spotlight: a 10.6 MDQuery talks to this Mac's mds in a protocol it no longer speaks, and a query never
   completed. ATS's font auto-activation runs one for a font an app asks for and does not have, on a thread it
   waits for: Internet Explorer hung with more than one processor (its GetFNum ran on a cooperative thread
   while the main thread yielded to it). MDQueryExecute fails at once instead, as with Spotlight off.
   PPCX_MDQUERY=1: as before. */
static int md_on(void) {
    return !getenv("PPCX_MDQUERY");
}

static void md_fix_execute(cpu_t *c) {
    (void)c;
    TR(1, "[md] MDQueryExecute: no Spotlight here\n");
    hook_skip(0);
}

/* cgs_retina.h */
int retina_on(void), retina_cui_on(void);
void retina_reset_ctm_ret(cpu_t *, ga_t), retina_fix_cuidraw(cpu_t *);

/* Adobe CS2's installer (AMIKit): -[AMIWarningListController setWarningDictArray:] changes the warning list
   under its table and only asks for a redraw (setNeedsDisplay:), but 10.6's NSTableView keeps the number of
   rows it was last told. With Version Cue already installed there are two warnings; checking a component
   takes "select at least one component" away, the table asked for row 1 of a list of one, and the exception
   cut the window's drawing short: the component rows, the space figures and the Continue button vanished.
   The table is reloaded after the list changes (reloadData: its row count asked again).
   PPCX_NO_AMIWARNFIX=1: not. */
static void fixret_amiwarn(cpu_t *c, ga_t self) {
    static u32 fsel, fmsg;
    static ga_t sreload;
    ga_t table, a[2];
    reg_t r3 = c->gpr[3];
    if (!fsel) {
        fsel = guest_sym("libobjc.A.dylib", "_sel_registerName");
        fmsg = guest_sym("libobjc.A.dylib", "_objc_msgSend");
    }
    if (!fsel || !fmsg || !self || !mem_mapped(self + WSZ, WSZ) || !(table = ldp(self + WSZ))) return;
    if (!sreload) {
        u32 m = guest_scratch_mark();
        a[0] = guest_strdup("reloadData");
        sreload = guest_call(c, fsel, 1, a);
        guest_scratch_release(m);
    }
    if (!sreload) return;
    a[0] = table;
    a[1] = sreload;
    guest_call(c, fmsg, 2, a);
    c->gpr[3] = r3;
}

static int want_amiwarn(void) {
    return !getenv("PPCX_NO_AMIWARNFIX");
}

/* NSWindow miniaturize: calls _disablePosting to pause autodisplay while in the Dock; the matching
   _enablePosting relied on a 10.6 CoreDock restore message that modern macOS does not deliver, leaving
   the window permanently unable to schedule displayIfNeeded after deminiaturize:. Re-enable posting
   and mark views dirty once deminiaturize: finishes. PPCX_NO_DEMINPOSTFIX=1: off. */
static void fixret_deminiaturize(cpu_t *c, ga_t self) {
    static u32 fsel, fmsg;
    static ga_t smin, spdis, sen, svnd;
    ga_t a[3];
    reg_t r3 = c->gpr[3];
    int n = 0;
    if (!self) return;
    if (!fsel) {
        fsel = guest_sym("libobjc.A.dylib", "_sel_registerName");
        fmsg = guest_sym("libobjc.A.dylib", "_objc_msgSend");
    }
    if (!fsel || !fmsg) return;
    if (!smin) {
        u32 m = guest_scratch_mark();
        a[0] = guest_strdup("isMiniaturized");
        smin = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("_postingDisabled");
        spdis = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("_enablePosting");
        sen = guest_call(c, fsel, 1, a);
        a[0] = guest_strdup("setViewsNeedDisplay:");
        svnd = guest_call(c, fsel, 1, a);
        guest_scratch_release(m);
    }
    if (!smin || !spdis || !sen || !svnd) return;
    a[0] = self;
    a[1] = smin;
    if (guest_call(c, fmsg, 2, a) & 0xff) {
        c->gpr[3] = r3;
        return;
    }
    while (n < 8) {
        a[0] = self;
        a[1] = spdis;
        if (!(guest_call(c, fmsg, 2, a) & 0xff)) break;
        a[0] = self;
        a[1] = sen;
        guest_call(c, fmsg, 2, a);
        n++;
    }
    if (n) {
        a[0] = self;
        a[1] = svnd;
        a[2] = 1;
        guest_call(c, fmsg, 3, a);
    }
    c->gpr[3] = r3;
}

static int want_deminpost(void) {
    return !getenv("PPCX_NO_DEMINPOSTFIX");
}

/* the text input's work on a typed key: one key-down at a time is handed over (cgs_win.h, ev_pop_gated) */
static void fix_tsmkey(cpu_t *c) {
    extern void cgs_tsm_key_begin(void);
    (void)c;
    cgs_tsm_key_begin();
}

static void fixret_tsmkey(cpu_t *c, ga_t a0) {
    extern void cgs_tsm_key_end(void);
    (void)c;
    (void)a0;
    cgs_tsm_key_end();
}

static int want_tsmkey(void) {
    extern int cgs_kdgate_on(void);
    return cgs_kdgate_on();
}

/* (observer: r3 a kind of notice, r4 the event): a key-down, repeat or modifier change taken off HIToolbox's queue */
static void fix_keydeq(cpu_t *c) {
    static u32 fcls, fknd;
    ga_t a[1], ev = ga_of(c->gpr[4]);
    u32 cls, knd;
    extern void cgs_key_dequeued(void);
    if (!fcls) {
        fcls = guest_sym("HIToolbox", "_GetEventClass");
        fknd = guest_sym("HIToolbox", "_GetEventKind");
    }
    if (!fcls || !fknd || !ev) return;
    a[0] = ev;
    cls = guest_call(c, fcls, 1, a);
    a[0] = ev;
    knd = guest_call(c, fknd, 1, a);
    if (cls == 0x6b657962 /* keyb */ && (knd == 1 || knd == 2 || knd == 4)) cgs_key_dequeued();
}

void mach_fix_launch_msg(cpu_t *c);

/* (mach.c: an agent's CheckIn, and GetJobs / GetJob for all) */
static int lmsg_on(void) {
    return !getenv("PPCX_NO_LAUNCHMSG");
}

void ionet_open(cpu_t *c);
void ionet_close(cpu_t *c);
void ionet_handle(cpu_t *c);
void ionet_read(cpu_t *c);
void asl_fix_open(cpu_t *c);
void asl_ret_open(cpu_t *c, ga_t r);

/* 10.5's _islGetInputSourceListWithAdditions makes a byte for each input source, counted before its cache file is
   there (a new user's first start: the keyboard layouts alone) and marks the sources after it is (more of them),
   past the block's end: calloc(1, count) there becomes calloc(1, count + 4096) */
static void isl_fix_list(cpu_t *c) {
    static int done;
    u32 fn, i;
    void jit_invalidate(u32, u32);
    (void)c;
    if (done || !guest_leopard()) return;
    done = 1;
    if (!(fn = guest_sym("HIToolbox", "_islGetInputSourceListWithAdditions"))) return;
    for (i = 4; i < 0x400; i += 4)
        if (ld32(fn + i) == 0x7e84a378u /* mr r4,r20 */ && ld32(fn + i - 4) == 0x38600001u /* li r3,1 */) {
            st32(fn + i, 0x38941000u);
            jit_invalidate(fn + i, 4);
            return;
        }
    TR(1, "[isl] the block's size not found\n");
}

/* REALbasic's threads (Mactracker) take turns at each tick, also in the middle of drawing. While one of them, in
   ShowWindow, had a window's views draw for the first time, the main thread's run loop flushed that same window: its
   views drew in the same CGContext, and each went on with the other's origin (a list drawn beside its place). A window
   that another thread is preparing is left to the next flush. (A thread that ended meanwhile never comes back: 2 s) */

static struct {
    ga_t win;
    pthread_t th;
    uint64_t t;
} g_pfv[8];

static pthread_mutex_t g_pfv_m = PTHREAD_MUTEX_INITIALIZER;

static void pfv_enter(cpu_t *c) {
    int i, k = 0;
    pthread_mutex_lock(&g_pfv_m);
    for (i = 0; i < 8; i++) {
        if (!g_pfv[i].win) {
            k = i;
            break;
        }
        if (g_pfv[i].t < g_pfv[k].t) k = i;
    }
    g_pfv[k].win = ga_of(c->gpr[3]);
    g_pfv[k].th = pthread_self();
    g_pfv[k].t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_unlock(&g_pfv_m);
}

static void pfv_leave(cpu_t *c, ga_t win) {
    int i;
    (void)c;
    pthread_mutex_lock(&g_pfv_m);
    for (i = 0; i < 8; i++)
        if (g_pfv[i].win == win && pthread_equal(g_pfv[i].th, pthread_self())) {
            g_pfv[i].win = 0;
            break;
        }
    pthread_mutex_unlock(&g_pfv_m);
}

static void pfv_flush(cpu_t *c) {
    int i, busy = 0;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&g_pfv_m);
    for (i = 0; i < 8; i++)
        if (g_pfv[i].win && g_pfv[i].win == ga_of(c->gpr[3]) && !pthread_equal(g_pfv[i].th, pthread_self()) &&
            now - g_pfv[i].t < 2000000000ull)
            busy = 1;
    pthread_mutex_unlock(&g_pfv_m);
    if (busy) {
        TR(1, "[win] flush of %08llx left for later: another thread prepares it\n", (u64)c->gpr[3]);
        hook_skip(0);
    }
}

static int pfv_on(void) {
    return !getenv("PPCX_NO_WINPREPFIX");
}

void clip_fix_cfpbcreate(cpu_t *c);
void clip_fixret_cfpbcreate(cpu_t *c, ga_t a0);
void clip_cli_exit(cpu_t *c);
int clip_cli_on(void), clip_pbcreate_on(void);
void rtp_gc_on(cpu_t *c, ga_t a0); /* commpage.c */
/* Leopard's garbage collector ages its blocks at the end of a collection with a plain load and store of the byte that
   holds a block's age and its reference count of 0, 1 or more. Other threads count in that byte under a lock the
   collector does not take there: a CFRetain or a new object's count in between was lost, and the object was freed in
   use (Quartz Composer's player quit with an Open panel on a busy Mac, whose files are read by a thread the collector
   does not stop). The store is made here, from the byte as it is then. PPCX_NO_GCAGE=1: as it was. */
static u32 g_gcage; /* the stb */

static void gc_age(cpu_t *c) {
    u32 w = g_gcage;
    u8 *p = GPTR(ga_of(c->gpr[(w >> 16) & 31] + (reg_t)(s16)w)), b = __atomic_load_n(p, __ATOMIC_RELAXED), n, k;
    ga_t t = ga_of(c->gpr[16]);
    do {
        k = b >> 2 & 15;
        n = (k & 3) || (k & 12) == 12 ? (u8)(ld8(t + k) << 2 | (b & 0xc3)) : b;
    } while (n != b && !__atomic_compare_exchange_n(p, &b, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
    /* (where a host function goes on; the collector's has its lr saved) */
    c->lr = canon(c->pc + 4);
}

/* Threads the collector does not know. Leopard's collector looks only at the stacks of threads registered with it, and
   a thread made with pthread_create is registered in +[NSThread currentThread], which first makes the NSThread object:
   that is on no known stack yet, and making it can itself start a collection on another processor. CarbonCore's own
   threads (an Open panel's) are never registered. A G5 mostly got through before the collector looked; here the code of
   a thread's first steps is translated as it runs, and objects in use were freed. So every thread of a program with
   garbage collection is registered before its function starts, and taken off after its keys are cleaned up.
   PPCX_NO_GCTHREAD=1: as it was. */
static ga_t g_gczone;
static u32 g_gcstub, g_gcreg_fn, g_gcunreg_fn, g_gckey, g_gccnt, g_gcself, g_gcgetspec;
static __thread u32 t_gcfun;
static __thread int t_gcreg;

/* the collector's record of this thread */
static ga_t gc_thread(cpu_t *c) {
    ga_t k = ldp(g_gczone + g_gckey);
    return guest_call(c, g_gcgetspec, 1, &k);
}

static void gc_start(cpu_t *c) {
    reg_t lr = c->lr;
    ga_t t;
    u32 f = t_gcfun;
    if (f != g_gcself && !gc_thread(c)) {
        guest_call(c, g_gcreg_fn, 1, &g_gczone);
        /* (NSThread's own calls count from 0 as before) */
        if ((t = gc_thread(c))) {
            st32(t + g_gccnt, 0);
            t_gcreg = 1;
        }
    }
    c->gpr[0] = lr;
    c->gpr[12] = canon(f);
    c->lr = canon(g_gcstub + 4);
}

static void gc_pthread_start(cpu_t *c) {
    if (g_gcstub) {
        t_gcfun = (u32)c->gpr[5];
        c->gpr[5] = g_gcstub;
    }
}

static void gc_wqthread(cpu_t *c) { /* (r6: the work item: its links, function and argument) */
    ga_t i = ga_of(c->gpr[6]) + 2 * WSZ;
    u32 f;
    if (g_gcstub && ga_of(c->gpr[6]) && (f = (u32)ldp(i)) != g_gcstub) {
        t_gcfun = f;
        stp(i, g_gcstub);
    }
}

static void gc_cleaned(cpu_t *c, ga_t a0) {
    ga_t t;
    (void)a0;
    if (!t_gcreg) return;
    t_gcreg = 0;
    if ((t = gc_thread(c))) {
        st32(t + g_gccnt, 1);
        guest_call(c, g_gcunreg_fn, 1, &g_gczone);
    }
}

/* CoreFoundation's table of bundles does not hold them, and with the collector on a bundle found there may already be
   garbage: _CFBundleFindByURL gives it out, the caller retains it, and the collector's thread takes its contents apart
   (Launch Services asked for a folder of applications does this all the time). What is found is retained here at once,
   until the function that looked for it has its own reference; a bundle in use again by the time it is to be taken
   apart is left alone, with a count of ours for a while (the collector frees what has no count once it is through with
   all of them), and one already being taken apart is not found. PPCX_NO_GCBUNDLE=1: as it was. */
static pthread_mutex_t g_gcb_m = PTHREAD_MUTEX_INITIALIZER;

static struct {
    ga_t b;
    uint64_t t;
} g_gcb[64];

static unsigned g_gcb_n;

static struct {
    ga_t b;
    uint64_t t;
} g_gckept[64];

static __thread ga_t t_gcb;
static u32 g_gcvalid, g_gccount, g_gcretain, g_gcrelease;

static int gcb_on(void) {
    return guest_leopard() && !getenv("PPCX_NO_GCBUNDLE");
}

static int gcb_ours(cpu_t *c, ga_t b) {
    ga_t a[2] = {g_gczone, b};
    u32 guest_sym(const char *lib, const char *sym);
    if (!g_gczone || !b) return 0;
    if (!g_gcrelease) {
        g_gcvalid = guest_sym("libauto.dylib", "_auto_zone_is_valid_pointer");
        g_gccount = guest_sym("libauto.dylib", "_auto_zone_retain_count");
        g_gcretain = guest_sym("CoreFoundation", "_CFRetain");
        g_gcrelease = guest_sym("CoreFoundation", "_CFRelease");
    }
    return g_gcvalid && g_gccount && g_gcretain && g_gcrelease && guest_call(c, g_gcvalid, 2, a);
}

static void gcb_settle(cpu_t *c) {
    ga_t b = t_gcb;
    if (b) {
        t_gcb = 0;
        guest_call(c, g_gcrelease, 1, &b);
    }
}

/* After _CFBundleFindByURL: the bundle found is retained, or not found if it is being taken apart. */
static void gcb_found(cpu_t *c, ga_t a0) {
    ga_t b = ga_of(c->gpr[3]), old = 0;
    int k, dying = 0;
    uint64_t now;
    (void)a0;
    if (!b || !gcb_ours(c, b)) return;
    guest_call(c, g_gcretain, 1, &b);
    now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&g_gcb_m);
    for (k = 0; k < 64; k++)
        if (g_gcb[k].b == b && now - g_gcb[k].t < 2000000000ull) dying = 1;
    for (k = 0; k < 64; k++)
        if (g_gckept[k].b && now - g_gckept[k].t > 5000000000ull) {
            old = g_gckept[k].b;
            g_gckept[k].b = 0;
            break;
        }
    pthread_mutex_unlock(&g_gcb_m);
    if (old) guest_call(c, g_gcrelease, 1, &old);
    if (dying) {
        guest_call(c, g_gcrelease, 1, &b);
        c->gpr[3] = 0;
        return;
    }
    gcb_settle(c);
    t_gcb = b;
}

static void gcb_user(cpu_t *c, ga_t a0) {
    (void)a0;
    gcb_settle(c);
}

/* Before a bundle is taken apart by the collector: left alone if somebody has it again. */
static void gcb_dealloc(cpu_t *c) {
    ga_t b = ga_of(c->gpr[3]), a[2] = {g_gczone, b};
    int used;
    if (!gcb_ours(c, b)) return;
    pthread_mutex_lock(&g_gcb_m);
    if (!(used = (int)guest_call(c, g_gccount, 2, a) > 0)) {
        unsigned k = g_gcb_n++ & 63;
        g_gcb[k].b = b;
        g_gcb[k].t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    }
    pthread_mutex_unlock(&g_gcb_m);
    if (used) {
        int k;
        guest_call(c, g_gcretain, 1, &b);
        pthread_mutex_lock(&g_gcb_m);
        /* (more than 64: they stay) */
        for (k = 0; k < 64; k++)
            if (!g_gckept[k].b) {
                g_gckept[k].b = b;
                g_gckept[k].t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                break;
            }
        pthread_mutex_unlock(&g_gcb_m);
        TR(1, "[gc] bundle %llx is in use again\n", (u64)b);
        hook_skip(0);
    }
}

/* +[NSGarbageCollector defaultCollector] shows its object to other threads before it has noted the zone: they then
 * registered with none */
static void gc_zonearg(cpu_t *c) {
    if (!ga_of(c->gpr[3]) && g_gczone) c->gpr[3] = g2r(g_gczone);
}

/* Finds in 10.5's libauto what registering a thread with the garbage collector takes (thread key, counter,
   functions), for threads that were running before it was turned on. */
static void gc_threads(ga_t zone) {
    u32 a, h, k, j, w, key = 0, cnt = 0, guest_sym(const char *lib, const char *sym);
    if (g_gcstub || !zone || !guest_leopard() || getenv("PPCX_NO_GCTHREAD")) return;
    if (!(a = guest_sym("libauto.dylib", "__ZN4Auto4Zone15register_threadEv")) ||
        !(g_gcreg_fn = guest_sym("libauto.dylib", "_auto_zone_register_thread")) ||
        !(g_gcunreg_fn = guest_sym("libauto.dylib", "_auto_zone_unregister_thread")) ||
        !(g_gcgetspec = guest_sym("libSystem.B.dylib", "_pthread_getspecific"))) {
        TR(1, "[gc] the threads' functions are not found\n");
        return;
    }
    /* the key: the first load into r3 from r3; the count: what 1 is added to and stored back */
    for (k = 0; k < 100 && !cnt; k++) {
        w = ld32(a + 4 * k);
        if (!key && ((w & 0xffff0000u) == 0x80630000u || (w & 0xffff0003u) == 0xe8630000u)) key = w & 0xfffc;
        if ((w & 0xfc00ffffu) == 0x38000001u && (w >> 21 & 31) == (w >> 16 & 31))
            for (j = 1; j < 8 && j < k && !cnt; j++)
                if ((ld32(a + 4 * (k - j)) >> 21) == (0x80000000u >> 21 | (w >> 21 & 31)))
                    cnt = ld32(a + 4 * (k - j)) & 0xffff;
    }
    if (!key || !cnt || cnt > 0x100 || !(h = guest_hostfn(gc_start))) {
        TR(1, "[gc] the threads' code is not the one known\n");
        return;
    }
    g_gczone = zone;
    g_gckey = key;
    g_gccnt = cnt;
    g_gcself = guest_sym("libauto.dylib", "__Z22auto_collection_threadPv");
    /* mtlr r0, mtctr r12, bctr */
    k = code_alloc(4);
    st32(k, ld32(h));
    st32(k + 4, 0x7c0803a6u);
    st32(k + 8, 0x7d8903a6u);
    st32(k + 12, 0x4e800420u);
    g_gcstub = k;
    TR(1, "[gc] threads are registered: key at %x, count at %x, collector %08x\n", key, cnt, g_gcself);
}

/* After the collector's zone was made: turns on its registration of threads, and changes the instruction that
   writes a block's age to a host call (gc_age). */
static void gc_on(cpu_t *c, ga_t a0) {
    u32 a, k, w, r = 0, guest_sym(const char *lib, const char *sym);
    void jit_invalidate(u32, u32);
    rtp_gc_on(c, a0);
    gc_threads(ga_of(c->gpr[3]));
    if (g_gcage || !guest_leopard() || getenv("PPCX_NO_GCAGE") ||
        !(a = guest_sym(
              "libauto.dylib", "__ZN4Auto20visitAllocatedBlocksINS_23scavenge_blocks_visitorEEEbPNS_4ZoneERT_")))
        return;
    /* the one stb of the function with the block's register, 29, and its table in 16 */
    for (k = 0; k < 200; k++)
        if (((w = ld32(a + 4 * k)) & 0xfc1f0000u) == 0x981d0000u && (w & 0xffff) > 0x2000) {
            if (r) return;
            r = a + 4 * k;
        }
    /* lbzx from r16 */
    for (k = 1, w = 0; r && k < 10; k++)
        if ((ld32(r - 4 * k) & 0xfc0007feu) == 0x7c0000aeu &&
            ((ld32(r - 4 * k) >> 16 & 31) == 16 || (ld32(r - 4 * k) >> 11 & 31) == 16))
            w = 1;
    if (!w || !(a = guest_hostfn(gc_age))) {
        TR(1, "[gc] the collector's code is not the one known\n");
        return;
    }
    g_gcage = ld32(r);
    st32(r, ld32(a));
    jit_invalidate(r, 4);
    TR(1, "[gc] ages at %08x\n", r);
}

static const hook_def_t g_fixes[] = {
    {"AMIKit", "-[AMIWarningListController setWarningDictArray:]", 0, fixret_amiwarn, want_amiwarn},
    {"CoreGraphics", "_CGContextResetCTM", 0, retina_reset_ctm_ret, retina_on},
    {"CoreUI", "_CUIDraw", retina_fix_cuidraw, 0, retina_cui_on},
    {"Metadata", "_MDQueryExecute", md_fix_execute, 0, md_on},
    {"libSystem.B.dylib", "_exit", exit_fix, 0, exitw_on},
    {"libauto.dylib", "_auto_zone_create", 0, gc_on, 0},
    {"CoreFoundation", "__CFBundleFindByURL", 0, gcb_found, gcb_on},
    {"CoreFoundation", "__CFBundleCreate", 0, gcb_user, gcb_on},
    {"CoreFoundation", "__CFBundleGetExistingBundleWithBundleURL", 0, gcb_user, gcb_on},
    {"CoreFoundation", "__CFBundleEnsureBundleExistsForImagePath", 0, gcb_user, gcb_on},
    {"CoreFoundation", "___CFBundleDeallocate", gcb_dealloc, 0, gcb_on},
    {"libauto.dylib", "_auto_zone_register_thread", gc_zonearg, 0, guest_leopard},
    {"libauto.dylib", "_auto_zone_unregister_thread", gc_zonearg, 0, guest_leopard},
    {"libSystem.B.dylib", "__pthread_start", gc_pthread_start, 0, guest_leopard},
    {"libSystem.B.dylib", "__pthread_wqthread", gc_wqthread, 0, guest_leopard},
    {"libSystem.B.dylib", "__pthread_tsd_cleanup", 0, gc_cleaned, guest_leopard},
    {"libSystem.B.dylib", "_launch_msg", mach_fix_launch_msg, 0, lmsg_on},
    {"QD", "_QDRegisterNamedPixMapCursor", qd_fix_registercursor, 0, qdcursor_on},
    {"QD", "_QDSetNamedPixMapCursor", qd_fix_setcursor, 0, qdcursor_on},
    {"LaunchServices", "_LSOpenCFURLRef", svc_open_url_fix, svc_open_url_ret, svc_open_on},
    {"LaunchServices", "_LSOpenFSRef", svc_open_url_fix, svc_open_fsref_ret, svc_open_on},
    {"CarbonCore", "_IntlFCOpenComponentData", svc_intlfc_fix, 0, svc_intlfc_on},
    {"CarbonCore", "_FSPathMakeRef", svc_fsref_fix, svc_fsref_ret, svc_fsref_retry_on},
    {"CarbonCore", "__Z10FSMakePathsmPKcmPc", svc_fsmakepath_fix, svc_fsmakepath_ret, svc_fsmakepath_on},
    {"CarbonCore", "_FSPathMakeRefWithOptions", svc_fsrefopt_fix, svc_fsref_ret, svc_fsref_retry_on},
    {"LaunchServices", "_LSGetApplicationForInfo", svc_lsappinfo_fix, svc_lsappfor_ret, svc_lsappfor_on},
    {"LaunchServices", "_LSGetApplicationForURL", svc_lsappurl_fix, svc_lsappfor_ret, svc_lsappfor_on},
    {"LaunchServices", "_LSGetApplicationForItem", svc_lsappitem_fix, svc_lsappfor_ret, svc_lsappfor_on},
    {"LaunchServices", "_LSFindApplicationForInfo", svc_lsfind_fix, svc_lsfind_ret, svc_lsfind_on},
    {"LaunchServices", "_LSOpenApplication", ls_fix_openapplication, 0, ls_openapp_on},
    {"ImageIO", "_CGImageSourceCreateWithURL", svc_imgx_fix0, svc_imgx_url_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceCreateWithData", svc_imgx_fix1, svc_imgx_data_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceCreateWithDataProvider", svc_imgx_fix2, svc_imgx_prov_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceCopyTypeIdentifiers", 0, svc_imgx_types_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceGetTypeWithData", svc_imgx_fix3, svc_imgx_tdata_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceGetTypeWithDataProvider", svc_imgx_fix4, svc_imgx_tprov_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceGetTypeWithURL", svc_imgx_fix5, svc_imgx_turl_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceGetTypeWithExtension", svc_imgx_fix6, svc_imgx_text_ret, svc_imgx_on},
    {"ImageIO", "_CGImageSourceCopyTypeExtensions", 0, svc_imgx_exts_ret, svc_imgx_on},
    {"QuickTime", "_GetGraphicsImporterForFile", svc_qtgi_fix, svc_qtgi_ret, svc_imgx_on},
    {"AudioToolbox", "_AudioFileOpenURL", svc_audx_fix0, svc_audx_ret0, svc_audx_on},
    {"AudioToolbox", "_AudioFileOpen", svc_audx_fix1, svc_audx_ret1, svc_audx_on},
    {"AudioToolbox", "_ExtAudioFileOpenURL", svc_audx_fix2, svc_audx_ret2, svc_audx_on},
    {"AudioToolbox", "_ExtAudioFileOpen", svc_audx_fix3, svc_audx_ret3, svc_audx_on},
    {"QuickTime", "_GetGraphicsImporterForFileWithFlags", svc_qtgi_fix, svc_qtgi_flags_ret, svc_imgx_on},
    {"QuickTime", "_GetGraphicsImporterForDataRef", svc_qtdr_fix, svc_qtdr_ret, svc_imgx_on},
    {"QuickTime", "_GetGraphicsImporterForDataRefWithFlags", svc_qtdr_fix, svc_qtdr_flags_ret, svc_imgx_on},
    {"HIToolbox", "_RegisterEventHotKey", cgs_hk_register_fix, cgs_hk_register_ret, cgs_hotkeys_on},
    {"HIToolbox", "_UnregisterEventHotKey", cgs_hk_unregister_fix, 0, cgs_hotkeys_on},
    {"CoreGraphics", "_CGWindowListCopyWindowInfo", svc_cgwl_info, 0, svc_cgwl_on},
    {"QuickTime", "_QTGetMoviePropertyInfo", svc_qtdrm_propinfo, 0, svc_qtdrm_on},
    {"QuickTime", "_QTGetMovieProperty", svc_qtdrm_prop, 0, svc_qtdrm_on},
    {"HIServices", "_CoreDockMinimizeItemWithTitle", svc_cd_min_title, 0, svc_coredock_on},
    {"HIServices", "_CoreDockMinimizeItemWithTitleAsync", svc_cd_min_title_async, 0, svc_coredock_on},
    {"HIServices", "_CoreDockRestoreItem", svc_cd_restore, 0, svc_coredock_on},
    {"HIServices", "_CoreDockRestoreItemAsync", svc_cd_restore_async, 0, svc_coredock_on},
    {"HIServices", "_CoreDockRestoreItemWithOrder", svc_cd_restore_order, 0, svc_coredock_on},
    {"HIServices", "_CoreDockRestoreItemWithOrderAsync", svc_cd_restore_order_async, 0, svc_coredock_on},
    {"HIServices", "__HideOtherApplications", svc_hide_others, 0, svc_coredock_on},
    {"HIServices", "__ShowAllApplications", svc_show_all, 0, svc_coredock_on},
    {"CoreGraphics", "_CGWindowListCreate", svc_cgwl_create, 0, svc_cgwl_on},
    {"CoreGraphics", "_CGWindowListCreateDescriptionFromArray", svc_cgwl_desc, 0, svc_cgwl_on},
    {"CoreGraphics", "_CGWindowListCreateImage", svc_cgwl_image, 0, svc_cgwl_on},
    {"CoreGraphics", "_CGWindowListCreateImageFromArray", svc_cgwl_imagearr, 0, svc_cgwl_on},
    {"Help", "_AHRegisterHelpBook", svc_ahreg_fsref_fix, 0, svc_ahreg_on},
    {"Help", "_AHRegisterHelpBookWithURL", svc_ahreg_url_fix, 0, svc_ahreg_on},
    {"Help", "_AHGotoPage", svc_ahgo_fix, 0, svc_ahreg_on},
    {"Help", "_AHGotoMainTOC", svc_ahgo_fix, 0, svc_ahreg_on},
    {"Help", "_AHSearch", svc_ahgo_fix, 0, svc_ahreg_on},
    {"Help", "_AHLookupAnchor", svc_ahgo_fix, 0, svc_ahreg_on},
    {"Help", "_AHGotoApplicationHelp", svc_ahgo_fix, 0, svc_ahreg_on},
    {"Metadata", "_MDItemCreate", svc_md_itemcreate, 0, svc_md_on},
    {"Metadata", "_MDItemCreateWithURL", svc_md_itemcreateurl, 0, svc_md_on},
    {"Metadata", "_MDItemCopyAttribute", svc_md_copyattr, 0, svc_md_on},
    {"Metadata", "_MDItemCopyAttributes", svc_md_copyattrs, 0, svc_md_on},
    {"Metadata", "_MDItemCopyAttributeNames", svc_md_copynames, 0, svc_md_on},
    {"HIServices", "__AXUIElementRegisterServerWithRunLoop", ax_reg_fix, 0, ax_on},
    {"HIServices", "__AXUIElementPostNotificationWithInfo", ax_post_fix, 0, ax_on},
    /* (the guest as a client of this Mac's applications: ax.c) */
    {"HIServices", "_AXUIElementCopyAttributeNames", axc_names_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyAttributeValue", axc_value_fix, 0, axc_want},
    {"HIServices", "_AXUIElementGetAttributeValueCount", axc_count_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyAttributeValues", axc_values_fix, 0, axc_want},
    {"HIServices", "_AXUIElementIsAttributeSettable", axc_settable_fix, 0, axc_want},
    {"HIServices", "_AXUIElementSetAttributeValue", axc_set_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyParameterizedAttributeNames", axc_pnames_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyParameterizedAttributeValue", axc_pvalue_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyActionNames", axc_actnames_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyActionDescription", axc_actdesc_fix, 0, axc_want},
    {"HIServices", "_AXUIElementPerformAction", axc_perform_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyElementAtPosition", axc_atpos_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCopyMultipleAttributeValues", axc_multi_fix, 0, axc_want},
    {"HIServices", "_AXUIElementPostKeyboardEvent", axc_postkey_fix, 0, axc_want},
    {"HIServices", "_AXUIElementGetPid", axc_getpid_fix, 0, axc_want},
    {"HIServices", "_AXUIElementSetMessagingTimeout", axc_timeout_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCreateApplication", axc_createapp_fix, 0, axc_want},
    {"HIServices", "_AXUIElementCreateSystemWide", axc_createsys_fix, 0, axc_want},
    {"HIServices", "_AXAPIEnabled", axc_enabled_fix, 0, axc_want},
    {"HIServices", "_AXIsProcessTrusted", axc_enabled_fix, 0, axc_want},
    {"HIServices", "_AXObserverCreate", axc_obscreate_fix, 0, axc_want},
    {"HIServices", "_AXObserverGetRunLoopSource", axc_obssrc_fix, 0, axc_want},
    {"HIServices", "_AXObserverAddNotification", axc_obsadd_fix, 0, axc_want},
    {"HIServices", "_AXObserverRemoveNotification", axc_obsrem_fix, 0, axc_want},
    /* (messages to NSUndoManager's undo-group ending through a class reference read before iWork posed its own undo
       manager as it - svc.c) */
    {"Foundation", "+[NSUndoManager(NSPrivate) _endTopLevelGroupings]", svc_posefix, 0, svc_posefix_on},
    {"Foundation", "+[NSUndoManager(NSPrivate) _setEndsTopLevelGroupingsAfterRunLoopIterations:]", svc_posefix, 0,
        svc_posefix_on},
    /* (Image Capture with no camera or scanner: an empty device list, as 10.6 answered it - svc.c) */
    {"ImageCapture", "_ICAGetDeviceList", svc_ica_devlist, 0, svc_ica_on},
    {"ImageCapture", "_ICACopyObjectPropertyDictionary", svc_ica_copydict, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetChildCount", svc_ica_childcount, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetNthChild", svc_ica_nthchild, 0, svc_ica_on},
    {"ImageCapture", "_ICARegisterEventNotification", svc_ica_register, 0, svc_ica_on},
    {"ImageCapture", "_ICARegisterForEventNotification", svc_ica_registerfor, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetPropertyByType", svc_ica_propbytype, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetObjectInfo", svc_ica_objinfo, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetParentOfObject", svc_ica_parent, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetRootOfObject", svc_ica_root, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetObjectRefCon", svc_ica_getrefcon, 0, svc_ica_on},
    {"ImageCapture", "_ICASetObjectRefCon", svc_ica_setrefcon, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetPropertyCount", svc_ica_propcount, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetNthProperty", svc_ica_nthprop, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetPropertyInfo", svc_ica_propinfo, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetPropertyData", svc_ica_propdata, 0, svc_ica_on},
    {"ImageCapture", "_ICAGetParentOfProperty", svc_ica_propparent, 0, svc_ica_on},
    {"ImageCapture", "_ICACopyObjectThumbnail", svc_ica_thumb, 0, svc_ica_on},
    {"ImageCapture", "_ICACopyObjectData", svc_ica_data, 0, svc_ica_on},
    {"ImageCapture", "_ICADownloadFile", svc_ica_download, 0, svc_ica_on},
    {"ImageCapture", "_ICAObjectSendMessage", svc_ica_message, 0, svc_ica_on},
    {"ImageCapture", "_ICAOpenSession", svc_ica_open, 0, svc_ica_on},
    {"ImageCapture", "_ICACloseSession", svc_ica_close, 0, svc_ica_on},
    {"DirectoryService", "_dsOpenDirService", ds_open, 0, ds_on},
    {"DirectoryService", "_dsCloseDirService", ds_close, 0, ds_on},
    {"DirectoryService", "_dsVerifyDirRefNum", ds_verify, 0, ds_on},
    {"DirectoryService", "_dsGetDirNodeCount", ds_nodecount, 0, ds_on},
    {"DirectoryService", "_dsFindDirNodes", ds_findnodes, 0, ds_on},
    {"DirectoryService", "_dsGetDirNodeName", ds_nodename, 0, ds_on},
    {"DirectoryService", "_dsOpenDirNode", ds_opennode, 0, ds_on},
    {"DirectoryService", "_dsCloseDirNode", ds_closenode, 0, ds_on},
    {"DirectoryService", "_dsGetRecordList", ds_recordlist, 0, ds_on},
    {"DirectoryService", "_dsReleaseContinueData", ds_releasectx, 0, ds_on},
    {"DirectoryService", "_dsGetRecordEntry", ds_recentry, 0, ds_on},
    {"DirectoryService", "_dsGetAttributeEntry", ds_attrentry, 0, ds_on},
    {"DirectoryService", "_dsGetAttributeValue", ds_attrvalue, 0, ds_on},
    {"DirectoryService", "_dsCloseAttributeList", ds_closelist, 0, ds_on},
    {"DirectoryService", "_dsCloseAttributeValueList", ds_closelist, 0, ds_on},
    {"DirectoryService", "_dsDoDirNodeAuth", ds_auth, 0, ds_on},
    {"DirectoryService", "_dsDoDirNodeAuthOnRecordType", ds_auth, 0, ds_on},
    {"DirectoryService", "_dsAddAttribute", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsAddAttributeValue", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsAddChildPIDToReference", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsCloseRecord", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsCreateRecord", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsCreateRecordAndOpen", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsDeleteRecord", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsDoAttributeValueSearch", ds_valsearch, 0, ds_on},
    {"DirectoryService", "_dsDoAttributeValueSearchWithData", ds_valsearchd, 0, ds_on},
    {"DirectoryService", "_dsDoMultipleAttributeValueSearch", ds_mvalsearch, 0, ds_on},
    {"DirectoryService", "_dsDoMultipleAttributeValueSearchWithData", ds_mvalsearchd, 0, ds_on},
    {"DirectoryService", "_dsDoPlugInCustomCall", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsFlushRecord", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetDirNodeInfo", ds_nodeinfo, 0, ds_on},
    {"DirectoryService", "_dsGetDirNodeList", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetRecordAttributeInfo", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetRecordAttributeValueByID", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetRecordAttributeValueByIndex", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetRecordAttributeValueByValue", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetRecordReferenceInfo", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsOpenRecord", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsRemoveAttribute", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsRemoveAttributeValue", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsSetAttributeValue", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsSetAttributeValues", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsSetRecordName", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsSetRecordType", ds_unsupported, 0, ds_on},
    {"DirectoryService", "_dsGetDirNodeChildPID", ds_unsupported, 0, ds_on},
    {"Metadata", "_MDItemSetAttribute", svc_md_setattr, 0, svc_md_on},
    {"Metadata", "_MDItemSetAttributes", svc_md_setattrs, 0, svc_md_on},
    {"Metadata", "_MDItemSetLocalizedAttribute", svc_md_setlocattr, 0, svc_md_on},
    {"Metadata", "_MDItemRemoveAttribute", svc_md_rmattr, 0, svc_md_on},
    {"Metadata", "_MDItemRemoveAttributes", svc_md_rmattrs, 0, svc_md_on},
    {"Metadata", "_MDQueryCreate", svc_md_querycreate, 0, svc_md_on},
    {"Metadata", "_MDQuerySetSearchScope", svc_md_setscope, 0, svc_md_on},
    {"Metadata", "_MDQuerySetCreateResultFunction", svc_md_setcreateresult, 0, svc_md_on},
    {"Metadata", "_MDQueryExecute", svc_md_execute, 0, svc_md_on},
    {"Metadata", "_MDQueryGetResultCount", svc_md_count, 0, svc_md_on},
    {"Metadata", "_MDQueryGetResultAtIndex", svc_md_resultat, 0, svc_md_on},
    {"Metadata", "_MDQueryGetAttributeValueOfResultAtIndex", svc_md_valueat, 0, svc_md_on},
    {"Metadata", "_MDQueryGetIndexOfResult", svc_md_indexof, 0, svc_md_on},
    {"Metadata", "_MDQueryIsGatheringComplete", svc_md_true, 0, svc_md_on},
    {"Metadata", "_MDQueryStop", svc_md_stop, 0, svc_md_on},
    {"Metadata", "_MDQuerySetMatchesSupportFiles", svc_md_supportfiles, 0, svc_md_on},
    {"Metadata", "_MDQuerySetMaxCount", svc_md_maxcount, 0, svc_md_on},
    {"Metadata", "_MDQuerySetDispatchQueue", svc_md_setqueue, 0, svc_md_on},
    {"Metadata", "_MDQuerySetSortComparatorBlock", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryIsStopped", svc_md_isstopped, 0, svc_md_on},
    {"Metadata", "_MDQueryCopySortingAttributes", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryCopyValueListAttributes", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryCopyValuesOfAttribute", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryCreateSubset", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryGetCountOfResultsWithAttributeValue", svc_md_zero, 0, svc_md_on},
    {"Metadata", "_MDQueryGetBatchingParameters", svc_md_getbatching, 0, svc_md_on},
    {"Metadata", "__MDQuerySetMatchesOnlyFinderFiles", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQueryProcessUpdates", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQueryClearIgnoreUpdateList", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQuerySetGroupComparator", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQuerySetMaxCountPerGroup", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQueryGetGroupCount", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQueryCopyDictionary", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDQueryCopyParams", svc_md_zero, 0, svc_md_on},
    {"Metadata", "__MDItemCreateFSRef", svc_md_itemfsref, 0, svc_md_on},
    {"DesktopServicesPriv", "__ZN7TFSInfo10MountiDiskER11TCountedPtrIS_E", svc_idisk_mount, 0, svc_idisk_on},
    {"DesktopServicesPriv", "__ZNK5TNode7IsiDiskEv", svc_idisk_isidisk, 0, svc_idisk_on},
    {"LaunchServices", "__LSCopyDisplayNameForRefInfo", svc_lsdn_fix, svc_lsdn_ret, svc_idisk_on},
    {"OSServices", "__NetAuthOpenSessionSync", svc_na_open, 0, svc_netauth_on},
    {"OSServices", "__NetAuthEnumerateSharesSync", svc_na_enum, 0, svc_netauth_on},
    {"OSServices", "__NetAuthMountSync", svc_na_mount, 0, svc_netauth_on},
    {"OSServices", "__NetAuthCloseSessionSync", svc_na_close, 0, svc_netauth_on},
    {"OSServices", "__NetAuthConnectToServerSync", svc_na_connect, 0, svc_netauth_on},
    {"Metadata", "__MDItemCopyCFURL", svc_md_itemurl, 0, svc_md_on},
    {"Metadata", "_MDQueryDisableUpdates", svc_md_noop, 0, svc_md_on},
    {"Metadata", "_MDQueryEnableUpdates", svc_md_enable, 0, svc_md_on},
    {"Metadata", "_MDQuerySetSortComparator", svc_md_noop, 0, svc_md_on},
    {"Metadata", "_MDQuerySetBatchingParameters", svc_md_noop, 0, svc_md_on},
    {"Metadata", "_MDQuerySetCreateValueFunction", svc_md_noop, 0, svc_md_on},
    {"Metadata", "_MDQueryCopyQueryString", svc_md_copyqstr, 0, svc_md_on},
    {"LaunchServices", "_LSCopyApplicationURLsForURL", svc_lsh_fix, svc_lsh_ret_LSCopyApplicationURLsForURL,
        svc_lsfind_on},
    {"LaunchServices", "_LSSetDefaultHandlerForURLScheme", svc_lsh_set_url_fix, 0, svc_lsfind_on},
    {"LaunchServices", "_LSCopyDefaultHandlerForURLScheme", svc_lsh_fix, svc_lsh_ret_LSCopyDefaultHandlerForURLScheme,
        svc_lsfind_on},
    {"LaunchServices", "_LSCopyAllHandlersForURLScheme", svc_lsh_fix, svc_lsh_ret_LSCopyAllHandlersForURLScheme,
        svc_lsfind_on},
    {"LaunchServices", "_LSCopyDefaultRoleHandlerForContentType", svc_lsh_fix,
        svc_lsh_ret_LSCopyDefaultRoleHandlerForContentType, svc_lsfind_on},
    {"LaunchServices", "_LSCopyAllRoleHandlersForContentType", svc_lsh_fix,
        svc_lsh_ret_LSCopyAllRoleHandlersForContentType, svc_lsfind_on},
    {"LaunchServices", "_LSCopyApplicationForMIMEType", svc_lsh_fix, svc_lsh_ret_LSCopyApplicationForMIMEType,
        svc_lsfind_on},
    {"LaunchServices", "_LSOpenFromURLSpec", svc_open_urlspec_fix, svc_open_urlspec_ret, svc_open_on},
    {"LaunchServices", "_LSSharedFileListCreate", svc_sfl_create_fix, svc_sfl_create_ret, svc_recents_on},
    {"IOKit", "_IOPMAssertionCreate", svc_pm_create_fix, 0, svc_pmassert_on},
    {"OSServices", "_UpdateSystemActivity", svc_useract_fix, 0, svc_useract_on},
    {"IOKit", "_IOPMAssertionCreateWithName", svc_pm_createname_fix, 0, svc_pmassert_on},
    {"IOKit", "_IOPMAssertionRelease", svc_pm_release_fix, 0, svc_pmassert_on},
    {"IOKit", "_IODisplayCreateInfoDictionary", svc_dispinfo_fix, 0, svc_dispinfo_on},
    {"LaunchServices", "_LSSharedFileListInsertItemURL", svc_sfl_insert_fix, svc_sfl_insert_ret, svc_recents_on},
    {"LaunchServices", "_LSSharedFileListRemoveAllItems", svc_sfl_removeall_fix, 0, svc_recents_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyConsoleInformation", svc_sc_CONSOLEINFO, 0, svc_sc_on},
    {"LaunchServices", "_GetIconRefFromFileInfo", svc_icon_fileinfo, svc_icon_ret, svc_icon_on},
    {"LaunchServices", "_GetIconRef", svc_icon_geticonref, 0, svc_icon_on},
    {"LaunchServices", "_LSSharedFileListItemCopyIconRef", svc_sfl_icon, svc_sfl_icon_ret, svc_volicon_on},
    {"IOKit", "_KextManagerCreateURLForBundleIdentifier", svc_kexturl, 0, svc_kexturl_on},
    {"QuickLook", "_QLThumbnailImageCreate", svc_ql_thumb, 0, svc_ql_on},
    {"QuickLook", "_QLThumbnailCreate", svc_qlt_create, svc_qlt_create_ret, svc_ql_on},
    {"QuickLook", "_QLThumbnailCopyImage", svc_qlt_copy, 0, svc_ql_on},
    {"QuickLook", "__QLThumbnailGetContentRect", svc_qlt_rect, 0, svc_ql_on},
    {"CoreGraphics", "_CGSessionCopyCurrentDictionary", cgs_fix_sessiondict, 0, cgs_sessiondict_on},
    {"CoreGraphics", "_CGContextCopyWindowContentsToRect", cgs_fix_wincopy, 0, cgs_wincopy_on},
    {"Help", "_AHGotoApplicationHelp", svc_help_clear, svc_help_ret, svc_help_on},
    {"Help", "_AHGotoMainTOC", svc_help_clear, svc_help_ret, svc_help_on},
    {"Help", "_AHGotoPage", svc_help_gotopage, svc_help_ret, svc_help_on},
    {"Help", "_AHLookupAnchor", svc_help_lookup, svc_help_ret, svc_help_on},
    {"IOKit", "_IOHIDManagerCreate", svc_hid_mgr_create, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerSetDeviceMatching", svc_hid_mgr_match, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerSetDeviceMatchingMultiple", svc_hid_mgr_match, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerOpen", svc_hid_mgr_open, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerClose", svc_hid_mgr_close, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerCopyDevices", svc_hid_mgr_copydevices, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerRegisterDeviceMatchingCallback", svc_hid_mgr_regmatch, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerScheduleWithRunLoop", svc_hid_mgr_sched, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerRegisterDeviceRemovalCallback", svc_hid_regremoval, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerRegisterInputValueCallback", svc_hid_regvalue, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerRegisterInputReportCallback", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerSetInputValueMatching", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerSetInputValueMatchingMultiple", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDManagerGetProperty", svc_hid_getprop, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceGetProperty", svc_hid_getprop, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetProperty", svc_hid_getprop, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceConformsTo", svc_hid_dev_conforms, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceOpen", svc_hid_dev_open, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceClose", svc_hid_dev_close, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceCopyMatchingElements", svc_hid_dev_elements, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceGetValue", svc_hid_dev_getvalue, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceSetValue", svc_hid_dev_setvalue, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceGetService", svc_hid_dev_service, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceScheduleWithRunLoop", svc_hid_dev_sched, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceRegisterInputValueCallback", svc_hid_regvalue, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceRegisterRemovalCallback", svc_hid_regremoval, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceRegisterInputReportCallback", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceSetInputValueMatching", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDDeviceSetInputValueMatchingMultiple", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetDevice", svc_hid_el_device, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetParent", svc_hid_el_parent, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetChildren", svc_hid_el_children, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetName", svc_hid_el_name, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetType", svc_hid_el_type, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetUsage", svc_hid_el_usage, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetUsagePage", svc_hid_el_usagepage, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetCookie", svc_hid_el_cookie, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetLogicalMin", svc_hid_el_lmin, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetLogicalMax", svc_hid_el_lmax, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetPhysicalMin", svc_hid_el_pmin, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetPhysicalMax", svc_hid_el_pmax, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetReportID", svc_hid_el_reportid, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetReportSize", svc_hid_el_reportsize, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetReportCount", svc_hid_el_reportcount, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetUnit", svc_hid_el_unit, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetUnitExponent", svc_hid_el_unitexp, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetCollectionType", svc_hid_el_collection, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementIsArray", svc_hid_el_isarray, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementIsRelative", svc_hid_el_isrelative, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementIsVirtual", svc_hid_el_isvirtual, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementIsWrapping", svc_hid_el_iswrapping, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementIsNonLinear", svc_hid_el_isnonlinear, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementHasNullState", svc_hid_el_hasnull, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementHasPreferredState", svc_hid_el_haspreferred, 0, svc_hid_on},
    {"IOKit", "_IOHIDElementGetDuplicateIndex", svc_hid_el_dupindex, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetElement", svc_hid_val_element, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetIntegerValue", svc_hid_val_int, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetTimeStamp", svc_hid_val_ts, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetLength", svc_hid_val_len, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetBytePtr", svc_hid_val_bytes, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueGetScaledValue", svc_hid_val_scaled, 0, svc_hid_on},
    {"IOKit", "_IOHIDValueCreateWithIntegerValue", svc_hid_val_createint, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueCreate", svc_hid_q_create, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueAddElement", svc_hid_q_add, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueRemoveElement", svc_hid_q_remove, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueContainsElement", svc_hid_q_contains, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueStart", svc_hid_q_start, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueStop", svc_hid_q_stop, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueGetDepth", svc_hid_q_depth, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueGetDevice", svc_hid_q_device, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueCopyNextValueWithTimeout", svc_hid_q_next, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueCopyNextValue", svc_hid_q_next0, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueScheduleWithRunLoop", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueUnscheduleFromRunLoop", svc_hid_accept, 0, svc_hid_on},
    {"IOKit", "_IOHIDQueueRegisterValueAvailableCallback", svc_hid_accept, 0, svc_hid_on},
    {"CarbonCore", "_PBHGetVInfoSync", bridge_volindex_fix, bridge_volindex_ret, bridge_volindex_on},
    {"CarbonCore", "_PBXGetVolInfoSync", bridge_volindex_fix, bridge_volindex_ret, bridge_volindex_on},
    {"IOSurface", "_IOSurfaceCreate", iosurf_create, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceLookup", iosurf_lookup, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetID", iosurf_get_id, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetWidth", iosurf_get_width, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetHeight", iosurf_get_height, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetBytesPerRow", iosurf_get_bpr, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetBytesPerElement", iosurf_get_bpe, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetAllocSize", iosurf_get_alloc_size, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetPixelFormat", iosurf_get_pixfmt, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetBaseAddress", iosurf_get_base, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetSeed", iosurf_get_seed, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceLock", iosurf_lock, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceUnlock", iosurf_unlock, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceIncrementUseCount", iosurf_inc_use, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceDecrementUseCount", iosurf_dec_use, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceIsInUse", iosurf_is_in_use, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetPropertyMaximum", iosurf_prop_max, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetPropertyAlignment", iosurf_prop_align, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceAlignProperty", iosurf_align_prop, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceCopyValue", iosurf_copy_val, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceSetValue", iosurf_set_val, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceRemoveValue", iosurf_rem_val, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceGetPlaneCount", iosurf_plane_count, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceCreateMachPort", iosurf_ok_zero, 0, iosurf_enabled},
    {"IOSurface", "_IOSurfaceLookupFromMachPort", iosurf_ok_zero, 0, iosurf_enabled},
    {"QD", "_DMNewDisplayModeList", svc_dm_newlist, 0, svc_dm_on},
    {"QD", "_DMGetIndexedDisplayModeFromList", svc_dm_getindexed, 0, svc_dm_on},
    {"QD", "_DMDisposeList", svc_dm_dispose, 0, svc_dm_on},
    {"QD", "_DMGetDisplayIDByGDevice", svc_dm_idbygd, svc_dm_idbygd_ret, svc_dmid_on},
    {"QD", "_DMGetGDeviceByDisplayID", svc_dm_untag, 0, svc_dmid_on},
    {"QD", "_DMGetDisplayComponent", svc_dm_untag, 0, svc_dmid_on},
    {"IOKit", "_IOServiceGetMatchingServices", svc_iok_services, 0, svc_iok_on},
    {"IOKit", "_IOCreatePlugInInterfaceForService", hidold_fix_createplugin, 0, hidold_on},
    {"IOKit", "_IODestroyPlugInInterface", hidold_fix_destroyplugin, 0, hidold_on},
    {"IOKit", "_IOServiceGetMatchingService", svc_vkext_SERVICE, 0, svc_iok_on},
    {"IOKit", "_IOServiceOpen", svc_vkext_OPEN, 0, svc_vkext_on},
    {"IOKit", "_IOServiceClose", svc_vkext_CLOSE, 0, svc_vkext_on},
    {"IOKit", "_IOConnectCallStructMethod", svc_vkext_CALLSTRUCT, 0, svc_vkext_on},
    {"IOKit", "_IORegistryEntryCreateIterator", svc_iok_regiter, 0, svc_iok_on},
    {"IOKit", "_IOObjectConformsTo", svc_iok_conforms, 0, svc_iok_on},
    {"IOKit", "_IOObjectGetClass", svc_iok_getclass, 0, svc_iok_on},
    {"IOKit", "_IOBSDNameMatching", svc_iok_bsdname, 0, svc_iok_on},
    {"IOKit", "_IORegistryEntryCreateCFProperties", svc_iok_props, 0, svc_iok_on},
    {"IOKit", "_IORegistryEntryCreateCFProperty", svc_iok_prop, 0, svc_iok_on},
    {"IOKit", "_IOServiceAddMatchingNotification", svc_iok_addnotif, 0, svc_iok_on},
    {"HIToolbox", "_LaunchAppleCharacterPalette", svc_charpal_fix, 0, svc_charpal_on},
    {"HIToolbox", "-[IMKClient _launch:fromBundle:throughPort:]", svc_imk_fix, 0, svc_charpal_on},
    {"IOKit", "_IOPSCopyPowerSourcesInfo", svc_ps_info, 0, svc_ps_on},
    {"IOKit", "_IOPSCopyPowerSourcesList", svc_ps_list, 0, svc_ps_on},
    {"IOKit", "_IOPSGetPowerSourceDescription", svc_ps_descr, 0, svc_ps_on},
    {"IOKit", "_IOPSGetProvidingPowerSourceType", svc_ps_providing, 0, svc_ps_on},
    {"IOKit", "_IOPSGetBatteryWarningLevel", svc_ps_warning, 0, svc_ps_on},
    {"IOKit", "_IOPSCopyExternalPowerAdapterDetails", svc_ps_adapter, 0, svc_ps_on},
    {"IOKit", "_IOPSNotificationCreateRunLoopSource", svc_ps_notify, 0, svc_ps_on},
    {"IOKit", "_IOPSCopyInternalBatteriesArray", svc_ps_null, 0, svc_ps_on},
    {"IOKit", "_IOPSCopyUPSArray", svc_ps_null, 0, svc_ps_on},
    {"IOKit", "_IOPSGetActiveBattery", svc_ps_null, 0, svc_ps_on},
    {"IOKit", "_IOPSGetActiveUPS", svc_ps_null, 0, svc_ps_on},
    {"IOKit", "_IOPSPowerSourceSupported", svc_ps_null, 0, svc_ps_on},
    {"libcups.2.dylib", "_cupsPrintFiles2", svc_prt_files, svc_prt_files_ret, svc_prt_on},
    {"HIServices", "_CoreDragInstallTrackingHandlerOnConnection", dnd_fix_track, dnd_ret_install, dnd_guest_on},
    {"HIServices", "_CoreDragInstallReceiveHandlerOnConnection", dnd_fix_recv, dnd_ret_install, dnd_guest_on},
    {"HIServices", "_CoreDragRemoveTrackingHandlerOnConnection", dnd_fix_remove, 0, dnd_guest_on},
    {"HIServices", "_CoreDragRemoveReceiveHandlerOnConnection", dnd_fix_remove, 0, dnd_guest_on},
    {"HIServices", "_CoreDragGetMouseLocation", dnd_fix_mouse, 0, dnd_guest_on},
    {"HIServices", "_CoreDragGetAttributes", dnd_fix_attrs, 0, dnd_guest_on},
    {"HIServices", "_CoreDragStartDragging", dnd_fix_startdragging, 0, dnd_local_on},
    {"Security", "_AuthorizationCreate", svc_auth_create, 0, svc_auth_on},
    {"Security", "_AuthorizationFree", svc_auth_free, 0, svc_auth_on},
    {"Security", "_AuthorizationCopyRights", svc_auth_copyrights, 0, svc_auth_on},
    {"Security", "_AuthorizationCopyInfo", svc_auth_copyinfo, 0, svc_auth_on},
    {"Security", "_AuthorizationFreeItemSet", svc_auth_freeset, 0, svc_auth_on},
    {"Security", "_AuthorizationMakeExternalForm", svc_auth_mkext, 0, svc_auth_on},
    {"Security", "_AuthorizationCreateFromExternalForm", svc_auth_fromext, 0, svc_auth_on},
    {"Security", "_AuthorizationExecuteWithPrivileges", svc_auth_exec, 0, svc_auth_on},
    {"CarbonCore", "_FileIDTreeServerInitCallbacks", 0, svc_mntnotify_ret, svc_mntnotify_on},
    {"CarbonCore", "_FSNodeServer_MountsChangedCallback", 0, svc_mntchg_ret, svc_mntnotify_on},
    {"CarbonCore", "_FileIDTree_FindVolumeRecordFromDeviceID", svc_volunmount_dev_fix, 0, svc_mntnotify_on},
    {"CarbonCore", "_SCSessionUniverseByUIDAcquire", svc_rootuniv_fix, 0, svc_mntnotify_on},
    {"DiskArbitration", "_DASessionCreate", svc_da_session, 0, svc_da_on},
    {"DiskArbitration", "_DAApprovalSessionCreate", svc_da_session, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCreateFromBSDName", svc_da_disk, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCopyDescription", svc_da_desc, 0, svc_da_on},
    {"DiskArbitration", "_DADiskGetBSDName", svc_da_bsdname, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCopyWholeDisk", svc_da_whole, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCreateFromIOMedia", svc_da_iomedia, 0, svc_da_on},
    {"DiskArbitration", "__DADiskCreateFromVolumePath", svc_da_volpath, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCreateFromVolumePath", svc_da_volpath, 0, svc_da_on},
    {"DiskArbitration", "_DASessionScheduleWithRunLoop", svc_da_sched, 0, svc_da_on},
    {"DiskArbitration", "_DASessionUnscheduleFromRunLoop", svc_da_unsched, 0, svc_da_on},
    {"DiskArbitration", "_DAApprovalSessionScheduleWithRunLoop", svc_da_asched, 0, svc_da_on},
    {"DiskArbitration", "_DAApprovalSessionUnscheduleFromRunLoop", svc_da_tramp, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskAppearedCallback", svc_da_regapp, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskDisappearedCallback", svc_da_regdis, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskDescriptionChangedCallback", svc_da_regchg, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskMountApprovalCallback", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskUnmountApprovalCallback", svc_da_regunappr, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskEjectApprovalCallback", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DAUnregisterCallback", svc_da_unreg, 0, svc_da_on},
    {"DiskArbitration", "_DAUnregisterApprovalCallback", svc_da_unregappr, 0, svc_da_on},
    {"DiskArbitration", "_DASessionSetDispatchQueue", svc_da_setq, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterIdleCallback", svc_da_regidle, 0, svc_da_on},
    {"DiskArbitration", "_DARegisterDiskPeekCallback", svc_da_peek, 0, svc_da_on},
    {"DiskArbitration", "_DADiskClaim", svc_da_claim, 0, svc_da_on},
    {"DiskArbitration", "_DADiskIsClaimed", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DADiskGetOptions", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DADiskCopyIOMedia", svc_da_copymedia, 0, svc_da_on},
    {"DiskArbitration", "_DADiskUnclaim", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DADiskSetOptions", svc_da_noop, 0, svc_da_on},
    {"DiskArbitration", "_DADiskMount", svc_da_mount, 0, svc_da_on},
    {"DiskArbitration", "_DADiskMountWithArguments", svc_da_mountargs, 0, svc_da_on},
    {"DiskArbitration", "_DADiskUnmount", svc_da_unmount, 0, svc_da_on},
    {"DiskArbitration", "_DADiskEject", svc_da_eject, 0, svc_da_on},
    {"DiskArbitration", "_DADiskRename", svc_da_rename, 0, svc_da_on},
    {"CoreFoundation", "_CFRunLoopRunSpecific", svc_da_runspecific, 0, svc_da_on},
    {"CoreFoundation", "_CFRunLoopRunSpecific", svc_hid_runspecific, 0, svc_hid_on},
    {"HIToolbox", "_GetDblTime", svc_fix_dbltime, 0, svc_dbl_on},
    {"IOKit", "_NXClickTime", svc_fix_nxclicktime, 0, svc_dbl_on},
    {"SystemConfiguration", "_SCDynamicStoreCreate", svc_sc_CREATE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCreateWithOptions", svc_sc_CREATEOPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyValue", svc_sc_VALUE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyMultiple", svc_sc_MULTIPLE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyKeyList", svc_sc_KEYLIST, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyComputerName", svc_sc_COMPUTER, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyLocalHostName", svc_sc_LOCALHOST, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyConsoleUser", svc_sc_CONSOLE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreSetNotificationKeys", svc_sc_NOTIFYKEYS, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCreateRunLoopSource", svc_sc_SOURCE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreAddValue", svc_sc_ADDVALUE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreAddTemporaryValue", svc_sc_ADDTEMP, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreSetValue", svc_sc_SETVALUE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreRemoveValue", svc_sc_REMOVE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyValue", svc_sc_NOTIFYVALUE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreTouchValue", svc_sc_TOUCH, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreSetMultiple", svc_sc_SETMULTI, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyNotifiedKeys", svc_sc_NOTIFIED, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyProxies", svc_sc_PROXIES, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyLocation", svc_sc_LOCATION, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreCopyDHCPInfo", svc_sc_DHCP, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreSetDispatchQueue", svc_sc_ACCEPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreAddWatchedKey", svc_sc_ACCEPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreRemoveWatchedKey", svc_sc_ACCEPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreLock", svc_sc_ACCEPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreUnlock", svc_sc_ACCEPT, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyCallback", svc_sc_REFUSE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyCancel", svc_sc_REFUSE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyFileDescriptor", svc_sc_NOTIFYFD, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyMachPort", svc_sc_REFUSE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifySignal", svc_sc_REFUSE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreNotifyWait", svc_sc_REFUSE, 0, svc_sc_on},
    {"SystemConfiguration", "_SCDynamicStoreGetTypeID", svc_sc_TYPEID, 0, svc_sc_on},
    /* SecureTransport through this Mac's (tls.c) */
    {"Security", "_SSLNewContext", svc_tls_NEW, 0, svc_tls_on},
    {"Security", "_SSLDisposeContext", svc_tls_DISPOSE, 0, svc_tls_on},
    {"Security", "_SSLSetIOFuncs", svc_tls_SETIO, 0, svc_tls_on},
    {"Security", "_SSLSetConnection", svc_tls_SETCONN, 0, svc_tls_on},
    {"Security", "_SSLGetConnection", svc_tls_GETCONN, 0, svc_tls_on},
    {"Security", "_SSLSetPeerDomainName", svc_tls_SETPEERNAME, 0, svc_tls_on},
    {"Security", "_SSLGetPeerDomainNameLength", svc_tls_GETPEERNAMELEN, 0, svc_tls_on},
    {"Security", "_SSLGetPeerDomainName", svc_tls_GETPEERNAME, 0, svc_tls_on},
    {"Security", "_SSLHandshake", svc_tls_HANDSHAKE, 0, svc_tls_on},
    {"Security", "_SSLRead", svc_tls_READ, 0, svc_tls_on},
    {"Security", "_SSLWrite", svc_tls_WRITE, 0, svc_tls_on},
    {"Security", "_SSLClose", svc_tls_CLOSE, 0, svc_tls_on},
    {"Security", "_SSLGetSessionState", svc_tls_STATE, 0, svc_tls_on},
    {"Security", "_SSLGetBufferedReadSize", svc_tls_BUFFERED, 0, svc_tls_on},
    {"Security", "_SSLSetProtocolVersionEnabled", svc_tls_SETPROTO, 0, svc_tls_on},
    {"Security", "_SSLSetProtocolVersion", svc_tls_SETPROTO, 0, svc_tls_on},
    {"Security", "_SSLGetProtocolVersionEnabled", svc_tls_GETPROTOEN, 0, svc_tls_on},
    {"Security", "_SSLGetNegotiatedProtocolVersion", svc_tls_GETNEGPROTO, 0, svc_tls_on},
    {"Security", "_SSLGetProtocolVersion", svc_tls_GETPROTO, 0, svc_tls_on},
    {"Security", "_SSLSetEnableCertVerify", svc_tls_SETVERIFY, 0, svc_tls_on},
    {"Security", "_SSLGetEnableCertVerify", svc_tls_GETVERIFY, 0, svc_tls_on},
    {"Security", "_SSLSetAllowsAnyRoot", svc_tls_ANYROOT, 0, svc_tls_on},
    {"Security", "_SSLSetAllowsExpiredCerts", svc_tls_EXPCERTS, 0, svc_tls_on},
    {"Security", "_SSLSetAllowsExpiredRoots", svc_tls_EXPROOTS, 0, svc_tls_on},
    {"Security", "_SSLSetSessionOption", svc_tls_OPTION, 0, svc_tls_on},
    {"Security", "_SSLGetSessionOption", svc_tls_BOOL2, 0, svc_tls_on},
    {"Security", "_SSLSetPeerID", svc_tls_SETPEERID, 0, svc_tls_on},
    {"Security", "_SSLGetPeerID", svc_tls_GETPEERID, 0, svc_tls_on},
    {"Security", "_SSLCopyPeerCertificates", svc_tls_PEERCERTS, 0, svc_tls_on},
    {"Security", "_SSLGetPeerCertificates", svc_tls_PEERCERTS, 0, svc_tls_on},
    {"Security", "_SSLCopyPeerTrust", svc_tls_COPYTRUST, 0, svc_tls_on},
    {"Security", "_SSLGetPeerSecTrust", svc_tls_COPYTRUST, 0, svc_tls_on},
    {"Security", "_SSLSetAllowAnonymousCiphers", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetTrustedLeafCertificates", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetCertificate", svc_tls_SETCERT, 0, svc_tls_on},
    {"Security", "_SSLSetClientSideAuthenticate", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLAddDistinguishedName", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetCertificateAuthorities", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetDiffieHellmanParams", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetECDSACurves", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetEnabledCiphers", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetEncryptionCertificate", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetRsaBlinding", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetSessionCacheTimeout", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLSetTrustedRoots", svc_tls_OK, 0, svc_tls_on},
    {"Security", "_SSLGetCertificate", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLCopyDistinguishedNames", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLCopyCertificateAuthorities", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLCopyTrustedLeafCertificates", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLCopyTrustedRoots", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetTrustedRoots", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetEncryptionCertificate", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetClientSideAuthenticate", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetClientCertificateState", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetNumberOfClientAuthTypes", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetNegotiatedClientAuthType", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetNumberOfECDSACurves", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetNegotiatedCurve", svc_tls_ZERO1, 0, svc_tls_on},
    {"Security", "_SSLGetCipherSizes", svc_tls_ZERO123, 0, svc_tls_on},
    {"Security", "_SSLGetClientAuthTypes", svc_tls_ZERO123, 0, svc_tls_on},
    {"Security", "_SSLGetECDSACurves", svc_tls_ZERO123, 0, svc_tls_on},
    {"Security", "_SSLGetDiffieHellmanParams", svc_tls_ZERO123, 0, svc_tls_on},
    {"Security", "_SSLGetResumableSessionInfo", svc_tls_ZERO123, 0, svc_tls_on},
    {"Security", "_SSLGetAllowAnonymousCiphers", svc_tls_BOOL1, 0, svc_tls_on},
    {"Security", "_SSLGetAllowsAnyRoot", svc_tls_BOOL1, 0, svc_tls_on},
    {"Security", "_SSLGetAllowsExpiredCerts", svc_tls_BOOL1, 0, svc_tls_on},
    {"Security", "_SSLGetAllowsExpiredRoots", svc_tls_BOOL1, 0, svc_tls_on},
    {"Security", "_SSLGetRsaBlinding", svc_tls_BOOL1, 0, svc_tls_on},
    {"Security", "_SSLGetNumberEnabledCiphers", svc_tls_NUMCIPH, 0, svc_tls_on},
    {"Security", "_SSLGetNumberSupportedCiphers", svc_tls_NUMCIPH, 0, svc_tls_on},
    {"Security", "_SSLGetEnabledCiphers", svc_tls_GETCIPH, 0, svc_tls_on},
    {"Security", "_SSLGetSupportedCiphers", svc_tls_GETCIPH, 0, svc_tls_on},
    {"Security", "_SSLGetNegotiatedCipher", svc_tls_NEGCIPH, 0, svc_tls_on},
    {"Security", "_SSLInternalClientRandom", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SSLInternalMasterSecret", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SSLInternalServerRandom", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SSLInternalSetMasterSecretFunction", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SSLInternalSetSessionTicket", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SSLInternal_PRF", svc_tls_UNIMPL, 0, svc_tls_on},
    {"Security", "_SecKeychainCopyDefault", svc_kc_COPYDEFAULT, 0, svc_kc_on},
    {"Security", "_SecKeychainOpen", svc_kc_OPEN, 0, svc_kc_on},
    {"Security", "_SecKeychainCreate", svc_kc_CREATE, 0, svc_kc_on},
    {"Security", "_SecKeychainDelete", svc_kc_DELETE, 0, svc_kc_on},
    {"Security", "_SecKeychainUnlock", svc_kc_UNLOCK, 0, svc_kc_on},
    {"Security", "_SecKeychainLock", svc_kc_LOCK, 0, svc_kc_on},
    {"Security", "_SecKeychainGetStatus", svc_kc_STATUS, 0, svc_kc_on},
    {"Security", "_SecKeychainGetPath", svc_kc_PATH, 0, svc_kc_on},
    {"Security", "_SecKeychainAddGenericPassword", svc_kc_ADDGEN, 0, svc_kc_on},
    {"Security", "_SecKeychainFindGenericPassword", svc_kc_FINDGEN, 0, svc_kc_on},
    {"Security", "_SecKeychainAddInternetPassword", svc_kc_ADDINET, 0, svc_kc_on},
    {"Security", "_SecKeychainFindInternetPassword", svc_kc_FINDINET, 0, svc_kc_on},
    {"Security", "_SecKeychainItemFreeContent", svc_kc_FREECONTENT, 0, svc_kc_on},
    {"Security", "_SecKeychainItemModifyAttributesAndData", svc_kc_MODIFY, 0, svc_kc_on},
    {"Security", "_SecKeychainItemDelete", svc_kc_ITEMDELETE, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCopyContent", svc_kc_COPYCONTENT, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCopyAttributesAndData", svc_kc_COPYATTRDATA, 0, svc_kc_on},
    {"Security", "_SecKeychainItemFreeAttributesAndData", svc_kc_FREEATTRDATA, 0, svc_kc_on},
    {"Security", "_SecKeychainSearchCreateFromAttributes", svc_kc_SEARCHCREATE, 0, svc_kc_on},
    {"Security", "_SecKeychainSearchCopyNext", svc_kc_SEARCHNEXT, 0, svc_kc_on},
    {"Security", "_SecKeychainSetUserInteractionAllowed", svc_kc_SETUI, 0, svc_kc_on},
    {"Security", "_SecKeychainGetUserInteractionAllowed", svc_kc_GETUI, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCopyKeychain", svc_kc_ITEMKEYCHAIN, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCreateFromContent", svc_kc_ITEMCREATE, 0, svc_kc_on},
    {"Security", "_SecKeychainCopySearchList", svc_kc_SEARCHLIST, 0, svc_kc_on},
    {"Security", "_SecKeychainAddCallback", svc_kc_ADDCALLBACK, 0, svc_kc_on},
    {"Security", "_SecKeychainRemoveCallback", svc_kc_REMOVECALLBACK, 0, svc_kc_on},
    {"Security", "_SecTrustCreateWithCertificates", svc_tr_SecTrustCreateWithCertificates, 0, svc_tr_on},
    {"Security", "_SecTrustEvaluate", svc_tr_SecTrustEvaluate, 0, svc_tr_on},
    {"Security", "_SecTrustGetResult", svc_tr_SecTrustGetResult, 0, svc_tr_on},
    {"Security", "_SecTrustSetAnchorCertificates", svc_tr_SecTrustSetAnchorCertificates, 0, svc_tr_on},
    {"Security", "_SecTrustSetAnchorCertificatesOnly", svc_tr_SecTrustSetAnchorCertificatesOnly, 0, svc_tr_on},
    {"Security", "_SecTrustSetPolicies", svc_tr_SecTrustSetPolicies, 0, svc_tr_on},
    {"Security", "_SecTrustCopyPolicies", svc_tr_SecTrustCopyPolicies, 0, svc_tr_on},
    {"Security", "_SecTrustSetVerifyDate", svc_tr_SecTrustSetVerifyDate, 0, svc_tr_on},
    {"Security", "_SecTrustSetKeychains", svc_tr_SecTrustSetKeychains, 0, svc_tr_on},
    {"Security", "_SecTrustGetCssmResultCode", svc_tr_SecTrustGetCssmResultCode, 0, svc_tr_on},
    {"Security", "_SecTrustGetCertificateCount", svc_tr_SecTrustGetCertificateCount, 0, svc_tr_on},
    {"Security", "_SecTrustGetCertificateAtIndex", svc_tr_SecTrustGetCertificateAtIndex, 0, svc_tr_on},
    {"Security", "_SecTrustCopyAnchorCertificates", svc_tr_SecTrustCopyAnchorCertificates, 0, svc_tr_on},
    {"Security", "_SecTrustCopyCustomAnchorCertificates", svc_tr_SecTrustCopyCustomAnchorCertificates, 0, svc_tr_on},
    {"Security", "_SecTrustCopyExtendedResult", svc_tr_SecTrustCopyExtendedResult, 0, svc_tr_on},
    {"Security", "_SecTrustCopyPublicKey", svc_tr_SecTrustCopyPublicKey, 0, svc_tr_on},
    {"Security", "_SecTrustGetCssmResult", svc_tr_SecTrustGetCssmResult, 0, svc_tr_on},
    {"Security", "_SecTrustGetTPHandle", svc_tr_SecTrustGetTPHandle, 0, svc_tr_on},
    {"Security", "_SecTrustSetParameters", svc_tr_SecTrustSetParameters, 0, svc_tr_on},
    {"Security", "_SecTrustGetUserTrust", svc_tr_SecTrustGetUserTrust, 0, svc_tr_on},
    {"Security", "_SecTrustSetUserTrust", svc_tr_SecTrustSetUserTrust, 0, svc_tr_on},
    {"Security", "_SecTrustGetCSSMAnchorCertificates", svc_tr_SecTrustGetCSSMAnchorCertificates, 0, svc_tr_on},
    {"Security", "_SecPolicyCreateBasicX509", svc_tr_SecPolicyCreateBasicX509, 0, svc_tr_on},
    {"Security", "_SecPolicyCreateSSL", svc_tr_SecPolicyCreateSSL, 0, svc_tr_on},
    {"Security", "_SecPolicyGetOID", svc_tr_SecPolicyGetOID, 0, svc_tr_on},
    {"Security", "_SecPolicyGetValue", svc_tr_SecPolicyGetValue, 0, svc_tr_on},
    {"Security", "_SecPolicySetValue", svc_tr_SecPolicySetValue, 0, svc_tr_on},
    {"Security", "_SecPolicyGetTPHandle", svc_tr_SecPolicyGetTPHandle, 0, svc_tr_on},
    {"Security", "_SecCertificateCopyCommonName", svc_tr_SecCertificateCopyCommonName, 0, svc_tr_on},
    {"Security", "_SecCertificateGetCommonName", svc_tr_SecCertificateGetCommonName, 0, svc_tr_on},
    {"Security", "_SecCertificateCopySubjectSummary", svc_tr_SecCertificateCopySubjectSummary, 0, svc_tr_on},
    {"Security", "_SecCertificateCopyEmailAddresses", svc_tr_SecCertificateCopyEmailAddresses, 0, svc_tr_on},
    {"Security", "_SecCertificateGetEmailAddress", svc_tr_SecCertificateGetEmailAddress, 0, svc_tr_on},
    {"Security", "_SecCertificateIsSelfSigned", svc_tr_SecCertificateIsSelfSigned, 0, svc_tr_on},
    {"Security", "_SecKeychainItemModifyContent", svc_kc_MODIFY, 0, svc_kc_on},
    {"Security", "_SecKeychainSetDefault", svc_kcg_SecKeychainSetDefault, 0, svc_kc_on},
    {"Security", "_SecKeychainSetSettings", svc_kcg_SecKeychainSetSettings, 0, svc_kc_on},
    {"Security", "_SecKeychainCopySettings", svc_kcg_SecKeychainCopySettings, 0, svc_kc_on},
    {"Security", "_SecKeychainCopyAccess", svc_kcg_SecKeychainCopyAccess, 0, svc_kc_on},
    {"Security", "_SecKeychainSetAccess", svc_kcg_SecKeychainSetAccess, 0, svc_kc_on},
    {"Security", "_SecKeychainGetCSPHandle", svc_kcg_SecKeychainGetCSPHandle, 0, svc_kc_on},
    {"Security", "_SecKeychainGetDLDBHandle", svc_kcg_SecKeychainGetDLDBHandle, 0, svc_kc_on},
    {"Security", "_SecKeychainSetSearchList", svc_kcg_SecKeychainSetSearchList, 0, svc_kc_on},
    {"Security", "_SecKeychainChangePassword", svc_kcg_SecKeychainChangePassword, 0, svc_kc_on},
    {"Security", "_SecKeychainAttributeInfoForItemID", svc_kcg_SecKeychainAttributeInfoForItemID, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCopyAccess", svc_kcg_SecKeychainItemCopyAccess, 0, svc_kc_on},
    {"Security", "_SecKeychainItemSetAccess", svc_kcg_SecKeychainItemSetAccess, 0, svc_kc_on},
    {"Security", "_SecKeychainItemGetUniqueRecordID", svc_kcg_SecKeychainItemGetUniqueRecordID, 0, svc_kc_on},
    {"Security", "_SecKeychainItemGetDLDBHandle", svc_kcg_SecKeychainItemGetDLDBHandle, 0, svc_kc_on},
    {"Security", "_SecKeychainItemCreatePersistentReference", svc_kcg_SecKeychainItemCreatePersistentReference, 0,
        svc_kc_on},
    {"Security", "_SecKeychainItemCreateCopy", svc_kcg_SecKeychainItemCreateCopy, 0, svc_kc_on},
    {"Security", "_SecKeychainItemExport", svc_kcg_SecKeychainItemExport, 0, svc_kc_on},
    {"Security", "_SecKeychainItemImport", svc_kcg_SecKeychainItemImport, 0, svc_kc_on},
    {"Security", "_SecKeyCreatePair", svc_kcg_SecKeyCreatePair, 0, svc_kc_on},
    {"Security", "_SecKeyGenerate", svc_kcg_SecKeyGenerate, 0, svc_kc_on},
    {"Security", "_SecIdentitySearchCreate", svc_kcg_SecIdentitySearchCreate, 0, svc_kc_on},
    {"Security", "_SecIdentityCreateWithCertificate", svc_kcg_SecIdentityCreateWithCertificate, 0, svc_kc_on},
    {"Security", "_SecCertificateAddToKeychain", svc_kcg_SecCertificateAddToKeychain, 0, svc_kc_on},
    {"Security", "_SecCertificateFindByIssuerAndSN", svc_kcg_SecCertificateFindByIssuerAndSN, 0, svc_kc_on},
    {"Security", "_SecCertificateFindByEmail", svc_kcg_SecCertificateFindByEmail, 0, svc_kc_on},
    {"Security", "_SecCertificateFindBySubjectKeyID", svc_kcg_SecCertificateFindBySubjectKeyID, 0, svc_kc_on},
    {"HIServices", "_PasteboardSetPromiseKeeper", clip_fix_setkeeper, 0, clip_on},
    {"CoreFoundation", "_CFUserNotificationDisplayNotice", unote_fix_notice, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationDisplayAlert", unote_fix_alert, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationCreate", svc_un_create, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationReceiveResponse", svc_un_receive, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationGetResponseDictionary", svc_un_respdict, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationGetResponseValue", svc_un_respvalue, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationCancel", svc_un_cancel, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationUpdate", svc_un_update, 0, unote_on},
    {"CoreFoundation", "_CFUserNotificationCreateRunLoopSource", svc_un_rlsource, 0, unote_on},
    {"libSystem.B.dylib", "_getpid", clip_fix_getpid, 0, clip_on},
    {"IOKit", "_IOMasterPort", mach_fix_iomasterport, 0, 0},
    {"AE", "_AESendMessage", ae_fix_sendmessage, 0, ae_self_on},
    {"CarbonCore", "__SCSessionUniverseAcquireAndLock", univ_log_acq, 0, univ_log_on},
    {"CarbonCore", "__SCSessionUniverseUnlockAndRelease", univ_log_rel, 0, univ_log_on},
    {"CarbonCore", "_FSNodeServer_GetLockedAndRetainedSystemUniverse", univ_log_sys, 0, univ_log_on},
    {"OSServices", "__ZN17CIconStorageEntry6UnloadEhPPK9__CFArray", is_fix_unload, 0, is_unload_on},
    {"libSystem.B.dylib", "_bootstrap_look_up2", bs_fix_lookup2, bs_ret_lookup2, bs_lookup2_on},
    {"libSystem.B.dylib", "_free", hr_free, 0, heap_ring_on},
    {"libSystem.B.dylib", "_malloc_zone_free", hr_zfree, 0, heap_ring_on},
    {"libSystem.B.dylib", "_malloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"libSystem.B.dylib", "_calloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"libSystem.B.dylib", "_realloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"libSystem.B.dylib", "_malloc_zone_malloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"libSystem.B.dylib", "_malloc_zone_calloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"libSystem.B.dylib", "_malloc_zone_realloc", hr_alloc_in, hr_alloc_ret, heap_ring_on},
    {"LaunchServices", "__ZL22_LSDatabaseNeedsUpdateP10LSDatabase", ls_fix_needsupdate, 0, ls_keep_on},
    /* (10.5's name) */
    {"LaunchServices", "__Z22_LSDatabaseNeedsUpdateP10LSDatabase", ls_fix_needsupdate, 0, ls_keep_on},
    {"CarbonCore", "_FileIDTreeGetVRefNumFromVolumeStringPtr", vol_fix_byname, 0, 0},
    {"DesktopDB.service", "_DesktopDB_rpc_server", vol_fix_byname, 0, vol_service_on},
    {"OSServices", "__Z10TestVolumeshPh", sfl_fix_vol, sfl_ret_vol, sfl_nest_on},
    {"CarbonCore", "_scCreateSystemServiceVersion", sc_fix_create, 0, bs_priv_on},
    {"CarbonCore", "_scCreateSystemService", sc_fix_create, 0, bs_priv_on},
    {"libSystem.B.dylib", "_dns_configuration_copy", dns_fix_copy, 0, dns_on},
    {"libSystem.B.dylib", "_dns_configuration_free", dns_fix_free, 0, dns_on},
    /* SystemConfiguration has its own copy of the same code (SCNetworkReachability's name lookups, and apps that
       link dns_configuration_copy from it): the same answer. */
    /* (10.5) */
    {"libresolv.9.dylib", "_dns_configuration_copy", dns_fix_copy, 0, dns_on},
    {"libresolv.9.dylib", "_dns_configuration_free", dns_fix_free, 0, dns_on},
    {"SystemConfiguration", "_dns_configuration_copy", dns_fix_copy, 0, dns_on},
    {"SystemConfiguration", "_dns_configuration_free", dns_fix_free, 0, dns_on},
    {"libSystem.B.dylib", "___udivmoddi4", div_fix_udivmoddi4, 0, ctime_on},
    {"libSystem.B.dylib", "___udivdi3", div_fix_udivdi3, 0, ctime_on},
    {"libSystem.B.dylib", "___umoddi3", div_fix_umoddi3, 0, ctime_on},
    {"libSystem.B.dylib", "___divdi3", div_fix_divdi3, 0, ctime_on},
    {"libSystem.B.dylib", "___moddi3", div_fix_moddi3, 0, ctime_on},
    {"CarbonCore", "_UpTime", ctime_fix_uptime, 0, ctime_on},
    {"CarbonCore", "_AbsoluteToNanoseconds", ctime_fix_ident, 0, ctime_on},
    {"CarbonCore", "_NanosecondsToAbsolute", ctime_fix_ident, 0, ctime_on},
    {"CarbonCore", "_AbsoluteToDuration", ctime_fix_abs2dur, 0, ctime_on},
    {"CarbonCore", "_DurationToAbsolute", ctime_fix_dur2abs, 0, ctime_on},
    {"CarbonCore", "_AbsoluteDeltaToNanoseconds", ctime_fix_deltans, 0, ctime_on},
    {"CarbonCore", "_AbsoluteDeltaToDuration", ctime_fix_deltadur, 0, ctime_on},
    {"CarbonCore", "_Microseconds", ctime_fix_microseconds, 0, ctime_on},
    {"LaunchServices", "_UTTypeCopyPreferredTagWithClass", uti_fix_tag, uti_ret_tag, uti_on},
    {"LaunchServices", "_UTTypeCreatePreferredIdentifierForTag", uti_fix_id, uti_ret_id, uti_on},
    {"LaunchServices", "_UTTypeCreateAllIdentifiersForTag", uti_fix_allids, uti_ret_allids, uti_on},
    {"LaunchServices", "_UTTypeConformsTo", uti_fix_conforms, uti_ret_conforms, uti_on},
    {"LaunchServices", "_UTTypeCopyDescription", uti_fix_desc, uti_ret_desc, uti_on},
    {"LaunchServices", "_UTTypeCopyDeclaration", uti_fix_decl, uti_ret_decl, uti_on},
    {"LaunchServices", "_UTTypeCopyAllTagsWithClass", uti_fix_alltags, uti_ret_alltags, uti_on},
    {"LaunchServices", "__UTTypeGetStatus", uti_fix_status, uti_ret_status, uti_on},
    {"libSystem.B.dylib", "_pthread_rwlock_rdlock", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_rdlock$UNIX2003", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_wrlock", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_wrlock$UNIX2003", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_tryrdlock", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_tryrdlock$UNIX2003", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_trywrlock", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_pthread_rwlock_trywrlock$UNIX2003", sem_fix_rwlock, 0, 0},
    {"libSystem.B.dylib", "_getaddrinfo", dns_fix_getaddrinfo, dns_ret_getaddrinfo, 0},
    {"libSystem.B.dylib", "_getaddrinfo_async_start", dns_fix_getaddrinfo_async, 0, 0},
    {"libSystem.B.dylib", "_gethostbyname", dns_fix_gethostbyname, 0, 0},
    {"libSystem.B.dylib", "_gethostbyname2", dns_fix_gethostbyname2, 0, 0},
    {"libSystem.B.dylib", "_res_query", dns_fix_res_query, 0, dns_list_on},
    {"libSystem.B.dylib", "_res_search", dns_fix_res_query, 0, dns_list_on},
    {"libresolv.9.dylib", "_res_9_query", dns_fix_res_query, 0, dns_list_on},
    {"libresolv.9.dylib", "_res_9_search", dns_fix_res_query, 0, dns_list_on},
    {"libSystem.B.dylib", "_DNSServiceQueryRecord", dns_fix_queryrecord, 0, dns_list_on},
    {"libSystem.B.dylib", "_DNSServiceGetAddrInfo", dns_fix_dnsaddrinfo, 0, dns_list_on},
    {"libSystem.B.dylib", "_getnameinfo", dns_fix_getnameinfo, dns_ret_getnameinfo, 0},
    {"libSystem.B.dylib", "_gethostbyaddr", dns_fix_gethostbyaddr, 0, dns_native},
    {"libSystem.B.dylib", "_getipnodebyname", dns_fix_getipnodebyname, 0, dns_native},
    {"libSystem.B.dylib", "_getipnodebyaddr", dns_fix_getipnodebyaddr, 0, dns_native},
    {"libSystem.B.dylib", "_getnameinfo_async_start", dns_fix_getnameinfo_async, 0, dns_native},
    {"libSystem.B.dylib", "_getaddrinfo_async_handle_reply", dns_fix_async_reply, 0, dns_native},
    {"libSystem.B.dylib", "_getnameinfo_async_handle_reply", dns_fix_async_reply, 0, dns_native},
    {"libSystem.B.dylib", "_getaddrinfo_async_cancel", dns_fix_async_cancel, 0, dns_native},
    {"libSystem.B.dylib", "_getnameinfo_async_cancel", dns_fix_async_cancel, 0, dns_native},
    {"LaunchServices", "__UTTypeCreateDynamicIdentifierForFileInfo", uti_fix_dynfile, uti_ret_dynfile, uti_on},
    {"HIToolbox", "_AEProcessAppleEvent", ae_fix_processae, 0, 0},
    {"LaunchServices", "_LSOpenFromRefSpec", ls_fix_openfromrefspec, 0, ls_on},
    {"LaunchServices", "_LSOpenFSRef", ls_fix_openfsref, 0, ls_on},
    {"HIServices", "_LaunchApplication", ls_fix_launchapp, 0, ls_on},
    {"AE", "_AECreateDesc", ls_fix_aecreatedesc, 0, ls_on},
    {"IOKit", "_IOServiceAddInterestNotification", mach_fix_ioaddinterest, 0, 0},
    {"IOKit", "_IORegisterForSystemPower", mach_fix_iosyspower, 0, 0},
    {"IOKit", "_IOAllowPowerChange", ion_fix_allow, 0, ion_on},
    {"IOKit", "_IOCancelPowerChange", ion_fix_cancel, 0, ion_on},
    {"IOKit", "_IODeregisterForSystemPower", ion_fix_dereg, 0, ion_on},
    {"IOKit", "_IONotificationPortDestroy", ion_fix_portdestroy, 0, ion_on},
    {"CoreGraphics", "_CGEventSourceSecondsSinceLastEventType", cgs_fix_evsecs, 0, 0},
    {"CoreGraphics", "_CGEventSourceCounterForEventType", cgs_fix_evcount, 0, 0},
    {"CoreFoundation", "___CFPasteboardResolvePromiseForItemLocal", clip_fix_resolvelocal, 0, clip_on},
    /* the Services menu from this Mac's services (clip.c) */
    {"CoreFoundation", "_CFServiceControllerCopyServicesEntriesForLocalizations", svcm_fix_entries, 0, svcm_on},
    /* (all 10.5 has) */
    {"CoreFoundation", "_CFServiceControllerCopyServicesEntries", 0, svcm_ret_entries, svcm_leopard_on},
    {"CoreFoundation", "_CFServiceControllerPerformService", svcm_fix_perform, 0, svcm_on},
    {"AppKit", "-[NSPasteboard declareTypes:owner:]", clip_fix_declare, clip_fixret_declare, clip_want_eagertext},
    {"AppKit", "-[NSWorkspace launchedApplications]", 0, svc_wsapps_ret, svc_wsapps_on},
    {"AppKit", "-[NSWorkspace activeApplication]", 0, svc_wsactive_ret, svc_wsapps_on},
    {"AppKit", "-[NSApplication sendAction:to:from:]", clip_fix_sendaction, clip_fixret_sendaction,
        clip_want_eagertext},
    {"CarbonCore", "_FSEventStreamSetDispatchQueue", fse_fix_SETQUEUE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamCreate", fse_fix_CREATE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamScheduleWithRunLoop", fse_fix_SCHEDULE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamUnscheduleFromRunLoop", fse_fix_UNSCHEDULE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamStart", fse_fix_START, 0, fse_on},
    {"CarbonCore", "_FSEventStreamStop", fse_fix_STOP, 0, fse_on},
    {"CarbonCore", "_FSEventStreamInvalidate", fse_fix_INVALIDATE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamRelease", fse_fix_RELEASE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamRetain", fse_fix_RETAIN, 0, fse_on},
    {"CarbonCore", "_FSEventStreamGetLatestEventId", fse_fix_LATEST, 0, fse_on},
    {"CarbonCore", "_FSEventsGetCurrentEventId", fse_fix_CURRENT, 0, fse_on},
    {"CarbonCore", "_FSEventStreamCopyPathsBeingWatched", fse_fix_PATHS, 0, fse_on},
    {"CarbonCore", "_FSEventStreamFlushSync", fse_fix_FLUSHSYNC, 0, fse_on},
    {"CarbonCore", "_FSEventStreamFlushAsync", fse_fix_FLUSHASYNC, 0, fse_on},
    {"CarbonCore", "_FSEventStreamGetDeviceBeingWatched", fse_fix_DEVICE, 0, fse_on},
    {"CarbonCore", "_FSEventStreamCopyDescription", fse_fix_DESCR, 0, fse_on},
    {"CarbonCore", "_FSEventStreamShow", fse_fix_SHOW, 0, fse_on},
    {"libSystem.B.dylib", "_asl_file_open_read", asl_fix_open, asl_ret_open, 0},
    {"IOKit", "_IONetworkOpen", ionet_open, 0, 0},
    {"IOKit", "_IONetworkClose", ionet_close, 0, 0},
    {"IOKit", "_IONetworkGetDataHandle", ionet_handle, 0, 0},
    {"IOKit", "_IONetworkReadData", ionet_read, 0, 0},
    {"HIToolbox", "_islGetInputSourceListWithAdditions", isl_fix_list, 0, 0},
    {"CoreFoundation", "_CFPasteboardCreate", clip_fix_cfpbcreate, clip_fixret_cfpbcreate, clip_pbcreate_on},
    {"libSystem.B.dylib", "_exit", clip_cli_exit, 0, clip_cli_on},
    {"HIToolbox", "__ZN10WindowData20PrepareForVisibilityEv", pfv_enter, pfv_leave, pfv_on},
    {"HIToolbox", "__Z17FlushWindowObjectP10WindowDataPPvh", pfv_flush, 0, pfv_on}, /* (10.5; 10.6) */
    {"HIToolbox", "__ZL17FlushWindowObjectP10WindowDataPPvh", pfv_flush, 0, pfv_on},
    {"libSystem.B.dylib", "_thread_set_exception_ports", gexc_fix_thr_set, 0, gexc_on},
    {"libSystem.B.dylib", "_task_set_exception_ports", gexc_fix_task_set, 0, gexc_on},
    {"libSystem.B.dylib", "_thread_get_exception_ports", gexc_fix_thr_get, 0, gexc_on},
    {"libSystem.B.dylib", "_task_get_exception_ports", gexc_fix_task_get, 0, gexc_on},
    {"libSystem.B.dylib", "_thread_swap_exception_ports", gexc_fix_thr_swap, 0, gexc_on},
    {"libSystem.B.dylib", "_task_swap_exception_ports", gexc_fix_task_swap, 0, gexc_on},
    {"CoreMIDI", "_MIDIClientCreate", midi_fix_CLIENTCREATE, 0, midi_on},
    {"CoreMIDI", "_MIDIClientDispose", midi_fix_CLIENTDISPOSE, 0, midi_on},
    {"CoreMIDI", "_MIDIInputPortCreate", midi_fix_INPORT, 0, midi_on},
    {"CoreMIDI", "_MIDIOutputPortCreate", midi_fix_OUTPORT, 0, midi_on},
    {"CoreMIDI", "_MIDIPortDispose", midi_fix_PORTDISPOSE, 0, midi_on},
    {"CoreMIDI", "_MIDIPortConnectSource", midi_fix_CONNECT, 0, midi_on},
    {"CoreMIDI", "_MIDIPortDisconnectSource", midi_fix_DISCONNECT, 0, midi_on},
    {"CoreMIDI", "_MIDIGetNumberOfDevices", midi_fix_NDEV, 0, midi_on},
    {"CoreMIDI", "_MIDIGetDevice", midi_fix_DEV, 0, midi_on},
    {"CoreMIDI", "_MIDIDeviceGetNumberOfEntities", midi_fix_DEV_NENT, 0, midi_on},
    {"CoreMIDI", "_MIDIDeviceGetEntity", midi_fix_DEV_ENT, 0, midi_on},
    {"CoreMIDI", "_MIDIEntityGetNumberOfSources", midi_fix_ENT_NSRC, 0, midi_on},
    {"CoreMIDI", "_MIDIEntityGetSource", midi_fix_ENT_SRC, 0, midi_on},
    {"CoreMIDI", "_MIDIEntityGetNumberOfDestinations", midi_fix_ENT_NDST, 0, midi_on},
    {"CoreMIDI", "_MIDIEntityGetDestination", midi_fix_ENT_DST, 0, midi_on},
    {"CoreMIDI", "_MIDIEntityGetDevice", midi_fix_ENT_DEV, 0, midi_on},
    {"CoreMIDI", "_MIDIGetNumberOfSources", midi_fix_NSRC, 0, midi_on},
    {"CoreMIDI", "_MIDIGetSource", midi_fix_SRC, 0, midi_on},
    {"CoreMIDI", "_MIDIGetNumberOfDestinations", midi_fix_NDST, 0, midi_on},
    {"CoreMIDI", "_MIDIGetDestination", midi_fix_DST, 0, midi_on},
    {"CoreMIDI", "_MIDIEndpointGetEntity", midi_fix_EP_ENT, 0, midi_on},
    {"CoreMIDI", "_MIDIDestinationCreate", midi_fix_DSTCREATE, 0, midi_on},
    {"CoreMIDI", "_MIDISourceCreate", midi_fix_SRCCREATE, 0, midi_on},
    {"CoreMIDI", "_MIDIEndpointDispose", midi_fix_EPDISPOSE, 0, midi_on},
    {"CoreMIDI", "_MIDIGetNumberOfExternalDevices", midi_fix_NEXT, 0, midi_on},
    {"CoreMIDI", "_MIDIGetExternalDevice", midi_fix_EXT, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectGetIntegerProperty", midi_fix_GETINT, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectSetIntegerProperty", midi_fix_SETINT, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectGetStringProperty", midi_fix_GETSTR, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectSetStringProperty", midi_fix_SETSTR, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectGetDataProperty", midi_fix_GETDATA, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectGetDictionaryProperty", midi_fix_GETDICT, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectGetProperties", midi_fix_GETPROPS, 0, midi_on},
    {"CoreMIDI", "_MIDIObjectFindByUniqueID", midi_fix_FINDUID, 0, midi_on},
    {"CoreMIDI", "_MIDISend", midi_fix_SEND, 0, midi_on},
    {"CoreMIDI", "_MIDISendSysex", midi_fix_SYSEX, 0, midi_on},
    {"CoreMIDI", "_MIDIReceived", midi_fix_RECEIVED, 0, midi_on},
    {"CoreMIDI", "_MIDIFlushOutput", midi_fix_FLUSH, 0, midi_on},
    {"CoreMIDI", "_MIDIRestart", midi_fix_RESTART, 0, midi_on},
    {"CoreMIDI", "_MIDIEndpointGetRefCons", midi_fix_GETREFCONS, 0, midi_on},
    {"CoreMIDI", "_MIDIEndpointSetRefCons", midi_fix_SETREFCONS, 0, midi_on},
    {"CoreMIDI", "_MIDIThruConnectionCreate", midi_fix_THRUCREATE, 0, midi_on},
    {"CoreMIDI", "_MIDIThruConnectionDispose", midi_fix_THRUDISPOSE, 0, midi_on},
    {"CoreMIDI", "_MIDIThruConnectionGetParams", midi_fix_THRUGET, 0, midi_on},
    {"CoreMIDI", "_MIDIThruConnectionSetParams", midi_fix_THRUSET, 0, midi_on},
    {"CoreMIDI", "_MIDIThruConnectionFind", midi_fix_THRUFIND, 0, midi_on},
    {"ColorSync", "_CMGetProfileByAVID", svc_cs_GETBYAVID, 0, svc_cs_on},
    {"ColorSync", "_CMGetSystemProfile", svc_cs_GETSYS, 0, svc_cs_on},
    {"IOBluetooth", "_IOBluetoothLocalDeviceAvailable", svc_bt_AVAIL, 0, svc_dev_on},
    {"IOBluetooth", "_IOBluetoothNumberOfAvailableHIDDevices", svc_bt_NHID, 0, svc_dev_on},
    {"ForceFeedback", "_FFIsForceFeedback", ff_is, 0, ff_on},
    {"ForceFeedback", "_FFCreateDevice", ff_create, 0, ff_on},
    {"ForceFeedback", "_FFReleaseDevice", ff_release, 0, ff_on},
    {"ForceFeedback", "_FFDeviceCreateEffect", ff_mkeffect, 0, ff_on},
    {"ForceFeedback", "_FFDeviceReleaseEffect", ff_rmeffect, 0, ff_on},
    {"ForceFeedback", "_FFDeviceEscape", ff_descape, 0, ff_on},
    {"ForceFeedback", "_FFEffectEscape", ff_eescape, 0, ff_on},
    {"ForceFeedback", "_FFDeviceGetForceFeedbackState", ff_state, 0, ff_on},
    {"ForceFeedback", "_FFDeviceSendForceFeedbackCommand", ff_command, 0, ff_on},
    {"ForceFeedback", "_FFDeviceSetForceFeedbackProperty", ff_setprop, 0, ff_on},
    {"ForceFeedback", "_FFDeviceGetForceFeedbackProperty", ff_getprop, 0, ff_on},
    {"ForceFeedback", "_FFDeviceSetCooperativeLevel", ff_coop, 0, ff_on},
    {"ForceFeedback", "_FFDeviceGetForceFeedbackCapabilities", ff_caps, 0, ff_on},
    {"ForceFeedback", "_FFEffectDownload", ff_download, 0, ff_on},
    {"ForceFeedback", "_FFEffectUnload", ff_unload, 0, ff_on},
    {"ForceFeedback", "_FFEffectStop", ff_stop, 0, ff_on},
    {"ForceFeedback", "_FFEffectStart", ff_start, 0, ff_on},
    {"ForceFeedback", "_FFEffectGetEffectStatus", ff_status, 0, ff_on},
    {"ForceFeedback", "_FFEffectGetParameters", ff_getparam, 0, ff_on},
    {"ForceFeedback", "_FFEffectSetParameters", ff_setparam, 0, ff_on},
    {"ForceFeedback", "_FFIsForceFeedback", svc_ff_NOIF, 0, ff_off},
    {"ForceFeedback", "_FFCreateDevice", svc_ff_NOIF, 0, ff_off},
    {"ForceFeedback", "_FFReleaseDevice", svc_ff_OK, 0, ff_off},
    {"AddressBook", "_ABGetSharedAddressBook", svc_ab_SHARED, 0, svc_ab_on},
    {"AddressBook", "_ABCopyArrayOfAllPeople", svc_ab_PEOPLE, 0, svc_ab_on},
    {"AddressBook", "_ABCopyArrayOfAllGroups", svc_ab_GROUPS, 0, svc_ab_on},
    {"AddressBook", "_ABGroupCopyArrayOfAllMembers", svc_ab_GMEMBERS, 0, svc_ab_on},
    {"AddressBook", "_ABGroupCopyArrayOfAllSubgroups", svc_ab_GSUBGROUPS, 0, svc_ab_on},
    {"AddressBook", "_ABRecordCopyValue", svc_ab_RECVAL, 0, svc_ab_on},
    {"AddressBook", "_ABRecordCopyUniqueId", svc_ab_RECUID, 0, svc_ab_on},
    {"AddressBook", "_ABRecordCopyRecordType", svc_ab_RECTYPE, 0, svc_ab_on},
    {"AddressBook", "_ABMultiValueCount", svc_ab_MVCOUNT, 0, svc_ab_on},
    {"AddressBook", "_ABMultiValueCopyValueAtIndex", svc_ab_MVVAL, 0, svc_ab_on},
    {"AddressBook", "_ABMultiValueCopyLabelAtIndex", svc_ab_MVLABEL, 0, svc_ab_on},
    {"QuickTime", "_SGInitialize", svc_sg_INIT, 0, svc_sg_on},
    {"QuickTime", "_SGNewChannel", svc_sg_NEWCHAN, 0, svc_sg_on},
    {"QuickTime", "_SGDisposeChannel", svc_sg_OK, 0, svc_sg_on},
    {"QuickTime", "_SGSetChannelBounds", svc_sg_OK, 0, svc_sg_on},
    {"QuickTime", "_SGSetDataProc", svc_sg_DATAPROC, 0, svc_sg_on},
    {"QuickTime", "_SGStartPreview", svc_sg_START, 0, svc_sg_on},
    {"QuickTime", "_SGStartRecord", svc_sg_START, 0, svc_sg_on},
    {"QuickTime", "_SGIdle", svc_sg_IDLE, 0, svc_sg_on},
    {"QuickTime", "_SGGetChannelDeviceList", svc_sg_DEVLIST, 0, svc_sg_on},
    {"QuickTime", "_SGDisposeDeviceList", svc_sg_DISPDEVLIST, 0, svc_sg_on},
    {"QuickTime", "_SGStop", svc_sg_STOP, 0, svc_sg_on},
#define OSSL(sym, fn)                                  \
    {"libssl.0.9.8.dylib", sym, fn, 0, svc_ossl_on}, { \
        "libssl.0.9.7.dylib", sym, fn, 0, svc_ossl_on  \
    } /* (10.6, 10.5) */
    {"libssl.0.9.8.dylib", "_SSL_new", 0, svc_ossl_NEW, svc_ossl_on},
    {"libssl.0.9.7.dylib", "_SSL_new", 0, svc_ossl_NEW97, svc_ossl_on},
    OSSL("_SSL_free", svc_ossl_DROP),
    OSSL("_SSL_accept", svc_ossl_DROP),
    OSSL("_SSL_set_accept_state", svc_ossl_DROP),
    OSSL("_SSL_ctrl", svc_ossl_CTRL),
    OSSL("_SSL_connect", svc_ossl_CONNECT),
    OSSL("_SSL_do_handshake", svc_ossl_CONNECT),
    OSSL("_SSL_get_peer_certificate", svc_ossl_PEERCERT),
    OSSL("_SSL_get_verify_result", svc_ossl_VERIFYRES),
    OSSL("_SSL_read", svc_ossl_READ),
    OSSL("_SSL_peek", svc_ossl_PEEK),
    OSSL("_SSL_write", svc_ossl_WRITE),
    OSSL("_SSL_shutdown", svc_ossl_SHUTDOWN),
    OSSL("_SSL_get_error", svc_ossl_GETERR),
    OSSL("_SSL_want", svc_ossl_WANT),
    OSSL("_SSL_state", svc_ossl_STATE),
    OSSL("_SSL_pending", svc_ossl_PENDING),
#undef OSSL
    {"CarbonSound", "_SndNewChannel", snd_fix_new, 0, snd_on},
    {"CarbonSound", "_SndDisposeChannel", snd_fix_dispose, 0, snd_on},
    {"CarbonSound", "_SndDoCommand", snd_fix_docmd, 0, snd_on},
    {"CarbonSound", "_SndDoImmediate", snd_fix_doimm, 0, snd_on},
    {"CarbonSound", "_SndChannelStatus", snd_fix_status, 0, snd_on},
    {"CarbonSound", "_SndPlay", snd_fix_play, 0, snd_on},
    {"CarbonSound", "_GetCompressionInfo", snd_fix_compinfo, 0, snd_on},
    {"CarbonSound", "_SysBeep", snd_fix_sysbeep, 0, snd_on},
    {"AudioToolbox", "_AudioServicesCreateSystemSoundID", snd_fix_ss_create, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesDisposeSystemSoundID", snd_fix_ss_dispose, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesPlaySystemSound", snd_fix_ss_play, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesPlayAlertSound", snd_fix_ss_alert, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesAddSystemSoundCompletion", snd_fix_ss_ok, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesRemoveSystemSoundCompletion", snd_fix_ss_ok, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesGetProperty", snd_fix_ss_getprop, 0, snd_audsvc_on},
    {"AudioToolbox", "_AudioServicesSetProperty", snd_fix_ss_setprop, 0, snd_audsvc_on},
    {"CoreVideo", "_CVDisplayLinkCreateWithCGDisplay", cvl_fix_create_display, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkCreateWithActiveCGDisplays", cvl_fix_create_active, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkCreateWithCGDisplays", cvl_fix_create_displays, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkCreateWithOpenGLDisplayMask", cvl_fix_create_glmask, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkRetain", cvl_fix_retain, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkRelease", cvl_fix_release, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkSetOutputCallback", cvl_fix_setcallback, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkStart", cvl_fix_start, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkStop", cvl_fix_stop, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkIsRunning", cvl_fix_isrunning, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkSetPaused", cvl_fix_ok, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext", cvl_fix_ok, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkSetCurrentCGDisplay", cvl_fix_setdisplay, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkGetCurrentCGDisplay", cvl_fix_getdisplay, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkGetNominalOutputVideoRefreshPeriod", cvl_fix_period, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkGetOutputVideoLatency", cvl_fix_latency, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkGetActualOutputVideoRefreshPeriod", cvl_fix_actualperiod, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkGetCurrentTime", cvl_fix_gettime, 0, cvl_on},
    {"CoreVideo", "_CVDisplayLinkTranslateTime", cvl_fix_translate, 0, cvl_on},
    {"AudioUnit", "_AudioUnitSetProperty", au_fix_setprop, 0, au_on},
    {"AudioUnit", "_AudioUnitRender", au_fix_render, 0, au_on},
    {"AudioUnit", "_AudioUnitGetProperty", au_fix_getprop_save, au_ret_getprop, au_on},
    {"AudioUnit", "_AudioUnitGetPropertyInfo", au_fix_getinfo_save, au_ret_getprop, au_on},
    {"CoreAudio", "_AudioHardwareGetProperty", au_fix_hwget, 0, au_on},
    {"CoreAudio", "_AudioHardwareGetPropertyInfo", au_fix_hwinfo, 0, au_on},
    {"CoreAudio", "_AudioDeviceGetProperty", au_fix_devget, 0, au_on},
    {"CoreAudio", "_AudioDeviceGetPropertyInfo", au_fix_devinfo, 0, au_on},
    {"CoreAudio", "_AudioDeviceSetProperty", au_fix_devset, 0, au_on},
    {"CoreAudio", "_AudioDeviceAddIOProc", au_fix_dev_addio, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceCreateIOProcID", au_fix_dev_createio, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceRemoveIOProc", au_fix_dev_removeio, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceDestroyIOProcID", au_fix_dev_removeio, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceStart", au_fix_dev_start, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceStartAtTime", au_fix_dev_start, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceStop", au_fix_dev_stop, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceAddPropertyListener", au_fix_devlis_add, 0, au_halio_on},
    {"CoreAudio", "_AudioDeviceRemovePropertyListener", au_fix_devlis_remove, 0, au_halio_on},
    {"CoreAudio", "_AudioStreamAddPropertyListener", au_fix_objlistener, 0, au_halio_on},
    {"CoreAudio", "_AudioStreamRemovePropertyListener", au_fix_objlistener, 0, au_halio_on},
    {"CoreAudio", "_AudioObjectHasProperty", au_fix_objhas, 0, au_on},
    {"CoreAudio", "_AudioObjectIsPropertySettable", au_fix_objsettable, 0, au_on},
    {"CoreAudio", "_AudioObjectGetPropertyDataSize", au_fix_objsize, 0, au_on},
    {"CoreAudio", "_AudioObjectGetPropertyData", au_fix_objget, 0, au_on},
    {"CoreAudio", "_AudioObjectSetPropertyData", au_fix_objset, 0, au_on},
    {"CoreAudio", "_AudioObjectAddPropertyListener", au_fix_objlis_add, 0, au_on},
    {"CoreAudio", "_AudioObjectRemovePropertyListener", au_fix_objlis_remove, 0, au_on},
    {"AudioUnit", "_AudioUnitSetParameter", au_fix_setparam, 0, au_on},
    {"AudioUnit", "_AudioOutputUnitStart", au_fix_start, 0, au_on},
    {"AudioUnit", "_AudioOutputUnitStop", au_fix_stop, 0, au_on},
    {"AudioUnit", "_AudioUnitAddRenderNotify", au_fix_addnotify, 0, au_on},
    {"AudioUnit", "_AudioUnitRemoveRenderNotify", au_fix_rmnotify, 0, au_on},
    {"AudioUnit", "_AudioComponentInstanceDispose", au_fix_close, 0, au_on},
    {"CarbonCore", "_CloseComponent", au_fix_close, 0, au_on},
    {"HIToolbox", "__HandlePopUpMenuSelection7", nm_fix_popup7, 0, nm_on},
    {"HIToolbox", "_PopUpMenuSelect", nm_fix_popupsel, 0, nm_on},
    {"HIToolbox", "_MenuSelect", nm_fix_menuselect, 0, nm_on},
    {"HIToolbox", "__HandleMenuSelection2", nm_fix_handlesel, 0, nm_on},
    {"HIToolbox", "_GetMBarHeight", 0, fixret_mbarh, want_mbarh},
    {"HIToolbox", "_GetThemeMenuBarHeight", 0, fixret_themembh, want_mbarh},
    {"HIToolbox", "_ShowWindow", fix_showwin_mbar, 0, want_mbarnudge},
    {"HIToolbox", "_HideMenuBar", fix_hidembar, 0, want_mbarh},
    {"HIToolbox", "_SetSystemUIMode", fix_setuimode, 0, want_mbarh},
    {"HIToolbox", "_ShowMenuBar", fix_showmbar, 0, want_mbarh},
    {"HIToolbox", "_ShowHide", fix_showhide_mbar, 0, want_mbarnudge},
    {"HIToolbox", "_TransitionWindow", fix_transwin_mbar, 0, want_mbarnudge},
    {"HIServices", "_GetFrontProcess", fix_frontproc, 0, want_frontfix},
    {"HIServices", "__GetFrontUIProcess", fix_frontproc, 0, want_frontfix},
    {"HIServices", "_SameProcess", fix_sameprocess, 0, want_sameprocfix},
    {"HIServices", "_ShowHideProcess", fix_showhideprocess, 0, want_apphide},
    {"HIServices", "_TransformProcessType", fix_transformprocess, 0, want_transformfix},
    {"HIToolbox", "_TSMProcessRawKeyEvent", fix_tsmkey, fixret_tsmkey, want_tsmkey},
    {"HIToolbox", "_KeyEventDeQueuedObserver", fix_keydeq, 0, want_tsmkey},
    {"CarbonCore", "_Gestalt", fix_gestalt, 0, 0},
    {"CarbonCore", "_GetScriptManagerVariable", 0, fixret_smvar, want_kchrfix},
    {"ATS", "_FOFindEncoding", fix_fofind, fixret_fofind, want_fohebfix},
    {"ATS", "_FOApplyEncoding", fix_foapply, fixret_foapply, want_fohebfix},
    {"ATS", "_FOApplyUnicodeEncoding", fix_foapplyu, fixret_foapplyu, want_fohebfix},
    {"AppKit", "-[NSWindow deminiaturize:]", 0, fixret_deminiaturize, want_deminpost},
};

/* (seconds, for HOOKLOG) */
static double hl_now(void) {
    struct timeval tv;
    gettimeofday(&tv, 0);
    return tv.tv_sec % 1000 + tv.tv_usec / 1e6;
}

/* PPCX_HOOKLOG=lib:sym,lib:sym...: log calls of those guest functions (arguments, caller, result) */
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
static __thread ga_t t_hlargs[8]; /* the arguments of the logged call (PPCX_HOOKMEMRET) */

static void hooklog_fix(cpu_t *c) {
    char w[96];
    {
        int k;
        for (k = 0; k < 8; k++) t_hlargs[k] = ga_of(c->gpr[3 + k]);
    }
    fprintf(stderr, "[hooklog %.3f t%x] %s(%08x %08x %08x %08x %08x %08x) from %s\n", hl_now(), c->thread_port,
        t_cur->sym + 1, (u32)c->gpr[3], (u32)c->gpr[4], (u32)c->gpr[5], (u32)c->gpr[6], (u32)c->gpr[7], (u32)c->gpr[8],
        guest_where(c->lr, w, sizeof w));
    if (getenv("PPCX_HOOKCODE")) { /* the caller's code: 64 words before the return address, 8 after */
        /* (=N > 1: the N-1th caller up the chain) */
        int k, dep = atoi(getenv("PPCX_HOOKCODE"));
        ga_t at = ga_of(c->lr);
        {
            ga_t sp = ga_of(c->gpr[1]);
            for (k = 1; k < dep && sp && sp < 0xfffff000u; k++) {
                sp = ldp(sp);
                if (sp) at = ldp(sp + 2 * WSZ);
            }
        }
        fprintf(stderr, "[hooklog]   code at %08llx:", (u64)(at - 256));
        for (k = -64; k < 8; k++) fprintf(stderr, "%s%08x", k == 0 ? " | " : " ", ld32(at + 4u * (u32)k));
        fprintf(stderr, "\n[hooklog]   r1 %08llx lr-chain", (u64)c->gpr[1]);
        {
            ga_t sp = ga_of(c->gpr[1]);
            char wb[96];
            for (k = 0; k < 8 && sp && sp < 0xfffff000u; k++) {
                sp = ldp(sp);
                if (sp) fprintf(stderr, " %s", guest_where(ldp(sp + 2 * WSZ), wb, sizeof wb));
            }
        }
        fprintf(stderr, "\n");
    }
    /* PPCX_HOOKCSTR=r: that argument register as a C string (a syslog format, a path) */
    if (getenv("PPCX_HOOKCSTR")) {
        int r = atoi(getenv("PPCX_HOOKCSTR"));
        ga_t a = r >= 3 && r <= 10 ? ga_of(c->gpr[r]) : 0;
        char b[200] = "";
        int k;
        for (k = 0; a && k < (int)sizeof b - 1 && mem_mapped(a + (u32)k, 1); k++) {
            b[k] = (char)ld8(a + (u32)k);
            if (!b[k]) break;
        }
        fprintf(stderr, "[hooklog]   r%d: \"%s\"\n", r, b);
    }
    if (getenv("PPCX_HOOKSTR")) { /* PPCX_HOOKSTR=r: that argument register as a CFString */
        int r = atoi(getenv("PPCX_HOOKSTR"));
        CFStringRef st;
        char b[200] = "";
        if (r >= 3 && r <= 10 && c->gpr[r] && (st = guest_cfstring_native(c, ga_of(c->gpr[r])))) {
            CFStringGetCString(st, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(st);
        }
        fprintf(stderr, "[hooklog]   r%d: \"%s\"\n", r, b);
    }
    if (getenv("PPCX_HOOKFP")) { /* the floating-point arguments f1-f3 */
        double d[3];
        int k;
        for (k = 0; k < 3; k++) memcpy(&d[k], &c->fpr[k + 1], 8);
        fprintf(stderr, "[hooklog]   f1 %g f2 %g f3 %g\n", d[0], d[1], d[2]);
        if (atoi(getenv("PPCX_HOOKFP")) == 14) { /* =14: the non-volatile f14-f31 as well */
            double v;
            int j, o;
            char b[512];
            o = snprintf(b, sizeof b, "[hooklog]   t%x f14-f31:", c->thread_port);
            for (j = 14; j < 32; j++) {
                memcpy(&v, &c->fpr[j], 8);
                o += snprintf(b + o, sizeof b - (size_t)o, " %g", v);
            }
            fprintf(stderr, "%s\n", b);
        }
    }
    /* PPCX_HOOKMEM=r[+off]:n: n words at the address in that argument register (plus off, hex) */
    if (getenv("PPCX_HOOKMEM")) {
        int r = atoi(getenv("PPCX_HOOKMEM")), n = 4, k;
        const char *col = strchr(getenv("PPCX_HOOKMEM"), ':'), *pl = strchr(getenv("PPCX_HOOKMEM"), '+');
        u32 off = pl && (!col || pl < col) ? (u32)strtoul(pl + 1, 0, 16) : 0;
        if (col) n = atoi(col + 1);
        if (r >= 3 && r <= 10) {
            ga_t a = ga_of(c->gpr[r]) + off;
            fprintf(stderr, "[hooklog]   *r%d:", r);
            for (k = 0; k < n && k < 64 && mem_mapped(a + 4u * (u32)k, 4); k++)
                fprintf(stderr, " %08x", ld32(a + 4u * (u32)k));
            fprintf(stderr, "\n");
        }
    }
    { /* PPCX_HOOKDEREF=image:offset,...: the word there, and the words it points to (two levels) */
        const char *pk = getenv("PPCX_HOOKDEREF");
        while (pk && *pk) {
            char im[64];
            const char *col = strchr(pk, ':'), *com = strchr(pk, ',');
            u32 a;
            ga_t v1 = 0, v2 = 0;
            u32 v3 = 0;
            if (!col) break;
            snprintf(im, sizeof im, "%.*s", (int)(col - pk), pk);
            a = guest_image_text(im) + (u32)strtoul(col + 1, 0, 16);
            if (mem_mapped(a, 4)) {
                v1 = ldp(a);
                if (mem_mapped(v1, 4)) {
                    v2 = ldp(v1);
                    if (mem_mapped(v2, 4)) v3 = ldp(v2);
                }
            }
            fprintf(stderr, "[hooklog]   %s: %08x -> %08llx -> %08llx -> %08x\n", im, a, (u64)v1, (u64)v2, v3);
            pk = com ? com + 1 : 0;
        }
    }
}

static void hooklog_ret(cpu_t *c, ga_t a0) {
    fprintf(stderr, "[hooklog %.3f t%x] %s(%08llx) -> %08x\n", hl_now(), c->thread_port, t_cur->sym + 1, (u64)a0,
        (u32)c->gpr[3]);
    if (getenv("PPCX_HOOKFP") && atoi(getenv("PPCX_HOOKFP")) == 14) { /* (the non-volatile FPRs after the call) */
        double v;
        int j, o;
        char b[512];
        o = snprintf(b, sizeof b, "[hooklog]   t%x after, f14-f31:", c->thread_port);
        for (j = 14; j < 32; j++) {
            memcpy(&v, &c->fpr[j], 8);
            o += snprintf(b + o, sizeof b - (size_t)o, " %g", v);
        }
        fprintf(stderr, "%s\n", b);
    }
    /* PPCX_HOOKMEMRET=n (or r:n): n words at the first argument (or register r at entry), after the call */
    if (getenv("PPCX_HOOKMEMRET")) {
        const char *e = getenv("PPCX_HOOKMEMRET"), *col = strchr(e, ':');
        int r = col ? atoi(e) : 3, n = atoi(col ? col + 1 : e), k;
        ga_t p = r == 3 ? a0 : (r >= 4 && r <= 10 ? t_hlargs[r - 3] : 0);
        fprintf(stderr, "[hooklog]   after, *r%d:", r);
        for (k = 0; k < n && k < 64 && mem_mapped(p + 4u * (u32)k, 4); k++)
            fprintf(stderr, " %08x", ld32(p + 4u * (u32)k));
        fprintf(stderr, "\n");
    }
}

/* Sets up the list of hooks: g_fixes, and those PPCX_HOOKLOG=LIB:SYMBOL,... asks for, which log each call. */
void guest_init(void) {
    const char *e = getenv("PPCX_HOOKLOG");
    int n = (int)(sizeof g_fixes / sizeof g_fixes[0]), k = 0;
    hook_def_t *d;
    char *s, *tok, *save;
    g_hook_defs = g_fixes;
    g_ndefs = n;
    if (!e || !(d = calloc((size_t)n + 64, sizeof *d)) || !(s = strdup(e))) return;
    for (tok = strtok_r(s, ",", &save); tok && k < 64; tok = strtok_r(0, ",", &save)) {
        char *col = strchr(tok, ':'), *sym;
        if (!col) continue;
        *col = 0;
        if (!(sym = malloc(strlen(col + 1) + 2))) continue;
        /* (an Objective-C method: as it is) */
        sprintf(sym, (col[1] == '-' || col[1] == '+') ? "%s" : "_%s", col + 1);
        /* (PPCX_HOOKNORET=1: calls only, the return address left alone - an exception unwinding through a
           frame whose return goes to the result logger finds no unwind information there and terminates) */
        d[k].lib = tok;
        d[k].sym = sym;
        d[k].fix = hooklog_fix;
        d[k].fixret = getenv("PPCX_HOOKNORET") ? 0 : hooklog_ret;
        k++;
    }
    /* (first: a function with a fix of its own is logged too, its fix runs after) */
    memcpy(d + k, g_fixes, sizeof g_fixes);
    g_hook_defs = d;
    g_ndefs = n + k;
    {
        const char *ha = getenv("PPCX_HOOKADDR");
        hook_def_t *d2;
        int j;
        if (!ha || !(d2 = calloc((size_t)g_ndefs + 16, sizeof *d2))) return;
        memcpy(d2, g_hook_defs, (size_t)g_ndefs * sizeof *d2);
        g_haddr_def0 = g_ndefs;
        for (j = 0; *ha && j < 16; j++) {
            char *e, *nm = malloc(16);
            u32 a = (u32)strtoul(ha, &e, 16);
            if (!nm || e == ha) break;
            snprintf(nm, 16, "_f%08x", a);
            d2[g_ndefs + j].lib = "@";
            d2[g_ndefs + j].sym = nm;
            d2[g_ndefs + j].fix = hooklog_fix;
            d2[g_ndefs + j].fixret = getenv("PPCX_HOOKNORET") ? 0 : hooklog_ret;
            g_haddr[j] = a;
            ha = *e == ',' ? e + 1 : e;
        }
        g_nhaddr = j;
        g_hook_defs = d2;
        g_ndefs += j;
    }
}

/* ================= CF objects across the boundary =================
   The guest has its own CoreFoundation: a native CF object is rebuilt with the guest's CF functions
   (strings, numbers, booleans, dates, data, URLs, arrays, dictionaries; anything else becomes NULL). */
enum {
    G_DICT_NEW,
    G_DICT_SET,
    G_ARR_NEW,
    G_ARR_ADD,
    G_NUM_NEW,
    G_STR_NEW,
    G_RELEASE,
    G_DKEYCB,
    G_DVALCB,
    G_ACB,
    G_TRUE,
    G_FALSE,
    G_DATE_NEW,
    G_NCF
};

static const char *g_cf_fn_names[G_NCF] = {"_CFDictionaryCreateMutable", "_CFDictionarySetValue",
    "_CFArrayCreateMutable", "_CFArrayAppendValue", "_CFNumberCreate", "_CFStringCreateWithCString", "_CFRelease",
    "_kCFTypeDictionaryKeyCallBacks", "_kCFTypeDictionaryValueCallBacks", "_kCFTypeArrayCallBacks", "_kCFBooleanTrue",
    "_kCFBooleanFalse", "_CFDateCreate"};
static u32 g_cf_fns[G_NCF];
static int g_cf_state;

static int gcf_load(void) {
    int i, st = 1; /* (g_cf_state last: another thread may ask meanwhile) */
    if (g_cf_state) return g_cf_state == 1;
    if (!guest_sym("CoreFoundation", "_CFRelease")) return 0; /* not loaded yet: try again later */
    for (i = 0; i < G_NCF; i++)
        if (!(g_cf_fns[i] = guest_sym("CoreFoundation", g_cf_fn_names[i]))) st = 2;
    __atomic_store_n(&g_cf_state, st, __ATOMIC_RELEASE);
    return st == 1;
}

static ga_t guest_cf_call(cpu_t *c, int f, int n, ga_t a0, ga_t a1, ga_t a2, u32 a3) {
    ga_t a[4] = {a0, a1, a2, a3};
    return guest_call(c, g_cf_fns[f], n, a);
}

void guest_cf_release(cpu_t *c, ga_t o) {
    if (o && gcf_load()) guest_cf_call(c, G_RELEASE, 1, o, 0, 0, 0);
}

/* A native string as a new guest one and the other way, by their UTF-16 characters: any length, any characters. The
   text goes through memory of its own, as guest_scratch holds 256 KB at most. */
ga_t guest_cfstring_from_utf16(cpu_t *c, CFStringRef s) {
    static u32 fnew;
    CFIndex n = CFStringGetLength(s), i;
    ga_t len = 2 * ga_of(n) + 2, b, r;
    UniChar *u;
    if (!fnew && !(fnew = guest_sym("CoreFoundation", "_CFStringCreateWithCharacters"))) return 0;
    if (n > 0x20000000 || !(u = malloc(len))) return 0;
    if (!(b = mem_alloc(0, len, MEM_ANYWHERE))) {
        free(u);
        return 0;
    }
    CFStringGetCharacters(s, CFRangeMake(0, n), u);
    for (i = 0; i < n; i++) st16(b + 2 * ga_of(i), u[i]);
    {
        ga_t a[3] = {0, b, ga_of(n)};
        r = guest_call(c, fnew, 3, a);
    }
    mem_free(b, len);
    free(u);
    return r;
}

CFStringRef guest_cfstring_to_utf16(cpu_t *c, ga_t gs) {
    static u32 flen, fget;
    ga_t n, i, len, b, a[4] = {gs, 0, 0, 0};
    UniChar *u;
    CFStringRef r;
    if (!flen) flen = guest_sym("CoreFoundation", "_CFStringGetLength");
    if (!fget) fget = guest_sym("CoreFoundation", "_CFStringGetCharacters");
    if (!gs || !flen || !fget || (n = guest_call(c, flen, 1, a)) > 0x20000000) return 0;
    len = 2 * n + 2;
    if (!(u = malloc(len))) return 0;
    if (!(b = mem_alloc(0, len, MEM_ANYWHERE))) {
        free(u);
        return 0;
    }
    /* (string, CFRange { 0, n }: two words, buffer) */
    a[2] = n;
    a[3] = b;
    guest_call(c, fget, 4, a);
    for (i = 0; i < n; i++) u[i] = ld16(b + 2 * i);
    r = CFStringCreateWithCharacters(0, u, (CFIndex)n);
    mem_free(b, len);
    free(u);
    return r;
}

ga_t ls_asn_from_native(cpu_t *c, CFTypeRef o);

/* A CF object of this Mac's as a new one of the guest's (strings, numbers, Booleans, data, dates, URLs, arrays,
   dictionaries); 0 for anything else. */
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o) {
    CFTypeID t;
    u32 m;
    ga_t r = 0;
    if (!o || !gcf_load()) return 0;
    t = CFGetTypeID(o);
    m = guest_scratch_mark();
    if (t == CFStringGetTypeID()) {
        char buf[4096];
        if (CFStringGetCString((CFStringRef)o, buf, sizeof buf, kCFStringEncodingUTF8))
            r = guest_cf_call(c, G_STR_NEW, 3, 0, guest_strdup(buf), 0x08000100u, 0);
        else
            r = guest_cfstring_from_utf16(c, (CFStringRef)o); /* (longer) */
    } else if (t == CFBooleanGetTypeID())
        r = ldp(g_cf_fns[o == kCFBooleanTrue ? G_TRUE : G_FALSE]);
    else if (t == CFNumberGetTypeID()) {
        u32 be = guest_scratch(8);
        if (CFNumberIsFloatType((CFNumberRef)o)) {
            double d;
            u64 u;
            CFNumberGetValue((CFNumberRef)o, kCFNumberFloat64Type, &d);
            memcpy(&u, &d, 8);
            st64(be, u);
            r = guest_cf_call(c, G_NUM_NEW, 3, 0, kCFNumberFloat64Type, be, 0);
        } else {
            long long v;
            CFNumberGetValue((CFNumberRef)o, kCFNumberSInt64Type, &v);
            st64(be, (u64)v);
            r = guest_cf_call(c, G_NUM_NEW, 3, 0, kCFNumberSInt64Type, be, 0);
        }
    } else if (t == CFDateGetTypeID()) {
        double d = CFDateGetAbsoluteTime((CFDateRef)o);
        u64 f1 = c->fpr[1];
        memcpy(&c->fpr[1], &d, 8);
        r = guest_cf_call(c, G_DATE_NEW, 1, 0, 0, 0, 0);
        c->fpr[1] = f1;
    } else if (t == CFArrayGetTypeID()) {
        CFIndex i, n = CFArrayGetCount((CFArrayRef)o);
        r = guest_cf_call(c, G_ARR_NEW, 3, 0, 0, g_cf_fns[G_ACB], 0);
        for (i = 0; r && i < n; i++) {
            ga_t gv = guest_cf_from_native(c, CFArrayGetValueAtIndex((CFArrayRef)o, i));
            if (gv) {
                guest_cf_call(c, G_ARR_ADD, 2, r, gv, 0, 0);
                guest_cf_call(c, G_RELEASE, 1, gv, 0, 0, 0);
            }
        }
    } else if (t == CFURLGetTypeID()) { /* (by its absolute string: file URLs as they are, paths of this Mac) */
        static u32 fstr, furl;
        CFURLRef ab = CFURLCopyAbsoluteURL((CFURLRef)o);
        char buf[4096];
        if (!fstr) {
            fstr = guest_sym("CoreFoundation", "_CFStringCreateWithCString");
            furl = guest_sym("CoreFoundation", "_CFURLCreateWithString");
        }
        if (ab && fstr && furl && CFStringGetCString(CFURLGetString(ab), buf, sizeof buf, kCFStringEncodingUTF8)) {
            ga_t a[3] = {0, guest_strdup(buf), 0x08000100u}, gs = guest_call(c, fstr, 3, a);
            if (gs) {
                ga_t b2[3] = {0, gs, 0};
                r = guest_call(c, furl, 3, b2);
                guest_cf_call(c, G_RELEASE, 1, gs, 0, 0, 0);
            }
        }
        if (ab) CFRelease(ab);
    } else if (t == CFDictionaryGetTypeID()) {
        CFIndex i, n = CFDictionaryGetCount((CFDictionaryRef)o);
        const void **k = malloc((size_t)n * 2 * sizeof(void *) + 1), **v = k + n;
        r = guest_cf_call(c, G_DICT_NEW, 4, 0, 0, g_cf_fns[G_DKEYCB], g_cf_fns[G_DVALCB]);
        CFDictionaryGetKeysAndValues((CFDictionaryRef)o, k, v);
        for (i = 0; r && i < n; i++) {
            ga_t gk = guest_cf_from_native(c, k[i]), gv = gk ? guest_cf_from_native(c, v[i]) : 0;
            if (gk && gv) guest_cf_call(c, G_DICT_SET, 3, r, gk, gv, 0);
            if (gk) guest_cf_call(c, G_RELEASE, 1, gk, 0, 0, 0);
            if (gv) guest_cf_call(c, G_RELEASE, 1, gv, 0, 0, 0);
        }
        free(k);
    } else if (t == CFDataGetTypeID()) {
        static u32 fdata;
        CFIndex n = CFDataGetLength((CFDataRef)o);
        ga_t b;
        if (!fdata) fdata = guest_sym("CoreFoundation", "_CFDataCreate");
        if (fdata && n >= 0 && n < 0x40000000 && (b = mem_alloc(0, ga_of(n) + 16, MEM_ANYWHERE))) {
            ga_t a[3] = {0, b, gint((u32)n)};
            mem_copyout(b, CFDataGetBytePtr((CFDataRef)o), (size_t)n);
            r = guest_call(c, fdata, 3, a);
            mem_free(b, ga_of(n) + 16);
        }
    } else
        r = ls_asn_from_native(c, o); /* (an application's LSASN: bridge.c) */
    guest_scratch_release(m);
    return r;
}

/* a guest CFString as a native one (NULL if not convertible) */
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs) {
    static u32 f;
    u32 m, b;
    ga_t a[4];
    char buf[4095];
    CFStringRef r = 0;
    if (!gs) return 0;
    if (!f) f = guest_sym("CoreFoundation", "_CFStringGetCString");
    if (!f) return 0;
    m = guest_scratch_mark();
    b = guest_scratch(sizeof buf);
    a[0] = gs;
    a[1] = b;
    a[2] = sizeof buf;
    a[3] = 0x08000100u;
    if (guest_call(c, f, 4, a) & 0xff) {
        mem_copyin(buf, b, sizeof buf);
        buf[sizeof buf - 1] = 0;
        r = CFStringCreateWithCString(0, buf, kCFStringEncodingUTF8);
    }
    guest_scratch_release(m);
    return r ? r : guest_cfstring_to_utf16(c, gs); /* (longer) */
}

/* a new guest dictionary (CFType callbacks) and setting one of its values */
ga_t guest_cf_dict_new(cpu_t *c) {
    return gcf_load() ? guest_cf_call(c, G_DICT_NEW, 4, 0, 0, g_cf_fns[G_DKEYCB], g_cf_fns[G_DVALCB]) : 0;
}

void guest_cf_dict_set(cpu_t *c, ga_t d, ga_t k, ga_t v) {
    if (gcf_load() && d && k && v) guest_cf_call(c, G_DICT_SET, 3, d, k, v, 0);
}

ga_t guest_cf_str(cpu_t *c, const char *s) {
    u32 m = guest_scratch_mark();
    ga_t r = gcf_load() ? guest_cf_call(c, G_STR_NEW, 3, 0, guest_strdup(s), 0x08000100u, 0) : 0;
    guest_scratch_release(m);
    return r;
}

ga_t guest_cf_bool(int v) {
    return gcf_load() ? ldp(g_cf_fns[v ? G_TRUE : G_FALSE]) : 0;
}
