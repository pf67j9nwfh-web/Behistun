/* mpq: memory protection as programs rely on it - a store to a read-only mapping and a load from a PROT_NONE one
   raise a signal (which, its code, the address), mprotect back to read-write makes them work, and a write
   barrier: a handler that makes the page writable and returns, the store then done (garbage collectors, Java).
   Ranges are 16 KB-aligned and whole (ppcx's host pages are 16 KB). gcc -arch ppc -O1 -o mpq mpq.c */
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <sys/mman.h>
#include <pthread.h>

static sigjmp_buf jb;
static volatile int hits, signo, code;
static volatile char *addr;
static char *g_page;
static volatile int barrier;

static void jump(int s, siginfo_t *si, void *uc) {
    hits++;
    signo = s;
    code = si->si_code;
    addr = si->si_addr;
    siglongjmp(jb, 1);
}

static void unprotect(int s, siginfo_t *si, void *uc) { /* the write barrier: note, open, retry */
    char *a = si->si_addr;
    hits++;
    signo = s;
    addr = a;
    if (a >= g_page && a < g_page + 65536) {
        barrier++;
        mprotect(g_page, 65536, PROT_READ | PROT_WRITE);
        return;
    }
    siglongjmp(jb, 2);
}

static void reg(void (*f)(int, siginfo_t *, void *)) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = f;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
}

static const char *sn(int s) {
    return s == SIGSEGV ? "SEGV" : s == SIGBUS ? "BUS" : s ? "?" : "none";
}

static void *thr(void *p) {
    volatile char *q = p;
    hits = 0;
    signo = 0;
    if (!sigsetjmp(jb, 1)) {
        q[10] = 1;
        printf("thread: store went through\n");
    } else
        printf("thread: store to read-only: %s, address off %ld\n", sn(signo), (long)((char *)addr - (char *)p));
    return 0;
}

int main(void) {
    char *p = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    volatile char r = 0;
    pthread_t t;
    reg(jump);
    p[0] = 7;
    printf("mapped %s, page aligned %d\n", p != MAP_FAILED ? "yes" : "no", ((unsigned long)p & 16383) == 0);
    printf("mprotect read-only %d\n", mprotect(p, 65536, PROT_READ));
    hits = 0;
    signo = 0;
    if (!sigsetjmp(jb, 1)) {
        p[20000] = 1;
        printf("store went through\n");
    }
    printf("store to read-only: hits %d %s code %d address off %ld, value still %d\n", hits, sn(signo), code,
        (long)((char *)addr - p), p[20000]);
    r = p[0];
    printf("load from read-only: %d\n", r);
    printf("mprotect none %d\n", mprotect(p, 65536, PROT_NONE));
    hits = 0;
    signo = 0;
    if (!sigsetjmp(jb, 1)) {
        r = p[40000];
        printf("load went through\n");
    }
    printf("load from none: hits %d %s code %d address off %ld\n", hits, sn(signo), code, (long)((char *)addr - p));
    printf("mprotect read-write %d\n", mprotect(p, 65536, PROT_READ | PROT_WRITE));
    hits = 0;
    signo = 0;
    if (!sigsetjmp(jb, 1)) {
        p[40000] = 9;
        printf("store after read-write: %d, hits %d\n", p[40000], hits);
    }
    mprotect(p, 65536, PROT_READ);
    pthread_create(&t, 0, thr, p);
    pthread_join(t, 0);
    /* the write barrier */
    g_page = p;
    barrier = 0;
    reg(unprotect);
    hits = 0;
    if (!sigsetjmp(jb, 1)) {
        p[30000] = 42;
        printf("barrier: store done, value %d, barrier hits %d\n", p[30000], barrier);
    } else
        printf("barrier: jumped out\n");
    /* memory given back and mapped again is read-write */
    mprotect(p, 65536, PROT_NONE);
    munmap(p, 65536);
    p = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    reg(jump);
    hits = 0;
    if (!sigsetjmp(jb, 1)) {
        p[100] = 3;
        printf("new mapping: store %d hits %d\n", p[100], hits);
    } else
        printf("new mapping: fault\n");
    munmap(p, 65536);
    printf("done\n");
    return 0;
}
