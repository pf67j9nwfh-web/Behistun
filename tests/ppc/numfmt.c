/* numfmt: math and number formatting a chart axis needs (log10, pow, floor, ceil, fmod, modf, rint,
   printf %g/%f, CFNumberFormatter) - differential test */
#include <stdio.h>
#include <math.h>
#include <float.h>
#include <CoreFoundation/CoreFoundation.h>

static void cf(CFNumberFormatterRef f, double v) {
    CFNumberRef n = CFNumberCreate(0, kCFNumberDoubleType, &v);
    CFStringRef s = CFNumberFormatterCreateStringWithNumber(0, f, n);
    char b[128] = "";
    if (s) {
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(s);
    }
    printf("  cf %g -> \"%s\"\n", v, b);
    CFRelease(n);
}

int main(void) {
    volatile double xs[] = {0, 0.5, 1, 2.5, 17.3, 45, 99.99, 100, 123.456, 1e6, -7.25, 0.001};
    int i;
    for (i = 0; i < (int)(sizeof xs / sizeof xs[0]); i++) {
        double x = xs[i], ip;
        printf(
            "%g: log10 %.6f floor %g ceil %g rint %g round %g trunc %g fmod3 %g modf %g/%g pow10 %g exp %.6f sqrt %.6f\n",
            x, x > 0 ? log10(x) : 0, floor(x), ceil(x), rint(x), round(x), trunc(x), fmod(x, 3), modf(x, &ip), ip,
            pow(10, floor(x > 0 ? log10(x) : 0)), exp(x / 100), sqrt(fabs(x)));
        printf("  %%f %f %%.2f %.2f %%e %e %%g %g %%.0f %.0f %%d %d lround %ld\n", x, x, x, x, x, (int)x, lround(x));
    }
    {
        double r = 123.0, step = pow(10, floor(log10(r))), nice = ceil(r / step) * step;
        printf("axis: max %g step %g nice %g ticks", r, step, nice);
        for (i = 0; i <= 5; i++) printf(" %g", nice * i / 5);
        printf("\n");
    }
    {
        CFLocaleRef loc = CFLocaleCreate(0, CFSTR("en_US"));
        CFNumberFormatterRef f = CFNumberFormatterCreate(0, loc, kCFNumberFormatterDecimalStyle);
        CFNumberFormatterRef g = CFNumberFormatterCreate(0, loc, kCFNumberFormatterNoStyle);
        int k;
        printf("decimal:\n");
        for (k = 0; k < 6; k++) cf(f, xs[k + 2]);
        printf("nostyle:\n");
        for (k = 0; k < 6; k++) cf(g, xs[k + 2]);
        CFNumberFormatterSetFormat(f, CFSTR("#,##0.##"));
        printf("format #,##0.##:\n");
        for (k = 0; k < 6; k++) cf(f, xs[k + 2]);
    }
    {
        CFStringRef s = CFStringCreateWithFormat(0, 0, CFSTR("%g %.1f %d %@"), 45.0, 99.99, 7, CFSTR("x"));
        char b[64];
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        printf("CFStringCreateWithFormat: %s\n", b);
        printf("CFStringGetDoubleValue: %g\n", CFStringGetDoubleValue(CFSTR("123.5")));
    }
    return 0;
}
