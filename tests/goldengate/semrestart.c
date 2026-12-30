// semrestart: does a semaphore_wait_signal interrupted by a signal signal its second semaphore again?
// T blocks in semaphore_wait_signal(A, B); main interrupts T with signals; then counts B's signals.
// Also counts how often T's call returned (KERN_ABORTED etc).
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
static semaphore_t A, B;
static volatile int rets, aborted;

static void h(int s) {
    (void)s;
}

static void *t(void *x) {
    for (;;) {
        kern_return_t kr = semaphore_wait_signal(A, B);
        rets++;
        // as the 10.6 code would: retry (ours signals B again)
        if (kr == KERN_ABORTED) {
            aborted++;
            continue;
        }
        break;
    }
    return x;
}

int main(void) {
    semaphore_create(mach_task_self(), &A, SYNC_POLICY_FIFO, 0);
    semaphore_create(mach_task_self(), &B, SYNC_POLICY_FIFO, 0);
    signal(SIGUSR1, h);
    pthread_t th;
    pthread_create(&th, 0, t, 0);
    usleep(200000);
    for (int i = 0; i < 10; i++) {
        pthread_kill(th, SIGUSR1);
        usleep(50000);
    }
    int nb = 0;
    while (semaphore_timedwait(B, (mach_timespec_t){0, 0}) == KERN_SUCCESS) nb++;
    printf("B signalled %d times; wait_signal returned %d times (%d aborted)\n", nb, rets, aborted);
    semaphore_signal(A);
    pthread_join(th, 0);
    return 0;
}
