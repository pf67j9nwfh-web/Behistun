/* dblq [n]: double-returning libc functions, varargs doubles, float/double conversions */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <locale.h>

int main(int argc, char **argv) {
    const char *s = argc > 1 ? argv[1] : "25";
    double d1 = atof(s), d2 = strtod(s, 0), d3 = 0;
    float f1 = strtof(s, 0);
    long double ld = strtold(s, 0);
    char buf[128];
    int i;
    sscanf(s, "%lf", &d3);
    printf("atof(%s)=%g strtod=%g strtof=%g strtold=%Lg sscanf=%g\n", s, d1, d2, (double)f1, ld, d3);
    printf("argc=%d argv1=%s\n", argc, argc > 1 ? argv[1] : "-");
    printf("strtod 3.25e2=%.17g  -0.0=%g  inf=%g nan=%g  hex=%a\n", strtod("3.25e2", 0), strtod("-0.0", 0),
        strtod("inf", 0), strtod("nan", 0), strtod("0x1.8p3", 0));
    printf("sqrt2=%.17g sin1=%.17g cos1=%.17g tan1=%.17g\n", sqrt(2.0), sin(1.0), cos(1.0), tan(1.0));
    printf("exp1=%.17g log10=%.17g pow=%.17g atan2=%.17g\n", exp(1.0), log(10.0), pow(2.0, 0.5), atan2(1.0, 2.0));
    printf("floor=%g ceil=%g round=%g trunc=%g rint=%g fmod=%g\n", floor(-2.5), ceil(-2.5), round(-2.5), trunc(-2.5),
        rint(2.5), fmod(7.5, 2.0));
    printf("frexp: ");
    {
        int e;
        double m = frexp(1234.5, &e);
        printf("%g %d ", m, e);
    }
    printf("ldexp=%g modf=", ldexp(1.5, 4));
    {
        double ip;
        double fp = modf(3.75, &ip);
        printf("%g %g\n", fp, ip);
    }
    printf("lgamma=%.15g erf=%.15g hypot=%.15g cbrt=%.15g\n", lgamma(5.5), erf(0.5), hypot(3, 4), cbrt(27.0));
    printf("sinf=%.9g sqrtf=%.9g powf=%.9g\n", (double)sinf(1.0f), (double)sqrtf(2.0f), (double)powf(2.0f, 0.5f));
    printf("DBL_EPSILON=%g FLT_MAX=%g DBL_MIN=%g\n", DBL_EPSILON, (double)FLT_MAX, DBL_MIN);
    printf("int->dbl %g uint->dbl %g ll->dbl %g dbl->ll %lld dbl->uint %u\n", (double)-7, (double)4000000000u,
        (double)-9007199254740993LL, (long long)-1e18, (unsigned)3.9e9);
    printf("float round-trip %.9g, (float)1e40=%g, (int)-3.7=%d\n", (double)(float)0.1, (double)(float)1e40, (int)-3.7);
    snprintf(buf, sizeof buf, "%e|%E|%f|%.0f|%10.3f|%-8.2g|%+g", 12345.678, 0.000123, -1.5, 2.5, 3.14159, 1e-5, 42.0);
    printf("fmt %s\n", buf);
    for (i = 0; i < 4; i++) {
        double x = i * 0.1;
        printf("%.20g ", x);
    }
    printf("\n");
    setlocale(LC_NUMERIC, "fr_FR");
    snprintf(buf, sizeof buf, "%.2f", 1.5);
    printf("fr_FR %s (strtod 1,5=%g)\n", buf, strtod("1,5", 0));
    setlocale(LC_NUMERIC, "C");
    printf("isnan=%d isinf=%d signbit=%d copysign=%g nextafter=%.17g\n", isnan(NAN), isinf(-INFINITY), signbit(-0.0),
        copysign(3, -1), nextafter(1.0, 2.0));
    return 0;
}
