/* hle.c - guest library functions done natively. When dyld maps a library listed here, the entry
   points named below are overwritten (in the guest's private copy) with a host call and a blr, so the
   call runs host code instead of interpreted PowerPC: faster, and the results are the host's, as
   under Rosetta, which also called the native libm for these.

   Host call numbers HLE_BASE + n (primary opcode 1, as the commpage's) select the function. */
#include "ppcx.h"
#include <math.h>
#include <fenv.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HLE_BASE 0x1000u
typedef double (*d1_t)(double);
typedef double (*d2_t)(double, double);
typedef float (*f1_t)(float);
typedef float (*f2_t)(float, float);

enum { K_D1, K_D2, K_F1, K_F2 };

static const struct {
    const char *name;
    int kind;
    void *fn;
} g_fns[] = {
    {"_sin", K_D1, (void *)sin},
    {"_cos", K_D1, (void *)cos},
    {"_tan", K_D1, (void *)tan},
    {"_asin", K_D1, (void *)asin},
    {"_acos", K_D1, (void *)acos},
    {"_atan", K_D1, (void *)atan},
    {"_sinh", K_D1, (void *)sinh},
    {"_cosh", K_D1, (void *)cosh},
    {"_tanh", K_D1, (void *)tanh},
    {"_asinh", K_D1, (void *)asinh},
    {"_acosh", K_D1, (void *)acosh},
    {"_atanh", K_D1, (void *)atanh},
    {"_exp", K_D1, (void *)exp},
    {"_exp2", K_D1, (void *)exp2},
    {"_expm1", K_D1, (void *)expm1},
    {"_log", K_D1, (void *)log},
    {"_log2", K_D1, (void *)log2},
    {"_log10", K_D1, (void *)log10},
    {"_log1p", K_D1, (void *)log1p},
    {"_cbrt", K_D1, (void *)cbrt},
    {"_erf", K_D1, (void *)erf},
    {"_erfc", K_D1, (void *)erfc},
    {"_atan2", K_D2, (void *)atan2},
    {"_pow", K_D2, (void *)pow},
    {"_hypot", K_D2, (void *)hypot},
    {"_fmod", K_D2, (void *)fmod},
    {"_sinf", K_F1, (void *)sinf},
    {"_cosf", K_F1, (void *)cosf},
    {"_tanf", K_F1, (void *)tanf},
    {"_asinf", K_F1, (void *)asinf},
    {"_acosf", K_F1, (void *)acosf},
    {"_atanf", K_F1, (void *)atanf},
    {"_expf", K_F1, (void *)expf},
    {"_logf", K_F1, (void *)logf},
    {"_log10f", K_F1, (void *)log10f},
    {"_atan2f", K_F2, (void *)atan2f},
    {"_powf", K_F2, (void *)powf},
    {"_hypotf", K_F2, (void *)hypotf},
    {"_fmodf", K_F2, (void *)fmodf},
};

#define NFNS (sizeof g_fns / sizeof g_fns[0])

/* the image (TEXT mapped at addr) of a library by its file name: patch what we do natively.
   lookup(name) gives a symbol's image-relative address, 0 if none */
void hle_patch(const char *file, ga_t addr, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    u32 k, n = 0;
    if (strcmp(file, "libSystem.B.dylib") && strcmp(file, "libSystem.B.dylib.prebridge") &&
        strcmp(file, "libmathCommon.A.dylib"))
        return;
    if (getenv("PPCX_NO_HLE")) return;
    for (k = 0; k < NFNS; k++) {
        u32 v = lookup(ctx, g_fns[k].name);
        if (!v) continue;
        st32(addr + v, 0x04000000u | HC_RET | (HLE_BASE + k)); /* host call, returning */
        n++;
    }
    TR(1, "[hle] %s: %u functions native\n", file, n);
}

/* /usr/lib/libgcc_s.1.dylib is a link to libSystem on 10.6, and most programs load it first: dyld then lists libSystem
   under the link's name. Snow Leopard's shared cache has it under its own, and dyld's loader for the newer library
   format corrects the name; its older one, for the PowerPC libraries, does not (a real Mac with DYLD_SHARED_REGION=avoid
   shows it too). Adobe's licensing library looks for "/usr/lib/" + "/libSystem.", found none and called a null pointer
   (Photoshop CS4 hung after its license page). ImageLoader::setPath starts with a host call that corrects the name.
   dyld: its Mach-O header in guest memory; fd, off: its file and the PowerPC slice there. */
#define HLE_SETPATH (HLE_BASE + NFNS)
#define GCC_S "/usr/lib/libgcc_s.1.dylib"
static ga_t g_libsystem; /* dyld's own "/usr/lib/libSystem.B.dylib" */

void hle_dyld(ga_t dyld, int fd, u32 off) {
    static const char name[] = "/usr/lib/libSystem.B.dylib";
    extern char g_root[];
    char p[1100], to[64];
    ssize_t n;
    const u8 *s;
    u32 v;
    snprintf(p, sizeof p, "%s" GCC_S, g_root);
    if (WSZ != 4 || (n = readlink(p, to, sizeof to)) < 10 || memcmp(to, "libSystem.", 10)) return;
    v = sys_macho_sym(fd, off, "__ZN11ImageLoader7setPathEPKc");
    if (!v || ld32(dyld + v) != 0x7c0802a6u || !mem_mapped(dyld, 0x3e000)) return; /* (mflr r0) */
    if (!(s = memmem(GPTR(dyld), 0x3e000, name, sizeof name))) return;
    g_libsystem = dyld + (ga_t)(s - (const u8 *)GPTR(dyld));
    st32(dyld + v, 0x04000000u | HLE_SETPATH);
}

int hle_call(cpu_t *c, u32 n) {
    double a, b;
    float fa, fb;
    u32 k = n - HLE_BASE;
    if (n == HLE_SETPATH) {
        if (!strcmp(GPTR(c->gpr[4]), GCC_S)) c->gpr[4] = g_libsystem;
        c->gpr[0] = c->lr; /* (the instruction replaced) */
        return 0;
    }
    if (n < HLE_BASE || k >= NFNS) return -1;
    memcpy(&a, &c->fpr[1], 8);
    memcpy(&b, &c->fpr[2], 8);
    fa = (float)a;
    fb = (float)b;
    { /* the guest's rounding, not whatever an interpreted op left on this host thread (modf's toward-zero
         stayed, and exp(1e4) came back DBL_MAX instead of inf); back to nearest after */
        static const int m[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD};
        if (fegetround() != m[c->fpscr & 3]) fesetround(m[c->fpscr & 3]);
    }
    switch (g_fns[k].kind) {
    case K_D1: a = ((d1_t)g_fns[k].fn)(a); break;
    case K_D2: a = ((d2_t)g_fns[k].fn)(a, b); break;
    case K_F1: a = (double)((f1_t)g_fns[k].fn)(fa); break;
    case K_F2: a = (double)((f2_t)g_fns[k].fn)(fa, fb); break;
    }
    memcpy(&c->fpr[1], &a, 8);
    if (c->fpscr & 3) fesetround(FE_TONEAREST);
    return 0;
}
