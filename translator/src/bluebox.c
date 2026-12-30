/* bluebox.c - the kernel's Blue Box support, for the Classic Environment (the optional Classic subsystem).

   TruBlueEnvironment is a Carbon program whose main thread also runs Mac OS 9: its pseudo-kernel and Mac OS 9 are
   PowerPC code in its own address space (Mac OS 9's memory at 0, its ROM at 0xffc00000). Mac OS X's kernel gave
   such a thread a few calls and rules of its own (xnu osfmk/ppc: PseudoKernel.c, atomic_switch.s):
     - enable (0x6005: task id, trap table, descriptor), disable (0x6006), set a task's environment (0x6007),
       interrupt Mac OS 9 (0x7ffa);
     - a trap instruction in the trap table enters the pseudo-kernel (call_pk), the one just past it leaves it
       (exit_pk); a system call made by Mac OS 9 goes to the pseudo-kernel too;
     - other faults and privileged instructions become Mach exceptions, which the program handles itself.
   The translator needs nothing else to run Mac OS 9: it is guest code as any other. */
#include "ppcx.h"
#include <pthread.h>
#include <stdlib.h>
#include <CoreFoundation/CoreFoundation.h>

int g_blue; /* this program is TruBlueEnvironment (memory at address 0) */

typedef struct bluebox {
    ga_t id;
    u32 twi;
    ga_t bda, bttd, env;
    int nomachsc;
    volatile int rupt;
} bb_t;

#define BD(o) ld32(b->bttd + (o))
#define BDW(o, v) st32(b->bttd + (o), v)

/* BTTD_t */
enum { TRAPV = 0, SCV = 4, INTV = 8, PENDV = 12, ICW = 32, NEWST = 36, TESTM = 40, POSTM = 44 };

#define NBB 32
static cpu_t *g_blue_threads[NBB]; /* [0]: Mac OS 9's own thread; then its multiprocessing tasks */
static pthread_mutex_t g_bblock = PTHREAD_MUTEX_INITIALIZER;

/* Mac OS 9's code, the pseudo-kernel's or the program's own; not Mac OS X's libraries */
static int os9_pc(u32 pc) {
    return pc < 0x40000000u || (pc >= 0x41000000u && pc < 0x41002000u) || (pc >= 0x5e000000u && pc < 0x60000000u) ||
           (pc >= 0x68000000u && pc < 0x69100000u) || (pc >= 0xffc00000u && pc < 0xfffec000u);
}

/* the 10.6 libraries call the commpage and the Objective-C runtime page 2 MB lower than a PowerPC Mac has them
   (commpage.c), inside Mac OS 9's ROM: here they are where a PowerPC Mac has them */
u32 bb_ba(u32 pc, u32 t) {
    return g_blue && t >= 0xffdef000u && t < 0xffdfa000u && !os9_pc(pc) ? t + 0x200000u : t;
}

void bb_program(void) {
    void rtp_move(u32);
    int bb_net_start(void);
    g_blue = 1;
    rtp_move(0xfffef000u);
    bb_net_start();
}

/* The program's main thread is Mac OS 9, and its event loop another one: neither ever waits for the host's main run
   loop (AppKit, windows on macOS 27: cgs.c). So the host's main thread does only that, and the program's runs on a
   thread of its own. */
static void *bb_guest(void *c) {
    void prof_start(void);
    ((cpu_t *)c)->thread_port = mach_thread_port();
    mach_note_cpu(c);
    prof_start();
    cpu_run(c);
    fflush(stdout);
    exit(((cpu_t *)c)->exit_code);
}

void bb_main(cpu_t *c) {
    extern volatile int g_mainrl_pending;
    void cgs_mainrl_drain(void);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 64u << 20);
    if (pthread_create(&t, &a, bb_guest, c)) {
        fprintf(stderr, "ppcx: no thread for Mac OS 9\n");
        exit(71);
    }
    for (;;) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
        g_mainrl_pending = 1;
        cgs_mainrl_drain();
    }
}

static void call_pk(cpu_t *c, bb_t *b, u32 vec) { /* into the pseudo-kernel */
    /* (every trap and interrupt ends an lwarx reservation: Mac OS 9's lists depend on it) */
    c->resv = 0;
    b->nomachsc = 0;
    if (BD(INTV)) {
        u32 icw = BD(ICW), st = icw & 0xf0000;
        icw = (icw & ~0xf0000u) | 0x10000;
        if (st == 0x20000) icw = (icw & ~15u) | (c->cr >> 20 & 15);
        BDW(ICW, icw);
    }
    st32(b->bda, c->pc);
    st32(b->bda + 12, c->gpr[1]);
    c->msr &= ~0x600u;
    st32(b->bda + 4, c->msr);
    c->gpr[1] = ld32(b->bda + 8);
    c->pc = vec;
}

static void exit_pk(cpu_t *c, bb_t *b) { /* and back out of it */
    c->resv = 0;
    b->nomachsc = 1;
    c->ctr = ld32(b->bda + 12);
    if (BD(INTV)) {
        u32 ns = BD(NEWST), icw = (BD(ICW) & ~0xf0000u) | (ns & 0xf0000);
        if (ns == 0x20000)
            c->cr = (c->cr & ~0xf00000u) | (icw & 15) << 20;
        else if (icw & BD(TESTM)) { /* an interrupt came meanwhile: to its handler first */
            b->nomachsc = 0;
            st32(b->bda + 12, c->gpr[1]);
            c->gpr[1] = ld32(b->bda + 8);
            c->pc = BD(PENDV);
            return;
        }
        BDW(ICW, icw);
    }
    c->msr = (c->msr & ~0xf00u) | (ld32(b->bda + 4) & 0xf00);
    c->pc = ld32(b->bda);
}

static void interrupt(cpu_t *c, bb_t *b) { /* bbSetRupt, on Mac OS 9's thread */
    u32 icw = BD(ICW), st = icw >> 16 & 15;
    c->resv = 0;
    if (st == 2) {
        c->cr |= BD(POSTM);
        return;
    }
    if (st == 3) {
        icw = (icw & ~0xf0000u) | 0x10000;
        BDW(ICW, icw);
        st32(b->bda, c->pc);
        c->pc = BD(INTV);
        st32(b->bda + 12, c->gpr[1]);
        c->gpr[1] = ld32(b->bda + 8);
        st32(b->bda + 4, c->msr);
        c->msr &= ~0x600u;
        b->nomachsc = 0;
    }
    if (st >= 1 && st <= 5) BDW(ICW, icw | (BD(POSTM) >> 20 & 15));
}

/* the run loop found c->stop set: 1 if that was only an interrupt for Mac OS 9 (done here) */
int bb_stop(cpu_t *c) {
    bb_t *b = c->bb;
    if (!b || !__sync_bool_compare_and_swap(&c->stop, BB_KICK, 0)) return 0;
    /* where Mac OS 9 is */
    if (ENV_ONCE("PPCX_BBLOG")) {
        static int n;
        if (++n % 7 == 0)
            fprintf(stderr, "[bluebox] state %x pc %08x 68k %08llx sp %08llx\n", BD(ICW) >> 16 & 15, c->pc,
                (u64)c->gpr[24], (u64)c->gpr[1]);
    }
    if (__sync_lock_test_and_set(&b->rupt, 0)) interrupt(c, b);
    return 1;
}

/* (guest.c put c->stop back) */
void bb_rekick(cpu_t *c) {
    if (c->bb && c->bb->rupt) __sync_bool_compare_and_swap(&c->stop, 0, BB_KICK);
}

/* the kernel calls; 1 if num is one (r3 and the pc set) */
int bb_syscall(cpu_t *c, u32 num) {
    reg_t *r = c->gpr;
    int k;
    bb_t *b;
    if (!g_blue || (num != 0x6005 && num != 0x6006 && num != 0x6007 && num != 0x7ffa)) return 0;
    c->pc += 4;
    pthread_mutex_lock(&g_bblock);
    switch (num) {
    case 0x6005:
        for (k = 0; k < NBB && g_blue_threads[k] && g_blue_threads[k] != c; k++) continue;
        if (k == NBB || !(b = c->bb ? c->bb : calloc(1, sizeof *b))) {
            r[3] = 6 /* KERN_RESOURCE_SHORTAGE */;
            break;
        }
        b->id = ga_of(r[3]);
        b->twi = r[4];
        b->bda = ga_of(r[5]);
        b->bttd = ga_of(r[5]) & ~(ga_t)0xfffu;
        b->env = 0;
        b->nomachsc = 0;
        b->rupt = 0;
        c->msr = 0xd030;
        c->bb = b;
        g_blue_threads[k] = c;
        TR(1, "[bluebox] enabled (%d): task %llx, traps %08llx, descriptor %08llx, vectors %08x %08x %08x %08x\n", k,
            (u64)r[3], (u64)r[4], (u64)r[5], BD(TRAPV), BD(SCV), BD(INTV), BD(PENDV));
        r[3] = 0;
        break;
    case 0x6007:
        for (k = 0; k < NBB && !(g_blue_threads[k] && g_blue_threads[k]->bb->id == ga_of(r[3])); k++) continue;
        if (k < NBB) g_blue_threads[k]->bb->env = ga_of(r[4]);
        r[3] = k < NBB ? 0 : 4 /* KERN_INVALID_ARGUMENT */;
        break;
    case 0x7ffa:
        if (!g_blue_threads[0]) break;
        if (g_blue_threads[0] == c)
            interrupt(c, c->bb);
        else {
            g_blue_threads[0]->bb->rupt = 1;
            __sync_synchronize();
            __sync_bool_compare_and_swap(&g_blue_threads[0]->stop, 0, BB_KICK);
        }
        break;
    }
    pthread_mutex_unlock(&g_bblock);
    if (num == 0x6006) {
        bb_gone(c);
        r[3] = 0;
    }
    return 1;
}

void bb_gone(cpu_t *c) { /* disabled, or its thread has ended */
    int k;
    if (!c->bb) return;
    pthread_mutex_lock(&g_bblock);
    for (k = 0; k < NBB; k++)
        if (g_blue_threads[k] == c) g_blue_threads[k] = 0;
    free(c->bb);
    c->bb = 0;
    pthread_mutex_unlock(&g_bblock);
}

/* before an instruction the interpreter does for a Blue Box thread. 0: as in any program; 1: done;
   2: a privileged instruction; 3: not an instruction */
int bb_step(cpu_t *c, u32 insn) {
    bb_t *b = c->bb;
    u32 op = insn >> 26, xo = insn >> 1 & 0x3ff, spr = (insn >> 16 & 31) | (insn >> 6 & 0x3e0);
    if ((op == 3 || (op == 31 && xo == 4)) && c->pc - b->twi <= 64) {
        if (c->pc - b->twi == 64)
            exit_pk(c, b);
        else
            call_pk(c, b, BD(TRAPV));
        return 1;
    }
    if (op == 17) {
        if (c->gpr[0] >= 0xfffffffeu && (b->nomachsc || !BD(INTV))) { /* MkIsBlueTask, MkIsPreemptiveTaskEnv */
            c->cr = (c->cr & ~0x20000000u) | (BD(INTV) ? 0 : 0x20000000u);
            if (c->gpr[0] == 0xfffffffeu) c->gpr[0] = b->env;
            c->pc += 4;
            return 1;
        }
        if (b->nomachsc) {
            c->pc += 4;
            call_pk(c, b, BD(SCV));
            return 1;
        }
        return 0;
    }
    if (!os9_pc(c->pc)) return 0;
    if (op == 1) return 3; /* (a host call only in ppcx's own patches of the libraries) */
    if (op == 19 && xo == 50) return 2; /* rfi */
    if (op != 31) return 0;
    switch (xo) {
    case 83:
    case 146:
    case 210:
    case 242:
    case 306:
    case 566:
    case 595:
    case 659:
    case 370: return 2;
    case 339: return spr == 1 || spr == 8 || spr == 9 || spr == 256 || spr == 268 || spr == 269 ? 0 : 2;
    case 467: return spr == 1 || spr == 8 || spr == 9 || spr == 256 ? 0 : 2;
    case 371: return spr == 268 || spr == 269 ? 0 : 3;
    }
    return 0;
}
