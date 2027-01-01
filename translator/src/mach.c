/* mach.c - Mach for a PowerPC Darwin process: traps, and mach_msg carried to the host kernel.

   Port names are the host's own: the guest's task, host, thread, reply and semaphore ports are this
   process's real ports, so messages reach other processes (launchd, the font server, the translated
   helper daemons...) and come back as they would under Rosetta.

   A message crosses as Rosetta carried it: the header and descriptors are converted between the
   guest's layout (big-endian, 32-bit descriptors) and the host's (64-bit OOL descriptors), and the body
   travels as it is. MIG bodies carry an NDR record saying "big-endian", which native MIG servers
   convert, and the guest's MIG stubs convert the little-endian replies the same way. Exceptions:
   - requests to our own task, host, thread and clock ports are answered here (the guest's memory is
     ours to manage; the kernel's MIG servers do not convert NDR), the replies sent as real messages;
   - Snow Leopard's bootstrap requests (look_up2 / check_in2 / register2, which today's launchd
     refuses) are answered with the native bootstrap calls, with liboah's service name mapping;
   - IOKit requests, whose kernel server does not convert either, get their body words swapped
     (layouts from liboah's g_layouts). */
#include "ppcx.h"
#include <IOKit/IOKitLib.h>
#include <sys/wait.h>
#include <mach/mach_vm.h>
#include <mach/mach.h>
#include <mach/mig_errors.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <sched.h>
#include <errno.h>
#include <unistd.h>
#include <launch.h>
#include <spawn.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <CoreFoundation/CoreFoundation.h>
/* <mach/mk_timer.h> is not in the SDK: the traps libSystem exports */
extern mach_port_name_t mk_timer_create(void);
extern mach_port_t mach_reply_port(void);
extern kern_return_t host_get_io_master(host_t, mach_port_t *);
static kern_return_t io_master(mach_port_t *m);
extern kern_return_t mk_timer_destroy(mach_port_name_t);
extern kern_return_t mk_timer_arm(mach_port_name_t, uint64_t);
extern kern_return_t mk_timer_arm_leeway(mach_port_name_t, uint64_t, uint64_t, uint64_t);
extern kern_return_t mk_timer_cancel(mach_port_name_t, uint64_t *);

static mach_port_t g_task, g_host, g_clock, g_calclock;

/* the services' and agents' names: the subsystems each have their own */
const char *svc_prefix(void) {
    return guest_tiger() ? "com.behistun.classic" : guest_leopard() ? "com.behistun.leopard" : "com.behistun.ppc";
}

const char *svc_name(const char *n) {
    static __thread char b[160];
    snprintf(b, sizeof b, "%s.%s", svc_prefix(), n);
    return b;
}

int svc_is_agent(const char *n) {
    const char *a = getenv("OAH_AGENT");
    return a && !strcmp(a, svc_name(n));
}

/* ---- the task broker (liboah's design, oah_tb_*) ----
   Snow Leopard's coreservicesd shares its universe memory with each client by task_for_pid on it, which
   a user process may not do here. A client hands its own task port to the broker thread in Behistun's
   coreservicesd agent (OAH_TASKBROKER=1; Mach service com.behistun.ppc.taskbroker, declared only in that
   agent's plist) just before it checks in, and the agent's guest task_for_pid is answered from the table.
   Only that one daemon ever holds the ports, as on Snow Leopard. */
#define TB_SERVICE svc_name("taskbroker")
#define TB_MSGID 0x0a51b000

typedef struct {
    mach_msg_header_t h;
    mach_msg_body_t b;
    mach_msg_port_descriptor_t task;
    int pid;
} tb_msg_t;

static struct {
    int pid;
    mach_port_t task;
} g_task_brokered[128];

static pthread_mutex_t g_task_brokered_lock = PTHREAD_MUTEX_INITIALIZER;

/* The task broker: receives the task ports that other PowerPC programs send this one, and keeps them by process ID
   in g_task_brokered. */
static void *tb_thread(void *arg) {
    mach_port_t rp = (mach_port_t)(uintptr_t)arg;
    for (;;) {
        union {
            tb_msg_t m;
            char b[512];
        } u;

        int i, slot = -1, pid = 0;
        memset(&u, 0, sizeof u.m);
        if (mach_msg(&u.m.h, MACH_RCV_MSG, 0, sizeof u, rp, 0, MACH_PORT_NULL) != KERN_SUCCESS) {
            usleep(10000);
            continue;
        }
        if (u.m.h.msgh_id == TB_MSGID && (u.m.h.msgh_bits & MACH_MSGH_BITS_COMPLEX) &&
            u.m.b.msgh_descriptor_count == 1 && pid_for_task(u.m.task.name, &pid) == KERN_SUCCESS && pid == u.m.pid) {
            pthread_mutex_lock(&g_task_brokered_lock);
            for (i = 0; i < 128; i++) {
                if (g_task_brokered[i].pid == pid) {
                    slot = i;
                    break;
                }
                if (g_task_brokered[i].pid) {
                    int p2 = 0;
                    if (pid_for_task(g_task_brokered[i].task, &p2) || p2 != g_task_brokered[i].pid) {
                        mach_port_deallocate(mach_task_self(), g_task_brokered[i].task);
                        g_task_brokered[i].pid = 0;
                    }
                }
                if (!g_task_brokered[i].pid && slot < 0) slot = i;
            }
            if (slot >= 0) {
                if (g_task_brokered[slot].pid == pid)
                    mach_port_deallocate(mach_task_self(), g_task_brokered[slot].task);
                g_task_brokered[slot].pid = pid;
                g_task_brokered[slot].task = u.m.task.name;
            } else
                mach_port_deallocate(mach_task_self(), u.m.task.name);
            pthread_mutex_unlock(&g_task_brokered_lock);
            TR(1, "[taskbroker] task of pid %d\n", pid);
        } else if (u.m.h.msgh_bits & MACH_MSGH_BITS_COMPLEX)
            mach_msg_destroy(&u.m.h);
        if (MACH_PORT_VALID(u.m.h.msgh_remote_port)) { /* acknowledge so the client goes on */
            mach_msg_header_t a;
            memset(&a, 0, sizeof a);
            a.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(u.m.h.msgh_bits), 0);
            a.msgh_size = sizeof a;
            a.msgh_remote_port = u.m.h.msgh_remote_port;
            a.msgh_id = TB_MSGID + 100;
            mach_msg(&a, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof a, 0, MACH_PORT_NULL, 100, MACH_PORT_NULL);
        }
    }
    return 0;
}

static void tb_server_start(void) {
    mach_port_t p = MACH_PORT_NULL;
    pthread_t t;
    if (!getenv("OAH_TASKBROKER") || bootstrap_check_in(bootstrap_port, TB_SERVICE, &p) != KERN_SUCCESS) return;
    pthread_create(&t, 0, tb_thread, (void *)(uintptr_t)p);
    TR(1, "[taskbroker] serving\n");
}

static mach_port_t tb_task_for(int pid) {
    mach_port_t t = MACH_PORT_NULL;
    int i, p2 = 0;
    pthread_mutex_lock(&g_task_brokered_lock);
    for (i = 0; i < 128; i++)
        if (g_task_brokered[i].pid == pid && !pid_for_task(g_task_brokered[i].task, &p2) && p2 == pid) {
            if (mach_port_mod_refs(mach_task_self(), g_task_brokered[i].task, MACH_PORT_RIGHT_SEND, 1) == KERN_SUCCESS)
                t = g_task_brokered[i].task;
            break;
        }
    pthread_mutex_unlock(&g_task_brokered_lock);
    return t;
}

/* Sends this process's task port to the broker, once. */
static void tb_client_send(void) {
    static int done;
    mach_port_t sp = MACH_PORT_NULL, reply;
    tb_msg_t m;

    union {
        mach_msg_header_t h;
        char b[256];
    } r;

    if (done || getenv("OAH_TASKBROKER") || getenv("PPCX_NO_TASKBROKER")) return;
    done = 1;
    if (bootstrap_look_up(bootstrap_port, TB_SERVICE, &sp) != KERN_SUCCESS) return;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply) != KERN_SUCCESS) {
        mach_port_deallocate(mach_task_self(), sp);
        return;
    }
    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
    m.h.msgh_size = sizeof m;
    m.h.msgh_remote_port = sp;
    m.h.msgh_local_port = reply;
    m.h.msgh_id = TB_MSGID;
    m.b.msgh_descriptor_count = 1;
    m.task.name = mach_task_self();
    m.task.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.task.type = MACH_MSG_PORT_DESCRIPTOR;
    m.pid = getpid();
    mach_msg(&m.h, MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT, sizeof m, sizeof r, reply, 3000,
        MACH_PORT_NULL);
    mach_port_mod_refs(mach_task_self(), reply, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), sp);
    TR(1, "[taskbroker] sent our task\n");
}

static void mach_setup(void) {
    if (g_task) return;
    g_task = mach_task_self();
    g_host = mach_host_self();
    host_get_clock_service(g_host, SYSTEM_CLOCK, &g_clock);
    host_get_clock_service(g_host, CALENDAR_CLOCK, &g_calclock);
    tb_server_start();
}

/* VM_FLAGS_ANYWHERE 1; a fixed request fails on an occupied range unless VM_FLAGS_OVERWRITE (0x4000) */
/* anywhere with an alignment mask (vm_map's mask: JavaScriptCore's 16 KB MarkedBlocks found their header at
   the address rounded down to 16 KB, and iWeb crashed in JSGlobalObject::init): whole host pages, and
   more taken and trimmed for a larger alignment. PPCX_NO_VMMASK=1: the mask is ignored, as before. */
ga_t alloc_masked(ga_t addr, ga_t size, ga_t mask, int md) {
    ga_t got, al;
    if (md != MEM_ANYWHERE || mask <= 0xfff || getenv("PPCX_NO_VMMASK")) return mem_alloc(addr, size, md);
    if (mask <= 0x3fff) return mem_alloc(addr, size, MEM_ANYWHERE_HPAGE);
    if (WSZ == 8)
        return mask & (mask + 1) || mask >> SPAN_BITS ? 0 : mem_alloc_al(addr, size, mask + 1, MEM_ANYWHERE_HPAGE);
    if (!(got = mem_alloc(0, size + mask + 1, MEM_ANYWHERE_HPAGE))) return 0;
    al = (got + mask) & ~(ga_t)mask;
    if (al > got) mem_free(got, al - got);
    if (got + size + mask + 1 > al + size) mem_free(al + size, got + size + mask + 1 - (al + size));
    return al;
}

/* (mem_region is asked from an address as the program sees it: whole) */
#define region_from(a) ((ga_t)(a))

static int vm_mode(u32 flags) {
    return (flags & 1) ? MEM_ANYWHERE : (flags & 0x4000) ? MEM_FIXED : MEM_FIXED_NOREPLACE;
}

/* memory at address 0 (the Classic Environment): mem_alloc's 0 is that address, not a failure */
static int zero_ok(ga_t addr, int md, int was) {
    return g_blue && !addr && md != MEM_ANYWHERE && !(was && md == MEM_FIXED_NOREPLACE) && mem_mapped(0, 1);
}

/* our threads' ports (MIG sent to them is answered here) */
static mach_port_t g_thports[1024];
static int g_nthports;
static pthread_mutex_t g_thports_lock = PTHREAD_MUTEX_INITIALIZER;
/* a message received that the guest's buffer could not hold, and where */
static __thread u8 *t_big_msg;
static __thread u32 t_big_rcv;
static __thread mach_port_t t_kreply; /* this thread's constructed reply port (kernel RPCs) */

u32 mach_thread_port(void) {
    mach_port_t p = pthread_mach_thread_np(pthread_self());
    int k, found = 0;
    pthread_mutex_lock(&g_thports_lock);
    for (k = 0; k < g_nthports; k++)
        if (g_thports[k] == p) {
            found = 1;
            break;
        }
    if (!found && g_nthports == 1024) { /* full: the names of threads that have ended make room */
        int live = 0;
        mach_port_type_t type;
        for (k = 0; k < g_nthports; k++)
            if (!mach_port_type(mach_task_self(), g_thports[k], &type) && (type & MACH_PORT_TYPE_SEND))
                g_thports[live++] = g_thports[k];
        g_nthports = live;
    }
    if (!found && g_nthports < 1024) g_thports[g_nthports++] = p;
    pthread_mutex_unlock(&g_thports_lock);
    return p;
}

/* Is p the port of a guest thread that is still there? */
static int is_thread_port(u32 p) {
    int k, r = 0;
    pthread_mutex_lock(&g_thports_lock);
    for (k = 0; k < g_nthports; k++)
        if (g_thports[k] == p) {
            r = 1;
            break;
        }
    if (r) {
        /* the name of a thread that has gone can come back for another port (a client's reply port in fontd):
           its messages were taken for thread MIG ("MIG call 0 on our thread port") and the client waited for
           ever (apps hung at launch waiting for their fonts). Still a thread? */
        natural_t t = 0;
        mach_vm_address_t a = 0;
        kern_return_t kr = mach_port_kobject(mach_task_self(), p, &t, &a);
        /* (another kernel object, or a plain port: ~0) */
        if (kr == KERN_SUCCESS && t != 1 /* IKOT_THREAD_CONTROL */)
            r = 0;
        else if (kr != KERN_SUCCESS && !getenv("PPCX_NO_THPORT_TYPE")) {
            /* (a send-once right - a client's reply port under the old name - is no object to ask: still a send right
             * of a thread?) */
            mach_port_type_t ty = 0;
            if (mach_port_type(mach_task_self(), p, &ty) || !(ty & MACH_PORT_TYPE_SEND) ||
                (ty & (MACH_PORT_TYPE_SEND_ONCE | MACH_PORT_TYPE_RECEIVE)))
                r = 0;
        }
        if (!r) { g_thports[k] = g_thports[--g_nthports]; }
    }
    pthread_mutex_unlock(&g_thports_lock);
    return r;
}

u32 mach_new_port(void) { /* a receive right with a send right */
    mach_port_t p = 0;
    mach_setup();
    if (mach_port_allocate(g_task, MACH_PORT_RIGHT_RECEIVE, &p)) return 0;
    mach_port_insert_right(g_task, p, p, MACH_MSG_TYPE_MAKE_SEND);
    return p;
}

static u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

/* ================= messages: guest layout <-> host layout ================= */

/* guest descriptor words (big-endian): port {name, pad, [pad2:16 disp:8 type:8]},
   OOL {address, size, [dealloc:8 copy:8 pad:8 type:8]}, OOL ports {address, count, [dealloc copy disp type]} */
#define GW(a) ld32(a)
/* a 64-bit guest's out-of-line descriptors are 16 bytes: {address (64), [dealloc copy disp type], size}; the port
 * descriptor is the same */
#define GDSZ(type) (WSZ == 8 && (type) != MACH_MSG_PORT_DESCRIPTOR ? 16 : 12)

static void st_ool(ga_t d, ga_t at, u32 size, u32 w2) {
    if (WSZ == 8) {
        stp(d, at);
        st32(d + 8, w2);
        st32(d + 12, size);
    } else {
        st32(d, (u32)at);
        st32(d + 4, size);
        st32(d + 8, w2);
    }
}

/* (mach_)vm calls' 64-bit address and size, as the guest gave them; 0: nothing of the guest's can be there */
static int vm_args(u64 *a, u64 sz, int md) {
    if (WSZ == 4) return 1;
    if (sz >> SPAN_BITS) return 0;
    if (!bad_addr(*a)) return 1;
    *a = 0;
    return md == MEM_ANYWHERE;
}

#define HI(a) ((u32)((u64)canon(a) >> 32)) /* the high word of a guest address handed back in 64 bits */
#define HOST_MSG_MAX (1u << 20)

/* the guest message at gm (send_size bytes) as a host message in h (room hroom); 0 or a mach error */
static kern_return_t to_host(ga_t gm, ga_t send_size, u8 *h, ga_t hroom, u32 *hsize, ga_t *dealloc_list, int *ndealloc,
    void **oolp, int *noolp) {
    mach_msg_header_t *hh = (mach_msg_header_t *)h;
    u32 bits = GW(gm), gp = 24;
    ga_t hp = 24;
    u32 n = 0, k;
    if (send_size < 24 || send_size > HOST_MSG_MAX) return MACH_SEND_MSG_TOO_SMALL;
    hh->msgh_bits = bits;
    hh->msgh_remote_port = GW(gm + 8);
    hh->msgh_local_port = GW(gm + 12);
    /* 10.6's msgh_reserved: guests leave anything there, which today's kernel reads as a voucher port */
    hh->msgh_voucher_port = MACH_MSGH_BITS_VOUCHER(bits) ? GW(gm + 16) : 0;
    hh->msgh_id = (mach_msg_id_t)GW(gm + 20);
    *ndealloc = 0;
    if (bits & MACH_MSGH_BITS_COMPLEX) {
        if (send_size < 28) return MACH_SEND_MSG_TOO_SMALL;
        n = GW(gm + 24);
        if (n > 1024) return MACH_SEND_INVALID_TYPE;
        *(u32 *)(h + 24) = n;
        gp = 28;
        hp = 28;
        for (k = 0; k < n; k++) {
            /* (at: out-of-line data's address) */
            u32 w0 = GW(gm + gp), w1 = GW(gm + gp + 4), w2 = GW(gm + gp + 8), type = w2 & 0xff;
            ga_t at = w0;
            if (GDSZ(type) == 16) {
                if (gp + 16 > send_size) return MACH_SEND_MSG_TOO_SMALL;
                w1 = GW(gm + gp + 12);
                if (w1 && bad_addr(ld64(gm + gp))) return MACH_SEND_INVALID_MEMORY;
                at = ldp(gm + gp);
            }
            if (gp + 12 > send_size || hp + 16 > hroom) return MACH_SEND_MSG_TOO_SMALL;
            if (type == MACH_MSG_PORT_DESCRIPTOR) {
                mach_msg_port_descriptor_t *d = (mach_msg_port_descriptor_t *)(h + hp);
                memset(d, 0, sizeof *d);
                d->name = w0;
                d->disposition = (w2 >> 8) & 0xff;
                d->type = MACH_MSG_PORT_DESCRIPTOR;
                hp += sizeof *d;
            } else if (type == MACH_MSG_OOL_DESCRIPTOR || type == MACH_MSG_OOL_VOLATILE_DESCRIPTOR) {
                mach_msg_ool_descriptor_t *d = (mach_msg_ool_descriptor_t *)(h + hp);
                memset(d, 0, sizeof *d);
                d->address = w1 ? GPTR(at) : 0;
                d->size = w1;
                d->deallocate = 0; /* (our pages: freed below, after the send) */
                d->copy = (w2 >> 16) & 0xff;
                d->type = type;
                if (w1 && !mem_mapped(at, w1)) return MACH_SEND_INVALID_MEMORY;
                if ((w2 >> 24) && w1 && *ndealloc < 32) {
                    dealloc_list[2 * *ndealloc] = at;
                    dealloc_list[2 * *ndealloc + 1] = w1;
                    (*ndealloc)++;
                }
                hp += sizeof *d;
            } else if (type == MACH_MSG_OOL_PORTS_DESCRIPTOR) {
                mach_msg_ool_ports_descriptor_t *d = (mach_msg_ool_ports_descriptor_t *)(h + hp);
                mach_port_t *names;
                memset(d, 0, sizeof *d);
                if (w1 > 65536 || (w1 && !mem_mapped(at, 4 * w1))) return MACH_SEND_INVALID_MEMORY;
                names = w1 ? malloc(4 * (size_t)w1) : 0; /* (host memory: freed with the message, below) */
                if (w1 && (!names || *noolp >= 32)) {
                    free(names);
                    return MACH_SEND_NO_BUFFER;
                }
                if (names) oolp[(*noolp)++] = names;
                for (u32 j = 0; j < w1; j++) names[j] = ld32(at + 4 * j);
                d->address = names;
                d->count = w1;
                d->deallocate = 0;
                d->copy = MACH_MSG_PHYSICAL_COPY;
                d->disposition = (w2 >> 8) & 0xff;
                d->type = MACH_MSG_OOL_PORTS_DESCRIPTOR;
                if ((w2 >> 24) && w1 && *ndealloc < 32) {
                    dealloc_list[2 * *ndealloc] = at;
                    dealloc_list[2 * *ndealloc + 1] = 4 * w1;
                    (*ndealloc)++;
                }
                hp += sizeof *d;
            } else
                return MACH_SEND_INVALID_TYPE;
            gp += GDSZ(type);
        }
    }
    if (send_size - gp > hroom - hp) return MACH_SEND_MSG_TOO_SMALL;
    {
        static int bl = -1;
        if (bl < 0) bl = getenv("PPCX_BIGMSG") ? 1 : 0;
        if (bl && send_size >= 65536)
            fprintf(stderr, "[bigmsg] out: id %d to %#x inline %llu bytes\n", hh->msgh_id, hh->msgh_remote_port,
                (u64)send_size);
    }
    mem_copyin(h + hp, gm + gp, send_size - gp); /* the body as it is */
    hp += send_size - gp;
    hh->msgh_size = hp;
    *hsize = hp;
    return 0;
}

/* trailer sizes by element level (0 NULL .. 6 LABELS): the host's and the guest's. 10.6's msgh_context is a
   mach_vm_address_t (64 bits) for 32-bit programs too: the context trailer is 60 bytes, the context at 52 (high
   word) and 56. libdispatch's mig sources (_dispatch_CFMachPortCallBack) take their callback's info from it
   (the port's context, mach_port_set_context) when the trailer is over 59 bytes: with 56 they passed NULL, and
   CarbonCore's volume observer (__FSVolumeObserverCallback, SimCity 4's installer at its disc swap) crashed in
   CFDataGetBytePtr(NULL). PPCX_TRAILER32=1: the old layout. */
static const u32 g_host_trailer_size[7] = {8, 12, 20, 52, 60, 64, 68},
                 g_guest_trailer_size64[7] = {8, 12, 20, 52, 60, 64, 68},
                 g_guest_trailer_size32[7] = {8, 12, 20, 52, 56, 60, 64};
static const u32 *g_guest_trailer_size_p;
#define g_guest_trailer_size         \
    (g_guest_trailer_size_p          \
            ? g_guest_trailer_size_p \
            : (g_guest_trailer_size_p = getenv("PPCX_TRAILER32") ? g_guest_trailer_size32 : g_guest_trailer_size64))

/* the host message h (as received) into the guest buffer at gm (room grcv); returns 0 or MACH_RCV_TOO_LARGE */
static kern_return_t to_guest(const u8 *h, ga_t gm, u32 grcv) {
    const mach_msg_header_t *hh = (const mach_msg_header_t *)h;
    u32 bits = hh->msgh_bits, hp = 24;
    ga_t gp = 24;
    u32 n = 0, k;
    ga_t hsz = hh->msgh_size, body;
    u32 gsz;
    const u8 *tr;
    /* the guest size first: OOL descriptors shrink by 4 */
    if (bits & MACH_MSGH_BITS_COMPLEX) {
        u32 p = 28;
        n = *(const u32 *)(h + 24);
        gsz = 28;
        for (k = 0; k < n; k++) {
            const mach_msg_type_descriptor_t *t = (const mach_msg_type_descriptor_t *)(h + p);
            p += t->type == MACH_MSG_PORT_DESCRIPTOR ? sizeof(mach_msg_port_descriptor_t)
                                                     : sizeof(mach_msg_ool_descriptor_t);
            gsz += GDSZ(t->type);
        }
        gsz += hsz - p;
    } else
        gsz = hsz;
    {
        const mach_msg_trailer_t *t0 = (const mach_msg_trailer_t *)(h + ((hsz + 3) & ~(ga_t)3u));
        int lvl = 0;
        u32 j;
        for (j = 0; j < 7; j++)
            if (g_host_trailer_size[j] == t0->msgh_trailer_size) lvl = (int)j;
        if (gsz + g_guest_trailer_size[lvl] > grcv) return MACH_RCV_TOO_LARGE;
    }
    st32(gm, bits);
    st32(gm + 4, gsz);
    st32(gm + 8, hh->msgh_remote_port);
    st32(gm + 12, hh->msgh_local_port);
    st32(gm + 16, hh->msgh_voucher_port);
    st32(gm + 20, (u32)hh->msgh_id);
    if (bits & MACH_MSGH_BITS_COMPLEX) {
        st32(gm + 24, n);
        hp = 28;
        gp = 28;
        for (k = 0; k < n; k++) {
            const mach_msg_type_descriptor_t *t = (const mach_msg_type_descriptor_t *)(h + hp);
            if (t->type == MACH_MSG_PORT_DESCRIPTOR) {
                const mach_msg_port_descriptor_t *d = (const void *)t;
                st32(gm + gp, d->name);
                st32(gm + gp + 4, 0);
                st32(gm + gp + 8, (u32)d->disposition << 8 | d->type);
                hp += sizeof *d;
            } else if (t->type == MACH_MSG_OOL_PORTS_DESCRIPTOR) {
                const mach_msg_ool_ports_descriptor_t *d = (const void *)t;
                ga_t ga = 0;
                u32 j;
                if (d->count) {
                    ga = mem_alloc(0, 4 * d->count, MEM_ANYWHERE);
                    for (j = 0; ga && j < d->count; j++) st32(ga + 4 * j, ((const mach_port_t *)d->address)[j]);
                    vm_deallocate(g_task, (vm_address_t)d->address, 4 * (vm_size_t)d->count);
                }
                st_ool(gm + gp, ga, d->count, 1u << 24 | (u32)d->copy << 16 | (u32)d->disposition << 8 | d->type);
                hp += sizeof *d;
            } else if (hh->msgh_id ==
                       3402 + 100) { /* our task_threads reply (send_threads): the array of ports it stands for */
                const mach_msg_ool_descriptor_t *d = (const void *)t;
                ga_t ga = 0;
                u32 j, cnt = d->size / 4;
                if (cnt) {
                    ga = mem_alloc(0, 4 * cnt, MEM_ANYWHERE);
                    for (j = 0; ga && j < cnt; j++) st32(ga + 4 * j, ((const mach_port_t *)d->address)[j]);
                    vm_deallocate(g_task, (vm_address_t)d->address, d->size);
                }
                st_ool(gm + gp, ga, cnt,
                    1u << 24 | (u32)d->copy << 16 | MACH_MSG_TYPE_MOVE_SEND << 8 | MACH_MSG_OOL_PORTS_DESCRIPTOR);
                hp += sizeof *d;
            } else { /* OOL memory: into new guest pages */
                const mach_msg_ool_descriptor_t *d = (const void *)t;
                ga_t ga = 0;
                if (d->size) {
                    {
                        static int bl = -1;
                        if (bl < 0) bl = getenv("PPCX_BIGMSG") ? 1 : 0;
                        if (bl && d->size >= 65536)
                            fprintf(stderr, "[bigmsg] in: id %d OOL %u bytes\n", hh->msgh_id, (unsigned)d->size);
                    }
                    ga_t mem_take_host(void *src, ga_t len);
                    /* big: its pages moved, not copied */
                    if (d->size >= 65536 && (ga = mem_take_host(d->address, d->size)))
                        ;
                    else {
                        {
                            static int bl = -1;
                            if (bl < 0) bl = getenv("PPCX_BIGMSG") ? 1 : 0;
                            if (bl && d->size >= 65536)
                                fprintf(stderr, "[bigmsg] OOL %u bytes at %p copied\n", (unsigned)d->size, d->address);
                        }
                        ga = mem_alloc(0, d->size, MEM_ANYWHERE);
                        if (ga) memcpy(GPTR(ga), d->address, d->size);
                        TR(2, "[mach] in: id %d OOL %u bytes copied to %08llx\n", hh->msgh_id, (unsigned)d->size,
                            (u64)ga);
                        vm_deallocate(g_task, (vm_address_t)d->address, d->size);
                    }
                }
                st_ool(gm + gp, ga, d->size, 1u << 24 | (u32)d->copy << 16 | d->type);
                hp += sizeof *d;
            }
            gp += GDSZ(t->type);
        }
    }
    body = hsz - hp;
    mem_copyout(gm + gp, h + hp, body);
    gp += body;
    /* the trailer */
    tr = h + ((hsz + 3) & ~(ga_t)3u);
    {
        const mach_msg_max_trailer_t *t = (const mach_msg_max_trailer_t *)tr;
        int lvl = 0;
        u32 j;
        ga_t g = gm + ((gp + 3) & ~(ga_t)3u);
        for (j = 0; j < 7; j++)
            if (g_host_trailer_size[j] == t->msgh_trailer_size) lvl = (int)j;
        st32(g, t->msgh_trailer_type);
        st32(g + 4, g_guest_trailer_size[lvl]);
        if (lvl >= 1) st32(g + 8, t->msgh_seqno);
        if (lvl >= 2) {
            st32(g + 12, t->msgh_sender.val[0]);
            st32(g + 16, t->msgh_sender.val[1]);
        }
        if (lvl >= 3)
            for (j = 0; j < 8; j++) st32(g + 20 + 4 * j, t->msgh_audit.val[j]);
        if (g_guest_trailer_size == g_guest_trailer_size32) {
            if (lvl >= 4) st32(g + 52, (u32)t->msgh_context);
            if (lvl >= 5) st32(g + 56, (u32)t->msgh_ad);
            if (lvl >= 6) st32(g + 60, *(const u32 *)&t->msgh_labels);
        } else {
            if (lvl >= 4) {
                st32(g + 52, (u32)((u64)t->msgh_context >> 32));
                st32(g + 56, (u32)t->msgh_context);
            }
            if (lvl >= 5) st32(g + 60, (u32)t->msgh_ad);
            if (lvl >= 6) st32(g + 64, *(const u32 *)&t->msgh_labels);
        }
    }
    return 0;
}

/* ================= requests answered here ================= */

/* a reply in the guest's layout (big-endian, NDR "big-endian"), sent as a real message to reply_to */
static __thread u32 t_rdisp; /* the request's local (reply) disposition */

static void send_reply_raw(u32 reply_to, u32 id, int complex, const u32 *words, u32 nwords) {
    u8 h[1024];
    mach_msg_header_t *hh = (mach_msg_header_t *)h;
    u32 k, p;
    if (!reply_to || nwords > 200) return;
    memset(h, 0, 32);
    hh->msgh_bits =
        MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | (complex ? MACH_MSGH_BITS_COMPLEX : 0);
    hh->msgh_remote_port = reply_to;
    hh->msgh_id = (mach_msg_id_t)(id + 100);
    p = 24;
    /* words: count, then port descriptors as {name, disposition}, then the body */
    if (complex) {
        u32 n = words[0];
        *(u32 *)(h + 24) = n;
        p = 28;
        for (k = 0; k < n; k++) {
            mach_msg_port_descriptor_t *d = (mach_msg_port_descriptor_t *)(h + p);
            memset(d, 0, sizeof *d);
            d->name = words[1 + 2 * k];
            d->disposition = words[2 + 2 * k];
            d->type = MACH_MSG_PORT_DESCRIPTOR;
            p += sizeof *d;
        }
        words += 1 + 2 * n;
        nwords -= 1 + 2 * n;
    }
    for (k = 0; k < nwords; k++) {
        u32 v = __builtin_bswap32(words[k]);
        memcpy(h + p, &v, 4);
        p += 4;
    }
    hh->msgh_size = p;
    {
        kern_return_t kr = mach_msg(hh, MACH_SEND_MSG | MACH_SEND_TIMEOUT, p, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        if (kr) fprintf(stderr, "ppcx: reply %u to %#x not sent: %#x\n", id + 100, reply_to, kr);
    }
}

/* a simple MIG reply: NDR (all zero: big-endian), then RetCode and n more words */
static void reply(u32 rp, u32 id, u32 n, const u32 *body) {
    u32 w[160], k;
    w[0] = 0;
    w[1] = 0;
    for (k = 0; k < n && k < 158; k++) w[2 + k] = body[k];
    send_reply_raw(rp, id, 0, w, 2 + n);
}

/* a reply carrying one port right (and no RetCode, as MIG does for a complex reply), then n words */
static void reply_port(u32 rp, u32 id, u32 port, u32 disp, u32 n, const u32 *more) {
    u32 w[40], k;
    w[0] = 1;
    w[1] = port;
    w[2] = disp;
    for (k = 0; k < n && k < 36; k++) w[3 + k] = more[k];
    send_reply_raw(rp, id, 1, w, 3 + n);
}

#define ARG(k) ld32(msg + 32 + 4 * (k))
/* argument k of a (mach_)vm call: 64 bits each when w; an address, a size */
#define ARGW(w, k) ((w) ? ga_of(ld64(msg + 32 + 8 * (k))) : ARG(k))
#define ARGN(w, k) ((w) ? (ga_t)ld64(msg + 32 + 8 * (k)) : ARG(k))
/* a thread state in a message: PPC_THREAD_STATE's 40 words (srr0 srr1 r0-r31 cr xer lr ctr mq vrsave), or a 64-bit
   program's PPC_THREAD_STATE64 (76 words: srr0 srr1 r0-r31 (64), cr, xer lr ctr (64), vrsave), as v[] in the first's
   order */
#define TS_FLAVOR (WSZ == 8 ? 5u : 1u)
#define TS_WORDS (WSZ == 8 ? 76u : 40u)

static void ts_get(ga_t a, reg_t *v) {
    u32 k;
    if (WSZ == 4) {
        for (k = 0; k < 40; k++) v[k] = ld32(a + 4 * k);
        return;
    }
    for (k = 0; k < 34; k++) v[k] = (reg_t)ld64(a + 8 * k);
    v[34] = ld32(a + 272);
    for (k = 0; k < 3; k++) v[35 + k] = (reg_t)ld64(a + 276 + 8 * k);
    v[38] = 0;
    v[39] = ld32(a + 300);
}

static void ts_put(u32 *b, const reg_t *v) {
    u32 k;
    if (WSZ == 4) {
        for (k = 0; k < 40; k++) b[k] = (u32)v[k];
        return;
    }
    for (k = 0; k < 34; k++) {
        b[2 * k] = (u32)((u64)v[k] >> 32);
        b[2 * k + 1] = (u32)v[k];
    }
    b[68] = (u32)v[34];
    for (k = 0; k < 3; k++) {
        b[69 + 2 * k] = (u32)((u64)v[35 + k] >> 32);
        b[70 + 2 * k] = (u32)v[35 + k];
    }
    b[75] = (u32)v[39];
}

static void ts_set(cpu_t *t, const reg_t *v) {
    u32 k;
    t->pc = (u32)v[0];
    for (k = 0; k < 32; k++) t->gpr[k] = v[2 + k];
    t->cr = (u32)v[34];
    t->xer = (u32)v[35];
    t->lr = v[36];
    t->ctr = v[37];
    t->vrsave = (u32)v[39];
}

/* task_threads (3402): the guest's threads (ours, not the host's own helper threads), as an
   out-of-line port array: [desc] NDR act_listCnt */
static void send_threads(u32 rp, mach_port_t *live, u32 n, int moved);

/* Answers task_threads with the ports of the guest's live threads. */
static void reply_task_threads(u32 rp) {
    mach_port_t live[1024], ours[1024];
    u32 n = 0, nours, k;
    thread_act_array_t all = 0;
    mach_msg_type_number_t na = 0, j;
    pthread_mutex_lock(&g_thports_lock);
    nours = (u32)g_nthports;
    memcpy(ours, g_thports, nours * sizeof *ours);
    pthread_mutex_unlock(&g_thports_lock);
    /* the guest's threads among the task's live ones (a port of a thread that has gone made the whole reply
       fail with MACH_SEND_INVALID_RIGHT, and libobjc's method cache collector stopped the app on it) */
    if (task_threads(mach_task_self(), &all, &na) == KERN_SUCCESS) {
        for (k = 0; k < nours; k++)
            for (j = 0; j < na; j++)
                if (all[j] == ours[k]) {
                    live[n++] = ours[k];
                    break;
                }
        for (j = 0; j < na; j++) mach_port_deallocate(mach_task_self(), all[j]);
        vm_deallocate(mach_task_self(), (vm_address_t)all, na * sizeof *all);
    } else
        for (k = 0; k < nours; k++) {
            mach_port_type_t t = 0;
            if (!mach_port_type(mach_task_self(), ours[k], &t) && (t & MACH_PORT_TYPE_SEND) &&
                !(t & MACH_PORT_TYPE_DEAD_NAME))
                live[n++] = ours[k];
        }
    /* each port gets a send reference of its own, moved into the reply: a thread that ends before the send leaves
       a dead name (sent as MACH_PORT_DEAD), not an invalid right. A failed first send had destroyed the reply's
       send-once right: the guest got a send-once notification, MIG said -308, and libobjc's "task_thread failed"
       stopped Keynote. PPCX_TT_COPYSEND=1: as before. */
    int moved = !getenv("PPCX_TT_COPYSEND");
    send_threads(rp, live, n, moved);
}

/* Sends the reply of task_threads or thread list calls: n ports in live, to reply port rp. moved: the send rights
   go with it. */
static void send_threads(u32 rp, mach_port_t *live, u32 n, int moved) {
    struct {
        mach_msg_header_t h;
        mach_msg_body_t b;
        mach_msg_ool_ports_descriptor_t d;
        u8 ndr[8];
        u32 cnt;
    } m;

    u32 k;
    if (moved) {
        u32 n2 = 0;
        for (k = 0; k < n; k++)
            if (!mach_port_mod_refs(mach_task_self(), live[k], MACH_PORT_RIGHT_SEND, 1)) live[n2++] = live[k];
        n = n2;
    }
    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
    m.h.msgh_remote_port = rp;
    m.h.msgh_id = 3402 + 100;
    m.h.msgh_size = sizeof m;
    m.b.msgh_descriptor_count = 1;
    m.d.address = live;
    m.d.count = n;
    m.d.deallocate = 0;
    m.d.copy = MACH_MSG_VIRTUAL_COPY;
    m.d.disposition = moved ? MACH_MSG_TYPE_MOVE_SEND : MACH_MSG_TYPE_COPY_SEND;
    m.d.type = MACH_MSG_OOL_PORTS_DESCRIPTOR;
    /* the names as plain data (to_guest makes the array): with AMFI turned off macOS takes ppcx for one of its own
       programs, which may not send an array of ports, not even to themselves (EXC_GUARD DESCRIPTOR_VIOLATION) */
    if (moved) {
        mach_msg_ool_descriptor_t *o = (mach_msg_ool_descriptor_t *)&m.d;
        memset(o, 0, sizeof *o);
        o->address = live;
        o->size = 4 * n;
        o->copy = MACH_MSG_VIRTUAL_COPY;
        o->type = MACH_MSG_OOL_DESCRIPTOR;
    }
    m.cnt = __builtin_bswap32(n);
    {
        kern_return_t kr =
            mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        /* (a thread went meanwhile: each port checked, then again) */
        if (kr == MACH_SEND_INVALID_RIGHT && !moved) {
            u32 n2 = 0;
            mach_port_type_t t;
            for (k = 0; k < n; k++) {
                t = 0;
                if (!mach_port_type(mach_task_self(), live[k], &t) && (t & MACH_PORT_TYPE_SEND)) live[n2++] = live[k];
            }
            m.d.count = n2;
            m.cnt = __builtin_bswap32(n2);
            kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        }
        if (kr)
            fprintf(stderr, "ppcx: task_threads reply not sent: %#x (reply port %#x disposition %#x, %u threads)\n", kr,
                rp, t_rdisp, n);
    }
}

/* a big copy inside guest memory: whole host pages by the kernel (copy-on-write), when source and destination
   lie alike within them; the rest by memmove (vm_copy: Pages copies its 33 MB font tables this way) */
static void guest_copy(ga_t dst, ga_t src, ga_t size) {
    const u32 hp = (u32)getpagesize();
    /* (a window's store: cgs_win.h) */
    {
        void cgs_store_untrack(ga_t, ga_t);
        if (size >= 4 * hp) cgs_store_untrack(dst, size);
    }
    if (size >= 4 * hp && ((u32)dst & (hp - 1)) == ((u32)src & (hp - 1)) && (dst + size <= src || src + size <= dst)) {
        ga_t head = (hp - (ga_of(dst) & (hp - 1))) & (hp - 1), mid = (size - head) & ~(ga_t)(hp - 1),
             tail = size - head - mid;
        /* mach_vm_copy (not mach_vm_remap with OVERWRITE): copies COW into dst's existing VM object so a
           mach_make_memory_entry_64 already made of dst (Leopard ATS growing its shared glyph cache) stays attached */
        if (mach_vm_copy(mach_task_self(), (mach_vm_address_t)(uintptr_t)GPTR(src + head), mid,
                (mach_vm_address_t)(uintptr_t)GPTR(dst + head)) == KERN_SUCCESS) {
            if (head) memmove(GPTR(dst), GPTR(src), head);
            if (tail) memmove(GPTR(dst + head + mid), GPTR(src + head + mid), tail);
            return;
        }
    }
    {
        static int bl = -1;
        if (bl < 0) bl = getenv("PPCX_BIGMSG") ? 1 : 0;
        if (bl && size >= 65536)
            fprintf(stderr, "[bigmsg] vm_copy %llu bytes %08llx -> %08llx copied\n", (u64)size, (u64)src, (u64)dst);
    }
    memmove(GPTR(dst), GPTR(src), size);
}

/* ---- another ppcx process's task port (mem.c: the shared memory base and the remote arena) ----
   VM calls on it are done here with that process's guest addresses: its guest address a is host
   address PPCX_MEMBASE + a there; anywhere allocations go in its remote arena. 0 when handled. */
#define RT_BASE 0x200000000000ull

/* Is task t another ppcx process? (Asked once per task: its guest memory is at RT_BASE.) */
static int rtask_is_ppcx(mach_port_t t) {
    static struct {
        mach_port_t t;
        int v;
    } cache[16];

    static int nc;
    int k, v = 0;
    natural_t ty = 0;
    mach_vm_address_t ka = 0;
    char m[16];
    mach_vm_size_t got = 0;
    for (k = 0; k < nc; k++)
        if (cache[k].t == t) return cache[k].v;
    if (mach_port_kobject(mach_task_self(), t, &ty, &ka) || ty != 2 /* IKOT_TASK_CONTROL */)
        v = 0;
    else if (mach_vm_read_overwrite(t, RT_BASE - 16384, 16, (mach_vm_address_t)(uintptr_t)m, &got) == KERN_SUCCESS &&
             got == 16 && !memcmp(m, "ppcx mem", 8)) {
        u64 b;
        memcpy(&b, m + 8, 8);
        v = b == RT_BASE;
    }
    if (nc < 16) {
        cache[nc].t = t;
        cache[nc].v = v;
        nc++;
    } else {
        memmove(cache, cache + 1, sizeof cache[0] * 15);
        cache[15].t = t;
        cache[15].v = v;
    }
    return v;
}

/* an address in another ppcx process, a 64-bit program's too (as goff there, in both builds: 32-bit gdb asks for a
   64-bit program's memory): whole below 256 GB, else its low word (dyld's, the top's, or one a caller sign-extended) */
static u64 rt_off(u64 a) {
    return a >> 38 ? (u32)a : a;
}

/* A VM call (id) on another task t. 0: handled and answered; -1: not one of these. */
static int rtask_msg(cpu_t *c, ga_t msg, u32 id, mach_port_t t) {
    u32 rp = ld32(msg + 12), b[8];
    kern_return_t kr;
    (void)c;
    if (getenv("PPCX_NO_RTASK") ||
        (id != 4800 && id != 4801 && id != 4804 && id != 4806 && id != 4808 && id != 3801 && id != 3802 && id != 3805 &&
            id != 3807 && id != 3809 && id != 4811 && id != 3812 && id != 3826))
        return -1;
    /* another ppcx process: its guest addresses (RT_BASE + a there). Any other task (a native one): its own
       addresses, as the kernel would take them - but in the host's byte order (passed on as they are, the
       kernel read a big-endian size and refused the allocation) */
    u64 base = rtask_is_ppcx(t) ? RT_BASE : 0;
    if (!base) {
        natural_t ty = 0;
        mach_vm_address_t ka = 0;
        if (getenv("PPCX_NO_RTASK_OTHER") || mach_port_kobject(mach_task_self(), t, &ty, &ka) || ty != 2) return -1;
    }
    switch (id) {
    /* (mach_)vm_map(addr, size, mask, flags, offset, copy, cur, max, inh) + object */
    case 4811:
    case 3812:
    case 3826: {
        /* coreservicesd maps a memory entry of its own memory into a client (its shared universe): in another
           ppcx process, at its guest address (its remote arena when anywhere) */
        u32 obj = ld32(msg + 28), fl, cp, cur, mx, inh;
        u64 a, sz, off;
        mach_vm_address_t h;
        u64 got = 0;
        const u64 hp = 16384;
        if (!base) return -1;
        if (id == 4811) {
            a = ld64(msg + 48);
            sz = ld64(msg + 56);
            fl = ld32(msg + 72);
            off = ld64(msg + 76);
            cp = ld32(msg + 84);
            cur = ld32(msg + 88);
            mx = ld32(msg + 92);
            inh = ld32(msg + 96);
        } else if (id == 3812) {
            a = ld32(msg + 48);
            sz = ld32(msg + 52);
            fl = ld32(msg + 60);
            off = ld32(msg + 64);
            cp = ld32(msg + 68);
            cur = ld32(msg + 72);
            mx = ld32(msg + 76);
            inh = ld32(msg + 80);
        } else {
            a = ld32(msg + 48);
            sz = ld32(msg + 52);
            fl = ld32(msg + 60);
            off = ld64(msg + 64);
            cp = ld32(msg + 72);
            cur = ld32(msg + 76);
            mx = ld32(msg + 80);
            inh = ld32(msg + 84);
        }
        sz = (sz + hp - 1) & ~(hp - 1);
        kr = KERN_NO_SPACE;
        if (fl & 1) {
            u64 g;
            for (g = REMOTE_LO; g + sz <= REMOTE_HI; g += hp) {
                h = RT_BASE + g;
                if ((kr = mach_vm_map(t, &h, sz, 0, VM_FLAGS_FIXED, obj, off, cp != 0, (vm_prot_t)cur, (vm_prot_t)mx,
                         (vm_inherit_t)inh)) == KERN_SUCCESS) {
                    got = g;
                    break;
                }
                if (kr != KERN_NO_SPACE) break;
            }
        } else {
            a = rt_off(a);
            h = RT_BASE + a;
            kr = mach_vm_map(t, &h, sz, 0, VM_FLAGS_FIXED | (fl & 0x4000), obj, off, cp != 0, (vm_prot_t)cur,
                (vm_prot_t)mx, (vm_inherit_t)inh);
            if (!kr) got = a;
        }
        TR(1, "[rtask] vm_map of %#x in %#x: %#llx bytes at %08llx -> %08llx (%#x)\n", obj, t, (unsigned long long)sz,
            (unsigned long long)a, got, kr);
        if (id == 4811) {
            b[0] = (u32)kr;
            b[1] = (u32)(got >> 32);
            b[2] = (u32)got;
            reply(rp, id, 3, b);
        } else {
            b[0] = (u32)kr;
            b[1] = (u32)got;
            reply(rp, id, 2, b);
        }
        return 0;
    }
    case 4800:
    case 3801: { /* (mach_)vm_allocate(addr, size, flags) */
        u64 a = id == 4800 ? ld64(msg + 32) : ARG(0), sz = id == 4800 ? ld64(msg + 40) : ARG(1);
        if (base) a = rt_off(a);
        u32 fl = id == 4800 ? ld32(msg + 48) : ARG(2);
        u64 got = 0;
        const u64 hp = 16384;
        sz = (sz + hp - 1) & ~(hp - 1);
        kr = KERN_NO_SPACE;
        /* (another task: its own choice, a 32-bit call's below 4 GB) */
        if (!base) {
            mach_vm_address_t h = a;
            kr = mach_vm_allocate(t, &h, sz, (int)fl);
            if (!kr && id == 3801 && h + sz > 0x100000000ull) {
                mach_vm_deallocate(t, h, sz);
                kr = KERN_NO_SPACE;
            }
            TR(1, "[rtask] vm_allocate in other task %#x: %#llx bytes -> %#llx (%#x)\n", t, (unsigned long long)sz,
                (unsigned long long)h, kr);
            if (id == 4800) {
                b[0] = (u32)kr;
                b[1] = kr ? 0 : (u32)(h >> 32);
                b[2] = kr ? 0 : (u32)h;
                reply(rp, id, 3, b);
            } else {
                b[0] = (u32)kr;
                b[1] = kr ? 0 : (u32)h;
                reply(rp, id, 2, b);
            }
            return 0;
        }
        if (fl & 1) { /* anywhere: the first free place in the arena */
            u64 g;
            for (g = REMOTE_LO; g + sz <= REMOTE_HI; g += hp) {
                mach_vm_address_t h = RT_BASE + g;
                if ((kr = mach_vm_allocate(t, &h, sz, VM_FLAGS_FIXED)) == KERN_SUCCESS) {
                    got = g;
                    break;
                }
            }
        } else {
            mach_vm_address_t h = RT_BASE + a;
            if ((kr = mach_vm_allocate(t, &h, sz, VM_FLAGS_FIXED)) == KERN_SUCCESS) got = a;
        }
        TR(1, "[rtask] vm_allocate in %#x: %#llx bytes -> %08llx (%#x)\n", t, (unsigned long long)sz, got, kr);
        if (id == 4800) {
            b[0] = (u32)kr;
            b[1] = (u32)(got >> 32);
            b[2] = (u32)got;
            reply(rp, id, 3, b);
        } else {
            b[0] = (u32)kr;
            b[1] = (u32)got;
            reply(rp, id, 2, b);
        }
        return 0;
    }
    case 4801:
    case 3802: { /* (mach_)vm_deallocate(addr, size): only the arena's */
        u64 a = id == 4801 ? ld64(msg + 32) : ARG(0), sz = id == 4801 ? ld64(msg + 40) : ARG(1);
        if (base) a = rt_off(a);
        kr = 0;
        if (!base)
            kr = mach_vm_deallocate(t, a, sz);
        else if (a >= REMOTE_LO && a < REMOTE_HI)
            kr = mach_vm_deallocate(t, RT_BASE + a, sz);
        TR(1, "[rtask] vm_deallocate in %#x: %08llx %#llx (%#x)\n", t, (unsigned long long)a, (unsigned long long)sz,
            kr);
        b[0] = (u32)kr;
        reply(rp, id, 1, b);
        return 0;
    }
    case 4806:
    case 3807: { /* (mach_)vm_write(addr, data OOL, count) */
        /* (32-bit OOL descriptor: address, size, flags; 64-bit: address, flags, size) */
        ga_t src = ldp(msg + 28);
        u32 cnt = ld32(msg + (WSZ == 8 ? 40 : 32)), dealloc = (*(u8 *)GPTR(msg + 36));
        u64 a = id == 4806 ? ld64(msg + (WSZ == 8 ? 52 : 48)) : ld32(msg + 48);
        if (base) a = rt_off(a);
        kr = mem_mapped(src, cnt) ? mach_vm_write(t, base + a, (vm_offset_t)(uintptr_t)GPTR(src), cnt)
                                  : KERN_INVALID_ADDRESS;
        if (dealloc && !kr) mem_free(src, cnt);
        TR(1, "[rtask] vm_write in %#x at %08llx: %u bytes (%#x)\n", t, (unsigned long long)a, cnt, kr);
        b[0] = (u32)kr;
        reply(rp, id, 1, b);
        return 0;
    }
    case 4808:
    case 3809: { /* (mach_)vm_read_overwrite(addr, size, data) -> outsize */
        u64 a = id == 4808 ? ld64(msg + 32) : ARG(0), sz = id == 4808 ? ld64(msg + 40) : ARG(1),
            d = id == 4808 ? ld64(msg + 48) : ARG(2);
        if (base) a = rt_off(a);
        mach_vm_size_t got = 0;
        kr = mem_mapped(ga_of(d), (ga_t)sz)
                 ? mach_vm_read_overwrite(t, base + a, sz, (mach_vm_address_t)(uintptr_t)GPTR(ga_of(d)), &got)
                 : KERN_INVALID_ADDRESS;
        if (id == 4808) {
            b[0] = (u32)kr;
            b[1] = (u32)(got >> 32);
            b[2] = (u32)got;
            reply(rp, id, 3, b);
        } else {
            b[0] = (u32)kr;
            b[1] = (u32)got;
            reply(rp, id, 2, b);
        }
        return 0;
    }
    case 4804:
    case 3805: { /* (mach_)vm_read(addr, size) -> data OOL, count */
        /* (a 64-bit caller may have sign-extended the 32-bit address: the pasteboard does, over 8 KB) */
        u64 a = id == 4804 ? ld64(msg + 32) : ARG(0), sz = id == 4804 ? ld64(msg + 40) : ARG(1);
        if (base) a = rt_off(a);
        vm_offset_t data = 0;
        mach_msg_type_number_t n = 0;
        kr = mach_vm_read(t, base + a, sz, &data, &n);
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
            return 0;
        }
        {
            struct {
                mach_msg_header_t h;
                mach_msg_body_t b;
                mach_msg_ool_descriptor_t d;
                u8 ndr[8];
                u32 cnt;
            } m;

            memset(&m, 0, sizeof m);
            m.h.msgh_bits =
                MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            m.h.msgh_remote_port = rp;
            m.h.msgh_id = (mach_msg_id_t)(id + 100);
            m.h.msgh_size = sizeof m;
            m.b.msgh_descriptor_count = 1;
            m.d.address = (void *)data;
            m.d.size = n;
            m.d.deallocate = 1;
            m.d.copy = MACH_MSG_VIRTUAL_COPY;
            m.d.type = MACH_MSG_OOL_DESCRIPTOR;
            m.cnt = __builtin_bswap32(n);
            if ((kr = mach_msg(
                     &m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL)))
                fprintf(stderr, "ppcx: vm_read reply not sent: %#x\n", kr);
        }
        return 0;
    }
    }
    return -1;
}

static int task_susp_count(void);

/* A request (id, in message msg) to this process's own task port: memory, threads, ports, exceptions, information,
   with the guest's view of them. 0: answered here; -1: for the kernel. */
static int task_msg(cpu_t *c, ga_t msg, u32 id) {
    u32 rp = ld32(msg + 12), b[16];
    if (id == 3402) {
        reply_task_threads(rp);
        return 0;
    }
    kern_return_t kr;
    (void)c;
    switch (id) {
    case 3801: { /* vm_allocate(addr, size, flags) */
        /* (its answer has 32 bits) */
        int was0 = mem_mapped(0, 1), md = vm_mode(ARG(2));
        u32 got = (u32)mem_alloc(ARG(0), ARG(1),
            md == MEM_ANYWHERE && !getenv("PPCX_NO_VMHPAGE") ? (WSZ == 8 ? MEM_LOW : MEM_ANYWHERE_HPAGE) : md);
        TR(1, "[mem] vm_allocate(%08x, %#x, flags %#x) -> %08x\n", ARG(0), ARG(1), ARG(2), got);
        b[0] = got || zero_ok(ARG(0), md, was0) ? KERN_SUCCESS : KERN_NO_SPACE;
        b[1] = got;
        reply(rp, id, 2, b);
        return 0;
    }
    /* vm_map(addr, size, mask, flags, offset, copy, cur, max, inh) + object port */
    case 3812: {
        u32 obj = ld32(msg + 28), addr = ld32(msg + 48), size = ld32(msg + 52), flags = ld32(msg + 60),
            off = ld32(msg + 64), got = 0;
        int was0 = mem_mapped(0, 1);
        if (!obj)
            got = WSZ == 8 && (flags & 1)
                      ? (u32)mem_alloc_al(addr, size, ld32(msg + 56) < GPAGE ? GPAGE : ld32(msg + 56) + 1, MEM_LOW)
                      : (u32)alloc_masked(addr, size, ld32(msg + 56), vm_mode(flags));
        else
            got = (u32)mem_map_object(obj, addr, size, off, vm_mode(flags));
        TR(1, "[mem] vm_map(obj %#x, addr %08x, size %#x, flags %#x, off %#x) -> %08x\n", obj, addr, size, flags, off,
            got);
        b[0] = got || zero_ok(addr, vm_mode(flags), was0) ? KERN_SUCCESS : KERN_NO_SPACE;
        b[1] = got;
        reply(rp, id, 2, b);
        return 0;
    }
    /* vm_map_64(addr, size, mask, flags, offset64, ...) + object port */
    case 3826: {
        u32 obj = ld32(msg + 28), addr = ld32(msg + 48), size = ld32(msg + 52), flags = ld32(msg + 60), got = 0;
        u64 off = ld64(msg + 64);
        if (!obj)
            got = WSZ == 8 && (flags & 1)
                      ? (u32)mem_alloc_al(addr, size, ld32(msg + 56) < GPAGE ? GPAGE : ld32(msg + 56) + 1, MEM_LOW)
                      : (u32)alloc_masked(addr, size, ld32(msg + 56), vm_mode(flags));
        else
            got = (u32)mem_map_object(obj, addr, size, off, vm_mode(flags));
        b[0] = got ? KERN_SUCCESS : KERN_NO_SPACE;
        b[1] = got;
        reply(rp, id, 2, b);
        return 0;
    }
    /* mach_vm_map(u64 addr, u64 size, u64 mask, flags, u64 offset, ...) + object */
    case 4811: {
        u64 a64 = ld64(msg + 48), off = ld64(msg + 76);
        u32 obj = ld32(msg + 28), flags = ld32(msg + 72);
        ga_t size = (ga_t)ld64(msg + 56), got = 0, addr;
        int ok = vm_args(&a64, ld64(msg + 56), vm_mode(flags));
        addr = ga_of(a64);
        if (!ok)
            ;
        else if (!obj)
            got = alloc_masked(addr, size, (ga_t)ld64(msg + 64), vm_mode(flags));
        else
            got = mem_map_object(obj, addr, size, off, vm_mode(flags));
        b[0] = got ? KERN_SUCCESS : KERN_NO_SPACE;
        b[1] = HI(got);
        b[2] = (u32)got;
        reply(rp, id, 3, b);
        return 0;
    }
    /* mach_make_memory_entry(_64)(size, offset, perm) + parent */
    case 3816:
    case 3825:
    case 4817: {
        /* complex: parent entry descriptor +28, NDR +40, then size, offset, permission */
        ga_t size = id != 3816 ? (ga_t)ld64(msg + 48) : ld32(msg + 48),
             off = id != 3816 ? ga_of(ld64(msg + 56)) : ld32(msg + 52);
        u32 perm = id != 3816 ? ld32(msg + 64) : ld32(msg + 56), ent = 0;
        memory_object_size_t sz = size;
        kr = mach_make_memory_entry_64(
            g_task, &sz, (memory_object_offset_t)(uintptr_t)GPTR(off), (vm_prot_t)perm, &ent, 0);
        TR(1, "[mem] make_memory_entry(%08llx, %#llx, perm %#x) -> %#x (%#x)\n", (u64)off, (u64)size, perm, ent, kr);
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
            return 0;
        }
        if (id != 3816) {
            b[0] = 0;
            b[1] = 0;
            b[2] = (u32)(sz >> 32);
            b[3] = (u32)sz;
            reply_port(rp, id, ent, MACH_MSG_TYPE_MOVE_SEND, 4, b);
        } else {
            b[0] = 0;
            b[1] = 0;
            b[2] = (u32)sz;
            reply_port(rp, id, ent, MACH_MSG_TYPE_MOVE_SEND, 3, b);
        }
        return 0;
    }
    /* (mach_)vm_machine_attribute(addr, size, attribute, value) -> value: a cache flush is all a program asks (gdb,
     * after a write) */
    case 3813:
    case 4812: {
        void jit_invalidate(u32 a, u32 len);
        u32 w = id == 4812, at = ARG(2 + 2 * w), v = ARG(3 + 2 * w);
        if (at == 1 /* MATTR_CACHE */ && v >= 6) jit_invalidate(ARG(w), ARG(1 + 2 * w));
        b[0] = at == 1 ? 0 : KERN_INVALID_ARGUMENT;
        b[1] = v;
        reply(rp, id, 2, b);
        return 0;
    }
    /* (mach_)vm_purgable_control(addr, control, state) -> state: nonvolatile (no purging here) */
    case 3830:
    case 4818:
        b[0] = 0;
        b[1] = 0;
        reply(rp, id, 2, b);
        return 0;
    /* vm_deallocate */
    case 3802:
        TR(1, "[mem] vm_deallocate(%08x, %#x)\n", ARG(0), ARG(1));
        mem_free(ARG(0), ARG(1));
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    case 3803: { /* vm_protect(address, size, set_maximum, new_protection) */
        b[0] = ARG(2) ? 0 : (mem_protect(ARG(0), ARG(1), (int)ARG(3)) ? 1 /* KERN_INVALID_ADDRESS */ : 0);
        reply(rp, id, 1, b);
        return 0;
    }
    /* mach_vm_protect(address 64, size 64, set_maximum, new_protection) */
    case 4802: {
        b[0] = ld32(msg + 48)
                   ? 0
                   : (bad_addr(ld64(msg + 32)) || ld64(msg + 40) >> SPAN_BITS ||
                                 mem_protect(ga_of(ld64(msg + 32)), (ga_t)ld64(msg + 40), (int)ld32(msg + 52))
                             ? 1
                             : 0);
        reply(rp, id, 1, b);
        return 0;
    }
    /* vm_inherit, msync, behavior_set */
    case 3804:
    case 3810:
    case 3811:
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    /* mach_vm_inherit, msync, behavior */
    case 4803:
    case 4809:
    case 4810:
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    case 3805:
    case 4804: { /* (mach_)vm_read(addr, size) -> data OOL (a copy), count */
        ga_t a = id == 4804 ? ga_of(ld64(msg + 32)) : ARG(0);
        u64 sz64 = id == 4804 ? ld64(msg + 40) : ARG(1);
        ga_t sz = (ga_t)sz64;

        struct {
            mach_msg_header_t h;
            mach_msg_body_t b;
            mach_msg_ool_descriptor_t d;
            u8 ndr[8];
            u32 cnt;
        } m;

        /* (its count has 32 bits) */
        if (sz64 >> 32) {
            b[0] = KERN_INVALID_ARGUMENT;
            reply(rp, id, 1, b);
            return 0;
        }
        if (!mem_mapped(a, sz)) {
            b[0] = KERN_INVALID_ADDRESS;
            reply(rp, id, 1, b);
            return 0;
        }
        memset(&m, 0, sizeof m);
        m.h.msgh_bits = MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
        m.h.msgh_remote_port = rp;
        m.h.msgh_id = (mach_msg_id_t)(id + 100);
        m.h.msgh_size = sizeof m;
        m.b.msgh_descriptor_count = 1;
        m.d.address = GPTR(a);
        m.d.size = sz;
        m.d.deallocate = 0;
        m.d.copy = MACH_MSG_PHYSICAL_COPY;
        m.d.type = MACH_MSG_OOL_DESCRIPTOR;
        m.cnt = __builtin_bswap32(sz);
        if ((kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL)))
            fprintf(stderr, "ppcx: vm_read reply not sent: %#x\n", kr);
        return 0;
    }
    /* (mach_)vm_write(addr, data OOL, count): Tiger's pasteboard keeps contents over 8 KB this way */
    case 3807:
    case 4806: {
        ga_t src = ldp(msg + 28), dst = id == 4806 ? ga_of(ld64(msg + (WSZ == 8 ? 52 : 48))) : ld32(msg + 48);
        u32 n = ld32(msg + (WSZ == 8 ? 40 : 32));
        if (!mem_mapped(src, n) || !mem_mapped(dst, n))
            b[0] = KERN_INVALID_ADDRESS;
        else if (!mem_writable(dst, n))
            b[0] = KERN_PROTECTION_FAILURE;
        else {
            guest_copy(dst, src, n);
            b[0] = 0;
        }
        if ((*(u8 *)GPTR(msg + 36)) && !b[0]) mem_free(src, n);
        reply(rp, id, 1, b);
        return 0;
    }
    case 3808:
    case 4807: { /* (mach_)vm_copy(src, size, dst) */
        int w = id == 4807;
        ga_t src = ARGW(w, 0), size = ARGN(w, 1), dst = ARGW(w, 2);
        if (!mem_mapped(src, size) || !mem_mapped(dst, size))
            b[0] = KERN_INVALID_ADDRESS;
        else if (!mem_writable(dst, size))
            b[0] = KERN_PROTECTION_FAILURE;
        else {
            guest_copy(dst, src, size);
            b[0] = 0;
        }
        reply(rp, id, 1, b);
        return 0;
    }
    case 3809:
    case 4808: { /* (mach_)vm_read_overwrite(addr, size, data) -> outsize */
        int w = id == 4808;
        ga_t src = ARGW(w, 0), size = ARGN(w, 1), dst = ARGW(w, 2);
        mach_vm_address_t d = 0;
        mach_msg_type_number_t n = 0;
        if (!mem_mapped(src, size) || !mem_mapped(dst, size)) {
            b[0] = KERN_INVALID_ADDRESS;
            b[1] = 0;
        } else if (!mem_writable(dst, size)) {
            b[0] = KERN_PROTECTION_FAILURE;
            b[1] = 0;
        } else if (size > 0x7fffffffu) {
            mach_vm_size_t done = 0;
            kr = mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)(uintptr_t)GPTR(src), size,
                (mach_vm_address_t)(uintptr_t)GPTR(dst), &done);
            b[0] = (u32)kr;
            b[1] = kr ? 0 : (u32)size;
        }
        /* a page that can't be read: an error, not a crash */
        else if ((kr = mach_vm_read(
                      mach_task_self(), (mach_vm_address_t)(uintptr_t)GPTR(src), size, (vm_offset_t *)&d, &n))) {
            b[0] = (u32)kr;
            b[1] = 0;
        } else {
            memmove(GPTR(dst), (void *)(uintptr_t)d, size);
            mach_vm_deallocate(mach_task_self(), d, n);
            b[0] = 0;
            b[1] = (u32)size;
        }
        if (w) {
            b[2] = b[1];
            b[1] = b[0] ? 0 : (u32)((u64)size >> 32);
        }
        reply(rp, id, 2 + (u32)w, b);
        return 0;
    }
    case 4800: { /* mach_vm_allocate(u64 addr, u64 size, flags) */
        u64 a = ld64(msg + 32);
        int md = vm_mode(ld32(msg + 48));
        ga_t got = vm_args(&a, ld64(msg + 40), md) ? mem_alloc(ga_of(a), (ga_t)ld64(msg + 40),
                                                         WSZ == 8 && md == MEM_ANYWHERE ? MEM_ANYWHERE_HPAGE : md)
                                                   : 0;
        TR(1, "[mem] mach_vm_allocate(%#llx, %#llx, flags %#x) -> %08llx\n", (unsigned long long)ld64(msg + 32),
            (unsigned long long)ld64(msg + 40), ld32(msg + 48), (u64)got);
        b[0] = got ? KERN_SUCCESS : KERN_NO_SPACE;
        b[1] = HI(got);
        b[2] = (u32)got;
        reply(rp, id, 3, b);
        return 0;
    }
    case 4801:
        if (!bad_addr(ld64(msg + 32))) mem_free(ga_of(ld64(msg + 32)), (ga_t)ld64(msg + 40));
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    /* vm_region(address, flavor, count): as vm_region_64 with the 32-bit
       basic info (8 words); it went unanswered (MIG_BAD_ID) */
    case 3800:
    /* vm_region_64(address, flavor, count): object name, address, size, info */
    case 3824: {
        u32 addr = ARG(0), cnt = ARG(2), k;
        ga_t start, len;
        if (id == 3800 && cnt > 8) cnt = 8;
        if (!mem_region(addr, &start, &len)) {
            b[0] = KERN_INVALID_ADDRESS;
            reply(rp, id, 1, b);
            return 0;
        }
        if (cnt > 10) cnt = 10;
        /* (its answer has 32 bits) */
        if (WSZ == 8 && (start >> 32 || len >> 32)) {
            b[0] = KERN_INVALID_ADDRESS;
            reply(rp, id, 1, b);
            return 0;
        }
        b[0] = 0;
        b[1] = 0;
        b[2] = (u32)start;
        b[3] = (u32)len;
        b[4] = cnt;
        for (k = 0; k < cnt; k++) b[5 + k] = 0;
        /* prot rw, max rwx, inherit copy */
        if (cnt > 0) b[5] = 3;
        if (cnt > 1) b[6] = 7;
        if (cnt > 2) b[7] = 1;
        reply_port(rp, id, 0, MACH_MSG_TYPE_MOVE_SEND, 5 + cnt, b);
        return 0;
    }
    /* (mach_)vm_region_recurse(_64)(address, depth, count): address, size, depth, info (no submaps) */
    case 4815:
    case 3821:
    case 3822: {
        u32 w[40], cnt = ld32(msg + (id == 4815 ? 44 : 40)), k, n;
        ga_t addr = id == 4815 ? region_from(ld64(msg + 32)) : ARG(0), start, len;
        if ((id == 4815 && WSZ == 4 && ld64(msg + 32) >> 32 != 0) || !mem_region(addr, &start, &len)) {
            b[0] = KERN_INVALID_ADDRESS;
            reply(rp, id, 1, b);
            return 0;
        }
        TR(1, "[mem] region_recurse %08llx -> %08llx %#llx\n", (u64)addr, (u64)start, (u64)len);
        if (cnt > 19) cnt = 19;
        memset(w, 0, sizeof w);
        if (id == 4815) {
            w[1] = HI(start);
            w[2] = (u32)start;
            w[3] = (u32)((u64)len >> 32);
            w[4] = (u32)len;
            w[6] = cnt;
            n = 7;
        } else {
            w[1] = (u32)start;
            w[2] = (u32)len;
            w[4] = cnt;
            n = 5;
        }
        /* prot rw, max rwx, inherit copy */
        for (k = 0; k < cnt; k++) w[n + k] = k == 0 ? 3 : k == 1 ? 7 : k == 2 ? 1 : 0;
        reply(rp, id, n + cnt, w);
        return 0;
    }
    /* mach_vm_region(u64 address, flavor, count): object name, u64 address, u64 size, info */
    case 4816: {
        /* (iDVD 7's vmutils asks it while creating a project; it went unanswered) */
        u32 cnt = ld32(msg + 44), k;
        ga_t addr = region_from(ld64(msg + 32)), start, len;
        if ((WSZ == 4 && ld64(msg + 32) >> 32 != 0) || !mem_region(addr, &start, &len)) {
            b[0] = KERN_INVALID_ADDRESS;
            reply(rp, id, 1, b);
            return 0;
        }
        if (cnt > 9) cnt = 9; /* (VM_REGION_BASIC_INFO_COUNT_64; b holds 16) */
        b[0] = 0;
        b[1] = 0;
        b[2] = HI(start);
        b[3] = (u32)start;
        b[4] = (u32)((u64)len >> 32);
        b[5] = (u32)len;
        b[6] = cnt;
        for (k = 0; k < cnt; k++) b[7 + k] = 0;
        /* prot rw, max rwx, inherit copy */
        if (cnt > 0) b[7] = 3;
        if (cnt > 1) b[8] = 7;
        if (cnt > 2) b[9] = 1;
        reply_port(rp, id, 0, MACH_MSG_TYPE_MOVE_SEND, 7 + cnt, b);
        return 0;
    }
    /* ports: the host's own calls on our task */
    case 3201: {
        mach_port_type_t t = 0;
        kr = mach_port_type(g_task, ARG(0), &t);
        b[0] = (u32)kr;
        b[1] = t;
        reply(rp, id, 2, b);
        return 0;
    }
    case 3202:
        b[0] = (u32)mach_port_rename(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    case 3203:
        b[0] = (u32)mach_port_allocate_name(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    case 3204: {
        mach_port_t p = 0;
        kr = mach_port_allocate(g_task, ARG(0), &p);
        b[0] = (u32)kr;
        b[1] = p;
        reply(rp, id, 2, b);
        return 0;
    }
    case 3205:
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        b[0] = (u32)mach_port_destroy(g_task, ARG(0));
        reply(rp, id, 1, b);
        return 0;
#pragma clang diagnostic pop
    /* (our host, task and clock names come from the traps without a reference each time: a guest's
       deallocate of mach_host_self() dropped the one reference, and the next IOMasterPort found no
       host port - IONotificationPortCreate gave NULL and Transmission crashed in DesktopServices) */
    case 3206:
        /* (nor a thread's own name, which its trap gives without one either, and macOS pins: under its enhanced
           security a deallocate of it ends the process. tests/ppc/pwrq) */
        b[0] = ARG(0) == g_host || ARG(0) == g_task || ARG(0) == g_clock || (g_calclock && ARG(0) == g_calclock) ||
                       is_thread_port(ARG(0))
                   ? 0
                   : (u32)mach_port_deallocate(g_task, ARG(0));
        reply(rp, id, 1, b);
        return 0;
    case 3207: {
        mach_port_urefs_t r = 0;
        kr = mach_port_get_refs(g_task, ARG(0), ARG(1), &r);
        b[0] = (u32)kr;
        b[1] = r;
        reply(rp, id, 2, b);
        return 0;
    }
    case 3208:
        b[0] = (u32)mach_port_mod_refs(g_task, ARG(0), ARG(1), (mach_port_delta_t)ARG(2));
        reply(rp, id, 1, b);
        return 0;
    case 3210:
        b[0] = (u32)mach_port_set_mscount(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    /* get_set_status(name) -> members OOL, count (CFRunLoop's description) */
    case 3211: {
        mach_port_name_array_t mem = 0;
        mach_msg_type_number_t n = 0, k;
        kr = mach_port_get_set_status(g_task, ARG(0), &mem, &n);
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
            return 0;
        }
        for (k = 0; k < n; k++) mem[k] = __builtin_bswap32(mem[k]); /* (the guest reads the names big-endian) */
        {
            struct {
                mach_msg_header_t h;
                mach_msg_body_t b;
                mach_msg_ool_descriptor_t d;
                u8 ndr[8];
                u32 cnt;
            } m;

            memset(&m, 0, sizeof m);
            m.h.msgh_bits =
                MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            m.h.msgh_remote_port = rp;
            m.h.msgh_id = (mach_msg_id_t)(id + 100);
            m.h.msgh_size = sizeof m;
            m.b.msgh_descriptor_count = 1;
            m.d.address = mem;
            m.d.size = n * 4;
            m.d.deallocate = 1;
            m.d.copy = MACH_MSG_VIRTUAL_COPY;
            m.d.type = MACH_MSG_OOL_DESCRIPTOR;
            m.cnt = __builtin_bswap32(n);
            if ((kr = mach_msg(
                     &m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL)))
                fprintf(stderr, "ppcx: get_set_status reply not sent: %#x\n", kr);
        }
        return 0;
    }
    case 3212:
        b[0] = (u32)mach_port_move_member(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    /* request_notification(name, msgid, sync) + notify port desc -> previous */
    case 3213: {
        /* complex request: desc at +28 (notify), NDR +40, name +48, msgid +52, sync +56 */
        mach_port_t prev = 0;
        u32 notify = ld32(msg + 28), ndisp = (ld32(msg + 36) >> 8) & 0xff;
        kr = mach_port_request_notification(
            g_task, ld32(msg + 48), (mach_msg_id_t)ld32(msg + 52), ld32(msg + 56), notify, ndisp, &prev);
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
        } else
            reply_port(rp, id, prev, MACH_MSG_TYPE_MOVE_SEND_ONCE, 0, 0);
        return 0;
    }
    /* insert_right(name) + poly port desc: desc +28, NDR +40, name +48 */
    case 3214: {
        b[0] = (u32)mach_port_insert_right(g_task, ld32(msg + 48), ld32(msg + 28), (ld32(msg + 36) >> 8) & 0xff);
        reply(rp, id, 1, b);
        return 0;
    }
    /* extract_right(name, msgt_name) -> poly port (iWeb's CFNetwork) */
    case 3215: {
        mach_port_t p = 0;
        mach_msg_type_name_t got = 0;
        kr = mach_port_extract_right(g_task, ARG(0), ARG(1), &p, &got);
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
        } else
            reply_port(rp, id, p, got, 0, 0);
        return 0;
    }
    case 3216:
        b[0] = (u32)mach_port_set_seqno(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    case 3217: { /* get_attributes(name, flavor, count) -> count, info */
        integer_t info[16];
        mach_msg_type_number_t n = ARG(2), k;
        if (n > 16) n = 16;
        memset(info, 0, sizeof info);
        kr = mach_port_get_attributes(g_task, ARG(0), (mach_port_flavor_t)ARG(1), info, &n);
        b[0] = (u32)kr;
        b[1] = kr ? 0 : n;
        for (k = 0; !kr && k < n && k < 12; k++) b[2 + k] = (u32)info[k];
        reply(rp, id, kr ? 2 : 2 + (n < 12 ? n : 12), b);
        return 0;
    }
    case 3218: { /* set_attributes(name, flavor, count, info[count]) */
        integer_t info[16];
        u32 n = ARG(2), k;
        if (n > 16) n = 16;
        for (k = 0; k < n; k++) info[k] = (integer_t)ARG(3 + k);
        b[0] = (u32)mach_port_set_attributes(g_task, ARG(0), (mach_port_flavor_t)ARG(1), info, n);
        reply(rp, id, 1, b);
        return 0;
    }
    case 3226:
        b[0] = (u32)mach_port_insert_member(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    case 3227:
        b[0] = (u32)mach_port_extract_member(g_task, ARG(0), ARG(1));
        reply(rp, id, 1, b);
        return 0;
    /* (the context: 64 bits) */
    case 3228: {
        mach_port_context_t ctx = 0;
        kr = mach_port_get_context(g_task, ARG(0), &ctx);
        b[0] = (u32)kr;
        b[1] = (u32)((u64)ctx >> 32);
        b[2] = (u32)ctx;
        reply(rp, id, 3, b);
        return 0;
    }
    case 3229:
        b[0] = (u32)mach_port_set_context(g_task, ARG(0), ld64(msg + 36));
        reply(rp, id, 1, b);
        return 0;
    /* the task */
    /* mach_ports_lookup: none registered */
    case 3404:
        b[0] = KERN_FAILURE;
        reply(rp, id, 1, b);
        return 0;
    /* task_info(flavor, count): basic info (4: 32-bit, 5: 64-bit) and thread
       times (3) from this process's own (resident memory and CPU time - an
       activity monitor or a memory check saw fixed numbers); the virtual size
       as a 32-bit process could have it. Zeros otherwise. */
    case 3405: {
        u32 n = ARG(1), k, fl = ARG(0);
        if (n > 12) n = 12;
        b[0] = 0;
        b[1] = n;
        for (k = 0; k < n; k++) b[2 + k] = 0;
        if (fl == 4 || fl == 5 || fl == 3) {
            struct mach_task_basic_info bi;
            mach_msg_type_number_t bn = MACH_TASK_BASIC_INFO_COUNT;
            struct task_thread_times_info tt;
            mach_msg_type_number_t tn = TASK_THREAD_TIMES_INFO_COUNT;
            u64 virt = 0x10000000, res = 0x01000000;
            u32 us = 0, uus = 0, ss = 0, sus = 0;
            if (!task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&bi, &bn)) {
                res = bi.resident_size;
                virt = bi.virtual_size;
                us = (u32)bi.user_time.seconds;
                uus = (u32)bi.user_time.microseconds;
                ss = (u32)bi.system_time.seconds;
                sus = (u32)bi.system_time.microseconds;
            }
            if (!task_info(mach_task_self(), TASK_THREAD_TIMES_INFO, (task_info_t)&tt, &tn)) {
                us += (u32)tt.user_time.seconds;
                uus += (u32)tt.user_time.microseconds;
                ss += (u32)tt.system_time.seconds;
                sus += (u32)tt.system_time.microseconds;
                us += uus / 1000000;
                uus %= 1000000;
                ss += sus / 1000000;
                sus %= 1000000;
            }
            if (virt > 0xF0000000ull) virt = 0xF0000000ull;
            if (res > virt) res = virt;
            if (fl == 3) {
                u32 v[4] = {us, uus, ss, sus};
                for (k = 0; k < n && k < 4; k++) b[2 + k] = v[k];
            } else if (fl == 4) {
                u32 v[8] = {(u32)task_susp_count(), (u32)virt, (u32)res, us, uus, ss, sus, 1 /* POLICY_TIMESHARE */};
                for (k = 0; k < n && k < 8; k++) b[2 + k] = v[k];
            } else {
                u32 v[10] = {(u32)task_susp_count(), (u32)(virt >> 32), (u32)virt, (u32)(res >> 32), (u32)res, us, uus,
                    ss, sus, 1};
                for (k = 0; k < n && k < 10; k++) b[2 + k] = v[k];
            }
        }
        reply(rp, id, 2 + n, b);
        return 0;
    }
    case 3409: { /* task_get_special_port(which) */
        mach_port_t p = 0;
        u32 which = ARG(0);
        if (which == TASK_BOOTSTRAP_PORT)
            p = bootstrap_port;
        else if (which == TASK_KERNEL_PORT)
            p = g_task;
        else
            task_get_special_port(g_task, (int)which, &p);
        reply_port(rp, id, p, MACH_MSG_TYPE_COPY_SEND, 0, 0);
        return 0;
    }
    /* task_set_special_port: accepted (ours stay) */
    case 3410:
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    case 3411: { /* thread_create: a suspended thread (thread.c) */
        u32 thr_create_suspended(cpu_t *);
        u32 p = thr_create_suspended(c);
        if (!p) {
            b[0] = (u32)KERN_RESOURCE_SHORTAGE;
            reply(rp, id, 1, b);
            return 0;
        }
        reply_port(rp, id, p, MACH_MSG_TYPE_COPY_SEND, 0, 0);
        return 0;
    }
    /* thread_create_running(flavor, count, state[]): 10.4's pthread_create */
    case 3412: {
        u32 thr_create_suspended(cpu_t *);
        int thr_resume_suspended(u32);
        cpu_t *thr_suspended_cpu(u32), *t;
        u32 p;
        reg_t v[40];
        if (ARG(0) != TS_FLAVOR || ARG(1) < TS_WORDS) {
            b[0] = (u32)KERN_INVALID_ARGUMENT;
            reply(rp, id, 1, b);
            return 0;
        }
        if (!(p = thr_create_suspended(c)) || !(t = thr_suspended_cpu(p))) {
            b[0] = (u32)KERN_RESOURCE_SHORTAGE;
            reply(rp, id, 1, b);
            return 0;
        }
        ts_get(msg + 40, v);
        ts_set(t, v);
        thr_resume_suspended(p);
        reply_port(rp, id, p, MACH_MSG_TYPE_COPY_SEND, 0, 0);
        return 0;
    }
    /* set / swap exception ports: accepted (libSystem's calls are answered in gexc.c) */
    case 3413:
    case 3415:
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    case 3418: { /* semaphore_create(policy, value) */
        semaphore_t s = 0;
        kr = semaphore_create(g_task, &s, (int)ARG(0), (int)ARG(1));
        if (kr) {
            b[0] = (u32)kr;
            reply(rp, id, 1, b);
        } else
            reply_port(rp, id, s, MACH_MSG_TYPE_MOVE_SEND, 0, 0);
        return 0;
    }
    /* semaphore_destroy(port desc) */
    case 3419:
        b[0] = (u32)semaphore_destroy(g_task, ld32(msg + 28));
        reply(rp, id, 1, b);
        return 0;
    }
    return -1;
}

/* A request to the host port: statistics, processor and memory information as a PowerPC Mac gives them. 0: answered
   here; -1: for the kernel. */
static int host_msg(cpu_t *c, ga_t msg, u32 id) {
    u32 rp = ld32(msg + 12), b[24];
    (void)c;
    switch (id) {
    /* host_statistics(flavor, count): this Mac's, in 4 KB pages (Keynote asks
       for HOST_VM_INFO with its OpenGL charts) */
    case 216: {
        natural_t d[20];
        mach_msg_type_number_t n = ARG(1) < 20 ? ARG(1) : 20;
        u32 k;
        kern_return_t r;
        r = host_statistics(mach_host_self(), (host_flavor_t)ARG(0), (host_info_t)d, &n);
        if (r) {
            b[0] = (u32)r;
            reply(rp, id, 1, b);
            return 0;
        }
        if (ARG(0) == HOST_VM_INFO) {
            vm_size_t ps = 0;
            host_page_size(mach_host_self(), &ps);
            if (ps > 4096)
                for (k = 0; k < n; k++)
                    if (k < 4 || k == 12 || k == 13) d[k] *= (natural_t)(ps / 4096);
        }
        if (n > 20) n = 20;
        b[0] = 0;
        b[1] = n;
        for (k = 0; k < n && k < 22; k++) b[2 + k] = d[k];
        reply(rp, id, 2 + n, b);
        return 0;
    }
    case 201: { /* host_kernel_version: a string of up to 512 bytes */
        const char *v = guest_kversion();
        u32 w[132], n = (u32)strlen(v) + 1, k;
        memset(w, 0, sizeof w);
        w[1] = 0;
        w[2] = n;
        memcpy(w + 3, v, n);
        for (k = 0; k < (n + 3) / 4; k++) w[3 + k] = __builtin_bswap32(w[3 + k]);
        reply(rp, id, 3 + (n + 3) / 4, w);
        return 0;
    }
    /* host_page_size */
    case 202:
        b[0] = 0;
        b[1] = 4096;
        reply(rp, id, 2, b);
        return 0;
    /* host_processor_info(flavor) -> count, info OOL, infoCnt: this Mac's
       (CPU meters: PROCESSOR_CPU_LOAD_INFO), for as many processors as the
       guest is told it has, the words big-endian. It went unanswered. */
    case 204: {
        natural_t np = 0;
        processor_info_array_t info = 0;
        mach_msg_type_number_t cnt = 0, per, k;
        kern_return_t kr;
        kr = host_processor_info(mach_host_self(), (processor_flavor_t)ARG(0), &np, &info, &cnt);
        if (kr || !np) {
            b[0] = (u32)(kr ? kr : KERN_FAILURE);
            reply(rp, id, 1, b);
            return 0;
        }
        per = cnt / np;
        if (np > (natural_t)guest_ncpu()) { np = (natural_t)guest_ncpu(); }
        cnt = np * per;
        for (k = 0; k < cnt; k++) info[k] = (integer_t)__builtin_bswap32((u32)info[k]);
        {
            struct {
                mach_msg_header_t h;
                mach_msg_body_t b;
                mach_msg_ool_descriptor_t d;
                u8 ndr[8];
                u32 np, cnt;
            } m;

            memset(&m, 0, sizeof m);
            m.h.msgh_bits =
                MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            m.h.msgh_remote_port = rp;
            m.h.msgh_id = (mach_msg_id_t)(id + 100);
            m.h.msgh_size = sizeof m;
            m.b.msgh_descriptor_count = 1;
            m.d.address = (void *)info;
            m.d.size = cnt * 4;
            m.d.deallocate = 1;
            m.d.copy = MACH_MSG_VIRTUAL_COPY;
            m.d.type = MACH_MSG_OOL_DESCRIPTOR;
            m.np = __builtin_bswap32(np);
            m.cnt = __builtin_bswap32(cnt);
            if ((kr = mach_msg(
                     &m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL)))
                fprintf(stderr, "ppcx: host_processor_info reply not sent: %#x\n", kr);
        }
        return 0;
    }
    /* the IOKit master port (IOMasterPort is answered at its entry) */
    case 205: {
        mach_port_t m = 0;
        kern_return_t kr = io_master(&m);
        if (kr || !getenv("PPCX_IOMASTER_MSG")) {
            b[0] = (u32)(kr ? kr : KERN_FAILURE);
            reply(rp, id, 1, b);
        } else
            reply_port(rp, id, m, MACH_MSG_TYPE_COPY_SEND, 0, 0);
        return 0;
    }
    /* host_request_notification(type, port): passed to the kernel (10.6's
       SyncServer asks for HOST_NOTIFY_CALENDAR_CHANGE) */
    case 217: {
        u32 port = ld32(msg + 28), type = ld32(msg + 48);
        b[0] = (ld32(msg) & MACH_MSGH_BITS_COMPLEX)
                   ? (u32)host_request_notification(mach_host_self(), (host_flavor_t)type, port)
                   : (u32)MIG_BAD_ARGUMENTS;
        TR(1, "[mach] host_request_notification(%u, %#x) -> %#x\n", type, port, b[0]);
        reply(rp, id, 1, b);
        return 0;
    }
    /* host_get_clock_service(id): the calendar clock is its own (it was the system clock for every id, and
       clock_get_time on CALENDAR_CLOCK gave the uptime - a date in 1970) */
    case 206:
        reply_port(rp, id, ARG(0) == CALENDAR_CLOCK && g_calclock && !getenv("PPCX_NO_CALCLOCK") ? g_calclock : g_clock,
            MACH_MSG_TYPE_COPY_SEND, 0, 0);
        return 0;
    case 200: { /* host_info(flavor, count) */
        u32 flavor = ARG(0);
        TR(1, "[mach] host_info flavor %u count %u\n", flavor, ARG(1));
        /* HOST_BASIC_INFO: max_cpus avail_cpus memory_size cpu_type cpu_subtype ... */
        if (flavor == 1) {
            /* max_cpus avail_cpus memory_size cpu_type cpu_subtype cpu_threadtype physical_cpu(_max) logical_cpu(_max)
               max_mem (64-bit): as many words as asked for (the count said 10 while 11 went: MIG_TYPE_ERROR, and
               MPProcessors fell back to 1) */
            u32 want = ARG(1), nc = (u32)guest_ncpu(), k;
            const u32 v[12] = {nc, nc, 0x80000000u, 18, WSZ == 8 ? 100 : 10 /* (970; 7450) */, 0, nc, nc, nc, nc,
                (u32)(guest_memsize() >> 32), (u32)guest_memsize()};
            if (want > 12) want = 12;
            b[0] = 0;
            b[1] = want;
            for (k = 0; k < want; k++) b[2 + k] = v[k];
            reply(rp, id, 2 + want, b);
            return 0;
        }
        /* HOST_SCHED_INFO */
        if (flavor == 3) {
            b[0] = 0;
            b[1] = 2;
            b[2] = 10;
            b[3] = 10;
            reply(rp, id, 4, b);
            return 0;
        }
        if (flavor == 5) { /* HOST_PRIORITY_INFO (xnu sched.h values) */
            static const u32 pri[8] = {80, 80, 64, 31, 0, 0, 0, 95};
            int k;
            b[0] = 0;
            b[1] = 8;
            for (k = 0; k < 8; k++) b[2 + k] = pri[k];
            reply(rp, id, 10, b);
            return 0;
        }
        b[0] = KERN_INVALID_ARGUMENT;
        reply(rp, id, 1, b);
        return 0;
    }
    }
    return -1;
}

static int calclock_msg(cpu_t *c, ga_t msg, u32 id) { /* the calendar clock: the time of day */
    u32 rp = ld32(msg + 12), b[4];
    (void)c;
    switch (id) {
    case 1000: {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        b[0] = 0;
        b[1] = (u32)ts.tv_sec;
        b[2] = (u32)ts.tv_nsec;
        reply(rp, id, 3, b);
        return 0;
    }
    case 1001:
        b[0] = 0;
        b[1] = 1;
        b[2] = 1000;
        reply(rp, id, 3, b);
        return 0;
    }
    return -1;
}

static int clock_msg(cpu_t *c, ga_t msg, u32 id) {
    u32 rp = ld32(msg + 12), b[4];
    (void)c;
    switch (id) {
    /* clock_get_time (the system clock: uptime) */
    case 1000: {
        struct timespec ts;
        clock_gettime(CLOCK_UPTIME_RAW, &ts);
        b[0] = 0;
        b[1] = (u32)ts.tv_sec;
        b[2] = (u32)ts.tv_nsec;
        reply(rp, id, 3, b);
        return 0;
    }
    /* clock_get_attributes: resolution */
    case 1001:
        b[0] = 0;
        b[1] = 1;
        b[2] = 1000;
        reply(rp, id, 3, b);
        return 0;
    }
    return -1;
}

static struct {
    u32 port;
    cpu_t *c;
} g_cpus[1024];

static int g_ncpus;
static pthread_mutex_t g_cpumu = PTHREAD_MUTEX_INITIALIZER;

void mach_note_cpu(cpu_t *c) {
    int k, ended = -1; /* (ended: a place that a thread which has ended left) */
    pthread_mutex_lock(&g_cpumu);
    for (k = 0; k < g_ncpus; k++) {
        if (g_cpus[k].port == c->thread_port || g_cpus[k].c == c) break;
        if (ended < 0 && !g_cpus[k].c) ended = k;
    }
    if (k == g_ncpus && ended >= 0)
        k = ended;
    else if (k == g_ncpus && g_ncpus < 1024)
        g_ncpus++;
    if (k < 1024) {
        g_cpus[k].port = c->thread_port;
        g_cpus[k].c = c;
    }
    pthread_mutex_unlock(&g_cpumu);
}

static void dbg_fork_child(void);

void mach_forget_cpu(cpu_t *c) { /* a thread that ends */
    int k;
    pthread_mutex_lock(&g_cpumu);
    for (k = 0; k < g_ncpus; k++)
        if (g_cpus[k].c == c) {
            g_cpus[k].c = 0;
            g_cpus[k].port = 0;
        }
    pthread_mutex_unlock(&g_cpumu);
}

/* After vfork the child still uses its parent's names, for in 10.5 it is the parent's task until it execs: the task
   (a thread's name in the new task: Xcode's jam got no memory there), and the reply port, which was not inherited.
   Until the child asks for its own task (fork's mach_init does at once). */
static mach_port_t g_ptask;

static void vfork_names(ga_t msg, u32 *remote) {
    u32 rp = ld32(msg + 12);
    mach_port_type_t t;
    if (*remote != g_ptask) return;
    *remote = g_task;
    st32(msg + 8, g_task);
    if (rp && mach_port_type(g_task, rp, &t) == KERN_INVALID_NAME &&
        !mach_port_allocate_name(g_task, MACH_PORT_RIGHT_RECEIVE, rp))
        mach_port_insert_right(g_task, rp, rp, MACH_MSG_TYPE_MAKE_SEND);
}

/* fork: 0 before (the locks taken), 1 in the parent, 2 in the child: a new task, only this thread */
void mach_fork(int ph, cpu_t *c) {
    if (ph == 0) {
        pthread_mutex_lock(&g_thports_lock);
        pthread_mutex_lock(&g_cpumu);
        return;
    }
    if (ph == 1) {
        pthread_mutex_unlock(&g_cpumu);
        pthread_mutex_unlock(&g_thports_lock);
        return;
    }
    pthread_mutex_init(&g_thports_lock, 0);
    pthread_mutex_init(&g_cpumu, 0);
    g_ptask = g_task;
    g_task = 0;
    g_host = 0;
    g_clock = 0;
    mach_setup();
    if (g_ptask == g_task) g_ptask = 0;
    g_nthports = 0;
    g_ncpus = 0;
    t_kreply = 0;
    dbg_fork_child();
    if (c) {
        c->thread_port = mach_thread_port();
        mach_note_cpu(c);
    }
}

/* the guest threads. Their cpu_t are freed as they end: who touches one holds the list meanwhile (mach_cpus_hold(1) ...
 * (0)) */
void mach_cpus_hold(int on) {
    if (on)
        pthread_mutex_lock(&g_cpumu);
    else
        pthread_mutex_unlock(&g_cpumu);
}

int mach_cpu_list_held(cpu_t **cs, u32 *ports, int max) {
    int k, n;
    for (k = n = 0; k < g_ncpus && n < max; k++)
        if (g_cpus[k].c && g_cpus[k].port) {
            cs[n] = g_cpus[k].c;
            ports[n] = g_cpus[k].port;
            n++;
        }
    return n;
}

int mach_cpu_list(cpu_t **cs, u32 *ports, int max) {
    int n;
    mach_cpus_hold(1);
    n = mach_cpu_list_held(cs, ports, max);
    mach_cpus_hold(0);
    return n;
}

static cpu_t *cpu_of_port(u32 p) {
    int k;
    cpu_t *r = 0;
    pthread_mutex_lock(&g_cpumu);
    for (k = 0; k < g_ncpus; k++)
        if (g_cpus[k].port == p) {
            r = g_cpus[k].c;
            break;
        }
    pthread_mutex_unlock(&g_cpumu);
    return r;
}

static void susp_wait(cpu_t *t, u32 tp) { /* a thread asked to stop (sig_susp_begin): until it has */
    int k;
    for (k = 0; k < 4000 && !t->parked; k++) {
        if (t->insc && !t->hsusp) { /* in a system call: hold it there */
            if (thread_suspend(tp) == KERN_SUCCESS) {
                if (t->insc) {
                    t->hsusp = 1;
                    break;
                }
                thread_resume(tp); /* (it had just come out: wait for its check) */
            }
        }
        usleep(50);
    }
    if (!t->parked && !t->hsusp && thread_suspend(tp) == KERN_SUCCESS) t->hsusp = 1; /* (0.2 s: as before) */
    if (t->hsusp && __sync_bool_compare_and_swap(&t->susp_counted, 1, 0)) sig_poke_susp(-1);
}

/* dbg.h: a debugger's program; its task_suspend count */
extern int g_dbg;
static int g_dbgsusp;

static int task_susp_count(void) {
    return g_dbgsusp;
}

/* A request to one of the guest's threads: registers, information, suspend, resume, policy. 0: answered here; -1:
   for the kernel. */
static int thread_msg(cpu_t *c, ga_t msg, u32 id) {
    u32 rp = ld32(msg + 12), b[160];
    switch (id) {
    /* thread_get_state(flavor, old_stateCnt) -> RetCode, stateCnt, state[] */
    case 3603: {
        cpu_t *t = cpu_of_port(ld32(msg + 8));
        u32 fl = ARG(0), max = ARG(1), n = 0, k;
        if (!t) {
            b[0] = (u32)KERN_INVALID_ARGUMENT;
            reply(rp, id, 1, b);
            return 0;
        }
        if (fl == TS_FLAVOR && max >= TS_WORDS) {
            reg_t v[40] = {canon(t->pc), (t->bb ? t->msr : 0x0000d030) | (t->exc_wait ? t->exc_srr1 : 0)};
            for (k = 0; k < 32; k++) v[2 + k] = t->gpr[k];
            v[34] = t->cr;
            v[35] = t->xer;
            v[36] = t->lr;
            v[37] = t->ctr;
            v[39] = t->vrsave;
            ts_put(b + 2, v);
            n = TS_WORDS;
        } else if (WSZ == 4 && fl == 5 &&
                   max >= 76) { /* PPC_THREAD_STATE64 of a 32-bit program (gdb asks for it on a G5) */
            u64 q[37];
            memset(q, 0, sizeof q);
            q[0] = t->pc;
            q[1] = 0xd030 | (t->exc_wait ? t->exc_srr1 : 0);
            for (k = 0; k < 32; k++) q[2 + k] = (u32)t->gpr[k];
            for (k = 0; k < 34; k++) {
                b[2 + 2 * k] = (u32)(q[k] >> 32);
                b[3 + 2 * k] = (u32)q[k];
            }
            b[70] = t->cr;
            b[71] = 0;
            b[72] = t->xer;
            b[73] = 0;
            b[74] = (u32)t->lr;
            b[75] = 0;
            b[76] = (u32)t->ctr;
            b[77] = t->vrsave;
            n = 76;
        } else if (WSZ == 8 && fl == 1 && max >= 40) { /* PPC_THREAD_STATE of a 64-bit program: the low words */
            b[2] = (u32)t->pc;
            b[3] = 0xd030;
            for (k = 0; k < 32; k++) b[4 + k] = (u32)t->gpr[k];
            b[36] = t->cr;
            b[37] = t->xer;
            b[38] = (u32)t->lr;
            b[39] = (u32)t->ctr;
            b[40] = 0;
            b[41] = t->vrsave;
            n = 40;
        } else if (fl == 6 && max >= 8) {
            for (k = 0; k < 8; k++) b[2 + k] = 0;
            n = 8; /* PPC_EXCEPTION_STATE64: dar (64) dsisr exception */
            if (t->exc_wait) {
                b[2] = HI(t->exc_dar);
                b[3] = t->exc_dar;
                b[4] = t->exc_dsisr;
                b[5] = t->exc_vec;
            }
        }
        /* PPC_EXCEPTION_STATE: dar dsisr exception */
        else if (fl == 3 && max >= 8) {
            for (k = 0; k < 8; k++) b[2 + k] = 0;
            n = 8;
            if (t->exc_wait) {
                b[2] = t->exc_dar;
                b[3] = t->exc_dsisr;
                b[4] = t->exc_vec;
            }
        } else if (fl == 2 && max >= 66) { /* PPC_FLOAT_STATE: f0-f31, fpscr_pad, fpscr */
            for (k = 0; k < 32; k++) {
                b[2 + 2 * k] = (u32)(t->fpr[k] >> 32);
                b[3 + 2 * k] = (u32)t->fpr[k];
            }
            b[66] = 0;
            b[67] = t->fpscr;
            n = 66;
        } else if (fl == 4 && max >= 144) { /* PPC_VECTOR_STATE: v0-v31, vscr, pad, vrvalid, pad */
            for (k = 0; k < 128; k++) {
                u32 w;
                memcpy(&w, (u8 *)t->vr[k / 4] + 4 * (k % 4), 4);
                b[2 + k] = __builtin_bswap32(w);
            }
            for (k = 128; k < 144; k++) b[2 + k] = 0;
            b[2 + 131] = t->vscr;
            b[2 + 136] = 0xffffffffu;
            n = 144;
        }
        if (!n) {
            b[0] = (u32)KERN_INVALID_ARGUMENT;
            reply(rp, id, 1, b);
            return 0;
        }
        b[0] = 0;
        b[1] = n;
        reply(rp, id, 2 + n, b);
        return 0;
    }
    /* thread_terminate: of the calling thread (fontworker ends its main thread
       this way and lives on in its others); another thread's is refused */
    case 3600:
        if (ld32(msg + 8) == c->thread_port) {
            void thr_terminate(cpu_t *, ga_t, ga_t, u32, u32);
            thr_terminate(c, 0, 0, 0, 0);
        }
        b[0] = (u32)KERN_INVALID_ARGUMENT;
        reply(rp, id, 1, b);
        return 0;
    case 3605: { /* thread_suspend: our ports are the host's threads */
        /* Another guest thread is asked to stop at its next check between blocks (sig.c park), where thread_get_state
           then reads its true registers; one in a system call has them all in its cpu_t already and is suspended
           by the host, as before. PPCX_NO_COOPSUSP=1: the host's thread_suspend only. */
        u32 tp = ld32(msg + 8);
        cpu_t *t = cpu_of_port(tp);
        int k;
        if (!t || t == c || getenv("PPCX_NO_COOPSUSP")) {
            b[0] = (u32)thread_suspend(tp);
            reply(rp, id, 1, b);
            return 0;
        }
        int sr = sig_susp_begin(t);
        if (sr == 1) {
            susp_wait(t, tp);
            TR(1, "[mach] thread_suspend of port %x: %s\n", tp,
                t->parked ? "stopped at a check" : "suspended by the host");
        } else {
            for (k = 0; k < 4000 && !t->parked && !t->hsusp; k++) usleep(50);
        }
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    }
    case 3606: { /* thread_resume: a thread_create'd one starts */
        int thr_resume_suspended(u32);
        {
            cpu_t *t = cpu_of_port(ld32(msg + 8));
            if (t && t->susp_req > 0) { /* (a thread_suspend above) */
                if (sig_susp_end(t)) {
                    if (t->hsusp) {
                        t->hsusp = 0;
                        thread_resume(ld32(msg + 8));
                    }
                }
                b[0] = 0;
                reply(rp, id, 1, b);
                return 0;
            }
        }
        b[0] = thr_resume_suspended(ld32(msg + 8)) ? 0 : (u32)thread_resume(ld32(msg + 8));
        reply(rp, id, 1, b);
        return 0;
    }
    /* thread_set_state(flavor, new_stateCnt, new_state[]): a thread_create'd one */
    case 3604: {
        if (WSZ == 4 && ARG(0) == 5 && ARG(1) >= 76) { /* PPC_THREAD_STATE64: the low words, as PPC_THREAD_STATE */
            u32 w[76], j;
            ga_t a = msg + 40;
            for (j = 0; j < 76; j++) w[j] = ld32(a + 4 * j);
            for (j = 0; j < 34; j++) st32(a + 4 * j, w[2 * j + 1]);
            st32(a + 136, w[68]);
            st32(a + 140, w[70]);
            st32(a + 144, w[72]);
            st32(a + 148, w[74]);
            st32(a + 152, 0);
            st32(a + 156, w[75]);
            st32(msg + 32, 1);
            st32(msg + 36, 40);
        }
        cpu_t *thr_suspended_cpu(u32);
        cpu_t *t = thr_suspended_cpu(ld32(msg + 8));
        u32 fl = ARG(0), n = ARG(1), k;
        /* (or one stopped in an exception / parked) */
        if (!t && (t = cpu_of_port(ld32(msg + 8))) && !t->exc_wait && !t->parked) {
            /* A running thread - suspended by the caller, its kernel wait broken off (thread_abort_safely): the new
               state is taken at its next check, before any more of its own code (sig.c). Multiprocessing Services'
               MPTerminateTask ends a task so (suspend, abort, get/set state to its exit, resume): refused, the
               task went on - Photoshop CS2's filters then freed their tasks' blocks and semaphores and unloaded the
               plug-in under them (Radial Blur crashed: tests/ppc/mpkillq). PPCX_NO_SETSTATE=1: refused as before. */
            if (fl == TS_FLAVOR && n >= TS_WORDS && !getenv("PPCX_NO_SETSTATE")) {
                ts_get(msg + 40, t->setst_regs);
                __atomic_thread_fence(__ATOMIC_RELEASE);
                if (__sync_bool_compare_and_swap(&t->setst, 0, 1)) sig_poke_state();
                TR(1, "[mach] thread_set_state of running port %x: pc %08x at its next check\n", ld32(msg + 8), ARG(2));
                b[0] = 0;
                reply(rp, id, 1, b);
                return 0;
            }
            t = 0;
        }
        if (!t) {
            b[0] = (u32)KERN_FAILURE;
            reply(rp, id, 1, b);
            return 0;
        }
        if (fl == TS_FLAVOR && n >= TS_WORDS) {
            reg_t v[40];
            ts_get(msg + 40, v);
            ts_set(t, v);
            t->msr = (u32)v[1] & 0xffff;
            /* (MSR SE: one instruction, then the trace exception) */
            if (g_dbg) {
                t->sstep = (t->msr & 0x400) != 0;
                t->msr &= ~0x400u;
            }
        } else if (fl == 2 && n >= 66) { /* PPC_FLOAT_STATE */
            for (k = 0; k < 32; k++) t->fpr[k] = (u64)ARG(2 + 2 * k) << 32 | ARG(3 + 2 * k);
            t->fpscr = ARG(67);
        } else if (fl == 4 && n >= 144) { /* PPC_VECTOR_STATE */
            for (k = 0; k < 128; k++) {
                u32 w = __builtin_bswap32(ARG(2 + k));
                memcpy((u8 *)t->vr[k / 4] + 4 * (k % 4), &w, 4);
            }
            t->vscr = ARG(2 + 131);
        }
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    }
    case 3612: { /* thread_info(flavor, count) */
        u32 n = ARG(1), k, fl = ARG(0);
        if (n > 10) n = 10;
        /* basic and timeshare info from the host thread itself (the same 32-bit words): a codec sized its pool by
           the timeshare base priority, 0 before (Rosetta: 20 on this Mac). PPCX_NO_THREADINFO=1: zeros. */
        if ((fl == THREAD_BASIC_INFO || fl == THREAD_SCHED_TIMESHARE_INFO) && !getenv("PPCX_NO_THREADINFO")) {
            integer_t ti[16];
            mach_msg_type_number_t cnt = n;
            kern_return_t kr = thread_info(ld32(msg + 8), fl, ti, &cnt);
            if (!kr) {
                /* Reflect cooperative thread_suspend (sig.c park) in suspend_count/run_state so Mono's Boehm GC
                   (GC_stop_world / GC_start_world) sees the thread as suspended and resumes it cleanly. */
                if (fl == THREAD_BASIC_INFO) {
                    cpu_t *t = cpu_of_port(ld32(msg + 8));
                    /* (a task_suspend is not counted in its threads) */
                    if (t && g_dbg) {
                        if (cnt > 8) ti[8] = t->susp_req - (g_dbgsusp > 0);
                    } else if (t && t->susp_req > 0 && !t->hsusp) {
                        if (cnt > 8) ti[8] += t->susp_req;
                        if (cnt > 6) ti[6] = TH_STATE_STOPPED;
                    }
                }
                b[0] = 0;
                b[1] = cnt;
                for (k = 0; k < cnt && k < 10; k++) b[2 + k] = (u32)ti[k];
                reply(rp, id, 2 + cnt, b);
                return 0;
            }
        }
        b[0] = 0;
        b[1] = n;
        for (k = 0; k < n; k++) b[2 + k] = 0;
        if (n >= 6) b[2 + 5] = 1; /* policy: timeshare */
        reply(rp, id, 2 + n, b);
        return 0;
    }
    /* thread_policy_get(flavor, count, get_default): the host thread's */
    case 3618: {
        u32 fl = ARG(0), n = ARG(1), k;
        boolean_t def = ARG(2) != 0;
        integer_t pi[16];
        mach_msg_type_number_t cnt = n > 16 ? 16 : n;
        kern_return_t kr = thread_policy_get(ld32(msg + 8), fl, pi, &cnt, &def);
        if (kr || cnt > 16) {
            b[0] = (u32)(kr ? kr : KERN_INVALID_ARGUMENT);
            reply(rp, id, 1, b);
            return 0;
        }
        b[0] = 0;
        b[1] = cnt;
        for (k = 0; k < cnt; k++) b[2 + k] = (u32)pi[k];
        b[2 + cnt] = def ? 1 : 0;
        reply(rp, id, 3 + cnt, b);
        return 0;
    }
    /* thread_abort / thread_abort_safely / thread_depress_abort: our thread ports are the host's threads, whose
       waits (mach_msg, semaphores) are the guest's own - aborted the same way. Adobe CS2 aborts its pool's waiting
       threads so at quit (3608 three times in Photoshop and Illustrator), refused before (MIG_BAD_ID). A guest
       thread's own port only (a thread of ours that is not the guest's is left alone). PPCX_NO_THREADABORT=1: as
       before. */
    case 3607:
    case 3608:
    case 3609: {
        u32 tp = ld32(msg + 8);
        if (getenv("PPCX_NO_THREADABORT")) return -1;
        if (!cpu_of_port(tp)) {
            b[0] = (u32)KERN_INVALID_ARGUMENT;
            reply(rp, id, 1, b);
            return 0;
        }
        b[0] = (u32)(id == 3607 ? thread_abort(tp) : id == 3608 ? thread_abort_safely(tp) : thread_depress_abort(tp));
        reply(rp, id, 1, b);
        return 0;
    }
    case 3616:
    case 3617:
    case 3613:
    case 3614:
    case 3615: /* policy, exception ports: accepted */
        b[0] = 0;
        reply(rp, id, 1, b);
        return 0;
    }
    return -1;
}

/* IOKit's master port. Handed over in a reply message (host_get_io_master) it killed the process: today's
   main port may not be moved (EXC_GUARD ILLEGAL_MOVE - fontd, as soon as its host port lived long enough
   for IOMasterPort to get that far). IOMasterPort is answered at its entry with our own name for it. */
static kern_return_t io_master(mach_port_t *m) {
    static mach_port_t cached;
    static kern_return_t ckr = -1;
    if (ckr == -1) ckr = host_get_io_master(g_host ? g_host : mach_host_self(), &cached);
    *m = cached;
    return ckr;
}

void mach_fix_iomasterport(cpu_t *c) { /* IOMasterPort(bootstrapPort, mach_port_t *masterPort) */
    mach_port_t m = 0;
    kern_return_t kr;
    mach_setup();
    kr = io_master(&m);
    if (!kr && c->gpr[4]) st32(c->gpr[4], m);
    hook_skip((u32)kr);
}

/* IOServiceAddInterestNotification(notifyPort, service, interestType, callback, refCon, io_object_t *notification):
   its reply did not come through here (MIG_BAD_ARGUMENTS), DesktopServices then dropped its notification port
   and asked a NULL port for its run loop source (Transmission at its first window resize). Asked for natively, the
   notifications sent on (ionote.c); when that cannot be done, accepted without notifications. */
int ion_interest(
    cpu_t *c, ga_t gport, io_service_t s, const char *type, reg_t fn, reg_t ref, io_object_t *obj, kern_return_t *kr);
int ion_power(cpu_t *c, ga_t gport, reg_t fn, reg_t ref, ga_t pnot);

void mach_fix_ioaddinterest(cpu_t *c) {
    char ty[128] = "";
    ga_t tp = ga_of(c->gpr[5]), out = ga_of(c->gpr[8]);
    io_object_t o = 0;
    kern_return_t kr = 0;
    if (getenv("PPCX_IOINTEREST_REAL")) return;
    if (tp && mem_mapped(tp, 1)) {
        mem_copyin(ty, tp, sizeof ty - 1);
        ty[sizeof ty - 1] = 0;
    }
    if (ty[0] && c->gpr[4] && ion_interest(c, ga_of(c->gpr[3]), c->gpr[4], ty, c->gpr[6], c->gpr[7], &o, &kr) && !kr) {
        if (out)
            st32(out, o);
        else
            IOObjectRelease(o);
        hook_skip(0);
        return;
    }
    if (c->gpr[8]) st32(c->gpr[8], 0);
    hook_skip(0);
}

/* IORegisterForSystemPower(refcon, IONotificationPortRef *thePortRef, callback, io_object_t *notifier) -> root port,
   as liboah answers it: a notification port of the guest's own (IONotificationPortCreate), where ionote.c sends this
   Mac's power events, a root port name that is valid (IOAllowPowerChange and IOCancelPowerChange are hooked). The
   guest's own went through IOKit requests that fail here, and DesktopServices asked a NULL port for its run loop source
   (Transmission crashed). */
void mach_fix_iosyspower(cpu_t *c) {
    static u32 create;
    ga_t a[1] = {0}, port, pref = ga_of(c->gpr[4]), pnot = ga_of(c->gpr[6]);
    mach_port_t m = 0;
    if (getenv("PPCX_IOPOWER_REAL")) return;
    if (!create) create = guest_sym("IOKit", "_IONotificationPortCreate");
    port = create ? guest_call(c, create, 1, a) : 0;
    if (!port || io_master(&m)) {
        hook_skip(0);
        return;
    }
    if (pref) stp(pref, port);
    if (pnot) st32(pnot, 0);
    {
        int on = ion_power(c, port, c->gpr[5], c->gpr[3], pnot);
        TR(1, "[iokit] IORegisterForSystemPower -> notification port %08llx%s\n", (u64)port,
            on ? "" : " (no power events)");
    }
    hook_skip((u32)m);
}

/* CFMessagePort between programs of the two Mac OS X subsystems. After the descriptors 10.6 sends a mark, the message's
   id and its length (also for data out of line); 10.5 has no mark, and no length for data out of line. The receiver
   gets its own kind. What 10.6 receives is taken for 10.5's only on a port with a registered name or for a reply, and
   by its exact size. */
#define CFMP_MARK 0xf1f2f3f4u

static struct {
    mach_port_t p[128];
    unsigned n;
} g_cfmp;

static void cfmp_port(mach_port_t p) {
    unsigned i;
    for (i = 0; i < 128; i++)
        if (g_cfmp.p[i] == p) return;
    /* (reply ports: a 129th forgets the first) */
    g_cfmp.p[__atomic_fetch_add(&g_cfmp.n, 1, __ATOMIC_RELAXED) % 128] = p;
}

static void cfmp_sent(ga_t msg, u32 size) { /* a request of 10.6's: its answer may be 10.5's */
    u32 at = 28;
    if (!ld32(msg + 12) || size < 32) return;
    if (ld32(msg) & MACH_MSGH_BITS_COMPLEX) {
        if (ld32(msg + 24) != 1 || size < 32 + GDSZ(MACH_MSG_OOL_DESCRIPTOR)) return;
        at += GDSZ(MACH_MSG_OOL_DESCRIPTOR);
    }
    if (ld32(msg + at) == CFMP_MARK) cfmp_port(ld32(msg + 12));
}

/* (h: the message as this Mac has it, its body in the sender's byte order) */
static void cfmp_received(u8 *h, u32 room) {
    mach_msg_header_t *m = (mach_msg_header_t *)h;
    u32 *w = (u32 *)h, sz = m->msgh_size;
    u32 at, tail;
    ga_t len, ool = 0;
    int d = 0, c = !!(m->msgh_bits & MACH_MSGH_BITS_COMPLEX);
    unsigned i;
    if (guest_tiger() || sz < 36 || (sz & 3) || w[6] != (u32)c) return;
    /* (bootstrap_check_in's answer) */
    if (c && m->msgh_id == 502 && sz >= 40) {
        mach_msg_port_descriptor_t p;
        memcpy(&p, h + 28, sizeof p);
        if (p.type == MACH_MSG_PORT_DESCRIPTOR && p.disposition == MACH_MSG_TYPE_MOVE_RECEIVE) cfmp_port(p.name);
        return;
    }
    if (c) {
        mach_msg_ool_descriptor_t o;
        memcpy(&o, h + 28, sizeof o);
        if (o.type != MACH_MSG_OOL_DESCRIPTOR) return;
        ool = o.size;
        at = 7 + sizeof o / 4;
    } else
        at = 7;
    tail = sz + ((mach_msg_trailer_t *)(h + sz))->msgh_trailer_size;
    if (guest_leopard()) {
        if (at * 4 + 12 > sz || w[at] != __builtin_bswap32(CFMP_MARK)) return;
        if (c ? sz != at * 4 + 12 : sz != at * 4 + 12 + ((w[at + 2] + 3) & ~(ga_t)3u)) return;
        if (c)
            memmove(w + at + 2, w + at + 3, tail - at * 4 - 12), d = -8; /* (the length, then the mark) */
        else
            d = -4;
        memmove(w + at, w + at + 1, tail - at * 4 - 4 - (c ? 4 : 0));
    } else {
        for (i = 0; i < 128 && g_cfmp.p[i] != m->msgh_local_port; i++);
        if (i == 128 || w[at] == __builtin_bswap32(CFMP_MARK)) return;
        len = c ? ool : w[at + 1];
        /* (all zero: may be another server's) */
        if (c ? sz != at * 4 + 4 : (len > sz || sz != at * 4 + 8 + ((len + 3) & ~(ga_t)3u) || !(len | w[at]))) return;
        d = c ? 8 : 4;
        if (tail + (u32)d > room) return;
        if (c)
            memmove(w + at + 3, w + at + 1, tail - at * 4 - 4), w[at + 2] = len, w[at + 1] = w[at];
        else
            memmove(w + at + 1, w + at, tail - at * 4);
        w[at] = __builtin_bswap32(CFMP_MARK);
    }
    m->msgh_size = sz + (u32)d;
    TR(1, "[mach] CFMessagePort message of the other subsystem: %+d bytes\n", d);
}

/* ---- Snow Leopard bootstrap requests (job.defs), with liboah's service name mapping ---- */
/* Distributed notifications between programs of the two Mac OS X subsystems: Leopard's CoreFoundation and Snow
   Leopard's speak the same protocol with their server, so Leopard's programs use Snow Leopard's where it is installed,
   else their own. */
static int dn_shared(void) {
    static int v = -1;
    mach_port_t p = 0;
    if (v < 0) {
        v = !bootstrap_look_up(bootstrap_port, "com.behistun.ppc.distributed_notifications.2", &p);
        if (v) mach_port_deallocate(mach_task_self(), p);
    }
    return v;
}

/* The name under which a bootstrap service of the guest is registered here: for 10.6's own servers that of
   Behistun's agent (com.behistun.ppc...), else the same. */
static void bs_map(const char *name, char *out, size_t outsz) {
    static const char *const mapped[] = {"com.apple.FontServer", "com.apple.FontObjectsServer", "com.apple.FontWorker",
        "com.apple.CoreServices.coreservicesd", "com.apple.pasteboard.1", "com.apple.distributed_notifications.2",
        /* (10.6's Sync Services and Publication Subscription servers, translated agents: today's
           SyncServer enforces reply-port semantics, and a 10.6 client's message had this Mac kill
           the program - EXC_GUARD; today's has no PubSub agent) */
        "com.apple.syncservices.SyncServer", "com.apple.pubsub.ipc", "com.apple.pubsub.notification",
        /* (10.6's help daemon: the Help menu's search asks it in a protocol today's helpd
           does not answer) */
        "com.apple.helpd", 0};
    int i;
    size_t L = strlen(name);
    if (!getenv("OAH_BS_NOMAP")) {
        if (!strcmp(name, "AppleSpell") || (L > 17 && !strcmp(name + L - 17, " (Apple)_OpenStep"))) {
            snprintf(out, outsz, "%s.%s", svc_prefix(), name);
            return;
        }
        /* 10.4's menu extras: today's service had the kernel kill the program (EXC_GUARD) */
        if (guest_tiger() && !strcmp(name, "com.apple.dockling.server")) {
            snprintf(out, outsz, "%s.%s", svc_prefix(), name + 10);
            return;
        }
        if (guest_leopard() && !strncmp(name, mapped[5], strlen(mapped[5])) && !svc_is_agent("distnoted") &&
            dn_shared()) {
            snprintf(out, outsz, "com.behistun.ppc.%s", name + 10);
            return;
        }
        for (i = 0; mapped[i]; i++)
            if (!strncmp(name, mapped[i], strlen(mapped[i]))) {
                snprintf(out, outsz, "%s.%s", svc_prefix(), name + 10);
                return;
            }
    }
    snprintf(out, outsz, "%s", name);
}

/* launch_msg("CheckIn") from a translated agent (10.6's liblaunch asked its launchd over a socket today's launchd
   does not have): answered here for the agents Behistun runs that check in this way (PubSubAgent), with their
   MachServices checked in under the mapped names. Others go on to the guest's own launch_msg. */
static const struct {
    const char *label, *job, *svc[4];
} g_lm_jobs[] = {
    {".PubSub.Agent", "com.apple.PubSub.Agent", {"com.apple.pubsub.ipc", "com.apple.pubsub.notification", 0}},
};

/* the read-only queries - launch_msg("GetJobs") and {"GetJob": label} (ServiceManagement's SMCopyAllJobDictionaries /
   SMJobCopyDictionary, apps checking whether their helper is loaded) - are answered by this Mac's launchd: its
   launch_msg still answers them, and the reply tree is rebuilt with the guest's launch_data functions (Mach ports
   and file descriptors in it become 0 / -1 placeholders, reals are left out). Submitting, removing, starting and
   stopping jobs are not bridged. PPCX_NO_LMQUERY=1: the guest's own launch_msg, which fails. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static struct {
    u32 alloc, ins, nstr, nint, nbool, nopq, nerr, aset;
} g_lf;

static int lf_init(void) {
    if (!g_lf.alloc) {
        g_lf.alloc = guest_sym("libSystem.B.dylib", "_launch_data_alloc");
        g_lf.ins = guest_sym("libSystem.B.dylib", "_launch_data_dict_insert");
        g_lf.nstr = guest_sym("libSystem.B.dylib", "_launch_data_new_string");
        g_lf.nint = guest_sym("libSystem.B.dylib", "_launch_data_new_integer");
        g_lf.nbool = guest_sym("libSystem.B.dylib", "_launch_data_new_bool");
        g_lf.nopq = guest_sym("libSystem.B.dylib", "_launch_data_new_opaque");
        g_lf.nerr = guest_sym("libSystem.B.dylib", "_launch_data_new_errno");
        g_lf.aset = guest_sym("libSystem.B.dylib", "_launch_data_array_set_index");
    }
    return g_lf.alloc && g_lf.ins && g_lf.nstr && g_lf.nint && g_lf.nbool && g_lf.nopq && g_lf.nerr && g_lf.aset;
}

static u32 lf_gstr(const char *t) {
    u32 g = guest_scratch((u32)strlen(t) + 1);
    strcpy((char *)GPTR(g), t);
    return g;
}

static ga_t lf_conv(cpu_t *c, launch_data_t d, int depth);

typedef struct {
    cpu_t *c;
    ga_t dict;
    int depth;
} lf_it_t;

static void lf_dict_cb(launch_data_t v, const char *k, void *ctx) {
    lf_it_t *it = ctx;
    ga_t gv = lf_conv(it->c, v, it->depth + 1);
    u32 m;
    ga_t a[3];
    if (!gv) return;
    m = guest_scratch_mark();
    a[0] = it->dict;
    a[1] = gv;
    a[2] = lf_gstr(k);
    guest_call(it->c, g_lf.ins, 3, a);
    guest_scratch_release(m);
}

/* A native launch_data object as one of the guest's. */
static ga_t lf_conv(cpu_t *c, launch_data_t d, int depth) {
    ga_t a[3], r = 0;
    u32 m;
    size_t i, n;
    if (!d || depth > 16) return 0;
    switch (launch_data_get_type(d)) {
    case LAUNCH_DATA_DICTIONARY: {
        lf_it_t it;
        a[0] = 1;
        r = guest_call(c, g_lf.alloc, 1, a);
        it.c = c;
        it.dict = r;
        it.depth = depth;
        if (r) launch_data_dict_iterate(d, lf_dict_cb, &it);
        return r;
    }
    case LAUNCH_DATA_ARRAY:
        a[0] = 2;
        r = guest_call(c, g_lf.alloc, 1, a);
        n = launch_data_array_get_count(d);
        for (i = 0; r && i < n; i++) {
            ga_t gv = lf_conv(c, launch_data_array_get_index(d, i), depth + 1);
            if (gv) {
                a[0] = r;
                a[1] = gv;
                a[2] = ga_of(i);
                guest_call(c, g_lf.aset, 3, a);
            }
        }
        return r;
    case LAUNCH_DATA_STRING:
        m = guest_scratch_mark();
        a[0] = lf_gstr(launch_data_get_string(d));
        r = guest_call(c, g_lf.nstr, 1, a);
        guest_scratch_release(m);
        return r;
    case LAUNCH_DATA_INTEGER: {
        long long v = launch_data_get_integer(d);
        a[0] = ga_of(((unsigned long long)v >> 32));
        a[1] = ga_of(v);
        return guest_call(c, g_lf.nint, 8 / WSZ, WSZ == 8 ? a + 1 : a);
    }
    case LAUNCH_DATA_BOOL: a[0] = launch_data_get_bool(d) ? 1 : 0; return guest_call(c, g_lf.nbool, 1, a);
    case LAUNCH_DATA_ERRNO: a[0] = (u32)launch_data_get_errno(d); return guest_call(c, g_lf.nerr, 1, a);
    case LAUNCH_DATA_OPAQUE: {
        size_t l = launch_data_get_opaque_size(d);
        u32 g;
        m = guest_scratch_mark();
        g = guest_scratch((u32)l + 1);
        memcpy(GPTR(g), launch_data_get_opaque(d), l);
        a[0] = g;
        a[1] = ga_of(l);
        r = guest_call(c, g_lf.nopq, 2, a);
        guest_scratch_release(m);
        return r;
    }
    case LAUNCH_DATA_MACHPORT:
        a[0] = 0;
        a[1] = 0;
        return guest_call(c, g_lf.nint, 8 / WSZ, a);
    case LAUNCH_DATA_FD:
        a[0] = 0xffffffffu;
        a[1] = 0xffffffffu;
        return guest_call(c, g_lf.nint, 8 / WSZ, a);
    default: return 0; /* (reals: a double argument; none in a job's dictionary) */
    }
}

/* launch_msg "GetJob" and "GetJobs", answered from this Mac's launchd. 1: answered. */
static int lm_query(cpu_t *c, ga_t req, u32 f_type, u32 f_str) {
    static u32 f_dget;
    ga_t a[2], s;
    u32 ty;
    launch_data_t hq = NULL, hr;
    ga_t gr;
    char label[512];
    if (getenv("PPCX_NO_LMQUERY") || !lf_init()) return 0;
    if (!f_dget) f_dget = guest_sym("libSystem.B.dylib", "_launch_data_dict_lookup");
    a[0] = req;
    ty = guest_call(c, f_type, 1, a);
    if (ty == 7) { /* "GetJobs" */
        a[0] = req;
        s = guest_call(c, f_str, 1, a);
        if (!s || strcmp((char *)GPTR(s), "GetJobs")) return 0;
        hq = launch_data_new_string(LAUNCH_KEY_GETJOBS);
    } else if (ty == 1 && f_dget) { /* { "GetJob": label } */
        u32 m = guest_scratch_mark();
        ga_t v;
        a[0] = req;
        a[1] = lf_gstr("GetJob");
        v = guest_call(c, f_dget, 2, a);
        guest_scratch_release(m);
        if (!v) return 0;
        a[0] = v;
        if (guest_call(c, f_type, 1, a) != 7) return 0;
        a[0] = v;
        s = guest_call(c, f_str, 1, a);
        if (!s) return 0;
        snprintf(label, sizeof label, "%s", (char *)GPTR(s));
        hq = launch_data_alloc(LAUNCH_DATA_DICTIONARY);
        launch_data_dict_insert(hq, launch_data_new_string(label), LAUNCH_KEY_GETJOB);
    } else
        return 0;
    hr = launch_msg(hq);
    launch_data_free(hq);
    if (!hr) {
        a[0] = (u32)errno;
        hook_skip(guest_call(c, g_lf.nerr, 1, a));
        return 1;
    }
    gr = lf_conv(c, hr, 0);
    TR(1, "[bs] launch_msg %s: type %d -> %#llx\n", ty == 7 ? "GetJobs" : "GetJob", (int)launch_data_get_type(hr),
        (u64)gr);
    launch_data_free(hr);
    hook_skip(gr);
    return 1;
}

#pragma clang diagnostic pop

/* launch_msg: a "CheckIn" of one of Behistun's agents gets the Mach ports that launchd gave the process; questions
   about jobs go to lm_query. */
void mach_fix_launch_msg(cpu_t *c) {
    static u32 f_type, f_str, f_alloc, f_ins, f_port, f_nstr;
    const char *lab = getenv("OAH_AGENT");
    ga_t req = ga_of(c->gpr[3]), a[3], dict, ms, m;
    u32 k;
    int j;
    if (!f_type) {
        f_type = guest_sym("libSystem.B.dylib", "_launch_data_get_type");
        f_str = guest_sym("libSystem.B.dylib", "_launch_data_get_string");
        f_alloc = guest_sym("libSystem.B.dylib", "_launch_data_alloc");
        f_ins = guest_sym("libSystem.B.dylib", "_launch_data_dict_insert");
        f_port = guest_sym("libSystem.B.dylib", "_launch_data_new_machport");
        f_nstr = guest_sym("libSystem.B.dylib", "_launch_data_new_string");
    }
    if (req && f_type && f_str && lm_query(c, req, f_type, f_str)) return;
    if (!lab || !req || !f_type || !f_str || !f_alloc || !f_ins || !f_port || !f_nstr) return;
    for (j = 0;
        j < (int)(sizeof g_lm_jobs / sizeof g_lm_jobs[0]) &&
        (strncmp(lab, svc_prefix(), strlen(svc_prefix())) || strcmp(g_lm_jobs[j].label, lab + strlen(svc_prefix())));
        j++);
    if (j == (int)(sizeof g_lm_jobs / sizeof g_lm_jobs[0])) return;
    a[0] = req;
    if (guest_call(c, f_type, 1, a) != 7 /* LAUNCH_DATA_STRING */) return;
    a[0] = req;
    m = guest_call(c, f_str, 1, a);
    if (!m || strcmp((char *)GPTR(m), "CheckIn")) return;
    a[0] = 1 /* LAUNCH_DATA_DICTIONARY */;
    dict = guest_call(c, f_alloc, 1, a);
    a[0] = 1;
    ms = guest_call(c, f_alloc, 1, a);
    m = guest_scratch_mark();
    for (k = 0; k < 4 && g_lm_jobs[j].svc[k]; k++) {
        char mapped[160];
        mach_port_t sp = 0;
        kern_return_t kr;
        u32 key;
        ga_t mp;
        bs_map(g_lm_jobs[j].svc[k], mapped, sizeof mapped);
        kr = bootstrap_check_in(bootstrap_port, mapped, &sp);
        TR(1, "[bs] launch_msg CheckIn: %s as %s -> %#x port %#x\n", g_lm_jobs[j].svc[k], mapped, kr, sp);
        if (kr || !sp) continue;
        a[0] = sp;
        mp = guest_call(c, f_port, 1, a);
        key = guest_scratch((u32)strlen(g_lm_jobs[j].svc[k]) + 1);
        strcpy((char *)GPTR(key), g_lm_jobs[j].svc[k]);
        a[0] = ms;
        a[1] = mp;
        a[2] = key;
        guest_call(c, f_ins, 3, a);
    }
    {
        u32 key = guest_scratch(16), lk = guest_scratch(64);
        ga_t ls;
        strcpy((char *)GPTR(key), "MachServices");
        a[0] = dict;
        a[1] = ms;
        a[2] = key;
        guest_call(c, f_ins, 3, a);
        strcpy((char *)GPTR(lk), g_lm_jobs[j].job);
        a[0] = lk;
        ls = guest_call(c, f_nstr, 1, a);
        key = guest_scratch(8);
        strcpy((char *)GPTR(key), "Label");
        a[0] = dict;
        a[1] = ls;
        a[2] = key;
        guest_call(c, f_ins, 3, a);
    }
    guest_scratch_release(m);
    hook_skip(dict);
}

/* Snow Leopard's spell server (the guest tree's AppleSpell.service), started translated the first time a
   guest asks for it: a 10.6 NSSpellChecker speaks a protocol today's AppleSpell
   no longer does. Returns 1 when it is starting. */

static int spell_start(void) {
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    char lock[64], logp[1100]; /* (per user: another user's file in /tmp can't be opened) */
    char exe[1200], beh[1100], *argv[3], *envp[8], e[8][1200];
    struct stat sb;
    int fd, n = 0, k;
    pid_t pid;
    snprintf(lock, sizeof lock, guest_leopard() ? "/tmp/.behistun_spell_start105.%u" : "/tmp/.behistun_spell_start.%u",
        (unsigned)getuid());
    if (getenv("HOME")) snprintf(logp, sizeof logp, "%s/Library/Logs/Behistun/AppleSpell.log", getenv("HOME"));
    if (!getenv("HOME") ||
        (stat(logp, &sb) && (snprintf(exe, sizeof exe, "%s/Library/Logs/Behistun", getenv("HOME")), mkdir(exe, 0755)) &&
            errno != EEXIST))
        snprintf(logp, sizeof logp, "/tmp/behistun_spell.%u.log", (unsigned)getuid());
    posix_spawnattr_t at;
    posix_spawn_file_actions_t fa;
    static const char *keep[] = {"HOME", "USER", "LOGNAME", "PATH", "TMPDIR", "SHELL", 0};
    snprintf(exe, sizeof exe, "%s/System/Library/Services/AppleSpell.service/Contents/MacOS/AppleSpell", root);
    snprintf(beh, sizeof beh, "%s/behistun", root);
    if (stat(exe, &sb) || stat(beh, &sb)) return 0;
    if (!stat(lock, &sb) && time(0) - sb.st_mtime < 20) return 1; /* another process is starting it */
    /* (never through another user's link) */
    if ((fd = open(lock, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0666)) < 0) return 0;
    close(fd);
    for (k = 0; keep[k]; k++)
        if (getenv(keep[k])) {
            snprintf(e[n], sizeof e[n], "%s=%s", keep[k], getenv(keep[k]));
            envp[n] = e[n];
            n++;
        }
    envp[n] = 0;
    argv[0] = beh;
    argv[1] = exe;
    argv[2] = 0;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, logp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    k = posix_spawn(&pid, beh, &fa, &at, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    fprintf(stderr, "[spell] starting the subsystem's spell server (translated): %s\n", k ? strerror(k) : "ok");
    return k == 0;
}

/* Behistun's agents (the translated fontd, fontworker, pboard, coreservicesd, distnoted) are LaunchAgents for GUI
   (Aqua) sessions. A PowerPC program started where there is none - over ssh with nobody of that account logged in
   at the screen, from cron - found no font server, and 10.6's ATS crashed (SIGBUS reading its NULL connection:
   any Carbon tool that touches fonts; tests/ppc/fontinfo, ctfonts). 10.6 had them for background sessions too.
   When such a look-up fails in a non-GUI session, the agent is loaded into this session's launchd domain
   (user/<uid>) from a copy of its plist marked for Background sessions, and the look-up is tried again.
   PPCX_NO_BGAGENTS=1: off. */

static int bg_session(void) { /* 1: not a GUI (Aqua) session; checked once */
    static int v = -1;
    char b[64] = "";
    int pfd[2];
    pid_t p;
    ssize_t n;
    if (v >= 0) return v;
    v = 0;
    if (getuid() == 0 || pipe(pfd)) return v;
    {
        posix_spawn_file_actions_t fa;
        char *av[] = {"launchctl", "managername", 0};
        extern char **environ;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
        posix_spawn_file_actions_addclose(&fa, pfd[0]);
        if (!posix_spawn(&p, "/bin/launchctl", &fa, 0, av, environ)) {
            close(pfd[1]);
            n = read(pfd[0], b, sizeof b - 1);
            if (n > 0) b[n] = 0;
            waitpid(p, 0, 0);
        } else
            close(pfd[1]);
        posix_spawn_file_actions_destroy(&fa);
        close(pfd[0]);
    }
    v = b[0] && strncmp(b, "Aqua", 4) != 0;
    return v;
}

static int bg_agent_load(const char *label) { /* 1 when bootstrapped (or already there) */
    char src[256], dir[256], dst[300], tgt[64];
    CFURLRef u;
    CFDataRef d = NULL;
    CFPropertyListRef pl;
    int ok = 0;
    snprintf(src, sizeof src, "/Library/LaunchAgents/%s.plist", label);
    if (access(src, R_OK)) {
        const char *h = getenv("HOME");
        if (!h) return 0;
        snprintf(src, sizeof src, "%s/Library/LaunchAgents/%s.plist", h, label);
        if (access(src, R_OK)) return 0;
    }
    snprintf(dir, sizeof dir, "/tmp/behistun-agents.%u", (unsigned)getuid());
    mkdir(dir, 0700);
    /* (not a folder that another user made there) */
    {
        struct stat st;
        if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 022)) return 0;
    }
    snprintf(dst, sizeof dst, "%s/%s.plist", dir, label);
    u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)src, (CFIndex)strlen(src), false);
    {
        FILE *f = fopen(src, "rb");
        if (f) {
            char buf[16384];
            size_t n = fread(buf, 1, sizeof buf, f);
            fclose(f);
            d = CFDataCreate(NULL, (UInt8 *)buf, (CFIndex)n);
        }
    }
    CFRelease(u);
    if (!d) return 0;
    pl = CFPropertyListCreateWithData(NULL, d, kCFPropertyListMutableContainers, NULL, NULL);
    CFRelease(d);
    if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
        CFDataRef out;
        CFDictionarySetValue((CFMutableDictionaryRef)pl, CFSTR("LimitLoadToSessionType"), CFSTR("Background"));
        if ((out = CFPropertyListCreateData(NULL, pl, kCFPropertyListXMLFormat_v1_0, 0, NULL))) {
            FILE *f = fopen(dst, "wb");
            if (f) {
                fwrite(CFDataGetBytePtr(out), 1, (size_t)CFDataGetLength(out), f);
                fclose(f);
                ok = 1;
            }
            CFRelease(out);
        }
    }
    if (pl) CFRelease(pl);
    if (!ok) return 0;
    {
        pid_t p;
        int st = 0;
        char *av[] = {"launchctl", "bootstrap", tgt, dst, 0};
        extern char **environ;
        posix_spawn_file_actions_t fa;
        snprintf(tgt, sizeof tgt, "user/%u", (unsigned)getuid());
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        ok = !posix_spawn(&p, "/bin/launchctl", &fa, 0, av, environ) && waitpid(p, &st, 0) > 0;
        posix_spawn_file_actions_destroy(&fa);
        fprintf(stderr, "[agents] %s loaded for this background session: %s\n", label,
            ok && WIFEXITED(st) && (WEXITSTATUS(st) == 0 || WEXITSTATUS(st) == 17 || WEXITSTATUS(st) == 37) ? "ok"
                                                                                                            : "failed");
    }
    return ok;
}

/* the agent for a mapped service name; 0 if it is not one of ours */
static const char *bg_agent_for(const char *mapped) {
    static const struct {
        const char *svc, *label, *also;
    } m[] = {/* (the second: Leopard's, below) */
        {"FontServer", "fontd", "fontworker"}, {"FontObjectsServer", "ats", 0},
        {"FontObjectsServer", "fontd", "fontworker"}, {"FontWorker", "fontworker", 0}, {"pasteboard.1", "pboard", 0},
        {"CoreServices.coreservicesd", "coreservicesd", 0}, {"distributed_notifications.2", "distnoted", 0},
        {"syncservices.SyncServer", "syncservices.SyncServer", 0}, {"pubsub.ipc", "PubSub.Agent", 0},
        {"pubsub.notification", "PubSub.Agent", 0}, {"helpd", "helpd", 0}, {"helpdata", "helpdata", 0}, {0, 0, 0}};

    static char label[2][96];
    const char *pre = svc_prefix();
    size_t L = strlen(pre);
    int i;
    if (strncmp(mapped, pre, L) || mapped[L] != '.') return 0;
    for (i = guest_leopard() ? 1 : 0; m[i].svc; i++)
        if (!strcmp(mapped + L + 1, m[i].svc) && (i != 1 || guest_leopard())) {
            /* (once per process and service) */
            static int done[16];
            if (done[i]) return 0;
            done[i] = 1;
            if (m[i].also) {
                snprintf(label[1], sizeof label[1], "%s.%s", pre, m[i].also);
                bg_agent_load(label[1]);
            }
            snprintf(label[0], sizeof label[0], "%s.%s", pre, m[i].label);
            return label[0];
        }
    return 0;
}

static kern_return_t bg_lookup(const char *mapped, mach_port_t *sp) { /* after BOOTSTRAP_UNKNOWN_SERVICE */
    const char *label;
    kern_return_t lk = BOOTSTRAP_UNKNOWN_SERVICE;
    int w;
    if (getenv("PPCX_NO_BGAGENTS") || guest_tiger() || !bg_session() || !(label = bg_agent_for(mapped))) return lk;
    if (!bg_agent_load(label)) return lk;
    for (w = 0; w < 50 && lk == BOOTSTRAP_UNKNOWN_SERVICE; w++) {
        lk = bootstrap_look_up(bootstrap_port, mapped, sp);
        if (lk) usleep(100000);
    }
    return lk;
}

kern_return_t nb_request(int reg, const char *name, int pid, mach_port_t port, mach_port_t *out);

/* 10.5's and 10.6's Security to securityd (ucsp.defs: 1000 and up). Today's securityd refuses its first request, so no
   CSSM module was ever set up: CSSM_ModuleLoad failed, and with it Apple's CSP, whose digests, ciphers and random
   numbers need no securityd (Office 2008's Setup Assistant stopped at its first page, ExtendScript Toolkit CS4 quit).
   The requests that open the session are answered here; the others - keys and databases that securityd keeps - are
   refused, as all were. tests/ppc/cspq. PPCX_NO_UCSP=1: everything to today's securityd, as before. */
static u32 g_secport;         /* the port that the look_up of com.apple.SecurityServer gave */
static __thread int t_ucsp;  /* the id of the reply on its way: Security checks that it comes from root */

static int ucsp_msg(ga_t msg, u32 id) {
    static int off = -1;
    u32 rp = ld32(msg + 12), b[3] = {0, 0, 0};
    if (off < 0) off = getenv("PPCX_NO_UCSP") ? 1 : 0;
    if (off) return -1;
    switch (id) {
    case 1001: /* setupNew: the port for this client's requests */
    case 1089: /* verifyPrivileged2: the server's own port, compared with the one looked up */
        t_ucsp = (int)id + 100;
        reply_port(rp, id, g_secport, MACH_MSG_TYPE_COPY_SEND, 3, b); /* NDR, rcode */
        return 0;
    case 1085: /* 10.5's verifyPrivileged; another request in 10.6 */
        if (!guest_leopard()) break;
        /* fall through */
    case 1000: /* setup */
    case 1002: /* setupThread */
        t_ucsp = (int)id + 100;
        reply(rp, id, 2, b); /* RetCode, rcode */
        return 0;
    }
    b[0] = (u32)MIG_BAD_ID;
    reply(rp, id, 1, b);
    return 0;
}

/* A request to the bootstrap port (look up, check in, register, ...), in 10.6's format, made with today's calls. 0:
   answered; -1: not one of these. */
static int bootstrap_msg(cpu_t *c, ga_t msg, u32 id, u32 size) {
    u32 rp = ld32(msg + 12), b[3];
    char name[129], mapped[160];
    mach_port_t sp = 0;
    kern_return_t lk;
    (void)c;
    /* swap_integer(inkey, outkey, inval) -> outval (Snow Leopard's job.defs 416), for VPROC_GSK_MGR_UID (4 in 10.6's
       vproc_priv.h): the uid of the session's launchd. Today's launchd answers 416 with an error, so CoreFoundation
       took uid 0 and every user's pasteboard server made the segment "CFPBS:0:": the first user's kept it, and for a
       second user of the Mac pboard said "Could not create shared memory". The uid is this process's own (not the root
       that coreservicesd is shown). PPCX_NO_MGRUID=1: as before. */
    if (id == 416) TR(1, "[bs] swap_integer(%u, %u, %08x%08x) size %u\n", ARG(0), ARG(1), ARG(2), ARG(3), size);
    if (id == 416 && size >= 48 && ARG(0) == 0 && ARG(1) == 4 && !getenv("PPCX_NO_MGRUID")) {
        /* (RetCode, then the 64-bit value: high word first) */
        b[0] = 0;
        b[1] = 0;
        b[2] = (u32)getuid();
        TR(1, "[bs] swap_integer MGR_UID -> %u\n", b[2]);
        reply(rp, id, 3, b);
        return 0;
    }
    if ((id == 404 || id == 402) && size >= 160) {
        mem_copyin(name, msg + 32, 128);
        name[128] = 0;
        bs_map(name, mapped, sizeof mapped);
        if (id == 404 &&
            (!strcmp(name, "com.apple.audio.coreaudiod") || !strcmp(name, "com.apple.pbs.fetch_services") ||
                !strcmp(name, "com.apple.tsm.uiserver") || !strcmp(name, "com.apple.tsm.portname") ||
                (!strcmp(name, "com.apple.UNCUserNotification") && !getenv("PPCX_NO_UNOTE"))))
            lk = BOOTSTRAP_UNKNOWN_SERVICE; /* (unote.c) */
        /* look_up2(name, pid, BOOTSTRAP_PER_PID_SERVICE) */
        else if (id == 404 && size >= 172 && (ld32(msg + 168) & 1) && !getenv("PPCX_NO_NAMEBROKER")) {
            lk = nb_request(0, mapped, (int)ld32(msg + 160), 0, &sp);
            TR(1, "[bs] per-pid look_up \"%s\" pid %d -> %#x port %#x\n", mapped, (int)ld32(msg + 160), lk, sp);
        } else if (id == 404) {
            if (!strcmp(name, "com.apple.windowserver.session") && !getenv("OAH_GTB")) {
                /* (AppKit and HIToolbox ask for this in a loop when the window server bridge is off: a program
                   started as bare ppcx waited for ever, 5000 lookups a second, without saying why) */
                static int said;
                if (!said++)
                    fprintf(stderr,
                        "ppcx: no window server bridge: run GUI programs through the behistun command (or set OAH_GTB=1)\n");
            }
            lk = bootstrap_look_up(bootstrap_port, mapped, &sp);
            if (lk == BOOTSTRAP_UNKNOWN_SERVICE && !guest_tiger() &&
                !strncmp(mapped, svc_prefix(), strlen(svc_prefix())) &&
                (!strcmp(name, "AppleSpell") || strstr(name, " (Apple)_OpenStep")) && spell_start()) {
                int w; /* (a few seconds to register) */
                for (w = 0; w < 80 && lk == BOOTSTRAP_UNKNOWN_SERVICE; w++) {
                    usleep(100000);
                    lk = bootstrap_look_up(bootstrap_port, mapped, &sp);
                }
                fprintf(stderr, "[spell] \"%s\" after starting it -> %#x\n", name, lk);
            }
            if (lk == BOOTSTRAP_UNKNOWN_SERVICE) lk = bg_lookup(mapped, &sp);
        } else
            lk = bootstrap_check_in(bootstrap_port, mapped, &sp);
        { /* PPCX_BSLOG=1: the look_ups and check_ins that failed (2: all), without PPCX_TRACE - which services an
             application looks for that this Mac does not have */
            static int bsl = -1;
            if (bsl < 0) bsl = getenv("PPCX_BSLOG") ? atoi(getenv("PPCX_BSLOG")) : 0;
            if (g_trace >= 1 || (bsl && (lk || bsl > 1)))
                fprintf(stderr, "[bs] %s \"%s\"%s%s -> %#x port %#x\n", id == 404 ? "look_up" : "check_in", name,
                    strcmp(name, mapped) ? " as " : "", strcmp(name, mapped) ? mapped : "", lk, sp);
        }
        if (lk) {
            b[0] = (u32)lk;
            reply(rp, id, 1, b);
        } else {
            /* (ucsp_msg: the name stays ours - with the right moved away it came back as another) */
            const int sec = id == 404 && !strcmp(name, "com.apple.SecurityServer");
            if (sec) g_secport = sp;
            reply_port(rp, id, sp, sec ? MACH_MSG_TYPE_COPY_SEND : id == 404 ? MACH_MSG_TYPE_MOVE_SEND : MACH_MSG_TYPE_MOVE_RECEIVE, 0, 0);
        }
        return 0;
    }
    if (id == 403 && (ld32(msg) & MACH_MSGH_BITS_COMPLEX) && size >= 176) { /* register2(name, port, flags) */
        mem_copyin(name, msg + 48, 128);
        name[128] = 0;
        bs_map(name, mapped, sizeof mapped);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        /* register2(..., BOOTSTRAP_PER_PID_SERVICE) */
        if (size >= 184 && (ld32(msg + 180) & 1) && !getenv("PPCX_NO_NAMEBROKER"))
            lk = nb_request(1, mapped, getpid(), ld32(msg + 28), 0);
        else
            lk = bootstrap_register(bootstrap_port, mapped, ld32(msg + 28));
#pragma clang diagnostic pop
        TR(1, "[bs] register \"%s\" -> %#x\n", mapped, lk);
        cfmp_port(ld32(msg + 28));
        b[0] = (u32)lk;
        reply(rp, id, 1, b);
        return 0;
    }
    return -1;
}

/* ---- IOKit and other kernel subsystems whose servers do not convert NDR: the body words swapped ---- */
static const struct {
    int id;
    const char *fmt;
} g_layouts[] = {{2801, "wws"}, {2804, "wws"}, {2805, "wws"}, {2806, "wwsw"}, {2809, "wws"}, {2812, "wwsw"},
    {2813, "wws"}, {2814, "wws"}, {2826, "wws"}, {2829, "wws"}, {2832, "ww"}, {2833, "wwsw"}, {2835, "www"},
    {2843, "wws"}, {2844, "wws"}, {2854, "wws"}, {2855, "wwswwsw"}, {2857, "w"}, {2858, "w"}, {2860, "wws"},
    {2861, "wws"}, {0, 0}};

/* Swaps the words in the body of a message whose layout is known (g_layouts), between a PowerPC program and one of
   this Mac. */
static void swap_body(u8 *h, u32 hsize) {
    mach_msg_header_t *hh = (mach_msg_header_t *)h;
    u8 *p = h + 24, *end = h + hsize;
    const char *fmt = 0;
    u32 last = 0;
    int i;
    for (i = 0; g_layouts[i].fmt; i++)
        if (g_layouts[i].id == hh->msgh_id) {
            fmt = g_layouts[i].fmt;
            break;
        }
    if (!fmt) return;
    if (hh->msgh_bits & MACH_MSGH_BITS_COMPLEX) {
        u32 n = *(u32 *)p, k;
        p += 4;
        for (k = 0; k < n; k++) p += ((mach_msg_type_descriptor_t *)p)->type == MACH_MSG_PORT_DESCRIPTOR ? 12 : 16;
    }
    if (p + 8 > end || p[0] != 0 || p[4] != 0) return; /* NDR: not big-endian */
    p[4] = NDR_record.int_rep;
    p += 8;
    for (; *fmt; fmt++) {
        if (*fmt == 'w' && p + 4 <= end) {
            u32 v;
            memcpy(&v, p, 4);
            last = v = __builtin_bswap32(v);
            memcpy(p, &v, 4);
            p += 4;
        } else if (*fmt == 's') {
            if (last > 4096) break;
            p += (last + 3) & ~3u;
        } else if (*fmt == 'x')
            p += 4;
    }
}

/* ================= mach_msg ================= */
extern mach_msg_return_t mach_msg2_internal(
    void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/* a send to a kernel object? (only MIG ids of the kernel's subsystems are asked: one more call each) */
static int is_kobject(mach_msg_header_t *mh) {
    natural_t t = 0;
    mach_vm_address_t a = 0;
    u32 id = (u32)mh->msgh_id;
    if (getenv("PPCX_NO_KOBJ") || !MACH_PORT_VALID(mh->msgh_remote_port) ||
        !(id < 10000 || (id >= 617000 && id < 618000)))
        return 0;
    if (mach_port_kobject(mach_task_self(), mh->msgh_remote_port, &t, &a)) return 0;
    return t != 0 && t != ~0u;
}

extern volatile int g_mainrl_pending;
void cgs_mainrl_drain(void);
int cgs_mainrl_on(void);
int appkit_due(int);
int nm_on(void);

/* an RPC to a port this process receives on itself (fontd's ATS calls reach its own FontServer port): no kernel
   reply port for it - the server thread's reply then named our guarded reply port in this same space, and
   the kernel killed fontd (EXC_GUARD ILLEGAL_MOVE) */
static int own_receive(mach_port_t p) {
    mach_port_type_t t = 0;
    if (getenv("PPCX_KREPLY_SELF")) return 0;
    return mach_port_type(mach_task_self(), p, &t) == KERN_SUCCESS && (t & MACH_PORT_TYPE_RECEIVE);
}

/* A request sent with a send-once right to one of this process's ports, its answer awaited elsewhere (CFMessagePort's
   way: send, then run the run loop): today's services may insist on a reply port for it (EXC_GUARD
   REQUIRE_REPLY_PORT_SEMANTICS: 10.5's Dictionary was killed now and then), and a reply port cannot be in the port set
   a run loop waits on. The reply comes to a reply port of the call's own, and a thread hands it on to the port the
   guest named. */
typedef struct {
    mach_port_t via, to;
} relay_t;

static void *relay_main(void *v) {
    relay_t r = *(relay_t *)v;
    u32 room = 64 * 1024;
    mach_msg_header_t *m = 0;
    kern_return_t k;
    free(v);
    do {
        free(m);
        if (!(m = malloc(room))) break;
        k = mach_msg(m, MACH_RCV_MSG | MACH_RCV_LARGE, 0, room, r.via, MACH_MSG_TIMEOUT_NONE, 0);
        if (k == MACH_RCV_TOO_LARGE) room = m->msgh_size + MAX_TRAILER_SIZE;
    } while (k == MACH_RCV_TOO_LARGE);
    if (m && !k) {
        m->msgh_bits = (m->msgh_bits & MACH_MSGH_BITS_COMPLEX) |
                       MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, MACH_MSGH_BITS_REMOTE(m->msgh_bits));
        m->msgh_local_port = m->msgh_remote_port;
        m->msgh_remote_port = r.to;
        m->msgh_voucher_port = 0;
        if (!m->msgh_local_port) m->msgh_bits &= ~(u32)MACH_MSGH_BITS_LOCAL_MASK;
        if (mach_msg(m, MACH_SEND_MSG, m->msgh_size, 0, 0, MACH_MSG_TIMEOUT_NONE, 0)) mach_msg_destroy(m);
    } else
        mach_port_deallocate(mach_task_self(), r.to);
    free(m);
    if (!k) mach_port_mod_refs(mach_task_self(), r.via, MACH_PORT_RIGHT_RECEIVE, -1);
    return 0;
}

/* A reply port of the kind today's kernel wants for messages to its own servers, with a thread that passes the
   reply on to the guest's port to. 0: not needed, or not possible. */
static mach_port_t reply_relay(mach_port_t to) {
    mach_port_options_t po;
    mach_msg_type_name_t got;
    relay_t *r;
    pthread_t t;
    pthread_attr_t at;
    int e;
    if (!own_receive(to) || !(r = malloc(sizeof *r))) return 0;
    memset(&po, 0, sizeof po);
    po.flags = MPO_REPLY_PORT;
    if (mach_port_construct(mach_task_self(), &po, 0, &r->via)) {
        free(r);
        return 0;
    }
    if (mach_port_extract_right(mach_task_self(), to, MACH_MSG_TYPE_MAKE_SEND_ONCE, &r->to, &got)) {
        mach_port_mod_refs(mach_task_self(), r->via, MACH_PORT_RIGHT_RECEIVE, -1);
        free(r);
        return 0;
    }
    to = r->via;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    e = pthread_create(&t, &at, relay_main, r);
    pthread_attr_destroy(&at);
    if (e) {
        mach_port_mod_refs(mach_task_self(), to, MACH_PORT_RIGHT_RECEIVE, -1);
        mach_port_deallocate(mach_task_self(), r->to);
        free(r);
        return 0;
    }
    return to;
}

/* this thread's own reply port for RPCs (mach_reply_port no longer gives one on macOS 27.2: a constructed one) */
static mach_port_t kreply_port(void) {
    if (!t_kreply) {
        mach_port_options_t po;
        memset(&po, 0, sizeof po);
        po.flags = MPO_REPLY_PORT;
        if (mach_port_construct(mach_task_self(), &po, 0, &t_kreply)) t_kreply = mach_reply_port();
    }
    return t_kreply;
}

/* after an RPC on it: the guest sees its own port */
static void kreply_done(mach_msg_header_t *mh, kern_return_t kr, mach_port_t guest) {
    /* sent, no reply taken: a late one must not reach the next call */
    if (kr >= MACH_RCV_IN_PROGRESS && kr <= MACH_RCV_INVALID_REPLY) {
        mach_port_mod_refs(mach_task_self(), t_kreply, MACH_PORT_RIGHT_RECEIVE, -1);
        t_kreply = 0;
    } else if (kr || mh->msgh_local_port == t_kreply)
        mh->msgh_local_port = guest;
}

#include "dbg.h"

/* mach_msg (overwrite: mach_msg_overwrite): header and descriptors translated between the guest and this Mac,
   requests that are answered here picked out, then sent and received. A Mach error code. */
static int do_mach_msg(cpu_t *c, int overwrite) {
    ga_t msg = ga_of(c->gpr[3]);
    u32 option = c->gpr[4];
    ga_t send_size = ga_of(c->gpr[5]), rcv_size = ga_of(c->gpr[6]);
    u32 rcv_name = c->gpr[7], timeout = c->gpr[8];
    u32 notify = c->gpr[9];
    ga_t rmsg = overwrite && c->gpr[10] ? ga_of(c->gpr[10]) : msg;
    ga_t hroom;
    u32 hsize = 0;
    ga_t dl[64];
    void *oolp[32];
    int ndl = 0, noolp = 0, k;
    u8 *h;
    kern_return_t kr = 0;
    u32 intr = 0;
    const u32 sent = option & MACH_SEND_MSG; /* (option loses it when the call is answered here) */
    mach_setup();
    if (option & MACH_SEND_MSG) {
        u32 remote = ld32(msg + 8), id = ld32(msg + 20);
        int r = -1;
        t_rdisp = MACH_MSGH_BITS_LOCAL(ld32(msg));
        /* (ServerControl checkin, universe init) */
        if ((id == 10000 || id == 10002) && send_size >= 0x20) tb_client_send();
        if (g_ptask) vfork_names(msg, &remote);
        TR(1, "[mach] msg id %u to %#x (task %#x host %#x) opt %#x size %llu\n", id, remote, g_task, g_host, option,
            (u64)send_size);
        /* (a program we debug: dbg.h) */
        u32 dt;
        inf_t *df = g_ninferiors ? inf_of_port(remote, &dt) : 0;
        if (df)
            r = dbg_msg(c, msg, id, send_size, df, dt);
        else if (remote == g_task)
            r = task_msg(c, msg, id);
        else if (remote == g_host)
            r = host_msg(c, msg, id);
        else if (remote == g_clock)
            r = clock_msg(c, msg, id);
        else if (remote == g_calclock && remote)
            r = calclock_msg(c, msg, id);
        else if (remote == bootstrap_port && id >= 400 && id < 500)
            r = bootstrap_msg(c, msg, id, send_size);
        else if (is_thread_port(remote))
            r = thread_msg(c, msg, id);
        else if (remote && remote == g_secport && id >= 1000 && id < 1200)
            r = ucsp_msg(msg, id);
        else if (remote && id >= 3800 && id < 4900)
            r = rtask_msg(c, msg, id, remote);
        if (r == 0) {
            TR(1, "[mach] MIG %u on %#x answered here\n", id, remote);
            option &= ~(u32)MACH_SEND_MSG;
            if (!(option & MACH_RCV_MSG)) return 0;
        } else if (remote == g_task || remote == g_host || remote == g_clock || is_thread_port(remote)) {
            fprintf(stderr, "ppcx: MIG call %u on our %s port is not implemented\n", id,
                remote == g_task    ? "task"
                : remote == g_host  ? "host"
                : remote == g_clock ? "clock"
                                    : "thread");
            {
                u32 b[1] = {(u32)MIG_BAD_ID};
                reply(ld32(msg + 12), id, 1, b);
            }
            option &= ~(u32)MACH_SEND_MSG;
            if (!(option & MACH_RCV_MSG)) return 0;
        }
    }
    hroom = ((option & MACH_SEND_MSG) ? send_size + 4 * 64 : 0);
    if ((option & MACH_RCV_MSG) && rcv_size + 68 > hroom) hroom = rcv_size + 68;
    if (hroom < 256) hroom = 256;
    if (hroom > HOST_MSG_MAX + 4096) hroom = HOST_MSG_MAX + 4096;
    h = malloc(hroom);
    if (!h) return MACH_SEND_NO_BUFFER;
    if (option & MACH_SEND_MSG) {
        if (!guest_leopard() && !guest_tiger()) cfmp_sent(msg, send_size);
        kr = to_host(msg, send_size, h, hroom, &hsize, dl, &ndl, oolp, &noolp);
        if (kr) {
            for (k = 0; k < noolp; k++) free(oolp[k]);
            free(h);
            return kr;
        }
        swap_body(h, hsize);
        { /* a thread_create'd pthread's exit (_pthread_become_available): 'DEAD' to the recycle port moving its own
             thread port - a thread control port is immovable today (the send failed, Libc's assert ended Version
             Cue's Java). It goes with a dead name, which the reaper takes as "terminated", and the thread ends
             here, as the guest's thread_terminate after it would have. */
            mach_msg_header_t *mh = (mach_msg_header_t *)h;
            cpu_t *tc = cpu_current();
            if (mh->msgh_id == 0x44454144 && tc && tc->thread_port && mh->msgh_local_port == tc->thread_port &&
                MACH_MSGH_BITS_LOCAL(mh->msgh_bits) == MACH_MSG_TYPE_MOVE_SEND && !(option & MACH_RCV_MSG) &&
                !getenv("PPCX_DEAD_RAW")) {
                void thr_terminate(cpu_t *, ga_t, ga_t, u32, u32);
                mh->msgh_local_port = MACH_PORT_DEAD;
                kr = mach_msg(mh, MACH_SEND_MSG, hsize, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
                TR(1, "[mach] thread %#x exits ('DEAD' -> %#x)\n", tc->thread_port, kr);
                for (k = 0; k < noolp; k++) free(oolp[k]);
                free(h);
                if (kr) return kr;
                thr_terminate(tc, 0, 0, 0, 0);
            }
        }
        TR(1, "[mach] send %d to %#x (%u bytes) bits %#x local %#x rcv %#x\n", ((mach_msg_header_t *)h)->msgh_id,
            ((mach_msg_header_t *)h)->msgh_remote_port, hsize, ((mach_msg_header_t *)h)->msgh_bits,
            ((mach_msg_header_t *)h)->msgh_local_port, rcv_name);
        if (g_trace >= 2) {
            u32 j;
            fprintf(stderr, "[mach]   host:");
            for (j = 0; j < hsize / 4 && j < 24; j++) fprintf(stderr, " %08x", ((u32 *)h)[j]);
            fprintf(stderr, "\n");
        }
        if (g_trace >= 1 && cpu_current()) { /* who sends to a native port: the guest's frames */
            const char *guest_where(u32 a, char *buf, int n);
            char w[96];
            cpu_t *tc = cpu_current();
            ga_t sp = ga_of(tc->gpr[1]);
            int k;
            fprintf(stderr, "[mach]   from %s", guest_where(tc->lr, w, sizeof w));
            for (k = 0; k < 8 && sp && sp < 0xfffff000u; k++) {
                ga_t nsp = ldp(sp);
                u32 lr = nsp ? ldp(nsp + 2 * WSZ) : 0;
                if (!lr) break;
                fprintf(stderr, " < %s", guest_where(lr, w, sizeof w));
                sp = nsp;
            }
            fprintf(stderr, "\n");
        }
    }
    static int mt = -1;
    uint64_t t0 = 0;
    int sid = (option & MACH_SEND_MSG) ? ((mach_msg_header_t *)h)->msgh_id : -1;
    u32 sdst = (option & MACH_SEND_MSG) ? ((mach_msg_header_t *)h)->msgh_remote_port : 0;
    if (mt < 0) mt = getenv("PPCX_MSGTIME") ? atoi(getenv("PPCX_MSGTIME")) : 0;
    if (mt) t0 = mach_absolute_time();
    /* (a run loop's wait: nmenu.c) */
    {
        extern volatile int g_nm_safe;
        if (pthread_main_np()) g_nm_safe = !sent && (option & (MACH_SEND_MSG | MACH_RCV_MSG)) == MACH_RCV_MSG;
    }
    /* (not between a call answered here and its reply: a menu opened by the pass runs guest code, whose own calls took
       that reply - Pages' libobjc ended with "task_thread failed") */
    /* a receive: the main run loop first (cgs.c) */
    if ((option & MACH_RCV_MSG) && !(sent && !(option & MACH_SEND_MSG) && nm_on())) cgs_mainrl_drain();
    /* We are the trap: 10.6's mach_msg takes MACH_SEND_INTERRUPT / MACH_RCV_INTERRUPT off the options it passes to
       mach_msg_trap and retries an interrupted call itself, unless the caller asked for the interruption. Passed on
       without them, the host's mach_msg retried instead and the guest never saw one: a receive stayed blocked
       through thread_abort_safely (Adobe CS2 aborts its waiting threads so at quit; tabq). The host is asked for
       the interruptions, and the guest's own wrapper decides. (Not for the RPC on a kernel reply port below: that
       port is given up on a receive error.) PPCX_NO_MSGINTR=1: as before. */
    {
        static int off = -1;
        if (off < 0) off = getenv("PPCX_NO_MSGINTR") != 0;
        if (!off) intr = MACH_SEND_INTERRUPT | MACH_RCV_INTERRUPT;
    }
    if ((option & (MACH_SEND_MSG | MACH_RCV_MSG)) == MACH_RCV_MSG && pthread_main_np() &&
        (!(option & MACH_RCV_TIMEOUT) || timeout > 0)) {
        /* the app waits: its next key-down may come (cgs_win.h) */
        extern void cgs_guest_idle(void);
        cgs_guest_idle();
    }
    /* the one that did not fit (below) */
    if ((option & (MACH_SEND_MSG | MACH_RCV_MSG)) == MACH_RCV_MSG && t_big_msg && t_big_rcv == rcv_name) {
        free(h);
        h = t_big_msg;
        t_big_msg = 0;
        kr = MACH_MSG_SUCCESS;
    } else if ((option & (MACH_SEND_MSG | MACH_RCV_MSG)) == MACH_RCV_MSG && pthread_main_np() && cgs_mainrl_on() &&
               (!(option & MACH_RCV_TIMEOUT) || timeout > 50)) {
        /* a plain receive on the main thread waits in slices of 50 ms, the run loop getting its pass
           between them when another thread drew meanwhile; the guest sees one receive */
        uint64_t t0 = mach_absolute_time();
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        extern int appkit_input_hot(void);
        for (;;) {
            u32 sl = appkit_input_hot() ? 8 : 50;
            if (option & MACH_RCV_TIMEOUT) {
                uint64_t el = (mach_absolute_time() - t0) * tb.numer / tb.denom / 1000000;
                if (el < timeout && timeout - el < sl) sl = (u32)(timeout - el);
            }
            kr = mach_msg((mach_msg_header_t *)h, option | MACH_RCV_TIMEOUT | intr, 0, hroom, rcv_name, sl, notify);
            if (ENV_ONCE("PPCX_RCVLOG"))
                fprintf(stderr, "[rcv] main %#x on %#x -> %#x id %d after %.1f ms\n", option, rcv_name, kr,
                    kr ? 0 : ((mach_msg_header_t *)h)->msgh_id,
                    (mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6);
            if (kr != MACH_RCV_TIMED_OUT) break;
            if (g_mainrl_pending || appkit_due(0)) cgs_mainrl_drain();
            if (option & MACH_RCV_TIMEOUT) {
                uint64_t el = (mach_absolute_time() - t0) * tb.numer / tb.denom / 1000000;
                if (el >= timeout) break;
            }
        }
    } else if ((option & MACH_SEND_MSG) && is_kobject((mach_msg_header_t *)h)) {
        /* to a kernel object (another task's port, a vm map, a memory entry...): today's kernel takes these only
           as kobject calls (a plain mach_msg there: EXC_GUARD INVALID_OPTIONS) */
        mach_msg_header_t *mh = (mach_msg_header_t *)h;
        u32 dc = (mh->msgh_bits & MACH_MSGH_BITS_COMPLEX) ? ((mach_msg_body_t *)(mh + 1))->msgh_descriptor_count : 0;
        u32 rs = (option & MACH_RCV_MSG) ? hroom : 0, ld = MACH_MSGH_BITS_LOCAL(mh->msgh_bits), rport = rcv_name;
        /* the reply to a reply port, as below: where macOS enforces it, a plain one there ends the process (EXC_GUARD
           KOBJECT_REPLY_PORT_SEMANTICS on port 1: Classic's coreservicesd at its first IOKit call, on a 27.3 beta) */
        int rpc = (option & MACH_RCV_MSG) && rcv_name && mh->msgh_local_port == rcv_name &&
                  (ld == MACH_MSG_TYPE_MAKE_SEND_ONCE || ld == MACH_MSG_TYPE_MAKE_SEND);
        if (rpc) {
            mh->msgh_local_port = rport = kreply_port();
            mh->msgh_bits = (mh->msgh_bits & ~(u32)MACH_MSGH_BITS_LOCAL_MASK) | (MACH_MSG_TYPE_MAKE_SEND_ONCE << 8);
        }
        TR(1, "[mach] kobject call id %d to %#x\n", mh->msgh_id, mh->msgh_remote_port);
        kr = mach_msg2_internal(h, (u64)(option & ~(u32)MACH_RCV_LARGE) | 0x200000000ull /* MACH64_SEND_KOBJECT_CALL */,
            mh->msgh_bits | ((u64)hsize << 32), mh->msgh_remote_port | ((u64)mh->msgh_local_port << 32),
            mh->msgh_voucher_port | ((u64)(u32)mh->msgh_id << 32), dc | ((u64)rport << 32), rs, timeout);
        if (rpc) kreply_done(mh, kr, rcv_name);
        TR(1, "[mach] kobject call -> %#x\n", kr);
    } else if ((option & (MACH_SEND_MSG | MACH_RCV_MSG)) == (MACH_SEND_MSG | MACH_RCV_MSG) &&
               !getenv("PPCX_NO_KREPLY") &&
               (MACH_MSGH_BITS_LOCAL(((mach_msg_header_t *)h)->msgh_bits) == MACH_MSG_TYPE_MAKE_SEND_ONCE ||
                   (MACH_MSGH_BITS_LOCAL(((mach_msg_header_t *)h)->msgh_bits) == MACH_MSG_TYPE_MAKE_SEND &&
                       !getenv("PPCX_NO_KREPLY_MS"))) &&
               ((mach_msg_header_t *)h)->msgh_local_port == rcv_name && rcv_name &&
               MACH_PORT_VALID(((mach_msg_header_t *)h)->msgh_remote_port) &&
               !own_receive(((mach_msg_header_t *)h)
                       ->msgh_remote_port)) { /* (to a null port with a reply port: EXC_GUARD INVALID_OPTIONS) */
        /* an RPC: the reply comes to a kernel reply port of this thread's for the one call (services such as the
           window server's require one: EXC_GUARD REQUIRE_REPLY_PORT_SEMANTICS), and the guest sees it on its own
           port. (mach_reply_port gives the guest a plain port: 10.6 code uses it in ways a reply port refuses.) */
        ((mach_msg_header_t *)h)->msgh_local_port = kreply_port();
        /* (an RPC whose reply right is a send right, as Security's MIG to securityd makes it: a reply port takes
           only a send-once right, and securityd's port insists on one - the process was killed, EXC_GUARD) */
        ((mach_msg_header_t *)h)->msgh_bits = (((mach_msg_header_t *)h)->msgh_bits & ~(u32)MACH_MSGH_BITS_LOCAL_MASK) |
                                              (MACH_MSG_TYPE_MAKE_SEND_ONCE << 8);
        if (getenv("PPCX_KREPLYLOG")) {
            fprintf(stderr, "[kreply] id %d to %#x opt %#x timeout %u\n", ((mach_msg_header_t *)h)->msgh_id,
                ((mach_msg_header_t *)h)->msgh_remote_port, option, timeout);
            fflush(stderr);
        }
        kr = mach_msg((mach_msg_header_t *)h, option & ~(u32)MACH_RCV_LARGE, hsize, hroom, t_kreply, timeout, notify);
        kreply_done((mach_msg_header_t *)h, kr, rcv_name);
    } else if (({
                   extern int g_in_layout_sync;
                   g_in_layout_sync;
               }) &&
               (option & MACH_SEND_MSG) && !(option & MACH_RCV_MSG) &&
               MACH_MSGH_BITS_LOCAL(((mach_msg_header_t *)h)->msgh_bits) == MACH_MSG_TYPE_MAKE_SEND_ONCE &&
               MACH_PORT_VALID(((mach_msg_header_t *)h)->msgh_remote_port) &&
               !own_receive(((mach_msg_header_t *)h)->msgh_remote_port)) {
        kr = MACH_SEND_INVALID_DEST;
    } else {
        mach_msg_header_t *mh = (mach_msg_header_t *)h;
        mach_port_t via = 0, local = mh->msgh_local_port;
        if ((option & MACH_SEND_MSG) && !(option & MACH_RCV_MSG) &&
            MACH_MSGH_BITS_LOCAL(mh->msgh_bits) == MACH_MSG_TYPE_MAKE_SEND_ONCE && MACH_PORT_VALID(local) &&
            MACH_PORT_VALID(mh->msgh_remote_port) && !own_receive(mh->msgh_remote_port) && (via = reply_relay(local)))
            mh->msgh_local_port = via;
        kr = mach_msg(mh, option | intr, hsize, (option & MACH_RCV_MSG) ? hroom : 0, rcv_name, timeout, notify);
        /* (not sent: the thread's receive ends) */
        if (via) {
            mh->msgh_local_port = local;
            if (kr) mach_port_mod_refs(mach_task_self(), via, MACH_PORT_RIGHT_RECEIVE, -1);
        }
    }
    if (kr && (option & MACH_SEND_MSG)) TR(1, "[mach] send -> %#x\n", kr);
    /* PPCX_MSGTIME=1: calls that took over 2 ms (send id, destination, receive port) */
    if (mt) {
        mach_timebase_info_data_t tb;
        double ms;
        mach_timebase_info(&tb);
        ms = (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
        if (ms > (mt > 1 ? 0 : 2))
            fprintf(stderr, "[msgtime] %.1f ms: opt %#x send id %d to %#x, rcv on %#x%s\n", ms, option, sid, sdst,
                rcv_name, pthread_main_np() ? " (main)" : "");
    }
    if (option & MACH_SEND_MSG) {
        if (kr != MACH_SEND_INVALID_DEST && kr != MACH_SEND_TIMED_OUT && kr != MACH_SEND_INVALID_RIGHT &&
            kr != MACH_SEND_INVALID_MEMORY)
            for (k = 0; k < ndl; k++) mem_free(dl[2 * k], dl[2 * k + 1]); /* sent: the deallocate flag */
        for (k = 0; k < noolp; k++) free(oolp[k]);
    }
    if ((option & MACH_RCV_MSG) && kr == MACH_MSG_SUCCESS) {
        cfmp_received(h, hroom);
        if (t_ucsp && ((mach_msg_header_t *)h)->msgh_id == t_ucsp) {
            mach_msg_security_trailer_t *t =
                (mach_msg_security_trailer_t *)(h + ((((mach_msg_header_t *)h)->msgh_size + 3) & ~3u));
            if (t->msgh_trailer_size >= sizeof *t) t->msgh_sender.val[0] = t->msgh_sender.val[1] = 0;
            t_ucsp = 0;
        }
        kr = to_guest(h, rmsg, rcv_size);
        TR(1, "[mach] received %d on %#x (%u bytes)%s\n", ((mach_msg_header_t *)h)->msgh_id,
            ((mach_msg_header_t *)h)->msgh_local_port, ((mach_msg_header_t *)h)->msgh_size,
            kr ? " - too large for the guest" : "");
        /* it stays queued for the next try with a larger buffer (10.4's CFRunLoop: 1 KB first) */
        if (kr == MACH_RCV_TOO_LARGE && (option & MACH_RCV_LARGE)) {
            st32(rmsg + 4, ((mach_msg_header_t *)h)->msgh_size);
            t_big_msg = h;
            t_big_rcv = rcv_name;
            return kr;
        }
        if (kr)
            mach_msg_destroy((mach_msg_header_t *)h);
        else if (g_trace >= 2) {
            u32 j, gz = ld32(rmsg + 4);
            fprintf(stderr, "[mach]   guest:");
            for (j = 0; j < gz / 4 + 2 && j < 24; j++) fprintf(stderr, " %08x", ld32(rmsg + 4 * j));
            fprintf(stderr, "\n");
        }
    } else if ((option & MACH_RCV_MSG) && kr == MACH_RCV_TOO_LARGE && (option & MACH_RCV_LARGE)) {
        st32(rmsg + 4, ((mach_msg_header_t *)h)->msgh_size); /* the size needed */
    }
    free(h);
    return kr;
}

/* Mach trap -n of the guest; its result. */
int mach_trap(cpu_t *c, int n) {
    mach_setup();
    TR(1, "[mach] trap -%d(%08x, %08x, %08x)\n", n, (u32)c->gpr[3], (u32)c->gpr[4], (u32)c->gpr[5]);
    if (n >= 33 && n <= 39) return mach_sem_trap(c, n);
    switch (n) {
    /* mach_reply_port: today's kernel reply port has rules 10.6 callers do not follow (EXC_GUARD
       REQUIRE_REPLY_PORT_SEMANTICS when a Carbon menu opened): a plain receive right, as rhost
       gives (PPCX_KERNEL_REPLY=1: the kernel's) */
    case 26:
        if (!getenv("PPCX_KERNEL_REPLY")) {
            mach_port_name_t n = 0;
            return mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &n) == KERN_SUCCESS ? (int)n : 0;
        }
        return (int)mach_reply_port();
    case 27: return (int)(c->thread_port ? c->thread_port : (c->thread_port = mach_thread_port()));
    case 28: g_ptask = 0; return (int)g_task;
    case 29: return (int)g_host;
    case 31: return do_mach_msg(c, 0);
    case 32: return do_mach_msg(c, 1);
    /* map_fd(fd, offset, &addr, findspace, size): a private copy of a file's part */
    case 43: {
        u32 off = c->gpr[4];
        ga_t va = ga_of(c->gpr[5]), n = (ga_t)c->gpr[7], at;
        ssize_t r;
        int was0 = mem_mapped(0, 1);
        if ((off & (GPAGE - 1)) || !n || !mem_mapped(va, 4)) return KERN_INVALID_ARGUMENT;
        if (!(at = mem_alloc(c->gpr[6] ? 0 : ld32(va), n, c->gpr[6] ? MEM_ANYWHERE : MEM_FIXED_NOREPLACE)) &&
            !zero_ok(ld32(va), c->gpr[6] ? MEM_ANYWHERE : MEM_FIXED_NOREPLACE, was0))
            return KERN_NO_SPACE;
        r = pread((int)c->gpr[3], GPTR(at), n, off);
        TR(1, "[mem] map_fd(%d, %#x, %#llx) -> %08llx (%zd bytes)\n", (int)c->gpr[3], off, (u64)n, (u64)at, r);
        if (r < 0) {
            mem_free(at, n);
            return KERN_INVALID_ARGUMENT;
        }
        st32(va, at);
        return KERN_SUCCESS;
    }
    /* task_for_pid(target, pid, &task): ourselves; others as the host allows */
    case 45: {
        mach_port_t t = 0;
        kern_return_t k;
        if ((pid_t)c->gpr[4] == getpid()) {
            st32(c->gpr[5], g_task);
            return 0;
        }
        /* a program we start to debug it (dbg.h) */
        {
            u32 p = dbg_task_for((int)c->gpr[4]);
            if (p) {
                st32(c->gpr[5], p);
                return 0;
            }
        }
        if ((t = tb_task_for((int)c->gpr[4]))) {
            TR(1, "[taskbroker] task_for_pid(%d) -> %#x\n", (int)c->gpr[4], t);
            st32(c->gpr[5], t);
            return 0;
        }
        k = task_for_pid(mach_task_self(), (int)c->gpr[4], &t);
        if (!k) st32(c->gpr[5], t);
        return (int)k;
    }
    case 46: {
        u32 dt;
        inf_t *df = inf_of_port(c->gpr[3], &dt);
        if (df && dt == ~0u) {
            st32(c->gpr[4], (u32)df->pid);
            return 0;
        }
        /* pid_for_task */
        int pid = 0;
        kern_return_t k = pid_for_task(c->gpr[3], &pid);
        if (!k) st32(c->gpr[4], (u32)pid);
        return (int)k;
    }
    case 61: /* thread_switch(thread, option, ms) */
        /* option 2 (WAIT) is a sleep: 10.4's sleepUntilDate: uses it. Only yielding, the thread behind a turning
           progress indicator took a whole processor (Classic's preference pane while it looks for system folders) */
        if (c->gpr[4] == 2) {
            thread_switch(MACH_PORT_NULL, SWITCH_OPTION_WAIT, c->gpr[5]);
            return 0;
        }
        /* fall through */
    /* swtch_pri, swtch */
    case 59:
    case 60: sched_yield(); return 0;
    /* mach_timebase_info: ns */
    case 89:
        st32(c->gpr[3], 1);
        st32(c->gpr[3] + 4, 1);
        return 0;
    case 90: { /* mach_wait_until(u64 deadline in r3:r4) */
        u64 dl = WSZ == 8 ? (u64)c->gpr[3] : (u64)c->gpr[3] << 32 | c->gpr[4], t = now_ns();
        if (dl > t) {
            /* A short wait on a critical timer of the thread's own: in a VM, a process not started as an app gets ~40
               ms of timer slack, and Halo's frame limiter (MPDelayUntil 10 ms) overslept to 14 frames a second (rhost's
               R2_WAIT_PLAIN has the same). PPCX_WAIT_PLAIN=1: nanosleep. */
            static __thread mach_port_t mkt;
            static int plain = -1;
            if (plain < 0) plain = getenv("PPCX_WAIT_PLAIN") != 0;
            if (!plain && dl - t < 200000000ull && (mkt || (mkt = mk_timer_create()))) {
                mach_timebase_info_data_t tb;

                struct {
                    mach_msg_header_t h;
                    char pad[128];
                } m;

                mach_timebase_info(&tb);
                if (!mk_timer_arm_leeway(mkt, 1 /* MK_TIMER_CRITICAL */,
                        mach_absolute_time() + (uint64_t)((__uint128_t)(dl - t) * tb.denom / tb.numer), 0)) {
                    mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m, mkt,
                        (mach_msg_timeout_t)((dl - t) / 1000000ull + 50), MACH_PORT_NULL);
                    return 0;
                }
            }
            {
                struct timespec ts = {(time_t)((dl - t) / 1000000000ull), (long)((dl - t) % 1000000000ull)};
                nanosleep(&ts, 0);
            }
        }
        return 0;
    }
    case 91: return (int)mk_timer_create(); /* mk_timer_create */
    case 92: return (int)mk_timer_destroy(c->gpr[3]);
    /* mk_timer_arm(timer, deadline): the guest's time base is ns */
    case 93: {
        static mach_timebase_info_data_t tb;
        u64 ns = WSZ == 8 ? (u64)c->gpr[4] : (u64)c->gpr[4] << 32 | c->gpr[5];
        if (!tb.denom) mach_timebase_info(&tb);
        if (ENV_ONCE("PPCX_TIMERLOG")) {
            u64 now = (u64)((__uint128_t)mach_absolute_time() * tb.numer / tb.denom);
            fprintf(stderr, "[timer] %.3f arm %#llx in %.3f ms\n", (double)now / 1e9, (u64)c->gpr[3],
                ((double)ns - (double)now) / 1e6);
        }
        /* without leeway: a plain arm may be coalesced by the host (a 60 Hz Carbon timer fired 50-130 ms
           apart); 10.6 had no timer coalescing. PPCX_TIMER_COALESCE=1: as the host likes. */
        if (!ENV_ONCE("PPCX_TIMER_COALESCE")) {
            kern_return_t k = mk_timer_arm_leeway(
                c->gpr[3], 1 /* MK_TIMER_CRITICAL */, (uint64_t)((__uint128_t)ns * tb.denom / tb.numer), 0);
            if (k && ENV_ONCE("PPCX_TIMERLOG")) fprintf(stderr, "[timer] arm %#llx: error %#x\n", (u64)c->gpr[3], k);
            return (int)k;
        }
        return (int)mk_timer_arm(c->gpr[3], (uint64_t)((__uint128_t)ns * tb.denom / tb.numer));
    }
    case 94: {
        u64 r = 0;
        kern_return_t k;
        if (ENV_ONCE("PPCX_TIMERLOG")) fprintf(stderr, "[timer] cancel %#llx\n", (u64)c->gpr[3]);
        k = mk_timer_cancel(c->gpr[3], c->gpr[4] ? &r : 0);
        if (c->gpr[4]) st64(c->gpr[4], r);
        return (int)k;
    }
    }
    fprintf(stderr, "ppcx: Mach trap -%d is not implemented (pc %08x)\n", n, c->pc);
    return KERN_NOT_SUPPORTED;
}
