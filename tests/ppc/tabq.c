/* tabq: thread_abort_safely on a thread blocked in semaphore_wait and on one blocked in a mach_msg receive (with
   MACH_RCV_INTERRUPT): what each wait returns, and thread_abort_safely's own result. Facts only. */
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
static semaphore_t sem;
static mach_port_t rport;
static volatile int r1 = -1, r2 = -1;
static mach_port_t t1, t2;

static void *w1(void *a) {
    t1 = mach_thread_self();
    r1 = semaphore_wait(sem);
    return a;
}

static void *w2(void *a) {
    struct {
        mach_msg_header_t h;
        char b[64];
    } m;

    t2 = mach_thread_self();
    r2 = mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_INTERRUPT, 0, sizeof m, rport, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    return a;
}

int main(void) {
    pthread_t a, b;
    kern_return_t k1, k2;
    int i;
    semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0);
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rport);
    pthread_create(&a, NULL, w1, NULL);
    pthread_create(&b, NULL, w2, NULL);
    usleep(1500000);
    k1 = thread_abort_safely(t1);
    k2 = thread_abort_safely(t2);
    for (i = 0; i < 20 && (r1 == -1 || r2 == -1); i++) usleep(100000);
    printf("abort_safely: %s, %s\n", k1 ? "refused" : "ok", k2 ? "refused" : "ok");
    printf("semaphore_wait: %s\n", r1 == -1             ? "still waiting"
                                   : r1 == KERN_ABORTED ? "aborted"
                                   : r1 == 0            ? "signalled?"
                                                        : "other");
    printf("mach_msg receive: %s\n", r2 == -1 ? "still waiting" : r2 == MACH_RCV_INTERRUPTED ? "interrupted" : "other");
    if (r1 == -1) semaphore_signal(sem);
    return 0;
}
