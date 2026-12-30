/* cvl.c - CVDisplayLink for the guest.

   The 10.6 PowerPC CoreVideo builds a display link from the display's IOFramebuffer, which does
   not exist here (kCVReturnInvalidDisplay), so nothing driven by a display link ever ran: Core
   Animation's OpenGL views (QuartzCore's view_display_link: Pages' Template Chooser, Keynote's
   theme chooser and transition previews) stayed black.

   A link is a guest CFMutableData (CFRetain/CFRelease/CFGetTypeID work on it) whose state lives
   here. Start makes a guest thread with the guest's own pthread_create, running this stub:
       +0   mflr r0; stw r0,8(r1); stwu r1,-80(r1); stw r31,76(r1); stw r30,72(r1); mr r31,r3
       +24  (H_CVWAIT)      wait for the next frame: r3..r9 = the callback's arguments, r12 = it,
                            LR = +32; the link stopped: LR = +44
       +28  blr
       +32  mtctr r12; bctrl     the output callback, as plain guest code on this thread
       +40  b +24
       +44  the epilogue: return 0 (the thread ends)
   CVTimeStamps are written big-endian at the display's refresh rate. PPCX_NO_CVLINK=1 leaves the
   guest CoreVideo alone; PPCX_CVTRACE=1 logs. */
#include "ppcx.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <mach/mach_time.h>
#include <CoreGraphics/CoreGraphics.h>

#define H_CVWAIT 0x2ffcu
#define NCVL 32

typedef struct {
    /* mem: guest block for the two time stamps and flagsOut */
    ga_t obj, cb, ctx, display;
    u32 mem;
    volatile int running, thread; /* thread: 0 none, 1 starting, 2 running */
    u64 vt, next, per_abs, nframes;
    u32 scale, period;
} cvl_t;

static cvl_t g_links[NCVL];
static pthread_mutex_t g_cvl_lock = PTHREAD_MUTEX_INITIALIZER;
static u32 g_stub;

static int cvl_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_CVTRACE") ? 1 : 0;
    return t;
}

int cvl_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("PPCX_NO_CVLINK") ? 0 : 1;
    return on;
}

static cvl_t *link_find(ga_t obj) {
    int i;
    if (!obj) return 0;
    for (i = 0; i < NCVL; i++)
        if (g_links[i].obj == obj) return &g_links[i];
    return 0;
}

static double display_refresh_hz(u32 display) {
    double hz = 0;
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(display ? display : CGMainDisplayID());
    if (m) {
        hz = CGDisplayModeGetRefreshRate(m);
        CGDisplayModeRelease(m);
    }
    return hz < 20 || hz > 250 ? 60 : hz; /* built-in panels and VMs report 0 */
}

static void put64(ga_t a, u64 v) {
    st32(a, (u32)(v >> 32));
    st32(a + 4, (u32)v);
}

/* 10.6 CVTimeStamp (80 bytes): version, videoTimeScale, videoTime, hostTime, rateScalar, videoRefreshPeriod, SMPTE
 * (24), flags, reserved */
static void put_timestamp(ga_t ts, u64 vt, u64 host, u32 scale, u32 period) {
    double one = 1.0;
    u64 rb;
    u32 k;
    for (k = 0; k < 80; k += 4) st32(ts + k, 0);
    st32(ts + 4, scale);
    put64(ts + 8, vt);
    put64(ts + 16, host);
    memcpy(&rb, &one, 8);
    put64(ts + 24, rb);
    put64(ts + 32, period);
    put64(ts + 64, 0x1 | 0x2 | 0x8 | 0x10); /* video time, host time, refresh period, rate scalar valid */
}

/* H_CVWAIT, the loop of a link's guest thread: waits for the display's next frame and sets up the call of the
   link's output callback; ends the thread when the link has stopped. */
int cvl_hostcall(cpu_t *c, u32 n) {
    cvl_t *l;
    u64 now;
    if (n != H_CVWAIT) return -1;
    /* the frame's GL context let go while this thread waits for the next one (Core Animation's
       view drew on the link thread and kept it: the main thread then waited 500 ms per bind) */
    {
        extern void gm_idle(void);
        gm_idle();
    }
    l = c->gpr[31] < NCVL ? &g_links[c->gpr[31]] : 0;
    if (l && l->thread == 1) { /* the thread's first frame */
        mach_timebase_info_data_t tb;
        double hz = display_refresh_hz(l->display);
        mach_timebase_info(&tb);
        l->scale = (u32)(hz * 1000 + 0.5);
        l->period = 1000;
        l->per_abs = (u64)(1e9 / hz * tb.denom / tb.numer);
        l->next = mach_absolute_time() + l->per_abs;
        l->nframes = 0;
        l->thread = 2;
        if (cvl_trace_on()) {
            uint64_t tid = 0;
            pthread_threadid_np(NULL, &tid);
            fprintf(stderr, "[cv] link %08llx thread running at %.2f Hz, callback %08llx tid=%#llx\n", (u64)l->obj, hz,
                (u64)l->cb, (unsigned long long)tid);
        }
    }
    for (;;) {
        if (!l || !l->running) {
            pthread_mutex_lock(&g_cvl_lock); /* (started again meanwhile: this thread goes on, link_start) */
            if (l && l->running) {
                pthread_mutex_unlock(&g_cvl_lock);
                continue;
            }
            if (l) {
                if (cvl_trace_on())
                    fprintf(stderr, "[cv] link %08llx thread done after %llu frames\n", (u64)l->obj,
                        (unsigned long long)l->nframes);
                l->thread = 0;
            }
            pthread_mutex_unlock(&g_cvl_lock);
            c->lr = g_stub + 44;
            return 0;
        }
        now = mach_absolute_time();
        if (now < l->next) { /* (in slices: a Stop is seen soon) */
            u64 until = l->next;
            mach_timebase_info_data_t tb;
            mach_timebase_info(&tb);
            u64 slice = (u64)(20e6 * tb.denom / tb.numer);
            mach_wait_until(until - now > slice ? now + slice : until);
            if (mach_absolute_time() < l->next) continue;
        }
        now = mach_absolute_time();
        if (now > l->next + 4 * l->per_abs) l->next = now;
        l->next += l->per_abs;
        l->vt += l->period;
        if (l->cb) break;
    }
    put_timestamp(l->mem, l->vt, now, l->scale, l->period);
    put_timestamp(l->mem + 80, l->vt + l->period, l->next, l->scale, l->period);
    put64(l->mem + 160, 0);
    c->gpr[3] = l->obj;
    c->gpr[4] = l->mem;
    c->gpr[5] = l->mem + 80;
    /* CVOptionFlags flagsIn (64 bits: two registers in a 32-bit program) */
    c->gpr[6] = 0;
    if (WSZ == 8) {
        c->gpr[7] = l->mem + 160;
        c->gpr[8] = g2r(l->ctx);
    } else {
        c->gpr[7] = 0;
        c->gpr[8] = l->mem + 160;
        c->gpr[9] = l->ctx;
    }
    c->gpr[12] = canon(l->cb);
    c->lr = g_stub + 32;
    l->nframes++;
    return 0;
}

static ga_t guest_call_sym(cpu_t *c, const char *lib, const char *sym, int n, ga_t *a) {
    u32 f = guest_sym(lib, sym);
    return f ? guest_call(c, f, n, a) : 0;
}

/* A new link for a display: the guest's object, its memory for time stamps and its slot in g_links. A CVReturn. */
static int link_create(cpu_t *c, ga_t outp, ga_t display) {
    ga_t a[2] = {0, 64}, obj;
    u32 mem;
    int i;
    if (!(obj = guest_call_sym(c, "CoreFoundation", "_CFDataCreateMutable", 2, a))) return -6660;
    if (!(mem = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return -6660;
    pthread_mutex_lock(&g_cvl_lock);
    /* (a released link's thread may still be ending) */
    for (i = 0; i < NCVL && (g_links[i].obj || g_links[i].thread); i++);
    /* a slot whose thread has finished */
    if (i == NCVL)
        for (i = 0; i < NCVL && (g_links[i].running || g_links[i].thread); i++);
    if (i < NCVL) {
        if (g_links[i].mem) mem_free(g_links[i].mem, 0x1000);
        memset(&g_links[i], 0, sizeof g_links[i]);
        g_links[i].obj = obj;
        g_links[i].display = display;
        g_links[i].mem = mem;
    }
    pthread_mutex_unlock(&g_cvl_lock);
    if (i == NCVL) {
        mem_free(mem, 0x1000);
        return -6660;
    }
    if (outp) stp(outp, obj);
    if (cvl_trace_on()) fprintf(stderr, "[cv] create (display %llu) -> link %08llx\n", (u64)display, (u64)obj);
    return 0;
}

/* CVDisplayLinkStart: a guest thread that calls the output callback (cvl_hostcall). */
static int link_start(cpu_t *c, cvl_t *l) {
    u32 pc;
    ga_t a[4];
    u32 e;
    pthread_mutex_lock(&g_cvl_lock);
    /* stopped a moment ago: its thread, which may be this one (the callback), goes on */
    e = l->running || l->thread;
    if (e) l->running = 1;
    pthread_mutex_unlock(&g_cvl_lock);
    if (e) return 0;
    if (!g_stub) {
        static const u32 code64[] = {0x7c0802a6, 0xf8010010, 0xf821ff91, 0xfbe10068, 0xfbc10060, 0x7c7f1b78,
            0x04000000 | H_CVWAIT, 0x4e800020, 0x7d8903a6, 0x4e800421, 0x4bfffff0, 0xebc10060, 0xebe10068, 0x38210070,
            0xe8010010, 0x7c0803a6, 0x38600000, 0x4e800020};
        static const u32 code[] = {0x7c0802a6, 0x90010008, 0x9421ffb0, 0x93e1004c, 0x93c10048, 0x7c7f1b78,
            0x04000000 | H_CVWAIT, 0x4e800020, 0x7d8903a6, 0x4e800421, 0x4bfffff0, 0x83c10048, 0x83e1004c, 0x38210050,
            0x80010008, 0x7c0803a6, 0x38600000, 0x4e800020};
        u32 s = (u32)mem_alloc(0, 0x1000, MEM_LOW), k;
        if (!s) return -6660;
        for (k = 0; k < sizeof code / 4; k++) st32(s + 4 * k, WSZ == 8 ? code64[k] : code[k]);
        g_stub = s;
    }
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) && !(pc = guest_sym("libSystem", "_pthread_create")))
        return -6660;
    l->running = 1;
    l->thread = 1;
    a[0] = l->mem + 0x800;
    a[1] = 0;
    a[2] = g_stub;
    a[3] = (u32)(l - g_links);
    if ((e = guest_call(c, pc, 4, a))) {
        l->running = 0;
        l->thread = 0;
        return -6660;
    }
    if (cvl_trace_on()) fprintf(stderr, "[cv] link %08llx started\n", (u64)l->obj);
    return 0;
}

/* ---- the hooks (guest.c's table): each answers here and skips the guest's own function ---- */
#define R(n) (c->gpr[n])

/* (display, link *) */
void cvl_fix_create_display(cpu_t *c) {
    hook_skip((u32)link_create(c, ga_of(R(4)), ga_of(R(3))));
}

/* (link *) */
void cvl_fix_create_active(cpu_t *c) {
    hook_skip((u32)link_create(c, ga_of(R(3)), 0));
}

/* (displays, count, link *) */
void cvl_fix_create_displays(cpu_t *c) {
    hook_skip((u32)link_create(c, ga_of(R(5)), R(3) && R(4) ? ld32(R(3)) : 0));
}

/* (mask, link *) */
void cvl_fix_create_glmask(cpu_t *c) {
    hook_skip((u32)link_create(c, ga_of(R(4)), 0));
}

void cvl_fix_retain(cpu_t *c) {
    ga_t a[1] = {ga_of(R(3))};
    if (R(3)) guest_call_sym(c, "CoreFoundation", "_CFRetain", 1, a);
    hook_skip(R(3));
}

void cvl_fix_release(cpu_t *c) {
    ga_t a[1] = {ga_of(R(3))};
    cvl_t *l = link_find(ga_of(R(3)));
    if (!R(3)) {
        hook_skip(0);
        return;
    }
    if (l && (int)guest_call_sym(c, "CoreFoundation", "_CFGetRetainCount", 1, a) <= 1) {
        l->running = 0;
        if (cvl_trace_on()) fprintf(stderr, "[cv] link %08llx released\n", (u64)l->obj);
        l->obj = 0; /* (its thread winds down by itself) */
    }
    a[0] = ga_of(R(3));
    guest_call_sym(c, "CoreFoundation", "_CFRelease", 1, a);
    hook_skip(0);
}

static cvl_t *link_or_fail(cpu_t *c, ga_t obj) {
    cvl_t *l = link_find(obj);
    /* kCVReturnInvalidArgument */
    if (!l) {
        if (cvl_trace_on()) fprintf(stderr, "[cv] a link we don't know (%08llx)\n", (u64)obj);
        hook_skip((u32)-6661);
    }
    return l;
}

void cvl_fix_setcallback(cpu_t *c) { /* (link, cb, ctx) */
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (!l) return;
    l->cb = ga_of(R(4));
    l->ctx = ga_of(R(5));
    if (cvl_trace_on())
        fprintf(stderr, "[cv] link %08llx callback %08llx ctx %08llx\n", (u64)l->obj, (u64)l->cb, (u64)l->ctx);
    hook_skip(0);
}

void cvl_fix_start(cpu_t *c) {
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (l) hook_skip((u32)link_start(c, l));
}

/* (no wait: Stop may come from the callback, on the link's thread) */
void cvl_fix_stop(cpu_t *c) {
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (!l) return;
    l->running = 0;
    if (cvl_trace_on()) fprintf(stderr, "[cv] link %08llx stopped\n", (u64)l->obj);
    hook_skip(0);
}

void cvl_fix_isrunning(cpu_t *c) {
    cvl_t *l = link_find(ga_of(R(3)));
    hook_skip(l && l->running ? 1 : 0);
}

/* SetPaused, SetCurrentCGDisplayFromOpenGLContext */
void cvl_fix_ok(cpu_t *c) {
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (l) hook_skip(0);
}

void cvl_fix_setdisplay(cpu_t *c) {
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (l) {
        l->display = ga_of(R(4));
        hook_skip(0);
    }
}

void cvl_fix_getdisplay(cpu_t *c) {
    cvl_t *l = link_find(ga_of(R(3)));
    hook_skip(l && l->display ? l->display : CGMainDisplayID());
}

/* (64-bit: 16 bytes in r3:r4) */
static int cvtime64(cpu_t *c, u64 v, u32 scale) {
    if (WSZ == 4) return 0;
    c->gpr[4] = (reg_t)((u64)scale << 32);
    hook_skip64(v);
    return 1;
}

void cvl_fix_period(cpu_t *c) { /* CVTime (16 bytes) through the hidden pointer r3; link in r4 */
    cvl_t *l = link_find(ga_of(R(WSZ == 8 ? 3 : 4)));
    ga_t o = ga_of(R(3));
    if (cvtime64(c, 1000, (u32)(display_refresh_hz(l ? l->display : 0) * 1000 + 0.5))) return;
    if (o) {
        u32 k;
        for (k = 0; k < 16; k += 4) st32(o + k, 0);
        put64(o, 1000);
        st32(o + 8, (u32)(display_refresh_hz(l ? l->display : 0) * 1000 + 0.5));
    }
    hook_skip(o);
}

void cvl_fix_latency(cpu_t *c) {
    ga_t o = ga_of(R(3));
    if (cvtime64(c, 0, 1000)) return;
    if (o) {
        u32 k;
        for (k = 0; k < 16; k += 4) st32(o + k, 0);
        st32(o + 8, 1000);
    }
    hook_skip(o);
}

void cvl_fix_actualperiod(cpu_t *c) {
    cvl_t *l = link_find(ga_of(R(3)));
    double p = 1.0 / display_refresh_hz(l ? l->display : 0);
    memcpy(&c->fpr[1], &p, 8);
    hook_skip(0);
}

void cvl_fix_gettime(cpu_t *c) { /* (link, CVTimeStamp *out) */
    cvl_t *l = link_or_fail(c, ga_of(R(3)));
    if (!l) return;
    if (R(4)) {
        double hz = display_refresh_hz(l->display);
        put_timestamp(ga_of(R(4)), l->vt, mach_absolute_time(), (u32)(hz * 1000 + 0.5), 1000);
    }
    hook_skip(0);
}

void cvl_fix_translate(cpu_t *c) { /* (link, const CVTimeStamp *in, CVTimeStamp *out) */
    if (R(4) && R(5)) {
        u32 k;
        for (k = 0; k < 80; k += 4) st32(R(5) + k, ld32(R(4) + k));
    }
    hook_skip(0);
}
