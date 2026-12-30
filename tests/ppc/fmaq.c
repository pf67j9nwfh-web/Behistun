/* fmaq: fused multiply-add - fmadd/fmadds and AltiVec vmaddfp/vnmsubfp keep the product unrounded on PowerPC.
   fmaq.sl.txt is the PowerPC result worked out by hand (the product's low bits: 2^-24, 2^-54, 2^-25), not
   Rosetta's: Rosetta rounds the product in fmadd and vmaddfp and prints 0 there (fmaq.rosetta.txt). */
#include <stdio.h>
#include <altivec.h>

static float fmadds_(float a, float b, float c) {
    float r;
    __asm__("fmadds %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(b), "f"(c));
    return r;
}

static double fmadd_(double a, double b, double c) {
    double r;
    __asm__("fmadd %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(b), "f"(c));
    return r;
}

static double fnmsub_(double a, double b, double c) {
    double r;
    __asm__("fnmsub %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(b), "f"(c));
    return r;
}

int main(void) {
    volatile float a = 1.0f + 1.0f / 4096, c = -(1.0f + 1.0f / 2048);
    volatile double da = 1.0 + 1.0 / 134217728.0, dc = -(1.0 + 1.0 / 67108864.0);

    union {
        vector float v;
        float f[4];
    } x, y, z, r;

    int i;
    printf("fmadds  %a\n", fmadds_(a, a, c));
    printf("fmuls+fadds %a\n", (float)(a * a) + c);
    printf("fmadd   %a\n", fmadd_(da, da, dc));
    printf("fnmsub  %a\n", fnmsub_(da, da, -dc));
    for (i = 0; i < 4; i++) {
        x.f[i] = a;
        y.f[i] = a * (i + 1) / (i + 1);
        z.f[i] = c;
    }
    y.f[1] = 3.0f;
    z.f[1] = -3.0f * a;
    y.f[2] = 1.0f / 3;
    x.f[2] = 3.0f;
    z.f[2] = -1.0f;
    r.v = vec_madd(x.v, y.v, z.v);
    printf("vmaddfp  %a %a %a %a\n", r.f[0], r.f[1], r.f[2], r.f[3]);
    r.v = vec_nmsub(x.v, y.v, z.v);
    printf("vnmsubfp %a %a %a %a\n", r.f[0], r.f[1], r.f[2], r.f[3]);
    return 0;
}
