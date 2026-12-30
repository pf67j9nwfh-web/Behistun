/* cftimertest.c: are waits on time on? mach_wait_until 100 ms, then a CFRunLoop timer every
   100 ms in a plain CoreFoundation run loop (no AppKit, no window server), lateness of each.
   gcc -arch ppc -o cftimertest cftimertest.c -framework CoreFoundation */
#include <stdio.h>
#include <sys/time.h>
#include <mach/mach_time.h>
#include <CoreFoundation/CoreFoundation.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static double due;
static int n;

static void fire(CFRunLoopTimerRef t, void *info) {
    double late = now() - due;
    due += 0.1;
    printf("CFRunLoop timer %d: %.1f ms late\n", n, late * 1000);
    if (++n >= 8) CFRunLoopStop(CFRunLoopGetCurrent());
}

int main(void) {
    mach_timebase_info_data_t tb;
    int i;
    mach_timebase_info(&tb);
    for (i = 0; i < 3; i++) {
        double t0 = now();
        uint64_t d = mach_absolute_time() + (uint64_t)(100e6 * tb.denom / tb.numer);
        mach_wait_until(d);
        printf("mach_wait_until 100 ms: %.1f ms\n", (now() - t0) * 1000);
    }
    due = now() + 0.1;
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.1, 0.1, 0, 0, fire, NULL);
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
    CFRunLoopRun();
    return 0;
}
