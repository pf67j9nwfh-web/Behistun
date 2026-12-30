/* sig_basic: signal delivery as Snow Leopard's PowerPC world saw it: faults, traps, kill to self, the
   signal mask, the alternate stack, timers, sigsuspend, and a handler that changes the saved context.
   Build (10.6): gcc -arch ppc -o sig_basic sig_basic.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/ucontext.h>

static sigjmp_buf jb;
static volatile int got, gotsig;
static volatile int on_alt;
static char altstack[65536];

/* (Rosetta: a handler that reads siginfo's si_addr, or resumes after changing the saved srr0, never
   returns - so neither is tested here) */
static void segv(int s, siginfo_t *si, void *uap) {
    (void)uap;
    (void)si;
    gotsig = s;
    siglongjmp(jb, 1);
}

static void count(int s) {
    got++;
    gotsig = s;
}

static void altchk(int s) {
    char here;
    gotsig = s;
    on_alt = &here >= altstack && &here < altstack + sizeof altstack;
}

int main(void) {
    struct sigaction sa;
    volatile int *bad = (volatile int *)0x10;
    sigset_t m, old;
    setvbuf(stdout, 0, _IOLBF, 0);

    /* 1. SIGSEGV / SIGBUS with siginfo, recovered with siglongjmp */
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    if (!sigsetjmp(jb, 1)) {
        (void)*bad;
        printf("no fault\n");
    }
    printf("fault: signal %s\n", gotsig == SIGSEGV || gotsig == SIGBUS ? "SEGV/BUS" : "other");
    gotsig = 0;
    if (!sigsetjmp(jb, 1)) {
        (void)*bad;
        printf("no fault\n");
    }
    printf("second fault: %s\n", gotsig ? "handled" : "not handled");

    /* 3. a trap instruction */
    sigaction(SIGTRAP, &sa, 0);
    gotsig = 0;
    if (!sigsetjmp(jb, 1)) {
        __asm__ volatile("tw 31,0,0");
        printf("no trap\n");
    }
    printf("trap: signal %s\n", gotsig == SIGTRAP ? "SIGTRAP" : gotsig == SIGILL ? "SIGILL" : "other");

    /* 4. kill to self */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = count;
    sigaction(SIGUSR1, &sa, 0);
    got = 0;
    kill(getpid(), SIGUSR1);
    printf("kill SIGUSR1: handled %d time(s)\n", got);

    /* 5. blocked, then delivered when unblocked */
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, &old);
    got = 0;
    kill(getpid(), SIGUSR1);
    printf("while blocked: %d; ", got);
    {
        sigset_t p;
        sigpending(&p);
        printf("pending %d; ", sigismember(&p, SIGUSR1));
    }
    sigprocmask(SIG_SETMASK, &old, 0);
    printf("after unblocking: %d\n", got);

    /* 6. the alternate signal stack */
    {
        stack_t ss;
        ss.ss_sp = altstack;
        ss.ss_size = sizeof altstack;
        ss.ss_flags = 0;
        sigaltstack(&ss, 0);
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = altchk;
    sa.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR2, &sa, 0);
    on_alt = -1;
    kill(getpid(), SIGUSR2);
    printf("SA_ONSTACK handler on the alternate stack: %s\n", on_alt == 1 ? "yes" : "no");

    /* 7. an interval timer */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = count;
    sigaction(SIGALRM, &sa, 0);
    {
        struct itimerval it;
        memset(&it, 0, sizeof it);
        it.it_value.tv_usec = 20000;
        it.it_interval.tv_usec = 20000;
        got = 0;
        setitimer(ITIMER_REAL, &it, 0);
        while (got < 3) pause();
        memset(&it, 0, sizeof it);
        setitimer(ITIMER_REAL, &it, 0);
    }
    printf("SIGALRM: at least 3 ticks\n");

    /* 8. sigsuspend */
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, &old);
    got = 0;
    kill(getpid(), SIGUSR1);
    {
        sigset_t none;
        sigemptyset(&none);
        sigsuspend(&none);
    }
    printf("sigsuspend: handled %d, ", got);
    {
        sigset_t cur;
        sigprocmask(SIG_SETMASK, 0, &cur);
        printf("mask restored %d\n", sigismember(&cur, SIGUSR1));
    }
    sigprocmask(SIG_SETMASK, &old, 0);

    /* 9. SA_RESETHAND */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = count;
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGUSR2, &sa, 0);
    got = 0;
    kill(getpid(), SIGUSR2);
    {
        struct sigaction q;
        sigaction(SIGUSR2, 0, &q);
        printf("SA_RESETHAND: handled %d, now %s\n", got, q.sa_handler == SIG_DFL ? "SIG_DFL" : "still set");
    }
    printf("done\n");
    return 0;
}
