/* forktest.c (PowerPC): fork, the child prints and exits; with a second thread running (as fontd has) */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/wait.h>

static void *spin(void *a) {
    for (;;) usleep(1000);
    return a;
}

int main(int argc, char **argv) {
    pthread_t t;
    if (argc > 1) pthread_create(&t, 0, spin, 0);
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        printf("child %d alive\n", (int)getpid());
        fflush(stdout);
        _exit(7);
    }
    int st = 0;
    if (p < 0) {
        perror("fork");
        return 1;
    }
    waitpid(p, &st, 0);
    printf("parent: child %d exited %d\n", (int)p, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    return 0;
}
