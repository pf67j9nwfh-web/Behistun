/* vec_jit [v]: AltiVec operations run many times over varied inputs (normal, denormal, zero, infinite, NaN
   bit patterns), so that a translator compiles them; a checksum per operation is printed, compared with
   Snow Leopard's Rosetta (v: every result of the first 400 rounds of the float operations too). Build (Snow Leopard):
   gcc -arch ppc -O1 -maltivec -o vec_jit vec_jit.c */
#include <stdio.h>
#include <string.h>
#include <altivec.h>

typedef union {
    vector float f;
    vector signed int i;
    vector unsigned int u;
    vector unsigned char c;
    vector signed short s;
    unsigned int w[4];
    unsigned char b[16];
} V;

static unsigned int seed = 12345;

static unsigned int rnd(void) {
    seed = seed * 1103515245u + 12345u;
    return seed ^ (seed >> 15);
}

static unsigned int pick(void) { /* a float bit pattern, often a special one */
    static const unsigned int sp[] = {0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x7fa00001u, 0x00000001u,
        0x807fffffu, 0x3f800000u, 0xbf800000u, 0x3f000000u, 0x4b000001u, 0xcb7fffffu, 0x3fc00000u, 0x40200000u,
        0xbfc00000u};
    unsigned int r = rnd();
    if ((r & 3) == 0) return sp[(r >> 2) & 15];
    if ((r & 3) == 1) return (rnd() & 0x807fffffu) | ((120 + (rnd() % 16)) << 23); /* near 1 */
    return rnd();
}

static unsigned int h[32];
static int verbose, cur_n;
static V ca, cb, cc;

static void mix(int k, V v) {
    int i;
    for (i = 0; i < 4; i++) h[k] = (h[k] ^ v.w[i]) * 16777619u;
    if (verbose && ((cur_n < 400 && k < 8) || (k == 31 && (cur_n < 12 || cur_n % 499 == 0))))
        for (i = 0; i < 4; i++)
            printf("%d %d %d  %08x %08x %08x -> %08x\n", k, cur_n, i, ca.w[i], cb.w[i], cc.w[i], v.w[i]);
}

int main(int argc, char **argv) {
    verbose = argc > 1;
    static const char *names[] = {"vaddfp", "vsubfp", "vmaddfp", "vnmsubfp", "vrfin", "vrfiz", "vrfip", "vrfim",
        "vcfux0", "vcfux1", "vcfux16", "vcfsx0", "vcfsx5", "vcfsx31", "vspltw", "vperm", "lvsl", "lvsr", "vmrg",
        "vsldoi", "vsel", "vspltis", "vaddsubm", "vshift", "vupk", "vmladduhm", "vmaxminfp", "vrefp", "vcmpfp", "vpkum",
        "fsel", "fpscr"};
    unsigned char buf[64];
    int n, i;
    for (i = 0; i < 32; i++) h[i] = 2166136261u;
    for (n = 0; n < 20000; n++) {
        V a, b, c, r;
        for (i = 0; i < 4; i++) {
            a.w[i] = pick();
            b.w[i] = pick();
            c.w[i] = pick();
        }
        ca = a;
        cb = b;
        cc = c;
        cur_n = n;
        r.f = vec_add(a.f, b.f);
        mix(0, r);
        r.f = vec_sub(a.f, b.f);
        mix(1, r);
        r.f = vec_madd(a.f, b.f, c.f);
        mix(2, r);
        r.f = vec_nmsub(a.f, b.f, c.f);
        mix(3, r);
        r.f = vec_round(a.f);
        mix(4, r);
        r.f = vec_trunc(a.f);
        mix(5, r);
        r.f = vec_ceil(a.f);
        mix(6, r);
        r.f = vec_floor(a.f);
        mix(7, r);
        r.f = vec_ctf(a.u, 0);
        mix(8, r);
        r.f = vec_ctf(a.u, 1);
        mix(9, r);
        r.f = vec_ctf(a.u, 16);
        mix(10, r);
        r.f = vec_ctf(a.i, 0);
        mix(11, r);
        r.f = vec_ctf(a.i, 5);
        mix(12, r);
        r.f = vec_ctf(a.i, 31);
        mix(13, r);
        switch (n & 3) {
        case 0: r.u = vec_splat(a.u, 0); break;
        case 1: r.u = vec_splat(a.u, 1); break;
        case 2: r.u = vec_splat(a.u, 2); break;
        default: r.u = vec_splat(a.u, 3);
        }
        mix(14, r);
        r.c = vec_perm(a.c, b.c, c.c);
        mix(15, r);
        r.c = vec_lvsl(n & 63, buf);
        mix(16, r);
        r.c = vec_lvsr(n & 63, buf);
        mix(17, r);
        r.u = vec_mergeh(a.u, b.u);
        mix(18, r);
        r.u = vec_mergel(a.u, b.u);
        mix(18, r);
        r.c = vec_mergeh(a.c, b.c);
        mix(18, r);
        r.c = vec_mergel(a.c, b.c);
        mix(18, r);
        r.s = vec_mergeh((vector signed short)a.c, (vector signed short)b.c);
        mix(18, r);
        r.s = vec_mergel((vector signed short)a.c, (vector signed short)b.c);
        mix(18, r);
        switch (n & 3) {
        case 0: r.c = vec_sld(a.c, b.c, 3); break;
        case 1: r.c = vec_sld(a.c, b.c, 8); break;
        case 2: r.c = vec_sld(a.c, b.c, 15); break;
        default: r.c = vec_sld(a.c, b.c, 1);
        }
        mix(19, r);
        r.c = vec_sel(a.c, b.c, c.c);
        mix(20, r);
        r.c = (vector unsigned char)vec_splat_s8(-7);
        mix(21, r);
        r.s = vec_splat_s16(13);
        mix(21, r);
        r.i = vec_splat_s32(-16);
        mix(21, r);
        r.i = vec_splat_s32(15);
        mix(21, r);
        r.c = vec_add(a.c, b.c);
        mix(22, r);
        r.c = vec_sub(a.c, b.c);
        mix(22, r);
        r.s = vec_add(a.s, b.s);
        mix(22, r);
        r.s = vec_sub(a.s, b.s);
        mix(22, r);
        r.u = vec_add(a.u, b.u);
        mix(22, r);
        r.u = vec_sub(a.u, b.u);
        mix(22, r);
        r.u = vec_sl(a.u, b.u);
        mix(23, r);
        r.u = vec_sr(a.u, b.u);
        mix(23, r);
        r.i = vec_sra(a.i, b.u);
        mix(23, r);
        r.s = vec_sl(a.s, (vector unsigned short)b.s);
        mix(23, r);
        r.s = (vector signed short)vec_sr((vector unsigned short)a.s, (vector unsigned short)b.s);
        mix(23, r);
        r.s = vec_sra(a.s, (vector unsigned short)b.s);
        mix(23, r);
        r.c = vec_sl(a.c, b.c);
        mix(23, r);
        r.c = vec_sr(a.c, b.c);
        mix(23, r);
        r.c = (vector unsigned char)vec_sra((vector signed char)a.c, b.c);
        mix(23, r);
        r.s = vec_unpackh((vector signed char)a.c);
        mix(24, r);
        r.s = vec_unpackl((vector signed char)a.c);
        mix(24, r);
        r.i = vec_unpackh(a.s);
        mix(24, r);
        r.i = vec_unpackl(a.s);
        mix(24, r);
        r.s = vec_mladd(a.s, b.s, c.s);
        mix(25, r);
        r.f = vec_max(a.f, b.f);
        mix(26, r);
        r.f = vec_min(a.f, b.f);
        mix(26, r);
        r.f = vec_re(a.f);
        mix(27, r);
        r.u = (vector unsigned int)vec_cmpgt(a.f, b.f);
        mix(28, r);
        r.u = (vector unsigned int)vec_cmpge(a.f, b.f);
        mix(28, r);
        r.u = (vector unsigned int)vec_cmpeq(a.f, b.f);
        mix(28, r);
        {
            double x, y, z, q;
            unsigned long long bx = ((unsigned long long)a.w[0] << 32) | a.w[1],
                               by = ((unsigned long long)b.w[0] << 32) | b.w[1],
                               bz = ((unsigned long long)c.w[0] << 32) | c.w[1];
            V t;
            if (n & 1) bx = (bx & 0x8000000000000000ull) | (n & 2 ? 0 : 0x7ff8000000000000ull); /* zeros and NaNs too */
            memcpy(&x, &bx, 8);
            memcpy(&y, &by, 8);
            memcpy(&z, &bz, 8);
            __asm__("fsel %0,%1,%2,%3" : "=f"(q) : "f"(x), "f"(z), "f"(y));
            memcpy(&bx, &q, 8);
            t.w[0] = (unsigned int)(bx >> 32);
            t.w[1] = (unsigned int)bx;
            t.w[2] = t.w[3] = 0;
            mix(30, t);
        }
        r.c = vec_pack(a.s, b.s);
        mix(29, r);
        /* vector work leaves the FPSCR alone */
        {
            union {
                double d;
                unsigned int w[2];
            } fs;

            V t;
            double one = 1.0, three = 3.0, q;
            __asm__ volatile("mtfsf 0xff,%0" : : "f"(0.0));
            r.f = vec_madd(a.f, b.f, c.f);
            r.f = vec_add(r.f, a.f);
            r.f = vec_nmsub(r.f, b.f, a.f);
            r.f = vec_max(r.f, c.f);
            r.f = vec_re(r.f);
            __asm__ volatile("" : : "v"(r.f));
            /* (half the time a scalar inexact too) */
            t.w[3] = 0;
            if (n & 1) {
                q = one / three;
                t.w[3] = (unsigned int)(q * 3e9);
            }
            __asm__ volatile("mffs %0" : "=f"(fs.d));
            t.w[0] = fs.w[1];
            t.w[1] = t.w[2] = 0;
            mix(31, t);
        }
        r.s = (vector signed short)vec_pack(a.u, b.u);
        mix(29, r);
    }
    for (i = 0; i < 32; i++) printf("%-9s %08x\n", names[i], h[i]);
    return 0;
}
