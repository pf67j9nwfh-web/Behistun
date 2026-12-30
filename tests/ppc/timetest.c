/* timetest.c: do the guest's clocks agree? mach_absolute_time (with its timebase), UpTime,
   CFAbsoluteTimeGetCurrent, gettimeofday and clock() over a 1 s sleep and a 1 s busy loop.
   gcc -arch ppc -o timetest timetest.c -framework CoreServices -framework CoreFoundation */
#include <stdio.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <mach/mach_time.h>
#include <CoreServices/CoreServices.h>
#include <CoreFoundation/CoreFoundation.h>

static double tv_now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static void measure(const char *what, int busy) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t m0 = mach_absolute_time();
    AbsoluteTime u0 = UpTime();
    CFAbsoluteTime c0 = CFAbsoluteTimeGetCurrent();
    double t0 = tv_now();
    clock_t k0 = clock();
    if (busy) {
        volatile double x = 0;
        while (tv_now() - t0 < 1.0) x += 1;
    } else
        usleep(1000000);
    uint64_t m1 = mach_absolute_time();
    AbsoluteTime u1 = UpTime();
    CFAbsoluteTime c1 = CFAbsoluteTimeGetCurrent();
    double t1 = tv_now();
    clock_t k1 = clock();
    Nanoseconds n = AbsoluteDeltaToNanoseconds(u1, u0);
    printf("%s: timebase %u/%u  mach %.3f s  UpTime %.3f s  CF %.3f s  gettimeofday %.3f s  clock %.2f s\n", what,
        tb.numer, tb.denom, (double)(m1 - m0) * tb.numer / tb.denom / 1e9, (double)UnsignedWideToUInt64(n) / 1e9,
        c1 - c0, t1 - t0, (double)(k1 - k0) / CLOCKS_PER_SEC);
}

int main(void) {
    measure("sleep", 0);
    measure("busy ", 1);
    { /* short sleeps: 100 x usleep(5000) should take ~0.5 s */
        double t0 = tv_now();
        int i;
        for (i = 0; i < 100; i++) usleep(5000);
        printf("100 x usleep(5 ms): %.3f s\n", tv_now() - t0);
        t0 = tv_now();
        for (i = 0; i < 100; i++) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, 0);
        }
        printf("100 x nanosleep(1 ms): %.3f s\n", tv_now() - t0);
    }
    return 0;
}
