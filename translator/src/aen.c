/* Apple Events from native processes (the Dock, Finder, open(1), osascript) to the guest app. Today's senders look this
   process's port up in appleeventsd, where only a native AE manager can check in. So ppcx takes the native side:
   AEGetRegisteredMachPort() gives a port registered for this process, a host thread receives on it and decodes with
   native AEDecodeMessage, and each event is rebuilt in the guest (parameters travel as flattened descriptors,
   big-endian on both sides) and self-sent there (kCurrentProcess: dispatched straight to the app's handler) on the main
   thread, from the guest's event pull. The guest reply's parameters go back the same way into the native reply. One
   event is in flight at a time. PPCX_NO_AENATIVE=1 disables, PPCX_AETRACE=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dlfcn.h>
#include <sys/time.h>
#include <mach/mach.h>
#include <dispatch/dispatch.h>
#include <CoreFoundation/CoreFoundation.h>

#define AEN_MAXP 32
/* a guest AEDesc: type, handle (packed: the handle's 8 bytes in ppc64 follow at once) */
#define ADSZ (4 + WSZ)

static void ad_copy(u32 to, u32 from) {
    st32(to, ld32(from));
    stp(to + 4, ldp(from + 4));
}

/* native AEDesc */
typedef struct {
    u32 descriptorType;
    void *dataHandle;
} naed_t;

typedef struct {
    u32 cls, id;
    int wantreply;
    /* params in (flattened) */
    int np;
    u32 kw[AEN_MAXP];
    void *d[AEN_MAXP];
    ga_t len[AEN_MAXP];
    /* reply params out */
    int nr;
    u32 rkw[AEN_MAXP];
    void *rd[AEN_MAXP];
    u32 rlen[AEN_MAXP];
    int err, done, picked;
    short rtid;
    int tran, hasrt;
    /* a launch document: held until the guest's oapp (ae_fix_processae) */
    int launch;
    int secs; /* the sender's own wait (its 'timo'), when longer than ours */
} aen_t;

static pthread_mutex_t g_aen_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_aen_cond = PTHREAD_COND_INITIALIZER;
static aen_t *volatile g_current_event;

static int ae_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_AETRACE") ? 1 : 0;
    return t;
}

#define FCC(v)               \
    (char *)&(u32) {         \
        __builtin_bswap32(v) \
    }

static struct {
    int (*decode)(mach_msg_header_t *, naed_t *, naed_t *);
    int (*send)(const naed_t *, naed_t *, int, long);
    int (*count)(const naed_t *, long *);
    int (*nth)(const naed_t *, long, u32, u32 *, naed_t *);
    long (*fsize)(const naed_t *);
    int (*flat)(const naed_t *, void *, long, long *);
    int (*unflat)(const void *, naed_t *);
    int (*putp)(naed_t *, u32, const naed_t *);
    int (*geta)(const naed_t *, u32, u32, u32 *, void *, long, long *);
    int (*getp)(const naed_t *, u32, u32, naed_t *);
    int (*disp)(naed_t *);
    mach_port_t (*regport)(void);
    int (*putpp)(naed_t *, u32, u32, const void *, long);
    int (*procmsg)(const mach_msg_header_t *);
} N;

static int native_ae_load(void) {
    void *ae =
        dlopen("/System/Library/Frameworks/CoreServices.framework/Frameworks/AE.framework/AE", RTLD_LAZY | RTLD_GLOBAL);
    if (!ae) return 0;
    *(void **)&N.decode = dlsym(ae, "AEDecodeMessage");
    *(void **)&N.send = dlsym(ae, "AESendMessage");
    *(void **)&N.count = dlsym(ae, "AECountItems");
    *(void **)&N.nth = dlsym(ae, "AEGetNthDesc");
    *(void **)&N.fsize = dlsym(ae, "AESizeOfFlattenedDesc");
    *(void **)&N.flat = dlsym(ae, "AEFlattenDesc");
    *(void **)&N.unflat = dlsym(ae, "AEUnflattenDesc");
    *(void **)&N.putp = dlsym(ae, "AEPutParamDesc");
    *(void **)&N.geta = dlsym(ae, "AEGetAttributePtr");
    *(void **)&N.getp = dlsym(ae, "AEGetParamDesc");
    *(void **)&N.disp = dlsym(ae, "AEDisposeDesc");
    *(void **)&N.regport = dlsym(ae, "AEGetRegisteredMachPort");
    *(void **)&N.putpp = dlsym(ae, "AEPutParamPtr");
    *(void **)&N.procmsg = dlsym(ae, "AEProcessMessage");
    return N.decode && N.send && N.count && N.nth && N.fsize && N.flat && N.unflat && N.putp && N.geta && N.getp &&
           N.disp && N.regport;
}

void cgs_ev_wake(void); /* cgs_win.h: wake the guest's event pull */

/* hand one event to the guest main thread and wait (at most secs): 1 done, 0 timed out (x then
   belongs to the guest side and is not freed) */
static int aen_run(aen_t *x, int secs) {
    int ok;
    if (x->secs > secs) secs = x->secs;
    pthread_mutex_lock(&g_aen_lock);
    while (g_current_event) pthread_cond_wait(&g_aen_cond, &g_aen_lock);
    g_current_event = x;
    pthread_mutex_unlock(&g_aen_lock);
    cgs_ev_wake();
    pthread_mutex_lock(&g_aen_lock);
    {
        struct timespec ts;
        struct timeval tv;
        gettimeofday(&tv, 0);
        ts.tv_sec = tv.tv_sec + secs;
        ts.tv_nsec = tv.tv_usec * 1000;
        while (!x->done)
            if (pthread_cond_timedwait(&g_aen_cond, &g_aen_lock, &ts)) break;
    }
    ok = x->done;
    /* (another may wait for its turn) */
    if (!ok) {
        x->err = -1712;
        if (g_current_event == x) g_current_event = 0;
        pthread_cond_broadcast(&g_aen_cond);
    }
    pthread_mutex_unlock(&g_aen_lock);
    return ok;
}

static void aen_free(aen_t *x) {
    int i;
    for (i = 0; i < x->np; i++) free(x->d[i]);
    for (i = 0; i < x->nr; i++) free(x->rd[i]);
    free(x);
}

static void add_param(aen_t *x, u32 kw, naed_t *d) {
    long fs = N.fsize(d), got = 0;
    if (x->np < AEN_MAXP && fs > 0 && (x->d[x->np] = malloc((size_t)fs))) {
        if (!N.flat(d, x->d[x->np], fs, &got)) {
            x->kw[x->np] = kw;
            x->len[x->np] = ga_of(got);
            x->np++;
        } else
            free(x->d[x->np]);
    }
}

/* Launch Services passes documents as bookmark data ('bmrk'): 10.6 apps know file URLs ('furl') */
static void bmrk_to_furl(naed_t *d) {
    static int (*gsz)(const naed_t *), (*gdata)(const naed_t *, void *, long), (*mk)(u32, const void *, long, naed_t *);
    CFDataRef bd;
    CFURLRef u;
    CFStringRef p;
    UInt8 buf[4096];
    long n;
    if (d->descriptorType != 'bmrk') return;
    if (!gsz) {
        *(void **)&gsz = dlsym(RTLD_DEFAULT, "AEGetDescDataSize");
        *(void **)&gdata = dlsym(RTLD_DEFAULT, "AEGetDescData");
        *(void **)&mk = dlsym(RTLD_DEFAULT, "AECreateDesc");
    }
    if (!gsz || !gdata || !mk || (n = gsz(d)) <= 0 || n > (1 << 20)) return;
    {
        void *b = malloc((size_t)n);
        if (!b) return;
        gdata(d, b, n);
        bd = CFDataCreate(0, b, n);
        free(b);
    }
    u = bd ? CFURLCreateByResolvingBookmarkData(
                 0, bd, kCFBookmarkResolutionWithoutUIMask | kCFBookmarkResolutionWithoutMountingMask, 0, 0, 0, 0)
           : 0;
    if (bd) CFRelease(bd);
    if (!u) return;
    p = CFURLGetString(u);
    if (p && CFStringGetCString(p, (char *)buf, sizeof buf, kCFStringEncodingUTF8)) {
        naed_t f = {0, 0};
        if (!mk('furl', buf, (long)strlen((char *)buf), &f)) {
            N.disp(d);
            *d = f;
        }
    }
    CFRelease(u);
}

static void front_self(void) {
    int (*gcp)(u32 *) = (int (*)(u32 *))dlsym(RTLD_DEFAULT, "GetCurrentProcess");
    int (*sfp)(const u32 *) = (int (*)(const u32 *))dlsym(RTLD_DEFAULT, "SetFrontProcess");
    u32 psn[2] = {0, 0};
    if (gcp && sfp && !gcp(psn)) sfp(psn);
}

/* The launch-time documents: Behistun's launcher (rlaunch) catches the open or print event Launch Services
   sends at launch and hands its files over as OAH_OPEN_DOCS / OAH_PRINT_DOCS (one path a line). Each becomes
   an odoc / pdoc with a file URL, run like a native event once the guest pulls events (an app opened with a
   document - Finder, open -a - showed its untitled window or its gallery instead). PPCX_NO_LAUNCHDOCS=1. */
static volatile int g_launchdocs; /* launch documents to come: the guest's own oapp is dropped */

static void launch_docs(void) {
    static int (*mk)(u32, const void *, long, naed_t *);
    static const char *const ev[2] = {"OAH_OPEN_DOCS", "OAH_PRINT_DOCS"};
    int k;
    if (getenv("PPCX_NO_LAUNCHDOCS")) return;
    if (!mk) *(void **)&mk = dlsym(RTLD_DEFAULT, "AECreateDesc");
    if (!mk) return;
    for (k = 0; k < 2; k++) {
        const char *e = getenv(ev[k]);
        char *s, *line, *save;
        if (!e || !*e || !(s = strdup(e))) continue;
        unsetenv(ev[k]); /* (not for the programs this app starts) */
        for (line = strtok_r(s, "\n", &save); line; line = strtok_r(0, "\n", &save)) {
            CFURLRef u;
            CFStringRef us;
            char ub[4096];
            naed_t d = {0, 0};
            aen_t *y;
            if (!*line) continue;
            u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)line, (CFIndex)strlen(line), false);
            us = u ? CFURLGetString(u) : 0;
            if (!us || !CFStringGetCString(us, ub, sizeof ub, kCFStringEncodingUTF8) ||
                mk('furl', ub, (long)strlen(ub), &d)) {
                if (u) CFRelease(u);
                continue;
            }
            CFRelease(u);
            y = (aen_t *)calloc(1, sizeof *y);
            if (!y) {
                N.disp(&d);
                continue;
            }
            y->cls = 'aevt';
            y->id = k ? 'pdoc' : 'odoc';
            y->wantreply = 0;
            y->launch = 1;
            add_param(y, '----', &d);
            N.disp(&d);
            if (ae_trace_on()) fprintf(stderr, "[aen] launch document (%s): %s\n", k ? "print" : "open", line);
            if (aen_run(y, 120)) aen_free(y);
        }
        free(s);
    }
    { /* URLs given at launch (OAH_OPEN_URLS, one a line - scripts/behistun with "http://..." after the app): a GURL
         each, after the app's own oapp, as Launch Services sends a URL to an app it starts (Internet Explorer got
         it as a plain argument and showed its home page). PPCX_NO_LAUNCHURLS=1. */
        const char *e = getenv("OAH_OPEN_URLS");
        char *s, *line, *save;
        if (e && *e && !getenv("PPCX_NO_LAUNCHURLS") && (s = strdup(e))) {
            unsetenv("OAH_OPEN_URLS");
            for (line = strtok_r(s, "\n", &save); line; line = strtok_r(0, "\n", &save)) {
                naed_t d = {0, 0};
                aen_t *y;
                if (!*line || mk('TEXT', line, (long)strlen(line), &d)) continue;
                if (!(y = (aen_t *)calloc(1, sizeof *y))) {
                    N.disp(&d);
                    continue;
                }
                y->cls = 'GURL';
                y->id = 'GURL';
                y->wantreply = 0;
                y->launch = 0;
                add_param(y, '----', &d);
                N.disp(&d);
                if (ae_trace_on()) fprintf(stderr, "[aen] launch URL: %s\n", line);
                if (aen_run(y, 120)) aen_free(y);
            }
            free(s);
        }
    }
}

/* files dropped on a window (dnd.c): an odoc each, from a thread of their own (the guest's main
   thread runs them) */
static void *open_paths_thread(void *arg) {
    static int (*mk)(u32, const void *, long, naed_t *);
    char *s = arg, *line, *save;
    if (!mk) *(void **)&mk = dlsym(RTLD_DEFAULT, "AECreateDesc");
    for (line = strtok_r(s, "\n", &save); mk && line; line = strtok_r(0, "\n", &save)) {
        CFURLRef u;
        CFStringRef us;
        char ub[4096];
        naed_t d = {0, 0};
        aen_t *y;
        if (!*line) continue;
        u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)line, (CFIndex)strlen(line), false);
        us = u ? CFURLGetString(u) : 0;
        if (!us || !CFStringGetCString(us, ub, sizeof ub, kCFStringEncodingUTF8) ||
            mk('furl', ub, (long)strlen(ub), &d)) {
            if (u) CFRelease(u);
            continue;
        }
        CFRelease(u);
        if (!(y = (aen_t *)calloc(1, sizeof *y))) {
            N.disp(&d);
            continue;
        }
        y->cls = 'aevt';
        y->id = 'odoc';
        add_param(y, '----', &d);
        N.disp(&d);
        if (ae_trace_on()) fprintf(stderr, "[aen] dropped file: %s\n", line);
        if (aen_run(y, 120)) aen_free(y);
    }
    free(s);
    return 0;
}

void aen_open_paths(const char *paths) {
    pthread_t t;
    char *s;
    if (!N.decode && !native_ae_load()) return;
    if (!(s = strdup(paths))) return;
    if (pthread_create(&t, 0, open_paths_thread, s)) {
        free(s);
        return;
    }
    pthread_detach(t);
}

static void *quit_thread(void *arg) {
    aen_t *y = (aen_t *)calloc(1, sizeof *y);
    (void)arg;
    if (!y) return 0;
    y->cls = 'aevt';
    y->id = 'quit';
    if (ae_trace_on()) fprintf(stderr, "[aen] Dock quit -> aevt/quit\n");
    if (aen_run(y, 120)) aen_free(y);
    return 0;
}

void aen_send_quit(void) {
    pthread_t t;
    if (!pthread_create(&t, 0, quit_thread, 0)) pthread_detach(t);
}

/* A reply to an event this process forwarded (ae_forward, waiting for it) comes back as an 'aevt'/'ansr' on the
   registered port, where the receive thread below takes everything: the native AESendMessage waiting for it never
   saw it, and the guest got it as an event of its own (-1708). The forward sends with kAEQueueReply and waits
   here for the 'ansr' with its return ID. SimCity 4's main thread waited forever on APlayer's answer to "is it
   playing?" - no clicks or keys reached the game. PPCX_AE_NATIVEWAIT=1: as before. */
static pthread_mutex_t g_forward_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_forward_cond = PTHREAD_COND_INITIALIZER;

static struct {
    int active, got;
    short rtid;
    naed_t rep;
} g_forward;

/* the receive thread runs (else the native send waits itself) */
static volatile int g_aen_running;
static time_t g_aen_t0;
static volatile int g_first_hle;

static void launch_docs_job(void *unused) {
    (void)unused;
    launch_docs();
}

static void event_job(void *arg);

/* an event received: what the guest gets, the native event and its reply */
typedef struct {
    aen_t *x;
    naed_t ev, rep;
} event_job_t;

/* The receive thread. Events are handed on to a queue that runs them in the guest one after another; this thread goes
   on receiving, so the answer to an event the guest itself sends while it handles one is taken (the thread waited for
   the guest, the guest for the answer, until the time ran out). */
static void *aen_thread(void *arg) {
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    size_t cap = 65536;
    mach_msg_header_t *h = (mach_msg_header_t *)malloc(cap);
    dispatch_queue_t events = dispatch_queue_create("behistun.appleevents", DISPATCH_QUEUE_SERIAL);
    dispatch_async_f(events, 0, launch_docs_job);
    for (;;) {
        naed_t ev = {0, 0}, rep = {0, 0};
        aen_t *x;
        u32 t;
        long sz;
        event_job_t *job;
        kern_return_t kr = mach_msg(h, MACH_RCV_MSG | MACH_RCV_LARGE, 0, (mach_msg_size_t)cap, port, 0, MACH_PORT_NULL);
        if (kr == MACH_RCV_TOO_LARGE) {
            cap = h->msgh_size + 1024;
            h = (mach_msg_header_t *)realloc(h, cap);
            continue;
        }
        if (kr) {
            if (ae_trace_on()) fprintf(stderr, "[aen] receive failed 0x%x\n", kr);
            usleep(100000);
            continue;
        }
        if (N.decode(h, &ev, &rep)) {
            if (ae_trace_on())
                fprintf(stderr, "[aen] AEDecodeMessage failed (id %d, size %u) -> AEProcessMessage\n", h->msgh_id,
                    h->msgh_size);
            if (N.procmsg)
                N.procmsg(h);
            else
                mach_msg_destroy(h);
            continue;
        }
        x = (aen_t *)calloc(1, sizeof *x);
        x->wantreply = rep.descriptorType && rep.descriptorType != 'null';
        N.geta(&ev, 'evcl', 'type', &t, &x->cls, 4, &sz);
        N.geta(&ev, 'evid', 'type', &t, &x->id, 4, &sz);
        {
            short r16 = 0;
            int t32 = 0;
            long s2;
            x->hasrt = !N.geta(&ev, 'rtid', 'shor', &t, &r16, 2, &s2);
            x->rtid = r16;
            if (N.geta(&ev, 'tran', 'long', &t, &t32, 4, &s2)) t32 = 0;
            x->tran = t32;
            /* the sender's timeout ('timo', ticks): 10.6 let a handler run as long as the sender waited - a
               script's "with timeout of 7200 seconds" around a Photoshop action that ran three minutes got
               -1712 here at two minutes and no result. kNoTimeOut (-2): a day. PPCX_AE_FIXEDWAIT=1: 120 s. */
            if (!getenv("PPCX_AE_FIXEDWAIT") && !N.geta(&ev, 'timo', 'long', &t, &t32, 4, &s2)) {
                if (t32 == -2)
                    x->secs = 86400;
                else if (t32 > 0)
                    x->secs = t32 / 60 + 5;
            }
        }
        if (ae_trace_on()) fprintf(stderr, "[aen] event %.4s/%.4s\n", FCC(x->cls), FCC(x->id));
        if (x->cls == 'aevt' && x->id == 'ansr' && x->hasrt) { /* the answer a forward waits for */
            int took = 0;
            pthread_mutex_lock(&g_forward_lock);
            if (g_forward.active && !g_forward.got && g_forward.rtid == (short)x->rtid) {
                g_forward.rep = ev;
                ev.descriptorType = 0;
                ev.dataHandle = 0;
                g_forward.got = took = 1;
                pthread_cond_broadcast(&g_forward_cond);
            }
            pthread_mutex_unlock(&g_forward_lock);
            if (took) {
                if (ae_trace_on()) fprintf(stderr, "[aen] answer %d to a forwarded event\n", x->rtid);
                free(x);
                N.disp(&rep);
                continue;
            }
        }
        /* an answer nobody waits for (to an event sent without waiting) is dropped: handed to the guest it failed
           anyway (-1708), and this thread waited for the guest's main thread to take it - while that thread
           waited here for the next forwarded event's answer (SimCity 4 stopped taking input). PPCX_AE_PASSANSR=1 */
        if (x->cls == 'aevt' && x->id == 'ansr' && !getenv("PPCX_AE_PASSANSR")) {
            if (ae_trace_on()) fprintf(stderr, "[aen] answer %d nobody waits for: dropped\n", x->rtid);
            free(x);
            N.disp(&ev);
            N.disp(&rep);
            continue;
        }
        if (!(job = malloc(sizeof *job))) {
            free(x);
            N.disp(&ev);
            N.disp(&rep);
            continue;
        }
        job->x = x;
        job->ev = ev;
        job->rep = rep;
        dispatch_async_f(events, job, event_job);
    }
    return 0;
}

/* One Apple Event from another program, on a thread of its own: sent on to the guest as it is, or, for a list of
   files to open or print, as one event per file; then the reply goes back. */
static void event_job(void *arg) {
    event_job_t *job = arg;
    aen_t *x = job->x;
    naed_t ev = job->ev, rep = job->rep, dl = {0, 0};
    long n = 0, i, cnt = 0;
    free(job);
    {
        if (x->cls == 'aevt' && (x->id == 'odoc' || x->id == 'pdoc') && !N.getp(&ev, '----', '****', &dl) &&
            dl.descriptorType == 'list' && !N.count(&dl, &cnt) && cnt >= 1) {
            /* a list of files: one event per file, as 10.6's Finder gave Carbon apps (bookmarks as file URLs) */
            long j;
            for (j = 1; j <= cnt; j++) {
                u32 kw;
                naed_t d = {0, 0};
                aen_t *y;
                if (N.nth(&dl, j, '****', &kw, &d)) continue;
                bmrk_to_furl(&d);
                y = (aen_t *)calloc(1, sizeof *y);
                y->cls = x->cls;
                y->id = x->id;
                y->wantreply = x->wantreply;
                y->secs = x->secs;
                add_param(y, '----', &d);
                N.disp(&d);
                if (j < cnt) {
                    if (aen_run(y, 120)) aen_free(y);
                }
                /* the last one answers the sender */
                else {
                    aen_free(x);
                    x = y;
                }
            }
        } else {
            N.count(&ev, &n);
            for (i = 1; i <= n; i++) {
                u32 kw;
                naed_t d = {0, 0};
                if (N.nth(&ev, i, '****', &kw, &d)) continue;
                bmrk_to_furl(&d);
                add_param(x, kw, &d);
                N.disp(&d);
            }
        }
        if (dl.descriptorType) N.disp(&dl);
        /* open / a Finder double-click on the running app: 10.6's Process Manager fronted it before the
           reopen; today's leaves that to the app (AppKit) */
        if (x->cls == 'aevt' && x->id == 'rapp' && !getenv("PPCX_NO_REOPENFRONT")) front_self();
        if (!aen_run(x, 120)) x = 0; /* timed out: the guest owns it now (leaked) */
        /* not handled (-1708) in the app's first minute: its handler may not be installed yet - on 10.6 an event
           sent to a starting app waited in its queue until the app took events (iWork's Send to iWeb: iWeb got
           'iWbc'/'bFi:' while starting and answered -1708). Run again each second, up to 30 times, while it is
           early. PPCX_NO_AERETRY=1: once. */
        {
            int tries = 0;
            while (x && x->err == -1708 && !(x->cls == 'aevt') && !getenv("PPCX_NO_AERETRY") &&
                   time(0) - g_aen_t0 < 60 && tries++ < 30) {
                int i;
                for (i = 0; i < x->nr; i++) free(x->rd[i]);
                x->nr = 0;
                x->err = 0;
                x->done = 0;
                x->picked = 0;
                sleep(1);
                if (ae_trace_on())
                    fprintf(stderr, "[aen] %.4s/%.4s not handled yet: again (%d)\n", FCC(x->cls), FCC(x->id), tries);
                if (!aen_run(x, 120)) x = 0;
            }
        }
        if (rep.descriptorType && rep.descriptorType != 'null') {
            if (x)
                for (i = 0; i < x->nr; i++) {
                    naed_t d = {0, 0};
                    if (!N.unflat(x->rd[i], &d)) {
                        N.putp(&rep, x->rkw[i], &d);
                        N.disp(&d);
                    }
                }
            /* the guest's handler failed (its AESendMessage to itself answered the error) and put no 'errn' in the
               reply: the error goes in, as 10.6's AE manager did - without it the script went on as if the event
               had worked (Photoshop's make new document failing with -10024: no error, no document).
               PPCX_AE_NOERRN=1: as before. */
            if (x && x->err && N.putpp && !getenv("PPCX_AE_NOERRN")) {
                naed_t chk = {0, 0};
                if (N.getp(&rep, 'errn', '****', &chk)) {
                    int e = x->err;
                    N.putpp(&rep, 'errn', 'long', &e, 4);
                } else
                    N.disp(&chk);
            }
            N.send(&rep, 0, 1 /* kAENoReply */, -1);
        }
        if (ae_trace_on()) fprintf(stderr, "[aen] done: err %d, %d reply params\n", x ? x->err : -1712, x ? x->nr : 0);
        if (x) aen_free(x);
        N.disp(&ev);
        N.disp(&rep);
    }
}

/* The documents of an open or print event as aliases ('alis'), as the Snow Leopard Finder sent them: we get file
   URLs (bmrk_to_furl), and AppleScript Studio's open handler could not make one into a file reference (xACT:
   "Can't make file ... into type reference", -1700). gd: a guest AEDesc, replaced in place. */
static void furl_to_alias(cpu_t *c, u32 gd) {
    static u32 fco, fcl, fcnt, fnth, fput, fdis;
    ga_t a[6];
    u32 m, t2, it, kw, lst, n, i;
    if (!fco) {
        fco = guest_sym("AE", "_AECoerceDesc");
        fcl = guest_sym("AE", "_AECreateList");
        fcnt = guest_sym("AE", "_AECountItems");
        fnth = guest_sym("AE", "_AEGetNthDesc");
        fput = guest_sym("AE", "_AEPutDesc");
        fdis = guest_sym("AE", "_AEDisposeDesc");
    }
    if (!fco || !fcl || !fcnt || !fnth || !fput || !fdis) return;
    m = guest_scratch_mark();
    t2 = guest_scratch(ADSZ);
    it = guest_scratch(ADSZ);
    kw = guest_scratch(8);
    lst = guest_scratch(ADSZ);
    if (ld32(gd) == 'furl') { /* one document: a list of one alias ("item 1 of" it, xACT) */
        a[0] = gd;
        a[1] = 'alis';
        a[2] = t2;
        if (!(s16)guest_call(c, fco, 3, a)) {
            a[0] = 0;
            a[1] = 0;
            a[2] = 0;
            a[3] = lst;
            if (!(s16)guest_call(c, fcl, 4, a)) {
                a[0] = lst;
                a[1] = 0;
                a[2] = t2;
                guest_call(c, fput, 3, a);
                a[0] = t2;
                guest_call(c, fdis, 1, a);
                a[0] = gd;
                guest_call(c, fdis, 1, a);
                ad_copy(gd, lst);
            } else {
                a[0] = gd;
                guest_call(c, fdis, 1, a);
                ad_copy(gd, t2);
            }
        }
    } else if (ld32(gd) == 'list') {
        a[0] = gd;
        a[1] = kw;
        if (!(s16)guest_call(c, fcnt, 2, a) && (n = (u32)ldl(kw)) > 0) {
            a[0] = 0;
            a[1] = 0;
            a[2] = 0;
            a[3] = lst;
            if (!(s16)guest_call(c, fcl, 4, a)) {
                for (i = 1; i <= n; i++) {
                    a[0] = gd;
                    a[1] = i;
                    a[2] = '****';
                    a[3] = kw;
                    a[4] = it;
                    if ((s16)guest_call(c, fnth, 5, a)) continue;
                    if (ld32(it) == 'furl') {
                        a[0] = it;
                        a[1] = 'alis';
                        a[2] = t2;
                        if (!(s16)guest_call(c, fco, 3, a)) {
                            a[0] = it;
                            guest_call(c, fdis, 1, a);
                            ad_copy(it, t2);
                        }
                    }
                    a[0] = lst;
                    a[1] = 0;
                    a[2] = it;
                    guest_call(c, fput, 3, a);
                    a[0] = it;
                    guest_call(c, fdis, 1, a);
                }
                a[0] = gd;
                guest_call(c, fdis, 1, a);
                ad_copy(gd, lst);
            }
        }
    }
    if (ae_trace_on()) fprintf(stderr, "[aen] documents as %.4s\n", FCC(ld32(gd)));
    guest_scratch_release(m);
}

/* Main thread, at the guest's event pull: run the pending event through the guest AE manager. */
void aen_dispatch(cpu_t *c) {
    static int busy;
    static u32 f[10];
    static const char *nm[10] = {"_AECreateDesc", "_AECreateAppleEvent", "_AEUnflattenDesc", "_AEPutParamDesc",
        "_AESendMessage", "_AECountItems", "_AEGetNthDesc", "_AESizeOfFlattenedDesc", "_AEFlattenDesc",
        "_AEDisposeDesc"};
    aen_t *x = g_current_event;
    u32 m, psn, tgt, gev, grep, gd, tmp;
    ga_t a[6];
    u32 i;
    int k, err;
    if (!x || x->done || x->picked || busy || !pthread_main_np() || (x->launch && g_launchdocs)) return;
    /* an event that came while the app was starting waits for its first high-level event (the oapp, or the launch
       documents' odoc), as in 10.6, where it waited in the app's queue: dispatched before, the app had no handler
       for it yet (iWeb answered Send to iWeb's 'iWbc'/'bFi:' with -1708 and later made a new site instead of the
       blog entry). At most 30 s after start-up. PPCX_NO_AEHOLD=1: at once. */
    if (!g_first_hle && !x->launch && !getenv("PPCX_NO_AEHOLD") && time(0) - g_aen_t0 < 30) {
        static int said;
        if (!said++ && ae_trace_on())
            fprintf(stderr, "[aen] %.4s/%.4s held until the app's first event\n", FCC(x->cls), FCC(x->id));
        return;
    }
    busy = 1;
    x->picked = 1;
    if (ae_trace_on()) fprintf(stderr, "[aen] dispatching %.4s/%.4s in the guest\n", FCC(x->cls), FCC(x->id));
    for (k = 0; k < 10; k++)
        if (!f[k] && !(f[k] = guest_sym("AE", nm[k]))) {
            x->err = -1708;
            goto done;
        }
    m = guest_scratch_mark();
    psn = guest_scratch(8);
    tgt = guest_scratch(ADSZ);
    gev = guest_scratch(ADSZ);
    grep = guest_scratch(ADSZ);
    gd = guest_scratch(ADSZ);
    tmp = guest_scratch(8);
    /* kCurrentProcess */
    st32(psn, 0);
    st32(psn + 4, 2);
    a[0] = 'psn ';
    a[1] = psn;
    a[2] = 8;
    a[3] = tgt;
    if ((err = (s16)guest_call(c, f[0], 4, a))) {
        x->err = err;
        goto out;
    }
    a[0] = x->cls;
    a[1] = x->id;
    a[2] = tgt;
    a[3] = (u32)-1;
    a[4] = 0;
    a[5] = gev;
    /* a queued reply ('aevt'/'ansr') keeps its return and transaction IDs: the guest matches it to its request */
    if (x->hasrt && x->cls == 'aevt' && x->id == 'ansr') {
        a[3] = (u32)(int)x->rtid;
        a[4] = (u32)x->tran;
    }
    err = (s16)guest_call(c, f[1], 6, a);
    a[0] = tgt;
    guest_call(c, f[9], 1, a);
    if (err) {
        x->err = err;
        goto out;
    }
    for (k = 0; k < x->np; k++) {
        ga_t gb = x->len[k] <= 0x10000 ? guest_scratch(x->len[k]) : mem_alloc(0, x->len[k], MEM_ANYWHERE);
        if (!gb) continue;
        mem_copyout(gb, x->d[k], x->len[k]);
        a[0] = gb;
        a[1] = gd;
        if (!(s16)guest_call(c, f[2], 2, a)) {
            if (x->cls == 'aevt' && (x->id == 'odoc' || x->id == 'pdoc') && x->kw[k] == '----' &&
                !getenv("PPCX_AE_FURL"))
                furl_to_alias(c, gd);
            a[0] = gev;
            a[1] = x->kw[k];
            a[2] = gd;
            guest_call(c, f[3], 3, a);
            a[0] = gd;
            guest_call(c, f[9], 1, a);
        }
        if (x->len[k] > 0x10000) mem_free(gb, x->len[k]);
    }
    /* always wait for the handler (kAEWaitReply), as AEProcessAppleEvent would: a handler given a null
       reply descriptor may crash (TextWrangler's odoc) */
    a[0] = gev;
    a[1] = grep;
    a[2] = 0x3 /* kAEWaitReply */ | 0x20 /* kAECanInteract */;
    a[3] = 7200;
    x->err = (s16)guest_call(c, f[4], 4, a);
    if (ae_trace_on()) fprintf(stderr, "[aen] guest AESendMessage -> %d\n", x->err);
    if (ld32(grep)) {
        a[0] = grep;
        a[1] = tmp;
        if (!(s16)guest_call(c, f[5], 2, a)) {
            u32 n = (u32)ldl(tmp);
            for (i = 1; i <= n && x->nr < AEN_MAXP; i++) {
                u32 kw = guest_scratch(4);
                ga_t fs;
                u32 got = guest_scratch(8);
                ga_t gb;
                a[0] = grep;
                a[1] = i;
                a[2] = '****';
                a[3] = kw;
                a[4] = gd;
                if ((s16)guest_call(c, f[6], 5, a)) continue;
                a[0] = gd;
                fs = guest_call(c, f[7], 1, a);
                if ((int)fs > 0 && fs < (16u << 20) && (gb = mem_alloc(0, fs, MEM_ANYWHERE))) {
                    a[0] = gd;
                    a[1] = gb;
                    a[2] = gint(fs);
                    a[3] = got;
                    if (!(s16)guest_call(c, f[8], 4, a) && (x->rd[x->nr] = malloc((size_t)ldl(got)))) {
                        mem_copyin(x->rd[x->nr], gb, (u32)ldl(got));
                        x->rkw[x->nr] = ld32(kw);
                        x->rlen[x->nr] = (u32)ldl(got);
                        x->nr++;
                    }
                    mem_free(gb, fs);
                }
                a[0] = gd;
                guest_call(c, f[9], 1, a);
            }
        }
        a[0] = grep;
        guest_call(c, f[9], 1, a);
    }
    a[0] = gev;
    guest_call(c, f[9], 1, a);
out:
    guest_scratch_release(m);
done:
    pthread_mutex_lock(&g_aen_lock);
    x->done = 1;
    if (g_current_event == x) g_current_event = 0;
    pthread_cond_broadcast(&g_aen_cond);
    pthread_mutex_unlock(&g_aen_lock);
    busy = 0;
}

int aen_pending(void) {
    aen_t *x = g_current_event;
    return x && !x->done && !x->picked && !(x->launch && g_launchdocs);
}

/* At start-up (make_foreground): the native port and its receive thread. */
void aen_start(void) {
    static int done;
    mach_port_t port;
    pthread_t t;
    if (!__sync_bool_compare_and_swap(&done, 0, 1)) return;
    if (!getenv("PPCX_NO_LAUNCHDOCS") && ((getenv("OAH_OPEN_DOCS") && *getenv("OAH_OPEN_DOCS")) ||
                                             (getenv("OAH_PRINT_DOCS") && *getenv("OAH_PRINT_DOCS"))))
        g_launchdocs = 1;
    if (getenv("PPCX_NO_AENATIVE") || !native_ae_load()) return;
    if (!(port = N.regport())) {
        fprintf(stderr, "ppcx: no native Apple Event port\n");
        return;
    }
    g_aen_running = 1;
    g_aen_t0 = time(0);
    pthread_create(&t, 0, aen_thread, (void *)(uintptr_t)port);
    pthread_detach(t);
    if (ae_trace_on()) fprintf(stderr, "[aen] receiving native Apple Events on port 0x%x\n", port);
}

/* AESendMessage(event, reply, mode, timeout) to this process by its PSN, pid or signature: 10.6's AE manager
   finds the port of a process from coreservicesd (AECSD_LookupAppleEventPortBy...), which no process here
   reaches, and the send failed with procNotFound (-600). TextWrangler sends itself its menu commands (Close,
   Copy, its Preferences) and every one put up an alert. Addressed to kCurrentProcess instead, the event is
   dispatched straight to the app's handler, as a self-send. PPCX_NO_AESELF=1 disables. */
int ae_self_on(void) {
    return !getenv("PPCX_NO_AESELF");
}

/* ---- guest <-> native descriptors, walked item by item: flattened descriptors keep their data as stored, and the
   guest's numbers, type codes and UTF-16 are big-endian (a Get Data's property 'sdsk' reached the Finder as 'ksds')
   ---- */
static struct {
    int (*cnt)(const naed_t *, long *);
    int (*nth)(const naed_t *, long, u32, u32 *, naed_t *);
    int (*mk)(u32, const void *, long, naed_t *);
    int (*mklist)(const void *, long, int, naed_t *);
    int (*put)(naed_t *, long, const naed_t *);
    int (*coerce)(const naed_t *, u32, naed_t *);
    long (*dsize)(const naed_t *);
    int (*data)(const naed_t *, void *, long);
    int (*mkae)(u32, u32, const naed_t *, short, int, naed_t *);
    int (*getattr)(const naed_t *, u32, u32, u32 *, void *, long, long *);
    int (*getattrd)(const naed_t *, u32, u32, naed_t *);
} X;

static int native_ae_extra_load(void) {
    static int ok = -1;
    if (ok >= 0) return ok;
    *(void **)&X.cnt = dlsym(RTLD_DEFAULT, "AECountItems");
    *(void **)&X.nth = dlsym(RTLD_DEFAULT, "AEGetNthDesc");
    *(void **)&X.mk = dlsym(RTLD_DEFAULT, "AECreateDesc");
    *(void **)&X.mklist = dlsym(RTLD_DEFAULT, "AECreateList");
    *(void **)&X.put = dlsym(RTLD_DEFAULT, "AEPutDesc");
    *(void **)&X.coerce = dlsym(RTLD_DEFAULT, "AECoerceDesc");
    *(void **)&X.dsize = dlsym(RTLD_DEFAULT, "AEGetDescDataSize");
    *(void **)&X.data = dlsym(RTLD_DEFAULT, "AEGetDescData");
    *(void **)&X.mkae = dlsym(RTLD_DEFAULT, "AECreateAppleEvent");
    *(void **)&X.getattr = dlsym(RTLD_DEFAULT, "AEGetAttributePtr");
    *(void **)&X.getattrd = dlsym(RTLD_DEFAULT, "AEGetAttributeDesc");
    return ok = X.cnt && X.nth && X.mk && X.mklist && X.put && X.coerce && X.dsize && X.data && X.mkae && X.getattr &&
                X.getattrd;
}

/* the data of a leaf descriptor of this type, swapped in place (both ways) */
static void ae_swap(u32 t, u8 *d, long n) {
    long k;
    int w = 0;
    switch (t) {
    case 'shor':
    case 'ushr':
    case 'utxt':
    case 'ut16':
    case 'QDpt':
    case 'qdrt':
    case 'cRGB': w = 2; break;
    case 'long':
    case 'magn':
    case 'sing':
    case 'type':
    case 'enum':
    case 'keyw':
    case 'prop':
    case 'sign':
    case 'kpid':
    case 'psn ':
    case 'ulng':
    case 'lfxd':
    case 'sf  ':
    /* (abso: "every", "last" of an object specifier, a four-character code) */
    case 'abso':
    case 'fixd': w = 4; break;
    case 'doub':
    case 'comp':
    case 'ucom':
    case 'exte':
    case 'ldt ': w = 8; break;
    }
    if (!w) return;
    for (k = 0; k + w <= n; k += w) {
        int i;
        for (i = 0; i < w / 2; i++) {
            u8 x = d[k + i];
            d[k + i] = d[k + w - 1 - i];
            d[k + w - 1 - i] = x;
        }
    }
}

/* guest: CountItems, GetNthDesc, CreateDesc, CreateList, PutKeyDesc, PutDesc, CoerceDesc, DataSize, Data,
 * CreateAppleEvent, GetAttributePtr, Dispose, GetAttributeDesc */
static u32 g_guest_ae_fns[16];

static int guest_ae_load(void) {
    static const char *nm[13] = {"_AECountItems", "_AEGetNthDesc", "_AECreateDesc", "_AECreateList", "_AEPutParamDesc",
        "_AEPutDesc", "_AECoerceDesc", "_AEGetDescDataSize", "_AEGetDescData", "_AECreateAppleEvent",
        "_AEGetAttributePtr", "_AEDisposeDesc", "_AEGetAttributeDesc"};
    int k;
    for (k = 0; k < 13; k++)
        if (!g_guest_ae_fns[k] && !(g_guest_ae_fns[k] = guest_sym("AE", nm[k]))) {
            if (ae_trace_on()) fprintf(stderr, "[ae] guest %s missing\n", nm[k]);
            return 0;
        }
    return 1;
}

#define GC(k, n) guest_call(c, g_guest_ae_fns[k], n, a)

/* guest descriptor gd (address of an AEDesc) -> native *out; 0 if done */
static int guest_desc_to_native(cpu_t *c, u32 gd, naed_t *out, int depth) {
    ga_t a[6];
    u32 m = guest_scratch_mark(), cnt = guest_scratch(8), kw = guest_scratch(4), it = guest_scratch(ADSZ), t = ld32(gd);
    int err = 0;
    out->descriptorType = 0;
    out->dataHandle = 0;
    a[0] = gd;
    a[1] = cnt;
    if (depth < 32 && t != 'aevt' && !(s16)GC(0, 2) &&
        (t == 'list' || t == 'reco' || t == 'obj ' || t == 'rang' || t == 'logi' || t == 'cmpd' || t == 'whos')) {
        long n = (long)(u32)ldl(cnt), i;
        int isrec = t != 'list';
        naed_t l = {0, 0};
        if ((err = X.mklist(0, 0, isrec, &l))) goto out;
        for (i = 1; i <= n && !err; i++) {
            naed_t ni;
            a[0] = gd;
            a[1] = ga_of(i);
            a[2] = '****';
            a[3] = kw;
            a[4] = it;
            if ((err = (s16)GC(1, 5))) break;
            if (!(err = guest_desc_to_native(c, it, &ni, depth + 1))) {
                err = isrec ? N.putp(&l, ld32(kw), &ni) : X.put(&l, i, &ni);
                N.disp(&ni);
            }
            a[0] = it;
            GC(11, 1);
        }
        if (!err && t != 'list' && t != 'reco') {
            naed_t co = {0, 0};
            if (!(err = X.coerce(&l, t, &co))) {
                N.disp(&l);
                l = co;
            }
        }
        if (err)
            N.disp(&l);
        else
            *out = l;
    } else {
        long n;
        u8 *b;
        a[0] = gd;
        n = (long)(s32)GC(7, 1);
        if (n < 0 || n > (64 << 20) || !(b = malloc(n ? (size_t)n : 1))) {
            err = -108;
            goto out;
        }
        if (n) {
            ga_t gb = mem_alloc(0, ga_of(n), MEM_ANYWHERE);
            if (!gb) {
                free(b);
                err = -108;
                goto out;
            }
            a[0] = gd;
            a[1] = gb;
            a[2] = gint((u32)n);
            GC(8, 3);
            mem_copyin(b, gb, (u32)n);
            mem_free(gb, ga_of(n));
        }
        ae_swap(t, b, n);
        if ((t == 'fsrf' && n == 80) || (t == 'fss ' && n == 70))
            if (!getenv("PPCX_AE_RAWFSREF")) {
                /* An FSRef means something only to the File Manager that made it (its volume reference number is the
                   sending process's own: in SimCity 4's APlayer the game's music files' FSRefs were on no volume, every
                   'POpn' failed with nsvErr and no music played in a city). It goes as a file URL, made from the path
                   the sender's File Manager gives it; the receiver's coerces it back to an FSRef of its own. */
                /* (an FSSpec, 'fss ', likewise: made into an FSRef first) */
                static u32 fmp, fsp;
                u32 gp = 0, gr = 0, gs = 0;
                char path[1024];
                int ok = 1;
                if (!fmp) fmp = guest_sym("CarbonCore", "_FSRefMakePath");
                if (!fsp) fsp = guest_sym("CarbonCore", "_FSpMakeFSRef");
                if (fmp && (gr = (u32)mem_alloc(0, 80, MEM_LOW)) && (gp = (u32)mem_alloc(0, sizeof path, MEM_LOW))) {
                    ga_t a2[3];
                    if (t == 'fss ') {
                        ok = 0;
                        if (fsp && (gs = (u32)mem_alloc(0, 80, MEM_LOW))) {
                            mem_copyout(gs, b, 70);
                            a2[0] = gs;
                            a2[1] = gr;
                            ok = !(s16)guest_call(c, fsp, 2, a2);
                            mem_free(gs, 80);
                        }
                    } else
                        mem_copyout(gr, b, 80);
                    a2[0] = gr;
                    a2[1] = gp;
                    a2[2] = sizeof path - 1;
                    if (ok && !(s16)guest_call(c, fmp, 3, a2)) {
                        CFURLRef u;
                        CFStringRef us;
                        char ub[2048];
                        mem_copyin(path, gp, sizeof path - 1);
                        path[sizeof path - 1] = 0;
                        u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)path, (CFIndex)strlen(path), 0);
                        us = u ? CFURLGetString(u) : 0;
                        if (us && CFStringGetCString(us, ub, sizeof ub, kCFStringEncodingUTF8)) {
                            if (ae_trace_on())
                                fprintf(stderr, "[ae] %s parameter sent as a file URL: %s\n",
                                    t == 'fss ' ? "FSSpec" : "FSRef", ub);
                            free(b);
                            b = 0;
                            err = X.mk('furl', ub, (long)strlen(ub), out);
                        }
                        if (u) CFRelease(u);
                    }
                }
                if (gr) mem_free(gr, 80);
                if (gp) mem_free(gp, sizeof path);
                if (!b) goto out;
            }
        err = X.mk(t, b, n, out);
        free(b);
    }
out:
    guest_scratch_release(m);
    return err;
}

/* native *nd -> a new guest descriptor at gd; 0 if done */
static int native_desc_to_guest(cpu_t *c, const naed_t *nd, u32 gd, int depth) {
    ga_t a[6];
    u32 m = guest_scratch_mark(), t = nd->descriptorType;
    long cnt = 0;
    int err = 0;
    st32(gd, 'null');
    stp(gd + 4, 0);
    if (depth < 32 && t != 'aevt' && !X.cnt(nd, &cnt) &&
        (t == 'list' || t == 'reco' || t == 'obj ' || t == 'rang' || t == 'logi' || t == 'cmpd' || t == 'whos')) {
        int isrec = t != 'list';
        long i;
        u32 l = guest_scratch(ADSZ), it = guest_scratch(ADSZ);
        a[0] = 0;
        a[1] = 0;
        a[2] = (u32)isrec;
        a[3] = l;
        if ((err = (s16)GC(3, 4))) goto out;
        for (i = 1; i <= cnt && !err; i++) {
            naed_t ni = {0, 0};
            u32 kw = 0;
            if ((err = X.nth(nd, i, '****', &kw, &ni))) break;
            if (!(err = native_desc_to_guest(c, &ni, it, depth + 1))) {
                a[0] = l;
                if (isrec) {
                    a[1] = kw;
                    a[2] = it;
                    err = (s16)GC(4, 3);
                } else {
                    a[1] = ga_of(i);
                    a[2] = it;
                    err = (s16)GC(5, 3);
                }
                a[0] = it;
                GC(11, 1);
            }
            N.disp(&ni);
        }
        if (!err && t != 'list' && t != 'reco') {
            a[0] = l;
            a[1] = t;
            a[2] = gd;
            if (!(err = (s16)GC(6, 3))) {
                a[0] = l;
                GC(11, 1);
            }
        } else if (!err) {
            ad_copy(gd, l);
        }
    } else {
        long n = X.dsize(nd);
        u8 *b;
        ga_t gb = 0;
        if (n < 0 || n > (64 << 20) || !(b = malloc(n ? (size_t)n : 1))) {
            err = -108;
            goto out;
        }
        if (n) X.data(nd, b, n);
        ae_swap(t, b, n);
        if (n && !(gb = mem_alloc(0, ga_of(n), MEM_ANYWHERE))) {
            free(b);
            err = -108;
            goto out;
        }
        if (n) mem_copyout(gb, b, (u32)n);
        a[0] = t;
        a[1] = gb;
        a[2] = gint((u32)n);
        a[3] = gd;
        err = (s16)GC(2, 4);
        if (gb) mem_free(gb, ga_of(n));
        free(b);
    }
out:
    guest_scratch_release(m);
    return err;
}

/* AESendMessage(ev, reply, mode, timeout) of a guest event to another process, natively: the event rebuilt here
   (class, id, target, return and transaction IDs, parameters), sent; the reply's parameters (when waited for)
   put into a new guest reply event. -9999: not done (left to the guest). */
static int ae_forward(cpu_t *c, ga_t ev, ga_t reply, u32 mode, s32 timeout) {
    ga_t a[8];
    u32 m, tp = guest_scratch_mark(), sz, buf, ad, cnt, kw, it;
    u32 cl = 0, id = 0;
    short rt = -1;
    int tr = 0, err, finder = 0;
    long n, i;
    naed_t nev = {0, 0}, nrep = {0, 0}, naddr = {0, 0};
    if ((!N.decode && !native_ae_load()) || !native_ae_extra_load() || !guest_ae_load()) {
        if (ae_trace_on()) fprintf(stderr, "[ae] forward: load %d %d\n", !!N.decode, native_ae_extra_load());
        return -9999;
    }
    m = tp;
    sz = guest_scratch(8);
    buf = guest_scratch(8);
    ad = guest_scratch(ADSZ);
    cnt = guest_scratch(8);
    kw = guest_scratch(4);
    it = guest_scratch(ADSZ);
    a[0] = ev;
    a[1] = 'evcl';
    a[2] = 'type';
    a[3] = sz;
    a[4] = buf;
    a[5] = 4;
    a[6] = sz;
    GC(10, 7);
    cl = ld32(buf);
    a[0] = ev;
    a[1] = 'evid';
    a[2] = 'type';
    a[3] = sz;
    a[4] = buf;
    a[5] = 4;
    a[6] = sz;
    GC(10, 7);
    id = ld32(buf);
    a[0] = ev;
    a[1] = 'rtid';
    a[2] = 'shor';
    a[3] = sz;
    a[4] = buf;
    a[5] = 2;
    a[6] = sz;
    if (!(s16)GC(10, 7)) rt = (short)ld16(buf);
    a[0] = ev;
    a[1] = 'tran';
    a[2] = 'long';
    a[3] = sz;
    a[4] = buf;
    a[5] = 4;
    a[6] = sz;
    if (!(s16)GC(10, 7)) tr = (int)ld32(buf);
    a[0] = ev;
    a[1] = 'addr';
    a[2] = '****';
    a[3] = ad;
    if ((err = (s16)GC(12, 4)) || (err = guest_desc_to_native(c, ad, &naddr, 0))) {
        if (ae_trace_on()) fprintf(stderr, "[ae] forward: address %d\n", err);
        guest_scratch_release(m);
        return -9999;
    }
    a[0] = ad;
    GC(11, 1);
    { /* the target: the Finder ('sign' MACS, or its bundle ID)? */
        int (*gdd)(const naed_t *, void *, long) =
            (int (*)(const naed_t *, void *, long))dlsym(RTLD_DEFAULT, "AEGetDescData");
        char tb[64] = "";
        u32 sg = 0;
        int ichat = 0, itunes = 0;
        if (gdd && naddr.descriptorType == 'sign' && !gdd(&naddr, &sg, 4)) {
            finder = sg == 'MACS' || sg == 0x5343414d /* (swapped) */;
            ichat = sg == 'fez!' || sg == 0x217a6566;
            itunes = sg == 'hook' || sg == 0x6b6f6f68;
        } else if (gdd && naddr.descriptorType == 'bund' && !gdd(&naddr, tb, sizeof tb - 1)) {
            finder = !strncasecmp(tb, "com.apple.finder", 16);
            ichat = !strcasecmp(tb, "com.apple.iChat");
            itunes = !strcasecmp(tb, "com.apple.iTunes");
        }
        /* iTunes (hook, com.apple.iTunes) is gone; Music kept its scripting: its events go there (svc.c finds Music
           for iTunes). PPCX_NO_ITUNESMAP=1: as before. */
        if (itunes && !getenv("PPCX_NO_ITUNESMAP")) {
            int (*mk)(u32, const void *, long, naed_t *) =
                (int (*)(u32, const void *, long, naed_t *))dlsym(RTLD_DEFAULT, "AECreateDesc");
            naed_t nb = {0, 0};
            static const char mus[] = "com.apple.Music";
            if (mk && !mk('bund', mus, (long)strlen(mus), &nb)) {
                N.disp(&naddr);
                naddr = nb;
                if (ae_trace_on()) fprintf(stderr, "[ae] forward: iTunes' event goes to Music\n");
            }
        }
        /* iChat (signature fez!, com.apple.iChat) is gone; Messages is its successor and kept its scripting codes
           (send ichtsend, account icsv - iChat's service -, participant pres - iChat's buddy -, login, logout):
           events for iChat go to Messages. PPCX_NO_ICHATMAP=1: as before. */
        if (ichat && !getenv("PPCX_NO_ICHATMAP")) {
            int (*mk)(u32, const void *, long, naed_t *) =
                (int (*)(u32, const void *, long, naed_t *))dlsym(RTLD_DEFAULT, "AECreateDesc");
            naed_t nb = {0, 0};
            static const char msgs[] = "com.apple.MobileSMS";
            if (mk && !mk('bund', msgs, (long)strlen(msgs), &nb)) {
                N.disp(&naddr);
                naddr = nb;
                if (ae_trace_on()) fprintf(stderr, "[ae] forward: iChat's event goes to Messages\n");
            }
        }
    }
    err = X.mkae(cl, id, &naddr, rt, tr, &nev);
    N.disp(&naddr);
    if (err) {
        if (ae_trace_on()) fprintf(stderr, "[ae] forward: AECreateAppleEvent %d\n", err);
        guest_scratch_release(m);
        return -9999;
    }
    a[0] = ev;
    a[1] = cnt;
    n = (s16)GC(0, 2) ? 0 : (long)(u32)ldl(cnt);
    for (i = 1; i <= n; i++) {
        naed_t np;
        a[0] = ev;
        a[1] = ga_of(i);
        a[2] = '****';
        a[3] = kw;
        a[4] = it;
        if ((s16)GC(1, 5)) continue;
        if (!guest_desc_to_native(c, it, &np, 0)) {
            N.putp(&nev, ld32(kw), &np);
            N.disp(&np);
        }
        a[0] = it;
        GC(11, 1);
    }
    /* An open-documents event to the Finder naming only PowerPC applications: this Mac's Finder would say "You can't
       open the application ... because PowerPC applications are no longer supported" (Kid Pix Deluxe 4's disc
       starter has the Finder open its installer, Kid_Pix_4). They are started here under the translator instead,
       as ls.c does for LaunchApplication and LSOpen, and the event is answered as sent. PPCX_NO_FINDERPPC=1: as before.
     */
    if (finder && cl == 'aevt' && id == 'odoc' && !getenv("PPCX_NO_FINDERPPC")) {
        int ls_open_ppc_path(const char *), ls_is_ppc_app(const char *);
        int (*nthp)(const naed_t *, long, u32, u32 *, u32 *, void *, long, long *) =
            (int (*)(const naed_t *, long, u32, u32 *, u32 *, void *, long, long *))dlsym(RTLD_DEFAULT, "AEGetNthPtr");
        naed_t lst = {0, 0};
        long k, nl = 0;
        int apps = 0, other = 0;
        static char paths[16][1024];
        if (nthp && !N.getp(&nev, '----', 'list', &lst)) {
            N.count(&lst, &nl);
            for (k = 1; k <= nl; k++) {
                u32 k2 = 0, ty = 0;
                char ub[2048];
                long sz = 0;
                CFURLRef u;
                if (k > 16 || nthp(&lst, k, 'furl', &k2, &ty, ub, sizeof ub - 1, &sz) || sz <= 0) {
                    other++;
                    continue;
                }
                ub[sz] = 0;
                if ((u = CFURLCreateWithBytes(NULL, (const UInt8 *)ub, sz, kCFStringEncodingUTF8, NULL))) {
                    if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)paths[apps], sizeof paths[0]) &&
                        ls_is_ppc_app(paths[apps]))
                        apps++;
                    else
                        other++;
                    CFRelease(u);
                } else
                    other++;
            }
            N.disp(&lst);
        }
        if (apps && !other) {
            for (k = 0; k < apps; k++) {
                int r = ls_open_ppc_path(paths[k]);
                if (ae_trace_on() || getenv("PPCX_LSTRACE"))
                    fprintf(stderr, "[ae] odoc to the Finder: PowerPC application %s -> %s\n", paths[k],
                        r ? "started here" : "not started");
            }
            N.disp(&nev);
            if (reply && mem_mapped(reply, ADSZ)) {
                st32(reply, 'null');
                stp(reply + 4, 0);
            }
            guest_scratch_release(m);
            return 0;
        }
    }
    /* "Update this item" (fndr fupd) to the Finder from a program run as root: this Mac's Finder, which is the user's,
       asked for an administrator's password for it ("Finder wants to make changes") and the sender waited, for each
       application that Adobe CS4's installer registers. The Finder sees changed files by itself now: answered as done.
       PPCX_FINDERUPD=1: sent, as before. */
    if (finder && cl == 'fndr' && id == 'fupd' && !geteuid() && !getenv("PPCX_FINDERUPD")) {
        if (ae_trace_on()) fprintf(stderr, "[ae] update event to the Finder from root: not sent\n");
        N.disp(&nev);
        if (reply && mem_mapped(reply, ADSZ)) {
            st32(reply, 'null');
            stp(reply + 4, 0);
        }
        guest_scratch_release(m);
        return 0;
    }
    if (ae_trace_on()) { /* the event as built here */
        int (*pr)(const naed_t *, char ***) =
            (int (*)(const naed_t *, char ***))dlsym(RTLD_DEFAULT, "AEPrintDescToHandle");
        char **h = 0;
        if (pr && !pr(&nev, &h) && h && *h) fprintf(stderr, "[ae] forward: %s\n", *h);
    }
    {
        int tries = 0;
    resend:
        if ((mode & 3) == 3 /* kAEWaitReply */ && g_aen_running && !getenv("PPCX_AE_NATIVEWAIT")) {
            short rid = 0;
            u32 t0;
            long s0;
            struct timespec ts;
            double secs;
            naed_t none = {0, 0};
            N.geta(&nev, 'rtid', 'shor', &t0, &rid, 2, &s0);
            pthread_mutex_lock(&g_forward_lock);
            while (g_forward.active) pthread_cond_wait(&g_forward_cond, &g_forward_lock); /* (one at a time) */
            g_forward.active = 1;
            g_forward.got = 0;
            g_forward.rtid = rid;
            g_forward.rep = none;
            pthread_mutex_unlock(&g_forward_lock);
            err = N.send(&nev, &none, (int)((mode & ~3u) | 2 /* kAEQueueReply */), (long)timeout);
            if (none.descriptorType) N.disp(&none);
            /* timeout in ticks: kAEDefaultTimeout (-1) about a minute, kNoTimeOut (-2) held to five */
            secs = timeout == -1 ? 60 : timeout == -2 || timeout <= 0 ? 300 : timeout / 60.0;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)secs;
            ts.tv_nsec += (long)((secs - (time_t)secs) * 1e9);
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_mutex_lock(&g_forward_lock);
            while (!err && !g_forward.got)
                if (pthread_cond_timedwait(&g_forward_cond, &g_forward_lock, &ts)) break;
            /* errAETimeout */
            if (g_forward.got)
                nrep = g_forward.rep;
            else if (!err)
                err = -1712;
            g_forward.active = 0;
            g_forward.got = 0;
            g_forward.rep = none;
            pthread_cond_broadcast(&g_forward_cond);
            pthread_mutex_unlock(&g_forward_lock);
        } else
            err = N.send(&nev, &nrep, (int)mode, (long)timeout);
        /* -1743 (errAEEventNotPermitted) for the first event to an application: macOS 10.14 and later want the
           sender to ask for Automation consent (AEDeterminePermissionToAutomateTarget), which osascript does and
           a 10.5 AppleScript never did. On the macOS 27.2 VM, "tell application "Finder" to get class of startup
           disk" failed so (from an ssh session; later events passed). Asked once (with the prompt if one is
           needed) and sent again. PPCX_NO_AEPERM=1: as before. */
        if (!tries++ && !getenv("PPCX_NO_AEPERM")) {
            int ne = err;
            long one = 0;
            if (!ne && nrep.descriptorType) {
                int (*gp)(const naed_t *, u32, u32, u32 *, void *, long, long *) = (int (*)(
                    const naed_t *, u32, u32, u32 *, void *, long, long *))dlsym(RTLD_DEFAULT, "AEGetParamPtr");
                u32 t3 = 0;
                int v = 0;
                if (gp && !gp(&nrep, 'errn', 'long', &t3, &v, 4, &one)) ne = v;
            }
            if (ne == -1743) {
                int (*perm)(const naed_t *, u32, u32, unsigned char) = (int (*)(const naed_t *, u32, u32,
                    unsigned char))dlsym(RTLD_DEFAULT, "AEDeterminePermissionToAutomateTarget");
                int (*ga)(const naed_t *, u32, u32, naed_t *) =
                    (int (*)(const naed_t *, u32, u32, naed_t *))dlsym(RTLD_DEFAULT, "AEGetAttributeDesc");
                naed_t ta = {0, 0};
                int pe = -1;
                if (perm && ga && !ga(&nev, 'addr', '****', &ta)) {
                    pe = perm(&ta, cl, id, 1);
                    N.disp(&ta);
                }
                if (ae_trace_on())
                    fprintf(stderr, "[ae] forward '%.4s'/'%.4s': not permitted; Automation consent -> %d\n", FCC(cl),
                        FCC(id), pe);
                if (!pe) {
                    if (nrep.descriptorType) N.disp(&nrep);
                    nrep.descriptorType = 0;
                    nrep.dataHandle = 0;
                    goto resend;
                }
            }
        }
    }
    if (ae_trace_on()) {
        long rn = 0, q;
        X.cnt(&nrep, &rn);
        fprintf(stderr, "[ae] forward '%.4s'/'%.4s': %ld parameters out, send %d, reply type '%.4s' with %ld:", FCC(cl),
            FCC(id), n, err, FCC(nrep.descriptorType), rn);
        for (q = 1; q <= rn; q++) {
            naed_t np = {0, 0};
            u32 k2 = 0;
            if (!X.nth(&nrep, q, '****', &k2, &np)) {
                int v = 0;
                if (np.descriptorType == 'long') X.data(&np, &v, 4);
                fprintf(stderr, " '%.4s'='%.4s' (%d)", FCC(k2), FCC(np.descriptorType), v);
                N.disp(&np);
            }
        }
        fprintf(stderr, "\n");
    }
    N.disp(&nev);
    if (reply && mem_mapped(reply, ADSZ)) {
        st32(reply, 'null');
        stp(reply + 4, 0);
        if (!err && nrep.descriptorType && nrep.descriptorType != 'null') {
            long rn = 0;
            u32 sadr = guest_scratch(8), sig = guest_scratch(4);
            /* a reply event of the guest's own (addressed to itself), its parameters from the native reply */
            /* kCurrentProcess */
            st32(sig, 0);
            st32(sadr, 0);
            st32(sadr + 4, 2);
            a[0] = 'psn ';
            a[1] = sadr;
            a[2] = 8;
            a[3] = ad;
            if (!(s16)GC(2, 4)) {
                a[0] = 'aevt';
                a[1] = 'ansr';
                a[2] = ad;
                a[3] = (u32)(int)rt;
                a[4] = (u32)tr;
                a[5] = reply;
                if (!(s16)GC(9, 6)) {
                    X.cnt(&nrep, &rn);
                    for (i = 1; i <= rn; i++) {
                        naed_t np = {0, 0};
                        u32 k2 = 0;
                        if (X.nth(&nrep, i, '****', &k2, &np)) continue;
                        if (!native_desc_to_guest(c, &np, it, 0)) {
                            a[0] = reply;
                            a[1] = k2;
                            a[2] = it;
                            GC(4, 3);
                            a[0] = it;
                            GC(11, 1);
                        }
                        N.disp(&np);
                    }
                }
                a[0] = ad;
                GC(11, 1);
            }
        }
    }
    if (nrep.descriptorType) N.disp(&nrep);
    guest_scratch_release(m);
    return err;
}

/* Before the guest's AESendMessage(event, reply, mode, timeout): an event to the program itself, however it is
   addressed (PSN, process ID, signature), gets the address kCurrentProcess, which the guest's AE manager delivers
   without a server; one to another program is sent by this Mac's AE manager (ae_forward). */
void ae_fix_sendmessage(cpu_t *c) {
    static u32 fget, fsize, fdata, fdisp, fput, fcur, finfo;
    ga_t ev = ga_of(c->gpr[3]);
    u32 m, desc, buf, psn, info;
    ga_t a[8];
    u32 type;
    ga_t n;
    u32 self = 0;
    if (!ev) return;
    if (!fget) {
        fget = guest_sym("AE", "_AEGetAttributeDesc");
        fsize = guest_sym("AE", "_AEGetDescDataSize");
        fdata = guest_sym("AE", "_AEGetDescData");
        fdisp = guest_sym("AE", "_AEDisposeDesc");
        fput = guest_sym("AE", "_AEPutAttributePtr");
        fcur = guest_sym("HIServices", "_GetCurrentProcess");
        finfo = guest_sym("HIServices", "_GetProcessInformation");
    }
    if (!fget || !fsize || !fdata || !fdisp || !fput || !fcur) return;
    m = guest_scratch_mark();
    desc = guest_scratch(ADSZ);
    buf = guest_scratch(16);
    psn = guest_scratch(8);
    info = guest_scratch(80);
    a[0] = ev;
    a[1] = 0x61646472 /* 'addr' */;
    a[2] = 0x2a2a2a2a /* typeWildCard */;
    a[3] = desc;
    if (guest_call(c, fget, 4, a)) {
        guest_scratch_release(m);
        return;
    }
    type = ld32(desc);
    a[0] = desc;
    n = guest_call(c, fsize, 1, a);
    if (n <= 16) {
        a[0] = desc;
        a[1] = buf;
        a[2] = n;
        guest_call(c, fdata, 3, a);
    }
    a[0] = psn;
    if (n <= 16 && !guest_call(c, fcur, 1, a)) {
        if (type == 0x70736e20 /* 'psn ' */ && n == 8)
            self = !(ld32(buf) == 0 && ld32(buf + 4) == 2) && ld32(buf) == ld32(psn) && ld32(buf + 4) == ld32(psn + 4);
        else if (type == 0x6b706964 /* 'kpid' */ && n == 4)
            self = (int)ld32(buf) == (int)getpid();
        /* ProcessInfoRec: length, name, PSN, type, signature (+20, in ppc64 +24) */
        else if (type == 0x7369676e /* 'sign' */ && n == 4 && finfo) {
            st32(info, O64(60, 72));
            a[0] = psn;
            a[1] = info;
            self = !guest_call(c, finfo, 2, a) && ld32(info + O64(20, 24)) == ld32(buf) && ld32(buf) != 0x3f3f3f3f;
        }
    }
    a[0] = desc;
    guest_call(c, fdisp, 1, a);
    if (self) {
        /* kCurrentProcess */
        st32(psn, 0);
        st32(psn + 4, 2);
        a[0] = ev;
        a[1] = 0x61646472;
        a[2] = 0x70736e20;
        a[3] = psn;
        a[4] = 8;
        n = guest_call(c, fput, 5, a);
        if (ae_trace_on()) fprintf(stderr, "[ae] self-send '%.4s' to kCurrentProcess -> %d\n", FCC(type), (int)n);
    }
    /* to another process (by signature, bundle id, pid or PSN): 10.6's AE manager finds no one (procNotFound,
       -600); sent natively instead, the reply brought back. tests/ppc/aeout (the Finder: activate, a Get Data).
       PPCX_NO_AEOUT=1: as before. */
    else if (!(type == 0x70736e20 && n == 8 && ld32(buf) == 0 && ld32(buf + 4) == 2) &&
             (type == 0x7369676e || type == 0x62756e64 || type == 0x6b706964 || type == 0x70736e20) &&
             !getenv("PPCX_NO_AEOUT")) {
        int r = ae_forward(c, ev, ga_of(c->gpr[4]), c->gpr[5], (s32)c->gpr[6]);
        if (ae_trace_on()) fprintf(stderr, "[ae] '%.4s' event to another process sent natively -> %d\n", FCC(type), r);
        if (r != -9999) {
            guest_scratch_release(m);
            hook_skip((u32)r);
            return;
        }
    }
    guest_scratch_release(m);
}

/* AEProcessAppleEvent(const EventRecord *): the guest's AE manager makes up an 'oapp' when Launch Services
   has no launch event for it. With launch documents coming (above), 10.6 sent the odoc instead and no oapp:
   that first oapp is dropped (Word opened its Project Gallery for it, and the document's odoc then timed out
   inside the gallery's modal loop). */
#define ER_MSG(er) (WSZ == 8 ? (u32)ld64((er) + 2) : ld32((er) + 2)) /* EventRecord: what, message, when, where */
#define ER_WHERE(er) ld32((er) + O64(10, 14))

void ae_fix_processae(cpu_t *c) {
    ga_t er = ga_of(c->gpr[3]);
    if (!g_first_hle && er && mem_mapped(er, 18) && ld16(er) == 23 /* kHighLevelEvent */) {
        g_first_hle = 1;
        if (ae_trace_on())
            fprintf(stderr, "[aen] the app's first event: %.4s/%.4s\n", FCC(ER_MSG(er)), FCC(ER_WHERE(er)));
    }
    if (!g_launchdocs || !er || !mem_mapped(er, 18)) return;
    if (ld16(er) == 23 /* kHighLevelEvent */ && ER_MSG(er) == 'aevt' && ER_WHERE(er) == 'oapp') {
        int k;
        /* (the receive thread queues it) */
        for (k = 0; k < 100 && !(g_current_event && g_current_event->launch); k++) usleep(20000);
        g_launchdocs = 0;
        if (ae_trace_on()) fprintf(stderr, "[aen] the guest's own oapp replaced by the launch documents\n");
        /* the first document's odoc in its place, as 10.6's first event */
        if (aen_pending()) aen_dispatch(c);
        hook_skip(0);
    }
}
