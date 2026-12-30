/* thrq: threads and synchronisation with deterministic results - pthread mutex / cond (timed) / rwlock / once /
   keys, named semaphores, Multiprocessing Services tasks and queues, OSAtomic, libdispatch apply, groups and
   serial queues. gcc -arch ppc -o thrq thrq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <errno.h>
#include <sys/time.h>
#include <unistd.h>
#define NT 8
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t key;
static long counter, oncecount, rsum;
static volatile int32_t atom;
static volatile int32_t atom64;

static void init_once(void) {
    oncecount++;
}

static void dtor(void *p) {
    OSAtomicIncrement32(&atom);
    (void)p;
}

static void *worker(void *x) {
    long i, id = (long)x;
    pthread_once(&once, init_once);
    pthread_setspecific(key, (void *)(id + 1));
    for (i = 0; i < 20000; i++) {
        pthread_mutex_lock(&mu);
        counter++;
        pthread_mutex_unlock(&mu);
        OSAtomicAdd32(2, &atom64);
    }
    pthread_rwlock_rdlock(&rw);
    rsum += 0;
    pthread_rwlock_unlock(&rw);
    pthread_rwlock_wrlock(&rw);
    rsum += id;
    pthread_rwlock_unlock(&rw);
    return (void *)((long)pthread_getspecific(key) == id + 1);
}

static OSStatus mptask(void *p) {
    MPQueueID q = (MPQueueID)p;
    MPNotifyQueue(q, (void *)7, (void *)8, (void *)9);
    return 0;
}

int main(void) {
    pthread_t t[NT];
    long i, ok = 0;
    struct timespec ts;
    struct timeval now;
    int r;
    pthread_key_create(&key, dtor);
    for (i = 0; i < NT; i++) pthread_create(&t[i], 0, worker, (void *)i);
    for (i = 0; i < NT; i++) {
        void *v;
        pthread_join(t[i], &v);
        ok += (long)v;
    }
    printf("mutex counter %ld once %ld keys %ld rwsum %ld atomic64 %lld dtors %d\n", counter, oncecount, ok, rsum,
        (long long)atom64, atom);
    gettimeofday(&now, 0);
    ts.tv_sec = now.tv_sec;
    ts.tv_nsec = now.tv_usec * 1000 + 50000000;
    if (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&mu);
    r = pthread_cond_timedwait(&cv, &mu, &ts);
    pthread_mutex_unlock(&mu);
    printf("cond_timedwait %s\n", r == ETIMEDOUT ? "ETIMEDOUT" : "other");
    {
        sem_t *s;
        char nm[64];
        snprintf(nm, sizeof nm, "/thrq.%d", (int)getpid());
        s = sem_open(nm, O_CREAT | O_EXCL, 0600, 2);
        printf("sem_open %s trywait %d %d %d\n", s == SEM_FAILED ? "failed" : "ok", sem_trywait(s), sem_trywait(s),
            sem_trywait(s) ? errno == EAGAIN : 0);
        sem_close(s);
        sem_unlink(nm);
    }
    {
        MPQueueID q;
        MPTaskID tk;
        void *a = 0, *b = 0, *c = 0;
        OSStatus e;
        printf("MPProcessors %s\n", MPProcessors() > 0 ? "some" : "none");
        e = MPCreateQueue(&q);
        e = e ? e : MPCreateTask(mptask, q, 0, 0, 0, 0, 0, &tk);
        e = e ? e : MPWaitOnQueue(q, &a, &b, &c, kDurationForever);
        printf("MP task %d message %ld %ld %ld\n", (int)e, (long)a, (long)b, (long)c);
    }
    {
        __block volatile int32_t sum = 0;
        dispatch_queue_t ser = dispatch_queue_create("thrq.serial", 0);
        dispatch_group_t g = dispatch_group_create();
        __block int n = 0;
        static int order[5];
        dispatch_apply(1000, dispatch_get_global_queue(0, 0), ^(size_t k) { OSAtomicAdd32((int32_t)k, &sum); });
        for (i = 0; i < 5; i++) {
            long v = i;
            dispatch_group_async(g, ser, ^{ order[n++] = (int)v; });
        }
        dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
        printf("dispatch_apply sum %lld serial order %d%d%d%d%d\n", (long long)sum, order[0], order[1], order[2],
            order[3], order[4]);
        {
            dispatch_semaphore_t ds = dispatch_semaphore_create(0);
            __block int fired = 0;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 20000000), dispatch_get_global_queue(0, 0), ^{
              fired = 1;
              dispatch_semaphore_signal(ds);
            });
            printf("dispatch_after %s\n",
                !dispatch_semaphore_wait(ds, dispatch_time(DISPATCH_TIME_NOW, 2000000000LL)) && fired ? "fired"
                                                                                                      : "timeout");
        }
    }
    return 0;
}
