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
#include <sys/ucontext.h>

#define BIT(s) (1u << ((s) - 1)) /* a sigset_t bit, as Darwin numbers them */
#define UC_TRAD 1
#ifdef PPCX64
#define UC_FLAVOR_VEC 45 /* UC_FLAVOR64_VEC */
#define MC_SS 32
#define MC_FS 336 /* (PPC_THREAD_STATE64: srr0 srr1 r0-r31, cr 32, xer lr ctr, vrsave 32: 304) */
#define MC_SIZE 1176 /* es 32 + ss 304 + fs 264 + vs 576 */
#define REDZONE 320
#define SI_SIZE 112
#define UC_SIZE 64 /* onstack mask, ss_sp, ss_size, ss_flags pad, link, mcsize, mcontext */
#else
#define UC_FLAVOR_VEC 31
#define MC_SS 32
#define MC_FS 192
#define MC_SIZE 1032 /* es 32 + ss 160 + fs 264 + vs 576 */
#define REDZONE 224
#define SI_SIZE 64
#define UC_SIZE 48 /* onstack mask, ss_sp, ss_size, ss_flags, link, mcsize, mcontext */
#endif
#define MC_VS (MC_FS + 264)
#define UC_LINK (8 + 3 * WSZ)
#define UC_MCSIZE (UC_LINK + WSZ)
#define UC_MC (UC_MCSIZE + WSZ)
#define GSA_ONSTACK 0x1
#define GSA_RESTART 0x2
#define GSA_RESETHAND 0x4
#define GSA_NODEFER 0x10
#define GSA_SIGINFO 0x40

typedef struct {
    ga_t handler;
    u32 tramp, mask, flags;
} gsa_t;

static gsa_t g_actions[32];
/* (a cache line of its own: every JIT block exit reads it) */
static volatile u32 g_pending __attribute__((aligned(128)));
/* asynchronous signals not yet taken by a thread */
static char g_pending_pad[124] __attribute__((unused));
static __thread u32 t_mask; /* this thread's guest signal mask */
static __thread ga_t t_alt_sp, t_alt_size;
static __thread u32 t_alt_flags;

static int sig_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SIGTRACE") ? 1 : 0;
    return t;
}

volatile u32 *sig_pending_word(void) {
    return &g_pending;
}

static int is_sync(int s) {
    return s == SIGSEGV || s == SIGBUS || s == SIGILL || s == SIGTRAP || s == SIGFPE || s == SIGEMT;
}

/* thread-directed signals (__pthread_kill): pending for the target thread only, as the kernel kept them, not for
   the first thread that comes by (a handler ran on the wrong thread: code that reads its thread's state in the
   handler - a stack walk, a per-thread flag, a GC's stop-the-world - saw the wrong one). Each target's bits are in
   a slot found by its thread port; DIRBIT (no signal 32 on Darwin) in g_pending sends the run loops to sig_check
   while any thread has one. The host signal sent along (to end its sleep or blocking call with EINTR, as the
   kernel's would) is marked in flight so that its host handler does not also make it process-wide.
   PPCX_NO_DIRSIG=1: pending for the process as before. */
#define DIRBIT 0x80000000u
#define NDIR 256

static struct {
    volatile u32 port, bits, flight;
} g_dir[NDIR];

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

static u32 dir_bits(u32 port) {
    int i;
    if (!(g_pending & DIRBIT)) return 0;
    i = dir_slot(port, 0);
    return i < 0 ? 0 : g_dir[i].bits;
}

static volatile int g_setst; /* threads with a thread_set_state waiting (mach.c) */
/* threads asked to stop for a thread_suspend, not stopped yet (mach.c) */
static volatile int g_susp;

static void dir_recheck(void) {
    int i;
    __sync_fetch_and_and(&g_pending, ~DIRBIT);
    if (g_setst > 0 || g_susp > 0) {
        __sync_fetch_and_or(&g_pending, DIRBIT);
        return;
    }
    for (i = 0; i < NDIR && g_dir[i].port; i++)
        if (g_dir[i].bits) {
            __sync_fetch_and_or(&g_pending, DIRBIT);
            return;
        }
}

/* the host signal that came with a directed one (this thread's slot has it in flight): already pending here */
static int dir_flight(int s) {
    int i = dir_slot((u32)pthread_mach_thread_np(pthread_self()), 0);
    return i >= 0 && (__sync_fetch_and_and(&g_dir[i].flight, ~BIT(s)) & BIT(s));
}

static void host_async(int s) {
    if (s > 0 && s < 32 && !dir_flight(s)) __sync_fetch_and_or(&g_pending, BIT(s));
}

/* __pthread_kill(port, s): 1 when it is now pending for that thread (and the host signal is sent), 0 to make it the
   process's */
int sig_direct(u32 port, int s) {
    int i;
    pthread_t t;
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
    if (g_actions[s].handler > 1) {
        host_async(s);
        return;
    }
    if (g_actions[s].handler == 1 || dir_flight(s)) return;
    signal(s, SIG_DFL);
    sigemptyset(&m);
    sigaddset(&m, s);
    pthread_sigmask(SIG_UNBLOCK, &m, 0);
    raise(s);
}

/* sent rather than a fault? macOS gives a SIGBUS from kill() si_code 1 (BUS_ADRALN) and no sender, like a real
   one; the exception state tells them apart: a signal sent while the thread was in a system call (kill, raise,
   pthread_kill) has the SVC syndrome (EC 0x15), a fault a data or instruction abort at si_addr. */

int sig_is_sent(int s, siginfo_t *si, void *uc) {
    if (!si) return 0;
    if (si->si_code > 0x10000 || si->si_pid > 0) return 1;
#ifdef __arm64__
    if (uc) {
        u32 esr = ((ucontext_t *)uc)->uc_mcontext->__es.__esr, ec = esr >> 26;
        u64 far = ((ucontext_t *)uc)->uc_mcontext->__es.__far;
        if (ec == 0x15) return 1;
        if (s == SIGBUS || s == SIGSEGV)
            return !((ec == 0x24 || ec == 0x25 || ec == 0x20 || ec == 0x21) && far == (u64)(uintptr_t)si->si_addr);
    }
#endif
    return si->si_code == 0;
}

static void host_sync_user(int s, siginfo_t *si, void *uc) {
    if (sig_is_sent(s, si, uc)) {
        sig_host_sent(s);
        return;
    }
    signal(s, SIG_DFL); /* ppcx's own fault: the default action when it happens again */
}

/* __sigaction(sig, const struct __sigaction *nsa, struct sigaction *osa): nsa {handler, tramp, mask, flags},
   osa {handler, mask, flags} */
int sig_action(u32 sig, ga_t nsa, ga_t osa) {
    if (sig == 0 || sig >= 32) return EINVAL;
    if (osa) {
        stp(osa, g_actions[sig].handler);
        st32(osa + WSZ, g_actions[sig].mask);
        st32(osa + WSZ + 4, g_actions[sig].flags);
    }
    if (!nsa) return 0;
    if (sig == SIGKILL || sig == SIGSTOP) return EINVAL;
    g_actions[sig].handler = ldp(nsa);
    g_actions[sig].tramp = ldp(nsa + WSZ);
    g_actions[sig].mask = ld32(nsa + 2 * WSZ);
    g_actions[sig].flags = ld32(nsa + 2 * WSZ + 4);
    if (!is_sync((int)sig)) { /* the host's side of an asynchronous signal */
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        if (g_actions[sig].handler == 0)
            sa.sa_handler = SIG_DFL;
        else if (g_actions[sig].handler == 1)
            sa.sa_handler = SIG_IGN;
        else {
            sa.sa_handler = host_async;
            sa.sa_flags = (g_actions[sig].flags & GSA_RESTART) ? SA_RESTART : 0;
        }
        sigaction((int)sig, &sa, 0);
    } else if (sig != SIGBUS && sig != SIGSEGV && !(sig == SIGILL && getenv("PPCX_SIGILLDBG"))) {
        /* SIGILL SIGTRAP SIGFPE SIGEMT sent by kill(): to the guest's handler (faults come through the run loop) */
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        if (g_actions[sig].handler == 0)
            sa.sa_handler = SIG_DFL;
        else {
            sa.sa_sigaction = host_sync_user;
            sa.sa_flags = SA_SIGINFO | SA_RESTART;
        }
        sigaction((int)sig, &sa, 0);
    }
    if (sig_trace_on())
        fprintf(stderr, "[sig] sigaction %u: handler %08llx tramp %08x mask %08x flags %#x\n", sig,
            (u64)(g_actions[sig].handler), g_actions[sig].tramp, g_actions[sig].mask, g_actions[sig].flags);
    return 0;
}

/* sigprocmask / __pthread_sigmask (how, const sigset_t *set, sigset_t *oset): per thread */
int sig_procmask(u32 how, ga_t set, ga_t oset) {
    /* (read first: a program may give one address for both) */
    u32 old = t_mask, m = set ? ld32(set) & ~(BIT(SIGKILL) | BIT(SIGSTOP)) : 0;
    if (oset) st32(oset, old);
    if (!set) return 0;
    /* BLOCK UNBLOCK SETMASK */
    if (how == 1)
        t_mask |= m;
    else if (how == 2)
        t_mask &= ~m;
    else if (how == 3)
        t_mask = m;
    else
        return EINVAL;
    return 0;
}

int sig_altstack(ga_t ss, ga_t oss) { /* stack_t {ss_sp, ss_size, ss_flags} */
    /* (read first: ss may be oss) */
    ga_t new_sp = ss ? ldp(ss) : 0, new_size = ss ? ga_of(ldl(ss + WSZ)) : 0;
    u32 new_flags = ss ? ld32(ss + 2 * WSZ) & 4 : 0;
    if (oss) {
        stp(oss, t_alt_sp);
        stl(oss + WSZ, t_alt_size);
        st32(oss + 2 * WSZ, t_alt_flags ? t_alt_flags : (t_alt_size ? 0 : 4 /* SS_DISABLE */));
    }
    if (ss) {
        t_alt_sp = new_sp;
        t_alt_flags = new_flags;
        t_alt_size = new_flags ? 0 : new_size;
    }
    return 0;
}

/* __sigwait: the first pending signal of set, taken (cleared). A signal the guest left at its default action
   would end the host process instead of becoming pending: while waited for, it is caught (as the kernel lets
   a blocked signal wait for sigwait). */
int sig_wait(u32 set, u32 port) {
    int s, i;
    u32 p;
    set &= ~(BIT(SIGKILL) | BIT(SIGSTOP));
    if (!set) return -1;
    for (s = 1; s < 32; s++)
        if ((set & BIT(s)) && !is_sync(s) && g_actions[s].handler <= 1) {
            struct sigaction sa;
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = host_async;
            sigaction(s, &sa, 0);
        }
    for (;;) {
        if ((p = dir_bits(port) & set) && (i = dir_slot(port, 0)) >= 0) {
            for (s = 1; s < 32; s++)
                if ((p & BIT(s)) && (__sync_fetch_and_and(&g_dir[i].bits, ~BIT(s)) & BIT(s))) {
                    dir_recheck();
                    if (sig_trace_on()) fprintf(stderr, "[sig] sigwait -> %d (directed)\n", s);
                    return s;
                }
            continue;
        }
        p = g_pending & set & ~DIRBIT;
        if (p) {
            for (s = 1; s < 32; s++)
                if (p & BIT(s)) {
                    if (__sync_fetch_and_and(&g_pending, ~BIT(s)) & BIT(s)) {
                        if (sig_trace_on()) fprintf(stderr, "[sig] sigwait -> %d\n", s);
                        return s;
                    }
                    break;
                }
            continue;
        }
        usleep(2000);
    }
}

void sig_raise(int s) {
    if (s > 0 && s < 32) __sync_fetch_and_or(&g_pending, BIT(s));
}

/* pthread_kill's target: the thread's blocking call (select) ends with EINTR even when another thread ran
   the handler and took the process-wide pending bit */
static struct {
    volatile u32 port, bits;
} g_kick[64];

void sig_kick(u32 port, int s) {
    int i, f = -1;
    if (!port || s <= 0 || s >= 32) return;
    for (i = 0; i < 64; i++) {
        if (g_kick[i].port == port) {
            f = i;
            break;
        }
        if (f < 0 && !g_kick[i].port) f = i;
    }
    if (f < 0) return;
    g_kick[f].port = port;
    __sync_fetch_and_or(&g_kick[f].bits, BIT(s));
}

u32 sig_take_kick(u32 port) {
    int i;
    if (!port) return 0;
    for (i = 0; i < 64; i++)
        if (g_kick[i].port == port) {
            u32 b = __sync_fetch_and_and(&g_kick[i].bits, 0) & ~t_mask;
            g_kick[i].port = 0;
            return b;
        }
    return 0;
}

u32 sig_pending_mask(void) {
    return g_pending & ~DIRBIT;
}

u32 sig_pending_for(u32 port) {
    return (g_pending & ~DIRBIT) | dir_bits(port);
}

u32 sig_get_mask(void) {
    return t_mask;
}

void sig_set_mask(u32 m) {
    t_mask = m & ~(BIT(SIGKILL) | BIT(SIGSTOP));
}

int sig_has_handler(int s) {
    return s > 0 && s < 32 && g_actions[s].handler > 1;
}

static void stf64(ga_t a, u64 v) {
    st32(a, (u32)(v >> 32));
    st32(a + 4, (u32)v);
}

static u64 ldf64(ga_t a) {
    return (u64)ld32(a) << 32 | ld32(a + 4);
}

/* deliver sig on this thread now: 0 if the guest handles it, -1 if it has no handler */
int sig_deliver(cpu_t *c, int s, u32 code, reg_t addr, u32 exc) {
    gsa_t *a = &g_actions[s];
    ga_t sp, uc, si, mc;
    u32 k, onalt = 0;
    if (s <= 0 || s >= 32 || a->handler <= 1) return -1;
    if (sig_trace_on() && is_sync(s)) {
        void cpu_backtrace(cpu_t *);
        cpu_dump(c, stderr);
        cpu_backtrace(c);
    }
    if ((a->flags & GSA_ONSTACK) && t_alt_size &&
        !(ga_of(c->gpr[1]) >= t_alt_sp && ga_of(c->gpr[1]) < t_alt_sp + t_alt_size)) {
        sp = t_alt_sp + t_alt_size;
        onalt = 1;
    } else
        sp = ga_of(c->gpr[1]) - REDZONE; /* below the red zone */
    sp &= ~(ga_t)15u;
    sp -= UC_SIZE;
    uc = sp;
    sp -= SI_SIZE;
    si = sp;
    sp -= MC_SIZE;
    sp &= ~(ga_t)15u;
    mc = sp;
    /* the handler's own frame (linkage area, back chain) */
    sp -= 128;
    sp &= ~(ga_t)15u;
    if (!mem_mapped(sp, uc + UC_SIZE - sp)) return -1; /* no stack to deliver on */
    memset(GPTR(sp), 0, uc + UC_SIZE - sp);
    /* mcontext: exception state */
    stl(mc, addr);
    st32(mc + WSZ, 0);
    st32(mc + WSZ + 4, exc);
    /* thread state: srr0 srr1 r0-r31 cr xer lr ctr mq vrsave */
    stl(mc + MC_SS, canon(c->pc));
    stl(mc + MC_SS + WSZ, WSZ == 8 ? (reg_t)0x800000000000d030ull : 0x0000d030);
    for (k = 0; k < 32; k++) stl(mc + MC_SS + 2 * WSZ + WSZ * k, c->gpr[k]);
#ifdef PPCX64
    st32(mc + MC_SS + 272, c->cr);
    st64(mc + MC_SS + 276, c->xer);
    st64(mc + MC_SS + 284, c->lr);
    st64(mc + MC_SS + 292, c->ctr);
    st32(mc + MC_SS + 300, c->vrsave);
#else
    st32(mc + 168, c->cr);
    st32(mc + 172, c->xer);
    st32(mc + 176, c->lr);
    st32(mc + 180, c->ctr);
    st32(mc + 184, 0);
    st32(mc + 188, c->vrsave);
#endif
    /* float state: f0-f31, fpscr_pad, fpscr */
    for (k = 0; k < 32; k++) stf64(mc + MC_FS + 8 * k, c->fpr[k]);
    st32(mc + MC_FS + 256, 0);
    st32(mc + MC_FS + 260, c->fpscr);
    /* vector state: v0-v31, vscr[4], pad5[4], vrvalid, pad6[7] */
    for (k = 0; k < 32; k++) memcpy(GPTR(mc + MC_VS + 16 * k), c->vr[k], 16);
    st32(mc + MC_VS + 512 + 12, c->vscr);
    st32(mc + MC_VS + 512 + 32, 0xffffffffu);
    /* siginfo: signo errno code pid uid status addr value band */
    st32(si, (u32)s);
    st32(si + 4, 0);
    st32(si + 8, code);
    st32(si + 12, (u32)getpid());
    st32(si + 16, (u32)getuid());
    stl(si + 24, addr);
    /* ucontext: onstack sigmask ss_sp ss_size ss_flags link mcsize mcontext */
    st32(uc, onalt);
    st32(uc + 4, t_mask);
    stp(uc + 8, t_alt_sp);
    stl(uc + 8 + WSZ, t_alt_size);
    st32(uc + 8 + 2 * WSZ, onalt ? 1 /* SS_ONSTACK */ : 0);
    stp(uc + UC_LINK, 0);
    stl(uc + UC_MCSIZE, MC_SIZE);
    stp(uc + UC_MC, mc);
    if (sig_trace_on())
        fprintf(stderr, "[sig] %d delivered at pc %08x (addr %08llx): handler %08llx on %s stack, frame %08llx\n", s,
            c->pc, (unsigned long long)addr, (u64)a->handler, onalt ? "the alternate" : "its", (u64)sp);
    t_mask |= a->mask | ((a->flags & GSA_NODEFER) ? 0 : BIT(s));
    t_mask &= ~(BIT(SIGKILL) | BIT(SIGSTOP));
    c->gpr[1] = g2r(sp);
    stp(sp, 0);
    c->gpr[3] = canon(a->handler);
    c->gpr[4] = (a->flags & GSA_SIGINFO) ? UC_FLAVOR_VEC : UC_TRAD;
    c->gpr[5] = (u32)s;
    c->gpr[6] = g2r(si);
    c->gpr[7] = g2r(uc);
    if (a->tramp) c->pc = a->tramp;
    /* (no trampoline: the handler, returning nowhere) */
    else {
        c->gpr[3] = (u32)s;
        c->gpr[4] = g2r(si);
        c->gpr[5] = g2r(uc);
        c->pc = a->handler;
        c->gpr[12] = canon(c->pc);
    }
    if (a->flags & GSA_RESETHAND) {
        a->handler = 0;
        if (!is_sync(s)) signal(s, SIG_DFL);
    }
    return 0;
}

/* sigreturn(ucontext, infostyle): the state from the ucontext's mcontext; the caller does not move the pc */
int sig_return(cpu_t *c, ga_t uc, u32 style) {
    ga_t mc;
    u32 k;
    (void)style;
    if (!uc || !mem_mapped(uc, UC_MC + WSZ) || !(mc = ldp(uc + UC_MC)) || !mem_mapped(mc, MC_SIZE)) return EINVAL;
    t_mask = ld32(uc + 4) & ~(BIT(SIGKILL) | BIT(SIGSTOP));
    c->pc = ldp(mc + MC_SS);
    for (k = 0; k < 32; k++) c->gpr[k] = ldl(mc + MC_SS + 2 * WSZ + WSZ * k);
#ifdef PPCX64
    c->cr = ld32(mc + MC_SS + 272);
    c->xer = (u32)ld64(mc + MC_SS + 276);
    c->lr = ld64(mc + MC_SS + 284);
    c->ctr = ld64(mc + MC_SS + 292);
    c->vrsave = ld32(mc + MC_SS + 300);
#else
    c->cr = ld32(mc + 168);
    c->xer = ld32(mc + 172);
    c->lr = ld32(mc + 176);
    c->ctr = ld32(mc + 180);
    c->vrsave = ld32(mc + 188);
#endif
    for (k = 0; k < 32; k++) c->fpr[k] = ldf64(mc + MC_FS + 8 * k);
    c->fpscr = ld32(mc + MC_FS + 260);
    for (k = 0; k < 32; k++) memcpy(c->vr[k], GPTR(mc + MC_VS + 16 * k), 16);
    c->vscr = ld32(mc + MC_VS + 512 + 12);
    if (sig_trace_on()) fprintf(stderr, "[sig] sigreturn to pc %08x\n", c->pc);
    return 0;
}

/* thread_set_state of a running thread (mach.c): DIRBIT sends it here between blocks - or as it comes back from the
   kernel wait thread_abort_safely broke off - where the new registers replace its own */
void sig_poke_state(void) {
    __sync_fetch_and_add(&g_setst, 1);
    __sync_fetch_and_or(&g_pending, DIRBIT);
}

static void take_state(cpu_t *c) {
    const reg_t *r = c->setst_regs;
    int k;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    c->pc = r[0];
    for (k = 0; k < 32; k++) c->gpr[k] = r[2 + k];
    c->cr = r[34];
    c->xer = r[35];
    c->lr = r[36];
    c->ctr = r[37];
    c->vrsave = r[39];
    {
        extern int g_dbg;
        if (g_dbg) c->sstep = (r[1] & 0x400) != 0;
    }
    __atomic_store_n(&c->setst, 0, __ATOMIC_RELEASE);
    __sync_fetch_and_sub(&g_setst, 1);
    dir_recheck();
    if (sig_trace_on()) fprintf(stderr, "[sig] thread_set_state: port %x goes on at %08x\n", c->thread_port, c->pc);
}

/* thread_suspend of a running guest thread by another (mach.c): it stops here, between blocks, where all its
   registers are in its cpu_t - a host thread_suspend could stop it inside translated code, with the registers
   thread_get_state answers from stale. Java 1.3.1's garbage collector suspends every Java thread and reads its pc
   and registers to bring it to a safepoint; with stale ones its VM thread spun and the program stopped. */
static pthread_mutex_t g_park_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_park_cv = PTHREAD_COND_INITIALIZER;

void sig_poke_susp(int d) {
    __sync_fetch_and_add(&g_susp, d);
    if (d > 0)
        __sync_fetch_and_or(&g_pending, DIRBIT);
    else
        dir_recheck();
}

void sig_unpark(cpu_t *c) {
    (void)c;
    pthread_mutex_lock(&g_park_mu);
    pthread_cond_broadcast(&g_park_cv);
    pthread_mutex_unlock(&g_park_mu);
}

int sig_susp_begin(cpu_t *c) {
    int r;
    pthread_mutex_lock(&g_park_mu);
    r = ++c->susp_req;
    if (r == 1 && !c->parked) {
        c->susp_counted = 1;
        sig_poke_susp(1);
    }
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

void sig_park(cpu_t *c) {
    park(c);
}

/* a debugged program's own signal, pending for this thread: it goes to the debugger at the next check, after the system
   call (whose result would go over registers the debugger set) */
int sig_self(u32 port, int s) {
    int i = dir_slot(port, 1);
    if (i < 0) return 0;
    __sync_fetch_and_or(&g_dir[i].bits, BIT(s));
    __sync_fetch_and_or(&g_pending, DIRBIT);
    return 1;
}

/* signals the debugger has seen (dbg.h) */
extern int g_dbg;
volatile u32 g_dbgok;

/* the signal to deliver, 0 none; the default action, unblocked for it */
static int sig_dbg(cpu_t *c, int s) {
    int dbg_signal(cpu_t *, int);
    if (!g_dbg || (__sync_fetch_and_and(&g_dbgok, ~BIT(s)) & BIT(s)) || g_actions[s].handler == 1) return s;
    return dbg_signal(c, s);
}

static void sig_default(int s) {
    sigset_t m;
    signal(s, SIG_DFL);
    if (g_dbg) {
        sigemptyset(&m);
        sigaddset(&m, s);
        pthread_sigmask(SIG_UNBLOCK, &m, 0);
    }
    raise(s);
}

/* between instructions: an asynchronous signal this thread may take */
void sig_check(cpu_t *c) {
    u32 p;
    int s;
    if (c->susp_req > 0) park(c);
    if (c->setst) take_state(c);
    if (g_pending & DIRBIT) { /* this thread's own first */
        int i = dir_slot(c->thread_port, 0);
        u32 d = i >= 0 ? g_dir[i].bits & ~t_mask : 0;
        for (s = 1; d && s < 32; s++)
            if ((d & BIT(s)) && (__sync_fetch_and_and(&g_dir[i].bits, ~BIT(s)) & BIT(s))) {
                dir_recheck();
                if (sig_trace_on()) fprintf(stderr, "[sig] %d directed to port %x\n", s, c->thread_port);
                if (!(s = sig_dbg(c, s)) || g_actions[s].handler == 1 || sig_deliver(c, s, 0, 0, 0) == 0) return;
                sig_default(s);
            }
        if (!d) dir_recheck();
    }
    p = g_pending & ~t_mask & ~DIRBIT;
    if (!p) return;
    for (s = 1; s < 32; s++)
        if (p & BIT(s)) {
            u32 old = __sync_fetch_and_and(&g_pending, ~BIT(s));
            if (!(old & BIT(s))) continue; /* another thread took it */
            if (!(s = sig_dbg(c, s)) || sig_deliver(c, s, 0, 0, 0) == 0) return;
            /* no handler any more (reset meanwhile): the host's default */
            sig_default(s);
        }
}
