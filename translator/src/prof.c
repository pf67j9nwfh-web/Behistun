/* prof.c - a sampling profiler of guest code (PPCX_PROF=1).

   A thread samples every guest thread about 1000 times a second: suspended, its host pc is read; in a JIT
   block that is the block's guest pc, elsewhere (the interpreter, host calls, waits) the cpu's own pc, marked
   as outside the JIT. At exit (or SIGTERM / SIGUSR1) the busiest guest functions are printed with the image
   they are in, per thread and overall, and samples in a Mach wait are left out. */
#include "ppcx.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <mach/mach.h>
#include <pthread.h>
#include <dlfcn.h>
#include <time.h>

int mach_cpu_list(cpu_t **cs, u32 *ports, int max);
u32 jit_block_at(u64 hp);
const char *jit_stub_name(u64 hp);
const char *guest_where(u32 a, char *buf, int n);
#define NB (1 << 16)

static struct {
    u32 pc;
    u32 n, njit;
} g_hist[NB];

static unsigned long g_total, g_idle;
static pthread_mutex_t g_prof_lock = PTHREAD_MUTEX_INITIALIZER;

static void count_sample(u32 pc, int jit) {
    u32 i = (pc * 2654435761u) >> 16;
    for (;; i = (i + 1) & (NB - 1)) {
        if (g_hist[i].pc == pc || !g_hist[i].n) {
            g_hist[i].pc = pc;
            g_hist[i].n++;
            if (jit) g_hist[i].njit++;
            return;
        }
    }
}

/* the host side of the samples outside the JIT: which ppcx (or system) function, by dladdr after the thread is
   resumed (it takes dyld's lock, which the stopped thread may hold); JIT stubs (fold, lookups) have no symbol */
#define NHS 512

static struct {
    const char *name;
    u32 n;
} g_host_samples[NHS];

static int g_nhost_samples;
static unsigned long g_hs_other;

static void host_add(u64 pc) {
    Dl_info di;
    const char *nm = "(unknown: JIT code outside a block?)";
    int k;
    if (jit_stub_name(pc))
        nm = jit_stub_name(pc);
    else if (dladdr((void *)(uintptr_t)pc, &di) && di.dli_sname)
        nm = di.dli_sname;
    for (k = 0; k < g_nhost_samples && g_host_samples[k].name != nm; k++);
    if (k == g_nhost_samples) {
        if (g_nhost_samples == NHS) {
            g_hs_other++;
            return;
        }
        g_host_samples[g_nhost_samples].name = nm;
        g_host_samples[g_nhost_samples++].n = 0;
    }
    g_host_samples[k].n++;
}

static struct {
    const char *stub;
    u32 gpc, n;
} g_stub_callers[64];

static int g_nstub_callers;
/* a sample in a library function (getenv, memmove, fesetexceptflag...): the first ppcx function up the host stack -
   the lr, then the frame chain (its return addresses copied while the thread was stopped) */
static u64 g_frames[6];
static int g_nframes;

static struct {
    const char *fn, *by;
    u32 n;
} g_host_callers[128];

static int g_nhost_callers;

static void host_caller(u64 pc, u64 lr) {
    Dl_info di, dc;
    const char *by = 0;
    int q, k;
    const char *jit_stub_name(u64 hp);
    if (jit_stub_name(pc) || !dladdr((void *)(uintptr_t)pc, &di) || !di.dli_sname || !di.dli_fname ||
        strstr(di.dli_fname, "ppcx"))
        return;
    for (q = -1; q < g_nframes && !by; q++) {
        u64 a = q < 0 ? lr : g_frames[q];
        if (a && dladdr((void *)(uintptr_t)a, &dc) && dc.dli_sname && dc.dli_fname && strstr(dc.dli_fname, "ppcx"))
            by = dc.dli_sname;
    }
    if (!by) by = "?";
    for (k = 0; k < g_nhost_callers && (g_host_callers[k].fn != di.dli_sname || g_host_callers[k].by != by); k++);
    if (k == g_nhost_callers) {
        if (g_nhost_callers == 128) return;
        g_host_callers[k].fn = di.dli_sname;
        g_host_callers[k].by = by;
        g_host_callers[k].n = 0;
        g_nhost_callers++;
    }
    g_host_callers[k].n++;
}

static void stub_caller(const char *stub, u32 gpc) {
    int k;
    for (k = 0; k < g_nstub_callers && (g_stub_callers[k].stub != stub || g_stub_callers[k].gpc != gpc); k++);
    if (k == g_nstub_callers) {
        if (g_nstub_callers == 64) return;
        g_stub_callers[k].stub = stub;
        g_stub_callers[k].gpc = gpc;
        g_stub_callers[k].n = 0;
        g_nstub_callers++;
    }
    g_stub_callers[k].n++;
}

static int by_count(const void *a, const void *b) {
    const u32 *x = a, *y = b;
    return x[1] < y[1] ? 1 : x[1] > y[1] ? -1 : 0;
}

/* PPCX_PROF: prints where the guest's time went: by function, by library, and how much of it was translated. */
void prof_report(void) {
    static int done;
    char w[128];
    u32(*t)[3];
    int n = 0, i, k;
    if (done || !getenv("PPCX_PROF")) return;
    pthread_mutex_lock(&g_prof_lock);
    t = malloc(sizeof *t * NB);
    for (i = 0; i < NB; i++)
        if (g_hist[i].n) {
            t[n][0] = g_hist[i].pc;
            t[n][1] = g_hist[i].n;
            t[n][2] = g_hist[i].njit;
            n++;
        }
    qsort(t, (size_t)n, sizeof *t, by_count);
    fprintf(stderr, "[prof] %lu samples of running guest threads (%lu more waiting in the kernel)\n", g_total, g_idle);
    { /* by image */

        struct {
            char k[64];
            u32 n;
        } im[256];

        int ni = 0;
        for (i = 0; i < n; i++) {
            char *p;
            guest_where(t[i][0], w, sizeof w);
            if ((p = strchr(w, '+'))) *p = 0;
            for (k = 0; k < ni && strcmp(im[k].k, w); k++);
            if (k == ni && ni < 256) {
                snprintf(im[ni].k, sizeof im[ni].k, "%s", w);
                im[ni].n = 0;
                ni++;
            }
            if (k < 256) im[k].n += t[i][1];
        }
        for (i = 0; i < ni; i++)
            for (k = i + 1; k < ni; k++)
                if (im[k].n > im[i].n) {
                    char tk[64];
                    u32 tn = im[i].n;
                    memcpy(tk, im[i].k, 64);
                    memcpy(im[i].k, im[k].k, 64);
                    im[i].n = im[k].n;
                    memcpy(im[k].k, tk, 64);
                    im[k].n = tn;
                }
        for (i = 0; i < ni && i < 15; i++)
            fprintf(stderr, "[prof] %5.1f%%  %s\n", 100.0 * im[i].n / (g_total ? g_total : 1), im[i].k);
    }
    for (i = 0; i < n && i < (getenv("PPCX_PROF_TOP") ? atoi(getenv("PPCX_PROF_TOP")) : 40); i++)
        fprintf(stderr, "[prof] %5.1f%% %08x %s%s\n", 100.0 * t[i][1] / (g_total ? g_total : 1), t[i][0],
            guest_where(t[i][0], w, sizeof w), t[i][2] * 2 < t[i][1] ? "  (outside the JIT)" : "");
    free(t);
    {
        void jit_icount_report(void);
        jit_icount_report();
    }
    { /* outside the JIT, host side */
        unsigned long tot = g_hs_other;
        int j;
        for (i = 0; i < g_nhost_samples; i++) tot += g_host_samples[i].n;
        for (i = 0; i < g_nhost_samples; i++)
            for (j = i + 1; j < g_nhost_samples; j++)
                if (g_host_samples[j].n > g_host_samples[i].n) {
                    const char *tn = g_host_samples[i].name;
                    u32 tc = g_host_samples[i].n;
                    g_host_samples[i] = g_host_samples[j];
                    g_host_samples[j].name = tn;
                    g_host_samples[j].n = tc;
                }
        if (tot)
            fprintf(stderr, "[prof] outside the JIT, on the host side (%lu samples, %.1f%% of all):\n", tot,
                100.0 * tot / (g_total ? g_total : 1));
        for (i = 0; i < g_nhost_samples && i < 15; i++)
            fprintf(stderr, "[prof]   %5.1f%%  %s\n", 100.0 * g_host_samples[i].n / (g_total ? g_total : 1),
                g_host_samples[i].name);
        for (i = 0; i < g_nstub_callers; i++)
            for (j = i + 1; j < g_nstub_callers; j++)
                if (g_stub_callers[j].n > g_stub_callers[i].n) {
                    const char *a = g_stub_callers[i].stub;
                    u32 b = g_stub_callers[i].gpc, c = g_stub_callers[i].n;
                    g_stub_callers[i] = g_stub_callers[j];
                    g_stub_callers[j].stub = a;
                    g_stub_callers[j].gpc = b;
                    g_stub_callers[j].n = c;
                }
        for (i = 0; i < g_nstub_callers && i < 10; i++)
            fprintf(stderr, "[prof]   %5.1f%%  %s, called from the block at %s\n",
                100.0 * g_stub_callers[i].n / (g_total ? g_total : 1), g_stub_callers[i].stub,
                guest_where(g_stub_callers[i].gpc, w, sizeof w));
        for (i = 0; i < g_nhost_callers; i++)
            for (j = i + 1; j < g_nhost_callers; j++)
                if (g_host_callers[j].n > g_host_callers[i].n) {
                    const char *a = g_host_callers[i].fn, *b = g_host_callers[i].by;
                    u32 c = g_host_callers[i].n;
                    g_host_callers[i] = g_host_callers[j];
                    g_host_callers[j].fn = a;
                    g_host_callers[j].by = b;
                    g_host_callers[j].n = c;
                }
        for (i = 0; i < g_nhost_callers && i < 12; i++)
            fprintf(stderr, "[prof]   %5.1f%%  %s, from %s\n", 100.0 * g_host_callers[i].n / (g_total ? g_total : 1),
                g_host_callers[i].fn, g_host_callers[i].by);
        g_nhost_samples = 0;
        g_hs_other = 0;
        g_nstub_callers = 0;
        g_nhost_callers = 0;
    }
    /* (SIGUSR1: a report per interval) */
    memset(g_hist, 0, sizeof g_hist);
    g_total = g_idle = 0;
    pthread_mutex_unlock(&g_prof_lock);
}

/* SIGUSR1 / SIGTERM only ask: the report is made by the sampling thread. Made in the handler it could deadlock -
   on the sampling thread itself (g_prof_lock held) or on a thread inside malloc - and the app froze (Pages in
   pages3d with E2E_PROF: its first report line, then no more frames) */
static volatile sig_atomic_t g_report_wanted;

static void on_sig(int s) {
    g_report_wanted = s == SIGUSR1 ? 1 : 2;
}

static void at_exit(void) {
    prof_report();
}

/* PPCX_PROF: the sampling thread: notes every millisecond where each guest thread is. */
static void *prof_thread(void *arg) {
    cpu_t *cs[256];
    u32 ports[256];
    int n, k;
    (void)arg;
    int span = getenv("PPCX_PROF_FOR") ? atoi(getenv("PPCX_PROF_FOR")) : 0;
    time_t t0;
    /* PPCX_PROF_FOR=s: a report after s seconds of sampling (an app killed at the end of a test) */
    int only = getenv("PPCX_PROF_THREAD") ? atoi(getenv("PPCX_PROF_THREAD")) : -1;
    /* (a later phase only: seconds) */
    if (getenv("PPCX_PROF_DELAY")) sleep((unsigned)atoi(getenv("PPCX_PROF_DELAY")));
    t0 = time(0);
    for (;;) {
        usleep(1000);
        if (span > 0 && time(0) - t0 >= span) {
            span = 0;
            prof_report();
        }
        if (g_report_wanted) {
            int r = g_report_wanted;
            g_report_wanted = 0;
            prof_report();
            if (r == 2) _exit(143);
        }
        n = mach_cpu_list(cs, ports, 256);
        /* PPCX_PROF_THREAD=i: that guest thread only (0: the main thread) */
        if (only >= 0 && n > only + 1) n = only + 1;
        for (k = only >= 0 ? only : 0; k < n; k++) {
            arm_thread_state64_t st;
            mach_msg_type_number_t cnt = ARM_THREAD_STATE64_COUNT;
            u32 g;
            u64 hpc = 0, hlr = 0, hfp = 0;
            /* (the lock taken before the thread is stopped: a report holds it - at exit on a guest thread - and
               stopping that thread while it held the lock, then waiting for the lock, hung both: Photoshop's quit
               with PPCX_PROF printed the report's first line and nothing more) */
            pthread_mutex_lock(&g_prof_lock);
            if (thread_suspend(ports[k])) {
                pthread_mutex_unlock(&g_prof_lock);
                continue;
            }
            if (thread_get_state(ports[k], ARM_THREAD_STATE64, (thread_state_t)&st, &cnt) == KERN_SUCCESS) {
                u64 pc = arm_thread_state64_get_pc(st);
                if ((g = jit_block_at(pc))) {
                    count_sample(g, 1);
                    g_total++;
                } else {
                    /* outside block code: a kernel wait (the pc on a svc) is idle, else the cpu's pc */
                    /* (not across a page: the one before may be unmapped) */
                    u32 w = (pc & 0xfff) >= 4 ? *(const u32 *)(uintptr_t)(pc - 4) : 0;
                    if (w == 0xD4001001u)
                        g_idle++;
                    else {
                        /* in a JIT stub called from a block (bl: its lr in the block): that block, as the stub's caller
                         */
                        u64 lr = arm_thread_state64_get_lr(st);
                        u32 gc = jit_stub_name(pc) ? jit_block_at(lr) : 0;
                        count_sample(gc > 1 ? gc : cs[k]->pc, 0);
                        g_total++;
                        hpc = pc;
                        hlr = lr;
                        hfp = arm_thread_state64_get_fp(st);
                        /* (the frame chain read now, while the thread is stopped: up to 6 return addresses) */
                        if (hfp) {
                            int q;
                            u64 f = hfp;
                            for (q = 0; q < 6 && f && !(f & 7); q++) {
                                g_frames[q] = ((u64 *)(uintptr_t)f)[1];
                                f = ((u64 *)(uintptr_t)f)[0];
                            }
                            g_nframes = q;
                        } else
                            g_nframes = 0;
                        if (gc > 1) stub_caller(jit_stub_name(pc), gc);
                    }
                }
            }
            thread_resume(ports[k]);
            pthread_mutex_unlock(&g_prof_lock);
            if (hpc) {
                pthread_mutex_lock(&g_prof_lock);
                host_add(hpc);
                host_caller(hpc, hlr);
                pthread_mutex_unlock(&g_prof_lock);
            }
        }
    }
    return 0;
}

/* SIGUSR2: every guest thread's pc and guest frames (where a hung app waits) */
static void on_usr2(int s) {
    cpu_t *cs[256];
    u32 ports[256];
    int n = mach_cpu_list(cs, ports, 256), k, f;
    char w[128];
    FILE *o;
    char path[64];
    (void)s;
    /* (also when stderr goes nowhere, as for an app Launch Services started: /tmp/ppcx-threads-<pid>.txt) */
    snprintf(path, sizeof path, "/tmp/ppcx-threads-%d.txt", (int)getpid());
    if (!(o = fopen(path, "w"))) o = stderr;
    { /* PPCX_PEEK=image:offset,...: the words there too */
        const char *pk = getenv("PPCX_PEEK");
        u32 guest_image_text(const char *key);
        while (pk && *pk) {
            char im[64];
            const char *col = strchr(pk, ':'), *com = strchr(pk, ',');
            u32 off, b;
            if (!col) break;
            snprintf(im, sizeof im, "%.*s", (int)(col - pk), pk);
            off = (u32)strtoul(col + 1, 0, 16);
            b = guest_image_text(im);
            if (b && mem_mapped(b + off, 8))
                fprintf(o, "[peek] %s+%#x (%08x): %08x %08x -> %s\n", im, off, b + off, ld32(b + off),
                    ld32(b + off + 4), guest_where(ld32(b + off), w, sizeof w));
            pk = com ? com + 1 : 0;
        }
    }
    { /* /tmp/ppcx-peek-<pid>.txt: guest addresses (hex, one a line) - 64 bytes at each (a hung process) */
        char pp[64];
        FILE *pf;
        u32 a, k2;
        snprintf(pp, sizeof pp, "/tmp/ppcx-peek-%d.txt", (int)getpid());
        if ((pf = fopen(pp, "r"))) {
            while (fscanf(pf, "%x", &a) == 1) {
                fprintf(o, "[mem] %08x:", a);
                for (k2 = 0; k2 < 64; k2 += 4) fprintf(o, " %08x", mem_mapped(a + k2, 4) ? ld32(a + k2) : 0xdeadbeefu);
                {
                    char w1[96], w2[96];
                    fprintf(o, "\n[mem]   %08x is %s; its first word %s\n", a, guest_where(a, w1, sizeof w1),
                        mem_mapped(a, 4) ? guest_where(ld32(a), w2, sizeof w2) : "-");
                }
                /* (PPCX_HEAPRING: its malloc/free history) */
                {
                    void heapring_dump(FILE * o, u32 a);
                    heapring_dump(o, a);
                }
            }
            fclose(pf);
        }
    }
    {
        void clip_ring_dump(FILE * o);
        clip_ring_dump(o);
    }
    {
        void gl_ctx_dump(FILE * o);
        gl_ctx_dump(o);
    }
    {
        void cgs_win_dump(FILE * o);
        cgs_win_dump(o);
    }
    for (k = 0; k < n; k++) {
        cpu_t *c = cs[k];
        ga_t sp = ga_of(c->gpr[1]);
        fprintf(o, "[threads] %d (port %#x): pc %s", k, ports[k], guest_where(c->pc, w, sizeof w));
        fprintf(o, " lr %s", guest_where(c->lr, w, sizeof w));
        fprintf(o, " ctr %s r3 %08llx\n", guest_where(c->ctr, w, sizeof w), (u64)c->gpr[3]);
        /* (the stack's words: saved registers of its frames; =n: n bytes, at least 2048) */
        if (getenv("PPCX_PROF_STACK")) {
            u32 a;
            fprintf(o, "[stack] %d sp %08llx r3-r10", k, (u64)sp);
            for (a = 3; a <= 10; a++) fprintf(o, " %08llx", (u64)c->gpr[a]);
            for (a = 0; a < (u32)(atoi(getenv("PPCX_PROF_STACK")) > 2048 ? atoi(getenv("PPCX_PROF_STACK")) : 2048) &&
                        mem_mapped(sp + a, 4);
                a += 4) {
                if (!(a % 32)) fprintf(o, "\n[stack] %08llx:", (u64)(sp + a));
                fprintf(o, " %08x", ld32(sp + a));
            }
            fprintf(o, "\n");
        }
        for (f = 0; f < 64 && sp && sp < 0xfffff000u && mem_mapped(sp, 12); f++) {
            ga_t nsp = ldp(sp);
            u32 lr = nsp && mem_mapped(nsp + 2 * WSZ, WSZ) ? ldp(nsp + 2 * WSZ) : 0;
            if (!lr) break;
            fprintf(o, "[threads]     %s\n", guest_where(lr, w, sizeof w));
            sp = nsp;
        }
    }
    if (o != stderr) {
        fclose(o);
        fprintf(stderr, "[threads] written to %s\n", path);
    }
}

void prof_start(void) {
    pthread_t t;
    signal(SIGUSR2, on_usr2);
    if (!getenv("PPCX_PROF")) return;
    atexit(at_exit);
    signal(SIGTERM, on_sig);
    signal(SIGUSR1, on_sig);
    pthread_create(&t, 0, prof_thread, 0);
}
