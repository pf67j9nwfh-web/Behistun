/* sysq2: system calls found missing from ppcx by comparing its table with 10.6's syscall.h - getsid, waitid,
   mlockall, pthread_cancel (markcancel / canceled), per-thread working directories, proc_info (libproc),
   sendfile, aio_fsync, and Carbon's catalog search (searchfs). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <aio.h>n#include <sys/syscall.h>
#include <libproc.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include <CoreServices/CoreServices.h>
static volatile int cleaned, reached;

static void cleanup(void *a) {
    cleaned = 1;
}

static void *canc(void *a) {
    pthread_cleanup_push(cleanup, 0);
    /* sleep is a cancellation point */
    for (;;) {
        reached++;
        sleep(1);
    }
    pthread_cleanup_pop(0);
    return 0;
}

static void *canc_test(void *a) {
    int old;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    while (!*(volatile int *)a) usleep(1000); /* the cancel arrives while disabled */
    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old);
    pthread_testcancel();
    return (void *)7; /* not reached */
}

int main(void) {
    int r;
    char d[256], buf[256];
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(d, sizeof d, "/tmp/sysq2.%d", (int)getpid());
    mkdir(d, 0755);
    printf("getsid self %d same as getsid(getpid) %d\n", getsid(0) > 0, getsid(0) == getsid(getpid()));
    {
        pid_t c = fork();
        siginfo_t si;
        if (!c) _exit(5);
        memset(&si, 0, sizeof si);
        r = waitid(P_PID, c, &si, WEXITED);
        printf("waitid %d signo %d code %d pid ok %d status %d\n", r, si.si_signo, si.si_code, si.si_pid == c,
            si.si_status);
    }
    printf("mlockall %d munlockall %d\n", mlockall(MCL_CURRENT), munlockall());
    {
        pthread_t t;
        void *rv;
        reached = 0;
        pthread_create(&t, 0, canc, 0);
        while (!reached) usleep(1000);
        r = pthread_cancel(t);
        pthread_join(t, &rv);
        printf("pthread_cancel %d joined canceled %d cleanup ran %d\n", r, rv == PTHREAD_CANCELED, cleaned);
    }
    {
        pthread_t t;
        void *rv;
        volatile int go = 0;
        pthread_create(&t, 0, canc_test, (void *)&go);
        usleep(20000);
        pthread_cancel(t);
        go = 1;
        pthread_join(t, &rv);
        printf("deferred cancel at testcancel %d\n", rv == PTHREAD_CANCELED);
    }
    {
        char path[PROC_PIDPATHINFO_MAXSIZE];
        int n;
        pid_t pids[4096];
        r = proc_pidpath(getpid(), path, sizeof path);
        printf("proc_pidpath %d ends sysq2 %d\n", r > 0, r > 0 && strstr(path, "sysq2") != 0);
        n = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof pids);
        printf("proc_listpids some %d has self %d\n", n > 40, ({
            int k, f = 0;
            for (k = 0; k < n / 4; k++)
                if (pids[k] == getpid()) f = 1;
            f;
        }));
        {
            struct proc_bsdinfo bi;
            r = proc_pidinfo(getpid(), PROC_PIDTBSDINFO, 0, &bi, sizeof bi);
            printf("proc_pidinfo bsdinfo %d pid ok %d ppid ok %d comm '%s'\n", r == (int)sizeof bi,
                bi.pbi_pid == (unsigned)getpid(), bi.pbi_ppid == (unsigned)getppid(), bi.pbi_comm);
        }
        r = proc_name(getpid(), buf, sizeof buf);
        printf("proc_name %d '%s'\n", r > 0, buf);
    }
    {
        int s[2], f;
        off_t len = 0;
        struct sf_hdtr h;
        struct iovec hv;
        char got[64];
        snprintf(buf, sizeof buf, "%s/sf", d);
        f = open(buf, O_RDWR | O_CREAT | O_TRUNC, 0644);
        write(f, "0123456789abcdef", 16);
        socketpair(AF_UNIX, SOCK_STREAM, 0, s);
        hv.iov_base = "HDR:";
        hv.iov_len = 4;
        h.headers = &hv;
        h.hdr_cnt = 1;
        h.trailers = 0;
        h.trl_cnt = 0;
        len = 6;
        r = sendfile(f, s[0], 4, &len, &h, 0);
        memset(got, 0, sizeof got);
        read(s[1], got, sizeof got);
        printf("sendfile %d errno %d len %ld got '%s'\n", r, r ? errno : 0, (long)len, got);
        close(s[0]);
        close(s[1]);
        {
            struct aiocb cb;
            memset(&cb, 0, sizeof cb);
            cb.aio_fildes = f;
            r = aio_fsync(O_SYNC, &cb);
            while (aio_error(&cb) == EINPROGRESS) usleep(1000);
            printf("aio_fsync %d error %d return %ld\n", r, aio_error(&cb), (long)aio_return(&cb));
        }
        close(f);
    }
    {
        int f, g;
        snprintf(buf, sizeof buf, "%s/sub", d);
        mkdir(buf, 0755);
        r = syscall(348, buf);
        g = open("rel", O_RDWR | O_CREAT, 0644);
        getcwd(buf, sizeof buf);
        printf("pthread_chdir %d cwd is sub %d created %d", r, strstr(buf, "/sub") != 0, g >= 0);
        close(g);
        f = open(d, O_RDONLY);
        r = syscall(349, f);
        getcwd(buf, sizeof buf);
        printf(" pthread_fchdir %d cwd back %d", r, strstr(buf, "/sub") == 0);
        r = syscall(349, -1);
        getcwd(buf, sizeof buf);
        printf(" reset %d\n", r);
        close(f);
    }
    {
        FSRef dir;
        FSCatalogInfo ci;
        FSSearchParams sp;
        FSIterator it;
        ItemCount n = 0;
        FSRef found[8];
        HFSUniStr255 nm;
        OSStatus e;
        int k;
        UniChar want[] = {'s', 'y', 's', 'q', '2', 'm', 'a', 'r', 'k'};
        snprintf(buf, sizeof buf, "%s/sysq2mark.txt", d);
        close(open(buf, O_CREAT | O_WRONLY, 0644));
        e = FSPathMakeRef((const UInt8 *)"/", &dir, NULL);
        memset(&sp, 0, sizeof sp);
        sp.searchTime = 0;
        sp.searchBits = fsSBPartialName;
        sp.searchNameLength = 9;
        sp.searchName = want;
        e = FSOpenIterator(&dir, kFSIterateSubtree, &it);
        printf("catalog search: iterator %d", (int)e);
        if (!e) {
            int total = 0, hit = 0;
            do {
                n = 0;
                e = FSCatalogSearch(it, &sp, 8, &n, NULL, kFSCatInfoNone, NULL, found, NULL, NULL);
                for (k = 0; k < (int)n; k++) {
                    UInt8 p[1024];
                    total++;
                    if (!FSRefMakePath(&found[k], p, sizeof p) && strstr((char *)p, "sysq2mark")) hit = 1;
                }
            } while (!e && total < 200);
            printf(" end %d found ours %d\n", (int)e, hit);
            FSCloseIterator(it);
        } else
            printf("\n");
        (void)ci;
        (void)nm;
    }
    snprintf(buf, sizeof buf, "rm -rf %s", d);
    system(buf);
    return 0;
}
