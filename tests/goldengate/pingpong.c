// pingpong: semaphore hand-overs between two threads per second; and a 4-thread pthread mutex counter
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
static semaphore_t a, b;
static int N = 100000;

static void *t(void *x) {
    for (int i = 0; i < N; i++) {
        semaphore_wait(a);
        semaphore_signal(b);
    }
    return x;
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static long cnt;

static void *w(void *x) {
    for (int i = 0; i < 100000; i++) {
        pthread_mutex_lock(&mu);
        cnt++;
        pthread_mutex_unlock(&mu);
    }
    return x;
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void) {
    semaphore_create(mach_task_self(), &a, 0, 0);
    semaphore_create(mach_task_self(), &b, 0, 0);
    pthread_t th;
    pthread_create(&th, 0, t, 0);
    double t0 = now();
    for (int i = 0; i < N; i++) {
        semaphore_signal(a);
        semaphore_wait(b);
    }
    double t1 = now();
    printf("semaphore round trips: %.0f/s\n", N / (t1 - t0));
    pthread_t ws[4];
    t0 = now();
    for (int i = 0; i < 4; i++) pthread_create(&ws[i], 0, w, 0);
    for (int i = 0; i < 4; i++) pthread_join(ws[i], 0);
    printf("4-thread mutex: %ld in %.2f s\n", cnt, now() - t0);
    return 0;
}
