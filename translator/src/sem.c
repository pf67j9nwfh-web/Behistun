/* sem.c - Mach semaphores: the guest's semaphore names are host semaphores (made by
   semaphore_create on our task, mach.c), so the traps and __semwait_signal (pthread condition
   variables) block and wake host threads directly. */
#include "ppcx.h"
#include <mach/mach.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>

int mach_sem_signal(u32 name) { return semaphore_signal(name); }

/* the semaphore traps: -33 signal, -34 signal_all, -35 signal_thread, -36 wait, -37 wait_signal,
   -38 timedwait(sem, sec, nsec), -39 timedwait_signal(wait, signal, sec, nsec); -1 if not one */
int mach_sem_trap(cpu_t *c, int n) {
    u32 *r = c->gpr;
    mach_timespec_t ts;
    switch (n) {
    case 33: return semaphore_signal(r[3]);
    case 34: return semaphore_signal_all(r[3]);
    case 35: return semaphore_signal_thread(r[3], r[4]);   /* (THREAD_NULL too: one waiter woken, or KERN_NOT_WAITING and
                                                              nothing counted. A plain semaphore_signal counted a wake-up
                                                              for nobody and said it was taken: pthread_cond_signal's
                                                              bookkeeping then skipped a later signal and the waiter slept
                                                              on - Mactracker's launch, in QuickTime's read scheduler) */
    case 36: return semaphore_wait(r[3]);
    case 37: return semaphore_wait_signal(r[3], r[4]);
    case 38: ts.tv_sec = r[4]; ts.tv_nsec = (clock_res_t)r[5]; return semaphore_timedwait(r[3], ts);
    case 39: ts.tv_sec = r[5]; ts.tv_nsec = (clock_res_t)r[6]; return semaphore_timedwait_signal(r[3], r[4], ts);
    }
    return -1;
}

/* __semwait_signal(cond_sem, mutex_sem, timeout, relative, int64 tv_sec, int32 tv_nsec) (10.6):
   0, or an errno (ETIMEDOUT, EINTR, EINVAL) */
int sys_semwait_signal(cpu_t *c) {
    u32 *r = c->gpr, cs = r[3], ms = r[4];
    int timeout = (int)r[5], relative = (int)r[6];
    s64 sec = (s64)((u64)r[7] << 32 | r[8]); s32 nsec = (s32)r[9];
    kern_return_t kr;
    if (timeout) {
        mach_timespec_t ts;
        if (!relative) {                           /* an absolute deadline: the time left */
            struct timeval now; s64 left;
            gettimeofday(&now, 0);
            left = (sec - now.tv_sec) * 1000000000ll + nsec - (s64)now.tv_usec * 1000;
            if (left < 0) left = 0;
            sec = left / 1000000000ll; nsec = (s32)(left % 1000000000ll);
        }
        ts.tv_sec = (unsigned)sec; ts.tv_nsec = nsec;
        kr = ms ? semaphore_timedwait_signal(cs, ms, ts) : semaphore_timedwait(cs, ts);
    } else kr = ms ? semaphore_wait_signal(cs, ms) : semaphore_wait(cs);
    if (kr == KERN_SUCCESS) return 0;
    if (kr == KERN_OPERATION_TIMED_OUT) return ETIMEDOUT;
    if (kr == KERN_ABORTED) return EINTR;
    return EINVAL;
}

/* A statically initialised pthread_rwlock_t (PTHREAD_RWLOCK_INITIALIZER): 10.6 libc's rdlock / wrlock / tryrdlock /
   trywrlock see the init signature and call pthread_rwlock_init with no lock held. Two threads arriving together both
   initialise it, the second wiping the internal mutex the first already holds, and a waiter on that mutex then sleeps
   for good. On a G4 the window is a few instructions; here with real cores side by side it hung 1 run in 3 of a
   threads probe. At each of those entries the lock is initialised first, once, under our own lock, to the image
   pthread_rwlock_init writes (address-independent: the same with either variant). PPCX_NO_RWLOCKINIT: off. */
#include <pthread.h>
/* 10.4 and 10.6 lay the lock out differently (the other's layout hangs or crashes a contended lock). Word, value, ... with
   the rest zero; the signature is written last. */
static const u32 rw_106[] = { 1, 0x4d555458, 3, 0x08800000, 13, 0x434f4e44, 15, 2, 20, 0x434f4e44, 22, 2, 31, 2, 0 };
static const u32 rw_104[] = { 1, 0x4d555458, 13, 0x434f4e44, 20, 0x434f4e44, 0 };
void sem_fix_rwlock(cpu_t *c) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER; static int off = -1;
    u32 p = c->gpr[3]; int i;
    if (off < 0) off = getenv("PPCX_NO_RWLOCKINIT") != 0;
    if (off || !p || (p & 3) || !mem_mapped(p, 128) || ld32(p) != 0x2da8b3b4) return;
    pthread_mutex_lock(&m);
    if (ld32(p) == 0x2da8b3b4) {
        const u32 *w = guest_tiger() ? rw_104 : rw_106;
        for (i = 1; i < 32; i++) st32(p + 4 * i, 0);
        for (; *w; w += 2) st32(p + 4 * w[0], w[1]);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        st32(p, 0x52574c4b);
        TR(1, "[rwlock] %#x initialised\n", p);
    }
    pthread_mutex_unlock(&m);
}
