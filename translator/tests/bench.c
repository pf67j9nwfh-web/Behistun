/* bench: a few CPU-bound loops (integer, memory, calls, floating point) timed separately, for
   comparing ppcx (interpreter, JIT) with Rosetta. Prints a checksum so the work is not optimised away.
   Build (10.6): gcc -arch ppc -O2 -o bench bench.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static unsigned sieve(int n) {
    char *s = calloc((size_t)n, 1);
    unsigned c = 0;
    int i, j;
    for (i = 2; i < n; i++)
        if (!s[i]) {
            c++;
            for (j = i + i; j < n; j += i) s[j] = 1;
        }
    free(s);
    return c;
}

static unsigned fib(unsigned n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

static unsigned crc(const unsigned char *p, size_t n) {
    unsigned c = 0xffffffffu;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static double fpw(int n) {
    double s = 0, x = 1.0;
    int i;
    for (i = 1; i <= n; i++) {
        x = x * 1.0000001 + 0.5 / i;
        s += x / (i + 1.0);
    }
    return s;
}

static int cmpi(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

int main(void) {
    double t0, t;
    unsigned sum = 0;
    int i;
    t0 = now();
    sum += sieve(4000000);
    t = now();
    printf("sieve      %6.3f s\n", t - t0);
    t0 = now();
    sum += fib(30);
    t = now();
    printf("fib(30)    %6.3f s\n", t - t0);
    {
        unsigned char *b = malloc(4 << 20);
        for (i = 0; i < (4 << 20); i++) b[i] = (unsigned char)(i * 7);
        t0 = now();
        sum += crc(b, 4 << 20);
        t = now();
        printf("crc 4 MB   %6.3f s\n", t - t0);
        t0 = now();
        for (i = 0; i < 50; i++) {
            memmove(b + 1, b, (4 << 20) - 1);
            sum += b[i];
        }
        t = now();
        printf("memmove    %6.3f s\n", t - t0);
        free(b);
    }
    {
        int *a = malloc(sizeof(int) * 1000000);
        unsigned r = 1;
        for (i = 0; i < 1000000; i++) {
            r = r * 1103515245u + 12345u;
            a[i] = (int)(r >> 1);
        }
        t0 = now();
        qsort(a, 1000000, sizeof(int), cmpi);
        t = now();
        printf("qsort 1M   %6.3f s\n", t - t0);
        sum += (unsigned)a[500000];
        free(a);
    }
    t0 = now();
    {
        double d = fpw(5000000);
        sum += (unsigned)d;
    }
    t = now();
    printf("fp loop    %6.3f s\n", t - t0);
    printf("checksum %08x\n", sum);
    return 0;
}
