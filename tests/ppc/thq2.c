/* thq2: threads and processes, the parts not covered elsewhere: OSAtomic compare-and-swap counters and queues
   from 4 threads, OSSpinLock, pthread_setschedparam / getschedparam, vfork + exec, wait4 with rusage,
   getrusage of self and children, madvise / mincore / minherit on anonymous memory (a child after fork sees
   VM_INHERIT_NONE pages as gone), ptrace(PT_DENY_ATTACH) is accepted. Facts only. */
#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sched.h>
#include <libkern/OSAtomic.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <mach/mach.h>

static volatile int32_t g_cas;
static OSSpinLock g_lock = OS_SPINLOCK_INIT;
static long g_plain;
static OSQueueHead g_q = OS_ATOMIC_QUEUE_INIT;

struct node {
    struct node *next;
    int v;
};

static void *worker(void *a) {
    int i;
    for (i = 0; i < 20000; i++) {
        int32_t o;
        do { o = g_cas; } while (!OSAtomicCompareAndSwap32Barrier(o, o + 1, &g_cas));
        OSSpinLockLock(&g_lock);
        g_plain++;
        OSSpinLockUnlock(&g_lock);
    }
    for (i = 0; i < 100; i++) {
        struct node *n = malloc(sizeof *n);
        n->v = 1;
        OSAtomicEnqueue(&g_q, n, offsetof(struct node, next));
    }
    return 0;
}

int main(void) {
    pthread_t t[4];
    int i;
    for (i = 0; i < 4; i++) pthread_create(&t[i], 0, worker, 0);
    for (i = 0; i < 4; i++) pthread_join(t[i], 0);
    int qn = 0;
    struct node *n;
    while ((n = OSAtomicDequeue(&g_q, offsetof(struct node, next)))) {
        qn += n->v;
        free(n);
    }
    printf("CAS counter %d spinlock counter %ld queue %d\n", (int)g_cas, g_plain, qn);
    int32_t v32 = 5;
    OSAtomicAdd32(10, &v32);
    uint32_t bits = 0x0f;
    uint32_t old = OSAtomicOr32Orig(0xf0, &bits);
    int32_t tb = 0;
    printf("add32 %d or32 orig %x now %x testset %d again %d\n", (int)v32, (unsigned)old, (unsigned)bits,
        OSAtomicTestAndSet(0, &tb), OSAtomicTestAndSet(0, &tb));

    struct sched_param sp;
    int pol = 0;
    pthread_getschedparam(pthread_self(), &pol, &sp);
    int pr = sp.sched_priority;
    sp.sched_priority = pr - 2 > 0 ? pr - 2 : pr;
    int r = pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    struct sched_param sp2;
    pthread_getschedparam(pthread_self(), &pol, &sp2);
    printf("sched policy other %d setschedparam %d priority lowered %d\n", pol == SCHED_OTHER, r,
        sp2.sched_priority == sp.sched_priority);
    printf("priority range %d..%d\n", sched_get_priority_min(SCHED_OTHER), sched_get_priority_max(SCHED_OTHER));

    pid_t p = vfork();
    if (p == 0) {
        execl("/bin/sh", "sh", "-c", "exit 7", (char *)0);
        _exit(99);
    }
    int st;
    struct rusage ru;
    memset(&ru, 0, sizeof ru);
    pid_t w = wait4(p, &st, 0, &ru);
    printf("vfork+exec wait4 same %d exit %d rusage sane %d\n", w == p, WEXITSTATUS(st), ru.ru_utime.tv_sec < 10);
    p = fork();
    if (p == 0) {
        volatile double x = 0;
        int k;
        for (k = 0; k < 3000000; k++) x += k * 0.5;
        _exit(0);
    }
    waitpid(p, &st, 0);
    struct rusage self, kids;
    getrusage(RUSAGE_SELF, &self);
    getrusage(RUSAGE_CHILDREN, &kids);
    printf("getrusage self user some %d children user or sys some %d maxrss some %d\n",
        self.ru_utime.tv_sec > 0 || self.ru_utime.tv_usec > 0,
        kids.ru_utime.tv_usec > 0 || kids.ru_utime.tv_sec > 0 || kids.ru_stime.tv_usec > 0, self.ru_maxrss > 0);

    size_t pg = (size_t)getpagesize(), len = pg * 8;
    char *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    memset(m, 1, pg * 2);
    printf("madvise willneed %d dontneed %d\n", madvise(m, len, MADV_WILLNEED),
        madvise(m + pg * 4, pg * 4, MADV_DONTNEED));
    char vec[8];
    memset(vec, 0, sizeof vec);
    r = mincore(m, len, vec);
    printf("mincore %d first resident %d last resident %d\n", r, vec[0] & 1, vec[7] & 1);
    char *shared = mmap(0, pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    shared[0] = 0;
    printf("minherit none %d\n", minherit(m, pg, VM_INHERIT_NONE));
    p = fork();
    if (p == 0) {
        shared[0] = m[pg] == 1 ? 1 : 2;
        _exit(0);
    }
    waitpid(p, &st, 0);
    printf("child sees inherited page %d shared write seen %d\n", shared[0] == 1, shared[0] != 0);
    munmap(m, len);
    munmap(shared, pg);
    printf("ptrace deny attach %d\n", ptrace(PT_DENY_ATTACH, 0, 0, 0));
    return 0;
}
