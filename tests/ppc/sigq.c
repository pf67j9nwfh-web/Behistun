/* sigq: signals and timers - sigaction with SA_SIGINFO (si_signo, si_code, si_value via sigqueue-less kill),
   sigaltstack delivery, masks, sigpending, sigsuspend, setitimer ITIMER_REAL, alarm, pthread_kill to a thread,
   sigwait, SIGCHLD from fork/wait, SIGPIPE/EPIPE, kqueue EVFILT_SIGNAL and EVFILT_TIMER, select timeout.
   Reference: Rosetta, with one of its own faults corrected by hand - it hands SA_SIGINFO handlers a NULL siginfo
   (signo-match -1) (a G4 gives 1). */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/event.h>
#include <stdlib.h>
static volatile int got[32];
static volatile int onalt, code;
static char altstk[65536];

static void h(int s, siginfo_t *si, void *uc) {
    int x;
    got[s]++;
    code = si ? si->si_signo == s : -1;
    onalt |= (char *)&x >= altstk && (char *)&x < altstk + sizeof altstk;
    (void)uc;
}

static void *thr(void *p) {
    sigset_t s;
    int sig = 0;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigwait(&s, &sig);
    return (void *)(long)sig;
}

int main(void) {
    struct sigaction sa;
    stack_t ss;
    sigset_t m, old, pend;
    struct itimerval it;
    pthread_t t;
    void *rv;
    int fds[2], kq, n;
    pid_t pid;
    int st;
    setvbuf(stdout, 0, _IOLBF, 0);
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = h;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    raise(SIGUSR1);
    printf("raise USR1 got %d onalt %d\n", got[SIGUSR1], onalt);
    printf("siginfo signo-match %d\n", code);
    ss.ss_sp = altstk;
    ss.ss_size = sizeof altstk;
    ss.ss_flags = 0;
    printf("sigaltstack %d\n", sigaltstack(&ss, 0));
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR1, &sa, 0);
    onalt = 0;
    kill(getpid(), SIGUSR1);
    printf("kill USR1 got %d onalt %d\n", got[SIGUSR1], onalt);
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, &old);
    kill(getpid(), SIGUSR1);
    sigpending(&pend);
    printf("blocked: got %d pending %d\n", got[SIGUSR1], sigismember(&pend, SIGUSR1));
    sigprocmask(SIG_SETMASK, &old, 0);
    printf("unblocked: got %d\n", got[SIGUSR1]);
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGALRM, &sa, 0);
    memset(&it, 0, sizeof it);
    it.it_value.tv_usec = 30000;
    it.it_interval.tv_usec = 30000;
    setitimer(ITIMER_REAL, &it, 0);
    while (got[SIGALRM] < 3) pause();
    memset(&it, 0, sizeof it);
    setitimer(ITIMER_REAL, &it, 0);
    printf("itimer alarms >= 3: %d\n", got[SIGALRM] >= 3);
    got[SIGALRM] = 0;
    alarm(1);
    sigemptyset(&m);
    sigsuspend(&m);
    printf("alarm+sigsuspend got %d\n", got[SIGALRM]);
    sigemptyset(&m);
    sigaddset(&m, SIGUSR2);
    pthread_sigmask(SIG_BLOCK, &m, 0);
    pthread_create(&t, 0, thr, 0);
    usleep(50000);
    pthread_kill(t, SIGUSR2);
    pthread_join(t, &rv);
    printf("sigwait in thread %ld\n", (long)rv);
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGCHLD, &sa, 0);
    pid = fork();
    if (!pid) _exit(7);
    st = -1;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
    usleep(20000);
    printf("child exit %d SIGCHLD %d\n", WEXITSTATUS(st), got[SIGCHLD] > 0);
    signal(SIGPIPE, SIG_IGN);
    pipe(fds);
    close(fds[0]);
    errno = 0;
    n = (int)write(fds[1], "x", 1);
    printf("write to closed pipe %d EPIPE %d\n", n, errno == EPIPE);
    signal(SIGPIPE, SIG_DFL);
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGPIPE, &sa, 0);
    write(fds[1], "x", 1);
    printf("SIGPIPE delivered %d\n", got[SIGPIPE]);
    kq = kqueue();
    {
        struct kevent ev[2], out;
        signal(SIGHUP, SIG_IGN);
        EV_SET(&ev[0], SIGHUP, EVFILT_SIGNAL, EV_ADD, 0, 0, 0);
        EV_SET(&ev[1], 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 40, 0);
        kevent(kq, ev, 2, 0, 0, 0);
        kill(getpid(), SIGHUP);
        n = kevent(kq, 0, 0, &out, 1, 0);
        printf("kevent %d filter %s data %ld\n", n,
            out.filter == EVFILT_SIGNAL  ? "SIGNAL"
            : out.filter == EVFILT_TIMER ? "TIMER"
                                         : "?",
            (long)out.data);
        n = kevent(kq, 0, 0, &out, 1, 0);
        printf("kevent %d filter %s\n", n, out.filter == EVFILT_TIMER ? "TIMER" : "?");
    }
    {
        struct timeval tv = {0, 60000}, a, b;
        fd_set r;
        FD_ZERO(&r);
        pipe(fds);
        FD_SET(fds[0], &r);
        gettimeofday(&a, 0);
        n = select(fds[0] + 1, &r, 0, 0, &tv);
        gettimeofday(&b, 0);
        printf(
            "select timeout %d waited>=50ms %d\n", n, (b.tv_sec - a.tv_sec) * 1000000 + b.tv_usec - a.tv_usec >= 50000);
    }
    return 0;
}
