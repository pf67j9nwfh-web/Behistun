/* memq: big allocations in a 32-bit process, as Photoshop, Illustrator and games make them - one 1 GB malloc,
   how much can be had in 64 MB pieces (capped at 2.5 GB), pages touched, realloc growing to 512 MB keeping
   its contents, calloc zeroed, mmap and vm_allocate of 256-512 MB, valloc / posix_memalign alignment,
   malloc_size, and the space given back. Results in buckets, as the exact limits differ by system.
   gcc -arch ppc -O1 -o memq memq.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <malloc/malloc.h>

int main(void) {
    enum { MB = 1 << 20, PIECE = 64 * MB };

    static char *pieces[64];
    int n = 0, i, ok;
    char *p, *q;
    void *a = 0;
    p = malloc(1024u * MB);
    printf("malloc 1 GB: %s\n", p ? "ok" : "failed");
    if (p) {
        for (i = 0; i < 1024; i++) p[(size_t)i * MB] = (char)i;
        ok = 1;
        for (i = 0; i < 1024; i++)
            if (p[(size_t)i * MB] != (char)i) ok = 0;
        printf("touched 1024 pages: %s\n", ok ? "ok" : "bad");
        free(p);
    }
    while (n < (getenv("MEMQ_ALL") ? 64 : 40) && (pieces[n] = malloc(PIECE))) {
        pieces[n][0] = 1;
        pieces[n][PIECE - 1] = 2;
        n++;
    }
    if (getenv("MEMQ_ALL")) fprintf(stderr, "%d pieces of 64 MB\n", n);
    printf("64 MB pieces: %s\n", n >= 40 ? "40 (2.5 GB) or more" : n >= 24 ? "1.5 GB or more" : "less than 1.5 GB");
    for (i = 0; i < n; i++) free(pieces[i]);
    p = malloc(MB);
    for (i = 0; i < MB; i++) p[i] = (char)(i * 7);
    for (i = 2; i <= 512; i *= 2) {
        q = realloc(p, (size_t)i * MB);
        if (!q) break;
        p = q;
    }
    ok = 1;
    for (i = 0; i < MB; i++)
        if (p[i] != (char)(i * 7)) {
            ok = 0;
            break;
        }
    printf("realloc to 512 MB keeps contents: %s\n", ok ? "yes" : "no");
    printf("malloc_size >= 512 MB: %s\n", malloc_size(p) >= 512u * MB ? "yes" : "no");
    free(p);
    p = calloc(256, MB);
    ok = p != 0;
    if (p)
        for (i = 0; i < 256 * MB; i += 4096 * 7)
            if (p[i]) ok = 0;
    printf("calloc 256 MB zeroed: %s\n", ok ? "yes" : "no");
    free(p);
    p = mmap(0, 512u * MB, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    printf("mmap 512 MB: %s\n", p != MAP_FAILED ? "ok" : "failed");
    if (p != MAP_FAILED) {
        p[0] = 1;
        p[512u * MB - 1] = 2;
        printf("munmap: %d\n", munmap(p, 512u * MB));
    }
    {
        vm_address_t va = 0;
        kern_return_t kr = vm_allocate(mach_task_self(), &va, 256u * MB, VM_FLAGS_ANYWHERE);
        printf("vm_allocate 256 MB: %s, page aligned %s\n", kr ? "failed" : "ok", (va & 4095) ? "no" : "yes");
        if (!kr) {
            ((char *)va)[100] = 5;
            printf("vm_deallocate: %d\n", vm_deallocate(mach_task_self(), va, 256u * MB));
        }
    }
    p = valloc(10000);
    printf("valloc page aligned: %s\n", ((unsigned long)p & 4095) ? "no" : "yes");
    free(p);
    printf("posix_memalign 64 KB: %d, aligned %s\n", posix_memalign(&a, 65536, 100000),
        ((unsigned long)a & 65535) ? "no" : "yes");
    free(a);
    p = malloc(1024u * MB);
    printf("1 GB again after freeing: %s\n", p ? "ok" : "failed");
    free(p);
    {
        malloc_statistics_t st;
        malloc_zone_statistics(NULL, &st);
        printf("zone statistics: %s\n", st.size_in_use < 64u * MB ? "small in use" : "large in use");
    }
    return 0;
}
