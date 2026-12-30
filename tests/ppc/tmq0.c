/* tmq0: Time Manager tasks primed with 0 (as soon as possible), as GarageBand's sequencer does
   (MTScheduleImmediate: tmWakeUp = 0, PrimeTime(task, 0)): fired at all, how soon, and again after a wait. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/time.h>

typedef struct {
    TMTask t;
    volatile int n;
} my_t;

static void fire(TMTaskPtr tp) {
    ((my_t *)tp)->n++;
}

static double now(void) {
    struct timeval v;
    gettimeofday(&v, 0);
    return v.tv_sec + v.tv_usec / 1e6;
}

int main(void) {
    my_t m;
    int i, ok = 0;
    double t0, worst = 0;
    memset(&m, 0, sizeof m);
    m.t.tmAddr = NewTimerUPP((TimerProcPtr)fire);
    InsXTime((QElemPtr)&m.t);
    for (i = 0; i < 20; i++) {
        int before = m.n;
        m.t.tmWakeUp = 0;
        t0 = now();
        PrimeTime((QElemPtr)&m.t, 0);
        while (m.n == before && now() - t0 < 0.5) usleep(200);
        if (m.n != before) {
            ok++;
            if (now() - t0 > worst) worst = now() - t0;
        }
        usleep(i % 2 ? 30000 : 1000);
    }
    RmvTime((QElemPtr)&m.t);
    printf("immediate tasks fired %d of 20, worst wait %s\n", ok, worst < 0.05 ? "under 50 ms" : "50 ms or more");
    {
        TMTask t2;
        my_t *mm = (my_t *)&t2;
        memset(&t2, 0, sizeof t2);
        (void)mm;
        memset(&m, 0, sizeof m);
        m.t.tmAddr = NewTimerUPP((TimerProcPtr)fire);
        InsTime((QElemPtr)&m.t);
        PrimeTime((QElemPtr)&m.t, 0);
        t0 = now();
        while (!m.n && now() - t0 < 0.5) usleep(200);
        printf("InsTime task primed 0: fired %d\n", m.n);
        RmvTime((QElemPtr)&m.t);
    }
    return 0;
}
