/* fpover: overflow and underflow in arithmetic and libm (exp gave DBL_MAX for inf) - differential test */
#include <stdio.h>
#include <math.h>
#include <fenv.h>

int main(void) {
    volatile double big = 1e300, x;
    volatile float fb = 3e38f;
    printf("mul %g fmadd %g add %g\n", big * big, big * big + 1.0, big * 1e10 + big);
    printf("fmuls %g fadds %g\n", (double)(fb * fb), (double)(fb + fb));
    printf("ldexp %g scalbn %g\n", ldexp(1.0, 2000), scalbn(1.0, 2000));
    for (x = 700; x <= 720; x += 5) printf("exp(%g) = %g\n", x, exp(x));
    printf("exp(1e4) %g exp(-1e4) %g expm1(1e4) %g pow(10,400) %g cosh(1e4) %g\n", exp(1e4), exp(-1e4), expm1(1e4),
        pow(10, 400), cosh(1e4));
    {
        int r[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD}, i;
        for (i = 0; i < 4; i++) {
            fesetround(r[i]);
            printf("round %d: mul %g div %.20g\n", i, big * big, 1.0 / 3.0);
        }
        fesetround(FE_TONEAREST);
    }
    printf("tiny %g\n", 1e-300 * 1e-300);
    return 0;
}
