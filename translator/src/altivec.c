/* altivec.c - AltiVec (VMX) of the G4: opcode 4 and the vector loads/stores of opcode 31.

   Registers are kept in big-endian byte order (element 0 is byte 0), as in memory, so loads and
   stores are plain copies and element i of a vector is read big-endian. VSCR: SAT (bit 31) is set
   by saturating operations, NJ (bit 15, set at start as on Mac OS X) flushes denormals to zero in
   the floating-point operations. */
#include "ppcx.h"
#include <math.h>
#include <fenv.h>

#define VD ((insn >> 21) & 31)
#define VA ((insn >> 16) & 31)
#define VB ((insn >> 11) & 31)
#define VC ((insn >> 6) & 31)
#define VSCR_SAT 0x00000001u
#define VSCR_NJ 0x00010000u

typedef struct {
    u8 b[16];
} vec;

static inline vec vr_get(cpu_t *c, int n) {
    vec v;
    memcpy(v.b, c->vr[n], 16);
    return v;
}

static inline void vr_set(cpu_t *c, int n, vec v) {
    memcpy(c->vr[n], v.b, 16);
}

/* Element i of a vector: H and W read a half-word or word, F a float; SH, SW and SF set one. */
static inline u16 H(const vec *v, int i) {
    return (u16)(v->b[2 * i] << 8 | v->b[2 * i + 1]);
}

static inline u32 W(const vec *v, int i) {
    return (u32)v->b[4 * i] << 24 | (u32)v->b[4 * i + 1] << 16 | (u32)v->b[4 * i + 2] << 8 | v->b[4 * i + 3];
}

static inline void SH(vec *v, int i, u16 x) {
    v->b[2 * i] = (u8)(x >> 8);
    v->b[2 * i + 1] = (u8)x;
}

static inline void SW(vec *v, int i, u32 x) {
    v->b[4 * i] = (u8)(x >> 24);
    v->b[4 * i + 1] = (u8)(x >> 16);
    v->b[4 * i + 2] = (u8)(x >> 8);
    v->b[4 * i + 3] = (u8)x;
}

static inline float F(const vec *v, int i) {
    u32 x = W(v, i);
    float f;
    memcpy(&f, &x, 4);
    return f;
}

static inline void SF(vec *v, int i, float f) {
    u32 x;
    memcpy(&x, &f, 4);
    SW(v, i, x);
}

static __thread int t_saturated; /* set by a saturating op (per instruction) */

static inline s64 saturate(s64 x, s64 lo, s64 hi) {
    if (x < lo) {
        t_saturated = 1;
        return lo;
    }
    if (x > hi) {
        t_saturated = 1;
        return hi;
    }
    return x;
}

static float flush_denormal(cpu_t *c, float f) { /* NJ mode: denormals are zero */
    if ((c->vscr & VSCR_NJ) && fpclassify(f) == FP_SUBNORMAL) return copysignf(0.0f, f);
    return f;
}

static float quiet_nan(float f) {
    u32 x;
    memcpy(&x, &f, 4);
    x |= 0x00400000u;
    memcpy(&f, &x, 4);
    return f;
}

/* a compare's result in CR6 (Rc form): bit 0 all true, bit 2 all false */
static void set_cr6(cpu_t *c, const vec *r, int bfp) {
    int all = 1, none = 1, k;
    for (k = 0; k < 16; k++) {
        if (r->b[k] != 0xff) all = 0;
        if (r->b[k]) none = 0;
    }
    u32 v = bfp ? (none ? 2 : 0) : ((all ? 8 : 0) | (none ? 2 : 0));
    c->cr = (c->cr & ~0x000000f0u) | (v << 4);
}

/* The vector compares (vcmpequ*, vcmpgt*, vcmpeqfp, vcmpgefp, vcmpgtfp, vcmpbfp), with CR6 for their record forms.
   0 when xo is none of them. */
static int vector_compare(cpu_t *c, u32 insn, u32 xo) {
    vec a = vr_get(c, VA), b = vr_get(c, VB), r;
    int k, rc = (insn >> 10) & 1, bfp = 0;
    memset(&r, 0, sizeof r);
    switch (xo) {
    case 6:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] == b.b[k] ? 0xff : 0;
        break;
    case 70:
        for (k = 0; k < 8; k++) SH(&r, k, H(&a, k) == H(&b, k) ? 0xffff : 0);
        break;
    case 134:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) == W(&b, k) ? 0xffffffffu : 0);
        break;
    case 518:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] > b.b[k] ? 0xff : 0;
        break;
    case 582:
        for (k = 0; k < 8; k++) SH(&r, k, H(&a, k) > H(&b, k) ? 0xffff : 0);
        break;
    case 646:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) > W(&b, k) ? 0xffffffffu : 0);
        break;
    case 774:
        for (k = 0; k < 16; k++) r.b[k] = (int8_t)a.b[k] > (int8_t)b.b[k] ? 0xff : 0;
        break;
    case 838:
        for (k = 0; k < 8; k++) SH(&r, k, (int16_t)H(&a, k) > (int16_t)H(&b, k) ? 0xffff : 0);
        break;
    case 902:
        for (k = 0; k < 4; k++) SW(&r, k, (s32)W(&a, k) > (s32)W(&b, k) ? 0xffffffffu : 0);
        break;
    case 198:
        for (k = 0; k < 4; k++) SW(&r, k, F(&a, k) == F(&b, k) ? 0xffffffffu : 0);
        break;
    case 454:
        for (k = 0; k < 4; k++) SW(&r, k, F(&a, k) >= F(&b, k) ? 0xffffffffu : 0);
        break;
    case 710:
        for (k = 0; k < 4; k++) SW(&r, k, F(&a, k) > F(&b, k) ? 0xffffffffu : 0);
        break;
    case 966:
        bfp = 1;
        for (k = 0; k < 4; k++) { /* vcmpbfp: bit 0 a > b, bit 1 a < -b */
            float x = F(&a, k), y = F(&b, k);
            u32 v = 0;
            if (isnan(x) || isnan(y))
                v = 0xc0000000u;
            else {
                if (!(x <= y)) v |= 0x80000000u;
                if (!(x >= -y)) v |= 0x40000000u;
            }
            SW(&r, k, v);
        }
        break;
    default: return 0;
    }
    vr_set(c, VD, r);
    if (rc) set_cr6(c, &r, bfp);
    return 1;
}

static void vperm(vec *r, const vec *a, const vec *b, const vec *cc) {
    int k;
    for (k = 0; k < 16; k++) {
        int s = cc->b[k] & 31;
        r->b[k] = s < 16 ? a->b[s] : b->b[s - 16];
    }
}

static int altivec_exec1(cpu_t *c, u32 insn);

/* AltiVec sets no FPSCR bits (on a G4; SL Rosetta's leaked its SSE flags into it). The host's flags raised by the
   float operations here are put back, as the JIT's translations do: the JIT folds the host FPSR into the FPSCR
   at its exits, and took them for the scalar code's (vec_jit's fpscr line differed, interpreter and JIT) */
int altivec_exec(cpu_t *c, u32 insn) {
    fexcept_t fx;
    int r;
    fegetexceptflag(&fx, FE_ALL_EXCEPT);
    r = altivec_exec1(c, insn);
    fesetexceptflag(&fx, FE_ALL_EXCEPT);
    return r;
}

/* One instruction of opcode 4: the four-operand VA-forms by the low 6 bits, then the VX-forms by the low 11. 0 when
   there is no such instruction. */
static int altivec_exec1(cpu_t *c, u32 insn) {
    u32 xo6 = insn & 0x3f, xo = insn & 0x7ff;
    vec a = vr_get(c, VA), b = vr_get(c, VB), cc = vr_get(c, VC), r;
    int k, j;
    memset(&r, 0, sizeof r);
    t_saturated = 0;
    if (xo6 >= 32 && xo6 <= 47) { /* VA-form */
        switch (xo6) {
        case 32:
        case 33:
            for (k = 0; k < 8; k++) { /* vmhaddshs / vmhraddshs */
                s32 p = (int16_t)H(&a, k) * (int16_t)H(&b, k) + (xo6 == 33 ? 0x4000 : 0);
                SH(&r, k, (u16)saturate((s64)(p >> 15) + (int16_t)H(&cc, k), -32768, 32767));
            }
            break;
        /* vmladduhm */
        case 34:
            for (k = 0; k < 8; k++) SH(&r, k, (u16)(H(&a, k) * H(&b, k) + H(&cc, k)));
            break;
        /* vmsumubm */
        case 36:
            for (k = 0; k < 4; k++) {
                u32 s = W(&cc, k);
                for (j = 0; j < 4; j++) s += (u32)a.b[4 * k + j] * b.b[4 * k + j];
                SW(&r, k, s);
            }
            break;
        /* vmsummbm */
        case 37:
            for (k = 0; k < 4; k++) {
                u32 s = W(&cc, k);
                for (j = 0; j < 4; j++) s += (u32)((int8_t)a.b[4 * k + j] * b.b[4 * k + j]);
                SW(&r, k, s);
            }
            break;
        case 38:
        case 39:
            for (k = 0; k < 4; k++) { /* vmsumuhm / vmsumuhs */
                u64 s = W(&cc, k);
                for (j = 0; j < 2; j++) s += (u64)H(&a, 2 * k + j) * H(&b, 2 * k + j);
                SW(&r, k, xo6 == 39 ? (u32)saturate((s64)s, 0, 0xffffffffll) : (u32)s);
            }
            break;
        case 40:
        case 41:
            for (k = 0; k < 4; k++) { /* vmsumshm / vmsumshs */
                s64 s = (s32)W(&cc, k);
                for (j = 0; j < 2; j++) s += (s64)(int16_t)H(&a, 2 * k + j) * (int16_t)H(&b, 2 * k + j);
                SW(&r, k, xo6 == 41 ? (u32)saturate(s, -2147483648ll, 2147483647ll) : (u32)s);
            }
            break;
        /* vsel */
        case 42:
            for (k = 0; k < 16; k++) r.b[k] = (u8)((a.b[k] & ~cc.b[k]) | (b.b[k] & cc.b[k]));
            break;
        /* vperm */
        case 43: vperm(&r, &a, &b, &cc); break;
        /* vsldoi */
        case 44: {
            int sh = (insn >> 6) & 15;
            for (k = 0; k < 16; k++) r.b[k] = k + sh < 16 ? a.b[k + sh] : b.b[k + sh - 16];
        } break;
        case 46:
        case 47:
            for (k = 0; k < 4; k++) { /* vmaddfp / vnmsubfp */
                float x = flush_denormal(c, F(&a, k)), y = flush_denormal(c, F(&cc, k)),
                      z = flush_denormal(c, F(&b, k)), v;
                v = xo6 == 46 ? fmaf(x, y, z) : -fmaf(x, y, -z);
                if (isnan(v)) v = isnan(x) ? quiet_nan(x) : isnan(y) ? quiet_nan(y) : isnan(z) ? quiet_nan(z) : NAN;
                SF(&r, k, flush_denormal(c, v));
            }
            break;
        default: fatal(c, "AltiVec instruction %08x (VA xo %u) is not implemented", insn, xo6);
        }
        vr_set(c, VD, r);
        if (t_saturated) c->vscr |= VSCR_SAT;
        return 0;
    }
    if (vector_compare(c, insn, insn & 0x3ff)) return 0;
    switch (xo) {
    /* add / subtract */
    /* vaddubm */
    case 0:
        for (k = 0; k < 16; k++) r.b[k] = (u8)(a.b[k] + b.b[k]);
        break;
    /* vadduhm */
    case 64:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(H(&a, k) + H(&b, k)));
        break;
    /* vadduwm */
    case 128:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) + W(&b, k));
        break;
    /* vaddcuw */
    case 384:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)(((u64)W(&a, k) + W(&b, k)) >> 32));
        break;
    /* vaddubs */
    case 512:
        for (k = 0; k < 16; k++) r.b[k] = (u8)saturate(a.b[k] + b.b[k], 0, 255);
        break;
    case 576:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)saturate(H(&a, k) + H(&b, k), 0, 65535));
        break;
    case 640:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)saturate((s64)W(&a, k) + W(&b, k), 0, 0xffffffffll));
        break;
    case 768:
        for (k = 0; k < 16; k++) r.b[k] = (u8)saturate((int8_t)a.b[k] + (int8_t)b.b[k], -128, 127);
        break;
    case 832:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)saturate((int16_t)H(&a, k) + (int16_t)H(&b, k), -32768, 32767));
        break;
    case 896:
        for (k = 0; k < 4; k++)
            SW(&r, k, (u32)saturate((s64)(s32)W(&a, k) + (s32)W(&b, k), -2147483648ll, 2147483647ll));
        break;
    /* vsububm */
    case 1024:
        for (k = 0; k < 16; k++) r.b[k] = (u8)(a.b[k] - b.b[k]);
        break;
    case 1088:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(H(&a, k) - H(&b, k)));
        break;
    case 1152:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) - W(&b, k));
        break;
    /* vsubcuw */
    case 1408:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) >= W(&b, k) ? 1 : 0);
        break;
    case 1536:
        for (k = 0; k < 16; k++) r.b[k] = (u8)saturate(a.b[k] - b.b[k], 0, 255);
        break;
    case 1600:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)saturate(H(&a, k) - H(&b, k), 0, 65535));
        break;
    case 1664:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)saturate((s64)W(&a, k) - W(&b, k), 0, 0xffffffffll));
        break;
    case 1792:
        for (k = 0; k < 16; k++) r.b[k] = (u8)saturate((int8_t)a.b[k] - (int8_t)b.b[k], -128, 127);
        break;
    case 1856:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)saturate((int16_t)H(&a, k) - (int16_t)H(&b, k), -32768, 32767));
        break;
    case 1920:
        for (k = 0; k < 4; k++)
            SW(&r, k, (u32)saturate((s64)(s32)W(&a, k) - (s32)W(&b, k), -2147483648ll, 2147483647ll));
        break;
    /* average, max, min */
    case 1026:
        for (k = 0; k < 16; k++) r.b[k] = (u8)((a.b[k] + b.b[k] + 1) >> 1);
        break;
    case 1090:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)((H(&a, k) + H(&b, k) + 1) >> 1));
        break;
    case 1154:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)(((u64)W(&a, k) + W(&b, k) + 1) >> 1));
        break;
    case 1282:
        for (k = 0; k < 16; k++) r.b[k] = (u8)(((int8_t)a.b[k] + (int8_t)b.b[k] + 1) >> 1);
        break;
    case 1346:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(((int16_t)H(&a, k) + (int16_t)H(&b, k) + 1) >> 1));
        break;
    case 1410:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)(((s64)(s32)W(&a, k) + (s32)W(&b, k) + 1) >> 1));
        break;
    case 2:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] > b.b[k] ? a.b[k] : b.b[k];
        break;
    case 66:
        for (k = 0; k < 8; k++) SH(&r, k, H(&a, k) > H(&b, k) ? H(&a, k) : H(&b, k));
        break;
    case 130:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) > W(&b, k) ? W(&a, k) : W(&b, k));
        break;
    case 258:
        for (k = 0; k < 16; k++) r.b[k] = (int8_t)a.b[k] > (int8_t)b.b[k] ? a.b[k] : b.b[k];
        break;
    case 322:
        for (k = 0; k < 8; k++) SH(&r, k, (int16_t)H(&a, k) > (int16_t)H(&b, k) ? H(&a, k) : H(&b, k));
        break;
    case 386:
        for (k = 0; k < 4; k++) SW(&r, k, (s32)W(&a, k) > (s32)W(&b, k) ? W(&a, k) : W(&b, k));
        break;
    case 514:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] < b.b[k] ? a.b[k] : b.b[k];
        break;
    case 578:
        for (k = 0; k < 8; k++) SH(&r, k, H(&a, k) < H(&b, k) ? H(&a, k) : H(&b, k));
        break;
    case 642:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) < W(&b, k) ? W(&a, k) : W(&b, k));
        break;
    case 770:
        for (k = 0; k < 16; k++) r.b[k] = (int8_t)a.b[k] < (int8_t)b.b[k] ? a.b[k] : b.b[k];
        break;
    case 834:
        for (k = 0; k < 8; k++) SH(&r, k, (int16_t)H(&a, k) < (int16_t)H(&b, k) ? H(&a, k) : H(&b, k));
        break;
    case 898:
        for (k = 0; k < 4; k++) SW(&r, k, (s32)W(&a, k) < (s32)W(&b, k) ? W(&a, k) : W(&b, k));
        break;
    /* logical */
    case 1028:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] & b.b[k];
        break;
    case 1092:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] & ~b.b[k];
        break;
    case 1156:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] | b.b[k];
        break;
    case 1220:
        for (k = 0; k < 16; k++) r.b[k] = a.b[k] ^ b.b[k];
        break;
    case 1284:
        for (k = 0; k < 16; k++) r.b[k] = (u8) ~(a.b[k] | b.b[k]);
        break;
    /* rotate and shift (element-wise) */
    case 4:
        for (k = 0; k < 16; k++) {
            int s = b.b[k] & 7;
            r.b[k] = (u8)(a.b[k] << s | a.b[k] >> ((8 - s) & 7));
        }
        break;
    case 68:
        for (k = 0; k < 8; k++) {
            int s = H(&b, k) & 15;
            SH(&r, k, (u16)(H(&a, k) << s | H(&a, k) >> ((16 - s) & 15)));
        }
        break;
    case 132:
        for (k = 0; k < 4; k++) {
            int s = W(&b, k) & 31;
            SW(&r, k, s ? W(&a, k) << s | W(&a, k) >> (32 - s) : W(&a, k));
        }
        break;
    case 260:
        for (k = 0; k < 16; k++) r.b[k] = (u8)(a.b[k] << (b.b[k] & 7));
        break;
    case 324:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(H(&a, k) << (H(&b, k) & 15)));
        break;
    case 388:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) << (W(&b, k) & 31));
        break;
    case 516:
        for (k = 0; k < 16; k++) r.b[k] = (u8)(a.b[k] >> (b.b[k] & 7));
        break;
    case 580:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(H(&a, k) >> (H(&b, k) & 15)));
        break;
    case 644:
        for (k = 0; k < 4; k++) SW(&r, k, W(&a, k) >> (W(&b, k) & 31));
        break;
    case 772:
        for (k = 0; k < 16; k++) r.b[k] = (u8)((int8_t)a.b[k] >> (b.b[k] & 7));
        break;
    case 836:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)((int16_t)H(&a, k) >> (H(&b, k) & 15)));
        break;
    case 900:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)((s32)W(&a, k) >> (W(&b, k) & 31)));
        break;
    /* whole-register shifts */
    case 452:
    case 708: { /* vsl / vsr: by the low 3 bits of b's last byte */
        int s = b.b[15] & 7;
        u8 carry = 0;
        if (xo == 452) {
            for (k = 15; k >= 0; k--) {
                u8 v = a.b[k];
                r.b[k] = (u8)(v << s | carry);
                carry = s ? (u8)(v >> (8 - s)) : 0;
            }
        } else {
            for (k = 0; k < 16; k++) {
                u8 v = a.b[k];
                r.b[k] = (u8)(v >> s | carry);
                carry = s ? (u8)(v << (8 - s)) : 0;
            }
        }
        break;
    }
    /* vslo */
    case 1036: {
        int s = (b.b[15] >> 3) & 15;
        for (k = 0; k < 16; k++) r.b[k] = k + s < 16 ? a.b[k + s] : 0;
        break;
    }
    /* vsro */
    case 1100: {
        int s = (b.b[15] >> 3) & 15;
        for (k = 0; k < 16; k++) r.b[k] = k - s >= 0 ? a.b[k - s] : 0;
        break;
    }
    /* merge, splat, pack, unpack */
    case 12:
        for (k = 0; k < 8; k++) {
            r.b[2 * k] = a.b[k];
            r.b[2 * k + 1] = b.b[k];
        }
        break;
    case 76:
        for (k = 0; k < 4; k++) {
            SH(&r, 2 * k, H(&a, k));
            SH(&r, 2 * k + 1, H(&b, k));
        }
        break;
    case 140:
        for (k = 0; k < 2; k++) {
            SW(&r, 2 * k, W(&a, k));
            SW(&r, 2 * k + 1, W(&b, k));
        }
        break;
    case 268:
        for (k = 0; k < 8; k++) {
            r.b[2 * k] = a.b[k + 8];
            r.b[2 * k + 1] = b.b[k + 8];
        }
        break;
    case 332:
        for (k = 0; k < 4; k++) {
            SH(&r, 2 * k, H(&a, k + 4));
            SH(&r, 2 * k + 1, H(&b, k + 4));
        }
        break;
    case 396:
        for (k = 0; k < 2; k++) {
            SW(&r, 2 * k, W(&a, k + 2));
            SW(&r, 2 * k + 1, W(&b, k + 2));
        }
        break;
    /* vspltb */
    case 524: {
        u8 v = b.b[VA & 15];
        for (k = 0; k < 16; k++) r.b[k] = v;
        break;
    }
    case 588: {
        u16 v = H(&b, VA & 7);
        for (k = 0; k < 8; k++) SH(&r, k, v);
        break;
    }
    case 652: {
        u32 v = W(&b, VA & 3);
        for (k = 0; k < 4; k++) SW(&r, k, v);
        break;
    }
    /* vspltisb */
    case 780: {
        int8_t v = (int8_t)((s32)(VA << 27) >> 27);
        for (k = 0; k < 16; k++) r.b[k] = (u8)v;
        break;
    }
    case 844: {
        int16_t v = (int16_t)((s32)(VA << 27) >> 27);
        for (k = 0; k < 8; k++) SH(&r, k, (u16)v);
        break;
    }
    case 908: {
        s32 v = (s32)(VA << 27) >> 27;
        for (k = 0; k < 4; k++) SW(&r, k, (u32)v);
        break;
    }
    /* vpkuhum */
    case 14:
        for (k = 0; k < 8; k++) {
            r.b[k] = (u8)H(&a, k);
            r.b[k + 8] = (u8)H(&b, k);
        }
        break;
    case 78:
        for (k = 0; k < 4; k++) {
            SH(&r, k, (u16)W(&a, k));
            SH(&r, k + 4, (u16)W(&b, k));
        }
        break;
    /* vpkuhus */
    case 142:
        for (k = 0; k < 8; k++) {
            r.b[k] = (u8)saturate(H(&a, k), 0, 255);
            r.b[k + 8] = (u8)saturate(H(&b, k), 0, 255);
        }
        break;
    case 206:
        for (k = 0; k < 4; k++) {
            SH(&r, k, (u16)saturate(W(&a, k), 0, 65535));
            SH(&r, k + 4, (u16)saturate(W(&b, k), 0, 65535));
        }
        break;
    /* vpkshus */
    case 270:
        for (k = 0; k < 8; k++) {
            r.b[k] = (u8)saturate((int16_t)H(&a, k), 0, 255);
            r.b[k + 8] = (u8)saturate((int16_t)H(&b, k), 0, 255);
        }
        break;
    case 334:
        for (k = 0; k < 4; k++) {
            SH(&r, k, (u16)saturate((s32)W(&a, k), 0, 65535));
            SH(&r, k + 4, (u16)saturate((s32)W(&b, k), 0, 65535));
        }
        break;
    /* vpkshss */
    case 398:
        for (k = 0; k < 8; k++) {
            r.b[k] = (u8)saturate((int16_t)H(&a, k), -128, 127);
            r.b[k + 8] = (u8)saturate((int16_t)H(&b, k), -128, 127);
        }
        break;
    case 462:
        for (k = 0; k < 4; k++) {
            SH(&r, k, (u16)saturate((s32)W(&a, k), -32768, 32767));
            SH(&r, k + 4, (u16)saturate((s32)W(&b, k), -32768, 32767));
        }
        break;
    case 782:
        for (k = 0; k < 4; k++) { /* vpkpx */
            u32 x = W(&a, k), y = W(&b, k);
            SH(&r, k, (u16)(((x >> 9) & 0x8000) | ((x >> 9) & 0x7c00) | ((x >> 6) & 0x3e0) | ((x >> 3) & 0x1f)));
            SH(&r, k + 4, (u16)(((y >> 9) & 0x8000) | ((y >> 9) & 0x7c00) | ((y >> 6) & 0x3e0) | ((y >> 3) & 0x1f)));
        }
        break;
    /* vupkhsb */
    case 526:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(int8_t)b.b[k]);
        break;
    /* vupklsb */
    case 654:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(int8_t)b.b[k + 8]);
        break;
    /* vupkhsh */
    case 590:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)(s32)(int16_t)H(&b, k));
        break;
    /* vupklsh */
    case 718:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)(s32)(int16_t)H(&b, k + 4));
        break;
    case 846:
    case 974:
        for (k = 0; k < 4; k++) { /* vupkhpx / vupklpx */
            u16 p = H(&b, xo == 846 ? k : k + 4);
            SW(&r, k,
                (u32)((p & 0x8000) ? 0xff000000u : 0) | (u32)((p >> 10) & 31) << 16 | (u32)((p >> 5) & 31) << 8 |
                    (p & 31));
        }
        break;
    /* multiply */
    /* vmuloub */
    case 8:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(a.b[2 * k + 1] * b.b[2 * k + 1]));
        break;
    case 72:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)H(&a, 2 * k + 1) * H(&b, 2 * k + 1));
        break;
    case 264:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)((int8_t)a.b[2 * k + 1] * (int8_t)b.b[2 * k + 1]));
        break;
    case 328:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)((int16_t)H(&a, 2 * k + 1) * (int16_t)H(&b, 2 * k + 1)));
        break;
    /* vmuleub */
    case 520:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)(a.b[2 * k] * b.b[2 * k]));
        break;
    case 584:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)H(&a, 2 * k) * H(&b, 2 * k));
        break;
    case 776:
        for (k = 0; k < 8; k++) SH(&r, k, (u16)((int8_t)a.b[2 * k] * (int8_t)b.b[2 * k]));
        break;
    case 840:
        for (k = 0; k < 4; k++) SW(&r, k, (u32)((int16_t)H(&a, 2 * k) * (int16_t)H(&b, 2 * k)));
        break;
    /* sums across */
    /* vsum4ubs */
    case 1544:
        for (k = 0; k < 4; k++) {
            s64 s = W(&b, k);
            for (j = 0; j < 4; j++) s += a.b[4 * k + j];
            SW(&r, k, (u32)saturate(s, 0, 0xffffffffll));
        }
        break;
    case 1800:
        for (k = 0; k < 4; k++) {
            s64 s = (s32)W(&b, k);
            for (j = 0; j < 4; j++) s += (int8_t)a.b[4 * k + j];
            SW(&r, k, (u32)saturate(s, -2147483648ll, 2147483647ll));
        }
        break;
    case 1608:
        for (k = 0; k < 4; k++) {
            s64 s = (s32)W(&b, k);
            for (j = 0; j < 2; j++) s += (int16_t)H(&a, 2 * k + j);
            SW(&r, k, (u32)saturate(s, -2147483648ll, 2147483647ll));
        }
        break;
    /* vsum2sws */
    case 1672:
        for (k = 0; k < 2; k++) {
            s64 s = (s32)W(&b, 2 * k + 1) + (s64)(s32)W(&a, 2 * k) + (s32)W(&a, 2 * k + 1);
            SW(&r, 2 * k + 1, (u32)saturate(s, -2147483648ll, 2147483647ll));
        }
        break;
    /* vsumsws */
    case 1928: {
        s64 s = (s32)W(&b, 3);
        for (k = 0; k < 4; k++) s += (s32)W(&a, k);
        SW(&r, 3, (u32)saturate(s, -2147483648ll, 2147483647ll));
        break;
    }
    /* floating point */
    case 10:
    case 74:
    case 1034:
    case 1098:
        for (k = 0; k < 4; k++) {
            float x = flush_denormal(c, F(&a, k)), y = flush_denormal(c, F(&b, k)), v;
            /* (+0 is above -0) */
            switch (xo) {
            case 10: v = x + y; break;
            case 74: v = x - y; break;
            case 1034: v = fmaxf(x, y); break;
            default: v = fminf(x, y);
            }
            if (isnan(x) || isnan(y)) v = isnan(x) ? quiet_nan(x) : quiet_nan(y);
            SF(&r, k, flush_denormal(c, v));
        }
        break;
    /* vrefp */
    case 266:
        for (k = 0; k < 4; k++) {
            float x = flush_denormal(c, F(&b, k));
            SF(&r, k, isnan(x) ? quiet_nan(x) : flush_denormal(c, 1.0f / x));
        }
        break;
    /* vrsqrtefp */
    case 330:
        for (k = 0; k < 4; k++) {
            float x = flush_denormal(c, F(&b, k));
            SF(&r, k, isnan(x) ? quiet_nan(x) : flush_denormal(c, 1.0f / sqrtf(x)));
        }
        break;
    /* vexptefp */
    case 394:
        for (k = 0; k < 4; k++) {
            float x = flush_denormal(c, F(&b, k));
            SF(&r, k, isnan(x) ? quiet_nan(x) : flush_denormal(c, exp2f(x)));
        }
        break;
    /* vlogefp */
    case 458:
        for (k = 0; k < 4; k++) {
            float x = flush_denormal(c, F(&b, k));
            SF(&r, k, isnan(x) ? quiet_nan(x) : flush_denormal(c, log2f(x)));
        }
        break;
    case 522:
    case 586:
    case 650:
    case 714:
        for (k = 0; k < 4; k++) { /* vrfin vrfiz vrfip vrfim */
            float x = flush_denormal(c, F(&b, k)), v = xo == 522   ? __builtin_roundevenf(x)
                                                       : xo == 586 ? truncf(x)
                                                       : xo == 650 ? ceilf(x)
                                                                   : floorf(x);
            SF(&r, k, isnan(x) ? quiet_nan(x) : v);
        }
        break;
    case 778:
    case 842:
        for (k = 0; k < 4; k++) { /* vcfux / vcfsx: int to float, divided by 2^uimm */
            double v = xo == 778 ? (double)W(&b, k) : (double)(s32)W(&b, k);
            SF(&r, k, (float)ldexp(v, -(int)VA));
        }
        break;
    case 906:
    case 970:
        for (k = 0; k < 4; k++) { /* vctuxs / vctsxs: float times 2^uimm to int, saturating */
            float x = F(&b, k);
            double v = ldexp((double)x, (int)VA);
            if (isnan(x)) {
                SW(&r, k, 0);
                t_saturated = 1;
            } else if (xo == 906)
                SW(&r, k, (u32)saturate((s64)fmax(fmin(trunc(v), 4294967295.0 + 1), -1.0), 0, 0xffffffffll));
            else
                SW(&r, k,
                    (u32)saturate((s64)fmax(fmin(trunc(v), 2147483648.0), -2147483649.0), -2147483648ll, 2147483647ll));
        }
        break;
    /* mfvscr */
    case 1540: SW(&r, 3, c->vscr); break;
    /* SL Rosetta keeps NJ off */
    /* mtvscr */
    case 1604: c->vscr = W(&b, 3) & (g_fp_g4 ? VSCR_SAT | VSCR_NJ : VSCR_SAT); return 0;
    default: fatal(c, "AltiVec instruction %08x (VX xo %u) is not implemented", insn, xo);
    }
    vr_set(c, VD, r);
    if (t_saturated) c->vscr |= VSCR_SAT;
    return 0;
}

/* The vector loads and stores of opcode 31 (lvx, stvx, lve*x, stve*x, lvsl, lvsr). 0 when xo is none of them. */
int altivec_ldst(cpu_t *c, u32 insn, u32 xo) {
    reg_t ea = ((insn >> 16) & 31 ? c->gpr[(insn >> 16) & 31] : 0) + c->gpr[(insn >> 11) & 31];
    int vd = (insn >> 21) & 31, k;
    switch (xo) {
    /* lvx lvxl */
    case 103:
    case 359: memcpy(c->vr[vd], GPTR(ea & ~(reg_t)15), 16); return 1;
    /* stvx stvxl */
    case 231:
    case 487: memcpy(GPTR(ea & ~(reg_t)15), c->vr[vd], 16); return 1;
    /* lve*x: the other elements are undefined; a G4 loads the whole quadword, SL Rosetta zeroes them */
    case 7:
    case 39:
    case 71: {
        u32 sz = xo == 7 ? 1 : xo == 39 ? 2 : 4;
        ea &= ~(reg_t)(sz - 1);
        if (g_fp_g4)
            memcpy(c->vr[vd], GPTR(ea & ~(reg_t)15), 16);
        else
            memset(c->vr[vd], 0, 16);
        memcpy(&c->vr[vd][ea & 15], GPTR(ea), sz);
        return 1;
    }
    /* stvebx */
    case 135: st8(ea, c->vr[vd][ea & 15]); return 1;
    case 167:
        ea &= ~(reg_t)1;
        memcpy(GPTR(ea), &c->vr[vd][ea & 15], 2);
        return 1;
    case 199:
        ea &= ~(reg_t)3;
        memcpy(GPTR(ea), &c->vr[vd][ea & 15], 4);
        return 1;
    /* lvsl */
    case 6:
        for (k = 0; k < 16; k++) c->vr[vd][k] = (u8)((ea & 15) + k);
        return 1;
    /* lvsr */
    case 38:
        for (k = 0; k < 16; k++) c->vr[vd][k] = (u8)(16 - (ea & 15) + k);
        return 1;
    }
    return 0;
}
