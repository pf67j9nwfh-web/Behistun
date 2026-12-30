/* faults: which signal and code a bad memory access gives (Leopard on a G5: a 64-bit program's page zero is not mapped,
 * so SIGSEGV there) */
#include <stdio.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>
static sigjmp_buf jb;
static volatile int sg, cd;
static void *volatile ad;

static void h(int s, siginfo_t *i, void *u) {
    sg = s;
    cd = i->si_code;
    ad = i->si_addr;
    siglongjmp(jb, 1);
}

static void t(const char *n, volatile char *p, int w) {
    sg = 0;
    if (!sigsetjmp(jb, 1)) {
        if (w == 2)
            ((void (*)(void))p)();
        else if (w)
            *p = 1;
        else
            (void)*p;
    }
    printf("%-34s signal %d code %d address off %ld\n", n, sg, cd, sg ? (long)((char *)ad - (char *)p) : 0L);
}

int main(void) {
    struct sigaction sa;
    sa.sa_sigaction = h;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    char *ro = mmap(0, 65536, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0),
         *no = mmap(0, 65536, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0),
         *un = mmap(0, 1 << 20, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    munmap(un, 1 << 20);
    t("read null", 0, 0);
    t("read 16", (char *)16, 0);
    t("write 16", (char *)16, 1);
    t("read 0x7000", (char *)0x7000, 0);
    t("read 0xf0001000", (char *)0xf0001000ul, 0);
    if (sizeof(long) == 8) {
        t("read 0x700000000000", (char *)(0x7000000ul << 20), 0);
        t("read a wild address", (char *)(0x41414141ul << 31 << 1), 0);
    }
    t("write a read-only page", ro + 100, 1);
    t("read a PROT_NONE page", no + 100, 0);
    t("write a PROT_NONE page", no + 100, 1);
    t("read an unmapped page", un + 70000, 0);
    t("write an unmapped page", un + 70000, 1);
    t("write the program's code", (char *)*(void **)&(void *[]){(void *)t}[0], 1);
    return 0;
}
