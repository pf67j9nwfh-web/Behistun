/* fpexp3: exp(1e4) after each kind of printf conversion and libm call (it gave DBL_MAX in numfmt) */
#include <stdio.h>
#include <math.h>
static volatile double big = 1e4, v = 123.456;
#define T(what, stmt)                                   \
    do {                                                \
        stmt;                                           \
        printf("after %-10s exp %g\n", what, exp(big)); \
    } while (0)

int main(void) {
    char b[200];
    T("nothing", (void)0);
    T("%f", snprintf(b, sizeof b, "%f", v));
    T("%.2f", snprintf(b, sizeof b, "%.2f", v));
    T("%e", snprintf(b, sizeof b, "%e", v));
    T("%g", snprintf(b, sizeof b, "%g", v));
    T("%.0f", snprintf(b, sizeof b, "%.0f", v));
    T("%d", snprintf(b, sizeof b, "%d", (int)v));
    T("lround", (void)lround(v));
    T("%f 1e6", snprintf(b, sizeof b, "%f", 1e6));
    T("%.6f big", snprintf(b, sizeof b, "%.6f", 1.79e308));
    T("%f inf", snprintf(b, sizeof b, "%f", INFINITY));
    T("exp", (void)exp(big));
    printf("%g %g\n", exp(big), exp(big));
    {
        double e = exp(big), s = sqrt(1e6);
        printf("pair %g %g\n", e, s);
    }
    printf("direct %.6f %.6f\n", exp(big), sqrt(1e6));
    return 0;
}
