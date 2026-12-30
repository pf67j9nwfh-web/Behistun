/* rlq: how often an idle run loop wakes - a 0.5 s repeating timer and a 10 ms one for 3 s each, a timer set in
   the past, and a pass count from an observer (each pass of the loop should be due to a timer firing).
   gcc -arch ppc -O1 -o rlq rlq.c -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
static int fires, passes;

static void tick(CFRunLoopTimerRef t, void *i) {
    (void)t;
    (void)i;
    fires++;
}

static void obs(CFRunLoopObserverRef o, CFRunLoopActivity a, void *i) {
    (void)o;
    (void)a;
    (void)i;
    passes++;
}

static void run(double interval, double secs, const char *what) {
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + interval, interval, 0, 0, tick, NULL);
    fires = passes = 0;
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, false);
    CFRunLoopTimerInvalidate(t);
    CFRelease(t);
    printf("%s: fires %s, passes per fire %s\n", what,
        fires >= (int)(secs / interval) * 98 / 100 - 1 && fires <= (int)(secs / interval) + 1 ? "as expected" : "OFF",
        passes <= fires + 3       ? "1"
        : passes <= 2 * fires + 3 ? "up to 2"
                                  : "MANY");
    fprintf(stderr, "(%s: %d fires, %d passes)\n", what, fires, passes);
}

int main(void) {
    CFRunLoopObserverRef o = CFRunLoopObserverCreate(NULL, kCFRunLoopBeforeWaiting, true, 0, obs, NULL);
    CFRunLoopAddObserver(CFRunLoopGetCurrent(), o, kCFRunLoopDefaultMode);
    run(0.5, 3.0, "0.5 s timer");
    run(0.010, 3.0, "10 ms timer");
    {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() - 5, 0, 0, 0, tick, NULL);
        fires = passes = 0;
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
        printf("past one-shot timer: fired %d, passes %s\n", fires, passes <= 3 ? "few" : "MANY");
        fprintf(stderr, "(past: %d passes)\n", passes);
        CFRelease(t);
    }
    passes = 0;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.0, false);
    printf("no timer, 2 s: passes %s\n", passes <= 2 ? "few" : "MANY");
    fprintf(stderr, "(none: %d passes)\n", passes);
    return 0;
}
