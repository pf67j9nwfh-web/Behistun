/* vqfs.c - PowerPC test for VQ_MOUNT/VQ_UNMOUNT kqueue filesystem notifications. */
#include <sys/event.h>
#include <sys/mount.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    int kq = kqueue();
    struct kevent ch, ev;
    struct timespec to = {40, 0};
    int n;
    EV_SET(&ch, 0, EVFILT_FS, EV_ADD, 0, 0, 0);
    if (kevent(kq, &ch, 1, NULL, 0, NULL) < 0) {
        perror("kevent add");
        return 1;
    }
    printf("waiting\n");
    fflush(stdout);
    n = kevent(kq, NULL, 0, &ev, 1, &to);
    if (n <= 0) {
        printf("no event (%d)\n", n);
        return 1;
    }
    printf("event filter %d fflags %#x (VQ_MOUNT=%#x VQ_UNMOUNT=%#x)\n", ev.filter, ev.fflags, VQ_MOUNT, VQ_UNMOUNT);
    return 0;
}
