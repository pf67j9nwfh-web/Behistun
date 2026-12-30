/* cpu.c - the PowerPC interpreter: the 32-bit user instruction set of a G4 (7400) as Rosetta 1 ran
   it - integer, branch, condition register, load/store (big-endian), floating point. AltiVec:
   altivec.c. It is the reference for the JIT (jit.c), which
   leaves it the rare instructions and everything with PPCX_JIT=0.

   Encodings from the PowerPC Microprocessor Family Programming Environments manual (QEMU's
   target/ppc/translate.c and Dolphin's Interpreter were used as references; no code from either). */
#include "ppcx.h"
#include <fcntl.h>
#include <unistd.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <math.h>
#include <fenv.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>
#include <setjmp.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>

int altivec_exec(cpu_t *c, u32 insn); /* altivec.c: opcode 4 and the vector load/stores */
int altivec_ldst(cpu_t *c, u32 insn, u32 xo);

#define RD ((insn >> 21) & 31)
#define RS RD
#define RA ((insn >> 16) & 31)
#define RB ((insn >> 11) & 31)
#define RC ((insn >> 6) & 31)
#define SIMM ((s32)(int16_t)(insn & 0xffff))
#define UIMM (insn & 0xffff)
#define RCBIT (insn & 1)
#define G(n) (c->gpr[n])
#define RA0 (RA ? G(RA) : 0)

#define XER_SO 0x80000000u
#define XER_OV 0x40000000u
#define XER_CA 0x20000000u

/* Guest page zero (0-0xfff, __PAGEZERO) faults, as on 10.6: the host's 16 KB pages put it in the same
   host page as the program's first code page (0x1000), so the interpreter's loads and stores check. */
static void pz_fault(reg_t a);
#ifdef PPCX64
/* (a 64-bit guest: any address that is not one of its own - 0 to 4 GB but where things are, bogus high words) */
#define PZ(a)                                                         \
    do {                                                              \
        if (__builtin_expect(canon(ga_of(a)) != (a), 0)) pz_fault(a); \
    } while (0)
#define IFETCH(pc) rld32(pc)
#else
#define PZ(a)                                                                \
    do {                                                                     \
        if (__builtin_expect((u32)(a) < 0x1000u, 0) && !g_blue) pz_fault(a); \
    } while (0)
#define IFETCH(pc) ld32(pc)
#endif
static inline u32 rld32(u32 a) {
    return ld32(a);
}

static inline u32 cld32(reg_t a) {
    PZ(a);
    return ld32(a);
}

static inline u16 cld16(reg_t a) {
    PZ(a);
    return ld16(a);
}

static inline u8 cld8(reg_t a) {
    PZ(a);
    return ld8(a);
}

static inline u64 cld64(reg_t a) {
    PZ(a);
    return ld64(a);
}

static inline void cst32(reg_t a, u32 v) {
    PZ(a);
    st32(a, v);
}

static inline void cst16(reg_t a, u16 v) {
    PZ(a);
    st16(a, v);
}

static inline void cst8(reg_t a, u8 v) {
    PZ(a);
    st8(a, v);
}

static inline void cst64(reg_t a, u64 v) {
    PZ(a);
    st64(a, v);
}

#define ld32 cld32
#define ld16 cld16
#define ld8 cld8
#define ld64 cld64
#define st32 cst32
#define st16 cst16
#define st8 cst8
#define st64 cst64

static inline u32 rotl(u32 v, u32 n) {
    n &= 31;
    return n ? (v << n) | (v >> (32 - n)) : v;
}

static inline u32 mask(u32 mb, u32 me) {
    u32 m1 = 0xffffffffu >> mb, m2 = me == 31 ? 0xffffffffu : ~(0xffffffffu >> (me + 1));
    return mb <= me ? (m1 & m2) : (m1 | m2);
}

/* rlwinm and its kind: on a 64-bit processor the rotated word stands in both halves, and a mask that wraps
   (mb > me) takes the whole upper half */
#ifdef PPCX64
static inline u64 rotw(reg_t v, u32 n) {
    u64 w = rotl((u32)v, n);
    return w << 32 | w;
}

static inline u64 maskw(u32 mb, u32 me) {
    return (mb > me ? 0xffffffff00000000ull : 0) | mask(mb, me);
}

static inline u64 rotl64(u64 v, u32 n) {
    n &= 63;
    return n ? v << n | v >> (64 - n) : v;
}

static inline u64 mask64(u32 mb, u32 me) {
    u64 m1 = ~0ull >> mb, m2 = me == 63 ? ~0ull : ~(~0ull >> (me + 1));
    return mb <= me ? m1 & m2 : m1 | m2;
}

#define CMP64 (insn & 0x00200000u) /* cmp's L bit: whole registers */
#else
#define rotw rotl
#define maskw mask
#define CMP64 0
#endif
#define SB ((int)sizeof(reg_t) * 8 - 1) /* a register's sign bit */
#define SI ((reg_t)(sreg_t)SIMM)

/* The low word, sign-extended to a register. */
static inline reg_t sxw(u32 v) {
    return (reg_t)(sreg_t)(s32)v;
}

static inline void set_crf(cpu_t *c, int f, u32 v4) {
    int sh = 28 - 4 * f;
    c->cr = (c->cr & ~(0xfu << sh)) | ((v4 & 0xf) << sh);
}

static inline u32 get_crbit(cpu_t *c, int b) {
    return (c->cr >> (31 - b)) & 1;
}

static inline void set_crbit(cpu_t *c, int b, u32 v) {
    if (v)
        c->cr |= 1u << (31 - b);
    else
        c->cr &= ~(1u << (31 - b));
}

static inline void set_cr0(cpu_t *c, reg_t r) {
    sreg_t s = (sreg_t)r;
    set_crf(c, 0, (s < 0 ? 8 : s > 0 ? 4 : 2) | ((c->xer & XER_SO) ? 1 : 0));
}

static inline void set_ca(cpu_t *c, int ca) {
    if (ca)
        c->xer |= XER_CA;
    else
        c->xer &= ~XER_CA;
}

static inline void set_ov(cpu_t *c, int ov) {
    if (ov)
        c->xer |= XER_OV | XER_SO;
    else
        c->xer &= ~XER_OV;
}

/* ---------------- floating point ---------------- */
typedef union {
    u64 u;
    double d;
} fu;

/* Floating-point register n as a double. */
static inline double FD(cpu_t *c, int n) {
    fu x;
    x.u = c->fpr[n];
    return x.d;
}

static inline void SETFD(cpu_t *c, int n, double d) {
    fu x;
    x.d = d;
    c->fpr[n] = x.u;
}

/* FPSCR bits (bit 0 = MSB) */
#define FP_FX 0x80000000u
#define FP_FEX 0x40000000u
#define FP_VX 0x20000000u
#define FP_OX 0x10000000u
#define FP_UX 0x08000000u
#define FP_ZX 0x04000000u
#define FP_XX 0x02000000u
#define FP_VXSNAN 0x01000000u
#define FP_VXISI 0x00800000u
#define FP_VXIDI 0x00400000u
#define FP_VXZDZ 0x00200000u
#define FP_VXIMZ 0x00100000u
#define FP_VXVC 0x00080000u
#define FP_FR 0x00040000u
#define FP_FI 0x00020000u
#define FP_FPRF 0x0001f000u
#define FP_VXSOFT 0x00000400u
#define FP_VXSQRT 0x00000200u
#define FP_VXCVI 0x00000100u
#define FP_VXALL (FP_VXSNAN | FP_VXISI | FP_VXIDI | FP_VXZDZ | FP_VXIMZ | FP_VXVC | FP_VXSOFT | FP_VXSQRT | FP_VXCVI)

static void fp_set_round(u32 fpscr) {
    static const int m[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD};
    if (fpscr & 3)
        fesetround(m[fpscr & 3]);
    else if (fegetround() != FE_TONEAREST)
        fesetround(FE_TONEAREST);
}

int g_fp_g4;
static u32 fpcc_of(double d);

static u32 fprf_of(double d) {
    if (!g_fp_g4) return fpcc_of(d);
    /* C FL FG FE FU: quiet NaN 10001, -inf 01001, -norm 01000, -denorm 11000, -0 10010,
       +0 00010, +denorm 10100, +norm 00100, +inf 00101 */
    int s = signbit(d) != 0;
    switch (fpclassify(d)) {
    case FP_NAN: return 0x11;
    case FP_INFINITE: return s ? 0x09 : 0x05;
    case FP_ZERO: return s ? 0x12 : 0x02;
    case FP_SUBNORMAL: return s ? 0x18 : 0x14;
    default: return s ? 0x08 : 0x04;
    }
}

static inline int is_snan(u64 b) {
    return ((b >> 52) & 0x7ff) == 0x7ff && (b & 0xfffffffffffffull) && !(b & 0x8000000000000ull);
}

static void fp_exc(cpu_t *c, u32 bits) {
    u32 old = c->fpscr;
    c->fpscr |= bits;
    if (bits & FP_VXALL) c->fpscr |= FP_VX;
    if ((c->fpscr & ~old) & (FP_OX | FP_UX | FP_ZX | FP_XX | FP_VXALL)) c->fpscr |= FP_FX;
}

/* after an arithmetic op computed with host flags cleared: FPSCR exceptions, FR/FI, FPRF */
static void fp_finish(cpu_t *c, double r, int set_fprf) {
    int e = fetestexcept(FE_ALL_EXCEPT);
    u32 b = 0;
    if (e & FE_OVERFLOW) b |= FP_OX;
    if (e & FE_UNDERFLOW) b |= FP_UX;
    if (e & FE_DIVBYZERO) b |= FP_ZX;
    if (e & FE_INEXACT) {
        b |= FP_XX;
        if (g_fp_g4) c->fpscr |= FP_FI;
    } else
        c->fpscr &= ~(FP_FI | FP_FR);
    if (b) fp_exc(c, b);
    if (set_fprf) c->fpscr = (c->fpscr & ~FP_FPRF) | (fprf_of(r) << 12);
}

/* Rosetta-compatible FPSCR: FPRF is only the condition code (no class bit), FI/FR stay clear */
static u32 fpcc_of(double d) {
    return isnan(d) ? 1 : d < 0 ? 8 : d > 0 ? 4 : 2;
}

static void set_cr1_from_fpscr(cpu_t *c) {
    set_crf(c, 1, c->fpscr >> 28);
}

/* invalid-operation causes of a two-operand op (Inf-Inf, 0/0, Inf/Inf, Inf*0, SNaN) */
static int fp_invalid(cpu_t *c, int op, u64 a, u64 b, u64 cc) {
    fu A, B, C;
    u32 bits = 0;
    A.u = a;
    B.u = b;
    C.u = cc;
    if (is_snan(a) || is_snan(b) || (op == 'f' && is_snan(cc))) bits |= FP_VXSNAN;
    switch (op) {
    case '+':
        if (isinf(A.d) && isinf(B.d) && signbit(A.d) != signbit(B.d)) bits |= FP_VXISI;
        break;
    case '-':
        if (isinf(A.d) && isinf(B.d) && signbit(A.d) == signbit(B.d)) bits |= FP_VXISI;
        break;
    case '*':
        if ((isinf(A.d) && B.d == 0) || (isinf(B.d) && A.d == 0)) bits |= FP_VXIMZ;
        break;
    case '/':
        if (isinf(A.d) && isinf(B.d)) bits |= FP_VXIDI;
        if (A.d == 0 && B.d == 0) bits |= FP_VXZDZ;
        break;
    case 'f':
        if ((isinf(A.d) && C.d == 0) || (isinf(C.d) && A.d == 0)) bits |= FP_VXIMZ;
        break;
    }
    if (bits && g_fp_g4) fp_exc(c, bits); /* SL Rosetta reports none of these */
    return bits != 0;
}

static double to_single(double d) {
    return (double)(float)d;
}

/* a NaN result as the PowerPC makes it: the first NaN operand, quieted; else the default NaN */
static u64 nan_result(u64 a, u64 b, u64 cc, int n) {
    u64 ops[3] = {a, b, cc};
    int k;
    for (k = 0; k < n; k++) {
        u64 x = ops[k];
        if (((x >> 52) & 0x7ff) == 0x7ff && (x & 0xfffffffffffffull)) return x | 0x8000000000000ull;
    }
    return g_fp_g4 ? 0x7ff8000000000000ull : 0xfff8000000000000ull; /* Rosetta: the x86 default NaN */
}

/* Rosetta: an x86 SSE op; a NaN made from non-NaN operands is the x86 default NaN */
static double nan_operand_result(double r, double x, double y) {
    fu u;
    if (!isnan(r) || isnan(x) || isnan(y)) return r;
    u.u = 0xfff8000000000000ull;
    return u.d;
}

/* The arithmetic of opcodes 63 (double) and 59 (single): compares, conversions, moves, sums, products, the FPSCR
   instructions; results, exceptions and rounding as the PowerPC has them. */
static void fpu_exec(cpu_t *c, u32 insn, int single) {
    u32 xo10 = (insn >> 1) & 0x3ff, xo5 = (insn >> 1) & 31;
    int frt = RD, fra = RA, frb = RB, frc = RC;
    double a = FD(c, fra), b = FD(c, frb), cc = FD(c, frc), r = 0;
    int arith = 1, inval = 0;
    feclearexcept(FE_ALL_EXCEPT);
    fp_set_round(c->fpscr);
    if (!single) switch (xo10) { /* X-form */
        case 0:
        case 32: { /* fcmpu / fcmpo */
            u32 f = (insn >> 23) & 7, v;
            if (isnan(a) || isnan(b)) {
                v = 1;
                if (is_snan(c->fpr[fra]) || is_snan(c->fpr[frb]))
                    fp_exc(c, FP_VXSNAN | (xo10 == 32 ? FP_VXVC : 0));
                else if (xo10 == 32)
                    fp_exc(c, FP_VXVC);
            } else
                v = a < b ? 8 : a > b ? 4 : 2;
            set_crf(c, (int)f, v);
            c->fpscr = (c->fpscr & ~0xf000u) | (v << 12);
            return;
        }
        case 12: { /* frsp */
            u64 bb = c->fpr[frb];
            if (is_snan(bb)) {
                fp_exc(c, FP_VXSNAN);
                c->fpr[frt] = bb | 0x8000000000000ull;
                c->fpr[frt] &= 0xffffffffe0000000ull;
            } else {
                r = to_single(b);
                SETFD(c, frt, r);
            }
            fp_finish(c, FD(c, frt), 1);
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        case 14:
        case 15: { /* fctiw / fctiwz */
            s64 v;
            u32 res;
            /* Rosetta: cvt(t)sd2si; 0x80000000 for NaN/out of range, no VXCVI; XX if inexact */
            if (!g_fp_g4) {
                double t = xo10 == 15 ? trunc(b) : nearbyint(b);
                if (isnan(b) || t >= 2147483648.0 || t < -2147483648.0)
                    res = (!isnan(b) && t > 0) ? 0x7fffffffu : 0x80000000u;
                else {
                    res = (u32)(s32)t;
                    if (t != b) fp_exc(c, FP_XX);
                }
                c->fpr[frt] = res;
                c->fpscr = (c->fpscr & ~FP_FPRF) | ((res ? 4u : 2u) << 12);
                if (RCBIT) set_cr1_from_fpscr(c);
                return;
            }
            if (isnan(b)) {
                fp_exc(c, FP_VXCVI | (is_snan(c->fpr[frb]) ? FP_VXSNAN : 0));
                res = 0x80000000u;
            } else {
                double t = xo10 == 15 ? trunc(b) : nearbyint(b);
                if (t > 2147483647.0) {
                    res = 0x7fffffffu;
                    fp_exc(c, FP_VXCVI);
                } else if (t < -2147483648.0) {
                    res = 0x80000000u;
                    fp_exc(c, FP_VXCVI);
                } else {
                    v = (s64)t;
                    res = (u32)v;
                    if (t != b) {
                        fp_exc(c, FP_XX);
                        c->fpscr |= FP_FI;
                    } else
                        c->fpscr &= ~(FP_FI | FP_FR);
                }
            }
            c->fpr[frt] = 0xfff8000000000000ull | res; /* the 7400 puts 0xfff80000 in the high word */
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
#ifdef PPCX64
        case 814:
        case 815: { /* fctid / fctidz */
            double t = xo10 == 815 ? trunc(b) : nearbyint(b);
            s64 v;
            if (isnan(b) || t < -9223372036854775808.0) {
                v = INT64_MIN;
                fp_exc(c, FP_VXCVI);
            } else if (t >= 9223372036854775808.0) {
                v = INT64_MAX;
                fp_exc(c, FP_VXCVI);
            } else {
                v = (s64)t;
                if (t != b) fp_exc(c, FP_XX);
            }
            c->fpr[frt] = (u64)v;
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        /* fcfid */
        case 846:
            r = (double)(s64)c->fpr[frb];
            SETFD(c, frt, r);
            fp_finish(c, r, 1);
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
#endif
        /* fneg */
        case 40:
            c->fpr[frt] = c->fpr[frb] ^ 0x8000000000000000ull;
            arith = 0;
            break;
        /* fmr */
        case 72:
            c->fpr[frt] = c->fpr[frb];
            arith = 0;
            break;
        /* fnabs */
        case 136:
            c->fpr[frt] = c->fpr[frb] | 0x8000000000000000ull;
            arith = 0;
            break;
        /* fabs */
        case 264:
            c->fpr[frt] = c->fpr[frb] & 0x7fffffffffffffffull;
            arith = 0;
            break;
        case 38:
        case 70: { /* mtfsb1 / mtfsb0 */
            u32 bit = 0x80000000u >> RD;
            if (xo10 == 38) {
                if (!(c->fpscr & bit) && bit != FP_FEX && bit != FP_VX) {
                    c->fpscr |= bit;
                    if (bit & (FP_OX | FP_UX | FP_ZX | FP_XX | FP_VXALL)) c->fpscr |= FP_FX;
                }
                if (bit & FP_VXALL) c->fpscr |= FP_VX;
            } else
                c->fpscr &= ~bit;
            if (!(c->fpscr & FP_VXALL)) c->fpscr &= ~FP_VX;
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        case 64: { /* mcrfs */
            int bf = (insn >> 23) & 7, bfa = (insn >> 18) & 7;
            u32 v = (c->fpscr >> (28 - 4 * bfa)) & 0xf;
            set_crf(c, bf, v);
            c->fpscr &= ~((v << (28 - 4 * bfa)) & (0xf0000000u | FP_VXALL | 0x0ff00000u | 0x700u) & ~(FP_FEX | FP_VX));
            if (!(c->fpscr & FP_VXALL)) c->fpscr &= ~FP_VX;
            return;
        }
        case 134: { /* mtfsfi */
            int bf = (insn >> 23) & 7;
            u32 imm = (insn >> 12) & 0xf, sh = 28 - 4 * bf;
            c->fpscr = (c->fpscr & ~(0xfu << sh)) | (imm << sh);
            if (c->fpscr & FP_VXALL)
                c->fpscr |= FP_VX;
            else
                c->fpscr &= ~FP_VX;
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        /* mffs */
        case 583:
            c->fpr[frt] = 0xfff8000000000000ull | c->fpscr;
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        case 711: { /* mtfsf */
            u32 fm = (insn >> 17) & 0xff, v = (u32)c->fpr[frb], m = 0;
            int k;
            for (k = 0; k < 8; k++)
                if (fm & (0x80 >> k)) m |= 0xf0000000u >> (4 * k);
            c->fpscr = (c->fpscr & ~m) | (v & m);
            if (c->fpscr & FP_VXALL)
                c->fpscr |= FP_VX;
            else
                c->fpscr &= ~FP_VX;
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        default: goto aform;
        }
    if (!arith) {
        if (RCBIT) set_cr1_from_fpscr(c);
        return;
    }
aform:
    switch (xo5) {
    case 18:
        inval = fp_invalid(c, '/', c->fpr[fra], c->fpr[frb], 0);
        r = a / b;
        if (g_fp_g4) {
            if (b == 0 && !isnan(a) && !isinf(a) && a != 0) fp_exc(c, FP_ZX);
        }
        /* Rosetta: +0 dividend tested apart (ordered compare) */
        else if (c->fpr[fra] == 0) {
            if (b == 0) fp_exc(c, FP_VXZDZ);
        }
        /* otherwise the divisor is tested with ucomisd, so a NaN divisor counts as zero */
        else if (!(b < 0 || b > 0)) {
            if (!(a < 0 || a > 0))
                fp_exc(c, FP_VXZDZ);
            else
                fp_exc(c, FP_ZX);
        }
        break;
    case 20:
        inval = fp_invalid(c, '-', c->fpr[fra], c->fpr[frb], 0);
        r = a - b;
        break;
    case 21:
        inval = fp_invalid(c, '+', c->fpr[fra], c->fpr[frb], 0);
        r = a + b;
        break;
    case 22:
        if (b < 0) {
            if (g_fp_g4) fp_exc(c, FP_VXSQRT);
            inval = 1;
        }
        r = sqrt(b);
        break;
    /* fsel */
    case 23:
        r = (a >= 0.0) ? cc : b;
        c->fpr[frt] = (!isnan(a) && a >= 0.0) ? c->fpr[frc] : c->fpr[frb];
        if (RCBIT) set_cr1_from_fpscr(c);
        return;
    /* fres */
    case 24:
        r = 1.0 / b;
        if (b == 0) fp_exc(c, FP_ZX);
        break;
    case 25:
        inval = fp_invalid(c, '*', c->fpr[fra], c->fpr[frc], 0);
        r = a * cc;
        break;
    /* frsqrte */
    case 26:
        if (b < 0) {
            if (g_fp_g4) fp_exc(c, FP_VXSQRT);
            inval = 1;
        }
        r = 1.0 / sqrt(b);
        if (b == 0) fp_exc(c, FP_ZX);
        break;
    case 28:
    case 29:
    case 30:
    case 31:
        if (!g_fp_g4) {
            /* Rosetta's NaN and signed-zero rules, with a fused multiply-add: Rosetta itself kept the product
               in x87 extended precision, which libm's exact-product tricks (sin of large arguments...)
               depend on; a true fma does them exactly, as a G4 does (and differs from Rosetta only by an
               occasional double-rounding ulp). fnmsub is B - A*C (x - x is +0) and fnm* flip a NaN's sign.
               (Rosetta's interpreter, used for a block's first runs, leaves fnm* NaN signs alone; this follows
               its translated code, which is what runs from then on) */
            if (isnan(a) || isnan(cc) || isnan(b)) {
                fu x;
                x.u = nan_result(c->fpr[fra], c->fpr[frc], c->fpr[frb], 3);
                r = x.d;
            } else {
                r = xo5 == 30 ? fma(-a, cc, b) : fma(a, cc, (xo5 & 1) ? b : -b);
                r = nan_operand_result(r, 0, 0);
            }
            if ((xo5 == 31 || (xo5 == 30 && isnan(r)))) {
                fu x;
                x.d = r;
                x.u ^= 0x8000000000000000ull;
                r = x.d;
            }
            if (single) r = to_single(r);
            SETFD(c, frt, r);
            fp_finish(c, r, 1);
            if (RCBIT) set_cr1_from_fpscr(c);
            return;
        }
        inval = fp_invalid(c, 'f', c->fpr[fra], c->fpr[frb], c->fpr[frc]);
        switch (xo5) {
        /* fmsub */
        case 28: r = fma(a, cc, -b); break;
        /* fmadd */
        case 29: r = fma(a, cc, b); break;
        /* fnmsub */
        case 30: r = -fma(a, cc, -b); break;
        /* fnmadd */
        default: r = -fma(a, cc, b); break;
        }
        break;
    default: fatal(c, "unknown FP instruction %08x (op %d xo %u)", insn, single ? 59 : 63, xo10);
    }
    if (isnan(r)) {
        fu x;
        x.u = (xo5 >= 28 || xo5 == 25)
                  ? nan_result(c->fpr[fra], c->fpr[frc], c->fpr[frb], xo5 == 25 ? 2 : 3)
                  : nan_result(c->fpr[fra], c->fpr[frb], 0, xo5 == 22 || xo5 == 26 || xo5 == 24 ? 0 : 2);
        if (xo5 == 22 || xo5 == 26 || xo5 == 24) x.u = nan_result(c->fpr[frb], 0, 0, 1);
        if (xo5 >= 28 && xo5 <= 31 && !inval && (xo5 & 2)) x.u ^= 0; /* fnm*: NaN keeps its sign */
        r = x.d;
    }
    if (single) r = to_single(r);
    SETFD(c, frt, r);
    fp_finish(c, r, 1);
    (void)inval;
    if (RCBIT) set_cr1_from_fpscr(c);
}

/* ---------------- loads and stores helpers ---------------- */
static inline u32 double_bits_to_single(u64 d) { /* stfs: double bits to single bits */
    fu x;
    float f;
    u32 s;
    x.u = d;
    if (((d >> 52) & 0x7ff) == 0x7ff && (d & 0xfffffffffffffull)) /* NaN: keep payload's top bits */
        return (u32)((d >> 32) & 0x80000000u) | 0x7f800000u | (u32)((d >> 29) & 0x7fffff);
    f = (float)x.d;
    memcpy(&s, &f, 4);
    return s;
}

static inline u64 single_bits_to_double(u32 s) { /* lfs: single bits to double bits (exact) */
    fu x;
    float f;
    if ((s & 0x7f800000u) == 0x7f800000u && (s & 0x7fffff))
        return (u64)(s & 0x80000000u) << 32 | 0x7ff0000000000000ull | (u64)(s & 0x7fffff) << 29;
    memcpy(&f, &s, 4);
    x.d = f;
    return x.u;
}

static u64 timebase(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec; /* the guest's timebase runs at 1 GHz */
}

/* ---- synchronous guest signals: leave the instruction for the innermost run loop (sig.c delivers) ---- */
static __thread sigjmp_buf *t_run_loop_jmp; /* the innermost guest run loop */
static __thread volatile int t_in_host; /* in a host call: a fault is not the guest's */
static __thread int t_fault_signal;
static __thread u32 t_fcode, t_fault_exc;
static __thread reg_t t_faddr;
int sig_deliver(cpu_t *c, int s, u32 code, reg_t addr, u32 exc);
int sig_has_handler(int s);
void sig_check(cpu_t *c);
volatile u32 *sig_pending_word(void);
static int g_fatal_sig; /* the guest signal a fatal() reports, or 0 */
/* the Mach exception of a trap (EXC_SOFTWARE / EXC_BREAKPOINT) or a bad instruction */
static __thread int t_fault_mach_exc;
static __thread u32 t_minsn;
#define FX_EXC 0x10000
#define FX_AGAIN 0x20000 /* (no signal: go on at pc) */

/* EXC_BAD_INSTRUCTION: code 2 not an instruction, 3 a privileged one */
static void ill_exc(cpu_t *c, u32 code, u32 insn) {
    t_fault_mach_exc = 2;
    t_minsn = insn;
    t_fault_signal = SIGILL | FX_EXC;
    t_fcode = code;
    t_faddr = canon(c->pc);
    t_fault_exc = 0x700;
    siglongjmp(*t_run_loop_jmp, 1);
}

static void raise_guest(cpu_t *c, int s, u32 code, reg_t addr, u32 exc, const char *what, u32 insn) {
    if (s == SIGILL && t_run_loop_jmp && !t_in_host) ill_exc(c, 2, insn);
    if (t_run_loop_jmp && sig_has_handler(s)) {
        t_fault_signal = s;
        t_fcode = code;
        t_faddr = addr;
        t_fault_exc = exc;
        siglongjmp(*t_run_loop_jmp, 1);
    }
    {
        char w[128];
        const char *guest_where(u32, char *, int);
        g_fatal_sig = s;
        fatal(c, "%s %08x at %s", what, insn, guest_where(c->pc, w, sizeof w));
    }
}

static __thread cpu_t *t_cpu;

cpu_t *cpu_current(void) {
    return t_cpu;
}

/* a guest memory fault: to the run loop, which offers it to the guest's exception port (gexc.c) first */
static void fault_exc(int sig, reg_t a, u32 kcode) {
    t_fault_signal = sig | FX_EXC;
    t_fcode = kcode;
    t_faddr = a;
    t_fault_exc = 0x300;
    siglongjmp(*t_run_loop_jmp, 1);
}

/* (10.6 gave SIGBUS for an access to __PAGEZERO; SIGSEGV if only that is handled) */
static void pz_fault(reg_t a) {
    cpu_t *c = t_cpu;
    /* a branch to code made above 4 GB: to its place below, with the branch done again */
    if (WSZ == 8 && c && t_run_loop_jmp && !t_in_host && a >> 32) {
        u32 in = IFETCH(c->pc), xo = in >> 1 & 0x3ff, lo;
        if (in >> 26 == 19 && (xo == 16 || xo == 528) && !(a & 3) && (lo = mem_code_enter(ga_of(a)))) {
            if (xo == 528)
                c->ctr = lo;
            else {
                c->lr = lo;
                if (!(in & 1u << 23)) c->ctr++;
            }
            t_fault_signal = FX_AGAIN;
            siglongjmp(*t_run_loop_jmp, 1);
        }
    }
    if (c && t_run_loop_jmp && !t_in_host) fault_exc(SIGBUS, a, 1 /* KERN_INVALID_ADDRESS */);
    if (c && t_run_loop_jmp && sig_has_handler(SIGBUS)) {
        t_fault_signal = SIGBUS;
        t_fcode = 2;
        t_faddr = a;
        t_fault_exc = 0x300;
        siglongjmp(*t_run_loop_jmp, 1);
    }
    if (c && t_run_loop_jmp && sig_has_handler(SIGSEGV)) {
        t_fault_signal = SIGSEGV;
        t_fcode = 1;
        t_faddr = a;
        t_fault_exc = 0x300;
        siglongjmp(*t_run_loop_jmp, 1);
    }
    g_fatal_sig = SIGBUS;
    fatal(c, "guest SIGBUS at %08llx (page zero)", (unsigned long long)a);
}

static void trap_word(cpu_t *c, u32 insn) {
    /* to the run loop, which offers it to the guest's exception port first (10.6: EXC_SOFTWARE / EXC_PPC_TRAP, or
       EXC_BREAKPOINT for tw 31,0,0; the PowerPC Java VM's implicit checks are twi), then to its SIGTRAP handler */
    if (t_run_loop_jmp && !t_in_host) {
        t_fault_mach_exc = insn == 0x7FE00008u ? 6 : 5;
        t_minsn = insn;
        t_fault_signal = SIGTRAP | FX_EXC;
        t_fcode = 1;
        t_faddr = canon(c->pc);
        t_fault_exc = 0x700;
        siglongjmp(*t_run_loop_jmp, 1);
    }
    raise_guest(
        c, SIGTRAP, 1 /* TRAP_BRKPT */, canon(c->pc), 0x700, "trap instruction (tw/twi), no SIGTRAP handler:", insn);
}

/* Does this instruction write to memory? */
static int insn_stores(u32 insn) {
    u32 op = insn >> 26;
    if (op != 31)
        return (op >= 36 && op <= 39) || op == 44 || op == 45 || op == 47 || (op >= 52 && op <= 55) || op == 62;
    switch ((insn >> 1) & 0x3ff) {
    case 135:
    case 149:
    case 150:
    case 151:
    case 167:
    case 181:
    case 183:
    case 199:
    case 214:
    case 215:
    case 231:
    case 247:
    case 407:
    case 439:
    case 487:
    case 661:
    case 662:
    case 663:
    case 695:
    case 725:
    case 727:
    case 759:
    case 918:
    case 983:
    case 1014: return 1;
    }
    return 0;
}

/* as a real Mac's page tables had it: a page with no access isn't in them, so only a write to a read-only page is a
   protection fault. Classic goes by this: it fills its areas in at the first access, and refuses to write to a
   read-only one */
static u32 fault_dsisr(cpu_t *c) {
    ga_t bad;
    if (t_faddr == canon(c->pc) || !insn_stores(IFETCH(c->pc))) return 0x40000000;
    return mem_emu_allowed(ga_of(t_faddr), 1, 0, &bad) ? 0x0a000000 : 0x42000000;
}

/* the guest run loop until c->nest drops below depth (depth 0: until stop), with signals delivered */
int jit_on(void);
int jit_step(cpu_t *c);
int jit_fault_pc(u64 hp, u32 *gpc, const u64 *x, cpu_t *c);
void jit_invalidate(u32 a, u32 len);
/* PPCX_ICOUNT=1: how often each instruction the JIT leaves to the interpreter runs (not sc or hooks), printed with
   the profiler's report (PPCX_PROF) or at exit: what to translate next, by run count rather than by place */
#define NIC 8192

static struct {
    u32 pc;
    u32 pad;
    u64 n;
} g_icnt[NIC];

static int g_icnt_on = -1;

static void icount(u32 pc) {
    u32 i = (pc * 2654435761u) >> 19, k;
    for (k = 0; k < 64; k++, i = (i + 1) & (NIC - 1)) {
        u32 z = 0;
        if (g_icnt[i].pc == pc ||
            (!g_icnt[i].pc &&
                __atomic_compare_exchange_n(&g_icnt[i].pc, &z, pc, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) ||
            g_icnt[i].pc == pc) {
            __atomic_fetch_add(&g_icnt[i].n, 1, __ATOMIC_RELAXED);
            return;
        }
    }
}

/* PPCX_ICOUNT: at the end, the instructions the interpreter ran most often, with where they are. */
void jit_icount_report(void) {
    static int done;
    int i, j, n = 0;
    char w[128];
    const char *guest_where(u32 a, char *buf, int n);

    static struct {
        u32 pc;
        u64 n;
    } t[NIC];

    if (g_icnt_on <= 0 || done) return;
    done = 1;
    for (i = 0; i < NIC; i++)
        if (g_icnt[i].pc && g_icnt[i].n) {
            u32 op = mem_mapped(g_icnt[i].pc, 4) ? ld32(g_icnt[i].pc) >> 26 : 0;
            if (op != 17 && op != 1) {
                t[n].pc = g_icnt[i].pc;
                t[n].n = g_icnt[i].n;
                n++;
            }
        }
    for (i = 0; i < n && i < 30; i++)
        for (j = i + 1; j < n; j++)
            if (t[j].n > t[i].n) {
                u32 a = t[i].pc;
                u64 b = t[i].n;
                t[i] = t[j];
                t[j].pc = a;
                t[j].n = b;
            }
    fprintf(stderr, "[icount] %d places interpreted (not sc or hooks); the most run:\n", n);
    for (i = 0; i < n && i < 30; i++)
        fprintf(stderr, "[icount] %10llu  %08x  %s\n", (unsigned long long)t[i].n,
            mem_mapped(t[i].pc, 4) ? ld32(t[i].pc) : 0, guest_where(t[i].pc, w, sizeof w));
}

void jit_interp_one(cpu_t *c) {
    if (g_icnt_on) {
        if (g_icnt_on < 0) {
            g_icnt_on = getenv("PPCX_ICOUNT") != 0;
            if (g_icnt_on) atexit(jit_icount_report);
        }
        if (g_icnt_on) icount(c->pc);
    }
    cpu_step(c);
}

void jit_pz(cpu_t *c, reg_t ea) {
    (void)c;
    pz_fault(ea);
}

/* Runs guest code until its call returns to nesting level depth, and takes memory faults and signals to the guest's
   handlers. Everything the guest does goes through here. */
void cpu_run_until(cpu_t *c, int depth) {
    sigjmp_buf jb, *prev = t_run_loop_jmp;
    int ih = t_in_host;
    volatile u32 *pend = sig_pending_word();
    int isc = c->insc; /* (nested guest code inside a system call: not in it) */
    t_run_loop_jmp = &jb;
    t_in_host = 0;
    c->insc = 0;
    if (sigsetjmp(jb, 1)) {
        t_in_host = 0;
        if (t_fault_signal == FX_AGAIN) goto resumed;
        /* a memory fault: the guest's exception server, then its signal handler */
        if (t_fault_signal & FX_EXC) {
            int gexc_raise(cpu_t * c, int exc, u64 code0, u64 code1);
            int s = t_fault_signal & 0xffff;
            /* a trap: EXC_SOFTWARE (EXC_PPC_TRAP) or EXC_BREAKPOINT, subcode its pc; or EXC_BAD_INSTRUCTION */
            if (s == SIGTRAP || s == SIGILL) {
                c->exc_srr1 = s == SIGTRAP ? 0x20000 : t_fcode == 3 ? 0x40000 : 0x80000;
                c->exc_dar = c->exc_dsisr = 0;
                c->exc_vec = 7;
                if (gexc_raise(c, t_fault_mach_exc, t_fcode, canon(c->pc)) == 0) goto resumed;
                if (!sig_has_handler(s)) {
                    char w[128];
                    const char *guest_where(u32, char *, int);
                    g_fatal_sig = s;
                    fatal(c, "%s, no %s handler: %08x at %s",
                        s == SIGTRAP ? "trap instruction (tw/twi)" : "unknown instruction",
                        s == SIGTRAP ? "SIGTRAP" : "SIGILL", t_minsn, guest_where(c->pc, w, sizeof w));
                }
                t_fault_signal = s;
                t_fcode = 1;
                goto deliver;
            }
            c->exc_srr1 = 0;
            c->exc_dar = (u32)t_faddr;
            c->exc_dsisr = fault_dsisr(c);
            c->exc_vec = t_faddr == canon(c->pc) ? 4 : 3;
            if (gexc_raise(c, 1 /* EXC_BAD_ACCESS */, t_fcode, t_faddr) == 0) goto resumed;
            /* (as Leopard on a G5; 32-bit: always SIGBUS, as 10.6's Rosetta) */
            if (WSZ == 8) s = t_fcode == 1 /* KERN_INVALID_ADDRESS */ ? SIGSEGV : SIGBUS;
            if (!sig_has_handler(s) && s == SIGSEGV && sig_has_handler(SIGBUS)) s = SIGBUS;
            if (!sig_has_handler(s) && s == SIGBUS && sig_has_handler(SIGSEGV)) s = SIGSEGV;
            if (!sig_has_handler(s))
                g_fatal_sig = s, fatal(c, "guest %s at %08llx (%s)", s == SIGBUS ? "SIGBUS" : "SIGSEGV",
                                     (unsigned long long)t_faddr, t_faddr < 0x1000 ? "page zero" : "unmapped memory");
            t_fault_signal = s;
            t_fcode = s == SIGBUS && WSZ == 4 ? 2 : 1;
        }
    deliver:
        if (g_trace) {
            void cpu_backtrace(cpu_t *);
            char w[128];
            const char *guest_where(u32, char *, int);
            TR(1, "[sig] %d for a fault at %08llx, by %s, lr %08llx\n", t_fault_signal, (u64)t_faddr,
                guest_where(c->pc, w, sizeof w), (u64)c->lr);
            cpu_backtrace(c);
        }
        if (sig_deliver(c, t_fault_signal, t_fcode, t_faddr, t_fault_exc))
            g_fatal_sig = t_fault_signal, fatal(c, "guest signal %d at %08x (address %08llx) with no handler",
                                              t_fault_signal, c->pc, (unsigned long long)t_faddr);
    }
resumed: {
    int jit = jit_on() && g_trace < 2;
    while (depth == 0 || c->nest >= depth) {
        if (c->stop && !bb_stop(c)) break;
        if (*pend && depth && c->susp_req > 0) sig_park(c); /* (a thread_suspend: here too, at once) */
        /* (asynchronous signals only at the top level, not inside a host's call into the guest) */
        if (*pend && depth == 0) sig_check(c);
        if (__builtin_expect(c->sstep, 0)) {
            void dbg_stepped(cpu_t *);
            c->sstep = 0;
            cpu_step(c);
            dbg_stepped(c);
            continue;
        }
        if (jit && jit_step(c)) continue;
        cpu_step(c);
    }
}
    t_run_loop_jmp = prev;
    t_in_host = ih;
    c->insc = isc;
}

/* ---------------- opcode 31 ---------------- */
static int op31(cpu_t *c, u32 insn) {
    u32 xo = (insn >> 1) & 0x3ff, xo9 = xo & 0x1ff;
    reg_t a, b, r, ea;
    int oe = (insn >> 10) & 1;
    /* XO-form arithmetic (OE variants have bit 21 set) */
    switch (xo9) {
    /* add */
    case 266:
        a = G(RA);
        b = G(RB);
        r = a + b;
        G(RD) = r;
        if (oe) set_ov(c, (~(a ^ b) & (a ^ r)) >> SB);
        goto rc;
    /* addc */
    case 10:
        a = G(RA);
        b = G(RB);
        r = a + b;
        G(RD) = r;
        set_ca(c, r < a);
        if (oe) set_ov(c, (~(a ^ b) & (a ^ r)) >> SB);
        goto rc;
    /* adde */
    case 138:
        a = G(RA);
        b = G(RB);
        goto adde;
    /* addze */
    case 202:
        a = G(RA);
        b = 0;
        goto adde;
    /* addme */
    case 234:
        a = G(RA);
        b = ~(reg_t)0;
        goto adde;
    /* subf */
    case 40:
        a = G(RA);
        b = G(RB);
        r = b - a;
        G(RD) = r;
        if (oe) set_ov(c, ((a ^ b) & (b ^ r)) >> SB);
        goto rc;
    /* subfc */
    case 8:
        a = G(RA);
        b = G(RB);
        r = b - a;
        G(RD) = r;
        set_ca(c, b >= a);
        if (oe) set_ov(c, ((a ^ b) & (b ^ r)) >> SB);
        goto rc;
    /* subfe */
    case 136:
        a = ~G(RA);
        b = G(RB);
        goto adde;
    /* subfze */
    case 200:
        a = ~G(RA);
        b = 0;
        goto adde;
    /* subfme */
    case 232:
        a = ~G(RA);
        b = ~(reg_t)0;
        goto adde;
    adde: { /* a + b + CA */
        reg_t t;
        int c1 = __builtin_add_overflow(a, b, &t),
            c2 = __builtin_add_overflow(t, (reg_t)((c->xer & XER_CA) ? 1 : 0), &r);
        G(RD) = r;
        set_ca(c, c1 | c2);
        if (oe) set_ov(c, (~(a ^ b) & (a ^ r)) >> SB);
        goto rc;
    }
    /* neg */
    case 104:
        a = G(RA);
        r = -a;
        G(RD) = r;
        if (oe) set_ov(c, a == (reg_t)1 << SB);
        goto rc;
    /* mullw */
    case 235: {
        s64 p = (s64)(s32)G(RA) * (s32)G(RB);
        r = (reg_t)p;
        G(RD) = r;
        if (oe) set_ov(c, p != (s32)p);
        goto rc;
    }
    /* mulhw */
    case 75:
        r = (reg_t)(((s64)(s32)G(RA) * (s32)G(RB)) >> 32);
        G(RD) = r;
        goto rc;
    /* mulhwu */
    case 11:
        r = ga_of((((u64)(u32)G(RA) * (u32)G(RB)) >> 32));
        G(RD) = r;
        goto rc;
    /* divw */
    case 491: {
        s32 sa = (s32)G(RA), sb = (s32)G(RB);
        /* architecturally undefined; match SL Rosetta: x/0 = 0, INT_MIN/-1 = -1 */
        if (sb == 0 || (sa == (s32)0x80000000 && sb == -1)) {
            r = sb == 0 ? 0 : ~(reg_t)0;
            G(RD) = r;
            if (oe) set_ov(c, 1);
        } else {
            r = sxw((u32)(sa / sb));
            G(RD) = r;
            if (oe) set_ov(c, 0);
        }
        goto rc;
    }
    /* divwu */
    case 459:
        a = (u32)G(RA);
        b = (u32)G(RB);
        if (b == 0) {
            r = 0;
            G(RD) = r;
            if (oe) set_ov(c, 1);
        } else {
            r = a / b;
            G(RD) = r;
            if (oe) set_ov(c, 0);
        }
        goto rc;
#ifdef PPCX64
    /* mulld */
    case 233: {
        s64 p;
        int o = __builtin_mul_overflow((s64)G(RA), (s64)G(RB), &p);
        r = (u64)p;
        G(RD) = r;
        if (oe) set_ov(c, o);
        goto rc;
    }
    /* mulhd */
    case 73:
        r = (u64)(((__int128_t)(s64)G(RA) * (s64)G(RB)) >> 64);
        G(RD) = r;
        goto rc;
    /* mulhdu */
    case 9:
        r = (u64)(((__uint128_t)G(RA) * G(RB)) >> 64);
        G(RD) = r;
        goto rc;
    /* divd */
    case 489: {
        s64 sa = (s64)G(RA), sb = (s64)G(RB);
        int bad = sb == 0 || (sa == INT64_MIN && sb == -1);
        r = bad ? 0 : (u64)(sa / sb);
        G(RD) = r;
        if (oe) set_ov(c, bad);
        goto rc;
    }
    /* divdu */
    case 457:
        b = G(RB);
        r = b ? G(RA) / b : 0;
        G(RD) = r;
        if (oe) set_ov(c, !b);
        goto rc;
#endif
    }
    switch (xo) {
    case 0:
    case 32: { /* cmp / cmpl */
        int f = (insn >> 23) & 7;
        u32 v;
        a = G(RA);
        b = G(RB);
        if (!CMP64) {
            a = xo ? ga_of(a) : sxw((u32)a);
            b = xo ? ga_of(b) : sxw((u32)b);
        }
        if (xo == 0)
            v = (sreg_t)a<(sreg_t)b ? 8 : (sreg_t)a>(sreg_t) b ? 4 : 2;
        else
            v = a < b ? 8 : a > b ? 4 : 2;
        set_crf(c, f, v | ((c->xer & XER_SO) ? 1 : 0));
        return 0;
    }
    case 4: { /* tw */
        s32 sa = (s32)G(RA), sb = (s32)G(RB);
        u32 to = RD;
        if (((to & 16) && sa < sb) || ((to & 8) && sa > sb) || ((to & 4) && sa == sb) ||
            ((to & 2) && (u32)sa < (u32)sb) || ((to & 1) && (u32)sa > (u32)sb))
            trap_word(c, insn);
        return 0;
    }
#ifdef PPCX64
    case 68: { /* td */
        s64 sa = (s64)G(RA), sb = (s64)G(RB);
        u32 to = RD;
        if (((to & 16) && sa < sb) || ((to & 8) && sa > sb) || ((to & 4) && sa == sb) ||
            ((to & 2) && (u64)sa < (u64)sb) || ((to & 1) && (u64)sa > (u64)sb))
            trap_word(c, insn);
        return 0;
    }
    /* extsw */
    case 986:
        r = sxw((u32)G(RS));
        G(RA) = r;
        goto rca;
    /* cntlzd */
    case 58:
        r = G(RS) ? (u64)__builtin_clzll(G(RS)) : 64;
        G(RA) = r;
        goto rca;
    /* sld */
    case 27: {
        u32 n = G(RB) & 0x7f;
        r = n > 63 ? 0 : G(RS) << n;
        G(RA) = r;
        goto rca;
    }
    /* srd */
    case 539: {
        u32 n = G(RB) & 0x7f;
        r = n > 63 ? 0 : G(RS) >> n;
        G(RA) = r;
        goto rca;
    }
    case 794:
    case 826:
    case 827: { /* srad, sradi */
        u32 n = xo == 794 ? G(RB) & 0x7f : RB | (insn & 2) << 4;
        s64 s = (s64)G(RS);
        if (n > 63) {
            r = s < 0 ? ~0ull : 0;
            set_ca(c, s < 0);
        } else {
            r = (u64)(s >> n);
            set_ca(c, s < 0 && n && (G(RS) << (64 - n)));
        }
        G(RA) = r;
        goto rca;
    }
    /* ldx */
    case 21: G(RD) = ld64(RA0 + G(RB)); return 0;
    /* ldux */
    case 53:
        ea = G(RA) + G(RB);
        G(RD) = ld64(ea);
        G(RA) = ea;
        return 0;
    /* stdx */
    case 149: st64(RA0 + G(RB), G(RS)); return 0;
    /* stdux */
    case 181:
        ea = G(RA) + G(RB);
        st64(ea, G(RS));
        G(RA) = ea;
        return 0;
    /* lwax */
    case 341: G(RD) = sxw(ld32(RA0 + G(RB))); return 0;
    /* lwaux */
    case 373:
        ea = G(RA) + G(RB);
        G(RD) = sxw(ld32(ea));
        G(RA) = ea;
        return 0;
    /* ldarx */
    case 84:
        ea = RA0 + G(RB);
        c->resv = 2;
        c->resv_addr = ea;
        G(RD) = c->resv_val = ld64(ea);
        return 0;
    case 214: { /* stdcx. */
        int ok = 0;
        ea = RA0 + G(RB);
        if (c->resv == 2 && c->resv_addr == ea) {
            u64 expect = __builtin_bswap64(c->resv_val), nv = __builtin_bswap64(G(RS));
            ok = __atomic_compare_exchange_n((u64 *)GPTR(ea), &expect, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        }
        c->resv = 0;
        set_crf(c, 0, (ok ? 2 : 0) | ((c->xer & XER_SO) ? 1 : 0));
        return 0;
    }
#endif
    /* mfcr */
    case 19: G(RD) = c->cr; return 0;
    case 144: { /* mtcrf */
        u32 crm = (insn >> 12) & 0xff, m = 0;
        int k;
        for (k = 0; k < 8; k++)
            if (crm & (0x80 >> k)) m |= 0xf0000000u >> (4 * k);
        c->cr = (c->cr & ~m) | (G(RS) & m);
        return 0;
    }
    case 512: { /* mcrxr */
        set_crf(c, (insn >> 23) & 7, c->xer >> 28);
        c->xer &= 0x0fffffffu;
        return 0;
    }
    case 339:
    case 371: { /* mfspr / mftb */
        u32 spr = ((insn >> 16) & 31) | ((insn >> 6) & 0x3e0);
        switch (spr) {
        case 1: G(RD) = c->xer; break;
        case 8: G(RD) = c->lr; break;
        case 9: G(RD) = c->ctr; break;
        case 256: G(RD) = c->vrsave; break;
        case 268: G(RD) = (reg_t)timebase(); break;
        case 269: G(RD) = ga_of((timebase() >> 32)); break;
        /* SPRG3: the thread pointer */
        case 259:
        case 275: G(RD) = c->cthread; break;
        /* PVR: 7400 (a 64-bit program: a 970FX, the G5) */
        case 287: G(RD) = WSZ == 8 ? 0x003c0300 : 0x000c0209; break;
        default: fatal(c, "mfspr %u", spr);
        }
        return 0;
    }
    case 467: { /* mtspr */
        u32 spr = ((insn >> 16) & 31) | ((insn >> 6) & 0x3e0);
        switch (spr) {
        case 1: c->xer = G(RS) & 0xe000007fu; break;
        case 8: c->lr = G(RS); break;
        case 9: c->ctr = G(RS); break;
        case 256: c->vrsave = G(RS); break;
        default: fatal(c, "mtspr %u", spr);
        }
        return 0;
    }
    /* mfmsr (user: EE PR FP ME IR DR) */
    case 83: G(RD) = 0x0000d032; return 0;
    /* logical */
    /* and */
    case 28:
        r = G(RS) & G(RB);
        G(RA) = r;
        goto rca;
    /* andc */
    case 60:
        r = G(RS) & ~(ga_t)G(RB);
        G(RA) = r;
        goto rca;
    /* or */
    case 444:
        r = G(RS) | G(RB);
        G(RA) = r;
        goto rca;
    /* orc */
    case 412:
        r = G(RS) | ~G(RB);
        G(RA) = r;
        goto rca;
    /* xor */
    case 316:
        r = G(RS) ^ G(RB);
        G(RA) = r;
        goto rca;
    /* nand */
    case 476:
        r = ~(G(RS) & G(RB));
        G(RA) = r;
        goto rca;
    /* nor */
    case 124:
        r = ~(G(RS) | G(RB));
        G(RA) = r;
        goto rca;
    /* eqv */
    case 284:
        r = ~(G(RS) ^ G(RB));
        G(RA) = r;
        goto rca;
    /* extsb */
    case 954:
        r = (reg_t)(sreg_t)(int8_t)G(RS);
        G(RA) = r;
        goto rca;
    /* extsh */
    case 922:
        r = (reg_t)(sreg_t)(int16_t)G(RS);
        G(RA) = r;
        goto rca;
    /* cntlzw */
    case 26:
        r = (u32)G(RS) ? (u32)__builtin_clz((u32)G(RS)) : 32;
        G(RA) = r;
        goto rca;
    /* slw */
    case 24: {
        u32 n = G(RB) & 0x3f;
        r = n > 31 ? 0 : (u32)G(RS) << n;
        G(RA) = r;
        goto rca;
    }
    /* srw */
    case 536: {
        u32 n = G(RB) & 0x3f;
        r = n > 31 ? 0 : (u32)G(RS) >> n;
        G(RA) = r;
        goto rca;
    }
    /* sraw */
    case 792: {
        u32 n = G(RB) & 0x3f;
        s32 s = (s32)G(RS);
        if (n > 31) {
            r = s < 0 ? ~(reg_t)0 : 0;
            set_ca(c, s < 0);
        } else {
            r = sxw((u32)(s >> n));
            set_ca(c, s < 0 && n && ((u32)G(RS) << (32 - n)));
        }
        G(RA) = r;
        goto rca;
    }
    /* srawi */
    case 824: {
        u32 n = RB;
        s32 s = (s32)G(RS);
        r = sxw((u32)(s >> n));
        set_ca(c, s < 0 && n && ((u32)G(RS) << (32 - n)));
        G(RA) = r;
        goto rca;
    }
    /* loads and stores, indexed */
    /* lwzx */
    case 23: G(RD) = ld32(RA0 + G(RB)); return 0;
    /* lwzux */
    case 55:
        ea = G(RA) + G(RB);
        G(RD) = ld32(ea);
        G(RA) = ea;
        return 0;
    /* lbzx */
    case 87: G(RD) = ld8(RA0 + G(RB)); return 0;
    /* lbzux */
    case 119:
        ea = G(RA) + G(RB);
        G(RD) = ld8(ea);
        G(RA) = ea;
        return 0;
    /* lhzx */
    case 279: G(RD) = ld16(RA0 + G(RB)); return 0;
    /* lhzux */
    case 311:
        ea = G(RA) + G(RB);
        G(RD) = ld16(ea);
        G(RA) = ea;
        return 0;
    /* lhax */
    case 343: G(RD) = (reg_t)(sreg_t)(int16_t)ld16(RA0 + G(RB)); return 0;
    /* lhaux */
    case 375:
        ea = G(RA) + G(RB);
        G(RD) = (reg_t)(sreg_t)(int16_t)ld16(ea);
        G(RA) = ea;
        return 0;
    /* stwx */
    case 151: st32(RA0 + G(RB), G(RS)); return 0;
    /* stwux */
    case 183:
        ea = G(RA) + G(RB);
        st32(ea, G(RS));
        G(RA) = ea;
        return 0;
    /* stbx */
    case 215: st8(RA0 + G(RB), (u8)G(RS)); return 0;
    /* stbux */
    case 247:
        ea = G(RA) + G(RB);
        st8(ea, (u8)G(RS));
        G(RA) = ea;
        return 0;
    /* sthx */
    case 407: st16(RA0 + G(RB), (u16)G(RS)); return 0;
    /* sthux */
    case 439:
        ea = G(RA) + G(RB);
        st16(ea, (u16)G(RS));
        G(RA) = ea;
        return 0;
    /* lwbrx */
    case 534: G(RD) = __builtin_bswap32(ld32(RA0 + G(RB))); return 0;
    /* stwbrx */
    case 662: st32(RA0 + G(RB), __builtin_bswap32((u32)G(RS))); return 0;
    /* lhbrx */
    case 790: G(RD) = __builtin_bswap16(ld16(RA0 + G(RB))); return 0;
    /* sthbrx */
    case 918: st16(RA0 + G(RB), __builtin_bswap16((u16)G(RS))); return 0;
    case 20: { /* lwarx */
        ea = RA0 + G(RB);
        c->resv = 1;
        c->resv_addr = ea;
        c->resv_val = ld32(ea);
        G(RD) = c->resv_val;
        return 0;
    }
    case 150: { /* stwcx. */
        int ok = 0;
        ea = RA0 + G(RB);
        if (c->resv == 1 && c->resv_addr == ea) {
            u32 expect = __builtin_bswap32((u32)c->resv_val), nv = __builtin_bswap32((u32)G(RS));
            ok = __atomic_compare_exchange_n((u32 *)GPTR(ea), &expect, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        }
        c->resv = 0;
        set_crf(c, 0, (ok ? 2 : 0) | ((c->xer & XER_SO) ? 1 : 0));
        return 0;
    }
    /* lfsx */
    case 535: c->fpr[RD] = single_bits_to_double(ld32(RA0 + G(RB))); return 0;
    /* lfsux */
    case 567:
        ea = G(RA) + G(RB);
        c->fpr[RD] = single_bits_to_double(ld32(ea));
        G(RA) = ea;
        return 0;
    /* lfdx */
    case 599: c->fpr[RD] = ld64(RA0 + G(RB)); return 0;
    /* lfdux */
    case 631:
        ea = G(RA) + G(RB);
        c->fpr[RD] = ld64(ea);
        G(RA) = ea;
        return 0;
    /* stfsx */
    case 663: st32(RA0 + G(RB), double_bits_to_single(c->fpr[RS])); return 0;
    /* stfsux */
    case 695:
        ea = G(RA) + G(RB);
        st32(ea, double_bits_to_single(c->fpr[RS]));
        G(RA) = ea;
        return 0;
    /* stfdx */
    case 727: st64(RA0 + G(RB), c->fpr[RS]); return 0;
    /* stfdux */
    case 759:
        ea = G(RA) + G(RB);
        st64(ea, c->fpr[RS]);
        G(RA) = ea;
        return 0;
    /* stfiwx */
    case 983: st32(RA0 + G(RB), (u32)c->fpr[RS]); return 0;
    case 597:
    case 533: { /* lswi / lswx */
        u32 n = xo == 597 ? (RB ? RB : 32) : (c->xer & 0x7f), rr = RD - 1, k;
        ea = xo == 597 ? RA0 : RA0 + G(RB);
        for (k = 0; k < n; k++) {
            if ((k & 3) == 0) {
                rr = (rr + 1) & 31;
                G(rr) = 0;
            }
            G(rr) |= (u32)ld8(ea + k) << (24 - 8 * (k & 3));
        }
        return 0;
    }
    case 725:
    case 661: { /* stswi / stswx */
        u32 n = xo == 725 ? (RB ? RB : 32) : (c->xer & 0x7f), rr = RS - 1, k;
        ea = xo == 725 ? RA0 : RA0 + G(RB);
        for (k = 0; k < n; k++) {
            if ((k & 3) == 0) rr = (rr + 1) & 31;
            st8(ea + k, (u8)(G(rr) >> (24 - 8 * (k & 3))));
        }
        return 0;
    }
    case 1014: { /* dcbz (32 bytes, as Mac OS X had a G5 do it too; dcbzl: its 128) */
        u32 n = WSZ == 8 && (insn & 0x00200000u) ? 128 : 32;
        ea = (RA0 + G(RB)) & ~(reg_t)(n - 1);
        PZ(ea);
        memset(GPTR(ea), 0, n);
        return 0;
    }
    /* icbi: the code there may have changed */
    case 982: mem_code_changed(ga_of(RA0 + G(RB)) & ~(ga_t)31, 32); return 0;
    /* sync / lwsync, eieio: a barrier (jit.c) */
    case 598:
    case 854: __atomic_thread_fence(__ATOMIC_SEQ_CST); return 0;
    case 54:
    case 86:
    case 246:
    case 278:
    case 470: /* dcbst dcbf dcbtst dcbt dcbi */
    case 822:
    case 342:
    case 374: return 0; /* dss dst dstst */
    }
    /* AltiVec loads and stores live in opcode 31 too */
    if (altivec_ldst(c, insn, xo)) return 0;
    raise_guest(
        c, SIGILL, 1 /* ILL_ILLOPC */, canon(c->pc), 0x700, "unknown instruction (op 31), no SIGILL handler:", insn);
    (void)xo;
rc:
    if (RCBIT) set_cr0(c, r);
    return 0;
rca:
    if (RCBIT) set_cr0(c, r);
    return 0;
}

/* ---------------- opcode 19 ---------------- */
static int op19(cpu_t *c, u32 insn, u32 *npc) {
    u32 xo = (insn >> 1) & 0x3ff;
    u32 bo = RD, bi = RA, bt = RD, ba = RA, bb = RB;
    switch (xo) {
    case 16:
    case 528: { /* bclr / bcctr */
        int ctr_ok = 1, cond_ok;
        reg_t target = (xo == 16 ? c->lr : c->ctr) & ~(reg_t)3;
        if (xo == 16 && !(bo & 4)) {
            c->ctr--;
            ctr_ok = (c->ctr != 0) ^ ((bo >> 1) & 1);
        }
        cond_ok = (bo & 16) || (get_crbit(c, (int)bi) == ((bo >> 3) & 1));
        if (ctr_ok && cond_ok) {
#ifdef PPCX64
            /* (code is never above 4 GB but the program's: mem.c) ponytail: a call to a bad address faults at the
             * branch, not at the address */
            if (__builtin_expect(canon((u32)target) != target, 0)) pz_fault(target);
#endif
            *npc = (u32)target;
        }
        if (insn & 1) c->lr = canon(c->pc + 4);
        return 0;
    }
    /* mcrf */
    case 0: set_crf(c, (insn >> 23) & 7, (c->cr >> (28 - 4 * ((insn >> 18) & 7))) & 0xf); return 0;
    /* crand */
    case 257: set_crbit(c, (int)bt, get_crbit(c, (int)ba) & get_crbit(c, (int)bb)); return 0;
    /* cror */
    case 449: set_crbit(c, (int)bt, get_crbit(c, (int)ba) | get_crbit(c, (int)bb)); return 0;
    /* crxor */
    case 193: set_crbit(c, (int)bt, get_crbit(c, (int)ba) ^ get_crbit(c, (int)bb)); return 0;
    /* crnand */
    case 225: set_crbit(c, (int)bt, !(get_crbit(c, (int)ba) & get_crbit(c, (int)bb))); return 0;
    /* crnor */
    case 33: set_crbit(c, (int)bt, !(get_crbit(c, (int)ba) | get_crbit(c, (int)bb))); return 0;
    /* creqv */
    case 289: set_crbit(c, (int)bt, !(get_crbit(c, (int)ba) ^ get_crbit(c, (int)bb))); return 0;
    /* crandc */
    case 129: set_crbit(c, (int)bt, get_crbit(c, (int)ba) & !get_crbit(c, (int)bb)); return 0;
    /* crorc */
    case 417: set_crbit(c, (int)bt, get_crbit(c, (int)ba) | !get_crbit(c, (int)bb)); return 0;
    /* isync */
    case 150: __atomic_thread_fence(__ATOMIC_SEQ_CST); return 0;
    }
    raise_guest(c, SIGILL, 1, canon(c->pc), 0x700, "unknown instruction (op 19), no SIGILL handler:", insn);
    (void)xo;
    return 0;
}

/* ---------------- the main dispatch ---------------- */
/* PPCX_FLIGHT=hexaddr (with PPCX_JIT=0, the interpreter): every call (a branch with link: its target and where
   from) goes into a ring of each thread; the first time a thread reaches that address, its last calls are written
   to stderr, oldest first (PPCX_FLIGHT_N=n of them, 3000 by default) - what led to an error report, say */
#define FL_N 16384
static u32 g_flight_addr = 1;
static int g_flight_count = 3000;
static __thread u32 *t_flight_ring, t_flight_next;

static void flight_record(u32 to, u32 from) {
    if (!t_flight_ring && !(t_flight_ring = calloc(2 * FL_N, sizeof *t_flight_ring))) return;
    t_flight_ring[2 * (t_flight_next & (FL_N - 1))] = to;
    t_flight_ring[2 * (t_flight_next & (FL_N - 1)) + 1] = from;
    t_flight_next++;
}

static void flight_dump(cpu_t *c) {
    const char *guest_where(u32, char *, int);
    char w1[96], w2[96];
    u32 k, n = t_flight_next < (u32)g_flight_count ? t_flight_next : (u32)g_flight_count;
    fprintf(stderr, "[flight] %08x reached (thread %#x): the last %u calls, oldest first\n", c->pc, c->thread_port, n);
    for (k = t_flight_next - n; k != t_flight_next; k++) {
        u32 *e = t_flight_ring + 2 * (k & (FL_N - 1));
        fprintf(stderr, "[flight] %s <- %s\n", guest_where(e[0], w1, sizeof w1), guest_where(e[1], w2, sizeof w2));
    }
}

static int cpu_step1(cpu_t *c, u32 insn, u32 npc, u32 op);

/* Runs one instruction in the interpreter, with the diagnostics that look at each one. Not 0: stop. */
int cpu_step(cpu_t *c) {
    u32 insn = IFETCH(c->pc), npc = c->pc + 4, op = insn >> 26, r;
    if (c->bb && (r = (u32)bb_step(c, insn))) {
        if (r > 1) ill_exc(c, r == 2 ? 3 : 2, insn);
        return c->stop;
    }
    if (g_flight_addr) {
        if (g_flight_addr == 1) {
            const char *e = getenv("PPCX_FLIGHT");
            g_flight_addr = e ? (u32)strtoul(e, 0, 16) : 0;
            if (getenv("PPCX_FLIGHT_N")) g_flight_count = atoi(getenv("PPCX_FLIGHT_N"));
            if (g_flight_count > FL_N) g_flight_count = FL_N;
        }
        if (g_flight_addr && c->pc == g_flight_addr && t_flight_ring && t_flight_next) {
            static int once;
            if (!once) {
                once = 1;
                flight_dump(c);
            }
        }
    }
    {
        int fl_call =
            g_flight_addr && (insn & 1) &&
            (op == 18 || op == 16 || (op == 19 && (((insn >> 1) & 0x3ff) == 16 || ((insn >> 1) & 0x3ff) == 528)));
        u32 fl_from = c->pc;
        r = (u32)cpu_step1(c, insn, npc, op);
        if (fl_call && c->pc != fl_from + 4)
            flight_record(c->pc, fl_from); /* (a call taken: its target is the new pc) */
        return (int)r;
    }
}

/* One instruction by its primary opcode op; npc: the address after it. Not 0: stop. */
static int cpu_step1(cpu_t *c, u32 insn, u32 npc, u32 op) {
    reg_t ea, r;
    if (g_trace >= 3) fprintf(stderr, "%08x: %08x\n", c->pc, insn);
    switch (op) {
    case 1: /* host call (our commpage routines) */
    {
        u32 pc0 = c->pc, n = insn & 0x3ffffff;
        t_in_host = 1;
        commpage_call(c, n & ~HC_RET); /* (a blr follows, unless the call moved the pc itself) */
        t_in_host = 0;
        if (c->pc != pc0) {
            c->ninsn++;
            return 0;
        }
        /* the one-word form: returns itself */
        if (n & HC_RET) {
            c->pc = c->lr;
            c->ninsn++;
            return 0;
        }
    } break;
    case 3: { /* twi */
        s32 sa = (s32)G(RA), si = SIMM;
        u32 to = RD;
        if (((to & 16) && sa < si) || ((to & 8) && sa > si) || ((to & 4) && sa == si) ||
            ((to & 2) && (u32)sa < (u32)si) || ((to & 1) && (u32)sa > (u32)si))
            trap_word(c, insn);
        break;
    }
    case 4: altivec_exec(c, insn); break;
#ifdef PPCX64
    case 2: { /* tdi */
        s64 sa = (s64)G(RA), si = SIMM;
        u32 to = RD;
        if (((to & 16) && sa < si) || ((to & 8) && sa > si) || ((to & 4) && sa == si) ||
            ((to & 2) && (u64)sa < (u64)si) || ((to & 1) && (u64)sa > (u64)si))
            trap_word(c, insn);
        break;
    }
    case 30: { /* the 64-bit rotates */
        u32 xo = (insn >> 2) & 7, sh = RB | (insn & 2) << 4, mb = ((insn >> 6) & 31) | (insn & 32);
        u64 v = G(RS), m;
        switch (xo) {
        /* rldicl */
        case 0: r = rotl64(v, sh) & mask64(mb, 63); break;
        /* rldicr */
        case 1: r = rotl64(v, sh) & mask64(0, mb); break;
        /* rldic */
        case 2: r = rotl64(v, sh) & mask64(mb, 63 - sh); break;
        /* rldimi */
        case 3:
            m = mask64(mb, 63 - sh);
            r = (rotl64(v, sh) & m) | (G(RA) & ~(ga_t)m);
            break;
        /* rldcl, rldcr */
        default: r = rotl64(v, (u32)G(RB)) & ((insn & 2) ? mask64(0, mb) : mask64(mb, 63)); break;
        }
        G(RA) = r;
        if (RCBIT) set_cr0(c, r);
        break;
    }
    case 58: /* ld, ldu, lwa */
        ea = RA0 + (SI & ~(reg_t)3);
        if ((insn & 3) == 3)
            raise_guest(c, SIGILL, 1, canon(c->pc), 0x700, "unknown instruction (op 58), no SIGILL handler:", insn);
        G(RD) = (insn & 3) == 2 ? sxw(ld32(ea)) : ld64(ea);
        if ((insn & 3) == 1) G(RA) = ea;
        break;
    case 62:
        ea = RA0 + (SI & ~(reg_t)3); /* std, stdu */
        if (insn & 2)
            raise_guest(c, SIGILL, 1, canon(c->pc), 0x700, "unknown instruction (op 62), no SIGILL handler:", insn);
        st64(ea, G(RS));
        if (insn & 1) G(RA) = ea;
        break;
#endif
    /* mulli */
    case 7: G(RD) = G(RA) * SI; break;
    /* subfic */
    case 8: {
        reg_t a = G(RA);
        r = SI - a;
        set_ca(c, SI >= a);
        G(RD) = r;
        break;
    }
    /* cmpli */
    case 10: {
        reg_t a = CMP64 ? G(RA) : (u32)G(RA);
        u32 v = a < UIMM ? 8 : a > UIMM ? 4 : 2;
        set_crf(c, (insn >> 23) & 7, v | ((c->xer & XER_SO) ? 1 : 0));
        break;
    }
    /* cmpi */
    case 11: {
        sreg_t a = CMP64 ? (sreg_t)G(RA) : (sreg_t)(s32)G(RA);
        int v = a < SIMM ? 8 : a > SIMM ? 4 : 2;
        set_crf(c, (insn >> 23) & 7, (u32)v | ((c->xer & XER_SO) ? 1 : 0));
        break;
    }
    /* addic(.) */
    case 12:
    case 13: {
        reg_t a = G(RA);
        r = a + SI;
        set_ca(c, r < a);
        G(RD) = r;
        if (op == 13) set_cr0(c, r);
        break;
    }
    /* addi */
    case 14: G(RD) = RA0 + SI; break;
    /* addis */
    case 15: G(RD) = RA0 + sxw(UIMM << 16); break;
    case 16: { /* bc */
        u32 bo = RD, bi = RA;
        int ctr_ok = 1, cond_ok;
        if (!(bo & 4)) {
            c->ctr--;
            ctr_ok = (c->ctr != 0) ^ ((bo >> 1) & 1);
        }
        cond_ok = (bo & 16) || (get_crbit(c, (int)bi) == ((bo >> 3) & 1));
        if (insn & 1) c->lr = canon(c->pc + 4);
        if (ctr_ok && cond_ok) npc = ((insn & 2) ? 0 : c->pc) + (u32)(s32)(int16_t)(insn & 0xfffc);
        break;
    }
    /* sc: sys_call sets the pc */
    case 17: sys_call(c); return c->stop;
    case 18: { /* b */
        s32 li = (s32)(insn << 6) >> 6 & ~3;
        if (insn & 1) c->lr = canon(c->pc + 4);
        npc = (insn & 2) ? bb_ba(c->pc, (u32)li) : c->pc + (u32)li;
        break;
    }
    case 19: op19(c, insn, &npc); break;
    /* rlwimi */
    case 20: {
        reg_t m = maskw((insn >> 6) & 31, (insn >> 1) & 31);
        r = (rotw(G(RS), RB) & m) | (G(RA) & ~(ga_t)m);
        G(RA) = r;
        if (RCBIT) set_cr0(c, r);
        break;
    }
    /* rlwinm */
    case 21: {
        r = rotw(G(RS), RB) & maskw((insn >> 6) & 31, (insn >> 1) & 31);
        G(RA) = r;
        if (RCBIT) set_cr0(c, r);
        break;
    }
    /* rlwnm */
    case 23: {
        r = rotw(G(RS), G(RB) & 31) & maskw((insn >> 6) & 31, (insn >> 1) & 31);
        G(RA) = r;
        if (RCBIT) set_cr0(c, r);
        break;
    }
    /* ori */
    case 24: G(RA) = G(RS) | UIMM; break;
    /* oris */
    case 25: G(RA) = G(RS) | (UIMM << 16); break;
    /* xori */
    case 26: G(RA) = G(RS) ^ UIMM; break;
    /* xoris */
    case 27: G(RA) = G(RS) ^ (UIMM << 16); break;
    /* andi. */
    case 28:
        r = G(RS) & UIMM;
        G(RA) = r;
        set_cr0(c, r);
        break;
    /* andis. */
    case 29:
        r = G(RS) & (UIMM << 16);
        G(RA) = r;
        set_cr0(c, r);
        break;
    case 31: op31(c, insn); break;
    /* lwz */
    case 32: G(RD) = ld32(RA0 + SI); break;
    /* lwzu */
    case 33:
        ea = G(RA) + SI;
        G(RD) = ld32(ea);
        G(RA) = ea;
        break;
    /* lbz */
    case 34: G(RD) = ld8(RA0 + SI); break;
    /* lbzu */
    case 35:
        ea = G(RA) + SI;
        G(RD) = ld8(ea);
        G(RA) = ea;
        break;
    /* stw */
    case 36: st32(RA0 + SI, G(RS)); break;
    /* stwu */
    case 37:
        ea = G(RA) + SI;
        st32(ea, G(RS));
        G(RA) = ea;
        break;
    /* stb */
    case 38: st8(RA0 + SI, (u8)G(RS)); break;
    /* stbu */
    case 39:
        ea = G(RA) + SI;
        st8(ea, (u8)G(RS));
        G(RA) = ea;
        break;
    /* lhz */
    case 40: G(RD) = ld16(RA0 + SI); break;
    /* lhzu */
    case 41:
        ea = G(RA) + SI;
        G(RD) = ld16(ea);
        G(RA) = ea;
        break;
    /* lha */
    case 42: G(RD) = (reg_t)(sreg_t)(int16_t)ld16(RA0 + SI); break;
    /* lhau */
    case 43:
        ea = G(RA) + SI;
        G(RD) = (reg_t)(sreg_t)(int16_t)ld16(ea);
        G(RA) = ea;
        break;
    /* sth */
    case 44: st16(RA0 + SI, (u16)G(RS)); break;
    /* sthu */
    case 45:
        ea = G(RA) + SI;
        st16(ea, (u16)G(RS));
        G(RA) = ea;
        break;
    /* lmw */
    case 46: {
        u32 k;
        ea = RA0 + SI;
        for (k = RD; k < 32; k++, ea += 4) G(k) = ld32(ea);
        break;
    }
    /* stmw */
    case 47: {
        u32 k;
        ea = RA0 + SI;
        for (k = RS; k < 32; k++, ea += 4) st32(ea, G(k));
        break;
    }
    /* lfs */
    case 48: c->fpr[RD] = single_bits_to_double(ld32(RA0 + SI)); break;
    /* lfsu */
    case 49:
        ea = G(RA) + SI;
        c->fpr[RD] = single_bits_to_double(ld32(ea));
        G(RA) = ea;
        break;
    /* lfd */
    case 50: c->fpr[RD] = ld64(RA0 + SI); break;
    /* lfdu */
    case 51:
        ea = G(RA) + SI;
        c->fpr[RD] = ld64(ea);
        G(RA) = ea;
        break;
    /* stfs */
    case 52: st32(RA0 + SI, double_bits_to_single(c->fpr[RS])); break;
    /* stfsu */
    case 53:
        ea = G(RA) + SI;
        st32(ea, double_bits_to_single(c->fpr[RS]));
        G(RA) = ea;
        break;
    /* stfd */
    case 54: st64(RA0 + SI, c->fpr[RS]); break;
    /* stfdu */
    case 55:
        ea = G(RA) + SI;
        st64(ea, c->fpr[RS]);
        G(RA) = ea;
        break;
    /* the host thread rounds to nearest outside an interpreted FP op (the JIT's native ops and the host's own code
       - libm, printf - count on it): an op the guest made round another way (lrint, rint, exp's own mtfsf)
       left the host rounding toward zero, and exp(1e4) came out DBL_MAX instead of inf afterwards */
    case 59:
        fpu_exec(c, insn, 1);
        if (c->fpscr & 3) fesetround(FE_TONEAREST);
        break;
    case 63:
        fpu_exec(c, insn, 0);
        if (c->fpscr & 3) fesetround(FE_TONEAREST);
        break;
    default: raise_guest(c, SIGILL, 1, canon(c->pc), 0x700, "unknown instruction, no SIGILL handler:", insn);
    }
    c->pc = npc;
    c->ninsn++;
    return c->stop;
}

/* PPCX_WATCH=hex: report each arrival at that guest address (registers, and the strings r3..r6 name)
   PPCX_WATCHMEM=hex (with PPCX_JIT=0): report each instruction after which the word at that address is another one */
static u32 g_watch;
static ga_t g_watchmem;

/* the back chain: 0(r1) is the caller's frame, 8(frame) (64-bit: 16) the saved LR */
void cpu_backtrace(cpu_t *c) {
    ga_t sp = ga_of(c->gpr[1]);
    u32 k, a = (u32)c->lr;
    char where[256];
    fprintf(stderr, "backtrace:\n  %08x %s (lr)\n", a, sys_where(a, where, sizeof where));
    for (k = 0; k < 24 && sp && mem_mapped(sp, 12); k++) {
        sp = ldp(sp);
        if (!sp || !mem_mapped(sp + 2 * WSZ, WSZ)) break;
        a = ldp(sp + 2 * WSZ);
        fprintf(stderr, "  %08x %s\n", a, sys_where(a, where, sizeof where));
    }
}

static void watch_hit(cpu_t *c) {
    int k;
    char where[256];
    fprintf(stderr, "ppcx: at %08x %s, from %08x %s\n", c->pc, sys_where(c->pc, where, sizeof where), (u32)c->lr,
        sys_where((u32)c->lr, where + 128, 128));
    cpu_dump(c, stderr);
    cpu_backtrace(c);
    for (k = 3; k <= 6; k++) {
        ga_t p = ga_of(c->gpr[k]), q;
        if (p < GPAGE) continue;
        if (mem_mapped(p, 1) && ld8(p) >= 0x20 && ld8(p) < 0x7f)
            fprintf(stderr, "  r%d \"%.120s\"\n", k, (const char *)GPTR(p));
        else if (mem_mapped(p, 12) && (q = ld32(p + 8)) && mem_mapped(q, 1) && ld8(q) >= 0x20 && ld8(q) < 0x7f)
            fprintf(stderr, "  r%d CFSTR(\"%.120s\")\n", k, (const char *)GPTR(q));
    }
}

/* an access the guest allows, to a host page closed for a guard page beside it (mem.c mem_prot_fault 3), from a JIT
   block: the faulting arm64 load or store is done here, with its host page opened for it and closed again, and the
   block goes on after it - its registers, flags and cached state untouched. The JIT's forms: load / store
   register with a register offset, an unsigned or an unscaled immediate (W, X, H, B, sign-extending, S/D/Q). 0: not
   one of these (the caller opens the host page instead). */
static int emu_ldst(ucontext_t *u, ga_t *bad) {
    void mem_emu_open(u8 *, size_t), mem_emu_close(u8 *, size_t);
    u32 in = *(u32 *)(uintptr_t)u->uc_mcontext->__ss.__pc, size = in >> 30, v = (in >> 26) & 1, opc = (in >> 22) & 3,
        rn = (in >> 5) & 31, rt = in & 31;
    u64 base = rn == 31 ? u->uc_mcontext->__ss.__sp : u->uc_mcontext->__ss.__x[rn], off;
    int scale, n, load, sx = 0;
    u8 *h, buf[16];
    if (v) {
        scale = (opc & 2) ? 4 : (int)size;
        if ((opc & 2) && size) return 0;
        load = opc & 1;
    }
    /* (prfm) */
    else {
        scale = (int)size;
        if (opc == 2 && size == 3) {
            u->uc_mcontext->__ss.__pc += 4;
            return 1;
        }
        if (opc == 3 && size >= 2) return 0;
        load = opc != 0;
        sx = opc >= 2 ? (int)opc : 0;
    }
    if ((in & 0x3B200C00u) == 0x38200800u) { /* register offset */
        u32 rm = (in >> 16) & 31, opt = (in >> 13) & 7;
        u64 m = rm == 31 ? 0 : u->uc_mcontext->__ss.__x[rm];
        if (opt == 2)
            m = (u32)m;
        else if (opt == 6)
            m = (u64)(s64)(s32)(u32)m;
        else if (opt != 3 && opt != 7)
            return 0;
        off = m << (((in >> 12) & 1) ? scale : 0);
    } else if ((in & 0x3B000000u) == 0x39000000u)
        off = (u64)((in >> 10) & 0xfff) << scale; /* unsigned immediate */
    /* unscaled (ldur / stur) */
    else if ((in & 0x3B200C00u) == 0x38000000u)
        off = (u64)(s64)((s32)(in << 11) >> 23);
    else
        return 0;
    n = 1 << scale;
    h = (u8 *)(uintptr_t)(base + off);
    if (h < g_mem || h + n > g_mem + (1ull << SPAN_BITS)) return 0;
    if (!mem_emu_allowed((ga_t)(h - g_mem), (u32)n, !load, bad)) return 2; /* (running into the guard page itself) */
    mem_emu_open(h, (size_t)n);
    if (load)
        memcpy(buf, h, (size_t)n);
    else if (v)
        memcpy(h, &u->uc_mcontext->__ns.__v[rt], (size_t)n);
    else {
        u64 x = rt == 31 ? 0 : u->uc_mcontext->__ss.__x[rt];
        memcpy(h, &x, (size_t)n);
    }
    mem_emu_close(h, (size_t)n);
    if (load) {
        if (v) {
            __uint128_t q = 0;
            memcpy(&q, buf, (size_t)n);
            u->uc_mcontext->__ns.__v[rt] = q;
        } else if (rt != 31) {
            u64 x = 0;
            memcpy(&x, buf, (size_t)n);
            if (sx) {
                int sh = 64 - 8 * n;
                x = (u64)((s64)(x << sh) >> sh);
                if (sx == 3) x = (u32)x;
            }
            u->uc_mcontext->__ss.__x[rt] = x;
        }
    }
    {
        static int lg = -1;
        if (lg < 0) lg = getenv("PPCX_EMULOG") != 0;
        if (lg) {
            u64 x = 0;
            if (load)
                memcpy(&x, buf, (size_t)(n > 8 ? 8 : n));
            else if (!v)
                x = rt == 31 ? 0 : u->uc_mcontext->__ss.__x[rt];
            fprintf(stderr, "[emu] %s %d bytes at %08llx: %llx (insn %08x, thread %p)\n", load ? "load" : "store", n,
                (u64)(h - g_mem), (unsigned long long)x, in, (void *)pthread_self());
        }
    }
    u->uc_mcontext->__ss.__pc += 4;
    return 1;
}

static int spur_ok(ga_t ga) { /* (a fault to retry: at most 1000 times in a row at one address) */
    static __thread ga_t t_sga;
    static __thread u32 t_sn;
    if (ga != t_sga) t_sga = ga, t_sn = 0;
    return ++t_sn < 1000;
}

/* a host fault inside guest memory: the guest's signal (sig.c), or the end */
static void host_fault(int sig, siginfo_t *si, void *uc) {
    u8 *a = si->si_addr;
    /* a write to a window's store tracked for changes (cgs_win.h) */
    {
        int cgs_store_fault(ga_t);
        if (a >= g_mem && a < g_mem + (1ull << SPAN_BITS) && cgs_store_fault((ga_t)(a - g_mem))) return;
    }
    /* another thread's access to a page the guest protected */
    if (!t_cpu && a >= g_mem && a < g_mem + (1ull << SPAN_BITS)) {
        ga_t ga = (ga_t)(a - g_mem);
        int pf = mem_prot_fault(&ga, 0, 0);
        if (pf == 2 || (pf == 5 && spur_ok(ga))) return;
    }
    /* sent (kill, pthread_kill), not a fault */
    {
        void sig_host_sent(int);
        int sig_is_sent(int, siginfo_t *, void *);
        if (sig_is_sent(sig, si, uc) && !getenv("PPCX_NO_SENTFAULT")) {
            sig_host_sent(sig);
            return;
        }
    }
    if (t_cpu && a >= g_mem && a < g_mem + (1ull << SPAN_BITS)) {
        ga_t ga = (ga_t)(a - g_mem);
        u32 gpc;
        int precise = 0;
        u32 opc = t_cpu->pc;
        /* a load or store in a JIT block */
        if (uc && jit_fault_pc(((ucontext_t *)uc)->uc_mcontext->__ss.__pc, &gpc,
                      ((ucontext_t *)uc)->uc_mcontext->__ss.__x, t_cpu))
            t_cpu->pc = gpc, precise = 1;
        /* (a data abort's WnR) */
        {
            int wr = uc ? (int)((((ucontext_t *)uc)->uc_mcontext->__es.__esr >> 6) & 1) : 1;
            int pf = mem_prot_fault(&ga, t_run_loop_jmp && !t_in_host, wr); /* a page the guest protected (mem.c) */
            /* (stepped only from a JIT block, where the instruction and registers are known; an access the page
               allows from elsewhere - the interpreter, a host routine the guest called - opens the host page) */
            /* (PPCX_MPLOG2=1: each fault) */
            static int lg2 = -1;
            if (lg2 < 0) lg2 = getenv("PPCX_MPLOG2") != 0;
            if (lg2) {
                u64 hpc = uc ? ((ucontext_t *)uc)->uc_mcontext->__ss.__pc : 0;
                fprintf(stderr,
                    "[mprotect] fault %08llx pc %08x write %d precise %d in_host %d -> %d (host pc %#llx insn %08x far %#llx esr %#x)\n",
                    (u64)ga, t_cpu->pc, wr, precise, t_in_host, pf, (unsigned long long)hpc,
                    hpc ? *(u32 *)(uintptr_t)hpc : 0,
                    uc ? (unsigned long long)((ucontext_t *)uc)->uc_mcontext->__es.__far : 0,
                    uc ? (unsigned)((ucontext_t *)uc)->uc_mcontext->__es.__esr : 0);
            }
            static int noemu = -1;
            if (noemu < 0) noemu = getenv("PPCX_NO_GUARDEMU") != 0;
            if (pf == 3) {
                ga_t bad = 0;
                int er = precise && !noemu ? emu_ldst((ucontext_t *)uc, &bad) : 0;
                /* (done here, the host page closed again; the block goes on) */
                if (er == 1) {
                    t_cpu->pc = opc;
                    return;
                }
                if (er == 2) fault_exc(SIGBUS, canon(bad), 2 /* KERN_PROTECTION_FAILURE */);
                mem_prot_open(ga);
                return;
            }
            if (pf == 2) return; /* (ppcx's own access: opened again, done again) */
            if (pf == 5 && spur_ok(ga)) return;
            if (pf == 1) fault_exc(SIGBUS, canon(ga), 2 /* KERN_PROTECTION_FAILURE */);
            if (pf == 4) fault_exc(SIGBUS, canon(ga), 1 /* KERN_INVALID_ADDRESS */);
        }
        /* the guest's own access: its handler gets the signal (10.6 gave SIGBUS for unmapped addresses too) */
        if (t_run_loop_jmp && !t_in_host) fault_exc(sig, canon(ga), 1 /* KERN_INVALID_ADDRESS */);
        if (t_run_loop_jmp && !t_in_host && sig == SIGSEGV && sig_has_handler(SIGBUS)) {
            t_fault_signal = SIGBUS;
            t_fcode = 2;
            t_faddr = ga;
            t_fault_exc = 0x300;
            siglongjmp(*t_run_loop_jmp, 1);
        }
        g_fatal_sig = sig;
        fatal(t_cpu, "guest %s at %08llx (unmapped memory)%s", sig == SIGBUS ? "SIGBUS" : "SIGSEGV", (u64)ga,
            t_in_host ? " in a host call" : "");
    }
    { /* ppcx's own fault: where, for the report (then the default action) */
        static int once;
        void *bt[32];
        int nb;
        if (!once++) {
            ucontext_t *u = uc;
            fprintf(stderr, "ppcx: host %s at %p, pc %#llx lr %#llx, guest pc %08x lr %08x%s\n",
                sig == SIGBUS ? "SIGBUS" : "SIGSEGV", (void *)a, u ? (unsigned long long)u->uc_mcontext->__ss.__pc : 0,
                u ? (unsigned long long)u->uc_mcontext->__ss.__lr : 0, t_cpu ? t_cpu->pc : 0,
                t_cpu ? (u32)t_cpu->lr : 0, t_in_host ? " (in a host call)" : "");
            nb = backtrace(bt, 32);
            backtrace_symbols_fd(bt, nb, 2);
        }
    }
    signal(sig, SIG_DFL);
}

static void host_ill(int sig, siginfo_t *si, void *uc) {
    u64 pc = ((ucontext_t *)uc)->uc_mcontext->__ss.__pc;
    fprintf(stderr, "ppcx: host SIGILL at %#llx (word %08x), x16 %#llx, lr %#llx, guest pc %08x\n",
        (unsigned long long)pc, *(u32 *)(uintptr_t)pc,
        (unsigned long long)((ucontext_t *)uc)->uc_mcontext->__ss.__x[16],
        (unsigned long long)((ucontext_t *)uc)->uc_mcontext->__ss.__lr, t_cpu ? t_cpu->pc : 0);
    (void)sig;
    (void)si;
    _exit(132);
}

/* PPCX_TRACEPC=lo:hi (hex): each instruction executed in [lo, hi) and the registers it changed */

void trace_out(const char *f, ...) {
    char b[1500];
    va_list ap;
    int n;
    va_start(ap, f);
    n = vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    if (n > 0) write(2, b, n < (int)sizeof b ? (size_t)n : sizeof b - 1);
}

static u32 g_trace_pc_lo, g_trace_pc_hi;

static void trace_step(cpu_t *c) {
    cpu_t o = *c;
    u32 pc = c->pc, insn = IFETCH(pc);
    int k;
    cpu_step(c);
    fprintf(stderr, "%08x %08x", pc, insn);
    for (k = 0; k < 32; k++)
        if (o.gpr[k] != c->gpr[k]) fprintf(stderr, " r%d=%08llx", k, (u64)c->gpr[k]);
    for (k = 0; k < 32; k++)
        if (o.fpr[k] != c->fpr[k])
            fprintf(stderr, " f%d=%016llx(%.17g)", k, (unsigned long long)c->fpr[k], *(double *)&c->fpr[k]);
    if (o.cr != c->cr) fprintf(stderr, " cr=%08x", c->cr);
    if (o.fpscr != c->fpscr) fprintf(stderr, " fpscr=%08x", c->fpscr);
    fprintf(stderr, "\n");
}

/* PPCX_SPINWATCH=addr:value (hex): a thread waits for the word at addr to become value and shows where the first thread
   is then (who damages a block of memory; the program runs at its usual speed) */
static mach_port_t g_spin_t;
static cpu_t *g_spin_c;

/* The watching thread of PPCX_SPINWATCH (above). */
static void *spin_main(void *v) {
    const char *e = v;
    u32 a = (u32)strtoul(e, 0, 16), want = (u32)strtoul(strchr(e, ':') + 1, 0, 16);
    mach_msg_type_number_t nt = 0, n, i;
    thread_act_array_t th;
    thread_t me = mach_thread_self();
    int k;
    task_threads(mach_task_self(), &th, &nt);
    while (!mem_mapped(a, 4)) usleep(100);
    /* (that word or one of 7 more, 16 bytes apart: a malloc block moves) */
    for (;;) {
        for (k = 0; k < 8 && ld32(a + 16 * (u32)k) != want; k++) __asm__ volatile("" ::: "memory");
        if (k < 8) {
            a += 16 * (u32)k;
            break;
        }
    }
    task_threads(mach_task_self(), &th, &nt);
    for (i = 0; i < nt; i++)
        if (th[i] != me) thread_suspend(th[i]);
    for (i = 0; i < nt; i++) {
        arm_thread_state64_t st;
        static char o[8192];
        int len;
        u64 fp, pc, lr;
        Dl_info di;
        n = ARM_THREAD_STATE64_COUNT;
        if (th[i] == me || thread_get_state(th[i], ARM_THREAD_STATE64, (thread_state_t)&st, &n)) continue;
        len = snprintf(o, sizeof o, "ppcx: [spin] %08x is %08x: thread %u%s\n", a, want, i,
            th[i] == g_spin_t ? " (the first)" : "");
        fp = arm_thread_state64_get_fp(st);
        pc = arm_thread_state64_get_pc(st);
        lr = arm_thread_state64_get_lr(st);
        for (k = 0; k < 400; k++) {
            u32 g;
            if (jit_fault_pc(pc - 4 * (u64)k, &g, 0, 0) && len < 4000)
                len +=
                    snprintf(o + len, sizeof o - (size_t)len, "ppcx: [spin]   -%d: guest %08x %08x\n", k, g, ld32(g));
        }
        for (k = 0; k < 16 && pc && len < 7800; k++) {
            len += snprintf(o + len, sizeof o - (size_t)len, "ppcx: [spin]   %#llx\n", pc);
            if (k == 0) {
                pc = lr;
                continue;
            }
            if (!fp || (fp & 7) || !fp) break;
            {
                u64 fr[2];
                vm_size_t got = 0;
                if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, 16, (vm_address_t)fr, &got)) break;
                pc = fr[1] & 0x7fffffffffffull;
                fp = fr[0];
            }
        }
        write(2, o, (size_t)len);
        (void)di;
    }
    {
        Dl_info di;
        char o[200];
        if (dladdr((void *)cpu_run, &di))
            write(2, o, (size_t)snprintf(o, sizeof o, "ppcx: [spin] image at %p\n", di.dli_fbase));
    }
    for (i = 0; i < nt; i++)
        if (th[i] != me) thread_resume(th[i]);
    return 0;
}

/* Runs the calling thread's guest code from c->pc to its end; the first call also installs the fault handlers and
   the diagnostics. */
void cpu_run(cpu_t *c) {
    static int once;
    t_cpu = c;
    {
        static int inst;
        if (!inst) {
            struct sigaction sa;
            memset(&sa, 0, sizeof sa);
            sa.sa_sigaction = host_fault;
            sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
            sigaction(SIGBUS, &sa, 0);
            sigaction(SIGSEGV, &sa, 0);
            inst = 1;
            if (getenv("PPCX_SIGILLDBG")) {
                sa.sa_sigaction = host_ill;
                sigaction(SIGILL, &sa, 0);
            }
        }
    }
    if (!once && getenv("PPCX_SPINWATCH")) {
        pthread_t t;
        g_spin_t = mach_thread_self();
        g_spin_c = c;
        pthread_create(&t, 0, spin_main, getenv("PPCX_SPINWATCH"));
    }
    if (!once) {
        const char *w = getenv("PPCX_WATCH"), *t = getenv("PPCX_TRACEPC");
        once = 1;
        if (w) g_watch = (u32)strtoul(w, 0, 16);
        if ((w = getenv("PPCX_WATCHMEM"))) g_watchmem = ga_of(strtoull(w, 0, 16));
        if (t && strchr(t, ':')) {
            g_trace_pc_lo = (u32)strtoul(t, 0, 16);
            g_trace_pc_hi = (u32)strtoul(strchr(t, ':') + 1, 0, 16);
        }
    }
    if (g_watchmem) {
        static u32 last;
        while (!c->stop) {
            u32 pc = c->pc, v;
            cpu_step(c);
            if (mem_mapped(g_watchmem, 4) && (v = ld32(g_watchmem)) != last) {
                char w[128];
                fprintf(stderr, "ppcx: %08llx: %08x -> %08x by %08x %s (lr %08x)\n", (u64)g_watchmem, last, v, pc,
                    sys_where(pc, w, sizeof w), (u32)c->lr);
                last = v;
            }
        }
    } else if (g_watch || g_trace_pc_hi) {
        while (!c->stop) {
            if (c->pc == g_watch) watch_hit(c);
            if (c->pc >= g_trace_pc_lo && c->pc < g_trace_pc_hi)
                trace_step(c);
            else
                cpu_step(c);
        }
    } else
        cpu_run_until(c, 0);
}

void cpu_dump(cpu_t *c, FILE *f) {
    int k;
    fprintf(f, "pc %08x lr %0*llx ctr %0*llx cr %08x xer %08x fpscr %08x (%llu instructions)\n", c->pc, 2 * (int)WSZ,
        (u64)c->lr, 2 * (int)WSZ, (u64)c->ctr, c->cr, c->xer, c->fpscr, (unsigned long long)c->ninsn);
    for (k = 0; k < 32; k++)
        fprintf(
            f, "r%-2d %0*llx%s", k, 2 * (int)WSZ, (u64)c->gpr[k], (k & (32 / WSZ - 1)) == 32 / WSZ - 1 ? "\n" : "  ");
}

/* A fault nothing can handle: prints the message, the registers and the guest's back chain, and ends the process. */
void fatal(cpu_t *c, const char *fmt, ...) {
    va_list ap;
    const char *ff = getenv("PPCX_FATAL_FILE");
    /* (for a program that took stderr away: QCPlayer shows it in a window) */
    if (ff && *ff) {
        int fd = open(ff, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) dup2(fd, 2);
    }
    va_start(ap, fmt);
    fprintf(stderr, "ppcx: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    if (c) {
        {
            char w[128], w2[128];
            const char *guest_where(u32, char *, int);
            fprintf(stderr, "at %s (lr %s)\n", guest_where(c->pc, w, sizeof w), guest_where(c->lr, w2, sizeof w2));
        }
        cpu_dump(c, stderr);
        /* 32 bytes at each address in a register */
        if (getenv("PPCX_REGMEM")) {
            int k, i;
            for (k = 0; k < 32; k++) {
                ga_t a = ga_of(c->gpr[k]) & ~(ga_t)3;
                if (a < 0x1000 || !mem_mapped(a, 32)) continue;
                fprintf(stderr, "*r%-2d %08llx:", k, (u64)a);
                for (i = 0; i < 8; i++) fprintf(stderr, " %08x", ld32(a + 4 * i));
                fprintf(stderr, "\n");
            }
        }
        if (mem_mapped(c->pc, 4)) {
            u32 a;
            fprintf(stderr, "code:");
            for (a = c->pc - 16; a <= c->pc + 8; a += 4)
                if (mem_mapped(a, 4)) fprintf(stderr, " %s%08x", a == c->pc ? ">" : "", IFETCH(a));
            fprintf(stderr, "\n");
        }
        cpu_backtrace(c);
    }
    /* a guest fault with no handler ended the process by that signal on 10.6, and a parent (a shell, make, a
       crash handler, waitpid) saw WIFSIGNALED: here too for a program without a window server connection (a
       tool). An application keeps the plain exit, so that macOS shows no crash report dialog for ppcx.
       PPCX_FATAL_SIGNAL=1: always the signal, 0: always exit status 71. */
    if (g_fatal_sig > 0 && g_fatal_sig < 32) {
        const char *e = getenv("PPCX_FATAL_SIGNAL");
        int cgs_connected(void);
        if (e ? atoi(e) != 0 : !cgs_connected()) {
            sigset_t m;
            fflush(0);
            signal(g_fatal_sig, SIG_DFL);
            sigemptyset(&m);
            sigaddset(&m, g_fatal_sig);
            pthread_sigmask(SIG_UNBLOCK, &m, 0);
            raise(g_fatal_sig);
        }
    }
    exit(71);
}
