/* nbroker.c: the per-PID bootstrap name broker (liboah's oah_nb_*, liboah_mojave.c).
   10.6 CoreFoundation registers a message port per process with bootstrap_register2(...,
   BOOTSTRAP_PER_PID_SERVICE) ("com.apple.CFPasteboardClient", "WakeUpProcessPort"), and pboard finds a
   client's port with look_up2(name, pid). Today's launchd refuses those registrations (1100), and
   without a per-process namespace a second PowerPC process could not register the same names: pboard
   could not reach the app that owns a promise, and CFPasteboardCreate trapped in the second app.
   The broker keeps (pid, name) -> port in the pboard agent (OAH_NAMEBROKER=1 in its plist; Mach
   service com.behistun.ppc.namebroker); every translated process registers and looks up through it.
   The message format is the old engine's (liboah), kept so a broker's clients need not change. */
#include "ppcx.h"
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define NB_SERVICE svc_name("namebroker") /* (each subsystem has its own) */
#define NB_REG 0x0a51b100
#define NB_LOOK 0x0a51b101

typedef struct {
    mach_msg_header_t h;
    mach_msg_body_t b;
    mach_msg_port_descriptor_t port;
    int pid;
    char name[128];
} nb_reg_t;

typedef struct {
    mach_msg_header_t h;
    int pid;
    char name[128];
} nb_look_t;

typedef struct {
    mach_msg_header_t h;
    mach_msg_body_t b;
    mach_msg_port_descriptor_t port;
    int kr;
} nb_reply_t;

static struct {
    int pid;
    char name[128];
    mach_port_t port;
} g_names[256];

static int nb_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("OAH_BSTRACE") || getenv("PPCX_BSTRACE") ? 1 : 0;
    return t;
}

/* The broker's thread, in the pasteboard agent: registers names and answers look-ups. The ports of programs that
   have ended are dropped. */
static void *nb_thread(void *arg) {
    mach_port_t rp = (mach_port_t)(uintptr_t)arg;
    for (;;) {
        union {
            nb_reg_t r;
            nb_look_t l;
            char b[1024];
        } u;

        nb_reply_t rep;
        int i, slot = -1;
        memset(&u, 0, sizeof u.r);
        if (mach_msg(&u.r.h, MACH_RCV_MSG, 0, sizeof u, rp, 0, MACH_PORT_NULL) != KERN_SUCCESS) {
            usleep(10000);
            continue;
        }
        memset(&rep, 0, sizeof rep);
        rep.h.msgh_remote_port = u.r.h.msgh_remote_port;
        rep.h.msgh_id = u.r.h.msgh_id + 100;
        rep.kr = 0x44e; /* BOOTSTRAP_UNKNOWN_SERVICE */
        for (i = 0; i < 256; i++) /* forget dead processes */
            if (g_names[i].pid && kill(g_names[i].pid, 0) && errno == ESRCH) {
                mach_port_deallocate(mach_task_self(), g_names[i].port);
                g_names[i].pid = 0;
            }
        if (u.r.h.msgh_id == NB_REG && (u.r.h.msgh_bits & MACH_MSGH_BITS_COMPLEX)) {
            struct {
                mach_msg_header_t h;
                int kr;
            } p;

            u.r.name[127] = 0;
            for (i = 0; i < 256; i++) {
                if (g_names[i].pid == u.r.pid && !strcmp(g_names[i].name, u.r.name)) {
                    mach_port_deallocate(mach_task_self(), g_names[i].port);
                    slot = i;
                    break;
                }
                if (slot < 0 && !g_names[i].pid) slot = i;
            }
            if (slot >= 0) {
                g_names[slot].pid = u.r.pid;
                strlcpy(g_names[slot].name, u.r.name, 128);
                g_names[slot].port = u.r.port.name;
                rep.kr = 0;
            } else
                mach_port_deallocate(mach_task_self(), u.r.port.name);
            if (nb_trace_on())
                fprintf(stderr, "[namebroker] register \"%s\" pid %d -> %d\n", u.r.name, u.r.pid, rep.kr);
            memset(&p, 0, sizeof p);
            p.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
            p.h.msgh_size = sizeof p;
            p.h.msgh_remote_port = rep.h.msgh_remote_port;
            p.h.msgh_id = rep.h.msgh_id;
            p.kr = rep.kr;
            mach_msg(&p.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof p, 0, MACH_PORT_NULL, 100, MACH_PORT_NULL);
            continue;
        }
        if (u.l.h.msgh_id == NB_LOOK) {
            u.l.name[127] = 0;
            for (i = 0; i < 256; i++)
                if (g_names[i].pid && g_names[i].pid == u.l.pid && !strcmp(g_names[i].name, u.l.name)) break;
            rep.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            rep.h.msgh_size = sizeof rep;
            rep.b.msgh_descriptor_count = 1;
            rep.port.type = MACH_MSG_PORT_DESCRIPTOR;
            rep.port.disposition = MACH_MSG_TYPE_COPY_SEND;
            if (i < 256) {
                rep.port.name = g_names[i].port;
                rep.kr = 0;
            } else
                rep.port.name = MACH_PORT_NULL;
            if (nb_trace_on()) fprintf(stderr, "[namebroker] look_up \"%s\" pid %d -> %d\n", u.l.name, u.l.pid, rep.kr);
            mach_msg(&rep.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof rep, 0, MACH_PORT_NULL, 100, MACH_PORT_NULL);
            continue;
        }
        mach_msg_destroy(&u.r.h);
    }
    return 0;
}

void nb_server_start(void) {
    mach_port_t p = MACH_PORT_NULL;
    pthread_t t;
    if (!getenv("OAH_NAMEBROKER")) return;
    if (bootstrap_check_in(bootstrap_port, NB_SERVICE, &p) != KERN_SUCCESS) {
        fprintf(stderr, "[namebroker] check_in failed\n");
        return;
    }
    pthread_create(&t, 0, nb_thread, (void *)(uintptr_t)p);
    pthread_detach(t);
}

/* register (reg 1: port under (pid, name)) or look up (reg 0: *out) */
kern_return_t nb_request(int reg, const char *name, int pid, mach_port_t port, mach_port_t *out) {
    static mach_port_t sp;
    mach_port_t reply;
    kern_return_t kr;

    union {
        nb_reg_t r;
        nb_look_t l;
        nb_reply_t rr;

        struct {
            mach_msg_header_t h;
            int kr;
        } p;

        char b[512];
    } m;

    if (!sp && bootstrap_look_up(bootstrap_port, NB_SERVICE, &sp) != KERN_SUCCESS) {
        sp = 0;
        return 0x44e;
    }
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply) != KERN_SUCCESS) return 0x44e;
    memset(&m, 0, sizeof m);
    if (reg) {
        m.r.h.msgh_bits =
            MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
        m.r.h.msgh_size = sizeof m.r;
        m.r.h.msgh_remote_port = sp;
        m.r.h.msgh_local_port = reply;
        m.r.h.msgh_id = NB_REG;
        m.r.b.msgh_descriptor_count = 1;
        m.r.port.name = port;
        m.r.port.disposition = MACH_MSG_TYPE_COPY_SEND;
        m.r.port.type = MACH_MSG_PORT_DESCRIPTOR;
        m.r.pid = pid;
        strlcpy(m.r.name, name, sizeof m.r.name);
        kr = mach_msg(&m.r.h, MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT, sizeof m.r, sizeof m,
            reply, 3000, MACH_PORT_NULL);
        /* (else the notice that the broker has gone) */
        if (kr == KERN_SUCCESS) kr = m.p.h.msgh_id == NB_REG + 100 ? m.p.kr : 0x44e;
    } else {
        m.l.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
        m.l.h.msgh_size = sizeof m.l;
        m.l.h.msgh_remote_port = sp;
        m.l.h.msgh_local_port = reply;
        m.l.h.msgh_id = NB_LOOK;
        m.l.pid = pid;
        strlcpy(m.l.name, name, sizeof m.l.name);
        kr = mach_msg(&m.l.h, MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT, sizeof m.l, sizeof m,
            reply, 3000, MACH_PORT_NULL);
        if (kr == KERN_SUCCESS) {
            kr = m.rr.h.msgh_id == NB_LOOK + 100 ? m.rr.kr : 0x44e;
            if (!kr && out) *out = m.rr.port.name;
        }
    }
    if (kr == MACH_SEND_INVALID_DEST) {
        mach_port_deallocate(mach_task_self(), sp);
        sp = 0;
    }
    mach_port_mod_refs(mach_task_self(), reply, MACH_PORT_RIGHT_RECEIVE, -1);
    if (nb_trace_on())
        fprintf(stderr, "[namebroker] %s \"%s\" pid %d -> %#x\n", reg ? "register" : "look_up", name, pid, kr);
    return kr;
}
