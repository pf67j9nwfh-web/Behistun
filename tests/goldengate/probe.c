/* probe.c: PowerPC probes for Behistun on Golden Gate. probe N runs step N only (0 = all). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/time.h>
#include <libkern/OSAtomic.h>
#include <CoreFoundation/CoreFoundation.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static OSSpinLock lk;
static volatile int counter;

static void *plain(void *a) {
    int i;
    for (i = 0; i < 100000; i++) OSAtomicAdd32(1, (int32_t *)&counter);
    return a;
}

static void *noop(void *a) {
    return a;
}

static void *worker(void *a) {
    int i;
    for (i = 0; i < 100000; i++) {
        OSSpinLockLock(&lk);
        counter++;
        OSSpinLockUnlock(&lk);
    }
    return a;
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 0;
    double t;
    setvbuf(stdout, 0, _IONBF, 0);
    if (!n || n == 1) {
        t = now();
        usleep(200000);
        printf("1 usleep(200 ms) took %.0f ms\n", (now() - t) * 1000);
    }
    if (!n || n == 2) {
        t = now();
        sleep(1);
        printf("2 sleep(1) took %.0f ms\n", (now() - t) * 1000);
    }
    if (!n || n == 3) {
        int32_t v = 5;
        OSAtomicCompareAndSwap32(5, 7, &v);
        OSAtomicAdd32(3, &v);
        printf("3 atomics: %d (want 10)\n", v);
    }
    if (!n || n == 4) {
        OSSpinLockLock(&lk);
        OSSpinLockUnlock(&lk);
        printf("4 spin lock uncontended ok\n");
    }
    if (!n || n == 5) {
        pthread_t a, b;
        counter = 0;
        t = now();
        pthread_create(&a, 0, worker, 0);
        pthread_create(&b, 0, worker, 0);
        pthread_join(a, 0);
        pthread_join(b, 0);
        printf("5 two threads x 100000 locked increments: %d (want 200000) in %.0f ms\n", counter, (now() - t) * 1000);
    }
    if (!n || n == 6) {
        pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&m);
        pthread_mutex_unlock(&m);
        printf("6 mutex ok\n");
    }
    if (!n || n == 7) {
        CFStringRef s = CFStringCreateWithCString(0, "hello", kCFStringEncodingUTF8);
        printf("7 CFString length %ld\n", (long)CFStringGetLength(s));
        CFRelease(s);
    }
    if (!n || n == 8) {
        CFMutableArrayRef a = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        CFArrayAppendValue(a, CFSTR("x"));
        printf("8 CFArray count %ld\n", (long)CFArrayGetCount(a));
        CFRelease(a);
    }
    if (!n || n == 9) {
        CFLocaleRef l = CFLocaleCopyCurrent();
        printf("9 CFLocale %s\n", l ? "ok" : "null");
        if (l) CFRelease(l);
    }
    if (n == 10) {
        pthread_t a;
        pthread_create(&a, 0, noop, 0);
        pthread_join(a, 0);
        printf("10 one empty thread ok\n");
    }
    if (n == 11) {
        pthread_t a;
        counter = 0;
        pthread_create(&a, 0, worker, 0);
        pthread_join(a, 0);
        printf("11 one locking thread: %d\n", counter);
    }
    if (n == 12) {
        pthread_t a, b;
        counter = 0;
        pthread_create(&a, 0, plain, 0);
        pthread_create(&b, 0, plain, 0);
        pthread_join(a, 0);
        pthread_join(b, 0);
        printf("12 two threads atomic add: %d\n", counter);
    }
    printf("done\n");
    return 0;
}
