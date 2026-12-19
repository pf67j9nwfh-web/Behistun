/* Guest signals, as Snow Leopard's kernel delivered them to a 32-bit PowerPC process.
     - __sigaction records the guest's handler, trampoline (libc's _sigtramp), mask and flags. For an
       asynchronous signal a host handler marks it pending (process-wide); SIG_IGN / SIG_DFL go to the
       host as they are.
     - synchronous signals: a fault in guest memory, a tw/twi trap, an illegal instruction. The host
       fault handler leaves the instruction (siglongjmp to the innermost guest run loop) and the
       signal is delivered at that pc. A fault inside a host call (bridge code) is not the guest's
       to handle and still ends the process.
     - delivery: the kernel's frame on the guest stack (or the alternate stack): mcontext (exception,
       thread, float and vector state), siginfo, ucontext; then the trampoline with r3 = handler,
       r4 = infostyle, r5 = sig, r6 = siginfo, r7 = ucontext. sigreturn restores from the ucontext.
     - the signal mask is per thread; a pending signal is taken by the first thread that has it
       unmasked, between instructions.
   PPCX_SIGTRACE=1 logs deliveries. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <pthread.h>
#include <mach/mach.h>

#define BIT(s) (1u << ((s) - 1))                 /* a sigset_t bit, as Darwin numbers them */
#define UC_TRAD 1
#define UC_FLAVOR_VEC 31
#define MC_SIZE 1032                               /* es 32 + ss 160 + fs 264 + vs 576 */
#define GSA_ONSTACK 0x1
#define GSA_RESTART 0x2
#define GSA_RESETHAND 0x4
#define GSA_NODEFER 0x10
#define GSA_SIGINFO 0x40
typedef struct { u32 handler, tramp, mask, flags; } gsa_t;
static gsa_t g_actions[32];
static volatile u32 g_pending __attribute__((aligned(128)));   /* (a cache line of its own: every JIT block exit reads it) */
static char g_pending_pad[124] __attribute__((unused));                     /* asynchronous signals not yet taken by a thread */
static __thread u32 t_mask;                        /* this thread's guest signal mask */
static __thread u32 t_alt_sp, t_alt_size, t_alt_flags;
static int sig_trace_on(void) { static int t = -1; if (t < 0) t = getenv("PPCX_SIGTRACE") ? 1 : 0; return t; }
volatile u32 *sig_pending_word(void) { return &g_pending; }

static int is_sync(int s) { return s == SIGSEGV || s == SIGBUS || s == SIGILL || s == SIGTRAP || s == SIGFPE || s == SIGEMT; }
/* thread-directed signals (__pthread_kill): pending for the target thread only, as the kernel kept them, not for
   the first thread that comes by (a handler ran on the wrong thread: code that reads its thread's state in the
   handler - a stack walk, a per-thread flag, a GC's stop-the-world - saw the wrong one). Each target's bits are in
   a slot found by its thread port; DIRBIT (no signal 32 on Darwin) in g_pending sends the run loops to sig_check
   while any thread has one. The host signal sent along (to end its sleep or blocking call with EINTR, as the
   kernel's would) is marked in flight so that its host handler does not also make it process-wide.
   PPCX_NO_DIRSIG=1: pending for the process as before. */
#define DIRBIT 0x80000000u
#define NDIR 256
static struct { volatile u32 port, bits, flight; } g_dir[NDIR];
static int dir_slot(u32 port, int make) {
    int i;
    if (!port) return -1;
    for (i = 0; i < NDIR; i++) {
        u32 p = g_dir[i].port;
        if (p == port) return i;
        if (!p) {
            if (!make) return -1;
            if (__sync_bool_compare_and_swap(&g_dir[i].port, 0, port) || g_dir[i].port == port) return i;
        }
    }
    return -1;
}
static u32 dir_bits(u32 port) { int i; if (!(g_pending & DIRBIT)) return 0; i = dir_slot(port, 0); return i < 0 ? 0 : g_dir[i].bits; }
static volatile int g_setst;                       /* threads with a thread_set_state waiting (mach.c) */
static volatile int g_susp;                        /* threads asked to stop for a thread_suspend, not stopped yet (mach.c) */
static void dir_recheck(void) {
    int i;
    __sync_fetch_and_and(&g_pending, ~DIRBIT);
    if (g_setst > 0 || g_susp > 0) { __sync_fetch_and_or(&g_pending, DIRBIT); return; }
    for (i = 0; i < NDIR && g_dir[i].port; i++) if (g_dir[i].bits) { __sync_fetch_and_or(&g_pending, DIRBIT); return; }
}
/* the host signal that came with a directed one (this thread's slot has it in flight): already pending here */
static int dir_flight(int s) {
    int i = dir_slot((u32)pthread_mach_thread_np(pthread_self()), 0);
    return i >= 0 && (__sync_fetch_and_and(&g_dir[i].flight, ~BIT(s)) & BIT(s));
}
static void host_async(int s) { if (s > 0 && s < 32 && !dir_flight(s)) __sync_fetch_and_or(&g_pending, BIT(s)); }
/* __pthread_kill(port, s): 1 when it is now pending for that thread (and the host signal is sent), 0 to make it the
   process's */
int sig_direct(u32 port, int s) {
    int i; pthread_t t;
    if (s <= 0 || s >= 32 || getenv("PPCX_NO_DIRSIG") || (i = dir_slot(port, 1)) < 0) return 0;
    t = pthread_from_mach_thread_np((mach_port_t)port);
    if (t && g_actions[s].handler != 1) __sync_fetch_and_or(&g_dir[i].flight, BIT(s));
    __sync_fetch_and_or(&g_dir[i].bits, BIT(s));
    __sync_fetch_and_or(&g_pending, DIRBIT);
    if (t && g_actions[s].handler != 1 && pthread_kill(t, s)) __sync_fetch_and_and(&g_dir[i].flight, ~BIT(s));
    return 1;
}
/* a host signal someone sent with kill() or pthread_kill() (si_code SI_USER...), not a fault: for a signal ppcx
   catches itself (SIGBUS, SIGSEGV) or one that faults (SIGILL, SIGTRAP, SIGFPE, SIGEMT) - the guest's handler,
   ignored, or the default action. Before, a SIGBUS sent this way was taken for ppcx's own fault, reported and
   dropped, and the process carried on (a child sent SIGBUS exited normally). */
void sig_host_sent(int s) {
    sigset_t m;
    if (s <= 0 || s >= 32) return;
    if (g_actions[s].handler > 1) { host_async(s); return; }
    if (g_actions[s].handler == 1 || dir_flight(s)) return;
    signal(s, SIG_DFL); sigemptyset(&m); sigaddset(&m, s); pthread_sigmask(SIG_UNBLOCK, &m, 0); raise(s);
}
/* sent rather than a fault? macOS gives a SIGBUS from kill() si_code 1 (BUS_ADRALN) and no sender, like a real
   one; the exception state tells them apart: a signal sent while the thread was in a system call (kill, raise,
   pthread_kill) has the SVC syndrome (EC 0x15), a fault a data or instruction abort at si_addr. */
#include <sys/ucontext.h>
int sig_is_sent(int s, siginfo_t *si, void *uc) {
    if (!si) return 0;
    if (si->si_code > 0x10000 || si->si_pid > 0) return 1;
#ifdef __arm64__
    if (uc) {
        u32 esr = ((ucontext_t *)uc)->uc_mcontext->__es.__esr, ec = esr >> 26;
        u64 far = ((ucontext_t *)uc)->uc_mcontext->__es.__far;
        if (ec == 0x15) return 1;
        if (s == SIGBUS || s == SIGSEGV) return !((ec == 0x24 || ec == 0x25 || ec == 0x20 || ec == 0x21) && far == (u64)(uintptr_t)si->si_addr);
    }
#endif
    return si->si_code == 0;
}
static void host_sync_user(int s, siginfo_t *si, void *uc) {
    if (sig_is_sent(s, si, uc)) { sig_host_sent(s); return; }
    signal(s, SIG_DFL);                            /* ppcx's own fault: the default action when it happens again */
}

/* __sigaction(sig, const struct __sigaction *nsa, struct sigaction *osa): nsa {handler, tramp, mask, flags},
   osa {handler, mask, flags} */
int sig_action(u32 sig, u32 nsa, u32 osa) {
    if (sig == 0 || sig >= 32) return EINVAL;
    if (osa) { st32(osa, g_actions[sig].handler); st32(osa + 4, g_actions[sig].mask); st32(osa + 8, g_actions[sig].flags); }
    if (!nsa) return 0;
    if (sig == SIGKILL || sig == SIGSTOP) return EINVAL;
    g_actions[sig].handler = ld32(nsa); g_actions[sig].tramp = ld32(nsa + 4); g_actions[sig].mask = ld32(nsa + 8); g_actions[sig].flags = ld32(nsa + 12);
    if (!is_sync((int)sig)) {                      /* the host's side of an asynchronous signal */
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        if (g_actions[sig].handler == 0) sa.sa_handler = SIG_DFL;
        else if (g_actions[sig].handler == 1) sa.sa_handler = SIG_IGN;
        else { sa.sa_handler = host_async; sa.sa_flags = (g_actions[sig].flags & GSA_RESTART) ? SA_RESTART : 0; }
        sigaction((int)sig, &sa, 0);
    } else if (sig != SIGBUS && sig != SIGSEGV && !(sig == SIGILL && getenv("PPCX_SIGILLDBG"))) {
        /* SIGILL SIGTRAP SIGFPE SIGEMT sent by kill(): to the guest's handler (faults come through the run loop) */
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        if (g_actions[sig].handler == 0) sa.sa_handler = SIG_DFL;
        else { sa.sa_sigaction = host_sync_user; sa.sa_flags = SA_SIGINFO | SA_RESTART; }
        sigaction((int)sig, &sa, 0);
    }
    if (sig_trace_on()) fprintf(stderr, "[sig] sigaction %u: handler %08x tramp %08x mask %08x flags %#x\n", sig, g_actions[sig].handler, g_actions[sig].tramp, g_actions[sig].mask, g_actions[sig].flags);
    return 0;
}
/* sigprocmask / __pthread_sigmask (how, const sigset_t *set, sigset_t *oset): per thread */
int sig_procmask(u32 how, u32 set, u32 oset) {
    u32 old = t_mask, m;
    if (oset) st32(oset, old);
    if (!set) return 0;
    m = ld32(set) & ~(BIT(SIGKILL) | BIT(SIGSTOP));
    if (how == 1) t_mask |= m; else if (how == 2) t_mask &= ~m; else if (how == 3) t_mask = m; else return EINVAL;   /* BLOCK UNBLOCK SETMASK */
    return 0;
}
int sig_altstack(u32 ss, u32 oss) {                /* stack_t {ss_sp, ss_size, ss_flags} */
    if (oss) { st32(oss, t_alt_sp); st32(oss + 4, t_alt_size); st32(oss + 8, t_alt_flags ? t_alt_flags : (t_alt_size ? 0 : 4 /* SS_DISABLE */)); }
    if (ss) { t_alt_sp = ld32(ss); t_alt_size = ld32(ss + 4); t_alt_flags = ld32(ss + 8) & 4; if (t_alt_flags) t_alt_size = 0; }
    return 0;
}
/* __sigwait: the first pending signal of set, taken (cleared). A signal the guest left at its default action
   would end the host process instead of becoming pending: while waited for, it is caught (as the kernel lets
   a blocked signal wait for sigwait). */
int sig_wait(u32 set, u32 port) {
    int s, i; u32 p;
    set &= ~(BIT(SIGKILL) | BIT(SIGSTOP));
    if (!set) return -1;
    for (s = 1; s < 32; s++) if ((set & BIT(s)) && !is_sync(s) && g_actions[s].handler <= 1) {
        struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = host_async; sigaction(s, &sa, 0); }
    for (;;) {
        if ((p = dir_bits(port) & set) && (i = dir_slot(port, 0)) >= 0) {
            for (s = 1; s < 32; s++) if ((p & BIT(s)) && (__sync_fetch_and_and(&g_dir[i].bits, ~BIT(s)) & BIT(s))) {
                dir_recheck(); if (sig_trace_on()) fprintf(stderr, "[sig] sigwait -> %d (directed)\n", s); return s; }
            continue;
        }
        p = g_pending & set & ~DIRBIT;
        if (p) {
            for (s = 1; s < 32; s++) if (p & BIT(s)) {
                if (__sync_fetch_and_and(&g_pending, ~BIT(s)) & BIT(s)) { if (sig_trace_on()) fprintf(stderr, "[sig] sigwait -> %d\n", s); return s; }
                break;
            }
            continue;
        }
        usleep(2000);
    }
}
void sig_raise(int s) { if (s > 0 && s < 32) __sync_fetch_and_or(&g_pending, BIT(s)); }
/* pthread_kill's target: the thread's blocking call (select) ends with EINTR even when another thread ran
   the handler and took the process-wide pending bit */
static struct { volatile u32 port, bits; } g_kick[64];
void sig_kick(u32 port, int s) {
    int i, f = -1;
    if (!port || s <= 0 || s >= 32) return;
    for (i = 0; i < 64; i++) { if (g_kick[i].port == port) { f = i; break; } if (f < 0 && !g_kick[i].port) f = i; }
    if (f < 0) return;
    g_kick[f].port = port; __sync_fetch_and_or(&g_kick[f].bits, BIT(s));
}
u32 sig_take_kick(u32 port) {
    int i;
    if (!port) return 0;
    for (i = 0; i < 64; i++) if (g_kick[i].port == port) {
        u32 b = __sync_fetch_and_and(&g_kick[i].bits, 0) & ~t_mask; g_kick[i].port = 0; return b; }
    return 0;
}
u32 sig_pending_mask(void) { return g_pending & ~DIRBIT; }
u32 sig_pending_for(u32 port) { return (g_pending & ~DIRBIT) | dir_bits(port); }
u32 sig_get_mask(void) { return t_mask; }
void sig_set_mask(u32 m) { t_mask = m & ~(BIT(SIGKILL) | BIT(SIGSTOP)); }
int sig_has_handler(int s) { return s > 0 && s < 32 && g_actions[s].handler > 1; }

static void stf64(u32 a, u64 v) { st32(a, (u32)(v >> 32)); st32(a + 4, (u32)v); }
static u64 ldf64(u32 a) { return (u64)ld32(a) << 32 | ld32(a + 4); }

/* deliver sig on this thread now: 0 if the guest handles it, -1 if it has no handler */
int sig_deliver(cpu_t *c, int s, u32 code, u32 addr, u32 exc) {
    gsa_t *a = &g_actions[s];
    u32 sp, uc, si, mc, k, onalt = 0;
    if (s <= 0 || s >= 32 || a->handler <= 1) return -1;
    if ((a->flags & GSA_ONSTACK) && t_alt_size && !(c->gpr[1] >= t_alt_sp && c->gpr[1] < t_alt_sp + t_alt_size)) { sp = t_alt_sp + t_alt_size; onalt = 1; }
    else sp = c->gpr[1] - 224;                     /* below the red zone */
    sp &= ~15u;
    sp -= 48; uc = sp;
    sp -= 64; si = sp;
    sp -= MC_SIZE; sp &= ~15u; mc = sp;
    sp -= 128; sp &= ~15u;                         /* the handler's own frame (linkage area, back chain) */
    if (!mem_mapped(sp, uc + 48 - sp)) return -1;  /* no stack to deliver on */
    memset(GPTR(sp), 0, uc + 48 - sp);
    /* mcontext: exception state */
    st32(mc + 0, addr); st32(mc + 4, 0); st32(mc + 8, exc);
    /* thread state: srr0 srr1 r0-r31 cr xer lr ctr mq vrsave */
    st32(mc + 32, c->pc); st32(mc + 36, 0x0000d030);
    for (k = 0; k < 32; k++) st32(mc + 40 + 4 * k, c->gpr[k]);
    st32(mc + 168, c->cr); st32(mc + 172, c->xer); st32(mc + 176, c->lr); st32(mc + 180, c->ctr); st32(mc + 184, 0); st32(mc + 188, c->vrsave);
    /* float state: f0-f31, fpscr_pad, fpscr */
    for (k = 0; k < 32; k++) stf64(mc + 192 + 8 * k, c->fpr[k]);
    st32(mc + 448, 0); st32(mc + 452, c->fpscr);
    /* vector state: v0-v31, vscr[4], pad5[4], vrvalid, pad6[7] */
    for (k = 0; k < 32; k++) memcpy(GPTR(mc + 456 + 16 * k), c->vr[k], 16);
    st32(mc + 456 + 512 + 12, c->vscr); st32(mc + 456 + 512 + 32, 0xffffffffu);
    /* siginfo: signo errno code pid uid status addr value band */
    st32(si, (u32)s); st32(si + 4, 0); st32(si + 8, code); st32(si + 12, (u32)getpid()); st32(si + 16, (u32)getuid()); st32(si + 24, addr);
    /* ucontext: onstack sigmask ss_sp ss_size ss_flags link mcsize mcontext */
    st32(uc, onalt); st32(uc + 4, t_mask); st32(uc + 8, t_alt_sp); st32(uc + 12, t_alt_size); st32(uc + 16, onalt ? 1 /* SS_ONSTACK */ : 0);
    st32(uc + 20, 0); st32(uc + 24, MC_SIZE); st32(uc + 28, mc);
    if (sig_trace_on()) fprintf(stderr, "[sig] %d delivered at pc %08x (addr %08x): handler %08x on %s stack, frame %08x\n", s, c->pc, addr, a->handler, onalt ? "the alternate" : "its", sp);
    t_mask |= a->mask | ((a->flags & GSA_NODEFER) ? 0 : BIT(s));
    t_mask &= ~(BIT(SIGKILL) | BIT(SIGSTOP));
    c->gpr[1] = sp; st32(sp, 0);
    c->gpr[3] = a->handler; c->gpr[4] = (a->flags & GSA_SIGINFO) ? UC_FLAVOR_VEC : UC_TRAD; c->gpr[5] = (u32)s; c->gpr[6] = si; c->gpr[7] = uc;
    if (a->tramp) c->pc = a->tramp;
    else { c->gpr[3] = (u32)s; c->gpr[4] = si; c->gpr[5] = uc; c->pc = a->handler; }   /* (no trampoline: the handler, returning nowhere) */
    if (a->flags & GSA_RESETHAND) { a->handler = 0; if (!is_sync(s)) signal(s, SIG_DFL); }
    return 0;
}
/* sigreturn(ucontext, infostyle): the state from the ucontext's mcontext; the caller does not move the pc */
int sig_return(cpu_t *c, u32 uc, u32 style) {
    u32 mc, k;
    (void)style;
    if (!uc || !mem_mapped(uc, 32) || !(mc = ld32(uc + 28)) || !mem_mapped(mc, MC_SIZE)) return EINVAL;
    t_mask = ld32(uc + 4) & ~(BIT(SIGKILL) | BIT(SIGSTOP));
    c->pc = ld32(mc + 32);
    for (k = 0; k < 32; k++) c->gpr[k] = ld32(mc + 40 + 4 * k);
    c->cr = ld32(mc + 168); c->xer = ld32(mc + 172); c->lr = ld32(mc + 176); c->ctr = ld32(mc + 180); c->vrsave = ld32(mc + 188);
    for (k = 0; k < 32; k++) c->fpr[k] = ldf64(mc + 192 + 8 * k);
    c->fpscr = ld32(mc + 452);
    for (k = 0; k < 32; k++) memcpy(c->vr[k], GPTR(mc + 456 + 16 * k), 16);
    c->vscr = ld32(mc + 456 + 512 + 12);
    if (sig_trace_on()) fprintf(stderr, "[sig] sigreturn to pc %08x\n", c->pc);
    return 0;
}
/* thread_set_state of a running thread (mach.c): DIRBIT sends it here between blocks - or as it comes back from the
   kernel wait thread_abort_safely broke off - where the new registers replace its own */
void sig_poke_state(void) { __sync_fetch_and_add(&g_setst, 1); __sync_fetch_and_or(&g_pending, DIRBIT); }
static void take_state(cpu_t *c) {
    const u32 *r = c->setst_regs; int k;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    c->pc = r[0]; for (k = 0; k < 32; k++) c->gpr[k] = r[2 + k];
    c->cr = r[34]; c->xer = r[35]; c->lr = r[36]; c->ctr = r[37]; c->vrsave = r[39];
    __atomic_store_n(&c->setst, 0, __ATOMIC_RELEASE); __sync_fetch_and_sub(&g_setst, 1); dir_recheck();
    if (sig_trace_on()) fprintf(stderr, "[sig] thread_set_state: port %x goes on at %08x\n", c->thread_port, c->pc);
}
/* thread_suspend of a running guest thread by another (mach.c): it stops here, between blocks, where all its
   registers are in its cpu_t - a host thread_suspend could stop it inside translated code, with the registers
   thread_get_state answers from stale. Java 1.3.1's garbage collector suspends every Java thread and reads its pc
   and registers to bring it to a safepoint; with stale ones its VM thread spun and the program stopped. */
static pthread_mutex_t g_park_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_park_cv = PTHREAD_COND_INITIALIZER;
void sig_poke_susp(int d) { __sync_fetch_and_add(&g_susp, d); if (d > 0) __sync_fetch_and_or(&g_pending, DIRBIT); else dir_recheck(); }
void sig_unpark(cpu_t *c) { (void)c; pthread_mutex_lock(&g_park_mu); pthread_cond_broadcast(&g_park_cv); pthread_mutex_unlock(&g_park_mu); }
int sig_susp_begin(cpu_t *c) {
    int r;
    pthread_mutex_lock(&g_park_mu);
    r = ++c->susp_req;
    if (r == 1 && !c->parked) { c->susp_counted = 1; sig_poke_susp(1); }
    pthread_mutex_unlock(&g_park_mu);
    return r;
}
int sig_susp_end(cpu_t *c) {
    int wake = 0;
    pthread_mutex_lock(&g_park_mu);
    if (c->susp_req > 0 && --c->susp_req == 0) {
        if (__sync_bool_compare_and_swap(&c->susp_counted, 1, 0)) sig_poke_susp(-1);
        wake = 1;
        pthread_cond_broadcast(&g_park_cv);
    }
    pthread_mutex_unlock(&g_park_mu);
    return wake;
}
static void park(cpu_t *c) {
    pthread_mutex_lock(&g_park_mu);
    if (__sync_bool_compare_and_swap(&c->susp_counted, 1, 0)) sig_poke_susp(-1);
    c->parked = 1;
    if (sig_trace_on()) fprintf(stderr, "[sig] port %x stopped for thread_suspend at %08x\n", c->thread_port, c->pc);
    while (c->susp_req > 0) pthread_cond_wait(&g_park_cv, &g_park_mu);
    c->parked = 0;
    pthread_mutex_unlock(&g_park_mu);
}
/* between instructions: an asynchronous signal this thread may take */
void sig_check(cpu_t *c) {
    u32 p;
    int s;
    if (c->susp_req > 0) park(c);
    if (c->setst) take_state(c);
    if (g_pending & DIRBIT) {                      /* this thread's own first */
        int i = dir_slot(c->thread_port, 0);
        u32 d = i >= 0 ? g_dir[i].bits & ~t_mask : 0;
        for (s = 1; d && s < 32; s++) if ((d & BIT(s)) && (__sync_fetch_and_and(&g_dir[i].bits, ~BIT(s)) & BIT(s))) {
            dir_recheck();
            if (sig_trace_on()) fprintf(stderr, "[sig] %d directed to port %x\n", s, c->thread_port);
            if (sig_deliver(c, s, 0, 0, 0) == 0) return;
            signal(s, SIG_DFL); raise(s);
        }
        if (!d) dir_recheck();
    }
    p = g_pending & ~t_mask & ~DIRBIT;
    if (!p) return;
    for (s = 1; s < 32; s++) if (p & BIT(s)) {
        u32 old = __sync_fetch_and_and(&g_pending, ~BIT(s));
        if (!(old & BIT(s))) continue;           /* another thread took it */
        if (sig_deliver(c, s, 0, 0, 0) == 0) return;
        /* no handler any more (reset meanwhile): the host's default */
        signal(s, SIG_DFL); raise(s);
    }
}
