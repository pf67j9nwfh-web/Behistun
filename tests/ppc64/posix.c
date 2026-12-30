/* Makes many system calls and prints the results, to be compared between systems (same.sh). */
#ifdef __arm64__
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <math.h>
#include <time.h>
#include <poll.h>
#include <glob.h>
#include <fts.h>
#include <regex.h>
#include <locale.h>
#include <wchar.h>
#include <dirent.h>
#include <pwd.h>
#include <netdb.h>
#include <aio.h>
#include <spawn.h>
#include <setjmp.h>
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/xattr.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/file.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <ifaddrs.h>
extern char **environ;
#define P(...)               \
    do {                     \
        printf(__VA_ARGS__); \
        fflush(stdout);      \
    } while (0)
static volatile int sg;
static siginfo_t si;

static void hs(int s, siginfo_t *i, void *u) {
    sg = s;
    si = *i;
}

static sigjmp_buf jb;

static void segv(int s, siginfo_t *i, void *u) {
    si = *i;
    siglongjmp(jb, 1);
}

static int altok;
static char alt[65536];

static void onalt(int s) {
    char x;
    altok = &x >= alt && &x < alt + sizeof alt;
}

static void *thr(void *a) {
    sigset_t s;
    int g;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigwait(&s, &g);
    return (void *)(long)g;
}

static pthread_key_t key;
static int dtor;

static void kd(void *p) {
    dtor += (int)(long)p;
}

static void *tk(void *a) {
    pthread_setspecific(key, (void *)5);
    return 0;
}

static void clean(void *p) {
    dtor += 100;
}

static void *canc(void *a) {
    pthread_cleanup_push(clean, 0);
    for (;;) sleep(1);
    pthread_cleanup_pop(0);
    return 0;
}

int main(int argc, char **argv) {
    char d[] = "/tmp/tort.XXXXXX", b[1024];
    int i, n, p[2], st;
    mkdtemp(d);
    chdir(d);
    struct stat s;
    struct timeval tv;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = hs;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    sigaction(SIGCHLD, &sa, 0);
    sigaction(SIGALRM, &sa, 0);
    kill(getpid(), SIGUSR1);
    P("siginfo %d %d %d\n", sg == SIGUSR1, si.si_pid == getpid(), si.si_uid == getuid());
    if (!fork()) _exit(42);
    wait(&st);
    P("chld %d status %d\n", sg == SIGCHLD, WEXITSTATUS(st));
    {
        struct itimerval it = {{0, 0}, {0, 30000}};
        setitimer(ITIMER_REAL, &it, 0);
        errno = 0;
        n = pause();
        P("pause %d %d alrm %d\n", n, errno == EINTR, sg == SIGALRM);
    }
    sa.sa_sigaction = segv;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    char *ro = mmap(0, 4096, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (!sigsetjmp(jb, 1)) {
        ro[100] = 1;
        P("no fault\n");
    } else
        P("fault at +%ld\n", (long)((char *)si.si_addr - ro));
    {
        stack_t ss = {0};
        ss.ss_sp = alt;
        ss.ss_size = sizeof alt;
        sigaltstack(&ss, 0);
        struct sigaction a2;
        memset(&a2, 0, sizeof a2);
        a2.sa_handler = onalt;
        a2.sa_flags = SA_ONSTACK;
        sigaction(SIGURG, &a2, 0);
        raise(SIGURG);
        P("altstack %d\n", altok);
    }
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        int fd = open("pass", O_CREAT | O_RDWR, 0644);
        write(fd, "passed", 6);
        struct msghdr m = {0};
        struct iovec io = {"x", 1};

        union {
            struct cmsghdr c;
            char b[CMSG_SPACE(sizeof(int))];
        } u;

        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = u.b;
        m.msg_controllen = sizeof u.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
        n = sendmsg(sv[0], &m, 0);
        close(fd);
        memset(&u, 0, sizeof u);
        io.iov_base = b;
        m.msg_controllen = sizeof u.b;
        int r = recvmsg(sv[1], &m, 0);
        c = CMSG_FIRSTHDR(&m);
        int nf = -1;
        if (c) memcpy(&nf, CMSG_DATA(c), sizeof nf);
        lseek(nf, 0, 0);
        memset(b, 0, 9);
        read(nf, b, 8);
        P("scm %d %d %s\n", n, r, b);
    }
    {
        int kq = kqueue();
        struct kevent k[2];
        int fd = open("w", O_CREAT | O_RDWR, 0600);
        EV_SET(&k[0], fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND, 0, (void *)77);
        EV_SET(&k[1], 5, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 20, (void *)88);
        kevent(kq, k, 2, 0, 0, 0);
        write(fd, "abc", 3);
        struct timespec t = {1, 0};
        n = kevent(kq, 0, 0, k, 1, &t);
        P("kq vnode %d %lx %ld;", n, (long)k[0].fflags, (long)k[0].udata);
        n = kevent(kq, 0, 0, k, 1, &t);
        P(" timer %d %ld %ld\n", n, (long)k[0].ident, (long)k[0].udata);
        pid_t c = fork();
        if (!c) {
            usleep(50000);
            _exit(3);
        }
        EV_SET(&k[0], c, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, 0);
        kevent(kq, k, 1, 0, 0, 0);
        n = kevent(kq, 0, 0, k, 1, &t);
        P("kq proc %d %d\n", n, k[0].ident == c);
        waitpid(c, 0, 0);
    }
    {
        setxattr(".", "bh.test", "v\0w", 3, 0, 0);
        n = getxattr(".", "bh.test", b, sizeof b, 0, 0);
        P("xattr %d %d", n, b[2]);
        n = listxattr(".", b, sizeof b, 0);
        P(" list %d\n", n >= 8);
    }
    {
        int f = open("sparse", O_CREAT | O_RDWR, 0600);
        ftruncate(f, 5000000000LL);
        lseek(f, 4999999990LL, SEEK_SET);
        write(f, "end", 3);
        fstat(f, &s);
        P("big %lld", (long long)s.st_size);
        char *m = mmap(0, 4096, PROT_READ, MAP_SHARED, f, 4999995392LL);
        P(" %.3s", m == MAP_FAILED ? "ERR" : m + (4999999990LL - 4999995392LL) % 4096);
        struct flock fl = {0};
        fl.l_type = F_WRLCK;
        fl.l_start = 4300000000LL;
        fl.l_len = 10;
        n = fcntl(f, F_SETLK, &fl);
        if (!fork()) {
            int g = open("sparse", O_RDWR);
            struct flock q = fl;
            q.l_type = F_WRLCK;
            fcntl(g, F_GETLK, &q);
            P(" lock %d %lld %lld %d\n", n, (long long)q.l_start, (long long)q.l_len, q.l_pid == getppid());
            _exit(0);
        }
        wait(0);
    }
    {
        struct aiocb a;
        memset(&a, 0, sizeof a);
        a.aio_fildes = open("w", O_RDONLY);
        a.aio_buf = b;
        a.aio_nbytes = 3;
        memset(b, 0, 4);
        n = aio_read(&a);
        const struct aiocb *l[1] = {&a};
        aio_suspend(l, 1, 0);
        P("aio %d %d %s\n", n, (int)aio_return(&a), b);
    }
    {
        pthread_t t;
        void *r;
        sigset_t ss;
        sigemptyset(&ss);
        sigaddset(&ss, SIGUSR2);
        pthread_sigmask(SIG_BLOCK, &ss, 0);
        pthread_create(&t, 0, thr, 0);
        usleep(20000);
        pthread_kill(t, SIGUSR2);
        pthread_join(t, &r);
        P("sigwait %d", (int)((long)r == SIGUSR2));
        pthread_key_create(&key, kd);
        pthread_create(&t, 0, tk, 0);
        pthread_join(t, 0);
        pthread_create(&t, 0, canc, 0);
        usleep(20000);
        pthread_cancel(t);
        pthread_join(t, &r);
        P(" dtor %d cancel %d\n", dtor, r == PTHREAD_CANCELED);
    }
    {
        mkdir("a", 0755);
        mkdir("a/b", 0755);
        close(open("a/b/f1", O_CREAT, 0644));
        close(open("a/\xc3\xa9", O_CREAT, 0644));
        symlink("b/f1", "a/l");
        link("a/b/f1", "a/h");
        char *pa[] = {"a", 0};
        FTS *f = fts_open(pa, FTS_PHYSICAL, 0);
        FTSENT *e;
        int nd = 0, nf = 0, nl = 0;
        while ((e = fts_read(f))) {
            nd += e->fts_info == FTS_D;
            nf += e->fts_info == FTS_F;
            nl += e->fts_info == FTS_SL;
        }
        fts_close(f);
        glob_t g;
        glob("a/*", 0, 0, &g);
        lstat("a/l", &s);
        P("fts %d %d %d glob %d nlink", nd, nf, nl, (int)g.gl_pathc);
        n = readlink("a/l", b, sizeof b);
        b[n] = 0;
        stat("a/h", &s);
        P(" %d %s %s", (int)s.st_nlink, b, realpath("a/l", b) ? strstr(b, "/a/") : "-");
        struct dirent **nm;
        n = scandir("a", &nm, 0, alphasort);
        P(" scandir %d\n", n);
    }
    {
        regex_t r;
        regmatch_t m[3];
        regcomp(&r, "([a-z]+)=([0-9]{2,})", REG_EXTENDED);
        regexec(&r, "x key=1234;", 3, m, 0);
        P("regex %d-%d %d-%d\n", (int)m[1].rm_so, (int)m[1].rm_eo, (int)m[2].rm_so, (int)m[2].rm_eo);
    }
    {
        setlocale(LC_ALL, "de_DE.UTF-8");
        wchar_t w[20];
        n = mbstowcs(w, "\xc3\xa4\xf0\x9f\x98\x80z", 20);
        char t[80];
        struct tm tm = {0};
        tm.tm_year = 126;
        tm.tm_mon = 11;
        tm.tm_mday = 28;
        tm.tm_hour = 13;
        mktime(&tm);
        strftime(t, 80, "%A %d %B %j", &tm);
        P("locale %d %lx %.2f %s\n", n, (long)w[1], 3.5, t);
        setlocale(LC_ALL, "C");
    }
    {
        P("math %.17g %.17g %.17g %a %.17g %.17g %d\n", sin(1e22), tgamma(5.5), expm1(1e-10), 0.1, fma(0.1, 10, -1),
            remainder(5, 3), (int)lrint(2.5));
        P("printf %Lg %lld %#x %e %g %s\n", 1.5L, -1LL << 40, 255, 1e-300, 1e100,
            strtod("0x1.8p1", 0) == 3 ? "hex" : "no");
        P("float %g %g %d %d\n", (double)(float)16777217, nextafterf(1, 2) - 1.0, (int)-7 / 2, -7 % 3);
    }
    {
        struct addrinfo h = {0}, *r;
        h.ai_socktype = SOCK_STREAM;
        h.ai_flags = AI_NUMERICHOST;
        n = getaddrinfo("::1", "80", &h, &r);
        char hn[100];
        if (!n) getnameinfo(r->ai_addr, r->ai_addrlen, hn, 100, 0, 0, NI_NUMERICHOST);
        P("gai %d %s", n, n ? "" : hn);
        struct ifaddrs *ia, *q;
        getifaddrs(&ia);
        for (n = 0, q = ia; q; q = q->ifa_next) n += !strcmp(q->ifa_name, "lo0") && q->ifa_addr->sa_family == AF_INET;
        P(" lo0 %d", n);
        int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {0};
        a.sin_len = sizeof a;
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t al = sizeof a;
        bind(l, (void *)&a, al);
        listen(l, 5);
        getsockname(l, (void *)&a, &al);
        fcntl(c, F_SETFL, O_NONBLOCK);
        n = connect(c, (void *)&a, al);
        struct pollfd pf = {c, POLLOUT, 0};
        int pr = poll(&pf, 1, 1000);
        int x = accept(l, 0, 0);
        struct iovec v[2] = {{"he", 2}, {"llo", 3}};
        writev(c, v, 2);
        shutdown(c, SHUT_WR);
        n = recv(x, b, 100, MSG_WAITALL);
        b[n] = 0;
        int so;
        socklen_t sl = sizeof so;
        getsockopt(c, SOL_SOCKET, SO_ERROR, &so, &sl);
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(x, &fs);
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        P(" tcp %d %s %d sel %d\n", pr, b, so, select(x + 1, &fs, 0, 0, &tv));
        int off;
        off_t len = 0;
        (void)off;
        int sf = open("pass", O_RDONLY);
        struct sf_hdtr hd = {v, 2, 0, 0};
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        n = sendfile(sf, x, 1, &len, &hd, 0);
        P("sendfile %d %lld %d\n", n, (long long)len, (int)read(c, b, 100) > 0);
    }
    {
        posix_spawn_file_actions_t fa;
        posix_spawnattr_t at;
        pipe(p);
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, p[1], 1);
        posix_spawn_file_actions_addclose(&fa, p[0]);
        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
        char *av[] = {"/bin/sh", "-c", "echo sp $A; exit 7", 0}, *ev[] = {"A=\xc3\xa9", 0};
        pid_t c;
        n = posix_spawn(&c, av[0], &fa, &at, av, ev);
        waitpid(c, &st, 0);
        i = read(p[0], b, 99);
        b[i] = 0;
        P("spawn %d %d %s", n, WEXITSTATUS(st), b);
        n = posix_spawn(&c, "/nope", 0, 0, av, ev);
        P("spawn none %d\n", n);
    }
    {
        FILE *f = popen("cat; echo done", "r+");
        if (f) {
            fputs("dialog\n", f);
            fflush(f);
            fgets(b, 99, f);
            b[strcspn(b, "\n")] = 0;
            P("popen r+ %s", b);
            shutdown(fileno(f), SHUT_WR);
            fgets(b, 99, f);
            P(" %s", b);
            pclose(f);
        } else
            P("popen no\n");
    }
    {
        struct rlimit r;
        getrlimit(RLIMIT_NOFILE, &r);
        r.rlim_cur = 100;
        n = setrlimit(RLIMIT_NOFILE, &r);
        for (i = 0; (st = dup(0)) >= 0;) i = st;
        P("nofile %d max %d %d\n", n, i, errno == EMFILE);
        for (; i > 40; i--) close(i);
        struct passwd *pw = getpwuid(getuid());
        P("pw %d %d\n", pw && !strcmp(pw->pw_dir, getenv("HOME")), sysconf(_SC_CLK_TCK) == 100);
        struct statfs sf;
        statfs("/", &sf);
        P("statfs %s %d\n", sf.f_fstypename, sf.f_blocks > 1000);
    }
    {
        utimes("w", (struct timeval[]){{1000000000, 5}, {2000000000, 6}});
        stat("w", &s);
        P("times %ld %ld", (long)s.st_atimespec.tv_sec, (long)s.st_mtimespec.tv_sec);
        chflags("w", UF_HIDDEN);
        stat("w", &s);
        P(" flags %x", s.st_flags);
        n = rename("a", "w");
        P(" rename %d %d", n, errno == ENOTDIR);
        n = rmdir("a");
        P(" rmdir %d %d", n, errno == ENOTEMPTY);
        int e = open("w", O_CREAT | O_EXCL, 0600);
        P(" excl %d %d", e, errno == EEXIST);
        n = access("/etc/master.passwd", R_OK);
        P(" access %d %d\n", n, errno == EACCES);
        int lk = open("w", O_RDONLY | O_EXLOCK | O_NONBLOCK), l2 = open("w", O_RDONLY | O_EXLOCK | O_NONBLOCK);
        P("exlock %d %d\n", lk >= 0, l2 < 0 && errno == EAGAIN);
    }
    {
        ucontext_t c1;
        static volatile int k;
        getcontext(&c1);
        if (k++ < 3) setcontext(&c1);
        P("context %d\n", k);
        time_t tt = 1700000000;
        setenv("TZ", "Asia/Kolkata", 1);
        tzset();
        P("tz %s", asctime(localtime(&tt)));
    }
    chdir("/");
    snprintf(b, sizeof b, "rm -rf %s", d);
    st = system(b);
    P("system %d\n", st);
    return 0;
}
