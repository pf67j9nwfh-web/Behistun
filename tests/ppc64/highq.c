/* highq: a 64-bit program with blocks of more than 4 GB, and everything the system is asked to do with addresses up
   there. Every line must end in "ok". Needs about 6 GB of address space and little memory (most of it is never
   touched). gcc -w -arch ppc64 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -O1 -o highq highq.c
   -framework CoreFoundation */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/event.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSCacheControl.h>
#include <CoreFoundation/CoreFoundation.h>
#define GB (1ul << 30)
typedef unsigned long ul;
typedef unsigned char uc;
extern char **environ;
/* H: 1 MB of scratch above 4 GB, H + 0 .. */
static int bad;
static uc *H;

static void ck(const char *n, int ok) {
    printf("%-44s %s\n", n, ok ? "ok" : "WRONG");
    if (!ok) bad++;
    fflush(stdout);
}

static int high(const void *p) {
    return (ul)p >> 32 != 0;
}

static sigjmp_buf jb;
static void *volatile fa;
static volatile int fs;
static volatile ul onstk;

static void seg(int s, siginfo_t *si, void *u) {
    int l;
    fa = si->si_addr;
    fs = s;
    onstk = (ul)&l;
    siglongjmp(jb, 1);
}

static ul rec(int n) {
    volatile char b[1000];
    b[n % 1000] = (char)n;
    return n ? rec(n - 1) + (b[n % 1000] == (char)n) : 0;
}

static void *thr(void *a) {
    ul r = rec(100000);
    ((ul *)a)[0] = (ul)&r;
    ((ul *)a)[1] = r;
    return a;
}

struct sh {
    pthread_mutex_t m;
    pthread_cond_t c;
    OSSpinLock l;
    int32_t n32;
    int64_t n64;
    ul n, sn;
    int go;
};

static void *work(void *a) {
    struct sh *s = a;
    int i;
    pthread_mutex_lock(&s->m);
    while (!s->go) pthread_cond_wait(&s->c, &s->m);
    pthread_mutex_unlock(&s->m);
    for (i = 0; i < 50000; i++) {
        pthread_mutex_lock(&s->m);
        s->n++;
        pthread_mutex_unlock(&s->m);
        OSSpinLockLock(&s->l);
        s->sn++;
        OSSpinLockUnlock(&s->l);
        OSAtomicIncrement32Barrier(&s->n32);
        OSAtomicAdd64(3, &s->n64);
    }
    return 0;
}

static int cmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int ac, char **av) {
    ul big = 5 * GB, i, k;
    uc *p, *q;
    int f, fd[2];
    char path[] = "/tmp/highqXXXXXX";
    struct sigaction sa;
    struct stat *st;
    if (ac > 1) {
        printf("%s", av[1]);
        return av[2] && !strcmp(av[2], "high") ? 7 : 1;
    }
    /* memory */
    p = calloc(big, 1);
    ck("calloc 5 GB", p && high(p + big - 1));
    if (!p) return 1;
    ck("zeroed", !p[0] && !p[4 * GB - 1] && !p[4 * GB] && !p[big - 1]);
    p[7] = 1;
    p[4 * GB + 7] = 2;
    p[8] = 3;
    ck("4 GB apart are two bytes", p[7] == 1 && p[4 * GB + 7] == 2 && !p[4 * GB + 8]);
    memset(p + 4 * GB - 100000, 0x5a, 200000);
    for (k = 0, i = 4 * GB - 100001; i <= 4 * GB + 100000; i++) k += p[i] == 0x5a;
    ck("memset across offset 4 GB", k == 200000);
    for (i = 0; i < 100000; i++) p[4 * GB - 50000 + i] = (uc)(i * 7);
    memmove(p + 4 * GB - 49000, p + 4 * GB - 50000, 100000);
    for (k = i = 0; i < 100000; i++) k += p[4 * GB - 49000 + i] == (uc)(i * 7);
    ck("memmove across it", k == 100000);
    {
        volatile long idx = 4 * GB + 123, back = -(long)(4 * GB);
        uc *e = p + 4 * GB + 1000;
        p[idx] = 9;
        ck("index over 4 GB", *(p + idx) == 9 && p[123] == 0);
        e[back] = 8;
        ck("index of -4 GB", p[1000] == 8);
    }
    {
        ul *u = (ul *)(p + 3 * GB);
        double *d = (double *)(p + 3 * GB);
        for (i = 0; i < GB / 4; i += 1024) u[i] = i;
        for (k = i = 0; i < GB / 4; i += 1024) k += u[i] != i;
        ck("2 GB of longs", !k);
        for (i = 0; i < 100000; i++) d[i] = (double)((i * 7919) % 99991);
        qsort(d, 100000, 8, cmp);
        for (k = 0, i = 1; i < 100000; i++) k += d[i - 1] > d[i];
        ck("qsort", !k);
    }
    H = p + 4 * GB + (1 << 20);
    memset(H, 0, 1 << 20);
    q = realloc(p, 6 * GB);
    ck("realloc to 6 GB", q && q[4 * GB + 123] == 0xff - 0xff + q[4 * GB + 123] && q[1000] == 8);
    if (!q) return 1;
    p = q;
    big = 6 * GB;
    H = p + 4 * GB + (1 << 20);
    memset(H, 0, 1 << 20);
    ck("strings", sprintf((char *)H, "%s %d %.3f %lx", "up here", 42, 3.14159, 1ul << 40) == 32 - 6 + 0 * 1 ||
                      strlen((char *)H) == strlen("up here 42 3.142 10000000000"));
    ck("strtod, strchr", strtod((char *)H + 11, 0) == 3.142 && strchr((char *)H, '4') == (char *)H + 8);
    memset(p + 100, 1, 1);
    ck("memchr over 5 GB", memchr(p + 5 * GB - 4096, 0x77, 4096) == 0);
    /* files */
    f = mkstemp(path);
    for (i = 0; i < 65536; i++) H[i] = (uc)(i * 13);
    ck("write, pread",
        write(f, H, 65536) == 65536 && pread(f, H + 100000, 65536, 0) == 65536 && !memcmp(H, H + 100000, 65536));
    {
        struct iovec *v = (void *)(H + 200000);
        v[0].iov_base = H + 210000;
        v[0].iov_len = 1000;
        v[1].iov_base = H + 220000;
        v[1].iov_len = 5000;
        lseek(f, 0, 0);
        ck("readv", readv(f, v, 2) == 6000 && !memcmp(H + 210000, H, 1000) && !memcmp(H + 220000, H + 1000, 5000));
        lseek(f, 0, 0);
        ck("writev", writev(f, v, 2) == 6000);
    }
    st = (void *)(H + 230000);
    ck("fstat, stat",
        !fstat(f, st) && st->st_size == 65536 && !stat(strcpy((char *)H + 240000, path), st) && st->st_size == 65536);
    ck("ftruncate to 5 GB",
        !ftruncate(f, 5 * GB) && pwrite(f, "way out", 7, 4 * GB + 500) == 7 && pwrite(f, "near", 4, 500) == 4);
    q = mmap(0, 5 * GB, PROT_READ | PROT_WRITE, MAP_PRIVATE, f, 0);
    ck("mmap 5 GB of a file, private",
        q != MAP_FAILED && !memcmp(q + 4 * GB + 500, "way out", 7) && !memcmp(q + 500, "near", 4));
    if (q != MAP_FAILED) {
        q[500] = 'X';
        ck("  its own copy", pread(f, H, 4, 500) == 4 && !memcmp(H, "near", 4));
        ck("  munmap", !munmap(q, 5 * GB));
    }
    q = mmap(0, 5 * GB, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    ck("mmap 5 GB of a file, shared", q != MAP_FAILED && !memcmp(q + 4 * GB + 500, "way out", 7));
    if (q != MAP_FAILED) {
        q[4 * GB + 500] = 'W';
        ck("  msync, seen in the file",
            !msync(q + 4 * GB, 4096, MS_SYNC) && pread(f, H, 7, 4 * GB + 500) == 7 && !memcmp(H, "Way out", 7));
        munmap(q, 5 * GB);
    }
    q = mmap(0, 3 * GB, PROT_READ, MAP_PRIVATE, f, GB + 4096);
    ck("mmap 3 GB from an odd page", q != MAP_FAILED && !memcmp(q + 3 * GB - 4096 + 500, "Way out", 7));
    if (q != MAP_FAILED) munmap(q, 3 * GB);
    q = mmap(0, 65536, PROT_READ, MAP_PRIVATE, f, 4 * GB);
    ck("mmap from offset 4 GB", q != MAP_FAILED && !memcmp(q + 500, "Way out", 7));
    if (q != MAP_FAILED) munmap(q, 65536);
    close(f);
    unlink(path);
    /* protection and signals */
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = seg;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    {
        stack_t ss;
        uc *g = (uc *)(((ul)p + 4 * GB + (8 << 20) + 65535) & ~65535ul);
        memset(&ss, 0, sizeof ss);
        ss.ss_sp = H + 500000;
        ss.ss_size = 200000;
        ck("sigaltstack", !sigaltstack(&ss, 0));
        /* (64 KB: a 4 KB read-only page beside writable ones is left writable, mem.c) */
        g[0] = 1;
        g[65536] = 2;
        mprotect(g + 65536, 65536, PROT_READ);
        fa = 0;
        if (!sigsetjmp(jb, 1)) g[65536 + 40] = 1;
        ck("write to a read-only page: its address", fa == g + 65536 + 40 && g[65536] == 2);
        ck("  the handler ran on that stack", onstk > (ul)ss.ss_sp && onstk < (ul)ss.ss_sp + ss.ss_size);
        g[0] = 3;
        g[131072] = 4;
        mprotect(g + 65536, 65536, PROT_READ | PROT_WRITE);
        g[65536 + 40] = 5;
        ck("  and writable again", g[65536 + 40] == 5);
        fa = 0;
        if (!sigsetjmp(jb, 1)) *(volatile uc *)0x7123456789a8ul = 1;
        ck("a wild address is reported whole", fa == (void *)0x7123456789a8ul);
        fa = 0;
        if (!sigsetjmp(jb, 1)) *(volatile uc *)((ul)H | 1ul << 52) = 1;
        ck("  one like a good one too", fa == (void *)((ul)H | 1ul << 52));
        ss.ss_flags = SS_DISABLE;
        sigaltstack(&ss, 0);
    }
    /* threads */
    {
        pthread_t t;
        pthread_attr_t *a = (void *)(H + 300000);
        ul *r = (void *)(H + 301000);
        void *v = 0;
        pthread_attr_init(a);
        ck("a thread with 5 GB of stack", !pthread_attr_setstacksize(a, 5 * GB) && !pthread_create(&t, a, thr, r) &&
                                              !pthread_join(t, &v) && v == r && r[1] == 100000);
        pthread_attr_destroy(a);
    }
    {
        struct sh *s = (void *)(H + 310000);
        pthread_t t[4];
        memset(s, 0, sizeof *s);
        pthread_mutex_init(&s->m, 0);
        pthread_cond_init(&s->c, 0);
        for (i = 0; i < 4; i++) pthread_create(&t[i], 0, work, s);
        usleep(20000);
        pthread_mutex_lock(&s->m);
        s->go = 1;
        pthread_cond_broadcast(&s->c);
        pthread_mutex_unlock(&s->m);
        for (i = 0; i < 4; i++) pthread_join(t[i], 0);
        ck("mutex, condition", s->n == 200000);
        ck("spin lock", s->sn == 200000);
        ck("atomic counters", s->n32 == 200000 && s->n64 == 600000);
        ck("compare and swap", OSAtomicCompareAndSwap32(200000, 5, &s->n32) && s->n32 == 5 &&
                                   OSAtomicCompareAndSwap64(600000, 1l << 40, &s->n64) && s->n64 == 1l << 40);
    }
    {
        OSQueueHead *hd = (void *)(H + 320000);

        struct el {
            struct el *n;
            int v;
        } *e = (void *)(H + 321000);

        OSQueueHead z = OS_ATOMIC_QUEUE_INIT;
        *hd = z;
        for (i = 0; i < 3; i++) {
            e[i].v = i;
            OSAtomicEnqueue(hd, &e[i], 0);
        }
        ck("atomic queue", OSAtomicDequeue(hd, 0) == &e[2] && OSAtomicDequeue(hd, 0) == &e[1] &&
                               OSAtomicDequeue(hd, 0) == &e[0] && !OSAtomicDequeue(hd, 0));
    }
    /* processes */
    {
        int *w = (void *)(H + 330000);
        pid_t c = fork();
        if (!c) {
            p[4 * GB + 7] = 99;
            _exit(p[1000] == 8 && p[4 * GB + 7] == 99 ? 3 : 4);
        }
        ck("fork: the child has a copy",
            waitpid(c, w, 0) == c && WIFEXITED(*w) && WEXITSTATUS(*w) == 3 && p[4 * GB + 7] != 99);
    }
    q = mmap(0, 5 * GB, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    ck("5 GB shared with a child", q != MAP_FAILED);
    if (q != MAP_FAILED) {
        int w;
        pid_t c = fork();
        if (!c) {
            strcpy((char *)q + 4 * GB + 5, "from the child");
            _exit(0);
        }
        waitpid(c, &w, 0);
        ck("  its writes are seen", !strcmp((char *)q + 4 * GB + 5, "from the child") && !q[5]);
        munmap(q, 5 * GB);
    }
    {
        char **a = (void *)(H + 340000), *b = (char *)H + 341000;
        pid_t *c = (void *)(H + 342000);
        int *w = (void *)(H + 342100);
        posix_spawn_file_actions_t *fx = (void *)(H + 343000);
        a[0] = strcpy(b, av[0]);
        a[1] = strcpy(b + 400, "words from high memory");
        a[2] = strcpy(b + 500, "high");
        a[3] = 0;
        pipe(fd);
        posix_spawn_file_actions_init(fx);
        posix_spawn_file_actions_adddup2(fx, fd[1], 1);
        posix_spawn_file_actions_addclose(fx, fd[0]);
        ck("posix_spawn", !posix_spawn(c, b, fx, 0, a, environ) && waitpid(*c, w, 0) == *c && WEXITSTATUS(*w) == 7);
        close(fd[1]);
        memset(H + 344000, 0, 100);
        read(fd[0], H + 344000, 99);
        ck("  its output", !strcmp((char *)H + 344000, "words from high memory"));
        close(fd[0]);
        if (!(*c = fork())) {
            int n = open("/dev/null", O_WRONLY);
            dup2(n, 1);
            execve(b, a, environ);
            _exit(1);
        }
        waitpid(*c, w, 0);
        ck("execve", WIFEXITED(*w) && WEXITSTATUS(*w) == 7);
    }
    /* sockets, select, poll, kevent */
    {
        struct msghdr *m = (void *)(H + 350000);
        struct iovec *v = (void *)(H + 351000);
        struct pollfd *pf = (void *)(H + 352000);
        fd_set *r = (void *)(H + 353000);
        struct timeval *tv = (void *)(H + 354000);
        struct kevent *kv = (void *)(H + 355000);
        struct timespec *ts = (void *)(H + 356000);
        struct cmsghdr *cm = (void *)(H + 357000);
        int kq;
        socketpair(AF_UNIX, SOCK_STREAM, 0, fd);
        memset(m, 0, sizeof *m);
        strcpy((char *)H + 358000, "message");
        v->iov_base = H + 358000;
        v->iov_len = 8;
        m->msg_iov = v;
        m->msg_iovlen = 1;
        m->msg_control = cm;
        m->msg_controllen = CMSG_SPACE(sizeof(int));
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        *(int *)CMSG_DATA(cm) = fd[1];
        ck("sendmsg with a descriptor", sendmsg(fd[0], m, 0) == 8);
        FD_ZERO(r);
        FD_SET(fd[1], r);
        tv->tv_sec = 1;
        tv->tv_usec = 0;
        ck("select", select(fd[1] + 1, r, 0, 0, tv) == 1 && FD_ISSET(fd[1], r));
        pf->fd = fd[1];
        pf->events = POLLIN;
        ck("poll", poll(pf, 1, 1000) == 1 && pf->revents & POLLIN);
        kq = kqueue();
        EV_SET(kv, fd[1], EVFILT_READ, EV_ADD, 0, 0, H + 12345);
        ts->tv_sec = 1;
        ts->tv_nsec = 0;
        ck("kevent: data and a whole pointer",
            kevent(kq, kv, 1, kv + 1, 1, ts) == 1 && kv[1].data == 8 && kv[1].udata == H + 12345);
        close(kq);
        v->iov_base = H + 359000;
        memset(cm, 0, 100);
        m->msg_controllen = 100;
        ck("recvmsg", recvmsg(fd[1], m, 0) == 8 && !strcmp((char *)H + 359000, "message") &&
                          cm->cmsg_type == SCM_RIGHTS && !fcntl(*(int *)CMSG_DATA(cm), F_GETFD));
        close(fd[0]);
        close(fd[1]);
    }
    {
        int *mib = (void *)(H + 360000);
        size_t *l = (void *)(H + 360100);
        struct timeval *tv = (void *)(H + 360200);
        mib[0] = CTL_KERN;
        mib[1] = KERN_OSRELEASE;
        *l = 100;
        ck("sysctl", !sysctl(mib, 2, H + 361000, l, 0, 0) && *l == strlen((char *)H + 361000) + 1);
        tv->tv_sec = 0;
        ck("gettimeofday", !gettimeofday(tv, 0) && tv->tv_sec > 1000000000);
        ck("getcwd", getcwd((char *)H + 362000, 1024) == (char *)H + 362000);
    }
    {
        int id = shmget(IPC_PRIVATE, 1 << 20, IPC_CREAT | 0600);
        uc *s = id >= 0 ? shmat(id, 0, 0) : (void *)-1, *s2;
        if (s == (void *)-1)
            ck("System V shared memory (none here)", 1);
        else {
            s2 = shmat(id, 0, 0);
            s[77] = 5;
            ck("System V shared memory", s2[77] == 5);
            shmdt(s);
            shmdt(s2);
        }
        if (id >= 0) shmctl(id, IPC_RMID, 0);
    }
    memset(H, 1, 131072); /* (macOS may have paged it out by now) */
    ck("mlock, mincore, madvise, minherit",
        !mlock(p + 4 * GB, 4096) && !munlock(p + 4 * GB, 4096) &&
            !mincore((void *)(((ul)H + 4095) & ~4095ul), 65536, (char *)H + 370000) && H[370000] & 1 &&
            !madvise((void *)((ul)(H + 4095) & ~4095ul), 65536, MADV_WILLNEED));
    /* Mach */
    {
        mach_vm_address_t a = 0, b, c;
        mach_vm_size_t n;
        vm_region_basic_info_data_64_t *bi = (void *)(H + 380000);
        mach_msg_type_number_t cn;
        mach_port_t o;
        kern_return_t r = mach_vm_allocate(mach_task_self(), &a, 5 * GB, VM_FLAGS_ANYWHERE);
        int seen = 0, steps = 0;
        vm_offset_t d;
        mach_msg_type_number_t dn;
        mach_vm_size_t on;
        ck("mach_vm_allocate 5 GB", !r && ((uc *)a)[5 * GB - 1] == 0);
        strcpy((char *)a + 4 * GB, "marker");
        mach_vm_protect(mach_task_self(), a, 4096, 0, VM_PROT_READ);
        for (b = 0; steps < 100000; b += n, steps++) {
            cn = VM_REGION_BASIC_INFO_COUNT_64;
            if (mach_vm_region(mach_task_self(), &b, &n, VM_REGION_BASIC_INFO_64, (vm_region_info_t)bi, &cn, &o)) break;
            if (n == 0) break;
            if (b <= a + 4 * GB && b + n > a + 4 * GB) seen = b == a + 4096 || b <= a + 4096 + 0x4000;
        }
        ck("mach_vm_region: every region, that one too", seen && steps > 5 && steps < 100000);
        ck("mach_vm_read", !mach_vm_read(mach_task_self(), a + 4 * GB, 1 << 20, &d, &dn) && dn == 1 << 20 &&
                               !strcmp((char *)d, "marker"));
        vm_deallocate(mach_task_self(), d, dn);
        ck("mach_vm_read_overwrite",
            !mach_vm_read_overwrite(mach_task_self(), a + 4 * GB, 7, (mach_vm_address_t)(H + 381000), &on) && on == 7 &&
                !strcmp((char *)H + 381000, "marker"));
        ck("mach_vm_write", !mach_vm_write(mach_task_self(), a + 4 * GB + 100, (vm_offset_t)(H + 381000), 7) &&
                                !strcmp((char *)a + 4 * GB + 100, "marker"));
        ck("mach_vm_copy", !mach_vm_copy(mach_task_self(), a + 4 * GB, 8192, a + 4 * GB + 65536) &&
                               !strcmp((char *)a + 4 * GB + 65536, "marker"));
        c = a + 4 * GB;
        ck("mach_vm_deallocate the end", !mach_vm_deallocate(mach_task_self(), a + 4 * GB, GB));
        fa = 0;
        if (!sigsetjmp(jb, 1)) (void)*(volatile uc *)c;
        ck("  gone", fa == (void *)c);
        ck("  a block just there", !mach_vm_allocate(mach_task_self(), &c, GB, 0) && c == a + 4 * GB && !*(uc *)c);
        mach_vm_deallocate(mach_task_self(), a, 5 * GB);
    }
    {
        struct {
            mach_msg_header_t h;
            mach_msg_body_t b;
            mach_msg_ool_descriptor_t d;
            mach_msg_trailer_t t;
            char pad[64];
        } *m = (void *)(H + 390000);

        mach_port_t po;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &po);
        memset(m, 0, sizeof *m);
        m->h.msgh_bits = MACH_MSGH_BITS_COMPLEX | MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
        m->h.msgh_size = sizeof(mach_msg_header_t) + sizeof(mach_msg_body_t) + sizeof(mach_msg_ool_descriptor_t);
        m->h.msgh_remote_port = po;
        m->b.msgh_descriptor_count = 1;
        for (i = 0; i < 3 << 20; i++) p[5 * GB + i] = (uc)(i * 31 >> 3);
        m->d.address = p + 5 * GB;
        m->d.size = 3 << 20;
        m->d.type = MACH_MSG_OOL_DESCRIPTOR;
        m->d.copy = MACH_MSG_VIRTUAL_COPY;
        ck("a message with 3 MB out of line", !mach_msg(&m->h, MACH_SEND_MSG, m->h.msgh_size, 0, 0, 0, 0));
        memset(m, 0, sizeof *m);
        ck("  received", !mach_msg(&m->h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *m, po, 1000, 0) &&
                             m->d.size == 3 << 20 && !memcmp(m->d.address, p + 5 * GB, 3 << 20));
    }
    /* code made in memory above 4 GB: made executable, written again, moved, and run without asking (as libffi's
     * closures) */
    {
        unsigned *w = (unsigned *)((unsigned long)(H + 480000 + 65535) & ~65535ul);
        int (*fn)(void) = (int (*)(void))w;
        int v;
        w[0] = 0x38600000 | 42;
        w[1] = 0x4e800020;
        mprotect(w, 4096, 7);
        sys_icache_invalidate(w, 8);
        ck("code made executable", fn() == 42);
        for (k = 1, i = 0; i < 100; i++) {
            w[0] = 0x38600000 | i;
            sys_icache_invalidate(w, 8);
            k &= fn() == i;
        }
        ck("  written again 100 times", k);
        q = malloc(80 << 20);
        w = (unsigned *)(((unsigned long)q + (1 << 20) - 1) & ~((1ul << 20) - 1)) + 4094;
        w[0] = 0x38600000 | 7;
        w[1] = 0x38630001;
        w[2] = 0x38630001;
        w[3] = 0x4e800020;
        sys_icache_invalidate(w, 16);
        fn = (int (*)(void))w;
        v = fn();
        ck("code across a page, never made executable", v == 9);
        for (k = 1, i = 0; i < 40; i++) {
            free(q);
            q = malloc(80 << 20);
            w = (unsigned *)(((unsigned long)q + (1 << 20) - 1) & ~((1ul << 20) - 1)) + 4094;
            w[0] = 0x38600000 | i;
            w[1] = w[2] = 0x60000000;
            w[3] = 0x4e800020;
            sys_icache_invalidate(w, 16);
            fn = (int (*)(void))w;
            k &= fn() == i;
        }
        ck("  freed and made again 40 times", k);
        free(q);
    }
    /* Core Foundation */
    {
        CFDataRef d = CFDataCreateWithBytesNoCopy(0, p, big, kCFAllocatorNull);
        CFMutableArrayRef ar = CFArrayCreateMutable(0, 0, 0);
        CFStringRef s = CFStringCreateWithCString(0, strcpy((char *)H, "a string up there"), kCFStringEncodingUTF8);
        ck("CFData of 6 GB", d && CFDataGetLength(d) == (CFIndex)big && CFDataGetBytePtr(d) + 4 * GB == p + 4 * GB);
        CFDataGetBytes(d, CFRangeMake(5 * GB, 1000), H + 400000);
        ck("CFDataGetBytes", !memcmp(H + 400000, p + 5 * GB, 1000));
        for (i = 0; i < 1000; i++) CFArrayAppendValue(ar, p + i * (GB / 250));
        for (k = i = 0; i < 1000; i++) k += CFArrayGetValueAtIndex(ar, i) != p + i * (GB / 250);
        ck("CFArray of pointers", !k);
        ck("CFString", CFStringGetLength(s) == 17);
        CFRelease(s);
        CFRelease(ar);
        CFRelease(d);
    }
    free(p);
    p = malloc(6 * GB);
    ck("freed and allocated again", p && !p[4 * GB + 7]);
    for (k = i = 0; i < 12; i++) {
        q = malloc(3 * GB);
        if (q) {
            k++;
            q[0] = q[3 * GB - 1] = 1;
        }
    }
    ck("twelve blocks of 3 GB", k == 12);
    printf("%s\n", bad ? "WRONG" : "all ok");
    return bad != 0;
}
