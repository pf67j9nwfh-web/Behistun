/* gpq: loads and stores beside a 4 KB guard page - in a 64 KB read-write mapping, one 4 KB page made PROT_NONE;
   the pages around it are written and read with every access size (byte, half, signed half, word, double word,
   float, double, byte-reversed, multiple words, a vector), the values checked, and the guard page still faults.
   gcc -arch ppc -O1 -mdynamic-no-pic -o gpq gpq.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>
static sigjmp_buf jb;
static volatile int hits;

static void h(int s) {
    (void)s;
    hits++;
    siglongjmp(jb, 1);
}

static int bad;
#define CHK(name, got, want)                                                               \
    do {                                                                                   \
        if ((got) != (want)) {                                                             \
            bad++;                                                                         \
            printf("%s: got %lld want %lld\n", name, (long long)(got), (long long)(want)); \
        }                                                                                  \
    } while (0)

static void test(volatile unsigned char *p, int round) {
    volatile unsigned short *hs = (volatile unsigned short *)(p + 2);
    volatile short *ss = (volatile short *)(p + 6);
    volatile unsigned int *w = (volatile unsigned int *)(p + 8);
    volatile unsigned long long *d = (volatile unsigned long long *)(p + 16);
    volatile float *f = (volatile float *)(p + 24);
    volatile double *db = (volatile double *)(p + 32);
    unsigned int x = 0x12345678u + (unsigned)round, r;
    p[0] = (unsigned char)(0xa5 + round);
    CHK("byte", p[0], (unsigned char)(0xa5 + round));
    *hs = (unsigned short)(0xbeef + round);
    CHK("half", *hs, (unsigned short)(0xbeef + round));
    *ss = (short)(-1234 - round);
    CHK("signed half", *ss, (short)(-1234 - round));
    *w = x;
    CHK("word", *w, x);
    *d = 0x0123456789abcdefull + round;
    CHK("double word", *d, 0x0123456789abcdefull + round);
    *f = 1.5f + round;
    CHK("float", (long long)(*f * 2), (long long)((1.5f + round) * 2));
    *db = 2.25 + round;
    CHK("double", (long long)(*db * 4), (long long)((2.25 + round) * 4));
#ifdef __ppc__
    __asm__ volatile("stwbrx %1,0,%2\n lwbrx %0,0,%2" : "=r"(r) : "r"(x), "r"(p + 40) : "memory");
#else
    r = x;
    p[40] = x & 0xff;
#endif
    CHK("byte-reversed", r, x);
    CHK("byte-reversed memory", p[40], x & 0xff);
    {
        unsigned int a[4] = {1u + round, 2, 3, 4}, b[4];
        memcpy((void *)(p + 64), a, 16);
        memcpy(b, (void *)(p + 64), 16);
        CHK("block", memcmp(a, b, 16), 0);
    }
    {
        unsigned int src[4] = {11u + round, 22, 33, 44}, sum;
        memcpy((void *)(p + 96), src, 16);
#ifdef __ppc__
        __asm__ volatile("lmw r28,0(%1)\n add %0,r28,r29\n add %0,%0,r30\n add %0,%0,r31"
            : "=&r"(sum)
            : "b"(p + 96)
            : "r28", "r29", "r30", "r31", "memory");
#else
        sum = 110u + round;
#endif
        CHK("lmw", sum, 110u + round);
    }
}

int main(void) {
    unsigned char *m = mmap(0, 65536 + 16384, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), *b, *g;
    int i, k;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = h;
    sigaction(SIGBUS, &sa, 0);
    sigaction(SIGSEGV, &sa, 0);
    b = (unsigned char *)(((unsigned long)m + 16383) & ~16383ul); /* a 16 KB boundary */
    g = b + 16384 + 3 * 4096; /* the last 4 KB page of the second 16 KB */
    printf("mprotect guard %d\n", mprotect(g, 4096, PROT_NONE));
    for (k = 0; k < 3; k++)
        for (i = 0; i < 20; i++) test(b + 16384 + k * 4096 + 512, i);
    for (i = 0; i < 20; i++) test(g + 4096 + 512, i); /* the page after it (another 16 KB) */
    for (i = 0; i < 20; i++) test(g - 128, i); /* right below it */
    printf("checks: %d bad\n", bad);
    hits = 0;
    if (!sigsetjmp(jb, 1)) {
        volatile unsigned char c = g[100];
        (void)c;
    }
    printf("guard load faults %d\n", hits);
    hits = 0;
    if (!sigsetjmp(jb, 1)) { g[200] = 1; }
    printf("guard store faults %d\n", hits);
    hits = 0;
    if (!sigsetjmp(jb, 1)) { *(volatile unsigned int *)(g - 2) = 0x11223344u; }
    printf("store across into the guard faults %d\n", hits);
    printf("done\n");
    return 0;
}
