/* mpsemq: Multiprocessing Services tasks and semaphores as Photoshop CS2's filters use them (Radial Blur):
   worker tasks wait on their own start semaphore, run the job the main thread left in their block, and signal a
   done semaphore; the main thread hands out jobs, signals the starts and waits for every done. Any wait that
   returns without its signal shows as a job run twice or with the wrong number. Prints a summary that should be
   the same everywhere. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

#define ROUNDS 20000

typedef struct {
    MPSemaphoreID start, done;
    volatile long job, seen, bad, runs;
    volatile int quit;
} blk;

static OSStatus task(void *p) {
    blk *b = p;
    for (;;) {
        OSStatus e = MPWaitOnSemaphore(b->start, kDurationForever);
        if (e) {
            b->bad++;
            continue;
        }
        if (b->quit) break;
        if (b->job != b->seen + 1) b->bad++;
        b->seen = b->job;
        b->runs++;
        MPSignalSemaphore(b->done);
    }
    return 0;
}

int main(void) {
    int n = 4, i, r;
    blk b[4];
    MPTaskID t[4];
    long bad = 0, runs = 0;
    OSStatus e;
    MPSemaphoreID one;
    if (!MPLibraryIsLoaded()) {
        printf("no MP library\n");
        return 1;
    }
    for (i = 0; i < n; i++) {
        b[i].job = b[i].seen = b[i].bad = b[i].runs = 0;
        b[i].quit = 0;
        MPCreateSemaphore(1, 0, &b[i].start);
        MPCreateSemaphore(1, 0, &b[i].done);
        e = MPCreateTask(task, &b[i], 65536, 0, 0, 0, 0, &t[i]);
        if (e) {
            printf("MPCreateTask %d\n", (int)e);
            return 1;
        }
    }
    for (r = 1; r <= ROUNDS; r++) {
        for (i = 0; i < n; i++) {
            b[i].job = r;
            MPSignalSemaphore(b[i].start);
        }
        for (i = 0; i < n; i++)
            if ((e = MPWaitOnSemaphore(b[i].done, kDurationForever))) {
                printf("wait done %d\n", (int)e);
                bad++;
            }
        for (i = 0; i < n; i++)
            if (b[i].seen != r) bad++;
    }
    for (i = 0; i < n; i++) {
        b[i].quit = 1;
        MPSignalSemaphore(b[i].start);
    }
    for (i = 0; i < n; i++) {
        bad += b[i].bad;
        runs += b[i].runs;
    }
    /* a binary semaphore signalled twice: the second signal is refused (kMPInsufficientResourcesErr), and a wait
       with a timeout on an empty one times out */
    MPCreateSemaphore(1, 0, &one);
    e = MPSignalSemaphore(one);
    printf("signal 1: %d\n", (int)e);
    e = MPSignalSemaphore(one);
    printf("signal 2 (max 1): %d\n", (int)e);
    e = MPWaitOnSemaphore(one, kDurationImmediate);
    printf("wait 1: %d\n", (int)e);
    e = MPWaitOnSemaphore(one, kDurationImmediate);
    printf("wait 2 (empty, immediate): %d\n", (int)e);
    e = MPWaitOnSemaphore(one, 20 * kDurationMillisecond);
    printf("wait 3 (empty, 20 ms): %d\n", (int)e);
    printf("%d tasks, %d rounds: %ld runs, %ld wrong\n", n, ROUNDS, runs, bad);
    return bad != 0;
}
