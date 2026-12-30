/* dnd.c - drags from this Mac onto the PowerPC app's windows (ppcx's port of liboah's oah_dnd.h and
   rhost's r2_dnd).

   A drag finds its destination through CoreDrag: the window server names the connection that owns
   the window under the pointer, and CoreDrag on that side calls the handlers installed for that
   window. The guest's own 10.6 CoreDrag cannot reach this Mac's drag server, so a file dropped on a
   TextWrangler or Word window slid back. Here a host thread registers the app's connection as a
   CoreDrag client and installs handlers on each of its windows; they accept any drag that carries
   data (copy), and each drop is queued: { wid, x, y, actions, items: [ { type: data } ], paths }.
   On the guest's main thread (its event pull) a drop goes to the handlers the app's frameworks
   installed with the guest's CoreDrag (HIToolbox's Drag Manager, AppKit's dragging destinations;
   recorded as they are installed): a guest pasteboard gets the drop's items, a guest drag is made
   from it, and the handlers are called in CoreDrag's order (enter application, enter handler, enter
   window, in window, receive, leave window, leave handler, leave application). If no receive
   handler takes it and it carried files, they go to the app as 'odoc' Apple Events, as if dropped
   on its Dock icon. PPCX_NO_DND=1 turns it off, PPCX_NO_DNDGUEST=1 sends files as odoc only,
   PPCX_DNDLOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <pthread.h>
#include <dlfcn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <time.h>

extern int g_notch_top;

static int dndlog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_DNDLOG") ? 1 : 0;
    return v;
}

#define DL(...)                                     \
    do {                                            \
        if (dndlog()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

int dnd_on(void) {
    return !getenv("PPCX_NO_DND");
}

int dnd_guest_on(void) {
    return dnd_on() && !getenv("PPCX_NO_DNDGUEST");
}

int cgs_win_list(u32 *out, int max); /* cgs_win.h: our windows (not the menu bar) */
void cgs_ev_wake(void);
u32 cgs_native_cid(void);
unsigned char *pict_make(const unsigned char *data, u32 len, ga_t *outlen); /* clip.c */
void aen_open_paths(const char *paths); /* aen.c: odoc for each path (newline-separated) */

/* ---- the host side ---- */
typedef int (*hd_track_t)(int msg, u32 wid, void *refcon, void *drag);
typedef int (*hd_recv_t)(u32 wid, void *refcon, void *drag);

static struct {
    int (*reg)(u32, CFArrayRef);
    int (*track)(u32, u32, hd_track_t, void *, void **);
    int (*recv)(u32, u32, hd_recv_t, void *, void **);
    int (*pb)(void *, void **);
    int (*setact)(void *, u32);
    int (*sync)(void *);
    int (*count)(void *, unsigned long *);
    int (*ident)(void *, unsigned long, void **);
    int (*copy)(void *, void *, CFStringRef, CFDataRef *);
    int (*flavors)(void *, void *, CFArrayRef *);
    int (*getact)(void *, u32 *);
} g_drag_in;

static pthread_mutex_t g_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableArrayRef g_drop_queue; /* drops waiting for the guest's main thread */
static volatile int g_drop_count;

/* The files of a drag from this Mac as paths, one per line (malloc); 0 when it has none. */
static char *hd_paths(void *drag) {
    void *pb = 0;
    unsigned long n = 0, i;
    char *out = 0;
    size_t len = 0;
    if (g_drag_in.pb(drag, &pb) || !pb) return 0;
    g_drag_in.sync(pb);
    if (g_drag_in.count(pb, &n)) return 0;
    for (i = 1; i <= n; i++) {
        void *id;
        CFDataRef d = 0;
        char path[PATH_MAX];
        CFURLRef u;
        if (g_drag_in.ident(pb, i, &id)) continue;
        if (g_drag_in.copy(pb, id, CFSTR("public.file-url"), &d) || !d) continue;
        u = CFURLCreateWithBytes(0, CFDataGetBytePtr(d), CFDataGetLength(d), kCFStringEncodingUTF8, 0);
        CFRelease(d);
        if (!u) continue;
        if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)path, sizeof path)) {
            size_t l = strlen(path);
            char *o = realloc(out, len + l + 2);
            if (o) {
                out = o;
                memcpy(out + len, path, l);
                len += l;
                out[len++] = '\n';
                out[len] = 0;
            }
        }
        CFRelease(u);
    }
    if (out && len) out[len - 1] = 0;
    return out;
}

static const char *const hd_types[] = {"public.file-url", "public.url", "public.url-name", "public.utf8-plain-text",
    "public.utf16-plain-text", "public.utf16-external-plain-text", "public.rtf", "com.apple.flat-rtfd", "public.html",
    "public.tiff", "public.png", "public.jpeg", "com.adobe.pdf", "com.apple.pict", "public.vcard", 0};

static int hd_known(CFStringRef t) {
    char b[128];
    int i;
    if (!CFStringGetCString(t, b, sizeof b, kCFStringEncodingUTF8)) return 0;
    for (i = 0; hd_types[i]; i++)
        if (!strcmp(b, hd_types[i])) return 1;
    return 0;
}

static CFArrayRef hd_items(void *drag) { /* at most 32 items, 64 MB in all: [ { type: data } ] */
    void *pb = 0;
    unsigned long n = 0, i;
    size_t total = 0;
    CFMutableArrayRef a;
    if (!g_drag_in.flavors || g_drag_in.pb(drag, &pb) || !pb) return 0;
    g_drag_in.sync(pb);
    if (g_drag_in.count(pb, &n)) return 0;
    a = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    for (i = 1; i <= n && i <= 32; i++) {
        void *id;
        CFArrayRef fl = 0;
        CFMutableDictionaryRef d;
        CFIndex k;
        if (g_drag_in.ident(pb, i, &id) || g_drag_in.flavors(pb, id, &fl) || !fl) continue;
        d = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        for (k = 0; k < CFArrayGetCount(fl); k++) {
            CFStringRef t = CFArrayGetValueAtIndex(fl, k);
            CFDataRef v = 0;
            if (!hd_known(t) || CFDictionaryContainsKey(d, t)) continue;
            if (g_drag_in.copy(pb, id, t, &v) || !v) continue;
            /* reference URLs as path URLs */
            if (CFStringCompare(t, CFSTR("public.file-url"), 0) == kCFCompareEqualTo) {
                CFURLRef u = CFURLCreateWithBytes(0, CFDataGetBytePtr(v), CFDataGetLength(v), kCFStringEncodingUTF8, 0);
                CFURLRef pu = u ? CFURLCreateFilePathURL(0, u, 0) : 0;
                CFStringRef ps = pu ? CFURLGetString(pu) : 0;
                CFDataRef nv = ps ? CFStringCreateExternalRepresentation(0, ps, kCFStringEncodingUTF8, 0) : 0;
                if (nv) {
                    CFRelease(v);
                    v = nv;
                }
                if (pu) CFRelease(pu);
                if (u) CFRelease(u);
            }
            if (total + (size_t)CFDataGetLength(v) <= (64u << 20)) {
                CFDictionarySetValue(d, t, v);
                total += (size_t)CFDataGetLength(v);
            }
            CFRelease(v);
        }
        CFRelease(fl);
        if (CFDictionaryGetCount(d)) CFArrayAppendValue(a, d);
        CFRelease(d);
    }
    if (!CFArrayGetCount(a)) {
        CFRelease(a);
        return 0;
    }
    return a;
}

static int hd_track(int msg, u32 wid, void *refcon, void *drag) {
    static void *last;
    static int data;
    (void)wid;
    (void)refcon;
    if (msg <= 1 || drag != last) {
        CFArrayRef it = hd_items(drag);
        char *p = it ? 0 : hd_paths(drag);
        data = it || p;
        last = drag;
        if (it) CFRelease(it);
        free(p);
    }
    if (data && g_drag_in.setact) g_drag_in.setact(drag, 1); /* copy */
    return 0;
}

static void hd_num(CFMutableDictionaryRef d, CFStringRef k, double v) {
    CFNumberRef n = CFNumberCreate(0, kCFNumberDoubleType, &v);
    CFDictionarySetValue(d, k, n);
    CFRelease(n);
}

/* The drop on one of the guest's windows: its files and other data are noted for the guest's main thread
   (dnd_dispatch). Not 0: refused. */
static int hd_recv(u32 wid, void *refcon, void *drag) {
    char *p = hd_paths(drag);
    CFArrayRef it = hd_items(drag);
    CFMutableDictionaryRef d;
    CGEventRef ev;
    CGPoint pt;
    u32 act = 0;
    (void)refcon;
    if (!p && !it) return -1; /* nothing for the app: the drag slides back */
    d = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    ev = CGEventCreate(0); /* the pointer: the drop location */
    pt = ev ? CGEventGetLocation(ev) : CGPointZero;
    if (ev) CFRelease(ev);
    if (g_blue) pt.y -= g_notch_top; /* Classic's screen starts below the camera housing (appkit.c) */
    if (g_drag_in.getact) g_drag_in.getact(drag, &act);
    hd_num(d, CFSTR("wid"), wid);
    hd_num(d, CFSTR("x"), pt.x);
    hd_num(d, CFSTR("y"), pt.y);
    hd_num(d, CFSTR("actions"), act);
    if (it) {
        CFDictionarySetValue(d, CFSTR("items"), it);
        CFRelease(it);
    }
    if (p) {
        CFStringRef s = CFStringCreateWithCString(0, p, kCFStringEncodingUTF8);
        if (s) {
            CFDictionarySetValue(d, CFSTR("paths"), s);
            CFRelease(s);
        }
    }
    free(p);
    pthread_mutex_lock(&g_queue_lock);
    if (!g_drop_queue) g_drop_queue = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    CFArrayAppendValue(g_drop_queue, d);
    g_drop_count = (int)CFArrayGetCount(g_drop_queue);
    pthread_mutex_unlock(&g_queue_lock);
    CFRelease(d);
    DL("[dnd] drop on window %u at %.0f,%.0f queued\n", wid, pt.x, pt.y);
    cgs_ev_wake();
    return 0;
}

/* windows with our handlers */
static u32 g_done[512];
static int g_ndone;

static void hd_scan(CFRunLoopTimerRef t, void *info) {
    u32 w[256];
    int n = cgs_win_list(w, 256), i, k;
    (void)t;
    (void)info;
    if (g_ndone == 512) { /* full: only the windows that are still there */
        int j = 0;
        for (k = 0; k < 512; k++) {
            for (i = 0; i < n && w[i] != g_done[k]; i++) continue;
            if (i < n) g_done[j++] = g_done[k];
        }
        g_ndone = j;
    }
    for (i = 0; i < n; i++) {
        void *r1 = 0, *r2 = 0;
        int e1, e2;
        for (k = 0; k < g_ndone && g_done[k] != w[i]; k++);
        if (k < g_ndone) continue;
        if (g_ndone == 512) break;
        g_done[g_ndone++] = w[i];
        e1 = g_drag_in.track(cgs_native_cid(), w[i], hd_track, 0, &r1);
        e2 = g_drag_in.recv(cgs_native_cid(), w[i], hd_recv, 0, &r2);
        DL("[dnd] handlers on window %u: tracking %d, receive %d\n", w[i], e1, e2);
    }
}

/* Registers with HIServices for drags over the guest's windows and runs the run loop on which they arrive. */
static void *hd_thread(void *arg) {
    void *h =
        dlopen("/System/Library/Frameworks/ApplicationServices.framework/Frameworks/HIServices.framework/HIServices",
            RTLD_LAZY);
    CFArrayRef modes;
    int e;
    (void)arg;
    if (!h) return 0;
    *(void **)&g_drag_in.reg = dlsym(h, "CoreDragRegisterClientInModes");
    *(void **)&g_drag_in.track = dlsym(h, "CoreDragInstallTrackingHandlerOnConnection");
    *(void **)&g_drag_in.recv = dlsym(h, "CoreDragInstallReceiveHandlerOnConnection");
    *(void **)&g_drag_in.pb = dlsym(h, "CoreDragGetPasteboardRef");
    *(void **)&g_drag_in.setact = dlsym(h, "CoreDragSetDropActions");
    *(void **)&g_drag_in.sync = dlsym(h, "PasteboardSynchronize");
    *(void **)&g_drag_in.count = dlsym(h, "PasteboardGetItemCount");
    *(void **)&g_drag_in.ident = dlsym(h, "PasteboardGetItemIdentifier");
    *(void **)&g_drag_in.copy = dlsym(h, "PasteboardCopyItemFlavorData");
    *(void **)&g_drag_in.flavors = dlsym(h, "PasteboardCopyItemFlavors");
    *(void **)&g_drag_in.getact = dlsym(h, "CoreDragGetAllowableActions");
    if (!g_drag_in.reg || !g_drag_in.track || !g_drag_in.recv || !g_drag_in.pb || !g_drag_in.sync || !g_drag_in.count ||
        !g_drag_in.ident || !g_drag_in.copy) {
        DL("[dnd] CoreDrag not found\n");
        return 0;
    }
    modes = CFArrayCreate(0, (const void **)&kCFRunLoopDefaultMode, 1, &kCFTypeArrayCallBacks);
    e = g_drag_in.reg(cgs_native_cid(), modes);
    CFRelease(modes);
    DL("[dnd] CoreDrag client on connection %u: %d\n", cgs_native_cid(), e);
    if (e) return 0;
    {
        CFRunLoopTimerContext tc = {0, 0, 0, 0, 0};
        CFRunLoopTimerRef tm = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent(), 0.25, 0, 0, hd_scan, &tc);
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), tm, kCFRunLoopDefaultMode);
    }
    for (;;) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1e6, false); /* CoreDrag's messages arrive here */
    return 0;
}

void dnd_start(void) {
    static int done;
    pthread_t t;
    if (!dnd_on() || !__sync_bool_compare_and_swap(&done, 0, 1)) return;
    if (!pthread_create(&t, 0, hd_thread, 0)) pthread_detach(t);
}

/* ---- the guest side: the app's own CoreDrag handlers ---- */
#define GDH_MAX 512

static struct {
    ga_t wid;
    u32 fn;
    ga_t refcon, ref;
    int recv;
} g_guest_drag_handlers[GDH_MAX];

static pthread_mutex_t g_gdh_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread int t_slot = -1;
static __thread ga_t t_out;

/* CoreDragInstall{Tracking,Receive}HandlerOnConnection(cid, window, handler, refcon, &ref) */
static void cd_record(cpu_t *c, int recv) {
    int k, slot = -1;
    reg_t *R = c->gpr;
    pthread_mutex_lock(&g_gdh_mu);
    for (k = 0; k < GDH_MAX; k++) {
        if (!g_guest_drag_handlers[k].fn) {
            if (slot < 0) slot = k;
            continue;
        }
        if (g_guest_drag_handlers[k].wid == ga_of(R[4]) && g_guest_drag_handlers[k].fn == R[5] &&
            g_guest_drag_handlers[k].refcon == ga_of(R[6]) && g_guest_drag_handlers[k].recv == recv) {
            slot = k;
            break;
        }
    }
    if (slot >= 0) {
        g_guest_drag_handlers[slot].wid = ga_of(R[4]);
        g_guest_drag_handlers[slot].fn = R[5];
        g_guest_drag_handlers[slot].refcon = ga_of(R[6]);
        g_guest_drag_handlers[slot].ref = 0;
        g_guest_drag_handlers[slot].recv = recv;
    }
    t_slot = slot;
    t_out = ga_of(R[7]);
    pthread_mutex_unlock(&g_gdh_mu);
    DL("[dnd] guest %s handler %08llx (refcon %08llx) for window %llu\n", recv ? "receive" : "tracking", (u64)R[5],
        (u64)R[6], (u64)R[4]);
}

void dnd_fix_track(cpu_t *c) {
    cd_record(c, 0);
}

void dnd_fix_recv(cpu_t *c) {
    cd_record(c, 1);
}

void dnd_ret_install(cpu_t *c, ga_t a0) {
    (void)a0;
    pthread_mutex_lock(&g_gdh_mu);
    if (t_slot >= 0) {
        if (c->gpr[3])
            memset(&g_guest_drag_handlers[t_slot], 0, sizeof g_guest_drag_handlers[0]);
        else if (t_out && mem_mapped(t_out, WSZ))
            g_guest_drag_handlers[t_slot].ref = ldp(t_out);
    }
    t_slot = -1;
    pthread_mutex_unlock(&g_gdh_mu);
}

void dnd_fix_remove(cpu_t *c) { /* CoreDragRemove{Tracking,Receive}HandlerOnConnection(cid, ref) */
    int k;
    pthread_mutex_lock(&g_gdh_mu);
    for (k = 0; k < GDH_MAX; k++)
        if (g_guest_drag_handlers[k].fn && g_guest_drag_handlers[k].ref &&
            g_guest_drag_handlers[k].ref == ga_of(c->gpr[4]))
            memset(&g_guest_drag_handlers[k], 0, sizeof g_guest_drag_handlers[0]);
    pthread_mutex_unlock(&g_gdh_mu);
}

void dnd_win_released(ga_t wid) {
    int k;
    if (!wid) return;
    pthread_mutex_lock(&g_gdh_mu);
    for (k = 0; k < GDH_MAX; k++)
        if (g_guest_drag_handlers[k].fn && g_guest_drag_handlers[k].wid == wid)
            memset(&g_guest_drag_handlers[k], 0, sizeof g_guest_drag_handlers[0]);
    pthread_mutex_unlock(&g_gdh_mu);
}

/* 10.6's CoreDragSetMouseLocation sets only the pinned location; the mouse location came from the drag
   server, so it stayed 0,0 (Keynote found no view under the drop). While a drop is delivered,
   CoreDragGetMouseLocation answers both points for its drag. A drag made inside the app counts as a
   local one (AppKit then sets the drag cursor itself, which fails here): no attributes for ours. */
static ga_t g_cd_drag;
static u32 g_cd_attrs;
static double g_cd_x, g_cd_y;

void dnd_fix_mouse(cpu_t *c) { /* (drag, CGPoint *mouse, CGPoint *pinned) */
    reg_t *R = c->gpr;
    if (!g_cd_drag || ga_of(R[3]) != g_cd_drag) return;
    if (R[4] && mem_mapped(R[4], 2 * WSZ)) {
        stf(R[4], g_cd_x);
        stf(R[4] + WSZ, g_cd_y);
    }
    if (R[5] && mem_mapped(R[5], 2 * WSZ)) {
        stf(R[5], g_cd_x);
        stf(R[5] + WSZ, g_cd_y);
    }
    hook_skip(0);
}

void dnd_fix_attrs(cpu_t *c) { /* (drag, UInt32 *attributes) */
    if (!g_cd_drag || ga_of(c->gpr[3]) != g_cd_drag) return;
    if (c->gpr[4] && mem_mapped(c->gpr[4], 4)) st32(c->gpr[4], g_cd_attrs);
    hook_skip(0);
}

static u32 guest_sym_cached(const char *lib, const char *sym, u32 *cache) {
    if (!*cache) *cache = guest_sym(lib, sym);
    return *cache;
}

static ga_t guest_call5(cpu_t *c, u32 fn, int n, ga_t a0, ga_t a1, ga_t a2, ga_t a3, u32 a4) {
    ga_t a[5] = {a0, a1, a2, a3, a4};
    return fn ? guest_call(c, fn, n, a) : 0;
}

static double dict_number(CFDictionaryRef d, CFStringRef k) {
    double v = 0;
    CFNumberRef n = CFDictionaryGetValue(d, k);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(n, kCFNumberDoubleType, &v);
    return v;
}

static ga_t guest_cf_string(cpu_t *c, const char *s) {
    static u32 f;
    u32 m = guest_scratch_mark();
    ga_t r = guest_call5(c, guest_sym_cached("CoreFoundation", "_CFStringCreateWithCString", &f), 3, 0, guest_strdup(s),
        0x08000100u, 0, 0);
    guest_scratch_release(m);
    return r;
}

static ga_t guest_cf_data(cpu_t *c, const void *p, ga_t n, int swap16) {
    static u32 fm, ff, fd;
    ga_t b, r;
    if (!(b = guest_call5(c, guest_sym_cached("libSystem.B.dylib", "_malloc", &fm), 1, n ? n : 1, 0, 0, 0, 0)))
        return 0;
    memcpy(GPTR(b), p, n);
    if (swap16) {
        u8 *q = GPTR(b), t;
        u32 k;
        for (k = 0; k + 1 < n; k += 2) {
            t = q[k];
            q[k] = q[k + 1];
            q[k + 1] = t;
        }
    }
    r = guest_call5(c, guest_sym_cached("CoreFoundation", "_CFDataCreate", &fd), 3, 0, b, gint(n), 0, 0);
    guest_call5(c, guest_sym_cached("libSystem.B.dylib", "_free", &ff), 1, b, 0, 0, 0, 0);
    return r;
}

static void release_guest_cf(cpu_t *c, ga_t o) {
    static u32 f;
    if (o) guest_call5(c, guest_sym_cached("CoreFoundation", "_CFRelease", &f), 1, o, 0, 0, 0, 0);
}

/* one drop into the app's handlers: 1 if a receive handler took it */
static int dnd_give(cpu_t *c, CFDictionaryRef d) {
    static u32 fcreate, fsetmouse, fsetorigin, fsetact, fdispose, fpbc, fpbclear, fpbput, futi;
    u32 wid = (u32)dict_number(d, CFSTR("wid")), act = (u32)dict_number(d, CFSTR("actions"));
    ga_t pb, drag;
    u32 out, m;
    float x = (float)dict_number(d, CFSTR("x")), y = (float)dict_number(d, CFSTR("y"));
    CFArrayRef items = CFDictionaryGetValue(d, CFSTR("items"));
    CFStringRef ps = CFDictionaryGetValue(d, CFSTR("paths"));

    struct {
        u32 fn;
        ga_t refcon;
        int recv;
    } h[GDH_MAX];

    int nh = 0, k, taken = 0;
    CFIndex i;
    guest_sym_cached("HIServices", "_CoreDragCreateWithPasteboardRef", &fcreate);
    guest_sym_cached("HIServices", "_CoreDragSetMouseLocation", &fsetmouse);
    guest_sym_cached("HIServices", "_CoreDragSetOrigin", &fsetorigin);
    guest_sym_cached("HIServices", "_CoreDragSetAllowableActions", &fsetact);
    guest_sym_cached("HIServices", "_CoreDragDispose", &fdispose);
    guest_sym_cached("HIServices", "_PasteboardCreate", &fpbc);
    guest_sym_cached("HIServices", "_PasteboardClear", &fpbclear);
    guest_sym_cached("HIServices", "_PasteboardPutItemFlavor", &fpbput);
    guest_sym_cached("LaunchServices", "_UTTypeCreatePreferredIdentifierForTag", &futi);
    if (!fcreate || !fsetmouse || !fdispose || !fpbc || !fpbput) {
        DL("[dnd] guest CoreDrag calls not found\n");
        return 0;
    }
    pthread_mutex_lock(&g_gdh_mu); /* this window's handlers, then those for every window */
    for (k = 0; k < GDH_MAX; k++)
        if (g_guest_drag_handlers[k].fn && g_guest_drag_handlers[k].wid == wid) {
            h[nh].fn = g_guest_drag_handlers[k].fn;
            h[nh].refcon = g_guest_drag_handlers[k].refcon;
            h[nh++].recv = g_guest_drag_handlers[k].recv;
        }
    for (k = 0; k < GDH_MAX; k++)
        if (g_guest_drag_handlers[k].fn && !g_guest_drag_handlers[k].wid) {
            h[nh].fn = g_guest_drag_handlers[k].fn;
            h[nh].refcon = g_guest_drag_handlers[k].refcon;
            h[nh++].recv = g_guest_drag_handlers[k].recv;
        }
    pthread_mutex_unlock(&g_gdh_mu);
    for (k = 0; k < nh && !h[k].recv; k++);
    if (k == nh) return 0; /* no receive handler */
    m = guest_scratch_mark();
    out = guest_scratch(8);
    if (guest_call5(c, fpbc, 2, 0 /* kPasteboardUniqueName */, out, 0, 0, 0) || !(pb = ldp(out))) {
        guest_scratch_release(m);
        return 0;
    }
    guest_call5(c, fpbclear, 1, pb, 0, 0, 0, 0);
    for (i = 0; items && CFGetTypeID(items) == CFArrayGetTypeID() && i < CFArrayGetCount(items); i++) {
        CFDictionaryRef it = CFArrayGetValueAtIndex(items, i);
        CFIndex n, j;
        const void **ks, **vs;
        if (CFGetTypeID(it) != CFDictionaryGetTypeID() || !(n = CFDictionaryGetCount(it))) continue;
        ks = calloc((size_t)n * 2, sizeof *ks);
        vs = ks + n;
        CFDictionaryGetKeysAndValues(it, ks, vs);
        for (j = 0; j < n; j++) {
            char t[128];
            ga_t fl, dd;
            if (CFGetTypeID(vs[j]) != CFDataGetTypeID() ||
                !CFStringGetCString(ks[j], t, sizeof t, kCFStringEncodingUTF8))
                continue;
            fl = guest_cf_string(c, t);
            dd = guest_cf_data(
                c, CFDataGetBytePtr(vs[j]), (ga_t)CFDataGetLength(vs[j]), !strcmp(t, "public.utf16-plain-text"));
            if (fl && dd) guest_call5(c, fpbput, 5, pb, ga_of(i) + 1, fl, dd, 0);
            DL("[dnd]   item %ld %s (%ld bytes)\n", (long)i + 1, t, (long)CFDataGetLength(vs[j]));
            release_guest_cf(c, fl);
            release_guest_cf(c, dd);
        }
        free(ks);
        if (g_blue && !CFDictionaryContainsKey(it, CFSTR("com.apple.pict"))) { /* a picture for Mac OS 9 (clip.c) */
            static const char *pic[] = {"public.png", "public.tiff", "public.jpeg", "com.adobe.pdf"};
            int t;
            ga_t l = 0, fl, dd;
            unsigned char *q = 0;
            for (t = 0; t < 4 && !q; t++) {
                CFStringRef k2 = CFStringCreateWithCString(0, pic[t], kCFStringEncodingUTF8);
                CFDataRef v = CFDictionaryGetValue(it, k2);
                if (v) q = pict_make(CFDataGetBytePtr(v), (u32)CFDataGetLength(v), &l);
                CFRelease(k2);
            }
            if (q) {
                fl = guest_cf_string(c, "com.apple.pict");
                dd = guest_cf_data(c, q, l, 0);
                if (fl && dd) guest_call5(c, fpbput, 5, pb, ga_of(i) + 1, fl, dd, 0);
                release_guest_cf(c, fl);
                release_guest_cf(c, dd);
                free(q);
            }
        }
    }
    /* files also as NSFilenamesPboardType (a property list of paths), as 10.6's Finder put them on its drags
       (Keynote's slide refused a drop with only public.file-url); its UTI is the guest's dynamic one */
    if (ps && CFGetTypeID(ps) == CFStringGetTypeID() && futi) {
        CFArrayRef arr = CFStringCreateArrayBySeparatingStrings(0, ps, CFSTR("\n"));
        CFDataRef pl = arr ? CFPropertyListCreateData(0, arr, kCFPropertyListXMLFormat_v1_0, 0, 0) : 0;
        ga_t tc = guest_cf_string(c, "com.apple.nspboard-type"), tg = guest_cf_string(c, "NSFilenamesPboardType"),
             ut = 0, dd;
        if (tc && tg) ut = guest_call5(c, futi, 3, tc, tg, 0, 0, 0);
        if (ut && pl && (dd = guest_cf_data(c, CFDataGetBytePtr(pl), (ga_t)CFDataGetLength(pl), 0))) {
            guest_call5(c, fpbput, 5, pb, 1, ut, dd, 0);
            release_guest_cf(c, dd);
        }
        release_guest_cf(c, ut);
        release_guest_cf(c, tc);
        release_guest_cf(c, tg);
        if (pl) CFRelease(pl);
        if (arr) CFRelease(arr);
    }
    stp(out, 0);
    if (guest_call5(c, fcreate, 2, pb, out, 0, 0, 0) || !(drag = ldp(out))) {
        DL("[dnd] no guest drag\n");
        release_guest_cf(c, pb);
        guest_scratch_release(m);
        return 0;
    }
    guest_scratch_release(m);
    g_cd_x = x;
    g_cd_y = y;
    g_cd_attrs = 0;
    g_cd_drag = drag;
    /* a CGPoint by value: two registers */
    {
        reg_t pa[3] = {g2r(drag), cgf_bits(x), cgf_bits(y)};
        guest_callr(c, fsetmouse, 3, pa);
        if (fsetorigin) guest_callr(c, fsetorigin, 3, pa);
    }
    if (fsetact) guest_call5(c, fsetact, 3, drag, act ? act : (1 | 4 | 16), 0, 0, 0);
    DL("[dnd] drop on window %u at %.0f,%.0f: %d guest handler(s)\n", wid, x, y, nh);
    {
        static const u32 pre[] = {0, 1, 2, 3, 3}, post[] = {4, 5, 6};
        size_t q;
        for (q = 0; q < sizeof pre / sizeof pre[0]; q++)
            for (k = 0; k < nh; k++)
                if (!h[k].recv) guest_call5(c, h[k].fn, 4, pre[q], gint(wid), h[k].refcon, drag, 0);
        for (k = 0; k < nh && !taken; k++)
            if (h[k].recv) {
                int r = (int)guest_call5(c, h[k].fn, 3, gint(wid), h[k].refcon, drag, 0, 0);
                DL("[dnd] receive handler %08x -> %d\n", h[k].fn, r);
                if (r == 0) taken = 1;
            }
        for (k = 0; k < nh; k++)
            if (!h[k].recv)
                for (q = 0; q < 3; q++) guest_call5(c, h[k].fn, 4, post[q], gint(wid), h[k].refcon, drag, 0);
    }
    g_cd_drag = 0;
    guest_call5(c, fdispose, 1, drag, 0, 0, 0, 0);
    release_guest_cf(c, pb);
    return taken;
}

/* from the guest's event pull (main thread); in Classic from a timer: Classic pulls events with its event queue locked,
   and what takes the drop runs a loop that needs the queue */
void dnd_dispatch(cpu_t *c) {
    if (!g_drop_count) return;
    for (;;) {
        CFDictionaryRef d = 0;
        CFStringRef ps;
        reg_t sv[8];
        int k, taken = 0;
        pthread_mutex_lock(&g_queue_lock);
        if (g_drop_queue && CFArrayGetCount(g_drop_queue)) {
            d = CFRetain(CFArrayGetValueAtIndex(g_drop_queue, 0));
            CFArrayRemoveValueAtIndex(g_drop_queue, 0);
        }
        g_drop_count = g_drop_queue ? (int)CFArrayGetCount(g_drop_queue) : 0;
        pthread_mutex_unlock(&g_queue_lock);
        if (!d) return;
        for (k = 0; k < 8; k++) sv[k] = c->gpr[3 + k];
        if (dnd_guest_on()) taken = dnd_give(c, d);
        for (k = 0; k < 8; k++) c->gpr[3 + k] = sv[k];
        ps = CFDictionaryGetValue(d, CFSTR("paths"));
        if (!taken && ps && !g_blue /* (a Mac OS 9 window that refuses a file just refuses it) */ &&
            CFGetTypeID(ps) == CFStringGetTypeID()) {
            CFIndex l = CFStringGetMaximumSizeForEncoding(CFStringGetLength(ps), kCFStringEncodingUTF8) + 1;
            char *b = malloc((size_t)l);
            if (b && CFStringGetCString(ps, b, l, kCFStringEncodingUTF8)) {
                DL("[dnd] files to the app as odoc: %s\n", b);
                aen_open_paths(b);
            }
            free(b);
        }
        CFRelease(d);
    }
}

/* ---- drags inside the app ----
   The guest's CoreDragStartDragging asks 10.6's drag server to run the drag, which is not there:
   it returned at once and text dragged inside a TextWrangler document stayed where it was. Here the
   drag is run in the app: until the button goes up, the pointer is followed over our windows and
   the app's own handlers for the window under it are called as CoreDrag would (enter application,
   enter handler, enter window, in window..., leave window, leave handler); on the release the
   window's receive handler gets the drag. Its attributes say inside the sender application, and
   inside the sender window while it is over the window it started from (the app then moves rather
   than copies). No drag image. Once the pointer leaves the app's windows the drag goes on as this Mac's
   own (below).
   PPCX_NO_DNDLOCAL=1 leaves it to the guest. */
ga_t cgs_window_at(float gx, float gy);

int dnd_local_on(void) {
    return dnd_guest_on() && !getenv("PPCX_NO_DNDLOCAL");
}

static int handlers_for(ga_t wid, u32 *fn, ga_t *refcon, int *recv, int max) {
    int k, n = 0;
    pthread_mutex_lock(&g_gdh_mu);
    for (k = 0; k < GDH_MAX && n < max; k++)
        if (g_guest_drag_handlers[k].fn && g_guest_drag_handlers[k].wid == wid) {
            fn[n] = g_guest_drag_handlers[k].fn;
            refcon[n] = g_guest_drag_handlers[k].refcon;
            recv[n++] = g_guest_drag_handlers[k].recv;
        }
    for (k = 0; k < GDH_MAX && n < max; k++)
        if (g_guest_drag_handlers[k].fn && !g_guest_drag_handlers[k].wid) {
            fn[n] = g_guest_drag_handlers[k].fn;
            refcon[n] = g_guest_drag_handlers[k].refcon;
            recv[n++] = g_guest_drag_handlers[k].recv;
        }
    pthread_mutex_unlock(&g_gdh_mu);
    return n;
}

static void track_msg(cpu_t *c, ga_t wid, ga_t drag, u32 msg) {
    u32 fn[32];
    ga_t rc[32];
    int rv[32], n = handlers_for(wid, fn, rc, rv, 32), k;
    for (k = 0; k < n; k++)
        if (!rv[k]) guest_call5(c, fn[k], 4, msg, gint(wid), rc[k], drag, 0);
}

/* (as cgs.c's Button) */
static int left_down(void) {
    return CGEventSourceButtonState(kCGEventSourceStateHIDSystemState, kCGMouseButtonLeft);
}

/* ---- drags out of the app ----
   When the pointer leaves the app's windows with the button still down, the guest drag's pasteboard is
   copied to a host pasteboard and this Mac's CoreDrag runs the rest of the drag: TextEdit, the Finder
   or any other app can take it (and a drop back on one of our windows comes in as any native drop).
   Text in the guest's big-endian UTF-16 is swapped; Mac Roman text also goes as UTF-8. Files the drag
   names (public.file-url) go as they are. PPCX_NO_DNDOUT=1 keeps drags inside the app. */
static struct {
    int (*pbcreate)(CFStringRef, void **);
    int (*pbclear)(void *);
    int (*pbput)(void *, uintptr_t, CFStringRef, CFDataRef, u32);
    int (*create)(void *, void **);
    int (*start)(void *, CGPoint, void *, u32);
    int (*setact)(void *, u32);
    int (*getdrop)(void *, u32 *);
    int (*dispose)(void *);
    int (*origin)(void *, CGPoint);
} g_drag_out;

static int ho_load(void) {
    static int st;
    void *h;
    if (st) return st > 0;
    st = -1;
    if (!(h = dlopen(
              "/System/Library/Frameworks/ApplicationServices.framework/Frameworks/HIServices.framework/HIServices",
              RTLD_LAZY)))
        return 0;
    *(void **)&g_drag_out.pbcreate = dlsym(h, "PasteboardCreate");
    *(void **)&g_drag_out.pbclear = dlsym(h, "PasteboardClear");
    *(void **)&g_drag_out.pbput = dlsym(h, "PasteboardPutItemFlavor");
    *(void **)&g_drag_out.create = dlsym(h, "CoreDragCreateWithPasteboardRef");
    *(void **)&g_drag_out.start = dlsym(h, "CoreDragStartDragging");
    *(void **)&g_drag_out.setact = dlsym(h, "CoreDragSetAllowableActions");
    *(void **)&g_drag_out.getdrop = dlsym(h, "CoreDragGetDropActions");
    *(void **)&g_drag_out.dispose = dlsym(h, "CoreDragDispose");
    *(void **)&g_drag_out.origin = dlsym(h, "CoreDragSetOrigin");
    if (g_drag_out.pbcreate && g_drag_out.pbclear && g_drag_out.pbput && g_drag_out.create && g_drag_out.start &&
        g_drag_out.dispose)
        st = 1;
    return st > 0;
}

/* CoreDrag's event reader. AppKit's own takes the events from NSApp's queue, where ours never come (the event pump has
   them), and only on the main thread: a drag from Classic, which starts on another, never saw the button go up. The
   first one set stays, so this one is set as ppcx loads, before AppKit is. */
static int ho_event(void *drag, uint64_t mask, uint64_t opts, int one, CGEventRef *out, void *refcon) {
    CGEventRef e = CGEventCreate(0);
    CGPoint p = e ? CGEventGetLocation(e) : CGPointZero;
    int down = left_down();
    struct timespec ts = {0, 10 * 1000 * 1000};
    (void)drag;
    (void)mask;
    (void)opts;
    (void)one;
    (void)refcon;
    if (e) CFRelease(e);
    nanosleep(&ts, 0);
    e = CGEventCreateMouseEvent(0, down ? kCGEventLeftMouseDragged : kCGEventLeftMouseUp, p, kCGMouseButtonLeft);
    /* 108: the buttons, as CoreDrag looks at them */
    if (e) {
        CGEventSetIntegerValueField(e, 108, down);
        CGEventSetFlags(e, CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState));
    }
    *out = e;
    return 0;
}

__attribute__((constructor)) static void ho_events_init(void) {
    int (*set)(void *, void *);
    *(void **)&set = dlsym(RTLD_DEFAULT, "CoreDragSetCGEventProcs");
    if (set) set((void *)ho_event, 0);
}

static int dndout_on(void) {
    return !getenv("PPCX_NO_DNDOUT");
}

/* 10.6 offers a Mac OS 9 picture in eleven formats, made as they are asked for (0.6 s before the drag went on) and with
   wrong colors: only the PNG is Classic's own (tbeshim.c: cl_pict_png) */
static int out_needless(const char *t) {
    static const char *const no[] = {"public.tiff", "public.jpeg", "public.jpeg-2000", "com.adobe.photoshop-image",
        "com.compuserve.gif", "com.microsoft.bmp", "com.truevision.tga-image", "com.sgi.sgi-image",
        "com.ilm.openexr-image", 0};
    int i;
    for (i = 0; no[i]; i++)
        if (!strcmp(t, no[i])) return 1;
    return 0;
}

/* A Mac OS 9 picture as a file too: this Mac's Finder keeps picture clippings of any format but opens them empty
   ("Clipping contents: none"), and puts a file where it is dropped. TMPDIR is emptied by macOS */
static int out_picfile(void *hpb, u32 item, CFDataRef png) {
    char d[1024], f[1100];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, d, sizeof d - 32);
    FILE *o;
    int ok = 0;
    CFURLRef u;
    CFDataRef ud;
    time_t now;
    struct tm tm;
    char t[40];
    if (!n || n > sizeof d - 32) return 0;
    strcat(d, "ppcx-drag.XXXXXX");
    if (!mkdtemp(d)) return 0;
    /* the time in its name, as screenshots have: with one name for all, the Finder asks about replacing */
    now = time(0);
    localtime_r(&now, &tm);
    strftime(t, sizeof t, "%Y-%m-%d at %H.%M.%S", &tm);
    snprintf(f, sizeof f, "%s/Picture clipping %s.png", d, t);
    if ((o = fopen(f, "wb"))) {
        size_t len = (size_t)CFDataGetLength(png);
        ok = fwrite(CFDataGetBytePtr(png), 1, len, o) == len;
        ok = !fclose(o) && ok;
    }
    u = ok ? CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)f, (CFIndex)strlen(f), false) : 0;
    ud = u ? CFURLCreateData(0, u, kCFStringEncodingUTF8, true) : 0;
    ok = ud && !g_drag_out.pbput(hpb, item, CFSTR("public.file-url"), ud, 0);
    if (ud) CFRelease(ud);
    if (u) CFRelease(u);
    return ok;
}

/* the guest drag's items onto a new host pasteboard; the number of flavors put */
static int out_copy(cpu_t *c, ga_t drag, void *hpb) {
    static u32 fgetpb, fsync, fcount, fident, fflav, fdata, facount, faget, fdlen, fdptr, fsget;
    u32 m = guest_scratch_mark(), out = guest_scratch(8), buf = guest_scratch(256);
    ga_t pb;
    u32 n, i;
    int put = 0;
    size_t total = 0;
    guest_sym_cached("HIServices", "_CoreDragGetPasteboardRef", &fgetpb);
    guest_sym_cached("HIServices", "_PasteboardSynchronize", &fsync);
    guest_sym_cached("HIServices", "_PasteboardGetItemCount", &fcount);
    guest_sym_cached("HIServices", "_PasteboardGetItemIdentifier", &fident);
    guest_sym_cached("HIServices", "_PasteboardCopyItemFlavors", &fflav);
    guest_sym_cached("HIServices", "_PasteboardCopyItemFlavorData", &fdata);
    guest_sym_cached("CoreFoundation", "_CFArrayGetCount", &facount);
    guest_sym_cached("CoreFoundation", "_CFArrayGetValueAtIndex", &faget);
    guest_sym_cached("CoreFoundation", "_CFDataGetLength", &fdlen);
    guest_sym_cached("CoreFoundation", "_CFDataGetBytePtr", &fdptr);
    guest_sym_cached("CoreFoundation", "_CFStringGetCString", &fsget);
    if (!fgetpb || !fcount || !fident || !fflav || !fdata || !facount || !faget || !fdlen || !fdptr || !fsget)
        goto done;
    if (guest_call5(c, fgetpb, 2, drag, out, 0, 0, 0) || !(pb = ldp(out))) goto done;
    if (fsync) guest_call5(c, fsync, 1, pb, 0, 0, 0, 0);
    /* 10.4 asks for promised data through this thread's own port, which waits here: kept beforehand */
    if (guest_tiger()) {
        static u32 fres;
        u32 e = guest_sym_cached("HIServices", "_PasteboardResolvePromises", &fres)
                    ? guest_call5(c, fres, 1, pb, 0, 0, 0, 0)
                    : 0;
        if (e) DL("[dnd] out: promises: %d\n", (int)e);
    }
    if (guest_call5(c, fcount, 2, pb, out, 0, 0, 0)) goto done;
    n = (u32)ldl(out);
    DL("[dnd] out: %u items\n", n);
    for (i = 1; i <= n && i <= 32; i++) {
        ga_t id, fl;
        u32 nf, k;
        int has_u8 = 0, has_f = 0;
        CFDataRef roman = 0, png = 0;
        if (guest_call5(c, fident, 3, pb, i, out, 0, 0)) continue;
        id = ldp(out);
        if (guest_call5(c, fflav, 3, pb, id, out, 0, 0) || !(fl = ldp(out))) continue;
        nf = guest_call5(c, facount, 1, fl, 0, 0, 0, 0);
        for (k = 0; k < nf && k < 64; k++) {
            ga_t t = guest_call5(c, faget, 2, fl, k, 0, 0, 0), dd, len;
            char name[256];
            CFStringRef hs;
            CFDataRef hd;
            if (!t || !guest_call5(c, fsget, 4, t, buf, 256, 0x08000100u, 0)) continue;
            memcpy(name, GPTR(buf), 256);
            name[255] = 0;
            if (!strncmp(name, "dyn.", 4) || !strncmp(name, "com.apple.pasteboard.", 21)) continue;
            if (g_blue && out_needless(name)) continue;
            {
                u32 e = guest_call5(c, fdata, 4, pb, id, t, out, 0);
                if (e || !(dd = ldp(out))) {
                    DL("[dnd] out: item %u %s: no data (%d)\n", i, name, (int)e);
                    continue;
                }
            }
            len = guest_call5(c, fdlen, 1, dd, 0, 0, 0, 0);
            if (len <= (64u << 20) && total + len <= (64u << 20)) {
                ga_t p = guest_call5(c, fdptr, 1, dd, 0, 0, 0, 0);
                if (p && mem_mapped(p, len ? len : 1)) {
                    u8 *b = malloc(len ? len : 1);
                    u32 j;
                    memcpy(b, GPTR(p), len);
                    if (!strcmp(name, "public.utf16-plain-text"))
                        for (j = 0; j + 1 < len; j += 2) {
                            u8 x = b[j];
                            b[j] = b[j + 1];
                            b[j + 1] = x;
                        }
                    hd = CFDataCreate(0, b, (CFIndex)len);
                    free(b);
                    hs = CFStringCreateWithCString(0, name, kCFStringEncodingUTF8);
                    if (hd && hs && !g_drag_out.pbput(hpb, i, hs, hd, 0)) {
                        put++;
                        total += len;
                        DL("[dnd] out: item %u %s (%llu bytes)\n", i, name, (u64)len);
                    }
                    if (!strcmp(name, "public.utf8-plain-text")) has_u8 = 1;
                    if (!strcmp(name, "public.file-url")) has_f = 1;
                    if (!strcmp(name, "public.png") && hd && !png) png = CFRetain(hd);
                    if (!strcmp(name, "com.apple.traditional-mac-plain-text") && hd && !roman) roman = CFRetain(hd);
                    if (hs) CFRelease(hs);
                    if (hd) CFRelease(hd);
                }
            }
            release_guest_cf(c, dd);
        }
        if (roman && !has_u8) { /* Mac Roman as UTF-8 too: the type today's apps read */
            CFStringRef r = CFStringCreateWithBytes(
                0, CFDataGetBytePtr(roman), CFDataGetLength(roman), kCFStringEncodingMacRoman, false);
            CFMutableStringRef s = r ? CFStringCreateMutableCopy(0, 0, r) : 0;
            if (r) CFRelease(r);
            if (s) CFStringFindAndReplace(s, CFSTR("\r"), CFSTR("\n"), CFRangeMake(0, CFStringGetLength(s)), 0);
            CFDataRef u = s ? CFStringCreateExternalRepresentation(0, s, kCFStringEncodingUTF8, 0) : 0;
            if (u && !g_drag_out.pbput(hpb, i, CFSTR("public.utf8-plain-text"), u, 0)) put++;
            if (u) CFRelease(u);
            if (s) CFRelease(s);
        }
        if (roman) CFRelease(roman);
        if (png && !has_f && g_blue) put += out_picfile(hpb, i, png);
        if (png) CFRelease(png);
        release_guest_cf(c, fl);
    }
done:
    guest_scratch_release(m);
    return put;
}

/* the drag carried on by this Mac's CoreDrag from point p: 1 if something took it */
static int drag_out(cpu_t *c, ga_t drag, CGPoint p) {
    void *hpb = 0, *hd = 0;
    int e, taken = 0;
    u32 act = 0;
    double t0 = CFAbsoluteTimeGetCurrent();
    if (!ho_load()) {
        DL("[dnd] out: host CoreDrag not found\n");
        return 0;
    }
    if (g_drag_out.pbcreate(0 /* a unique name */, &hpb) || !hpb) return 0;
    g_drag_out.pbclear(hpb);
    if (!out_copy(c, drag, hpb)) {
        DL("[dnd] out: nothing on the drag's pasteboard\n");
        CFRelease(hpb);
        return 0;
    }
    if (g_drag_out.create(hpb, &hd) || !hd) {
        DL("[dnd] out: no host drag\n");
        CFRelease(hpb);
        return 0;
    }
    /* copy, move, link, generic (what the Finder answers for a clipping) */
    if (g_drag_out.setact) g_drag_out.setact(hd, 1 | 16 | 2 | 4);
    if (g_drag_out.origin) g_drag_out.origin(hd, p);
    DL("[dnd] out: host drag at %.0f,%.0f, copied in %.0f ms, button %s\n", p.x, p.y,
        (CFAbsoluteTimeGetCurrent() - t0) * 1000, left_down() ? "down" : "up");
    e = g_drag_out.start(hd, p, 0, 0);
    if (g_drag_out.getdrop) g_drag_out.getdrop(hd, &act);
    taken = !e && act;
    DL("[dnd] out: host drag ended %d, drop actions %#x\n", e, act);
    g_drag_out.dispose(hd);
    CFRelease(hpb);
    return taken;
}

volatile int g_drag_runs; /* (cgs_win.h: ev_thread) */

void dnd_fix_startdragging(cpu_t *c) { /* CoreDragStartDragging(drag, CGPoint (r4, r5), ...) */
    ga_t drag = ga_of(c->gpr[3]), src, cur = 0;
    reg_t sv[8];
    int k, taken = 0, left = 0, outside = 0;
    CGEventRef e;
    CGPoint p;
    /* tbeshim's calls about the clipboard */
    if (!drag && g_blue && c->gpr[4]) {
        void clip_guard(cpu_t *, int);
        clip_guard(c, (int)c->gpr[4]);
        hook_skip(0);
        return;
    }
    /* tbeshim's timer: Classic's place for the drops that came in */
    if (!drag && g_blue) {
        dnd_dispatch(c);
        hook_skip(0);
        return;
    }
    if (!drag) return;
    for (k = 0; k < 8; k++) sv[k] = c->gpr[3 + k];
    e = CGEventCreate(0);
    p = e ? CGEventGetLocation(e) : CGPointZero;
    if (e) CFRelease(e);
    src = cgs_window_at((float)p.x, (float)p.y);
    g_cd_drag = drag;
    g_drag_runs = 1;
    DL("[dnd] local drag %08llx from window %llu\n", (u64)drag, (u64)src);
    for (;;) {
        int down = left_down();
        ga_t wid;
        e = CGEventCreate(0);
        p = e ? CGEventGetLocation(e) : p;
        if (e) CFRelease(e);
        g_cd_x = (float)p.x;
        g_cd_y = (float)(p.y - (g_blue ? g_notch_top : 0));
        wid = cgs_window_at((float)p.x, (float)p.y);
        if (wid != src) left = 1;
        g_cd_attrs = 2 /* inside the sender application */ |
                     (wid == src && src ? 4 /* inside the sender window */ : 0) |
                     (left ? 1 /* has left the sender window */ : 0);
        if (wid != cur) {
            if (cur) {
                track_msg(c, cur, drag, 4);
                track_msg(c, cur, drag, 5);
            }
            if (wid) {
                if (!cur) track_msg(c, wid, drag, 0);
                track_msg(c, wid, drag, 1);
                track_msg(c, wid, drag, 2);
            }
            cur = wid;
        }
        if (cur) track_msg(c, cur, drag, 3);
        if (!down) break;
        outside = wid ? 0 : outside + 1;
        if (outside >= 3 && dndout_on()) { /* out of the app's windows for 45 ms: this Mac takes it */
            if (src) track_msg(c, src, drag, 6); /* leave application */
            taken = drag_out(c, drag, p);
            DL("[dnd] local drag %08llx went out: %s\n", (u64)drag, taken ? "taken" : "not taken");
            break;
        }
        {
            struct timespec ts = {0, 15 * 1000 * 1000};
            nanosleep(&ts, 0);
        }
    }
    if (cur) {
        u32 fn[32];
        ga_t rc[32];
        int rv[32], n = handlers_for(cur, fn, rc, rv, 32);
        for (k = 0; k < n && !taken; k++)
            if (rv[k]) {
                int r = (int)guest_call5(c, fn[k], 3, gint(cur), rc[k], drag, 0, 0);
                DL("[dnd] local drop on window %llu: receive handler %08x -> %d\n", (u64)cur, fn[k], r);
                if (r == 0) taken = 1;
            }
        track_msg(c, cur, drag, 4);
        track_msg(c, cur, drag, 5);
        track_msg(c, cur, drag, 6);
    }
    g_cd_drag = 0;
    g_drag_runs = 0;
    for (k = 0; k < 8; k++) c->gpr[3 + k] = sv[k];
    hook_skip(taken ? 0 : (u32)-128); /* userCanceledErr: nothing took it */
}
