/* code written again in place: after sys_icache_invalidate the new instructions run, also for a short piece in the
   middle of a cache line gcc -arch ppc -o icflush icflush.c */
#include <stdio.h>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>

int main(void) {
    unsigned *p = mmap(0, 4096, 7, MAP_ANON | MAP_PRIVATE, -1, 0);
    int i, bad = 0;
    for (i = 0; i < 200; i++) {
        unsigned *q = p + i % 50; /* (starts anywhere in a cache line) */
        /* li r3,i; blr */
        q[0] = 0x38600000 | i;
        q[1] = 0x4e800020;
        sys_icache_invalidate(q, i & 1 ? 8 : 5);
        if (((int (*)(void))q)() != i) bad++;
        q[0] = 0x38600000 | (i + 1000);
        sys_icache_invalidate(q, 4);
        if (((int (*)(void))q)() != i + 1000) bad++;
    }
    printf("stale results: %d\n", bad);
    return 0;
}
