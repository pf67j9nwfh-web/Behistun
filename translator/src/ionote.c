/* ionote.c - IOKit notifications for the guest: power (sleep and wake), devices that arrive or go away, and general
   interest in a device.

   The guest's own requests cannot work (the kernel's messages hold host pointers), so these were accepted and nothing
   ever came: a program did not learn that the Mac went to sleep (NSWorkspaceWillSleepNotification among it), or that a
   USB device was plugged in after it had looked. Here the request is made natively, on a thread of ours with its own
   run loop, and each notification is sent on to the Mach port of the guest's IONotificationPort as the kernel's message
   looked on 10.5 and 10.6 (msgh_id 53). The guest's run loop source, or its own mach_msg loop and
   IODispatchCalloutFromMessage, calls the callback, on the thread it chose.

   Sleep waits for the guest's IOAllowPowerChange, at most 5 s. The iterator of a matching notification is the native
   one: the guest empties it, and so arms it, itself. PPCX_NO_IONOTE=1: as before, nothing comes. PPCX_IONOTELOG=1 logs.
   PPCX_POWERTEST=1: a pretended sleep and wake follow each registration (tests/ppc/pwrq). */
#include "ppcx.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>

int ion_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_IONOTE");
    return v;
}

static int ion_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_IONOTELOG") != 0;
    return v;
}

#define NLOG(...)                                    \
    do {                                             \
        if (ion_log()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

/* ---- our thread ---- */
static IONotificationPortRef g_host_port;
static CFRunLoopRef g_note_loop;
static dispatch_semaphore_t g_note_loop_up;

static void *note_thread(void *a) {
    (void)a;
    pthread_setname_np("ppcx IOKit notifications");
    g_note_loop = CFRunLoopGetCurrent();
    CFRunLoopAddSource(g_note_loop, IONotificationPortGetRunLoopSource(g_host_port), kCFRunLoopDefaultMode);
    dispatch_semaphore_signal(g_note_loop_up);
    for (;;) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1e9, false);
    return 0;
}

static void note_start(void *a) {
    pthread_t t;
    (void)a;
    g_note_loop_up = dispatch_semaphore_create(0);
    if ((g_host_port = IONotificationPortCreate(MACH_PORT_NULL)) && !pthread_create(&t, 0, note_thread, 0)) {
        pthread_detach(t);
        dispatch_semaphore_wait(g_note_loop_up, DISPATCH_TIME_FOREVER);
    }
}

static IONotificationPortRef note_port(void) {
    static dispatch_once_t once;
    dispatch_once_f(&once, 0, note_start);
    return g_note_loop ? g_host_port : 0;
}

/* ---- the guest's side ---- */
/* (never freed: a message may still name it) */
typedef struct {
    ga_t gport;
    mach_port_t mport;
    reg_t fn, ref;
    int live;
    ga_t pnot;
} gnote_t;

static pthread_mutex_t g_note_lock = PTHREAD_MUTEX_INITIALIZER;
static gnote_t *g_notes[512];

/* Notes a notification the guest asks IOKit for: the Mach port of its notification port gport, its callback fn and
   ref. 0: no port, or no room. */
static gnote_t *note_new(cpu_t *c, ga_t gport, reg_t fn, reg_t ref) {
    static u32 getp;
    gnote_t *n;
    ga_t a[1] = {gport};
    int i;
    if (!gport || !fn) return 0;
    if (!getp) getp = guest_sym("IOKit", "_IONotificationPortGetMachPort");
    if (!getp || !(n = calloc(1, sizeof *n))) return 0;
    n->gport = gport;
    n->mport = guest_call(c, getp, 1, a);
    n->fn = fn;
    n->ref = ref;
    n->live = 1;
    if (!n->mport) {
        free(n);
        return 0;
    }
    pthread_mutex_lock(&g_note_lock);
    for (i = 0; i < 512 && g_notes[i] && g_notes[i]->live; i++);
    if (i < 512)
        g_notes[i] = n;
    else
        n->live = 0;
    pthread_mutex_unlock(&g_note_lock);
    if (i == 512) {
        free(n);
        return 0;
    }
    return n;
}

static void put32(u8 **p, u32 v) {
    v = __builtin_bswap32(v);
    memcpy(*p, &v, 4);
    *p += 4;
}

static void putreg(u8 **p, u64 v) {
    if (WSZ == 8) put32(p, (u32)(v >> 32));
    put32(p, (u32)v);
}

/* one message: OSNotificationHeader { size, type, reference[8] }, then for an interest { message, argument }; the
   service in a port descriptor (interest), or the iterator as the sender (matching) */
static void note_send(gnote_t *n, u32 type, mach_port_t service, mach_port_t iter, u32 msg, u64 arg) {
    struct {
        mach_msg_header_t h;
        u8 b[160];
    } m;

    u8 *p = m.b, *q;
    int k;
    kern_return_t kr = 0;
    memset(&m, 0, sizeof m);
    if (!n->live) return;
    m.h.msgh_remote_port = n->mport;
    m.h.msgh_id = 53;
    m.h.msgh_local_port = iter;
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, iter ? MACH_MSG_TYPE_COPY_SEND : 0);
    if (service) {
        mach_msg_port_descriptor_t d;
        mach_msg_body_t b = {1};
        memset(&d, 0, sizeof d);
        d.name = service;
        d.disposition = MACH_MSG_TYPE_COPY_SEND;
        d.type = MACH_MSG_PORT_DESCRIPTOR;
        m.h.msgh_bits |= MACH_MSGH_BITS_COMPLEX;
        memcpy(p, &b, sizeof b);
        memcpy(p + sizeof b, &d, sizeof d);
        p += sizeof b + sizeof d;
    }
    q = p;
    put32(&p, type == 160 ? 4 + WSZ : 0);
    put32(&p, type);
    putreg(&p, n->mport);
    putreg(&p, n->fn);
    putreg(&p, n->ref);
    for (k = 3; k < 8; k++) putreg(&p, 0);
    (void)q;
    if (type == 160) {
        put32(&p, msg);
        putreg(&p, arg);
    }
    m.h.msgh_size = (mach_msg_size_t)(p - (u8 *)&m);
    kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, m.h.msgh_size, 0, 0, 0, 0);
    if (kr) mach_msg_destroy(&m.h);
    NLOG("[ionote] type %u message %#x (service %#x, iterator %#x) to port %#x -> %#x\n", type, msg, service, iter,
        n->mport, kr);
    if (kr && service) note_send(n, type, 0, iter, msg, arg); /* (a service that is gone already) */
}

/* IONotificationPortDestroy(port): nothing more to a port name that may be used again */
void ion_fix_portdestroy(cpu_t *c) {
    int i;
    pthread_mutex_lock(&g_note_lock);
    for (i = 0; i < 512; i++)
        if (g_notes[i] && g_notes[i]->live && g_notes[i]->gport == ga_of(c->gpr[3])) g_notes[i]->live = 0;
    pthread_mutex_unlock(&g_note_lock);
}

/* ---- arrivals and removals ---- */
static u32 match_type(const char *t) {
    return strstr(t, "Terminate") ? 102 : strstr(t, "Publish") ? 100 : 101;
}

typedef struct {
    gnote_t *n;
    u32 type;
} match_t;

static void match_cb(void *ctx, io_iterator_t it) {
    match_t *m = ctx;
    note_send(m->n, m->type, 0, it, 0, 0);
}

/* the native request; dict is consumed. 0: not possible, the caller answers as before (dict not consumed) */
int ion_match(cpu_t *c, ga_t gport, const char *type, CFDictionaryRef dict, reg_t fn, reg_t ref, io_iterator_t *it,
    kern_return_t *kr) {
    IONotificationPortRef np;
    gnote_t *n;
    match_t *m;
    io_name_t ty;
    if (!ion_on() || !(np = note_port()) || !(n = note_new(c, gport, fn, ref))) return 0;
    if (!(m = malloc(sizeof *m))) {
        n->live = 0;
        return 0;
    }
    m->n = n;
    m->type = match_type(type);
    memset(ty, 0, sizeof ty);
    strlcpy(ty, type, sizeof ty);
    *it = 0;
    *kr = IOServiceAddMatchingNotification(np, ty, dict, match_cb, m, it);
    if (*kr) n->live = 0;
    return 1;
}

/* ---- interest in a service ---- */
static void interest_cb(void *ctx, io_service_t s, natural_t msg, void *arg) {
    note_send(ctx, 160, s, 0, msg, (u64)(uintptr_t)arg);
}

int ion_interest(
    cpu_t *c, ga_t gport, io_service_t s, const char *type, reg_t fn, reg_t ref, io_object_t *obj, kern_return_t *kr) {
    IONotificationPortRef np;
    gnote_t *n;
    io_name_t ty;
    if (!ion_on() || !(np = note_port()) || !(n = note_new(c, gport, fn, ref))) return 0;
    memset(ty, 0, sizeof ty);
    strlcpy(ty, type, sizeof ty);
    *obj = 0;
    *kr = IOServiceAddInterestNotification(np, s, ty, interest_cb, n, obj);
    if (*kr) n->live = 0;
    NLOG("[ionote] interest %s in %#x -> %#x\n", type, s, *kr);
    return 1;
}

/* ---- power ---- */
static io_connect_t g_root;
static gnote_t *g_power_notes[32];
static long g_pw_id;
static int g_pw_msg, g_pw_wait, g_pw_fake;
static u32 g_pw_seq;

static void power_answer(int cancel) { /* g_note_lock held: what the kernel waits for */
    long id = g_pw_id;
    int m = g_pw_msg, fake = g_pw_fake;
    if (!g_pw_msg) return;
    g_pw_msg = 0;
    g_pw_wait = 0;
    NLOG("[ionote] power change %#x %s\n", m, cancel ? "refused" : "allowed");
    if (fake) return;
    if (cancel && m == (int)kIOMessageCanSystemSleep)
        IOCancelPowerChange(g_root, id);
    else
        IOAllowPowerChange(g_root, id);
}

static void power_late(void *seq) { /* a program that does not answer does not keep the Mac awake */
    pthread_mutex_lock(&g_note_lock);
    if (g_pw_seq == (u32)(uintptr_t)seq) power_answer(0);
    pthread_mutex_unlock(&g_note_lock);
}

static void power_send(natural_t msg, void *arg, int fake) {
    gnote_t *to[32];
    int i, k = 0, asks = msg == kIOMessageCanSystemSleep || msg == kIOMessageSystemWillSleep;
    pthread_mutex_lock(&g_note_lock);
    for (i = 0; i < 32; i++)
        if (g_power_notes[i] && g_power_notes[i]->live) to[k++] = g_power_notes[i];
    if (asks) {
        power_answer(0);
        g_pw_id = (long)arg;
        g_pw_msg = (int)msg;
        g_pw_wait = k;
        g_pw_fake = fake;
        g_pw_seq++;
        if (!k)
            power_answer(0);
        else
            dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_global_queue(0, 0),
                (void *)(uintptr_t)g_pw_seq, power_late);
    }
    pthread_mutex_unlock(&g_note_lock);
    NLOG("[ionote] power message %#x to %d\n", msg, k);
    for (i = 0; i < k; i++) note_send(to[i], 160, 0, 0, msg, (u32)(uintptr_t)arg);
}

static void power_cb(void *ctx, io_service_t s, natural_t msg, void *arg) {
    (void)ctx;
    (void)s;
    power_send(msg, arg, 0);
}

static void power_test(void *a) {
    (void)a;
    power_send(kIOMessageCanSystemSleep, (void *)0x1234, 1);
    usleep(300000);
    power_send(kIOMessageSystemWillSleep, (void *)0x1235, 1);
    usleep(300000);
    power_send(kIOMessageSystemWillPowerOn, 0, 1);
    usleep(100000);
    power_send(kIOMessageSystemHasPoweredOn, 0, 1);
}

static void power_reg(void *a) {
    IONotificationPortRef p = 0;
    io_object_t n = 0;
    (void)a;
    if (note_port()) {
        g_root = IORegisterForSystemPower(0, &p, power_cb, &n);
        if (g_root && p)
            CFRunLoopAddSource(g_note_loop, IONotificationPortGetRunLoopSource(p), kCFRunLoopDefaultMode),
                CFRunLoopWakeUp(g_note_loop);
    }
}

/* a guest registration; pnot (its notifier variable) names it for IODeregisterForSystemPower */
int ion_power(cpu_t *c, ga_t gport, reg_t fn, reg_t ref, ga_t pnot) {
    static dispatch_once_t once;
    gnote_t *n;
    int i;
    if (!ion_on() || !(n = note_new(c, gport, fn, ref))) return 0;
    n->pnot = pnot;
    pthread_mutex_lock(&g_note_lock);
    for (i = 0; i < 32 && g_power_notes[i] && g_power_notes[i]->live; i++);
    if (i < 32) g_power_notes[i] = n;
    pthread_mutex_unlock(&g_note_lock);
    if (i == 32) {
        n->live = 0;
        return 0;
    }
    dispatch_once_f(&once, 0, power_reg);
    if (getenv("PPCX_POWERTEST"))
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 700 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), 0, power_test);
    return 1;
}

static void power_reply(cpu_t *c, int cancel) {
    long id = (long)(u32)c->gpr[4];
    int hit = 0;
    pthread_mutex_lock(&g_note_lock);
    if (g_pw_msg && (u32)g_pw_id == (u32)id) {
        hit = 1;
        if (cancel)
            power_answer(1);
        else if (--g_pw_wait <= 0)
            power_answer(0);
    }
    pthread_mutex_unlock(&g_note_lock);
    NLOG("[ionote] %s(%#lx)%s\n", cancel ? "IOCancelPowerChange" : "IOAllowPowerChange", id,
        hit ? "" : ": nothing waits for it");
    hook_skip(0);
}

void ion_fix_allow(cpu_t *c) {
    power_reply(c, 0);
}

void ion_fix_cancel(cpu_t *c) {
    power_reply(c, 1);
}

void ion_fix_dereg(cpu_t *c) { /* IODeregisterForSystemPower(io_object_t *notifier) */
    int i;
    pthread_mutex_lock(&g_note_lock);
    for (i = 0; i < 32; i++)
        if (g_power_notes[i] && g_power_notes[i]->live && g_power_notes[i]->pnot == ga_of(c->gpr[3]))
            g_power_notes[i]->live = 0;
    pthread_mutex_unlock(&g_note_lock);
    hook_skip(0);
}
