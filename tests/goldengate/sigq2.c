/* sigq2: signal edge cases - fault info, ucontext edits that resume past a faulting instruction,
   trap instructions, alternate stacks, masks inside handlers, SA_RESETHAND/SA_NODEFER, sigsuspend,
   pthread_kill, itimers, SIGPIPE, children killed by signals, siglongjmp out of a fault. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/ucontext.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/mman.h>

static volatile int hits, depth, maxdepth, onalt;
static volatile void *addr;
static volatile int code, signo;
static sigjmp_buf jb;
static volatile int skipfail;
#define F(x)                                          \
    do {                                              \
        skipfail = 0;                                 \
        if (!sigsetjmp(jb, 1)) { x; }                 \
        if (skipfail) printf("[srr0 edit ignored] "); \
    } while (0)
static char altstk[65536];

static void fault_skip(int s, siginfo_t *si, void *uc) {
    ucontext_t *u = uc;
    hits++;
    signo = s;
    code = si->si_code;
    addr = si->si_addr;
    onalt = ((char *)&s >= altstk && (char *)&s < altstk + sizeof altstk);
    /* (Rosetta ignores the edit and faults again) */
    if (hits > 3) {
        skipfail = 1;
        siglongjmp(jb, 9);
    }
    u->uc_mcontext->__ss.__srr0 += 4; /* resume after the faulting instruction */
}

static void fault_jump(int s, siginfo_t *si, void *uc) {
    hits++;
    signo = s;
    code = si->si_code;
    addr = si->si_addr;
    siglongjmp(jb, 7);
}

static volatile int calls;

static void nest(int s) {
    depth++;
    calls++;
    if (depth > maxdepth) maxdepth = depth;
    if (calls < 3) raise(s);
    depth--;
}

static void count(int s) {
    hits++;
}

static void inmask(int s) {
    sigset_t m;
    sigprocmask(SIG_BLOCK, 0, &m);
    printf("  in handler: USR1 blocked %d USR2 blocked %d\n", sigismember(&m, SIGUSR1), sigismember(&m, SIGUSR2));
}

static pthread_t tmain;
static volatile pthread_t who;

static void whoami(int s) {
    who = pthread_self();
}

static void *thr(void *a) {
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    pthread_sigmask(SIG_UNBLOCK, &m, 0);
    sleep(1);
    return 0;
}

static void reg(int s, void (*f)(int, siginfo_t *, void *), int fl) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = f;
    sa.sa_flags = SA_SIGINFO | fl;
    sigemptyset(&sa.sa_mask);
    sigaction(s, &sa, 0);
}

static void reg1(int s, void (*f)(int), int fl) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = f;
    sa.sa_flags = fl;
    sigemptyset(&sa.sa_mask);
    sigaction(s, &sa, 0);
}

int main(void) {
    volatile int *bad = (int *)16;
    int r;
    struct sigaction old;
    sigset_t m, om;
    setvbuf(stdout, 0, _IONBF, 0);
#ifndef NOFAULT
    /* 1. SIGSEGV/SIGBUS on a load from an unmapped page, resumed by editing srr0 */
    reg(SIGSEGV, fault_skip, 0);
    reg(SIGBUS, fault_skip, 0);
    hits = 0;
    F(r = *bad);
    printf("load from 16: hits %d sig %s code %d addr %p\n", hits,
        signo == SIGSEGV  ? "SEGV"
        : signo == SIGBUS ? "BUS"
                          : "?",
        code, addr);
    hits = 0;
    F(*bad = 5);
    printf("store to 16: hits %d sig %s code %d addr %p\n", hits,
        signo == SIGSEGV  ? "SEGV"
        : signo == SIGBUS ? "BUS"
                          : "?",
        code, addr);
    {
        char *p = mmap(0, 8192, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
        hits = 0;
        F(p[100] = 1);
        printf("store to read-only page: hits %d sig %s code %d addr off %ld\n", hits,
            signo == SIGSEGV  ? "SEGV"
            : signo == SIGBUS ? "BUS"
                              : "?",
            code, (long)((char *)addr - p));
        mprotect(p, 8192, PROT_NONE);
        hits = 0;
        F(r = p[4097]);
        printf("load from PROT_NONE page: hits %d code %d addr off %ld\n", hits, code, (long)((char *)addr - p));
        munmap(p, 8192);
    }
    /* 2. trap instructions */
    reg(SIGTRAP, fault_skip, 0);
    reg(SIGILL, fault_skip, 0);
    hits = 0;
    F(__asm__ volatile("tw 31,0,0"));
    printf("tw 31: hits %d sig %s code %d\n", hits, signo == SIGTRAP ? "TRAP" : signo == SIGILL ? "ILL" : "?", code);
    hits = 0;
    F(__asm__ volatile("li r3,5\n twi 4,r3,5" :: : "r3"));
    printf("twi eq taken: hits %d sig %d\n", hits, signo);
    hits = 0;
    __asm__ volatile("li r3,6\n twi 4,r3,5" ::: "r3");
    printf("twi eq not taken: hits %d\n", hits);
    hits = 0;
    F(__asm__ volatile(".long 0"));
    printf("illegal word 0: hits %d sig %s code %d\n", hits,
        signo == SIGILL    ? "ILL"
        : signo == SIGTRAP ? "TRAP"
                           : "?",
        code);
    /* integer divide by zero does not trap on PowerPC */
    {
        volatile int z = 0, q;
        hits = 0;
        q = 7 / z;
        printf("7/0 (no signal) hits %d\n", hits);
    }
    /* 3. siglongjmp out of a fault */
    reg(SIGSEGV, fault_jump, 0);
    reg(SIGBUS, fault_jump, 0);
    hits = 0;
    if ((r = sigsetjmp(jb, 1)) == 0) {
        r = *bad;
        printf("not reached\n");
    }
    printf("siglongjmp from SEGV: r %d hits %d\n", r, hits);
    sigprocmask(SIG_BLOCK, 0, &m);
    printf("SEGV blocked after jump %d\n", sigismember(&m, SIGSEGV));
    /* 4. alternate stack */
    {
        stack_t ss;
        ss.ss_sp = altstk;
        ss.ss_size = sizeof altstk;
        ss.ss_flags = 0;
        printf("sigaltstack %d\n", sigaltstack(&ss, 0));
        reg(SIGSEGV, fault_skip, SA_ONSTACK);
        reg(SIGBUS, fault_skip, SA_ONSTACK);
        hits = 0;
        onalt = 0;
        F(r = *bad);
        printf("on alt stack %d hits %d\n", onalt, hits);
        stack_t o;
        sigaltstack(0, &o);
        printf("altstack flags %d size %ld\n", o.ss_flags, (long)o.ss_size);
    }
#endif
    /* 5. masks: sa_mask and the signal itself, SA_NODEFER, SA_RESETHAND */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = inmask;
        sigemptyset(&sa.sa_mask);
        sigaddset(&sa.sa_mask, SIGUSR2);
        sigaction(SIGUSR1, &sa, 0);
        raise(SIGUSR1);
        sa.sa_flags = SA_NODEFER;
        sigaction(SIGUSR1, &sa, 0);
        raise(SIGUSR1);
    }
    reg1(SIGUSR1, nest, 0);
    depth = maxdepth = calls = 0;
    raise(SIGUSR1);
    printf("nested depth without NODEFER %d calls %d\n", maxdepth, calls);
    reg1(SIGUSR1, nest, SA_NODEFER);
    depth = maxdepth = calls = 0;
    raise(SIGUSR1);
    printf("nested depth with NODEFER %d calls %d\n", maxdepth, calls);
    reg1(SIGUSR2, count, SA_RESETHAND);
    hits = 0;
    raise(SIGUSR2);
    sigaction(SIGUSR2, 0, &old);
    printf("RESETHAND hits %d handler now default %d\n", hits, old.sa_handler == SIG_DFL);
    /* 6. pending, sigsuspend, sigwait */
    reg1(SIGUSR1, count, 0);
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, &om);
    hits = 0;
    kill(getpid(), SIGUSR1);
    kill(getpid(), SIGUSR1);
    {
        sigset_t p;
        sigpending(&p);
        printf("pending USR1 %d hits %d\n", sigismember(&p, SIGUSR1), hits);
    }
    {
        sigset_t w;
        sigemptyset(&w);
        r = sigsuspend(&w);
        printf("sigsuspend %d errno %d hits %d (signals coalesce)\n", r, errno, hits);
    }
    kill(getpid(), SIGUSR1);
    {
        int s = 0;
        r = sigwait(&m, &s);
        printf("sigwait %d sig %s hits %d\n", r, s == SIGUSR1 ? "USR1" : "?", hits);
    }
    sigprocmask(SIG_SETMASK, &om, 0);
    /* 7. pthread_kill reaches the named thread */
    {
        pthread_t t;
        reg1(SIGUSR1, whoami, 0);
        tmain = pthread_self();
        pthread_create(&t, 0, thr, 0);
        usleep(200000);
        who = 0;
        pthread_kill(t, SIGUSR1);
        usleep(100000);
        printf("pthread_kill: handler ran on target %d\n", who == t);
        who = 0;
        pthread_kill(tmain, SIGUSR1);
        printf("pthread_kill self: on main %d\n", who == tmain);
        pthread_join(t, 0);
    }
    /* 8. itimers */
    {
        struct itimerval it = {{0, 20000}, {0, 20000}}, g;
        reg1(SIGALRM, count, 0);
        hits = 0;
        setitimer(ITIMER_REAL, &it, 0);
        while (hits < 5) pause();
        getitimer(ITIMER_REAL, &g);
        it.it_value.tv_usec = it.it_interval.tv_usec = 0;
        setitimer(ITIMER_REAL, &it, 0);
        printf("ITIMER_REAL 5 ticks, interval %ld\n", (long)g.it_interval.tv_usec);
        reg1(SIGVTALRM, count, 0);
        hits = 0;
        it.it_value.tv_usec = it.it_interval.tv_usec = 10000;
        setitimer(ITIMER_VIRTUAL, &it, 0);
        {
            volatile unsigned long x = 0;
            while (hits < 3) x++;
        }
        it.it_value.tv_usec = it.it_interval.tv_usec = 0;
        setitimer(ITIMER_VIRTUAL, &it, 0);
        printf("ITIMER_VIRTUAL 3 ticks\n");
        reg1(SIGALRM, count, 0);
        hits = 0;
        alarm(1);
        r = alarm(0);
        printf("alarm remaining %d\n", r);
    }
    /* 9. SIGPIPE and EPIPE */
    {
        int p[2];
        pipe(p);
        close(p[0]);
        reg1(SIGPIPE, count, 0);
        hits = 0;
        errno = 0;
        r = write(p[1], "x", 1);
        printf("write to closed pipe %d errno %d SIGPIPE %d\n", r, errno, hits);
        signal(SIGPIPE, SIG_IGN);
        errno = 0;
        r = write(p[1], "x", 1);
        printf("ignored: %d errno %d\n", r, errno);
        close(p[1]);
    }
    /* 10. children ended by signals */
    {
        int st;
        pid_t c;
        if (!(c = fork())) {
            signal(SIGSEGV, SIG_DFL);
            signal(SIGBUS, SIG_DFL);
            *(volatile int *)16 = 1;
            _exit(0);
        }
        waitpid(c, &st, 0);
        printf("child SEGV: signaled %d sig %d\n", WIFSIGNALED(st), WIFSIGNALED(st) ? WTERMSIG(st) : -1);
        if (!(c = fork())) {
            pause();
            _exit(0);
        }
        usleep(100000);
        kill(c, SIGTERM);
        waitpid(c, &st, 0);
        printf("child TERM: signaled %d sig %d\n", WIFSIGNALED(st), WTERMSIG(st));
        if (!(c = fork())) {
            pause();
            _exit(0);
        }
        usleep(100000);
        kill(c, SIGSTOP);
        waitpid(c, &st, WUNTRACED);
        printf("child STOP: stopped %d sig %d\n", WIFSTOPPED(st), WSTOPSIG(st));
        kill(c, SIGCONT);
        kill(c, SIGKILL);
        waitpid(c, &st, 0);
        printf("child KILL: sig %d\n", WTERMSIG(st));
        if (!(c = fork())) { abort(); }
        waitpid(c, &st, 0);
        printf("child abort: sig %d\n", WTERMSIG(st));
        reg1(SIGCHLD, count, 0);
        hits = 0;
        if (!(c = fork())) _exit(3);
        errno = 0;
        r = waitpid(c, &st, 0);
        usleep(50000);
        printf("SIGCHLD %d waitpid ok %d errno %d exit %d\n", hits, r == c, errno, WEXITSTATUS(st));
        reg1(SIGCHLD, count, SA_RESTART);
        hits = 0;
        if (!(c = fork())) {
            usleep(200000);
            _exit(4);
        }
        errno = 0;
        r = waitpid(c, &st, 0);
        printf("SA_RESTART SIGCHLD %d waitpid ok %d exit %d\n", hits, r == c, WEXITSTATUS(st));
        if (!(c = fork())) {
            signal(SIGBUS, SIG_DFL);
            signal(SIGSEGV, SIG_DFL);
            kill(getpid(), SIGBUS);
            _exit(0);
        }
        waitpid(c, &st, 0);
        printf("child raise BUS: signaled %d sig %d\n", WIFSIGNALED(st), WIFSIGNALED(st) ? WTERMSIG(st) : -1);
    }
    printf("done\n");
    return 0;
}
