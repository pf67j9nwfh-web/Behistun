/* evtimer.c: how often a Carbon event loop timer of 10 ms fires in 2 s of RunCurrentEventLoop (Build-a-lot 3 runs
   its game from one). gcc -arch ppc -o evtimer evtimer.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
static int fires;
static double tl, maxgap;

static double secs(void) {
    return (double)AbsoluteToNanoseconds(UpTime()).lo / 1e9 + (double)AbsoluteToNanoseconds(UpTime()).hi * 4.294967296;
}

static pascal void tick(EventLoopTimerRef t, void *u) {
    double n = secs();
    if (fires && n - tl > maxgap) maxgap = n - tl;
    tl = n;
    fires++;
}

int main(void) {
    EventLoopTimerRef tm;
    double t0;
    InstallEventLoopTimer(GetMainEventLoop(), 0, 0.01, NewEventLoopTimerUPP(tick), 0, &tm);
    /* (the first run of the event loop sets it up: seconds under a translator) */
    RunCurrentEventLoop(0.01);
    fires = 0;
    maxgap = 0;
    t0 = secs();
    while (secs() - t0 < 2.0) RunCurrentEventLoop(0.1);
    printf("10 ms timer: %s in 2 s\n", fires > 120 ? "over 120 fires" : fires > 50 ? "50-120 fires" : "under 50 fires");
    fprintf(stderr, "fires %d, largest gap %.1f ms\n", fires, maxgap * 1000);
    return 0;
}
