/* fpthread.c: does floating point give the same results on a second thread as on the main
   thread? (iWork '09's high-quality 3D chart renderer, on its own thread, drew the chart with the
   bars stretched along the depth axis.) Prints float/double math, libm, the FPSCR and a
   float->int conversion on both, and "same" / "DIFFERENT".
   gcc -arch ppc -O1 -o fpthread fpthread.c */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <pthread.h>

static char out[2][2048];
static volatile float fin[4] = {0.3f, 1.7f, -2.25f, 1e-39f};

static void work(char *o) {
    int n = 0;

    union {
        double d;
        unsigned long long u;
    } fs;

    float a = fin[0], b = fin[1], c = fin[2], dn = fin[3];
    double x = a, y = b;
    __asm__ volatile("mffs %0" : "=f"(fs.d));
    n += sprintf(o + n, "fpscr %08llx\n", fs.u & 0xffffffffull);
    n += sprintf(o + n, "f: %a %a %a %a\n", a * b, a / b, a + c, sqrtf(b));
    n += sprintf(o + n, "d: %a %a %a\n", x * y, x / y, sqrt(y));
    n += sprintf(o + n, "libm: %a %a %a %a %a\n", sinf(a), cosf(b), tanf(a), atan2f(a, b), powf(b, a));
    n += sprintf(o + n, "libm d: %a %a %a %a\n", sin(x), cos(y), tan(x), exp(y));
    n += sprintf(o + n, "denormal: %a %a\n", dn * 2.0f, dn * a);
    n += sprintf(o + n, "fma-ish: %a\n", a * b + c);
    n += sprintf(o + n, "to int: %d %d %u\n", (int)(c * 3.7f), (int)(b * 1e9f), (unsigned)(b * 3e9f));
    {
        float m[16];
        int i;
        for (i = 0; i < 16; i++) m[i] = (float)i * a - c;
        float s = 0;
        for (i = 0; i < 16; i++) s += m[i] * m[(i * 5) & 15];
        n += sprintf(o + n, "matrix: %a\n", s);
    }
}

static void *thr(void *p) {
    (void)p;
    work(out[1]);
    return 0;
}

int main(void) {
    pthread_t t;
    work(out[0]);
    pthread_create(&t, 0, thr, 0);
    pthread_join(t, 0);
    printf("main thread:\n%s\nsecond thread:\n%s\n%s\n", out[0], out[1], strcmp(out[0], out[1]) ? "DIFFERENT" : "same");
    return 0;
}
