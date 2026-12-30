/* rwq: stress the 10.6 libc rwlock / mutex slow paths - rounds of 8 threads on a freshly
   statically-initialised rwlock (lazy init race) and mutex. Prints per-mode totals. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NT 8
static pthread_rwlock_t rw;
static pthread_mutex_t mu;
static long sum;
static int mode;

static void *w(void *x) {
    long id = (long)x, i;
    for (i = 0; i < 200; i++) {
        if (mode == 0) {
            pthread_rwlock_rdlock(&rw);
            pthread_rwlock_unlock(&rw);
            pthread_rwlock_wrlock(&rw);
            sum += id;
            pthread_rwlock_unlock(&rw);
        } else {
            pthread_mutex_lock(&mu);
            sum += id;
            pthread_mutex_unlock(&mu);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 200, r, m;
    long i;
    pthread_t t[NT];
    for (m = 0; m < 2; m++) {
        mode = m;
        sum = 0;
        for (r = 0; r < rounds; r++) {
            pthread_rwlock_t ri = PTHREAD_RWLOCK_INITIALIZER;
            pthread_mutex_t mi = PTHREAD_MUTEX_INITIALIZER;
            if (mode == 0) {
                if (r) pthread_rwlock_destroy(&rw);
                memcpy(&rw, &ri, sizeof rw);
                if (argc > 2) pthread_rwlock_init(&rw, 0);
            } else {
                if (r) pthread_mutex_destroy(&mu);
                memcpy(&mu, &mi, sizeof mu);
            }
            for (i = 0; i < NT; i++) pthread_create(&t[i], 0, w, (void *)i);
            for (i = 0; i < NT; i++) pthread_join(t[i], 0);
        }
        printf("%s rounds %d sum %ld\n", m ? "mutex" : "rwlock", rounds, sum);
        fflush(stdout);
    }
    return 0;
}
