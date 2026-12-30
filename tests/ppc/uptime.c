/* uptime.c: the millisecond clock games use, AbsoluteToDuration(UpTime()): it runs (a positive count below
   kDurationForever) and two readings 200 ms apart differ by about 200. Under ppcx with PPCX_UPTIMEFIX=1 the
   readings are rebased to about one hour (guest.c, the uptime fix); the output is the same either way.
   gcc-4.2 -arch ppc -o uptime uptime.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>n#include <stdlib.h>
#include <unistd.h>

int main(void) {
    Duration a, b;
    a = AbsoluteToDuration(UpTime());
    usleep(200000);
    b = AbsoluteToDuration(UpTime());
    printf("clock runs: %s\n", a > 0 && a < kDurationForever && b > a ? "yes" : "no");
    printf("200 ms apart: %s\n", b - a >= 150 && b - a <= 400 ? "yes" : "no");
    if (getenv("UPTIME_SHOW")) fprintf(stderr, "reading %ld ms\n", (long)a);
    return 0;
}
