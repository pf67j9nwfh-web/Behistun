/* gexc.c - the guest's Mach exception ports.

   A PowerPC program that sets its own exception ports (crash reporters, Apple's PowerPC Java VM)
   names PowerPC thread-state flavors, which today's kernel refuses, and the 10.6 MIG replies for
   get / swap carry arrays of port descriptors. The calls (libSystem's task_ / thread_
   set_exception_ports, get_exception_ports, swap_exception_ports) are answered here from a table
   of the guest's registrations: set succeeds, get and swap report what was set (merging equal
   entries, as the kernel does). Faults still reach the guest as BSD signals, as on 10.6 when no
   exception server handles them. PPCX_NO_GEXC=1 leaves the calls to the guest's MIG stubs;
   PPCX_GEXCLOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <mach/mach.h>

#define NTYPES 14

typedef struct {
    u32 port, behavior, flavor;
} ent_t;

static ent_t g_task[NTYPES];

static struct {
    u32 thread;
    ent_t e[NTYPES];
} g_threads[256];

static pthread_mutex_t g_gexc_lock = PTHREAD_MUTEX_INITIALIZER;

int gexc_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_GEXC") ? 0 : 1;
    return v;
}

static int gexclog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_GEXCLOG") ? 1 : 0;
    return v;
}

static ent_t *registration_slot(u32 target, int is_task, int create) {
    int i, fr = -1;
    if (is_task) return g_task;
    for (i = 0; i < 256; i++) {
        if (g_threads[i].thread == target) return g_threads[i].e;
        if (!g_threads[i].thread && fr < 0) fr = i;
    }
    if (!create || fr < 0) return 0;
    memset(&g_threads[fr], 0, sizeof g_threads[fr]);
    g_threads[fr].thread = target;
    return g_threads[fr].e;
}

/* a thread has ended: its place is free, and its port's name may come back for another thread */
void gexc_thread_gone(u32 thread) {
    int i;
    pthread_mutex_lock(&g_gexc_lock);
    for (i = 0; i < 256; i++)
        if (thread && g_threads[i].thread == thread) g_threads[i].thread = 0;
    pthread_mutex_unlock(&g_gexc_lock);
}

/* the guest's out arrays from the table */
static u32 report(ent_t *e, u32 mask, ga_t masks, u32 cap, ga_t ports, ga_t behs, ga_t fls) {
    u32 n = 0, x, j;
    for (x = 1; x < NTYPES; x++) {
        if (!(mask & (1u << x))) continue;
        for (j = 0; j < n; j++)
            if (ld32(ports + 4 * j) == e[x].port && ld32(behs + 4 * j) == e[x].behavior &&
                ld32(fls + 4 * j) == e[x].flavor) {
                st32(masks + 4 * j, ld32(masks + 4 * j) | (1u << x));
                break;
            }
        if (j < n) continue;
        if (n >= cap) break;
        st32(masks + 4 * n, 1u << x);
        st32(ports + 4 * n, e[x].port);
        st32(behs + 4 * n, e[x].behavior);
        st32(fls + 4 * n, e[x].flavor);
        n++;
    }
    return n;
}

static void log_call(const char *what, cpu_t *c) {
    if (gexclog())
        fprintf(stderr, "[gexc] %s target %x mask %05x port %x behavior %x flavor %u\n", what, (u32)c->gpr[3],
            (u32)c->gpr[4], (u32)c->gpr[5], (u32)c->gpr[6], (u32)c->gpr[7]);
}

/* set_exception_ports(target, mask, port, behavior, flavor) */
/* (a debugged program's task or thread: the message to it does it, dbg.h) */
int dbg_is_proxy(u32 port);

static void ports_set(cpu_t *c, int is_task) {
    ent_t *e;
    u32 x;
    if (dbg_is_proxy(c->gpr[3])) return;
    pthread_mutex_lock(&g_gexc_lock);
    if ((e = registration_slot(c->gpr[3], is_task, 1)))
        for (x = 1; x < NTYPES; x++)
            if (c->gpr[4] & (1u << x)) {
                e[x].port = c->gpr[5];
                e[x].behavior = c->gpr[6];
                e[x].flavor = c->gpr[7];
            }
    pthread_mutex_unlock(&g_gexc_lock);
    log_call(is_task ? "task_set_exception_ports" : "thread_set_exception_ports", c);
    hook_skip(e ? 0 : 6 /* KERN_RESOURCE_SHORTAGE */);
}

void gexc_fix_thr_set(cpu_t *c) {
    ports_set(c, 0);
}

void gexc_fix_task_set(cpu_t *c) {
    ports_set(c, 1);
}

/* get_exception_ports(target, mask, masks, masksCnt, handlers, behaviors, flavors) */
static void ports_get(cpu_t *c, int is_task) {
    ent_t *e, none[NTYPES];
    u32 n;
    reg_t *R = c->gpr;
    if (dbg_is_proxy(R[3])) return;
    if (!R[5] || !R[6] || !R[7] || !R[8] || !R[9] || !mem_mapped(R[6], 4)) {
        hook_skip(4 /* KERN_INVALID_ARGUMENT */);
        return;
    }
    memset(none, 0, sizeof none);
    pthread_mutex_lock(&g_gexc_lock);
    e = registration_slot(R[3], is_task, 0);
    n = report(e ? e : none, R[4], ga_of(R[5]), ld32(R[6]), ga_of(R[7]), ga_of(R[8]), ga_of(R[9]));
    pthread_mutex_unlock(&g_gexc_lock);
    st32(R[6], n);
    hook_skip(0);
}

void gexc_fix_thr_get(cpu_t *c) {
    ports_get(c, 0);
}

void gexc_fix_task_get(cpu_t *c) {
    ports_get(c, 1);
}

/* swap_exception_ports(target, mask, port, behavior, flavor, masks, masksCnt, old_handlers, old_behaviors (stack),
 * old_flavors (stack)) */
static void ports_swap(cpu_t *c, int is_task) {
    /* (the linkage area: 6 words; arguments 9 and 10) */
    ent_t *e, none[NTYPES];
    u32 n, x;
    reg_t *R = c->gpr;
    ga_t ob = ldp(R[1] + 14 * WSZ), of = ldp(R[1] + 15 * WSZ);
    if (dbg_is_proxy(R[3])) return;
    memset(none, 0, sizeof none);
    pthread_mutex_lock(&g_gexc_lock);
    e = registration_slot(R[3], is_task, 1);
    if (R[8] && R[9] && R[10] && ob && of && mem_mapped(R[9], 4)) {
        n = report(e ? e : none, R[4], ga_of(R[8]), ld32(R[9]), ga_of(R[10]), ob, of);
        st32(R[9], n);
    }
    if (e)
        for (x = 1; x < NTYPES; x++)
            if (R[4] & (1u << x)) {
                e[x].port = R[5];
                e[x].behavior = R[6];
                e[x].flavor = R[7];
            }
    pthread_mutex_unlock(&g_gexc_lock);
    log_call(is_task ? "task_swap_exception_ports" : "thread_swap_exception_ports", c);
    hook_skip(0);
}

void gexc_fix_thr_swap(cpu_t *c) {
    ports_swap(c, 0);
}

void gexc_fix_task_swap(cpu_t *c) {
    ports_swap(c, 1);
}

/* A fault of the guest's own (cpu.c) goes first to the exception port the guest registered for it, as 10.6's
   kernel sent it: Apple's PowerPC Java VM catches EXC_BAD_ACCESS on its own port and turns a null dereference
   into a NullPointerException (thread_get_state, thread_set_state of the faulting thread to its handler, a
   KERN_SUCCESS reply) - the fault had ended the VM. The message is the kernel's exception_raise (or, with
   MACH_EXCEPTION_CODES, mach_exception_raise): ports in host order, the body big-endian for the guest's MIG
   server. EXCEPTION_DEFAULT, and EXCEPTION_STATE_IDENTITY with PPC_THREAD_STATE (the Classic Environment: the
   state goes with the message and comes back in the reply).
   0: the guest handled it (resume with the thread's state, maybe changed); -1: not (a signal, or the end).
   PPCX_NO_GEXCRAISE=1: faults go to signals as before. */

static u32 load_be32(const u8 *p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static void store_be32(u8 *p, u32 v) {
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}
#ifdef PPCX64
#define ST_WORDS 76

static void wbe64(u8 *p, u64 v) {
    store_be32(p, (u32)(v >> 32));
    store_be32(p + 4, (u32)v);
}

static u64 rbe64(const u8 *p) {
    return (u64)load_be32(p) << 32 | load_be32(p + 4);
}
#else
#define ST_WORDS 40
#endif
int gexc_to(cpu_t *c, u32 port, u32 behavior, u32 flavor, u32 th, u32 ta, int exc, u64 code0, u64 code1);

int gexc_raise(cpu_t *c, int exc, u64 code0, u64 code1) {
    ent_t e = {0, 0, 0}, *t;
    int r;
    int dbg_raise(cpu_t *, int, u64, u64, int *);
    if (dbg_raise(c, exc, code0, code1, 0) == 0) return 0; /* the debugger first (dbg.h) */
    if (!gexc_on() || getenv("PPCX_NO_GEXCRAISE") || exc <= 0 || exc >= NTYPES) return -1;
    pthread_mutex_lock(&g_gexc_lock);
    if ((t = registration_slot(c->thread_port, 0, 0)) && t[exc].port)
        e = t[exc];
    else if (g_task[exc].port)
        e = g_task[exc];
    pthread_mutex_unlock(&g_gexc_lock);
    c->exc_wait = 1;
    c->insc++;
    r = gexc_to(c, e.port, e.behavior, e.flavor, c->thread_port, mach_task_self(), exc, code0, code1);
    c->insc--;
    c->exc_wait = 0;
    return r;
}

/* the message to that port and its answer (c 0: from a debugged program's, by dbg.h: no state, no time limit) */
int gexc_to(cpu_t *c, u32 port, u32 behavior, u32 flavor, u32 th, u32 ta, int exc, u64 code0, u64 code1) {
    ent_t e = {port, behavior, flavor};
    int mach_codes, k;
    kern_return_t kr;

    struct {
        mach_msg_header_t h;
        mach_msg_body_t b;
        mach_msg_port_descriptor_t th, ta;
        u8 body[8 + 4 + 4 + 16 + 8 + 304];
    } m;

    union {
        mach_msg_header_t h;
        u8 raw[768];
    } r;

    mach_port_t reply;
    u32 pc0 = c ? c->pc : 0, len;
    int state;
    state = c && (e.behavior & 0xff) == 3 /* EXCEPTION_STATE_IDENTITY */ &&
            e.flavor == (WSZ == 8 ? 5 : 1) /* PPC_THREAD_STATE(64) */;
    if (!e.port || ((e.behavior & 0xff) != 1 /* EXCEPTION_DEFAULT */ && !state)) return -1;
    mach_codes = (e.behavior & 0x80000000u) != 0;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply)) return -1;
    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
    m.h.msgh_remote_port = e.port;
    m.h.msgh_local_port = reply;
    m.h.msgh_id = (mach_codes ? 2405 : 2401) + (state ? 2 : 0);
    m.b.msgh_descriptor_count = 2;
    m.th.name = th;
    m.th.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.th.type = MACH_MSG_PORT_DESCRIPTOR;
    m.ta.name = ta;
    m.ta.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.ta.type = MACH_MSG_PORT_DESCRIPTOR;
    /* NDR record of a big-endian sender: all zero */
    store_be32(m.body + 8, (u32)exc);
    store_be32(m.body + 12, 2);
    if (mach_codes) {
        store_be32(m.body + 16, (u32)(code0 >> 32));
        store_be32(m.body + 20, (u32)code0);
        store_be32(m.body + 24, (u32)(code1 >> 32));
        store_be32(m.body + 28, (u32)code1);
    } else {
        store_be32(m.body + 16, (u32)code0);
        store_be32(m.body + 20, (u32)code1);
    }
    len = mach_codes ? 32 : 24;
    if (state) { /* flavor, count, srr0 srr1 r0-r31 cr xer lr ctr mq vrsave */
        u8 *p = m.body + len;
        store_be32(p, e.flavor);
        store_be32(p + 4, ST_WORDS);
        p += 8;
        len += 8 + 4 * ST_WORDS;
#ifdef PPCX64
        wbe64(p, canon(c->pc));
        wbe64(p + 8, 0x800000000000d030ull | c->exc_srr1);
        for (k = 0; k < 32; k++) wbe64(p + 16 + 8 * k, c->gpr[k]);
        store_be32(p + 272, c->cr);
        wbe64(p + 276, c->xer);
        wbe64(p + 284, c->lr);
        wbe64(p + 292, c->ctr);
        store_be32(p + 300, c->vrsave);
#else
        store_be32(p, c->pc);
        store_be32(p + 4, (c->bb ? c->msr : 0xd030) | c->exc_srr1);
        for (k = 0; k < 32; k++) store_be32(p + 8 + 4 * k, c->gpr[k]);
        store_be32(p + 136, c->cr);
        store_be32(p + 140, c->xer);
        store_be32(p + 144, c->lr);
        store_be32(p + 148, c->ctr);
        store_be32(p + 152, 0);
        store_be32(p + 156, c->vrsave);
#endif
    }
    m.h.msgh_size = (mach_msg_size_t)(offsetof(__typeof__(m), body) + len);
    kr = mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    /* (a server that never answers: a signal after 30 s) */
    if (!kr) {
        memset(&r, 0, sizeof r);
        kr = mach_msg(
            &r.h, MACH_RCV_MSG | (c ? MACH_RCV_TIMEOUT : 0), 0, sizeof r, reply, c ? 30000 : 0, MACH_PORT_NULL);
    }
    mach_port_mod_refs(mach_task_self(), reply, MACH_PORT_RIGHT_RECEIVE, -1);
    if (kr) {
        if (gexclog()) fprintf(stderr, "[gexc] exception %d to port %x: mach_msg %#x\n", exc, e.port, kr);
        return -1;
    }
    {
        u8 *p = r.raw + sizeof(mach_msg_header_t) + 8;
        u32 be = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
        u32 le;
        memcpy(&le, p, 4);
        k = r.h.msgh_size >= sizeof(mach_msg_header_t) + 12 && (be == 0 || le == 0) ? 0 : -1;
        /* RetCode, flavor, count, the new state */
        if (!k && state && r.h.msgh_size >= sizeof(mach_msg_header_t) + 20 + 4 * ST_WORDS &&
            load_be32(p + 8) == ST_WORDS) {
            int i;
            p += 12;
#ifdef PPCX64
            c->pc = load_be32(p + 4);
            for (i = 0; i < 32; i++) c->gpr[i] = rbe64(p + 16 + 8 * i);
            c->cr = load_be32(p + 272);
            c->xer = load_be32(p + 280);
            c->lr = rbe64(p + 284);
            c->ctr = rbe64(p + 292);
            c->vrsave = load_be32(p + 300);
#else
            c->pc = load_be32(p);
            c->msr = load_be32(p + 4) & 0xffff;
            for (i = 0; i < 32; i++) c->gpr[i] = load_be32(p + 8 + 4 * i);
            c->cr = load_be32(p + 136);
            c->xer = load_be32(p + 140);
            c->lr = load_be32(p + 144);
            c->ctr = load_be32(p + 148);
            c->vrsave = load_be32(p + 156);
#endif
        }
        if (gexclog()) {
            u32 q;
            fprintf(stderr, "[gexc] reply (%u bytes):", r.h.msgh_size);
            for (q = 0; q < r.h.msgh_size && q < 64; q += 4)
                fprintf(stderr, " %02x%02x%02x%02x", r.raw[q], r.raw[q + 1], r.raw[q + 2], r.raw[q + 3]);
            fprintf(stderr, "\n");
        }
        if (gexclog())
            fprintf(stderr,
                "[gexc] exception %d (codes %#llx %#llx) at %08x to port %x: reply %d, RetCode %#x -> %s, pc now %08x\n",
                exc, (unsigned long long)code0, (unsigned long long)code1, pc0, e.port, r.h.msgh_id, be,
                k ? "not handled" : "handled", c ? c->pc : 0);
    }
    return k;
}
