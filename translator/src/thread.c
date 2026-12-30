/* thread.c - guest threads: each PowerPC thread is a host pthread running its own cpu_t over the
   shared guest memory. bsdthread_create / bsdthread_terminate as xnu (bsd/kern/pthread_synch.c)
   does them for a 32-bit PowerPC process: the new thread starts at the threadstart routine libSystem
   registered (bsdthread_register), with r3 = pthread, r4 = thread port, r5 = function, r6 = argument,
   r7 = stack size, r8 = flags, and r1 below the red zone at the top of its stack. */
#include "ppcx.h"
#include <stdlib.h>
#include <errno.h>

#define PTHREAD_START_CUSTOM 0x01000000u
#define GUARD 4096u
#define C_ARGSAVE_LEN 64u /* osfmk/ppc: the caller's argument save area */
#define C_RED_ZONE (WSZ == 8 ? 320u : 224u)

static u32 g_threadstart, g_wqthread;
static ga_t g_pthsize;
static int g_nthreads = 1;

void thr_register(u32 threadstart, u32 wqthread, ga_t pthsize) {
    g_threadstart = threadstart;
    g_wqthread = wqthread;
    g_pthsize = pthsize;
    TR(1, "[thr] threadstart %08x wqthread %08x pthsize %llu\n", threadstart, wqthread, (u64)pthsize);
}

static void *host_thread(void *arg) {
    cpu_t *c = arg;
    c->thread_port = c->gpr[4] = mach_thread_port(); /* (the new thread's own port, as the kernel passes it) */
    mach_note_cpu(c);
    cpu_run(c);
    /* (a thread that returns without bsdthread_terminate: leave quietly) */
    {
        void mach_forget_cpu(cpu_t *);
        mach_forget_cpu(c);
    }
    guest_thread_end();
    free(c);
    return 0;
}

/* returns the new thread's pthread address, or 0 with errno */
ga_t thr_create(cpu_t *parent, ga_t func, reg_t farg, ga_t stack, ga_t upthread, ga_t flags) {
    cpu_t *c;
    pthread_t t;
    pthread_attr_t at;
    ga_t th_stack, th_pthread, ssize;
    if (!g_threadstart) {
        errno = EINVAL;
        return 0;
    }
    if (!(flags & PTHREAD_START_CUSTOM)) { /* the stack size: allocate guard + stack + pthread */
        ga_t total = GUARD + stack + g_pthsize;
        u32 base = (u32)mem_alloc(0xb0000000u, total, MEM_LOW);
        if (!base) {
            errno = ENOMEM;
            return 0;
        }
        th_stack = th_pthread = base + GUARD + stack;
        ssize = stack;
    } else {
        th_stack = stack;
        th_pthread = upthread;
        ssize = stack;
    }
    c = calloc(1, sizeof *c);
    if (!c) {
        errno = ENOMEM;
        return 0;
    }
    c->pc = g_threadstart;
#ifdef PPCX64
    c->gpr[13] = th_pthread; /* (pthread_self) */
#endif
    c->gpr[1] = th_stack - C_ARGSAVE_LEN - C_RED_ZONE;
    c->gpr[3] = th_pthread;
    c->gpr[5] = canon(func);
    c->gpr[6] = farg;
    c->gpr[7] = ssize;
    c->gpr[8] = flags;
    c->cthread = th_pthread;
    c->vscr = parent->vscr & ~1u;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1u << 20);
    __atomic_add_fetch(&g_nthreads, 1, __ATOMIC_SEQ_CST);
    if (pthread_create(&t, &at, host_thread, c)) {
        free(c);
        errno = EAGAIN;
        return 0;
    }
    pthread_attr_destroy(&at);
    TR(1, "[thr] new thread %x: func %08llx arg %08x pthread %08llx\n", c->thread_port, (u64)func, (u32)farg,
        (u64)th_pthread);
    return th_pthread;
}

/* bsdthread_terminate(stackaddr, freesize, thread port, semaphore to signal) */
void thr_terminate(cpu_t *c, ga_t stackaddr, ga_t freesize, u32 port, u32 sem) {
    (void)port;
    TR(1, "[thr] thread %x ends\n", c->thread_port);
    if (freesize) mem_free(stackaddr, freesize);
    if (sem) mach_sem_signal(sem);
    __atomic_sub_fetch(&g_nthreads, 1, __ATOMIC_SEQ_CST);
    {
        void mach_forget_cpu(cpu_t *), gexc_thread_gone(u32);
        gexc_thread_gone(c->thread_port);
        bb_gone(c);
        mach_forget_cpu(c);
    }
    guest_thread_end();
    free(c);
    pthread_exit(0);
}

/* ---- work queues (10.6 workq_open / workq_kernreturn), done here with a pool of guest threads:
   an item queued by libSystem's pthread_workqueue runs on a worker that starts at the registered
   wqthread routine (r3 pthread, r4 thread port, r5 stack base, r6 item, r7 reused, r8 0); when the
   item is done the worker's WQOPS_THREAD_RETURN takes the next item, restarting at wqthread. */
#define WQOPS_QUEUE_ADD 1
#define WQOPS_QUEUE_REMOVE 2
#define WQOPS_THREAD_RETURN 4
#define WQOPS_THREAD_SETCONC 8
#define WQ_STACK (512u * 1024)
#define WQ_MAX 64
static pthread_mutex_t g_wq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wq_cv = PTHREAD_COND_INITIALIZER;
static reg_t g_wq_items[1024];
static int g_wq_n, g_wq_idle, g_wq_threads;

void thr_fork(int ph) { /* (the child has only the forking thread: no workers, no queue) */
    if (ph == 0) {
        pthread_mutex_lock(&g_wq_mu);
        return;
    }
    if (ph == 1) {
        pthread_mutex_unlock(&g_wq_mu);
        return;
    }
    pthread_mutex_init(&g_wq_mu, 0);
    pthread_cond_init(&g_wq_cv, 0);
    g_wq_n = g_wq_idle = g_wq_threads = 0;
    g_nthreads = 1;
}

typedef struct {
    u32 base, pthread, port;
} wqw_t;

static void wq_start(cpu_t *c, wqw_t *w, reg_t item, int reuse) {
    memset(c->gpr, 0, sizeof c->gpr);
    c->pc = g_wqthread;
#ifdef PPCX64
    c->gpr[13] = w->pthread;
#endif
    c->gpr[1] = w->pthread - C_ARGSAVE_LEN - C_RED_ZONE;
    c->gpr[3] = w->pthread;
    c->gpr[4] = w->port;
    c->gpr[5] = w->base + GUARD;
    c->gpr[6] = item;
    c->gpr[7] = (u32)reuse;
    c->gpr[8] = 0;
    c->cthread = w->pthread;
    c->thread_port = w->port;
    mach_note_cpu(c);
}

static reg_t wq_take(void) { /* the next item; waits (under g_wq_mu) */
    reg_t it;
    while (!g_wq_n) {
        g_wq_idle++;
        pthread_cond_wait(&g_wq_cv, &g_wq_mu);
        g_wq_idle--;
    }
    it = g_wq_items[0];
    memmove(g_wq_items, g_wq_items + 1, sizeof g_wq_items[0] * (size_t)--g_wq_n);
    return it;
}

static __thread wqw_t *t_wq;

static void *wq_thread(void *arg) {
    cpu_t *c = arg;
    wqw_t w;
    reg_t item;
    w.base = (u32)mem_alloc(0xb0000000u, GUARD + WQ_STACK + g_pthsize, MEM_LOW);
    /* no room for a stack: its item waits for another worker */
    if (!w.base) {
        pthread_mutex_lock(&g_wq_mu);
        g_wq_threads--;
        pthread_mutex_unlock(&g_wq_mu);
        free(c);
        return 0;
    }
    w.pthread = w.base + GUARD + WQ_STACK;
    w.port = mach_thread_port();
    t_wq = &w;
    pthread_mutex_lock(&g_wq_mu);
    item = wq_take();
    pthread_mutex_unlock(&g_wq_mu);
    wq_start(c, &w, item, 0);
    cpu_run(c);
    return 0;
}

/* workq_open and workq_ops (op: WQOPS_...): work items of the guest's libdispatch, run by threads here. */
int thr_workq(cpu_t *c, u32 op, reg_t item, u32 affinity, u32 prio) {
    (void)affinity;
    (void)prio;
    switch (op) {
    case WQOPS_QUEUE_ADD: {
        pthread_t t;
        pthread_attr_t at;
        int spawn;
        pthread_mutex_lock(&g_wq_mu);
        if (g_wq_n >= (int)(sizeof g_wq_items / sizeof g_wq_items[0])) {
            pthread_mutex_unlock(&g_wq_mu);
            return EAGAIN;
        }
        g_wq_items[g_wq_n++] = item;
        /* a new worker whenever the items waiting outnumber the idle workers. It was "none idle": an idle worker
           counts as idle until it has woken and taken its item, so two items queued back to back with one idle
           worker got that one worker only, and the second waited for it. When the first waits for the second -
           CFMachPort's deallocation (on a global queue) waits for its dispatch source's cancel handler (on CF's
           port queue) - nothing ever ran again: coreservicesd and AppleSpell, with one worker kept by
           libdispatch's manager, stopped answering after hours (tests/ppc/wqdep: 2 runs in 20 stuck at once).
           10.6's kernel started a thread for that. PPCX_WQ_OLDSPAWN=1: as before. */
        spawn = (getenv("PPCX_WQ_OLDSPAWN") ? !g_wq_idle : g_wq_n > g_wq_idle) && g_wq_threads < WQ_MAX;
        if (spawn) g_wq_threads++;
        pthread_cond_signal(&g_wq_cv);
        pthread_mutex_unlock(&g_wq_mu);
        TR(1, "[wq] add %08x%s\n", (u32)item, spawn ? " (new worker)" : "");
        if (spawn) {
            cpu_t *n = calloc(1, sizeof *n);
            int err = !n;
            if (n) {
                n->vscr = c->vscr & ~1u;
                pthread_attr_init(&at);
                pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
                pthread_attr_setstacksize(&at, 1u << 20);
                err = pthread_create(&t, &at, wq_thread, n);
                pthread_attr_destroy(&at);
            }
            /* (the next item tries again) */
            if (err) {
                free(n);
                pthread_mutex_lock(&g_wq_mu);
                g_wq_threads--;
                pthread_mutex_unlock(&g_wq_mu);
            }
        }
        return 0;
    }
    case WQOPS_QUEUE_REMOVE: {
        int k, r = ENOENT;
        pthread_mutex_lock(&g_wq_mu);
        for (k = 0; k < g_wq_n; k++)
            if (g_wq_items[k] == item) {
                memmove(g_wq_items + k, g_wq_items + k + 1, sizeof g_wq_items[0] * (size_t)(g_wq_n - k - 1));
                g_wq_n--;
                r = 0;
                break;
            }
        pthread_mutex_unlock(&g_wq_mu);
        return r;
    }
    case WQOPS_THREAD_RETURN:
        if (!t_wq) return EINVAL;
        pthread_mutex_lock(&g_wq_mu);
        item = wq_take();
        pthread_mutex_unlock(&g_wq_mu);
        wq_start(c, t_wq, item, 1);
        return -1; /* (the registers are set: no return value) */
    case WQOPS_THREAD_SETCONC: return 0;
    }
    return EINVAL;
}

/* ---- Mach thread_create (task MIG 3411) for pthread_create_suspended_np: Java 5's VM makes its threads that
   way ("Cannot create VM thread": the call was not answered). The thread waits on a host thread of its own
   until thread_resume; thread_set_state (PPC_THREAD_STATE) sets where it starts. ---- */
typedef struct {
    cpu_t *c;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int go, ready;
    u32 port;
} susp_t;

#define NSUSP 64
static susp_t *g_susp[NSUSP];
static pthread_mutex_t g_susp_mu = PTHREAD_MUTEX_INITIALIZER;

static void *susp_thread(void *arg) {
    susp_t *s = arg;
    cpu_t *c = s->c;
    pthread_mutex_lock(&s->mu);
    c->thread_port = s->port = mach_thread_port();
    mach_note_cpu(c);
    s->ready = 1;
    pthread_cond_broadcast(&s->cv);
    while (!s->go) pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
    TR(1, "[thr] suspended thread %x starts at %08x\n", c->thread_port, c->pc);
    cpu_run(c);
    {
        void mach_forget_cpu(cpu_t *);
        mach_forget_cpu(c);
    }
    guest_thread_end();
    free(c);
    return 0;
}

u32 thr_create_suspended(cpu_t *parent) { /* the new thread's port, or 0 */
    susp_t *s = calloc(1, sizeof *s);
    pthread_t t;
    pthread_attr_t at;
    int k;
    if (!s || !(s->c = calloc(1, sizeof *s->c))) {
        free(s);
        return 0;
    }
    s->c->vscr = parent->vscr & ~1u;
    pthread_mutex_init(&s->mu, 0);
    pthread_cond_init(&s->cv, 0);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1u << 20);
    if (pthread_create(&t, &at, susp_thread, s)) {
        free(s->c);
        free(s);
        return 0;
    }
    pthread_attr_destroy(&at);
    pthread_mutex_lock(&s->mu);
    while (!s->ready) pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
    pthread_mutex_lock(&g_susp_mu);
    for (k = 0; k < NSUSP && g_susp[k]; k++);
    if (k < NSUSP) g_susp[k] = s;
    pthread_mutex_unlock(&g_susp_mu);
    __atomic_add_fetch(&g_nthreads, 1, __ATOMIC_SEQ_CST);
    TR(1, "[thr] thread_create -> suspended thread %x\n", s->port);
    return s->port;
}

cpu_t *thr_suspended_cpu(u32 port) { /* a created thread not yet resumed */
    int k;
    cpu_t *r = 0;
    pthread_mutex_lock(&g_susp_mu);
    for (k = 0; k < NSUSP; k++)
        if (g_susp[k] && g_susp[k]->port == port) {
            r = g_susp[k]->c;
            break;
        }
    pthread_mutex_unlock(&g_susp_mu);
    return r;
}

int thr_resume_suspended(u32 port) { /* 1 when port was one of ours, now started */
    int k;
    susp_t *s = 0;
    pthread_mutex_lock(&g_susp_mu);
    for (k = 0; k < NSUSP; k++)
        if (g_susp[k] && g_susp[k]->port == port) {
            s = g_susp[k];
            g_susp[k] = 0;
            break;
        }
    pthread_mutex_unlock(&g_susp_mu);
    if (!s) return 0;
    pthread_mutex_lock(&s->mu);
    s->go = 1;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    return 1;
}
