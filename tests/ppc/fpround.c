/* fpround: the rounding mode left by libm calls (a call left it changed: exp gave DBL_MAX for inf) */
#include <stdio.h>
#include <math.h>
#include <fenv.h>
#define T(e)                                                                     \
    do {                                                                         \
        volatile double r = (e);                                                 \
        printf("%-14s %-12g round %d mul %g\n", #e, r, fegetround(), big * big); \
    } while (0)

int main(void) {
    volatile double big = 1e300, x = 2.5, ip;
    T(log10(x));
    T(floor(x));
    T(ceil(x));
    T(rint(x));
    T(round(x));
    T(trunc(x));
    T(fmod(x, 3));
    T(modf(x, &ip));
    T(pow(10, x));
    T(exp(x));
    T(sqrt(x));
    T(nearbyint(x));
    T((double)lround(x));
    T((double)lrint(x));
    T((double)(long long)x);
    T((double)(int)x);
    T(fabs(-x));
    T(copysign(x, -1));
    T(remainder(x, 2));
    {
        char b[64];
        snprintf(b, sizeof b, "%f %g %e", x, x, x);
        printf("snprintf %s round %d\n", b, fegetround());
    }
    T(exp(1e4));
    return 0;
}
