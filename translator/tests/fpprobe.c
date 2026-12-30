/* fpprobe: per-instruction FP results and FPSCR, to compare ppcx with SL Rosetta / a G4.
   Build (10.6): gcc -arch ppc -O1 -o fpprobe fpprobe.c */
#include <stdio.h>
#include <string.h>
#include <float.h>
#include <math.h>

typedef unsigned int u32;
typedef unsigned long long u64;
static const double fv[] = {0.0, -0.0, 1.0, -1.0, 0.5, 3.0, 1e-310, -1e-310, 1e308, DBL_MAX, 1.0 / 3.0, 2.0, 0.1, 1e-38,
    1e38, 3.5e38, 1.0 / 0.0, -1.0 / 0.0, 0.0 / 0.0};
#define NV (sizeof fv / sizeof fv[0])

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

static u64 bits(double d) {
    u64 u;
    memcpy(&u, &d, 8);
    return u;
}

#define OP2(name, insn)                                            \
    static double name(double a, double b) {                       \
        double r;                                                  \
        asm volatile(insn " %0,%1,%2" : "=f"(r) : "f"(a), "f"(b)); \
        return r;                                                  \
    }
#define OP3(name, insn)                                                       \
    static double name(double a, double b, double c) {                        \
        double r;                                                             \
        asm volatile(insn " %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(b), "f"(c)); \
        return r;                                                             \
    }
#define OP1(name, insn)                                 \
    static double name(double a) {                      \
        double r;                                       \
        asm volatile(insn " %0,%1" : "=f"(r) : "f"(a)); \
        return r;                                       \
    }

OP2(o_fdiv, "fdiv")
OP2(o_fdivs, "fdivs")
OP2(o_fadd, "fadd")
OP2(o_fsub, "fsub")
OP2(o_fmul, "fmul")
OP2(o_fmuls, "fmuls")
OP2(o_fadds, "fadds")

OP3(o_fmadd, "fmadd")
OP3(o_fnmsubs, "fnmsubs")
OP3(o_fmsub, "fmsub")
OP3(o_fsel, "fsel")
OP3(o_fmadds, "fmadds")
OP1(o_fres, "fres")
OP1(o_frsqrte, "frsqrte")
OP1(o_fctiwz, "fctiwz")
OP1(o_fctiw, "fctiw")
OP1(o_frsp, "frsp")

int main(void) {
    unsigned i, j;

    static const struct {
        const char *n;
        double (*f)(double);
    } u1[] = {{"fres", o_fres}, {"frsqrte", o_frsqrte}, {"fctiwz", o_fctiwz}, {"fctiw", o_fctiw}, {"frsp", o_frsp}};

    static const struct {
        const char *n;
        double (*f)(double, double);
    } u2[] = {{"fdiv", o_fdiv}, {"fdivs", o_fdivs}, {"fadd", o_fadd}, {"fsub", o_fsub}, {"fmul", o_fmul},
        {"fmuls", o_fmuls}, {"fadds", o_fadds}};

    static const struct {
        const char *n;
        double (*f)(double, double, double);
    } u3[] = {{"fmadd", o_fmadd}, {"fnmsubs", o_fnmsubs}, {"fmsub", o_fmsub}, {"fsel", o_fsel}, {"fmadds", o_fmadds}};

    unsigned k;
    for (k = 0; k < sizeof u1 / sizeof u1[0]; k++)
        for (i = 0; i < NV; i++) {
            double r;
            u32 s;
            clr();
            r = u1[k].f(fv[i]);
            s = fpscr();
            printf("%-8s %016llx -> %016llx fpscr %08x\n", u1[k].n, bits(fv[i]), bits(r), s);
        }
    for (k = 0; k < sizeof u2 / sizeof u2[0]; k++)
        for (i = 0; i < NV; i++)
            for (j = 0; j < NV; j++) {
                double r;
                u32 s;
                clr();
                r = u2[k].f(fv[i], fv[j]);
                s = fpscr();
                printf("%-8s %016llx %016llx -> %016llx fpscr %08x\n", u2[k].n, bits(fv[i]), bits(fv[j]), bits(r), s);
            }
    for (k = 0; k < sizeof u3 / sizeof u3[0]; k++)
        for (i = 0; i < NV; i++)
            for (j = 0; j < NV; j += 3) {
                double c = fv[(i * 7 + j) % NV], r;
                u32 s;
                clr();
                r = u3[k].f(fv[i], fv[j], c);
                s = fpscr();
                printf("%-8s %016llx %016llx %016llx -> %016llx fpscr %08x\n", u3[k].n, bits(fv[i]), bits(fv[j]),
                    bits(c), bits(r), s);
            }
    return 0;
}
