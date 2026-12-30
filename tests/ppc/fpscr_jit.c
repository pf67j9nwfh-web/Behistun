/* fpscr_jit: mffs / mtfsfi / mtfsf in hot loops (the JIT compiles them, jit.c native_fp), and the rounding and
   exception bits they set as later FP ops see them. Compared with Snow Leopard (fpscr_jit.sl.txt).
   Built on Snow Leopard: gcc -arch ppc -O1 -o fpscr_jit fpscr_jit.c */
#include <stdio.h>
#include <string.h>

static double rd(void) {
    union {
        double d;
        unsigned long long u;
    } v;

    __asm__ volatile("mffs %0" : "=f"(v.d));
    return v.d;
}

static unsigned fpscr(void) {
    union {
        double d;
        unsigned long long u;
    } v;

    v.d = rd();
    return (unsigned)v.u;
}

static void setfs(unsigned x) {
    union {
        double d;
        unsigned long long u;
    } v;

    v.u = 0xfff8000000000000ull | x;
    __asm__ volatile("mtfsf 255,%0" : : "f"(v.d));
}

static int to_int_nearest(double x) { /* as compiled float -> int with the mode saved and restored */

    union {
        double d;
        int i[2];
    } r;

    double save;
    __asm__ volatile("mffs %0" : "=f"(save));
    __asm__ volatile("mtfsfi 7,0");
    __asm__ volatile("fctiw %0,%1" : "=f"(r.d) : "f"(x));
    __asm__ volatile("mtfsf 255,%0" : : "f"(save));
    return r.i[1];
}

static double add_mode(double a, double b, int mode) {
    double r, save;
    __asm__ volatile("mffs %0" : "=f"(save));
    if (mode == 1)
        __asm__ volatile("mtfsfi 7,1");
    else if (mode == 2)
        __asm__ volatile("mtfsfi 7,2");
    else if (mode == 3)
        __asm__ volatile("mtfsfi 7,3");
    else
        __asm__ volatile("mtfsfi 7,0");
    __asm__ volatile("fadd %0,%1,%2" : "=f"(r) : "f"(a), "f"(b));
    __asm__ volatile("mtfsf 255,%0" : : "f"(save));
    return r;
}

int main(void) {
    int i, m;
    long sum = 0;
    double acc[4] = {0, 0, 0, 0};
    volatile double one = 1.0, tiny = 1e-20, third = 1.0 / 3.0, zero = 0.0;
    setfs(0);
    for (i = 0; i < 200000; i++) sum += to_int_nearest(i * 0.37 + 0.5);
    printf("nearest sum %ld fpscr %08x\n", sum, fpscr());
    for (m = 0; m < 4; m++) {
        double s = 0;
        for (i = 0; i < 50000; i++) s = add_mode(s, third, m) - add_mode(s, third, m) + add_mode(one, tiny, m);
        acc[m] = s;
    }
    for (m = 0; m < 4; m++) {
        union {
            double d;
            unsigned long long u;
        } v;

        v.d = acc[m];
        printf("mode %d: %016llx\n", m, v.u);
    }
    printf("fpscr after modes %08x\n", fpscr() & ~0x0001f000u); /* (FPRF aside) */
    setfs(0);
    {
        volatile double q = one / zero;
        (void)q;
    }
    printf("divide by zero: %08x\n", fpscr() & 0xfff00000u);
    setfs(0);
    {
        volatile double q = one + tiny;
        (void)q;
    }
    printf("inexact: %08x\n", fpscr() & 0xfff00000u);
    setfs(0);
    {
        volatile double q = zero / zero;
        (void)q;
    }
    printf("0/0: %08x\n", fpscr() & 0xfff00000u);
    setfs(0x00000003);
    printf("RN 3 kept: %08x\n", fpscr() & 0xff);
    {
        volatile double q = one / 3.0;

        union {
            double d;
            unsigned long long u;
        } v;

        v.d = q;
        printf("1/3 toward -inf: %016llx\n", v.u);
    }
    setfs(0);
    {
        volatile double q = one / 3.0;

        union {
            double d;
            unsigned long long u;
        } v;

        v.d = q;
        printf("1/3 nearest: %016llx\n", v.u);
    }
    return 0;
}
