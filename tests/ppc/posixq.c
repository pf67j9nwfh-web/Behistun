/* posixq: POSIX facilities apps lean on - pipes/poll/select, mmap (shared, private, anonymous), msync, mprotect
   with a SIGSEGV handler, fcntl/flock locks across fork, POSIX and System V semaphores, SysV shm and msg queues,
   socketpair with SCM_RIGHTS, getpw/getgr, realpath, glob, fnmatch, regex, scandir, fifo, mkstemp, links,
   utimes, statvfs, rlimits, itimer, wait status. Output is deterministic. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <poll.h>
#include <glob.h>
#include <fnmatch.h>
#include <regex.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <semaphore.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <sys/un.h>

static sigjmp_buf jb;
static volatile int segv;

static void on_segv(int s) {
    (void)s;
    segv++;
    siglongjmp(jb, 1);
}

static volatile int alarms;

static void on_alrm(int s) {
    (void)s;
    alarms++;
}

static int sel_dir(struct dirent *d) {
    return d->d_name[0] != '.';
}

int main(void) {
    char dir[] = "/tmp/posixq.XXXXXX", p[1200], p2[1200], buf[256];
    int fd, r, i;
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    printf("mkdtemp ok\n");
    /* pipes, poll, select */
    {
        int pf[2];
        struct pollfd pd;
        fd_set rs;
        struct timeval tv = {0, 0};
        pipe(pf);
        pd.fd = pf[0];
        pd.events = POLLIN;
        printf("poll empty %d", poll(&pd, 1, 0));
        write(pf[1], "abc", 3);
        r = poll(&pd, 1, 100);
        printf(" after write %d revents %x", r, pd.revents);
        FD_ZERO(&rs);
        FD_SET(pf[0], &rs);
        printf(" select %d", select(pf[0] + 1, &rs, 0, 0, &tv));
        r = read(pf[0], buf, sizeof buf);
        printf(" read %d\n", r);
        close(pf[1]);
        pd.events = POLLIN;
        r = poll(&pd, 1, 100);
        printf("poll after close %d hup %d read %zd\n", r, !!(pd.revents & POLLHUP), read(pf[0], buf, 1));
        close(pf[0]);
    }
    /* mmap */
    snprintf(p, sizeof p, "%s/m", dir);
    fd = open(p, O_RDWR | O_CREAT, 0644);
    ftruncate(fd, 8192);
    {
        char *a = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0),
             *b = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
        strcpy(a, "shared");
        printf("mmap shared->private sees '%s'", b);
        strcpy(b + 100, "private");
        printf(" msync %d", msync(a, 8192, MS_SYNC));
        pread(fd, buf, 7, 0);
        buf[6] = 0;
        printf(" file '%s'", buf);
        pread(fd, buf, 8, 100);
        printf(" file@100 '%.7s'\n", buf[0] ? buf : "(empty)");
        {
            pid_t c = fork();
            if (!c) {
                strcpy(a + 200, "child");
                _exit(0);
            }
            waitpid(c, 0, 0);
            printf("child wrote via MAP_SHARED: '%s'\n", a + 200);
        }
        munmap(a, 8192);
        munmap(b, 8192);
    }
    {
        char *z = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        z[0] = 1;
        signal(SIGSEGV, on_segv);
        signal(SIGBUS, on_segv);
        mprotect(z, 4096, PROT_READ);
        if (!sigsetjmp(jb, 1)) {
            z[0] = 2;
            printf("write to read-only page: no fault\n");
        } else
            printf("write to read-only page: fault caught (%d), value %d\n", segv, z[0]);
        mprotect(z, 4096, PROT_READ | PROT_WRITE);
        z[0] = 3;
        printf("after mprotect rw: %d\n", z[0]);
        munmap(z, 4096);
    }
    /* locks */
    {
        struct flock fl = {0};
        pid_t c;
        int st;
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = 0;
        fl.l_len = 10;
        printf("fcntl F_SETLK %d", fcntl(fd, F_SETLK, &fl));
        c = fork();
        if (!c) {
            int f2 = open(p, O_RDWR);
            struct flock g = fl;
            int e = fcntl(f2, F_SETLK, &g);
            _exit(e == -1 ? (errno == EAGAIN || errno == EACCES ? 1 : 2) : 0);
        }
        waitpid(c, &st, 0);
        printf(" child blocked %d", WEXITSTATUS(st));
        fl.l_type = F_GETLK;
        {
            struct flock q = fl;
            q.l_type = F_WRLCK;
            fcntl(fd, F_GETLK, &q);
            printf(" own GETLK type %s\n", q.l_type == F_UNLCK ? "unlck" : "locked");
        }
        printf("flock LOCK_EX %d", flock(fd, LOCK_EX | LOCK_NB));
        c = fork();
        if (!c) {
            int f2 = open(p, O_RDWR);
            _exit(flock(f2, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK ? 1 : 0);
        }
        waitpid(c, &st, 0);
        printf(" child flock blocked %d\n", WEXITSTATUS(st));
        flock(fd, LOCK_UN);
    }
    close(fd);
    /* POSIX semaphores */
    {
        char nm[64];
        sem_t *s;
        snprintf(nm, sizeof nm, "/pq%d", (int)getpid() % 100000);
        s = sem_open(nm, O_CREAT | O_EXCL, 0600, 1);
        printf("sem_open %s", s == SEM_FAILED ? "failed" : "ok");
        if (s != SEM_FAILED) {
            printf(" trywait %d trywait2 %d(%s) post %d", sem_trywait(s), sem_trywait(s),
                errno == EAGAIN ? "EAGAIN" : "?", sem_post(s));
            sem_close(s);
            printf(" unlink %d", sem_unlink(nm));
        }
        printf("\n");
    }
    /* System V */
    {
        int id = semget(IPC_PRIVATE, 2, IPC_CREAT | 0600);
        struct sembuf op = {0, 1, 0};
        printf("semget %s", id < 0 ? "failed" : "ok");
        if (id >= 0) {
            semop(id, &op, 1);
            printf(" val %d", semctl(id, 0, GETVAL));
            printf(" rm %d", semctl(id, 0, IPC_RMID));
        }
        id = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
        printf(" shmget %s", id < 0 ? "failed" : "ok");
        if (id >= 0) {
            char *a = shmat(id, 0, 0);
            pid_t c = fork();
            if (!c) {
                char *b = shmat(id, 0, 0);
                strcpy(b, "shm-child");
                _exit(0);
            }
            waitpid(c, 0, 0);
            printf(" shm '%s'", a);
            shmdt(a);
            shmctl(id, IPC_RMID, 0);
        }
        id = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
        printf(" msgget %s", id < 0 ? "failed" : "ok");
        if (id >= 0) {
            struct {
                long t;
                char s[16];
            } m = {7, "hello"}, n;

            msgsnd(id, &m, 6, 0);
            r = (int)msgrcv(id, &n, 16, 0, 0);
            printf(" msgrcv %d type %ld '%s'", r, n.t, n.s);
            msgctl(id, IPC_RMID, 0);
        }
        printf("\n");
    }
    /* socketpair + SCM_RIGHTS */
    {
        int sv[2], tfd;
        struct msghdr mh = {0};
        struct iovec io;
        char cb[CMSG_SPACE(sizeof(int))], c1 = 'x';
        struct cmsghdr *cm;
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        snprintf(p2, sizeof p2, "%s/passed", dir);
        tfd = open(p2, O_RDWR | O_CREAT, 0644);
        write(tfd, "passed-fd", 9);
        lseek(tfd, 0, SEEK_SET);
        io.iov_base = &c1;
        io.iov_len = 1;
        mh.msg_iov = &io;
        mh.msg_iovlen = 1;
        mh.msg_control = cb;
        mh.msg_controllen = sizeof cb;
        cm = CMSG_FIRSTHDR(&mh);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &tfd, sizeof(int));
        printf("sendmsg %zd", sendmsg(sv[0], &mh, 0));
        memset(cb, 0, sizeof cb);
        mh.msg_controllen = sizeof cb;
        r = (int)recvmsg(sv[1], &mh, 0);
        cm = CMSG_FIRSTHDR(&mh);
        if (cm && cm->cmsg_type == SCM_RIGHTS) {
            int got;
            memcpy(&got, CMSG_DATA(cm), sizeof got);
            memset(buf, 0, sizeof buf);
            read(got, buf, 9);
            printf(" recvmsg %d fd works '%s'\n", r, buf);
            close(got);
        } else
            printf(" recvmsg %d no fd\n", r);
        close(tfd);
        close(sv[0]);
        close(sv[1]);
    }
    /* AF_UNIX named socket */
    {
        int s = socket(AF_UNIX, SOCK_STREAM, 0), c = socket(AF_UNIX, SOCK_STREAM, 0), a;
        struct sockaddr_un un = {0};
        un.sun_family = AF_UNIX;
        snprintf(un.sun_path, sizeof un.sun_path, "%s/sock", dir);
        printf("bind %d listen %d", bind(s, (struct sockaddr *)&un, sizeof un), listen(s, 1));
        printf(" connect %d", connect(c, (struct sockaddr *)&un, sizeof un));
        a = accept(s, 0, 0);
        write(c, "unix!", 5);
        memset(buf, 0, sizeof buf);
        read(a, buf, 5);
        printf(" got '%s'\n", buf);
        close(a);
        close(c);
        close(s);
    }
    /* users, groups */
    {
        struct passwd *pw = getpwuid(0);
        struct group *gr = getgrgid(0);
        printf("getpwuid(0) %s home %s shell %s; getgrgid(0) %s\n", pw ? pw->pw_name : "-", pw ? pw->pw_dir : "-",
            pw ? pw->pw_shell : "-", gr ? gr->gr_name : "-");
        pw = getpwnam("nobody");
        printf("getpwnam(nobody) uid %d\n", pw ? (int)pw->pw_uid : 0);
    }
    /* paths, glob, fnmatch, regex, scandir */
    snprintf(p, sizeof p, "%s/a", dir);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/a/one.txt", dir);
    close(open(p, O_CREAT | O_WRONLY, 0644));
    snprintf(p, sizeof p, "%s/a/two.txt", dir);
    close(open(p, O_CREAT | O_WRONLY, 0644));
    snprintf(p, sizeof p, "%s/a/three.c", dir);
    close(open(p, O_CREAT | O_WRONLY, 0644));
    {
        glob_t g;
        snprintf(p, sizeof p, "%s/a/*.txt", dir);
        r = glob(p, 0, 0, &g);
        printf("glob %d n %zu:", r, g.gl_pathc);
        for (i = 0; i < (int)g.gl_pathc; i++) printf(" %s", strrchr(g.gl_pathv[i], '/') + 1);
        printf("\n");
        globfree(&g);
    }
    printf("fnmatch %d %d %d\n", fnmatch("*.t?t", "x.txt", 0), fnmatch("[a-c]*", "dog", 0),
        fnmatch("a/*", "a/b/c", FNM_PATHNAME));
    {
        regex_t re;
        regmatch_t m[3];
        r = regcomp(&re, "([a-z]+)-([0-9]+)", REG_EXTENDED);
        r = regexec(&re, "id: abc-123 end", 3, m, 0);
        printf("regex %d [%d,%d] [%d,%d]\n", r, (int)m[1].rm_so, (int)m[1].rm_eo, (int)m[2].rm_so, (int)m[2].rm_eo);
        regfree(&re);
    }
    {
        struct dirent **nl;
        snprintf(p, sizeof p, "%s/a", dir);
        r = scandir(p, &nl, sel_dir, alphasort);
        printf("scandir %d:", r);
        for (i = 0; i < r; i++) {
            printf(" %s", nl[i]->d_name);
            free(nl[i]);
        }
        printf("\n");
        free(nl);
    }
    {
        char rp[1200], lnk[1200];
        snprintf(p, sizeof p, "%s/a/../a/./one.txt", dir);
        realpath(p, rp);
        printf("realpath ends %s", strstr(rp, "/a/one.txt") ? "/a/one.txt" : rp);
        snprintf(p, sizeof p, "%s/a/one.txt", dir);
        snprintf(p2, sizeof p2, "%s/ln", dir);
        printf(" symlink %d", symlink(p, p2));
        r = (int)readlink(p2, lnk, sizeof lnk - 1);
        lnk[r > 0 ? r : 0] = 0;
        printf(" readlink ok %d", !strcmp(lnk, p));
        snprintf(p2, sizeof p2, "%s/hard", dir);
        printf(" link %d", link(p, p2));
        {
            struct stat st;
            stat(p, &st);
            printf(" nlink %d\n", (int)st.st_nlink);
        }
    }
    {
        struct timeval tv[2] = {{1000000000, 0}, {1100000000, 500000}};
        struct stat st;
        snprintf(p, sizeof p, "%s/a/one.txt", dir);
        printf("utimes %d", utimes(p, tv));
        stat(p, &st);
        printf(" atime %ld mtime %ld\n", (long)st.st_atime, (long)st.st_mtime);
    }
    {
        snprintf(p, sizeof p, "%s/fifo", dir);
        printf("mkfifo %d", mkfifo(p, 0600));
        {
            struct stat st;
            stat(p, &st);
            printf(" isfifo %d", S_ISFIFO(st.st_mode));
        }
        pid_t c = fork();
        if (!c) {
            int w = open(p, O_WRONLY);
            write(w, "fifo", 4);
            _exit(0);
        }
        fd = open(p, O_RDONLY);
        memset(buf, 0, 8);
        read(fd, buf, 4);
        close(fd);
        waitpid(c, 0, 0);
        printf(" read '%s'\n", buf);
    }
    {
        char t[1200];
        snprintf(t, sizeof t, "%s/tmpXXXXXX", dir);
        fd = mkstemp(t);
        printf("mkstemp %s", fd >= 0 ? "ok" : "failed");
        close(fd);
        unlink(t);
        struct statvfs sv;
        printf(" statvfs %d bsize>0 %d\n", statvfs(dir, &sv), sv.f_bsize > 0);
    }
    {
        struct rlimit rl;
        getrlimit(RLIMIT_NOFILE, &rl);
        printf("RLIMIT_NOFILE cur>=256 %d", rl.rlim_cur >= 256);
        getrlimit(RLIMIT_STACK, &rl);
        printf(" stack cur %lu\n", (unsigned long)rl.rlim_cur);
    }
    {
        struct itimerval it = {{0, 20000}, {0, 20000}};
        signal(SIGALRM, on_alrm);
        setitimer(ITIMER_REAL, &it, 0);
        while (alarms < 3) pause();
        memset(&it, 0, sizeof it);
        setitimer(ITIMER_REAL, &it, 0);
        printf("itimer alarms >= 3: %d\n", alarms >= 3);
    }
    {
        int st;
        pid_t c = fork();
        if (!c) _exit(42);
        waitpid(c, &st, 0);
        printf("exit status %d", WEXITSTATUS(st));
        c = fork();
        if (!c) {
            raise(SIGTERM);
            _exit(0);
        }
        waitpid(c, &st, 0);
        printf(" signaled %d sig %d", WIFSIGNALED(st), WTERMSIG(st));
        c = fork();
        if (!c) {
            kill(getpid(), SIGSTOP);
            _exit(3);
        }
        waitpid(c, &st, WUNTRACED);
        printf(" stopped %d", WIFSTOPPED(st));
        kill(c, SIGCONT);
        waitpid(c, &st, 0);
        printf(" then exit %d\n", WEXITSTATUS(st));
    }
    {
        char cmd[1300];
        snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
        printf("cleanup %d\n", system(cmd));
    }
    return 0;
}
