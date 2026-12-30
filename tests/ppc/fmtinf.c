/* fmtinf: printf of infinities, NaNs and extremes in each conversion (%f of inf gave DBL_MAX's digits) */
#include <stdio.h>
#include <math.h>
#include <float.h>

int main(void) {
    volatile double v[] = {INFINITY, -INFINITY, NAN, DBL_MAX, DBL_MIN, 1e300, 0.0, -0.0, 5e-324};
    int i;
    for (i = 0; i < (int)(sizeof v / sizeof v[0]); i++)
        printf("[%f] [%.6f] [%e] [%g] [%a] [%.0f] [%10.3f] [%F]\n", v[i], v[i], v[i], v[i], v[i],
            v[i] > 1e20 ? 1.0 : v[i], v[i] > 1e20 ? 1.0 : v[i], v[i]);
    {
        char b[400];
        snprintf(b, sizeof b, "%f", exp(1e4));
        printf("snprintf exp(1e4) %%f: %.40s\n", b);
    }
    {
        double e = exp(1e4);
        printf("isinf %d bits %08x%08x\n", isinf(e), (unsigned)(*(unsigned long long *)&e >> 32),
            (unsigned)*(unsigned long long *)&e);
    }
    return 0;
}
