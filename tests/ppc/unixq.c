/* unixq: Unix I/O that ported tools and apps use - descriptors passed over a Unix socket (SCM_RIGHTS), socketpair
   credentials, flock and fcntl record locks seen from a child, a pseudo-terminal (openpty, termios, window size),
   poll, POSIX AIO, readv/writev/pread/pwrite, extended attributes incl. the resource fork, utimes/futimes,
   truncate, links, mkstemp, fchdir, statfs, sysconf/pathconf, getrlimit, dup2/close-on-exec, O_NONBLOCK pipes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <aio.h>
#include <util.h>
#include <termios.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <sys/xattr.h>
#include <sys/mount.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
static char D[256];

static const char *P(const char *n) {
    static char b[4][512];
    static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s/%s", D, n);
    return b[i];
}

int main(void) {
    int r, fd, sv[2], p[2];
    char buf[256];
    struct stat st;
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(D, sizeof D, "/tmp/unixq.%d", (int)getpid());
    mkdir(D, 0755);
    /* 1. SCM_RIGHTS */
    {
        struct msghdr m;
        struct iovec v;
        char cb[CMSG_SPACE(sizeof(int))], c = 'x';
        struct cmsghdr *h;
        int f2, f3;
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        fd = open(P("passed"), O_RDWR | O_CREAT | O_TRUNC, 0644);
        write(fd, "through the socket", 18);
        lseek(fd, 0, SEEK_SET);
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
        r = (int)sendmsg(sv[0], &m, 0);
        printf("sendmsg %d\n", r);
        memset(cb, 0, sizeof cb);
        c = 0;
        m.msg_controllen = sizeof cb;
        r = (int)recvmsg(sv[1], &m, 0);
        h = CMSG_FIRSTHDR(&m);
        f2 = -1;
        if (h && h->cmsg_type == SCM_RIGHTS) memcpy(&f2, CMSG_DATA(h), sizeof f2);
        printf("recvmsg %d byte %c rights %d new fd differs %d\n", r, c, h && h->cmsg_type == SCM_RIGHTS,
            f2 != fd && f2 >= 0);
        memset(buf, 0, sizeof buf);
        f3 = (int)read(f2, buf, 7);
        printf("read through passed fd %d '%s' shares offset %ld\n", f3, buf, (long)lseek(fd, 0, SEEK_CUR));
        close(f2);
        close(fd);
        close(sv[0]);
        close(sv[1]);
    }
    /* 2. unix datagram socket with a path, getpeereid */
    {
        struct sockaddr_un a;
        int s1 = socket(AF_UNIX, SOCK_STREAM, 0), s2, s3;
        uid_t u;
        gid_t g;
        socklen_t al = sizeof a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "%s", P("sock"));
        r = bind(s1, (struct sockaddr *)&a, (socklen_t)SUN_LEN(&a));
        listen(s1, 1);
        s2 = socket(AF_UNIX, SOCK_STREAM, 0);
        printf("bind %d connect %d", r, connect(s2, (struct sockaddr *)&a, (socklen_t)SUN_LEN(&a)));
        s3 = accept(s1, (struct sockaddr *)&a, &al);
        printf(" accept %d getpeereid %d mine %d", s3 >= 0, getpeereid(s3, &u, &g), u == getuid() && g == getgid());
        stat(P("sock"), &st);
        printf(" socket file %d\n", S_ISSOCK(st.st_mode));
        close(s1);
        close(s2);
        close(s3);
    }
    /* 3. locks seen from a child */
    {
        int st2;
        struct flock fl;
        fd = open(P("lock"), O_RDWR | O_CREAT, 0644);
        write(fd, "0123456789", 10);
        printf("flock ex %d", flock(fd, LOCK_EX));
        if (!fork()) {
            int f = open(P("lock"), O_RDWR);
            _exit(flock(f, LOCK_EX | LOCK_NB) == 0 ? 0 : errno == EWOULDBLOCK ? 1 : 2);
        }
        wait(&st2);
        printf(" child flock nb -> %s", WEXITSTATUS(st2) == 1 ? "EWOULDBLOCK" : WEXITSTATUS(st2) ? "error" : "got it");
        flock(fd, LOCK_UN);
        memset(&fl, 0, sizeof fl);
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = 2;
        fl.l_len = 3;
        printf(" setlk %d", fcntl(fd, F_SETLK, &fl));
        if (!fork()) {
            int f = open(P("lock"), O_RDWR);
            struct flock g;
            memset(&g, 0, sizeof g);
            g.l_type = F_WRLCK;
            g.l_whence = SEEK_SET;
            g.l_start = 0;
            g.l_len = 10;
            if (fcntl(f, F_GETLK, &g)) _exit(9);
            _exit(g.l_type == F_WRLCK && g.l_start == 2 && g.l_len == 3 && g.l_pid == getppid() ? 0 : 3);
        }
        wait(&st2);
        printf(" child getlk sees it %d\n", WEXITSTATUS(st2) == 0);
        close(fd);
    }
    /* 4. pty */
    {
        int m, s;
        char name[64];
        struct termios t;
        struct winsize w = {30, 100, 0, 0}, w2;
        r = openpty(&m, &s, name, NULL, &w);
        printf("openpty %d name /dev/ttys %d isatty %d", r, !strncmp(name, "/dev/ttys", 9), isatty(s));
        tcgetattr(s, &t);
        printf(" echo %d icanon %d", !!(t.c_lflag & ECHO), !!(t.c_lflag & ICANON));
        ioctl(s, TIOCGWINSZ, &w2);
        printf(" winsize %dx%d", w2.ws_col, w2.ws_row);
        write(m, "hello\n", 6);
        memset(buf, 0, sizeof buf);
        r = (int)read(s, buf, sizeof buf);
        printf(" slave read %d '%.5s'", r, buf);
        t.c_lflag &= ~(ECHO | ICANON);
        tcsetattr(s, TCSANOW, &t);
        tcgetattr(s, &t);
        printf(" raw %d", !(t.c_lflag & (ECHO | ICANON)));
        write(s, "out", 3);
        memset(buf, 0, sizeof buf);
        r = (int)read(m, buf, sizeof buf);
        printf(" master read %d '%s'\n", r, buf);
        close(m);
        close(s);
    }
    /* 5. poll and nonblocking pipes */
    {
        struct pollfd f[2];
        pipe(p);
        fcntl(p[0], F_SETFL, O_NONBLOCK);
        f[0].fd = p[0];
        f[0].events = POLLIN;
        f[1].fd = p[1];
        f[1].events = POLLOUT;
        r = poll(f, 2, 0);
        printf("poll empty %d in %d out %d", r, !!(f[0].revents & POLLIN), !!(f[1].revents & POLLOUT));
        errno = 0;
        r = (int)read(p[0], buf, 1);
        printf(" nb read %d EAGAIN %d", r, errno == EAGAIN);
        write(p[1], "z", 1);
        r = poll(f, 1, 100);
        printf(" poll after write %d in %d", r, !!(f[0].revents & POLLIN));
        close(p[1]);
        f[0].revents = 0;
        read(p[0], buf, 1);
        r = poll(f, 1, 100);
        printf(" closed: hup %d\n", !!(f[0].revents & POLLHUP));
        close(p[0]);
    }
    /* 6. AIO */
    {
        struct aiocb cb;
        const struct aiocb *l[1];
        fd = open(P("aio"), O_RDWR | O_CREAT | O_TRUNC, 0644);
        write(fd, "asynchronous io data", 20);
        memset(&cb, 0, sizeof cb);
        memset(buf, 0, sizeof buf);
        cb.aio_fildes = fd;
        cb.aio_offset = 13;
        cb.aio_buf = buf;
        cb.aio_nbytes = 7;
        r = aio_read(&cb);
        l[0] = &cb;
        aio_suspend(l, 1, NULL);
        printf("aio_read %d error %d return %ld '%s'\n", r, aio_error(&cb), (long)aio_return(&cb), buf);
        close(fd);
    }
    /* 7. vectors and positional I/O */
    {
        struct iovec v[3];
        char a[4] = "abc", b[4] = "DEF", c[6] = "ghijk";
        fd = open(P("vec"), O_RDWR | O_CREAT | O_TRUNC, 0644);
        v[0].iov_base = a;
        v[0].iov_len = 3;
        v[1].iov_base = b;
        v[1].iov_len = 3;
        v[2].iov_base = c;
        v[2].iov_len = 5;
        printf("writev %ld", (long)writev(fd, v, 3));
        printf(" pwrite %ld", (long)pwrite(fd, "XY", 2, 4));
        memset(buf, 0, sizeof buf);
        printf(" pread %ld '%s' offset %ld", (long)pread(fd, buf, 11, 0), buf, (long)lseek(fd, 0, SEEK_CUR));
        lseek(fd, 0, SEEK_SET);
        memset(a, 0, 4);
        memset(b, 0, 4);
        memset(c, 0, 6);
        v[2].iov_len = 5;
        printf(" readv %ld '%s|%s|%s'\n", (long)readv(fd, v, 3), a, b, c);
        close(fd);
    }
    /* 8. extended attributes */
    {
        const char *f = P("xa");
        char v[64];
        fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0644);
        close(fd);
        printf("setxattr %d", setxattr(f, "org.example.k", "value1", 6, 0, 0));
        memset(v, 0, sizeof v);
        printf(" get %ld '%s'", (long)getxattr(f, "org.example.k", v, sizeof v, 0, 0), v);
        printf(" create existing %d errno EEXIST %d", setxattr(f, "org.example.k", "x", 1, 0, XATTR_CREATE),
            errno == EEXIST);
        printf(" rsrc fork %d", setxattr(f, XATTR_RESOURCEFORK_NAME, "RSRCDATA", 8, 0, 0));
        stat(P("xa/..namedfork/rsrc"), &st);
        printf(" namedfork size %ld", (long)st.st_size);
        r = (int)listxattr(f, v, sizeof v, 0);
        printf(" list %d names", r > 0);
        {
            char fi[32];
            memset(fi, 0, 32);
            memcpy(fi, "TEXTttxt", 8);
            printf(" finderinfo %d", setxattr(f, XATTR_FINDERINFO_NAME, fi, 32, 0, 0));
        }
        printf(" remove %d missing ENOATTR %d\n", removexattr(f, "org.example.k", 0),
            getxattr(f, "org.example.k", v, sizeof v, 0, 0) < 0 && errno == ENOATTR);
    }
    /* 9. times, truncate, links, mkstemp, fchdir */
    {
        struct timeval tv[2] = {{1000000000, 0}, {1234567890, 500000}};
        char t[256];
        int d;
        fd = open(P("t"), O_RDWR | O_CREAT | O_TRUNC, 0644);
        write(fd, "1234567890", 10);
        printf("utimes %d", utimes(P("t"), tv));
        stat(P("t"), &st);
        printf(" atime %ld mtime %ld", (long)st.st_atime, (long)st.st_mtime);
        tv[1].tv_sec = 1300000000;
        printf(" futimes %d", futimes(fd, tv));
        fstat(fd, &st);
        printf(" mtime %ld", (long)st.st_mtime);
        printf(" ftruncate %d", ftruncate(fd, 4));
        printf(" truncate %d", truncate(P("t"), 1 << 20));
        stat(P("t"), &st);
        printf(" size %ld\n", (long)st.st_size);
        close(fd);
        printf("link %d nlink", link(P("t"), P("t2")));
        stat(P("t"), &st);
        printf(" %d symlink %d", (int)st.st_nlink, symlink("t", P("ts")));
        memset(t, 0, sizeof t);
        printf(" readlink %ld '%s' lstat link %d", (long)readlink(P("ts"), t, sizeof t), t,
            (lstat(P("ts"), &st), S_ISLNK(st.st_mode)));
        snprintf(t, sizeof t, "%s/tmpXXXXXX", D);
        d = mkstemp(t);
        printf(" mkstemp %d", d >= 0);
        close(d);
        unlink(t);
        d = open(D, O_RDONLY);
        {
            int h = open(".", O_RDONLY);
            printf(" fchdir %d", fchdir(d));
            printf(" relative open %d", (fd = open("t2", O_RDONLY)) >= 0);
            close(fd);
            fchdir(h);
            close(h);
        }
        close(d);
        printf(" rename over %d\n", rename(P("t2"), P("ts")));
    }
    /* 10. limits and file systems */
    {
        struct statfs sf;
        struct rlimit rl;
        statfs(D, &sf);
        printf("statfs blocks>0 %d bsize %ld", sf.f_blocks > 0, (long)sf.f_bsize >= 512);
        printf(" pathconf name_max %ld path_max %ld", pathconf(D, _PC_NAME_MAX), pathconf(D, _PC_PATH_MAX));
        printf(" sysconf open_max>=256 %d pagesize %ld clk_tck %ld", sysconf(_SC_OPEN_MAX) >= 256,
            sysconf(_SC_PAGESIZE), sysconf(_SC_CLK_TCK));
        getrlimit(RLIMIT_NOFILE, &rl);
        printf(" nofile cur>=256 %d", rl.rlim_cur >= 256);
        rl.rlim_cur = 300;
        printf(" setrlimit %d", setrlimit(RLIMIT_NOFILE, &rl));
        getrlimit(RLIMIT_NOFILE, &rl);
        printf(" now %ld\n", (long)rl.rlim_cur);
    }
    /* 11. dup2, close-on-exec, fcntl flags */
    {
        int f = open(P("t"), O_RDONLY), g;
        g = dup2(f, 40);
        printf("dup2 %d", g);
        printf(" cloexec %d", fcntl(g, F_GETFD));
        fcntl(g, F_SETFD, FD_CLOEXEC);
        printf(" -> %d", fcntl(g, F_GETFD));
        printf(" dup's flag %d", fcntl(f, F_GETFD));
        printf(" getfl rdonly %d", (fcntl(f, F_GETFL) & O_ACCMODE) == O_RDONLY);
        printf(" F_DUPFD %d", fcntl(f, F_DUPFD, 50));
        {
            char pb[1024];
            printf(" F_GETPATH ends %d\n", !fcntl(f, F_GETPATH, pb) && strstr(pb, "/t") != 0);
        }
    }
    {
        char cmd[300];
        snprintf(cmd, sizeof cmd, "rm -rf %s", D);
        system(cmd);
    }
    return 0;
}
