/* gexc.c - the guest's Mach exception ports (ppcx's port of liboah's oah_gexc.h).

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

#define NTYPES 14
typedef struct { u32 port, behavior, flavor; } ent_t;
static ent_t g_task[NTYPES];
static struct { u32 thread; ent_t e[NTYPES]; } g_threads[256];
static pthread_mutex_t g_gexc_lock = PTHREAD_MUTEX_INITIALIZER;
int gexc_on(void) { static int v = -1; if (v < 0) v = getenv("PPCX_NO_GEXC") ? 0 : 1; return v; }
static int gexclog(void) { static int v = -1; if (v < 0) v = getenv("PPCX_GEXCLOG") ? 1 : 0; return v; }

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
/* the guest's out arrays from the table */
static u32 report(ent_t *e, u32 mask, u32 masks, u32 cap, u32 ports, u32 behs, u32 fls) {
    u32 n = 0, x, j;
    for (x = 1; x < NTYPES; x++) {
        if (!(mask & (1u << x))) continue;
        for (j = 0; j < n; j++)
            if (ld32(ports + 4 * j) == e[x].port && ld32(behs + 4 * j) == e[x].behavior && ld32(fls + 4 * j) == e[x].flavor) {
                st32(masks + 4 * j, ld32(masks + 4 * j) | (1u << x));
                break;
            }
        if (j < n) continue;
        if (n >= cap) break;
        st32(masks + 4 * n, 1u << x); st32(ports + 4 * n, e[x].port); st32(behs + 4 * n, e[x].behavior); st32(fls + 4 * n, e[x].flavor);
        n++;
    }
    return n;
}
static void log_call(const char *what, cpu_t *c) {
    if (gexclog()) fprintf(stderr, "[gexc] %s target %x mask %05x port %x behavior %x flavor %u\n", what, c->gpr[3], c->gpr[4], c->gpr[5], c->gpr[6], c->gpr[7]);
}
/* set_exception_ports(target, mask, port, behavior, flavor) */
static void ports_set(cpu_t *c, int is_task) {
    ent_t *e; u32 x;
    pthread_mutex_lock(&g_gexc_lock);
    if ((e = registration_slot(c->gpr[3], is_task, 1))) for (x = 1; x < NTYPES; x++) if (c->gpr[4] & (1u << x)) { e[x].port = c->gpr[5]; e[x].behavior = c->gpr[6]; e[x].flavor = c->gpr[7]; }
    pthread_mutex_unlock(&g_gexc_lock);
    log_call(is_task ? "task_set_exception_ports" : "thread_set_exception_ports", c);
    hook_skip(e ? 0 : 6 /* KERN_RESOURCE_SHORTAGE */);
}
void gexc_fix_thr_set(cpu_t *c) { ports_set(c, 0); }
void gexc_fix_task_set(cpu_t *c) { ports_set(c, 1); }
/* get_exception_ports(target, mask, masks, masksCnt, handlers, behaviors, flavors) */
static void ports_get(cpu_t *c, int is_task) {
    ent_t *e, none[NTYPES]; u32 n, *R = c->gpr;
    if (!R[5] || !R[6] || !R[7] || !R[8] || !R[9] || !mem_mapped(R[6], 4)) { hook_skip(4 /* KERN_INVALID_ARGUMENT */); return; }
    memset(none, 0, sizeof none);
    pthread_mutex_lock(&g_gexc_lock);
    e = registration_slot(R[3], is_task, 0);
    n = report(e ? e : none, R[4], R[5], ld32(R[6]), R[7], R[8], R[9]);
    pthread_mutex_unlock(&g_gexc_lock);
    st32(R[6], n);
    hook_skip(0);
}
void gexc_fix_thr_get(cpu_t *c) { ports_get(c, 0); }
void gexc_fix_task_get(cpu_t *c) { ports_get(c, 1); }
/* swap_exception_ports(target, mask, port, behavior, flavor, masks, masksCnt, old_handlers, old_behaviors (stack), old_flavors (stack)) */
static void ports_swap(cpu_t *c, int is_task) {
    ent_t *e, none[NTYPES]; u32 n, x, *R = c->gpr, ob = ld32(R[1] + 56), of = ld32(R[1] + 60);
    memset(none, 0, sizeof none);
    pthread_mutex_lock(&g_gexc_lock);
    e = registration_slot(R[3], is_task, 1);
    if (R[8] && R[9] && R[10] && ob && of && mem_mapped(R[9], 4)) { n = report(e ? e : none, R[4], R[8], ld32(R[9]), R[10], ob, of); st32(R[9], n); }
    if (e) for (x = 1; x < NTYPES; x++) if (R[4] & (1u << x)) { e[x].port = R[5]; e[x].behavior = R[6]; e[x].flavor = R[7]; }
    pthread_mutex_unlock(&g_gexc_lock);
    log_call(is_task ? "task_swap_exception_ports" : "thread_swap_exception_ports", c);
    hook_skip(0);
}
void gexc_fix_thr_swap(cpu_t *c) { ports_swap(c, 0); }
void gexc_fix_task_swap(cpu_t *c) { ports_swap(c, 1); }

/* A fault of the guest's own (cpu.c) goes first to the exception port the guest registered for it, as 10.6's
   kernel sent it: Apple's PowerPC Java VM catches EXC_BAD_ACCESS on its own port and turns a null dereference
   into a NullPointerException (thread_get_state, thread_set_state of the faulting thread to its handler, a
   KERN_SUCCESS reply) - the fault had ended the VM. The message is the kernel's exception_raise (or, with
   MACH_EXCEPTION_CODES, mach_exception_raise): ports in host order, the body big-endian for the guest's MIG
   server. EXCEPTION_DEFAULT, and EXCEPTION_STATE_IDENTITY with PPC_THREAD_STATE (the Classic Environment: the
   state goes with the message and comes back in the reply).
   0: the guest handled it (resume with the thread's state, maybe changed); -1: not (a signal, or the end).
   PPCX_NO_GEXCRAISE=1: faults go to signals as before. */
#include <mach/mach.h>
static u32 rbe(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void wbe(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
int gexc_raise(cpu_t *c, int exc, u64 code0, u64 code1) {
    ent_t e = { 0, 0, 0 }, *t; int mach_codes, k; kern_return_t kr;
    struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_port_descriptor_t th, ta; u8 body[8 + 4 + 4 + 16 + 8 + 160]; } m;
    union { mach_msg_header_t h; u8 raw[512]; } r;
    mach_port_t reply; u32 pc0 = c->pc, len; int state;
    if (!gexc_on() || getenv("PPCX_NO_GEXCRAISE") || exc <= 0 || exc >= NTYPES) return -1;
    pthread_mutex_lock(&g_gexc_lock);
    if ((t = registration_slot(c->thread_port, 0, 0)) && t[exc].port) e = t[exc];
    else if (g_task[exc].port) e = g_task[exc];
    pthread_mutex_unlock(&g_gexc_lock);
    state = (e.behavior & 0xff) == 3 /* EXCEPTION_STATE_IDENTITY */ && e.flavor == 1 /* PPC_THREAD_STATE */;
    if (!e.port || ((e.behavior & 0xff) != 1 /* EXCEPTION_DEFAULT */ && !state)) return -1;
    mach_codes = (e.behavior & 0x80000000u) != 0;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply)) return -1;
    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
    m.h.msgh_remote_port = e.port; m.h.msgh_local_port = reply; m.h.msgh_id = (mach_codes ? 2405 : 2401) + (state ? 2 : 0);
    m.b.msgh_descriptor_count = 2;
    m.th.name = c->thread_port; m.th.disposition = MACH_MSG_TYPE_COPY_SEND; m.th.type = MACH_MSG_PORT_DESCRIPTOR;
    m.ta.name = mach_task_self(); m.ta.disposition = MACH_MSG_TYPE_COPY_SEND; m.ta.type = MACH_MSG_PORT_DESCRIPTOR;
    /* NDR record of a big-endian sender: all zero */
    wbe(m.body + 8, (u32)exc); wbe(m.body + 12, 2);
    if (mach_codes) { wbe(m.body + 16, (u32)(code0 >> 32)); wbe(m.body + 20, (u32)code0); wbe(m.body + 24, (u32)(code1 >> 32)); wbe(m.body + 28, (u32)code1); }
    else { wbe(m.body + 16, (u32)code0); wbe(m.body + 20, (u32)code1); }
    len = mach_codes ? 32 : 24;
    if (state) {                                   /* flavor, count, srr0 srr1 r0-r31 cr xer lr ctr mq vrsave */
        u8 *p = m.body + len; wbe(p, 1); wbe(p + 4, 40); p += 8; len += 168;
        wbe(p, c->pc); wbe(p + 4, (c->bb ? c->msr : 0xd030) | c->exc_srr1); for (k = 0; k < 32; k++) wbe(p + 8 + 4 * k, c->gpr[k]);
        wbe(p + 136, c->cr); wbe(p + 140, c->xer); wbe(p + 144, c->lr); wbe(p + 148, c->ctr); wbe(p + 152, 0); wbe(p + 156, c->vrsave);
    }
    m.h.msgh_size = (mach_msg_size_t)(offsetof(__typeof__(m), body) + len);
    c->exc_wait = 1; c->insc++;
    kr = mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    if (!kr) { memset(&r, 0, sizeof r); kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof r, reply, 30000, MACH_PORT_NULL); }   /* (a server that never answers: a signal after 30 s) */
    c->insc--; c->exc_wait = 0;
    mach_port_mod_refs(mach_task_self(), reply, MACH_PORT_RIGHT_RECEIVE, -1);
    if (kr) { if (gexclog()) fprintf(stderr, "[gexc] exception %d to port %x: mach_msg %#x\n", exc, e.port, kr); return -1; }
    {   u8 *p = r.raw + sizeof(mach_msg_header_t) + 8; u32 be = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; u32 le; memcpy(&le, p, 4);
        k = r.h.msgh_size >= sizeof(mach_msg_header_t) + 12 && (be == 0 || le == 0) ? 0 : -1;
        if (!k && state && r.h.msgh_size >= sizeof(mach_msg_header_t) + 20 + 160 && rbe(p + 8) == 40) {   /* RetCode, flavor, count, the new state */
            int i; p += 12;
            c->pc = rbe(p); c->msr = rbe(p + 4) & 0xffff; for (i = 0; i < 32; i++) c->gpr[i] = rbe(p + 8 + 4 * i);
            c->cr = rbe(p + 136); c->xer = rbe(p + 140); c->lr = rbe(p + 144); c->ctr = rbe(p + 148); c->vrsave = rbe(p + 156);
        }
        if (gexclog()) { u32 q; fprintf(stderr, "[gexc] reply (%u bytes):", r.h.msgh_size); for (q = 0; q < r.h.msgh_size && q < 64; q += 4) fprintf(stderr, " %02x%02x%02x%02x", r.raw[q], r.raw[q + 1], r.raw[q + 2], r.raw[q + 3]); fprintf(stderr, "\n"); }
        if (gexclog()) fprintf(stderr, "[gexc] exception %d (codes %#llx %#llx) at %08x to port %x: reply %d, RetCode %#x -> %s, pc now %08x\n", exc,
                               (unsigned long long)code0, (unsigned long long)code1, pc0, e.port, r.h.msgh_id, be, k ? "not handled" : "handled", c->pc); }
    return k;
}
