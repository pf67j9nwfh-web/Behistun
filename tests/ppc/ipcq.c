/* ipcq: interprocess communication - pipes, socketpair with SCM_RIGHTS fd passing, Unix-domain stream sockets,
   POSIX shared memory (shm_open) and MAP_SHARED|MAP_ANON across fork, named semaphores across fork, flock/fcntl
   locks seen by a child, CFMessagePort round trip within the process, Mach port send/receive between threads,
   distributed notifications to self. gcc -arch ppc -o ipcq ipcq.c -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <semaphore.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

static int sendfd(int s, int fd) {
    struct msghdr m;
    struct iovec v;
    char c = 'F', cb[CMSG_SPACE(sizeof(int))];
    struct cmsghdr *h;
    memset(&m, 0, sizeof m);
    v.iov_base = &c;
    v.iov_len = 1;
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = cb;
    m.msg_controllen = sizeof cb;
    h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof fd);
    return (int)sendmsg(s, &m, 0);
}

static int recvfd(int s) {
    struct msghdr m;
    struct iovec v;
    char c, cb[CMSG_SPACE(sizeof(int))];
    struct cmsghdr *h;
    int fd = -1;
    memset(&m, 0, sizeof m);
    v.iov_base = &c;
    v.iov_len = 1;
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = cb;
    m.msg_controllen = sizeof cb;
    if (recvmsg(s, &m, 0) < 1) return -1;
    h = CMSG_FIRSTHDR(&m);
    if (h && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

static CFDataRef mpcb(CFMessagePortRef p, SInt32 id, CFDataRef d, void *i) {
    char b[64];
    snprintf(b, sizeof b, "reply %d to %.*s", (int)id, (int)CFDataGetLength(d), CFDataGetBytePtr(d));
    return CFDataCreate(0, (UInt8 *)b, (CFIndex)strlen(b));
}

static mach_port_t mp;

static void *mthr(void *x) {
    struct {
        mach_msg_header_t h;
        int v;
    } m;

    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    m.h.msgh_size = sizeof m;
    m.h.msgh_remote_port = mp;
    m.h.msgh_id = 4242;
    m.v = 0x1234567;
    mach_msg(&m.h, MACH_SEND_MSG, sizeof m, 0, 0, 0, 0);
    return 0;
}

static int notes;

static void ncb(CFNotificationCenterRef c, void *o, CFStringRef n, const void *ob, CFDictionaryRef u) {
    notes++;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

int main(void) {
    int p[2], sv[2], st;
    pid_t pid;
    char buf[128];
    ssize_t n;
    setvbuf(stdout, 0, _IONBF, 0);
    pipe(p);
    if (!(pid = fork())) {
        write(p[1], "from child", 10);
        _exit(0);
    }
    n = read(p[0], buf, sizeof buf);
    waitpid(pid, &st, 0);
    printf("pipe %.*s\n", (int)n, buf);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    if (!(pid = fork())) {
        int fd = open("/etc/hosts", O_RDONLY);
        sendfd(sv[1], fd);
        _exit(0);
    }
    {
        int fd = recvfd(sv[0]);
        waitpid(pid, &st, 0);
        n = fd >= 0 ? read(fd, buf, 1) : -1;
        printf("SCM_RIGHTS fd %s read %d\n", fd >= 0 ? "got" : "none", (int)n);
    }
    {
        char path[104];
        struct sockaddr_un a;
        int ls = socket(AF_UNIX, SOCK_STREAM, 0), cs, as;
        snprintf(path, sizeof path, "/tmp/ipcq.%d", (int)getpid());
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        strcpy(a.sun_path, path);
        unlink(path);
        bind(ls, (struct sockaddr *)&a, sizeof a);
        listen(ls, 1);
        if (!(pid = fork())) {
            cs = socket(AF_UNIX, SOCK_STREAM, 0);
            connect(cs, (struct sockaddr *)&a, sizeof a);
            write(cs, "unix hello", 10);
            _exit(0);
        }
        as = accept(ls, 0, 0);
        n = read(as, buf, sizeof buf);
        waitpid(pid, &st, 0);
        printf("unix socket %.*s\n", (int)n, buf);
        unlink(path);
    }
    {
        char nm[64];
        int fd;
        int *shm, *anon;
        snprintf(nm, sizeof nm, "/ipcq.%d", (int)getpid());
        fd = shm_open(nm, O_CREAT | O_RDWR, 0600);
        ftruncate(fd, 4096);
        shm = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        anon = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
        *shm = 1;
        *anon = 1;
        if (!(pid = fork())) {
            *shm = 77;
            *anon = 88;
            _exit(0);
        }
        waitpid(pid, &st, 0);
        printf("shm_open %d map_anon_shared %d\n", *shm, *anon);
        shm_unlink(nm);
    }
    {
        char nm[64];
        sem_t *s;
        snprintf(nm, sizeof nm, "/ipcqs.%d", (int)getpid());
        s = sem_open(nm, O_CREAT, 0600, 0);
        if (!(pid = fork())) {
            sem_t *c = sem_open(nm, 0);
            usleep(50000);
            sem_post(c);
            _exit(0);
        }
        printf("named sem across fork %d\n", sem_wait(s));
        waitpid(pid, &st, 0);
        sem_close(s);
        sem_unlink(nm);
    }
    {
        char path[64];
        int fd;
        snprintf(path, sizeof path, "/tmp/ipcql.%d", (int)getpid());
        fd = open(path, O_CREAT | O_RDWR, 0600);
        flock(fd, LOCK_EX);
        {
            struct flock fl;
            memset(&fl, 0, sizeof fl);
            fl.l_type = F_WRLCK;
            fl.l_whence = SEEK_SET;
            fl.l_len = 10;
            fcntl(fd, F_SETLK, &fl);
        }
        if (!(pid = fork())) {
            int f2 = open(path, O_RDWR);
            struct flock fl;
            int r1 = flock(f2, LOCK_EX | LOCK_NB), e1 = errno;
            memset(&fl, 0, sizeof fl);
            fl.l_type = F_WRLCK;
            fl.l_len = 10;
            fcntl(f2, F_GETLK, &fl);
            _exit((r1 == -1 && e1 == EWOULDBLOCK ? 1 : 0) | (fl.l_type == F_WRLCK && fl.l_pid == getppid() ? 2 : 0));
        }
        waitpid(pid, &st, 0);
        printf("locks seen by child flock %d fcntl %d\n", WEXITSTATUS(st) & 1, (WEXITSTATUS(st) >> 1) & 1);
        unlink(path);
    }
    {
        CFStringRef nm = CFStringCreateWithFormat(0, 0, CFSTR("com.example.ipcq.%d"), (int)getpid());
        CFMessagePortRef lp = CFMessagePortCreateLocal(0, nm, mpcb, 0, 0), rp;
        CFRunLoopSourceRef src = CFMessagePortCreateRunLoopSource(0, lp, 0);
        CFDataRef rd = 0;
        pthread_t t;
        SInt32 r;
        CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
        rp = CFMessagePortCreateRemote(0, nm);
        r = rp ? CFMessagePortSendRequest(rp, 7, CFDataCreate(0, (UInt8 *)"ping", 4), 2, 2, kCFRunLoopDefaultMode, &rd)
               : -99;
        printf("CFMessagePort %d %.*s\n", (int)r, rd ? (int)CFDataGetLength(rd) : 0,
            rd ? (char *)CFDataGetBytePtr(rd) : "");
        (void)t;
    }
    {
        struct {
            mach_msg_header_t h;
            int v;
            mach_msg_trailer_t tr;
        } m;

        pthread_t t;
        kern_return_t k;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &mp);
        pthread_create(&t, 0, mthr, 0);
        k = mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m, mp, 2000, 0);
        pthread_join(t, 0);
        printf("mach msg %d id %d value %x\n", k, m.h.msgh_id, m.v);
    }
    {
        CFNotificationCenterRef dc = CFNotificationCenterGetDistributedCenter();
        CFStringRef nn = CFStringCreateWithFormat(0, 0, CFSTR("com.example.ipcq.note.%d"), (int)getpid());
        CFNotificationCenterAddObserver(dc, 0, ncb, nn, 0, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterPostNotification(dc, nn, 0, 0, true);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 3, false);
        printf("distributed notification %d\n", notes);
    }
    return 0;
}
