/* fpexp2: exp's overflow after other libm calls, in numfmt's order (it gave DBL_MAX there) */
#include <stdio.h>
#include <math.h>
#include <fenv.h>

int main(void) {
    volatile double xs[] = {0, 0.5, 1, 2.5, 17.3, 45, 99.99, 100, 123.456, 1e6, -7.25, 0.001};
    int i;
    for (i = 0; i < (int)(sizeof xs / sizeof xs[0]); i++) {
        double x = xs[i], ip, s, e, p, m;
        s = sqrt(fabs(x));
        printf("%g sqrt round %d", x, fegetround());
        e = exp(x / 100);
        printf(" exp %g round %d", e, fegetround());
        p = pow(10, floor(x > 0 ? log10(x) : 0));
        m = modf(x, &ip);
        printf(" pow %g modf %g round %d lround %ld\n", p, m, fegetround(), lround(x));
        printf("  again exp %g, %g\n", exp(x / 100), exp(1e4));
    }
    return 0;
}
