/* mtx [threads] [iterations] [mode]: pthread mutex counter (sys_misc's pthreads step)
   mode 0: one shared mutex; 1: a mutex per thread (no contention); 2: OSSpinLock shared */
#include <pthread.h>
#include <libkern/OSAtomic.h>
#include <stdio.h>
#include <stdlib.h>
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER, mus[64];
static OSSpinLock sl;
static long g_cnt, g_it = 100000;
static int g_mode;

static void *worker(void *a) {
    long i, k = (long)a;
    for (i = 0; i < g_it; i++) {
        if (g_mode == 1) {
            pthread_mutex_lock(&mus[k]);
            g_cnt++;
            pthread_mutex_unlock(&mus[k]);
        } else if (g_mode == 2) {
            OSSpinLockLock(&sl);
            g_cnt++;
            OSSpinLockUnlock(&sl);
        } else {
            pthread_mutex_lock(&mu);
            g_cnt++;
            pthread_mutex_unlock(&mu);
        }
    }
    return a;
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 4, i;
    pthread_t th[64];
    if (argc > 2) g_it = atol(argv[2]);
    g_mode = argc > 3 ? atoi(argv[3]) : 0;
    setvbuf(stdout, 0, _IONBF, 0);
    for (i = 0; i < 64; i++) pthread_mutex_init(&mus[i], 0);
    for (i = 0; i < n; i++) pthread_create(&th[i], 0, worker, (void *)(long)i);
    for (i = 0; i < n; i++) pthread_join(th[i], 0);
    printf("pthreads %ld\n", g_cnt);
    return 0;
}
