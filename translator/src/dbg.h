/* dbg.h (in mach.c) - Darwin's debugging interface between two ppcx processes: a PowerPC gdb and the program it
   starts.

   gdb asks for the program's task port and its threads' ports, sets its exception port on the task, and
   answers the exceptions. Today's kernel gives none of that here (task_for_pid, and a thread's port can't be sent),
   and what gdb wants to see is the PowerPC program, not the translator. So in gdb's process the task and each thread
   are ports of its own that only stand for them; requests to those ports are recognised in do_mach_msg:
     - memory: with the program's real task port, which it hands over (rtask_msg);
     - threads, suspend / resume, regions: sent on to a helper thread ("agent") in the program, which answers with the
       same handlers a program's requests about itself get (thread_msg, task_msg), straight to gdb's reply port;
     - exception ports: kept in gdb's process.
   The program's exceptions (gexc.c), its start (exec) and its signals go to gdb's process, where they become the
   kernel's exception_raise to the port gdb set. ptrace (sys.c): TRACE_ME marks the child, which passes it on
   through exec (PPCX_TRACED); THUPDATE says which signal goes on to the program.
   Not here: attaching to a program that already runs. PPCX_DBGLOG=1 logs. */
#include <sys/sysctl.h>
#include <signal.h>
#define DBG_HELLO 0x0a52b000 /* program -> gdb: its task, its agent */
#define DBG_EXC 0x0a52b001 /* program -> gdb: an exception; answered {handled, signal} */
#define DBG_MIG 0x0a52b002 /* gdb -> agent: a guest's MIG request, answered to the guest's reply port */
#define DBG_OP 0x0a52b003 /* gdb -> agent: list the threads / code changed / detached */

enum { OP_LIST, OP_INVAL, OP_DETACH };

#define DBG_MAXTH 512

typedef struct {
    mach_msg_header_t h;
    mach_msg_body_t b;
    mach_msg_port_descriptor_t task, agent;
    int pid;
} dbg_hello_t;

typedef struct {
    mach_msg_header_t h;
    int pid;
    u32 tid;
    int exc;
    u32 pad;
    u64 code0, code1;
} dbg_exc_t;

typedef struct {
    mach_msg_header_t h;
    int rc, sig;
} dbg_excr_t;

typedef struct {
    mach_msg_header_t h;
    u32 tid, size;
    u8 m[1024];
} dbg_mig_t;

typedef struct {
    mach_msg_header_t h;
    u32 op, len;
    u64 a;
} dbg_op_t;

typedef struct {
    mach_msg_header_t h;
    u32 n, tid[DBG_MAXTH];
} dbg_opr_t;

static int dbglog(void) {
    return ENV_ONCE("PPCX_DBGLOG");
}

#define DL(...)                                     \
    do {                                            \
        if (dbglog()) {                             \
            fprintf(stderr, "[dbg %d] ", getpid()); \
            fprintf(stderr, __VA_ARGS__);           \
            fputc('\n', stderr);                    \
        }                                           \
    } while (0)
/* (gexc.c) */
int gexc_to(cpu_t *c, u32 port, u32 behavior, u32 flavor, u32 th, u32 ta, int exc, u64 code0, u64 code1);

/* a call and its answer over a port of its own; 0 or a mach error */
static kern_return_t dbg_rpc(mach_msg_header_t *m, u32 size, mach_msg_header_t *r, u32 rsize, mach_msg_timeout_t ms) {
    mach_port_t p = 0;
    kern_return_t kr;

    struct {
        mach_msg_header_t h;
        u8 b[sizeof(dbg_opr_t) + 128];
    } a;

    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p)) return KERN_RESOURCE_SHORTAGE;
    m->msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    m->msgh_local_port = p;
    m->msgh_size = size;
    kr = mach_msg(m, MACH_SEND_MSG, size, 0, 0, 0, 0);
    if (!kr) do
            kr = mach_msg(&a.h, MACH_RCV_MSG | (ms ? MACH_RCV_TIMEOUT : 0), 0, sizeof a, p, ms, 0);
        while (kr == MACH_RCV_INTERRUPTED);
    /* (the send-once notification: it has gone) */
    if (!kr && a.h.msgh_id != m->msgh_id + 100) kr = MACH_SEND_INVALID_DEST;
    if (!kr) memcpy(r, &a, a.h.msgh_size < rsize ? a.h.msgh_size : rsize);
    mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
    return kr;
}

static void dbg_answer(mach_msg_header_t *req, mach_msg_header_t *r, u32 size) {
    if (!MACH_PORT_VALID(req->msgh_remote_port)) return;
    r->msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
    r->msgh_remote_port = req->msgh_remote_port;
    r->msgh_local_port = 0;
    r->msgh_id = req->msgh_id + 100;
    r->msgh_size = size;
    if (mach_msg(r, MACH_SEND_MSG | MACH_SEND_TIMEOUT, size, 0, 0, 1000, 0)) mach_msg_destroy(r);
}

static void dbg_name(char *b, size_t n, int pid) {
    snprintf(b, n, "com.behistun.debug.%d", pid);
}

/* ---------------- gdb's process ---------------- */
typedef struct {
    int pid, nth, sig;
    u32 port;
    mach_port_t agent, task;

    /* (tid: the thread's port in the program; 0 its main thread, the same after an exec) */
    struct {
        u32 tid, port;
    } th[DBG_MAXTH];

    struct {
        u32 port, behavior, flavor;
    } exc[14];
} inf_t;

static inf_t *g_inferiors[16];
static int g_ninferiors;
static pthread_mutex_t g_infmu = PTHREAD_MUTEX_INITIALIZER;

static inf_t *inf_of_pid(int pid) {
    int k;
    for (k = 0; k < g_ninferiors; k++)
        if (g_inferiors[k]->pid == pid) return g_inferiors[k];
    return 0;
}

static inf_t *inf_of_port(u32 p, u32 *tid) { /* *tid: ~0 for the task */
    int k, j;
    for (k = 0; k < g_ninferiors; k++) {
        if (g_inferiors[k]->port == p) {
            *tid = ~0u;
            return g_inferiors[k];
        }
        for (j = 0; j < g_inferiors[k]->nth; j++)
            if (g_inferiors[k]->th[j].port == p) {
                *tid = g_inferiors[k]->th[j].tid;
                return g_inferiors[k];
            }
    }
    return 0;
}

int dbg_is_proxy(u32 port) {
    u32 t;
    return g_ninferiors && inf_of_port(port, &t) != 0;
}

static u32 inf_thread(inf_t *f, u32 tid) {
    int k;
    u32 p = 0;
    pthread_mutex_lock(&g_infmu);
    for (k = 0; k < f->nth && !p; k++)
        if (f->th[k].tid == tid) p = f->th[k].port;
    if (!p && f->nth < DBG_MAXTH && (p = mach_new_port())) {
        f->th[f->nth].tid = tid;
        f->th[f->nth].port = p;
        f->nth++;
    }
    pthread_mutex_unlock(&g_infmu);
    return p;
}

static void *dbg_exc_thread(void *arg) { /* one exception: to the port gdb set, its answer back */
    dbg_exc_t *m = arg;
    inf_t *f = inf_of_pid(m->pid);
    dbg_excr_t r;
    int e = m->exc;
    memset(&r, 0, sizeof r);
    r.rc = -1;
    if (f && e > 0 && e < 14 && f->exc[e].port) {
        DL("exception %d (%#llx %#llx) of thread %#x to port %#x", e, m->code0, m->code1, m->tid, f->exc[e].port);
        r.rc = gexc_to(0, f->exc[e].port, f->exc[e].behavior, f->exc[e].flavor, inf_thread(f, m->tid), f->port, e,
            m->code0, m->code1);
        r.sig = f->sig;
        f->sig = 0;
        DL("exception %d of thread %#x answered: %d, signal %d", e, m->tid, r.rc, r.sig);
    } else
        DL("exception %d of pid %d: no port for it", e, m->pid);
    dbg_answer(&m->h, &r.h, sizeof r);
    free(m);
    return 0;
}

/* In gdb's process: receives the programs' greetings and exceptions; each exception gets a thread of its own, since
   gdb takes its time to answer. */
static void *dbg_server(void *arg) {
    mach_port_t p = (mach_port_t)(uintptr_t)arg;
    for (;;) {
        union {
            mach_msg_header_t h;
            dbg_hello_t hi;
            dbg_exc_t e;
            u8 b[512];
        } u;

        int pid = 0;
        inf_t *f;
        pthread_t t;
        if (mach_msg(&u.h, MACH_RCV_MSG, 0, sizeof u, p, 0, 0)) {
            usleep(10000);
            continue;
        }
        if (u.h.msgh_id == DBG_HELLO && (u.h.msgh_bits & MACH_MSGH_BITS_COMPLEX) && u.hi.b.msgh_descriptor_count == 2 &&
            !pid_for_task(u.hi.task.name, &pid) && pid == u.hi.pid && (f = inf_of_pid(pid))) {
            /* (the ones from before an exec are dead names) */
            f->task = u.hi.task.name;
            f->agent = u.hi.agent.name;
            DL("pid %d is here", pid);
            dbg_answer(&u.h, &(dbg_excr_t){.rc = 0}.h, sizeof(dbg_excr_t));
        } else if (u.h.msgh_id == DBG_EXC && !(u.h.msgh_bits & MACH_MSGH_BITS_COMPLEX)) {
            dbg_exc_t *m = malloc(sizeof *m);
            *m = u.e;
            if (pthread_create(&t, 0, dbg_exc_thread, m))
                free(m);
            else
                pthread_detach(t);
        } else
            mach_msg_destroy(&u.h);
    }
    return 0;
}

/* task_for_pid of a child of ours: the port that stands for it */
static u32 dbg_task_for(int pid) {
    static int serving;
    struct kinfo_proc ki;
    size_t n = sizeof ki;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid}, k;
    inf_t *f;
    u32 r = 0;
    const char *me = strrchr(g_exe_path, '/');
    if (!me || strncmp(me + 1, "gdb", 3)) return 0; /* (Mac OS X lets only programs of the procmod group ask) */
    if (getenv("PPCX_NO_DEBUG") || sysctl(mib, 4, &ki, &n, 0, 0) || !n || ki.kp_eproc.e_ppid != getpid()) return 0;
    pthread_mutex_lock(&g_infmu);
    if (!serving) {
        char nm[64];
        mach_port_t p = mach_new_port();
        pthread_t t;
        dbg_name(nm, sizeof nm, getpid());
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (p && !bootstrap_register(bootstrap_port, nm, p) && !pthread_create(&t, 0, dbg_server, (void *)(uintptr_t)p))
            serving = 1;
#pragma clang diagnostic pop
        else
            DL("%s can't be registered", nm);
    }
    if (serving && !(f = inf_of_pid(pid))) {
        for (k = 0; k < g_ninferiors; k++)
            if (kill(g_inferiors[k]->pid, 0)) break; /* (one that has gone: its place) */
        if (k < 16 && (f = calloc(1, sizeof *f))) {
            f->pid = pid;
            f->port = mach_new_port();
            g_inferiors[k] = f;
            if (k == g_ninferiors) g_ninferiors++;
        }
    }
    if (serving && f) r = f->port;
    pthread_mutex_unlock(&g_infmu);
    DL("task_for_pid(%d) -> %#x", pid, r);
    return r;
}

static kern_return_t dbg_op(inf_t *f, u32 op, u64 a, u32 len, dbg_opr_t *r) {
    dbg_op_t m;
    memset(&m, 0, sizeof m);
    memset(r, 0, 32);
    if (!f->agent) return MACH_SEND_INVALID_DEST;
    m.h.msgh_remote_port = f->agent;
    m.h.msgh_id = DBG_OP;
    m.op = op;
    m.a = a;
    m.len = len;
    return dbg_rpc(&m.h, sizeof m, &r->h, sizeof *r, 5000);
}

/* 32 empty exception ports, as the set / swap calls' reply lists the ones before */
static void reply_noexc(u32 rp, u32 id) {
    u32 w[1 + 64 + 3], k;
    memset(w, 0, sizeof w);
    w[0] = 32;
    for (k = 0; k < 32; k++) w[2 + 2 * k] = MACH_MSG_TYPE_COPY_SEND;
    send_reply_raw(rp, id, 1, w, 1 + 64 + 3); /* (NDR, count 0) */
}

/* a request to a port that stands for the program (tid ~0) or one of its threads */
static int dbg_msg(cpu_t *c, ga_t msg, u32 id, ga_t size, inf_t *f, u32 tid) {
    u32 rp = ld32(msg + 12), b[80], k;
    dbg_opr_t r;
    kern_return_t kr;
    memset(b, 0, sizeof b);
    if (id == 3603 || id == 3604)
        DL("  flavor %u, %u words", ARG(0), ARG(1));
    else if (id >= 3800)
        DL("  address %08x (32: %08x) size %08x %08x", ld32(msg + 36), ARG(0), ARG(2), ARG(3));
    DL("request %u to %s %#x", id, tid == ~0u ? "the task" : "thread", tid == ~0u ? (u32)f->pid : tid);
    if (tid == ~0u) switch (id) {
        case 3401:
            kill(f->pid, SIGKILL);
            reply(rp, id, 1, b);
            return 0;
        case 3402: {
            mach_port_t live[DBG_MAXTH];
            if (dbg_op(f, OP_LIST, 0, 0, &r)) {
                r.n = 1;
                r.tid[0] = 0;
            }
            for (k = 0; k < r.n && k < DBG_MAXTH; k++) live[k] = inf_thread(f, r.tid[k]);
            send_threads(rp, live, k, 0);
            return 0;
        }
        case 3413:
        case 3415: { /* (port descriptor, NDR) mask, behavior, flavor */
            u32 mask = ld32(msg + 48);
            for (k = 1; k < 14; k++)
                if (mask & (1u << k)) {
                    f->exc[k].port = ld32(msg + 28);
                    f->exc[k].behavior = ld32(msg + 52);
                    f->exc[k].flavor = ld32(msg + 56);
                }
            DL("exception port %#x mask %#x behavior %#x flavor %u", ld32(msg + 28), mask, ld32(msg + 52),
                ld32(msg + 56));
            if (id == 3413)
                reply(rp, id, 1, b);
            else
                reply_noexc(rp, id);
            return 0;
        }
        case 3414: reply_noexc(rp, id); return 0;
        /* mach_port_names: none (gdb only looks for the exception ports' names) */
        case 3200: {
            struct {
                mach_msg_header_t h;
                mach_msg_body_t b;
                mach_msg_ool_descriptor_t d[2];
                u8 ndr[8];
                u32 cnt[2];
            } m;

            memset(&m, 0, sizeof m);
            m.h.msgh_bits =
                MACH_MSGH_BITS(t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            m.h.msgh_remote_port = rp;
            m.h.msgh_id = 3300;
            m.h.msgh_size = sizeof m;
            m.b.msgh_descriptor_count = 2;
            for (k = 0; k < 2; k++) {
                m.d[k].copy = MACH_MSG_VIRTUAL_COPY;
                m.d[k].type = MACH_MSG_OOL_DESCRIPTOR;
            }
            mach_msg(&m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, 0, 0, 0);
            return 0;
        }
        case 3806:
        case 4805: break;
        /* (its agent: below) */
        case 3800:
        case 3803:
        case 3821:
        case 3822:
        case 3824:
        case 4802:
        case 4815:
        case 4816:
        case 3813:
        case 4812: break;
        default:
            if ((id >= 3800 && id < 3900) || (id >= 4800 && id < 4900)) {
                u64 a = 0;
                u32 n = 0;
                /* a write: its code pages are read-only, and may be translated already */
                if (id == 3807 || id == 4806) {
                    n = ld32(msg + (WSZ == 8 ? 40 : 32));
                    a = rt_off(id == 4806 ? ld64(msg + (WSZ == 8 ? 52 : 48)) : ld32(msg + 48));
                    if (f->task)
                        mach_vm_protect(f->task, RT_BASE + (a & ~0x3fffull), ((a & 0x3fff) + n + 0x3fff) & ~0x3fffu, 0,
                            VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
                }
                if (!f->task || !rtask_is_ppcx(f->task) || rtask_msg(c, msg, id, f->task)) {
                    b[0] = KERN_INVALID_ADDRESS;
                    reply(rp, id, 1, b);
                }
                if (n) dbg_op(f, OP_INVAL, a, n, &r);
                return 0;
            }
        }
    else
        switch (id) {
        case 3600:
            b[0] = KERN_FAILURE;
            reply(rp, id, 1, b);
            return 0;
        /* (abort: its waits are the translator's) */
        case 3607:
        case 3608:
        case 3609:
        case 3613:
        case 3616:
        case 3617: reply(rp, id, 1, b); return 0;
        case 3614:
        case 3615: reply_noexc(rp, id); return 0;
        }
    if (f->agent && size >= 24 && size <= 1024 && !(ld32(msg) & MACH_MSGH_BITS_COMPLEX)) {
        dbg_mig_t m;
        memset(&m.h, 0, sizeof m.h);
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, t_rdisp ? t_rdisp : MACH_MSG_TYPE_MAKE_SEND_ONCE);
        m.h.msgh_remote_port = f->agent;
        m.h.msgh_local_port = rp;
        m.h.msgh_id = DBG_MIG;
        m.h.msgh_size = (u32)offsetof(dbg_mig_t, m) + ((size + 3) & ~(ga_t)3u);
        m.tid = tid;
        m.size = size;
        memcpy(m.m, GPTR(msg), size);
        if (!(kr = mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, 0, 0, 0))) return 0;
        DL("the agent of %d is gone (%#x)", f->pid, kr);
    }
    /* between fork and the program's start (a shell, another native program): it stands still in an exception or runs
     * on its own */
    if (id == 3603 || id == 3405 || id == 3612) {
        b[0] = 0;
        b[1] = ARG(1) < 78 ? ARG(1) : 78;
        reply(rp, id, 2 + b[1], b);
        return 0;
    }
    b[0] = id == 3407 || id == 3408 || (id >= 3604 && id < 3618) ? 0 : id >= 3800 ? KERN_INVALID_ADDRESS : KERN_FAILURE;
    reply(rp, id, 1, b);
    return 0;
}

/* ---------------- the program ---------------- */
int sig_has_handler(int s);
int g_dbg; /* gdb's pid, in a program it started */
static mach_port_t g_dbgsvc;
static u32 g_dbgmain;

static mach_port_t dbg_lookup(void) {
    char nm[64];
    int k;
    mach_port_t p = 0;
    if (g_dbgsvc) return g_dbgsvc;
    dbg_name(nm, sizeof nm, g_dbg);
    for (k = 0; k < 50 && bootstrap_look_up(bootstrap_port, nm, &p); k++) {
        p = 0;
        if (kill(g_dbg, 0)) break;
        usleep(20000);
    }
    return g_dbgsvc = p;
}

/* an exception of the calling thread (tid: or of that one): -1 gdb does not take it; the signal to go on with in *sig
 */
static int dbg_exc(u32 tid, int exc, u64 code0, u64 code1, int *sig) {
    dbg_exc_t m;
    dbg_excr_t r;
    kern_return_t kr;
    if (!g_dbg || !dbg_lookup()) return -1;
    memset(&m, 0, sizeof m);
    m.h.msgh_remote_port = g_dbgsvc;
    m.h.msgh_id = DBG_EXC;
    m.pid = getpid();
    m.tid = tid;
    m.exc = exc;
    m.code0 = code0;
    m.code1 = code1;
    kr = dbg_rpc(&m.h, sizeof m, &r.h, sizeof r, 0);
    /* (as the kernel ends a traced program with its debugger) */
    if (kr) {
        DL("gdb is gone (%#x)", kr);
        if (g_dbg) kill(getpid(), SIGKILL);
        return -1;
    }
    if (sig) *sig = r.sig;
    return r.rc;
}

int dbg_raise(cpu_t *c, int exc, u64 code0, u64 code1, int *sig) {
    int r;
    if (!g_dbg) return -1;
    c->exc_wait = 1;
    c->insc++;
    r = dbg_exc(c->thread_port == g_dbgmain ? 0 : c->thread_port, exc, code0, code1, sig);
    c->insc--;
    c->exc_wait = 0;
    return r;
}

#define EXC_SOFT_SIG 0x10003 /* EXC_SOFT_SIGNAL */

/* a signal of the calling thread's own (kill to itself, abort): the one to deliver, 0 none */
int dbg_signal(cpu_t *c, int s) {
    int g = s;
    return dbg_raise(c, 5 /* EXC_SOFTWARE */, EXC_SOFT_SIG, (u64)s, &g) ? s : g;
}

/* after an instruction with the trace bit (MSR SE) on */
void dbg_stepped(cpu_t *c) {
    dbg_raise(c, 6 /* EXC_BREAKPOINT */, 5 /* EXC_PPC_TRACE */, canon(c->pc), 0);
}

static void dbg_susp_all(void) {
    static cpu_t *cs[1024];
    static u32 ps[1024];
    static u8 first[1024];
    int n = mach_cpu_list(cs, ps, 1024), k, w;
    for (k = 0; k < n; k++) first[k] = sig_susp_begin(cs[k]) == 1;
    /* (10 ms for a thread in a short system call to come out: held there, it could hold a lock the agent needs) */
    for (w = 0; w < 200; w++) {
        for (k = 0; k < n; k++)
            if (first[k] && !cs[k]->parked && !cs[k]->exc_wait) break;
        if (k == n) break;
        usleep(50);
    }
    for (k = 0; k < n; k++)
        if (first[k]) susp_wait(cs[k], ps[k]);
}

static void dbg_resume_all(void) {
    static cpu_t *cs[1024];
    static u32 ps[1024];
    int n = mach_cpu_list(cs, ps, 1024), k;
    for (k = 0; k < n; k++)
        if (cs[k]->susp_req > 0 && sig_susp_end(cs[k]) && cs[k]->hsusp) {
            cs[k]->hsusp = 0;
            thread_resume(ps[k]);
        }
}

/* In the program: answers gdb's requests about threads and memory. */
static void *dbg_agent(void *arg) {
    static cpu_t self;
    mach_port_t p = (mach_port_t)(uintptr_t)arg;
    static u32 buf;
    u32 b[1] = {0};
    if (!buf) buf = (u32)mem_alloc(0, 0x4000, MEM_LOW);
    for (;;) {
        union {
            mach_msg_header_t h;
            dbg_mig_t m;
            dbg_op_t o;
            u8 b[1536];
        } u;

        if (mach_msg(&u.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof u, p, 1000, 0)) {
            /* (the debugger ended: its program with it, as on Darwin) */
            if (g_dbg && kill(g_dbg, 0) && errno == ESRCH) kill(getpid(), SIGKILL);
            continue;
        }
        if (u.h.msgh_id == DBG_OP) {
            dbg_opr_t r;
            int k, n;
            static cpu_t *cs[DBG_MAXTH];
            static u32 ps[DBG_MAXTH];
            memset(&r, 0, sizeof r);
            if (u.o.op == OP_LIST) {
                n = mach_cpu_list(cs, ps, DBG_MAXTH);
                for (k = 0; k < n; k++) r.tid[k] = ps[k] == g_dbgmain ? 0 : ps[k];
                r.n = (u32)n;
            } else if (u.o.op == OP_INVAL)
                mem_code_changed(ga_of(u.o.a), u.o.len);
            else if (u.o.op == OP_DETACH) {
                g_dbg = 0;
                if (g_dbgsusp) {
                    g_dbgsusp = 0;
                    dbg_resume_all();
                }
            }
            dbg_answer(&u.h, &r.h, sizeof r);
        } else if (u.h.msgh_id == DBG_MIG && u.m.size >= 24 && u.m.size <= 1024) {
            u32 id, tid = u.m.tid, rp = u.h.msgh_remote_port;
            int r;
            memset(GPTR(buf), 0, 1100);
            memcpy(GPTR(buf), u.m.m, u.m.size);
            id = ld32(buf + 20);
            st32(buf + 8, tid == ~0u ? g_task : tid ? tid : g_dbgmain);
            st32(buf + 12, rp);
            t_rdisp = MACH_MSG_TYPE_MOVE_SEND_ONCE;
            if (tid == ~0u && id == 3407) {
                if (!g_dbgsusp++) dbg_susp_all();
                reply(rp, id, 1, b);
            } else if (tid == ~0u && id == 3408) {
                if (g_dbgsusp > 0 && !--g_dbgsusp) dbg_resume_all();
                reply(rp, id, 1, b);
            }
            /* (writes open the pages themselves) */
            else if (tid == ~0u && (id == 3803 || id == 4802))
                reply(rp, id, 1, b);
            else {
                r = tid == ~0u ? task_msg(&self, buf, id) : thread_msg(&self, buf, id);
                if (r) {
                    DL("request %u is not answered here", id);
                    b[0] = (u32)MIG_BAD_ID;
                    reply(rp, id, 1, b);
                    b[0] = 0;
                }
            }
        } else
            mach_msg_destroy(&u.h);
    }
    return 0;
}

/* The program's signals from outside (Control-C, kill): blocked in every thread, taken here and shown to gdb as the
   main thread's, then delivered or dropped as it says. */
static sigset_t dbg_sigset(void) {
    static const int l[] = {SIGHUP, SIGINT, SIGQUIT, SIGABRT, SIGPIPE, SIGALRM, SIGTERM, SIGUSR1, SIGUSR2, SIGXCPU,
        SIGXFSZ, SIGVTALRM, SIGPROF};
    sigset_t s;
    u32 k;
    sigemptyset(&s);
    for (k = 0; k < sizeof l / sizeof *l; k++) sigaddset(&s, l[k]);
    return s;
}

/* In the program: signals from outside come here first, and gdb decides whether the program gets them. */
static void *dbg_sigthread(void *arg) {
    sigset_t s = dbg_sigset();
    int n, g;
    (void)arg;
    for (;;) {
        if (sigwait(&s, &n)) {
            usleep(1000);
            continue;
        }
        g = n;
        if (g_dbg) {
            DL("signal %d", n);
            if (dbg_exc(0, 5, EXC_SOFT_SIG, (u64)n, &g)) g = n;
        }
        if (g <= 0 || g >= 32) continue;
        /* (SIGURG: ends the main thread's wait) */
        if (sig_has_handler(g)) {
            pthread_t t = pthread_from_mach_thread_np(g_dbgmain);
            void sig_raise(int);
            extern volatile u32 g_dbgok;
            __sync_fetch_and_or(&g_dbgok, 1u << (g - 1));
            sig_raise(g);
            if (t) pthread_kill(t, SIGURG);
        } else {
            sigset_t o;
            sigemptyset(&o);
            sigaddset(&o, g);
            signal(g, SIG_DFL);
            pthread_sigmask(SIG_UNBLOCK, &o, 0);
            raise(g);
            pthread_sigmask(SIG_BLOCK, &o, 0);
        }
    }
    return 0;
}

static void dbg_urg(int s) {
    (void)s;
}

/* main.c, before any thread is made: a program gdb started? */
void dbg_early(void) {
    const char *e = getenv("PPCX_TRACED");
    sigset_t s;
    if (!e) return;
    g_dbg = atoi(e);
    unsetenv("PPCX_TRACED");
    if (g_dbg <= 0 || kill(g_dbg, 0)) {
        g_dbg = 0;
        return;
    }
    s = dbg_sigset();
    pthread_sigmask(SIG_BLOCK, &s, 0);
}

/* before its first instruction: the stop the kernel makes at an exec */
void dbg_start(cpu_t *c) {
    mach_port_t a;
    dbg_hello_t m;
    dbg_excr_t r;
    pthread_t t;
    struct sigaction sa;
    if (!g_dbg) return;
    mach_setup();
    if (!dbg_lookup() || !(a = mach_new_port())) {
        fprintf(stderr, "ppcx: the debugger (pid %d) can't be reached\n", g_dbg);
        g_dbg = 0;
        return;
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = dbg_urg;
    sigaction(SIGURG, &sa, 0);
    g_dbgmain = c->thread_port;
    pthread_create(&t, 0, dbg_agent, (void *)(uintptr_t)a);
    pthread_create(&t, 0, dbg_sigthread, 0);
    memset(&m, 0, sizeof m);
    m.h.msgh_remote_port = g_dbgsvc;
    m.h.msgh_id = DBG_HELLO;
    m.b.msgh_descriptor_count = 2;
    m.task.name = mach_task_self();
    m.task.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.task.type = MACH_MSG_PORT_DESCRIPTOR;
    m.agent.name = a;
    m.agent.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.agent.type = MACH_MSG_PORT_DESCRIPTOR;
    m.pid = getpid();
    {
        mach_port_t p = 0;

        struct {
            mach_msg_header_t h;
            u8 b[256];
        } x;

        kern_return_t kr;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
        m.h.msgh_local_port = p;
        m.h.msgh_size = sizeof m;
        kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_TIMEOUT, sizeof m, sizeof x, p, 5000, 0);
        (void)x;
        (void)r;
        mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
        if (kr && kr != MACH_RCV_TOO_LARGE) DL("hello: %#x", kr);
    }
    dbg_signal(c, SIGTRAP);
}

/* a traced program's next exec: the mark passed on in the environment; through a native program (gdb's shell) the
   stop is made here, before it */
const char *dbg_exec_env(cpu_t *c, int native) {
    static char e[32];
    sigset_t s = dbg_sigset();
    if (!g_dbg) return 0;
    if (native && c) dbg_signal(c, SIGTRAP);
    pthread_sigmask(SIG_UNBLOCK, &s, 0);
    snprintf(e, sizeof e, "PPCX_TRACED=%d", g_dbg);
    return e;
}

/* gdb stops its program (SIGSTOP) before it kills it, and waits for that signal's exception. A real stop would hold the
   agent too, so only the exception is made */
int dbg_stop_of(int pid, int s) {
    dbg_exc_t *m;
    pthread_t t;
    if (!inf_of_pid(pid)) return 0;
    if (s == SIGSTOP && (m = calloc(1, sizeof *m))) {
        m->pid = pid;
        m->exc = 5;
        m->code0 = 0x10003;
        m->code1 = SIGSTOP;
        if (pthread_create(&t, 0, dbg_exc_thread, m))
            free(m);
        else
            pthread_detach(t);
    }
    return 1;
}

/* ptrace(request, pid, addr, data): 0 or an errno */
int dbg_ptrace(cpu_t *c, int req, int pid, u32 data) {
    inf_t *f;
    dbg_opr_t r;
    (void)c;
    DL("ptrace %d of %d (%u)", req, pid, data);
    /* PT_TRACE_ME */
    if (req == 0) {
        extern int g_in_child;
        if (g_in_child && !getenv("PPCX_NO_DEBUG")) {
            g_dbg = getppid();
            g_dbgsvc = 0;
            g_dbgmain = c->thread_port;
        }
        return 0;
    }
    if (!(f = inf_of_pid(pid))) return req == 8 || req == 10 || req == 14 ? EPERM : 0;
    switch (req) {
    /* PT_CONTINUE, PT_THUPDATE: the signal it goes on with */
    case 7:
    case 13: f->sig = (int)data; return 0;
    case 8:
        return kill(pid, SIGKILL) ? errno : 0; /* PT_KILL */
    /* PT_DETACH */
    case 11: dbg_op(f, OP_DETACH, 0, 0, &r); return 0;
    }
    return 0;
}

static void dbg_fork_child(void) { /* (a traced program's children are not traced) */
    sigset_t s = dbg_sigset();
    pthread_mutex_init(&g_infmu, 0);
    g_ninferiors = 0;
    if (g_dbg) {
        g_dbg = 0;
        g_dbgsvc = 0;
        pthread_sigmask(SIG_UNBLOCK, &s, 0);
    }
}
