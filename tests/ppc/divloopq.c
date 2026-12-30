/* divloopq: the compiler runtime's 64-bit shift-and-subtract division loop (divloopq_s.s), on random and edge
   inputs - every register it touches, ctr, xer and cr afterwards - and a timing-free checksum over many runs.
   Build (Snow Leopard): gcc -arch ppc -O1 -o divloopq divloopq.c divloopq_s.s */
#include <stdio.h>
typedef unsigned int u32;
typedef unsigned long long u64;
extern void dl(u32 *s);
static u32 seed = 12345;

static u32 rnd(void) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) ^ (seed << 13);
}

static void show(const char *what, u32 *s) {
    printf("%-26s r0 %08x r3 %08x r4 %08x r7 %08x r8 %08x r9 %08x r10 %08x ctr %08x xer %08x cr %08x\n", what, s[0],
        s[1], s[2], s[5], s[6], s[7], s[8], s[9], s[10], s[11]);
}

/* a division as the runtime sets it up: dividend in r3:r4, remainder r7:r8 = 0, divisor r5:r6, 64 turns, CA 0 */
static void divide(const char *what, u64 n, u64 d, u32 xer, u32 cr, u32 turns) {
    u32 s[12];
    s[0] = 0x11111111;
    s[1] = (u32)(n >> 32);
    s[2] = (u32)n;
    s[3] = (u32)(d >> 32);
    s[4] = (u32)d;
    s[5] = 0;
    s[6] = 0;
    s[7] = 0x22222222;
    s[8] = 0xffffffff;
    s[9] = turns;
    s[10] = xer;
    s[11] = cr;
    dl(s);
    show(what, s);
}

int main(void) {
    int i;
    u32 sum = 0;
    divide("100/7", 100, 7, 0, 0, 64);
    divide("1e18/3", 1000000000000000000ULL, 3, 0, 0, 64);
    divide("max/1", 0xffffffffffffffffULL, 1, 0, 0, 64);
    divide("max/max", 0xffffffffffffffffULL, 0xffffffffffffffffULL, 0, 0, 64);
    divide("5/0", 5, 0, 0, 0, 64);
    divide("0/5", 0, 5, 0, 0, 64);
    divide("big/2^63", 0xfedcba9876543210ULL, 0x8000000000000000ULL, 0, 0, 64);
    divide("big/(2^63+5)", 0xfedcba9876543210ULL, 0x8000000000000005ULL, 0, 0, 64);
    divide("2^32+1 / 2^32", 0x100000001ULL, 0x100000000ULL, 0, 0, 64);
    divide("100/7, CA set", 100, 7, 0x20000000, 0, 64);
    divide("100/7, SO set", 100, 7, 0x80000000, 0x0f0f0f0f, 64);
    divide("100/7, xer all", 100, 7, 0xe000007f, 0xffffffff, 64);
    divide("100/7, 1 turn", 100, 7, 0, 0, 1);
    divide("100/7, 5 turns", 100, 7, 0, 0, 5);
    divide("100/7, 33 turns", 100, 7, 0, 0, 33);
    divide("100/7, 70 turns", 100, 7, 0, 0, 70);
    for (i = 0; i < 12; i++) {
        char nm[32];
        u64 n = ((u64)rnd() << 32) | rnd(), d = i & 1 ? rnd() : ((u64)(rnd() >> (i % 31)) << 32) | rnd();
        sprintf(nm, "random %d", i);
        divide(nm, n, d, (i & 2) ? 0x20000000 : 0, 0, 64);
    }
    /* many divisions: a checksum of every register afterwards */
    for (i = 0; i < 20000; i++) {
        u32 s[12], k;
        for (k = 0; k < 12; k++) s[k] = rnd();
        s[5] = 0;
        s[6] = 0;
        s[9] = 1 + (rnd() % 64);
        s[10] &= 0xe000007f;
        if (i & 1) s[3] >>= (rnd() % 32);
        dl(s);
        for (k = 0; k < 12; k++) sum = sum * 31 + s[k];
    }
    printf("20000 divisions: checksum %08x\n", sum);
    return 0;
}
