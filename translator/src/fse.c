/* fse.c - FSEvents for the guest.

   The guest's CarbonCore talks the 10.6 fseventsd protocol, which today's fseventsd refuses
   (f2d_register_rpc: MIG_TYPE_ERROR): a stream never delivered an event, and fontd, whose stream
   creation then failed, crashed. The FSEventStream calls are answered with native streams. A guest
   stream ref is a 16-byte block of guest memory (a slot of ours); the native stream runs on a
   dispatch queue and queues its events; a guest thread of ours signals the guest run-loop source on
   each run loop the stream was scheduled on (or dispatch_async_f's to its queue), and the source's
   perform routine delivers the events to the guest callback on the thread that runs the loop:
       pump thread:  +0 bcl 20,31,.+4 ; +4 (H_FSEWAIT: waits, signals, wakes) ; +8 b +4
       perform:      +16 (H_FSEPERF: r3 = the stream: the callback is called from here) ; +20 blr
   PPCX_NO_FSEVENTS=1 leaves FSEvents to the guest; PPCX_FSELOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dispatch/dispatch.h>
#include <CoreServices/CoreServices.h>

#define H_FSEWAIT 0x2ff8u
#define H_FSEPERF 0x2ff7u
#define NFSE 256
#define NRL 8
#define EVENTS_AT_ONCE 100

static int fselog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_FSELOG") ? 1 : 0;
    return v;
}

int fse_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_FSEVENTS") ? 0 : 1;
    return v;
}

typedef struct ev {
    struct ev *next;
    char *path;
    UInt32 flags;
    UInt64 id;
} ev_t;

typedef struct {
    int used, refs, started, invalid, signaled;
    FSEventStreamRef n;
    u32 cb;
    ga_t info;
    u32 crel, flags;
    CFArrayRef paths;
    FSEventStreamEventId since;
    CFTimeInterval latency;
    ga_t src, rl[NRL];
    int nrl;
    ga_t dq;
    ev_t *head, *tail;
} fse_t;

static fse_t g_streams[NFSE];
static u32 g_slots, g_stub; /* guest: the stream refs (16 bytes each), the stubs */
static pthread_mutex_t g_fse_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_fse_cond = PTHREAD_COND_INITIALIZER;
static int g_wake, g_thread;
static dispatch_queue_t g_fse_queue;

static u32 cf_sym(const char *n) {
    return guest_sym("CoreFoundation", n);
}

static ga_t guest_call3(cpu_t *c, u32 fn, int n, ga_t a0, ga_t a1, ga_t a2) {
    ga_t a[3] = {a0, a1, a2};
    return fn ? guest_call(c, fn, n, a) : 0;
}

static fse_t *stream_of(u32 g) {
    u32 i;
    if (!g_slots || g < g_slots || g >= g_slots + 16 * NFSE || (g - g_slots) % 16) return 0;
    i = (g - g_slots) / 16;
    return g_streams[i].used ? &g_streams[i] : 0;
}

static u32 ref_of(fse_t *s) {
    return g_slots + 16 * (u32)(s - g_streams);
}

static void native_events_callback(ConstFSEventStreamRef ns, void *info, size_t n, void *paths,
    const FSEventStreamEventFlags fl[], const FSEventStreamEventId ids[]) {
    fse_t *s = info;
    size_t i;
    char **p = paths;
    (void)ns;
    pthread_mutex_lock(&g_fse_lock);
    for (i = 0; i < n; i++) {
        ev_t *e = calloc(1, sizeof *e);
        if (!e) break;
        e->path = strdup(p[i] ? p[i] : "");
        e->flags = fl[i];
        e->id = ids[i];
        if (s->tail)
            s->tail->next = e;
        else
            s->head = e;
        s->tail = e;
    }
    g_wake = 1;
    pthread_cond_signal(&g_fse_cond);
    pthread_mutex_unlock(&g_fse_lock);
}

static int make_stubs(void) {
    if (g_stub) return 1;
    if (!(g_stub = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return 0;
    /* b +4 */
    st32(g_stub, 0x429f0005u);
    st32(g_stub + 4, 0x04000000u | H_FSEWAIT);
    st32(g_stub + 8, 0x4bfffffcu);
    st32(g_stub + 16, 0x04000000u | H_FSEPERF);
    st32(g_stub + 20, 0x4e800020u);
    return 1;
}

static void start_thread(cpu_t *c) {
    u32 pc;
    if (g_thread || !make_stubs()) return;
    g_thread = 1;
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create"))) return;
    {
        ga_t a[4] = {g_stub + 0x100, 0, g_stub, 0};
        u32 e = guest_call(c, pc, 4, a);
        if (fselog() || e) fprintf(stderr, "[fsevents] pump thread -> %u\n", e);
    }
}

/* the events queued for a stream, to its guest callback (on the thread running its loop or queue) */
static int deliver_some(cpu_t *c, fse_t *s) { /* 1: there are more */
    ev_t *e, *list;
    u32 n = 0, i, m, pp = 0, fl, ids;
    ga_t gpaths = 0;
    CFMutableArrayRef ca = 0;
    pthread_mutex_lock(&g_fse_lock);
    /* at most EVENTS_AT_ONCE: their paths go to the thread's scratch memory (256 KB) */
    if ((list = s->head)) {
        for (e = list, n = 1; e->next && n < EVENTS_AT_ONCE; e = e->next) n++;
        s->head = e->next;
        e->next = 0;
        if (!s->head) s->tail = 0;
    }
    if (!s->head) s->signaled = 0;
    pthread_mutex_unlock(&g_fse_lock);
    if (!n) return 0;
    m = guest_scratch_mark();
    fl = guest_scratch(4 * n);
    ids = guest_scratch(8 * n);
    if (s->flags & kFSEventStreamCreateFlagUseCFTypes)
        ca = CFArrayCreateMutable(0, n, &kCFTypeArrayCallBacks);
    else
        pp = guest_scratch(WSZ * n);
    for (i = 0, e = list; e; e = e->next, i++) {
        st32(fl + 4 * i, e->flags);
        st64(ids + 8 * i, e->id);
        if (ca) {
            CFStringRef p = CFStringCreateWithCString(0, e->path, kCFStringEncodingUTF8);
            if (p) {
                CFArrayAppendValue(ca, p);
                CFRelease(p);
            }
        } else
            stp(pp + WSZ * i, guest_strdup(e->path));
    }
    gpaths = ca ? guest_cf_from_native(c, ca) : pp;
    if (fselog()) fprintf(stderr, "[fsevents] %u event(s) to the guest (first %s)\n", n, list->path);
    if (s->cb && gpaths && !s->invalid && fl && ids) {
        ga_t a[6] = {ref_of(s), s->info, n, gpaths, fl, ids};
        guest_call(c, s->cb, 6, a);
    }
    if (ca) {
        if (gpaths) guest_cf_release(c, gpaths);
        CFRelease(ca);
    }
    guest_scratch_release(m);
    while (list) {
        e = list->next;
        free(list->path);
        free(list);
        list = e;
    }
    return s->used && !s->invalid && s->head;
}

static void deliver(cpu_t *c, fse_t *s) {
    while (deliver_some(c, s)) continue;
}

int fse_hostcall(cpu_t *c, u32 n) {
    /* (the stub's blr returns) */
    if (n == H_FSEPERF) {
        fse_t *s = stream_of(c->gpr[3]);
        if (s) deliver(c, s);
        c->gpr[3] = 0;
        return 0;
    }
    if (n != H_FSEWAIT) return -1;
    {
        ga_t sig[64], rl[64 * NRL], dq[64];
        u32 dqs[64];
        int ns = 0, nr = 0, nd = 0, i, k;
        static u32 fsig, fwake, fasync;
        struct timespec ts;
        pthread_mutex_lock(&g_fse_lock);
        if (!g_wake) {
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;
            pthread_cond_timedwait(&g_fse_cond, &g_fse_lock, &ts);
        }
        g_wake = 0;
        for (i = 0; i < NFSE && ns < 64 && nd < 64; i++) {
            fse_t *s = &g_streams[i];
            if (!s->used || !s->head || s->signaled || s->invalid) continue;
            if (s->dq) {
                s->signaled = 1;
                dq[nd] = s->dq;
                dqs[nd++] = ref_of(s);
            } else if (s->src) {
                s->signaled = 1;
                sig[ns++] = s->src;
                for (k = 0; k < s->nrl; k++) rl[nr++] = s->rl[k];
            }
        }
        pthread_mutex_unlock(&g_fse_lock);
        if (!fsig) {
            fsig = cf_sym("_CFRunLoopSourceSignal");
            fwake = cf_sym("_CFRunLoopWakeUp");
            fasync = guest_sym("libSystem.B.dylib", "_dispatch_async_f");
        }
        /* dispatch_async_f(queue, stream, perform) */
        for (i = 0; i < nd; i++) guest_call3(c, fasync, 3, dq[i], dqs[i], g_stub + 16);
        for (i = 0; i < ns; i++) guest_call3(c, fsig, 1, sig[i], 0, 0);
        for (i = 0; i < nr; i++) guest_call3(c, fwake, 1, rl[i], 0, 0);
    }
    return 0; /* (the stub branches back to the wait) */
}

/* a guest CFArray of CFStrings as a native one */
static CFArrayRef npaths(cpu_t *c, ga_t g) {
    CFMutableArrayRef a = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    u32 n, i, fc = cf_sym("_CFArrayGetCount"), fg = cf_sym("_CFArrayGetValueAtIndex");
    if (!g || !fc || !fg) return a;
    n = guest_call3(c, fc, 1, g, 0, 0);
    for (i = 0; i < n && i < 4096; i++) {
        CFStringRef s = guest_cfstring_native(c, guest_call3(c, fg, 2, g, i, 0));
        if (s) {
            CFArrayAppendValue(a, s);
            CFRelease(s);
        }
    }
    return a;
}

static void invalidate(cpu_t *c, fse_t *s) {
    if (s->invalid) return;
    s->invalid = 1;
    if (s->n) {
        if (s->started) FSEventStreamStop(s->n);
        FSEventStreamInvalidate(s->n);
        FSEventStreamRelease(s->n);
        s->n = 0;
    }
    if (s->src) {
        guest_call3(c, cf_sym("_CFRunLoopSourceInvalidate"), 1, s->src, 0, 0);
        guest_cf_release(c, s->src);
        s->src = 0;
    }
    s->nrl = 0;
}

enum {
    FS_SETQUEUE,
    FS_CREATE,
    FS_SCHEDULE,
    FS_UNSCHEDULE,
    FS_START,
    FS_STOP,
    FS_INVALIDATE,
    FS_RELEASE,
    FS_RETAIN,
    FS_LATEST,
    FS_CURRENT,
    FS_PATHS,
    FS_FLUSHSYNC,
    FS_FLUSHASYNC,
    FS_DEVICE,
    FS_DESCR,
    FS_SHOW,
    FS_N
};

static const char *const g_fn_names[FS_N] = {"FSEventStreamSetDispatchQueue", "FSEventStreamCreate",
    "FSEventStreamScheduleWithRunLoop", "FSEventStreamUnscheduleFromRunLoop", "FSEventStreamStart", "FSEventStreamStop",
    "FSEventStreamInvalidate", "FSEventStreamRelease", "FSEventStreamRetain", "FSEventStreamGetLatestEventId",
    "FSEventsGetCurrentEventId", "FSEventStreamCopyPathsBeingWatched", "FSEventStreamFlushSync",
    "FSEventStreamFlushAsync", "FSEventStreamGetDeviceBeingWatched", "FSEventStreamCopyDescription",
    "FSEventStreamShow"};

/* An FSEvents function the guest called (which: FS_...), made with a stream of this Mac's; results and errors in
   the guest's registers. */
static void fse_call(cpu_t *c, int which) {
    reg_t *R = c->gpr;
    ga_t r = 0;
    fse_t *s = which == FS_CREATE || which == FS_CURRENT ? 0 : stream_of(R[3]);
    if (which != FS_CREATE && which != FS_CURRENT && !s) {
        if (fselog()) fprintf(stderr, "[fsevents] %s(%08llx): not ours\n", g_fn_names[which], (u64)R[3]);
        return;
    }
    switch (which) {
    /* (alloc, callback, context *, paths, sinceWhen (r7:r8), latency (f1), flags (the first stack word)) */
    case FS_CREATE: {
        ga_t ctx = ga_of(R[5]);
        u32 i;
        double lat;
        if (!g_slots && !(g_slots = (u32)mem_alloc(0, 16 * NFSE, MEM_LOW))) break;
        pthread_mutex_lock(&g_fse_lock);
        for (i = 0; i < NFSE && g_streams[i].used; i++);
        if (i < NFSE) {
            memset(&g_streams[i], 0, sizeof g_streams[i]);
            g_streams[i].used = 1;
            s = &g_streams[i];
        }
        pthread_mutex_unlock(&g_fse_lock);
        if (!s) break;
        memcpy(&lat, &c->fpr[1], 8);
        s->refs = 1;
        s->cb = R[4];
        s->since = WSZ == 8 ? (UInt64)R[7] : (UInt64)R[7] << 32 | (u32)R[8];
        s->latency = lat;
        s->flags = WSZ == 8 ? (u32)R[9] : ld32(R[1] + 24 + 4 * 8);
        if (ctx && mem_mapped(ctx, 5 * WSZ)) {
            u32 ret = ldp(ctx + 2 * WSZ);
            s->info = ldp(ctx + WSZ);
            s->crel = ldp(ctx + 3 * WSZ);
            if (ret) s->info = guest_call3(c, ret, 1, s->info, 0, 0);
        }
        s->paths = npaths(c, ga_of(R[6]));
        r = ref_of(s);
        if (fselog())
            fprintf(stderr, "[fsevents] stream %08llx: %d path(s), latency %g, flags %x\n", (u64)r,
                (int)CFArrayGetCount(s->paths), s->latency, s->flags);
        break;
    }
    case FS_SCHEDULE: { /* (stream, runLoop, mode) */
        if (s->invalid || !make_stubs()) break;
        /* CFRunLoopSourceCreate(alloc, order, context): info the second word, perform the last of ten */
        if (!s->src) {
            u32 m = guest_scratch_mark(), ctx = guest_scratch(10 * WSZ);
            stp(ctx + WSZ, ref_of(s));
            stp(ctx + 9 * WSZ, g_stub + 16);
            s->src = guest_call3(c, cf_sym("_CFRunLoopSourceCreate"), 3, 0, 0, ctx);
            guest_scratch_release(m);
        }
        if (s->src) {
            guest_call3(c, cf_sym("_CFRunLoopAddSource"), 3, ga_of(R[4]), s->src, ga_of(R[5]));
            pthread_mutex_lock(&g_fse_lock);
            if (s->nrl < NRL) s->rl[s->nrl++] = ga_of(R[4]);
            pthread_mutex_unlock(&g_fse_lock);
        }
        start_thread(c);
        break;
    }
    case FS_UNSCHEDULE: {
        int k;
        if (s->src) guest_call3(c, cf_sym("_CFRunLoopRemoveSource"), 3, ga_of(R[4]), s->src, ga_of(R[5]));
        pthread_mutex_lock(&g_fse_lock);
        for (k = 0; k < s->nrl; k++)
            if (s->rl[k] == ga_of(R[4])) {
                s->rl[k] = s->rl[--s->nrl];
                break;
            }
        pthread_mutex_unlock(&g_fse_lock);
        break;
    }
    case FS_START:
        if (s->invalid) break;
        if (!s->n) {
            FSEventStreamContext cx = {0, s, 0, 0, 0};
            FSEventStreamCreateFlags nf =
                s->flags & (kFSEventStreamCreateFlagNoDefer | kFSEventStreamCreateFlagWatchRoot |
                               kFSEventStreamCreateFlagIgnoreSelf | kFSEventStreamCreateFlagFileEvents);
            if (!g_fse_queue) g_fse_queue = dispatch_queue_create("org.behistun.ppcx.fsevents", 0);
            s->n = FSEventStreamCreate(0, native_events_callback, &cx, s->paths, s->since, s->latency, nf);
            if (s->n) FSEventStreamSetDispatchQueue(s->n, g_fse_queue);
        }
        r = s->n && FSEventStreamStart(s->n);
        if (r) s->started = 1;
        break;
    case FS_SETQUEUE: { /* (stream, queue): the callbacks go to the app's dispatch queue */
        u32 fret = guest_sym("libSystem.B.dylib", "_dispatch_retain"),
            frel = guest_sym("libSystem.B.dylib", "_dispatch_release");
        if (R[4] && !make_stubs()) break;
        if (R[4]) guest_call3(c, fret, 1, ga_of(R[4]), 0, 0);
        if (s->dq) guest_call3(c, frel, 1, s->dq, 0, 0);
        s->dq = ga_of(R[4]);
        if (s->dq) start_thread(c);
        break;
    }
    case FS_STOP:
        if (s->n && s->started) {
            FSEventStreamStop(s->n);
            s->started = 0;
        }
        break;
    case FS_INVALIDATE: invalidate(c, s); break;
    case FS_RETAIN: s->refs++; break;
    case FS_RELEASE:
        if (--s->refs <= 0) {
            invalidate(c, s);
            if (s->crel) {
                guest_call3(c, s->crel, 1, s->info, 0, 0);
                s->crel = 0;
            }
            if (s->paths) {
                CFRelease(s->paths);
                s->paths = 0;
            }
            if (s->dq) {
                guest_call3(c, guest_sym("libSystem.B.dylib", "_dispatch_release"), 1, s->dq, 0, 0);
                s->dq = 0;
            }
            pthread_mutex_lock(&g_fse_lock);
            while (s->head) {
                ev_t *e = s->head;
                s->head = e->next;
                free(e->path);
                free(e);
            }
            s->tail = 0;
            s->used = 0;
            pthread_mutex_unlock(&g_fse_lock);
        }
        break;
    case FS_LATEST: {
        UInt64 v = s->n ? FSEventStreamGetLatestEventId(s->n) : s->since;
        if (WSZ == 8) {
            hook_skip64(v);
            return;
        }
        r = ga_of((v >> 32));
        R[4] = ga_of(v);
        break;
    }
    case FS_CURRENT: {
        UInt64 v = FSEventsGetCurrentEventId();
        if (WSZ == 8) {
            hook_skip64(v);
            return;
        }
        r = ga_of((v >> 32));
        R[4] = ga_of(v);
        break;
    }
    case FS_PATHS: r = s->paths ? guest_cf_from_native(c, s->paths) : 0; break;
    case FS_FLUSHSYNC:
        if (s->n) FSEventStreamFlushSync(s->n);
        if (g_fse_queue) dispatch_sync(g_fse_queue, ^{});
        deliver(c, s);
        break;
    case FS_FLUSHASYNC: {
        UInt64 v = s->n ? FSEventStreamFlushAsync(s->n) : 0;
        if (WSZ == 8) {
            hook_skip64(v);
            return;
        }
        r = ga_of((v >> 32));
        R[4] = ga_of(v);
        break;
    }
    case FS_DEVICE: r = 0; break;
    case FS_DESCR: r = guest_cf_from_native(c, CFSTR("FSEventStream (ppcx)")); break;
    case FS_SHOW: break;
    }
    if (fselog() && which != FS_RETAIN) fprintf(stderr, "[fsevents] %s -> %llx\n", g_fn_names[which], (u64)r);
    hook_skip(r);
}

#define FIX(n)                   \
    void fse_fix_##n(cpu_t *c) { \
        fse_call(c, FS_##n);     \
    }
FIX(SETQUEUE)
FIX(CREATE)
FIX(SCHEDULE)
FIX(UNSCHEDULE)
FIX(START)
FIX(STOP)
FIX(INVALIDATE)
FIX(RELEASE)
FIX(RETAIN)
FIX(LATEST)
FIX(CURRENT)
FIX(PATHS)
FIX(FLUSHSYNC)
FIX(FLUSHASYNC)
FIX(DEVICE)
FIX(DESCR)
FIX(SHOW)
