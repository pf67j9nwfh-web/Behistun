/* fpprobe2: how FPSCR status bits survive mtfsfi / mtfsb0 / mtfsb1 / mtfsf after an invalid operation */
#include <stdio.h>
#include <string.h>
typedef unsigned int u32;

static u32 fpscr(void) {
    double r;
    u32 w[2];
    asm volatile("mffs %0" : "=f"(r));
    memcpy(w, &r, 8);
    return w[1];
}

static void clr(void) {
    double z = 0.0;
    asm volatile("mtfsf 0xff,%0" ::"f"(z));
}

static volatile double Z = 0.0, O = 1.0;
#define T(name, seq)                                                       \
    do {                                                                   \
        double r, z = Z, o = O;                                            \
        clr();                                                             \
        asm volatile("fdiv %0,%1,%1\n\t" seq : "=&f"(r) : "f"(z), "f"(o)); \
        printf("%-28s %08x\n", name, fpscr());                             \
    } while (0)

int main(void) {
    T("0/0", "");
    T("0/0 mtfsfi 7,0", "mtfsfi 7,0");
    T("0/0 mtfsb0 3", "mtfsb0 3");
    T("0/0 mtfsb0 31", "mtfsb0 31");
    T("0/0 mtfsb1 31", "mtfsb1 31");
    T("0/0 mtfsfi 0,0", "mtfsfi 0,0");
    T("0/0 fadd", "fadd %0,%2,%2");
    T("0/0 fdiv 1/0", "fdiv %0,%2,%1");
    T("0/0 fmul", "fmul %0,%2,%2");
    T("0/0 mtfsfi 7,0 fdiv 1/0", "mtfsfi 7,0\n\tfdiv %0,%2,%1");
    T("0/0 mtfsfi 7,0 mtfsb0 3 1/0", "mtfsfi 7,0\n\tmtfsb0 3\n\tfdiv %0,%2,%1");
    {
        double r, z = Z;
        clr();
        asm volatile("fdivs %0,%1,%1" : "=f"(r) : "f"(z));
        printf("%-28s %08x\n", "fdivs 0/0", fpscr());
    }
    {
        double r, z = Z, o = O;
        clr();
        asm volatile("fdivs %0,%1,%1\n\tfmadd %0,%2,%2,%2" : "=&f"(r) : "f"(z), "f"(o));
        printf("%-28s %08x\n", "fdivs 0/0 fmadd", fpscr());
    }
    {
        double r, m = -O;
        clr();
        asm volatile("frsqrte %0,%1" : "=f"(r) : "f"(m));
        printf("%-28s %08x\n", "frsqrte -1", fpscr());
    }
    return 0;
}
