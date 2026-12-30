/* kqq: kqueue file and process watching - EVFILT_VNODE (write, extend, attrib, rename, delete) on a file and a
   directory, EVFILT_PROC NOTE_EXIT on a child with its status, EVFILT_READ on a pipe with data count,
   gcc -arch ppc -o kqq kqq.c */
#include <sys/event.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int kq;

static unsigned wait1(const char *what, int *ident) {
    struct kevent e;
    struct timespec t = {2, 0};
    int n = kevent(kq, 0, 0, &e, 1, &t);
    if (n < 1) {
        printf("%s: none\n", what);
        return 0;
    }
    if (ident) *ident = (int)e.ident;
    return (unsigned)e.fflags | (e.filter == EVFILT_READ ? 0x80000000u | (unsigned)e.data : 0);
}

int main(void) {
    char d[64], f[96], g[96];
    int fd, dfd, p[2];
    struct kevent ch[4];
    pid_t pid;
    unsigned r;
    snprintf(d, sizeof d, "/tmp/kqq.%d", (int)getpid());
    mkdir(d, 0755);
    snprintf(f, sizeof f, "%s/a", d);
    snprintf(g, sizeof g, "%s/b", d);
    fd = open(f, O_CREAT | O_RDWR, 0644);
    dfd = open(d, O_RDONLY);
    kq = kqueue();
    EV_SET(&ch[0], fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
        NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME | NOTE_DELETE, 0, 0);
    EV_SET(&ch[1], dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0, 0);
    kevent(kq, ch, 2, 0, 0, 0);
    write(fd, "hello", 5);
    r = wait1("write", 0);
    printf("file write fflags write %d extend %d\n", !!(r & NOTE_WRITE), !!(r & NOTE_EXTEND));
    fchmod(fd, 0600);
    printf("chmod attrib %d\n", !!(wait1("chmod", 0) & NOTE_ATTRIB));
    {
        int id1 = -1, id2 = -1;
        unsigned a, b;
        rename(f, g);
        a = wait1("rename", &id1);
        b = wait1("rename2", &id2);
        printf("rename: file rename %d dir write %d\n", ((id1 == fd ? a : b) & NOTE_RENAME) != 0,
            ((id1 == dfd ? a : b) & NOTE_WRITE) != 0);
    }
    unlink(g);
    {
        int id = -1;
        unsigned a = wait1("delete", &id), b = 0;
        int id2 = -1;
        if (id != fd) {
            b = wait1("delete2", &id2);
            a = b;
        }
        printf("unlink delete %d\n", !!(a & NOTE_DELETE));
    }
    pipe(p);
    EV_SET(&ch[0], p[0], EVFILT_READ, EV_ADD, 0, 0, 0);
    kevent(kq, ch, 1, 0, 0, 0);
    write(p[1], "12345", 5);
    r = wait1("read", 0);
    printf("pipe read data %u\n", r & 0xffff);
    EV_SET(&ch[0], p[0], EVFILT_READ, EV_DELETE, 0, 0, 0);
    kevent(kq, ch, 1, 0, 0, 0);
    if (!(pid = fork())) {
        usleep(100000);
        _exit(3);
    }
    EV_SET(&ch[0], pid, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, 0);
    kevent(kq, ch, 1, 0, 0, 0);
    {
        struct kevent e;
        struct timespec t = {3, 0};
        int n = kevent(kq, 0, 0, &e, 1, &t), st;
        printf("proc exit event %d note_exit %d\n", n, n > 0 && (e.fflags & NOTE_EXIT));
        waitpid(pid, &st, 0);
    }
    rmdir(d);
    return 0;
}
