/* mtq: multithreaded stress of the guest runtime - 8 threads at once fill Objective-C method caches of freshly
   added classes, use autorelease pools, NSString / NSDictionary / NSNumber, CFRunLoop timers per thread,
   malloc and free across threads (a shared queue), and @synchronized. Prints only totals.
   gcc -arch ppc -o mtq mtq.m -framework Foundation */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <pthread.h>
#include <libkern/OSAtomic.h>
#define NT 8
#define NC 40
static Class cls[NC];
static volatile int32_t total, timers, freed;
static long syncsum;

static id imp_val(id self, SEL _cmd) {
    return (id)(long)1;
}

static void *q[4096];
static volatile int32_t qh, qt;
static OSSpinLock ql = OS_SPINLOCK_INIT;

static void tick(CFRunLoopTimerRef t, void *i) {
    if (++*(int *)i >= 5) CFRunLoopStop(CFRunLoopGetCurrent());
}

static void *w(void *x) {
    long tid = (long)x;
    int i, k, n = 0, ticks = 0;
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    for (k = 0; k < 30; k++) {
        NSAutoreleasePool *ip = [NSAutoreleasePool new];
        NSMutableDictionary *d = [NSMutableDictionary dictionary];
        for (i = 0; i < NC; i++) {
            id o = [[cls[(i + tid + k) % NC] alloc] init];
            n += (int)(long)[o performSelector:sel_registerName("value")];
            [d setObject:[NSNumber numberWithInt:i] forKey:[NSString stringWithFormat:@"k%d.%ld", i, tid]];
            [o release];
        }
        n += [d count] == NC ? 0 : 1000;
        for (i = 0; i < 20; i++) {
            void *m = malloc(16 + (i * 37 + k) % 3000);
            OSSpinLockLock(&ql);
            if (qh - qt < 4000)
                q[qh++ % 4096] = m;
            else
                free(m);
            OSSpinLockUnlock(&ql);
        }
        for (i = 0; i < 20; i++) {
            void *m = 0;
            OSSpinLockLock(&ql);
            if (qt < qh) m = q[qt++ % 4096];
            OSSpinLockUnlock(&ql);
            if (m) {
                free(m);
                OSAtomicIncrement32(&freed);
            }
        }
        @synchronized(cls[0]) {
            syncsum += tid;
        }
        [ip release];
    }
    {
        CFRunLoopTimerContext c = {0, &ticks, 0, 0, 0};
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 0.01, 0.01, 0, 0, tick, &c);
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, false);
        if (ticks >= 5) OSAtomicIncrement32(&timers);
    }
    OSAtomicAdd32(n, &total);
    [p release];
    return 0;
}

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    pthread_t t[NT];
    long i;
    for (i = 0; i < NC; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "MTQClass%ld", i);
        cls[i] = objc_allocateClassPair([NSObject class], nm, 0);
        class_addMethod(cls[i], sel_registerName("value"), (IMP)imp_val, "@@:");
        objc_registerClassPair(cls[i]);
    }
    for (i = 0; i < NT; i++) pthread_create(&t[i], 0, w, (void *)i);
    for (i = 0; i < NT; i++) pthread_join(t[i], 0);
    {
        void *m;
        while (qt < qh) {
            m = q[qt++ % 4096];
            free(m);
            OSAtomicIncrement32(&freed);
        }
    }
    printf("method calls %d timers %d freed %d sync %ld\n", total, timers, freed, syncsum);
    [p release];
    return 0;
}
