/* mpkillq: MPTerminateTask of a task waiting on a semaphore, as Photoshop CS2's filter plug-ins end their
   worker tasks (PIThreadsEndThreads: MPTerminateTask, then MPDeleteSemaphore, then the block freed). The task
   must not come back into its own code after it was terminated (Radial Blur then called a freed block's
   function pointer and Photoshop crashed). Prints what the waiting tasks did. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <unistd.h>

static volatile int after_wait[4], wait_err[4];
static MPSemaphoreID sem[4];

static OSStatus task(void *p) {
    int i = (int)(long)p;
    OSStatus e = MPWaitOnSemaphore(sem[i], kDurationForever);
    /* (must not happen: the task was terminated) */
    after_wait[i]++;
    wait_err[i] = (int)e;
    return 0;
}

int main(void) {
    MPTaskID t[4];
    MPQueueID q;
    int i, back = 0;
    OSStatus e;
    MPCreateQueue(&q);
    for (i = 0; i < 4; i++) {
        MPCreateSemaphore(1, 0, &sem[i]);
        MPCreateTask(task, (void *)(long)i, 65536, q, 0, 0, 0, &t[i]);
    }
    usleep(200000); /* (all four waiting) */
    for (i = 0; i < 4; i++) {
        e = MPTerminateTask(t[i], 0);
        if (e) printf("MPTerminateTask %d: %d\n", i, (int)e);
    }
    for (i = 0; i < 4; i++) {
        e = MPDeleteSemaphore(sem[i]);
        if (e) printf("MPDeleteSemaphore %d: %d\n", i, (int)e);
    }
    for (i = 0; i < 4; i++) { /* the termination notices */
        void *p1 = 0, *p2 = 0, *p3 = 0;
        e = MPWaitOnQueue(q, &p1, &p2, &p3, 2000 * kDurationMillisecond);
        if (e) {
            printf("queue %d: %d\n", i, (int)e);
            break;
        }
    }
    usleep(300000);
    for (i = 0; i < 4; i++) back += after_wait[i];
    printf("4 tasks terminated while waiting: %d came back into their own code\n", back);
    return back != 0;
}
