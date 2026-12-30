/* clocks.c: the clocks a game paces itself by, read in a tight loop for a second: how many times each changes */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <time.h>
#include <sys/time.h>

int main(void) {
    UInt32 tk0 = TickCount(), tk;
    AbsoluteTime u0 = UpTime(), u;
    CFAbsoluteTime c0 = CFAbsoluteTimeGetCurrent(), cc;
    EventTime e0 = GetCurrentEventTime(), e;
    time_t t0 = time(0), t;
    struct timeval g0, g;
    double start;
    int ntk = 0, nu = 0, nc = 0, ne = 0, nt = 0, ng = 0, loops = 0;
    gettimeofday(&g0, 0);
    start = g0.tv_sec + g0.tv_usec / 1e6;
    for (;;) {
        tk = TickCount();
        u = UpTime();
        cc = CFAbsoluteTimeGetCurrent();
        e = GetCurrentEventTime();
        t = time(0);
        gettimeofday(&g, 0);
        if (tk != tk0) {
            ntk++;
            tk0 = tk;
        }
        if (u.lo != u0.lo || u.hi != u0.hi) {
            nu++;
            u0 = u;
        }
        if (cc != c0) {
            nc++;
            c0 = cc;
        }
        if (e != e0) {
            ne++;
            e0 = e;
        }
        if (t != t0) {
            nt++;
            t0 = t;
        }
        if (g.tv_usec != g0.tv_usec) {
            ng++;
            g0 = g;
        }
        loops++;
        if (g.tv_sec + g.tv_usec / 1e6 - start > 1.0) break;
    }
    printf("TickCount changes in 1 s: %s\n", ntk >= 55 && ntk <= 65 ? "about 60" : "other");
    printf("UpTime changes in 1 s: %s\n", nu > 900 ? "over 900" : "fewer");
    printf("CFAbsoluteTimeGetCurrent changes in 1 s: %s\n", nc > 900 ? "over 900" : "fewer");
    printf("GetCurrentEventTime changes in 1 s: %s\n", ne > 900 ? "over 900" : "fewer");
    fprintf(stderr, "loops %d: TickCount %d UpTime %d CFAbsolute %d EventTime %d time %d gettimeofday %d\n", loops, ntk,
        nu, nc, ne, nt, ng);
    return 0;
}
