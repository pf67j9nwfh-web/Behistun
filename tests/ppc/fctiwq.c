/* fctiwq: fctiw / fctiwz and the FPSCR - results and the FPSCR after each, with earlier operations' exceptions
   pending around them (overflow, divide by zero, inexact), FPRF after a conversion that follows an operation, the
   range ends, NaN and out of range (VXCVI), the record forms (CR1), and a loop like Photoshop's Radial Blur.
   Build (Snow Leopard): gcc -arch ppc -O1 -o fctiwq fctiwq.c */
#include <stdio.h>
#include <string.h>

typedef union {
    double d;
    unsigned long long u;
    unsigned int w[2];
} dw;

static unsigned int get_fpscr(void) {
    dw f;
    __asm__ volatile("mffs %0" : "=f"(f.d));
    return f.w[1];
}

static void set_fpscr(unsigned int v) {
    dw f;
    f.w[0] = 0;
    f.w[1] = v;
    __asm__ volatile("mtfsf 255,%0" : : "f"(f.d));
}

static unsigned int ctiwz(double x) {
    dw r;
    __asm__ volatile("fctiwz %0,%1" : "=f"(r.d) : "f"(x));
    return r.w[1];
}

static unsigned int ctiw(double x) {
    dw r;
    __asm__ volatile("fctiw %0,%1" : "=f"(r.d) : "f"(x));
    return r.w[1];
}

static unsigned int ctiwz_rc(double x, unsigned int *cr) {
    dw r;
    unsigned int c;
    __asm__ volatile("fctiwz. %0,%2\n\tmfcr %1" : "=f"(r.d), "=r"(c) : "f"(x) : "cr1");
    *cr = (c >> 24) & 15;
    return r.w[1];
}

static void one(const char *name, double x, int z) {
    unsigned int r, f;
    set_fpscr(0);
    r = z ? ctiwz(x) : ctiw(x);
    f = get_fpscr();
    printf("%-8s %-22s -> %08x  fpscr %08x\n", z ? "fctiwz" : "fctiw", name, r, f);
}

int main(void) {
    volatile double big = 1e308, ten = 10.0, three = 3.0, zero = 0.0, one_ = 1.0;
    double nan;
    dw n;
    n.u = 0x7ff8000000000000ULL;
    nan = n.d;
    unsigned int r, f, cr;
    int i;

    one("2.5", 2.5, 1);
    one("-2.5", -2.5, 1);
    one("3.0", 3.0, 1);
    one("0.0", 0.0, 1);
    one("-0.0", -0.0, 1);
    one("0.75", 0.75, 1);
    one("-0.75", -0.75, 1);
    one("2147483647.0", 2147483647.0, 1);
    one("2147483647.5", 2147483647.5, 1);
    one("2147483648.0", 2147483648.0, 1);
    one("-2147483648.0", -2147483648.0, 1);
    one("-2147483648.5", -2147483648.5, 1);
    one("-2147483649.0", -2147483649.0, 1);
    one("1e20", 1e20, 1);
    one("-1e20", -1e20, 1);
    one("NaN", nan, 1);
    one("2.5", 2.5, 0);
    one("3.5", 3.5, 0);
    one("-2.5", -2.5, 0);
    one("2147483647.4", 2147483647.4, 0);
    one("2147483647.5", 2147483647.5, 0);
    one("NaN", nan, 0);

    /* earlier exceptions pending, then a conversion, then mffs */
    set_fpscr(0);
    {
        volatile double o = big * ten;
        (void)o;
    }
    r = ctiwz(2.5);
    f = get_fpscr();
    printf("overflow then fctiwz 2.5     -> %08x  fpscr %08x\n", r, f);
    set_fpscr(0);
    {
        volatile double o = one_ / zero;
        (void)o;
    }
    r = ctiwz(3.0);
    f = get_fpscr();
    printf("divide by 0 then fctiwz 3.0  -> %08x  fpscr %08x\n", r, f);
    set_fpscr(0);
    {
        volatile double o = one_ / three;
        (void)o;
    }
    r = ctiwz(3.0);
    f = get_fpscr();
    printf("inexact then fctiwz 3.0      -> %08x  fpscr %08x\n", r, f);
    set_fpscr(0);
    {
        volatile double o = one_ / three;
        (void)o;
    }
    r = ctiwz(nan);
    f = get_fpscr();
    printf("inexact then fctiwz NaN      -> %08x  fpscr %08x\n", r, f);
    /* FPRF: an operation's result class, then a conversion; and the other way round */
    set_fpscr(0);
    {
        volatile double o = zero - one_;
        (void)o;
        r = ctiwz(5.0);
    }
    f = get_fpscr();
    printf("fsub (negative) then fctiwz  -> %08x  fpscr %08x\n", r, f);
    set_fpscr(0);
    r = ctiwz(0.25);
    {
        volatile double o = zero - one_;
        (void)o;
    }
    f = get_fpscr();
    printf("fctiwz then fsub (negative)  -> %08x  fpscr %08x\n", r, f);
    /* sticky XX with FX: XX already set, a new inexact conversion (no new FX) */
    set_fpscr(0x02000000);
    r = ctiwz(1.5);
    f = get_fpscr();
    printf("XX set, fctiwz 1.5           -> %08x  fpscr %08x\n", r, f);
    /* the record form */
    set_fpscr(0);
    r = ctiwz_rc(1.5, &cr);
    f = get_fpscr();
    printf("fctiwz. 1.5                  -> %08x  fpscr %08x  cr1 %x\n", r, f, cr);
    set_fpscr(0);
    r = ctiwz_rc(nan, &cr);
    f = get_fpscr();
    printf("fctiwz. NaN                  -> %08x  fpscr %08x  cr1 %x\n", r, f, cr);

    /* a loop like Radial Blur's: products converted to ints, summed */
    {
        float tab[1024];
        unsigned int sum = 0;
        float a = 0.37f, b = 1.91f;
        for (i = 0; i < 1024; i++) tab[i] = (float)((i * 37) % 1000) / 7.0f;
        set_fpscr(0);
        for (i = 0; i < 200000; i++) {
            float v = tab[i & 1023], w = tab[(i * 7) & 1023];
            sum += ctiwz(a * v) + ctiwz(b * w) * 3 + ctiwz(a * w - b * v);
        }
        f = get_fpscr();
        printf("loop: sum %08x\n", sum);
        printf("loop: fpscr %08x\n", f);
    }
    return 0;
}
