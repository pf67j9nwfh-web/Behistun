/* tmq: the Time Manager (InsXTime, PrimeTime, RmvTime) - a task re-primed every 10 ms (positive: ms) and one
   every 2000 us (negative: microseconds) for one second each; how many times each fired (about 100 and 500). */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <unistd.h>

typedef struct {
    TMTask t;
    volatile int n;
    long d;
} my_t;

static void fire(TMTaskPtr tp) {
    my_t *m = (my_t *)tp;
    m->n++;
    PrimeTime((QElemPtr)tp, m->d);
}

static int run(long d) {
    my_t m;
    memset(&m, 0, sizeof m);
    m.d = d;
    m.t.tmAddr = NewTimerUPP((TimerProcPtr)fire);
    InsXTime((QElemPtr)&m.t);
    PrimeTime((QElemPtr)&m.t, d);
    usleep(1000000);
    RmvTime((QElemPtr)&m.t);
    return m.n;
}

int main(void) {
    int a = run(10), b = run(-2000);
    printf("10 ms task: %s (%d)\n", a >= 70 && a <= 140 ? "about 100" : "off", a);
    printf("2000 us task: %s (%d)\n", b >= 300 && b <= 650 ? "about 500" : "off", b);
    return 0;
}
