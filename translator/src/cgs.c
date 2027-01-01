/* cgs.c - the guest-toolbox window server link.

   The guest's own HIToolbox, QuickDraw and CoreGraphics run as PowerPC code; only their CGS calls
   to the window server are answered here, with this Mac's CoreGraphics and SkyLight. Every
   CoreGraphicsG function of bridges.spec is patched in the gtb CoreGraphics when it maps
   (cgs_names.h). One that has no handler yet returns 0, as liboah's unbridged ones do (logged).

   Connection and window IDs are the native ones: plain integers on both sides. */
#include "ppcx.h"
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include "cgs_names.h"

#define CGS_BASE 0x4000u
#define NCGS_NAMES (sizeof g_cgs_names / sizeof g_cgs_names[0])
#define R(n) (c->gpr[n])
static int g_cgslog = -1;
#define CGSLOG(...)                                                   \
    do {                                                              \
        if (g_cgslog < 0) g_cgslog = getenv("PPCX_CGSTRACE") ? 1 : 0; \
        if (g_cgslog || g_trace) trace_out(__VA_ARGS__);              \
    } while (0)

static float guest_float(u32 a) {
    u32 v = ld32(a);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

static void put_float(ga_t a, float f) {
    u32 v;
    memcpy(&v, &f, 4);
    st32(a, v);
}

/* CGFloats: floats in a 32-bit program, doubles in a 64-bit one (ldf, stf) */
static CGRect get_rect(ga_t a) {
    return CGRectMake(ldf(a), ldf(a + WSZ), ldf(a + 2 * WSZ), ldf(a + 3 * WSZ));
}

static CGPoint get_point(ga_t a) {
    return CGPointMake(ldf(a), ldf(a + WSZ));
}

static void put_point(ga_t a, double x, double y) {
    stf(a, x);
    stf(a + WSZ, y);
}

static void put_rect(ga_t a, double x, double y, double w, double h) {
    put_point(a, x, y);
    put_point(a + 2 * WSZ, w, h);
}

/* argument word k (from 0): r3-r10, then the caller's parameter area */
static reg_t arg_w(cpu_t *c, int k) {
    return k < 8 ? c->gpr[3 + k] : ldl(ga_of(c->gpr[1]) + WSZ * (6 + (u32)k));
}

/* a CGPoint or CGSize by value: two words from k, both widths. A CGRect: four words from k; in a 64-bit program in FPRs
   from f (its words are passed over) */
static CGPoint arg_point(cpu_t *c, int k) {
    return CGPointMake(cgf_reg(arg_w(c, k)), cgf_reg(arg_w(c, k + 1)));
}

static CGRect arg_rect(cpu_t *c, int k, int f) {
    CGPoint o, s;
    if (WSZ == 8) return CGRectMake(u2d(c->fpr[f]), u2d(c->fpr[f + 1]), u2d(c->fpr[f + 2]), u2d(c->fpr[f + 3]));
    o = arg_point(c, k);
    s = arg_point(c, k + 2);
    return CGRectMake(o.x, o.y, s.x, s.y);
}

/* a guest call with a CGRect or CGAffineTransform (nf CGFloats v) by value in the words from k */
static ga_t guest_call_f(cpu_t *c, u32 fn, int n, const ga_t *a, int k, int nf, const double *v) {
    reg_t r[32];
    u64 keep[6];
    int i;
    ga_t ret;
    for (i = 0; i < n; i++) r[i] = i >= k && i < k + nf ? cgf_bits(v[i - k]) : g2r(a[i]);
    memcpy(keep, &c->fpr[1], sizeof keep);
    if (WSZ == 8)
        for (i = 0; i < nf; i++) memcpy(&c->fpr[1 + i], &v[i], 8);
    ret = guest_callr(c, fn, n, r);
    memcpy(&c->fpr[1], keep, sizeof keep);
    return ret;
}

/* CGContextGetCTM (a struct result: memory whose address goes first, or f1-f6); 0 if it could not be asked */
static int guest_ctm(cpu_t *c, ga_t ctx, float t[6]) {
    static u32 fn;
    u32 m, buf;
    ga_t a[2];
    int k;
    if (!fn) fn = guest_sym("CoreGraphics", "_CGContextGetCTM");
    if (!fn) return 0;
    if (WSZ == 8) {
        a[0] = ctx;
        guest_call(c, fn, 1, a);
        for (k = 0; k < 6; k++) t[k] = (float)u2d(c->ret_f[k]);
        return 1;
    }
    m = guest_scratch_mark();
    if ((buf = guest_scratch(24))) {
        a[0] = buf;
        a[1] = ctx;
        guest_call(c, fn, 2, a);
        for (k = 0; k < 6; k++) t[k] = guest_float(buf + 4 * (u32)k);
    }
    guest_scratch_release(m);
    return buf != 0;
}

static void *skylight_sym(const char *n) { /* a SkyLight function, by its CGS name */
    static void *h;
    char b[128];
    void *f;
    if (!h) h = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY | RTLD_GLOBAL);
    f = dlsym(RTLD_DEFAULT, n);
    if (!f && h && !strncmp(n, "CGS", 3)) {
        snprintf(b, sizeof b, "SLS%s", n + 3);
        f = dlsym(h, b);
    }
    if (!f) fprintf(stderr, "ppcx: [cgs] native %s not found\n", n);
    return f;
}

#define NSKY(ret, name, args)   \
    static ret(*p_##name) args; \
    if (!p_##name) *(void **)&p_##name = skylight_sym(#name)

/* ---- the connection, and the app's place among the processes ---- */
static u32 g_cid;

/* a key of the guest bundle's Info.plist taken as a boolean (true, YES, 1); 0 when absent or not a bundle */
static int info_bool(const char *key) {
    const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path, *m;
    char ip[PATH_MAX];
    CFURLRef u;
    int r = 0;
    CFStringRef k;
    if (!p || !(m = strrstr(p, ".app/Contents/MacOS/"))) return 0;
    snprintf(ip, sizeof ip, "%.*s.app/Contents/Info.plist", (int)(m - p), p);
    if (!(u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)ip, (CFIndex)strlen(ip), false))) return 0;
    k = CFStringCreateWithCString(0, key, kCFStringEncodingUTF8);
    {
        CFReadStreamRef s = CFReadStreamCreateWithFile(0, u);
        if (s && CFReadStreamOpen(s)) {
            CFPropertyListRef pl = CFPropertyListCreateWithStream(0, s, 0, kCFPropertyListImmutable, 0, 0);
            if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
                CFTypeRef v = CFDictionaryGetValue((CFDictionaryRef)pl, k);
                if (v && CFGetTypeID(v) == CFBooleanGetTypeID())
                    r = CFBooleanGetValue((CFBooleanRef)v);
                else if (v && CFGetTypeID(v) == CFStringGetTypeID())
                    r = CFStringGetIntValue((CFStringRef)v) != 0 ||
                        CFStringCompare((CFStringRef)v, CFSTR("YES"), kCFCompareCaseInsensitive) == 0 ||
                        CFStringCompare((CFStringRef)v, CFSTR("true"), kCFCompareCaseInsensitive) == 0;
                else if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
                    int n = 0;
                    CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n);
                    r = n != 0;
                }
            }
            if (pl) CFRelease(pl);
            CFReadStreamClose(s);
        }
        if (s) CFRelease(s);
    }
    CFRelease(k);
    CFRelease(u);
    return r;
}

/* LSUIElement: an agent app (no Dock icon; menus and windows when it is made active). PPCX_FOREGROUND=1: not. */
static int g_ui_element = -1;

void cgs_set_ui_element(int v) {
    g_ui_element = v ? 1 : 0;
}

int cgs_ui_element(void) {
    if (g_ui_element < 0)
        g_ui_element = (info_bool("LSUIElement") || getenv("PPCX_UI_ELEMENT")) && !getenv("PPCX_FOREGROUND");
    return g_ui_element;
}

/* the app's bundle says LSBackgroundOnly (a boolean, or "1" as SimCity 4's APlayer has it)? Such a helper,
   started by its app, came to the front over it as a foreground app: SimCity's "insert the CD" alert
   sat inactive behind APlayer's menu bar */
static int background_only(void) {
    extern int guest_size_flags(void);
    const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path;
    int sf = guest_size_flags(), r;
    if (sf >= 0 && (sf & 0x400))
        r = 1; /* SIZE: onlyBackground (a CFM daemon) */
    else if (!p || !strstr(p, ".app/Contents/MacOS/"))
        r = p && strstr(p, ".framework/") != 0;
    else
        r = info_bool("LSBackgroundOnly") || info_bool("NSBGOnly"); /* (the old name, as Office 2008's daemons have it) */
    return r && !getenv("PPCX_FOREGROUND");
}

static void make_foreground(void) {
    /* a foreground app: Dock icon, menu bar, activation */
    static int done;

    /* kCurrentProcess */
    struct {
        u32 hi, lo;
    } psn = {0, 2};

    int (*tpt)(void *, u32), (*sfp)(void *);
    void (*sar)(void);
    void *hs;
    if (done) return;
    done = 1;
    if (background_only()) { /* LSBackgroundOnly: no Dock icon, menu bar or activation */
        extern void aen_start(void);
        CGSLOG("[cgs] a background-only application: stays in the background\n");
        aen_start();
        /* Launch Services had checked this process in as a foreground app (the native Apple Event port and
           the window server connection do), which never said it was ready: its Dock tile bounced until the
           launch timed out - a folder icon named "Office" for Office 2004's Database Daemon, a single file in
           the Office folder. It is made a background application and its launch is reported finished.
           PPCX_NO_BGTRANSFORM=1: as before. */
        if (!getenv("PPCX_NO_BGTRANSFORM")) {
            void *h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices",
                RTLD_LAZY | RTLD_GLOBAL);
            int (*tp)(void *, u32) = 0;
            void (*sr)(void) = 0;
            if (h) {
                *(void **)&tp = dlsym(h, "TransformProcessType");
                *(void **)&sr = dlsym(h, "_SignalApplicationReady");
            }
            {
                int a = tp ? tp(&psn, 2 /* kProcessTransformToBackgroundApplication */) : -999;
                if (sr) sr();
                CGSLOG("[cgs] made a background application: %d\n", a);
            }
        }
        return;
    }
    /* the Apple Event port first: Launch Services sends the launch-time event (a document's odoc) when the
       app becomes a foreground app and says it is ready; with the port registered only afterwards it was
       lost, and Word opened its Project Gallery instead of the document (PPCX_AE_LATE=1: as before) */
    if (!getenv("PPCX_AE_LATE")) {
        extern void aen_start(void);
        aen_start();
    }
    hs =
        dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
    *(void **)&tpt = hs ? dlsym(hs, "TransformProcessType") : 0;
    *(void **)&sfp = hs ? dlsym(hs, "SetFrontProcess") : 0;
    *(void **)&sar = hs ? dlsym(hs, "_SignalApplicationReady") : 0;
    { /* an agent app (LSUIElement) becomes a UI element: no Dock icon, as on 10.6 */
        int a = tpt ? tpt(&psn, cgs_ui_element() ? 4 /* kProcessTransformToUIElementApplication */
                                                 : 1 /* ...ToForegroundApplication */)
                    : -999;
        int b = (getenv("OAH_NO_SETFRONT") || !sfp) ? 0 : sfp(&psn);
        CGSLOG("[cgs] TransformProcessType %d SetFrontProcess %d\n", a, b);
    }
    if (sar && !getenv("OAH_NO_SIGREADY")) sar();
    { /* the host's AppKit for the menu bar and activation (appkit.c): the app's name for now */
        extern void appkit_start(const char *);
        const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path, *b = strrchr(p, '/');
        char nm[256];
        const char *m;
        snprintf(nm, sizeof nm, "%s", b ? b + 1 : p);
        /* in a bundle: the bundle's name (Foo.app/Contents/MacOS/foo -> Foo) */
        if ((m = strrstr(p, ".app/Contents/MacOS/"))) {
            const char *s0 = m;
            while (s0 > p && s0[-1] != '/') s0--;
            snprintf(nm, sizeof nm, "%.*s", (int)(m - s0), s0);
        }
        appkit_start(nm);
    }
    /* Apple Events from native senders (aen.c) */
    {
        extern void aen_start(void);
        aen_start();
    }
    /* drops from this Mac onto our windows (dnd.c) */
    {
        extern void dnd_start(void);
        dnd_start();
    }
}

static u32 cgs_cid(void) {
    if (!g_cid) {
        NSKY(int, CGSMainConnectionID, (void));
        g_cid = p_CGSMainConnectionID ? (u32)p_CGSMainConnectionID() : 0;
        CGSLOG("[cgs] native connection %u\n", g_cid);
    }
    return g_cid;
}

u32 cgs_native_cid(void) {
    return cgs_cid();
}

/* (a window server connection made: an application, not a tool) */
int cgs_connected(void) {
    return g_cid != 0;
}

/* ---- handlers ---- */
typedef void (*cgs_fn)(cpu_t *c);
#define H(name) static void h_##name(cpu_t *c)

H(_CGSDefaultConnection) {
    R(3) = cgs_cid();
}

H(CGSInitialize) {
    cgs_cid();
    R(3) = 0;
}

static u32 g_vcid = 0x40000000u;

static int cgs_is_ours(u32 id) {
    return id == cgs_cid() || (id > 0x40000000u && id <= g_vcid);
}

/* (attrs, CGSConnectionID *out) */
H(CGSNewConnection) {
    u32 id = ++g_vcid;
    cgs_cid();
    if (R(4)) st32(R(4), id);
    R(3) = 0;
}

H(CGSServerIsConnected) {
    R(3) = 1;
}

H(CGSConnectionGetPID) { /* (cid, pid_t *) */
    NSKY(int, CGSConnectionGetPID, (int, pid_t *));
    pid_t p = 0;
    int e = 0;
    if (cgs_is_ours(R(3)))
        p = getpid();
    else
        e = p_CGSConnectionGetPID ? p_CGSConnectionGetPID((int)R(3), &p) : 1000;
    if (!e && R(4)) st32(R(4), (u32)p);
    R(3) = (u32)e;
}

/* the guest's window server notification procs (CGSRegisterNotifyProc(proc, type, arg)): kept, so display
   reconfigurations can be told to 10.6's CoreGraphics (cgs_notify) */
static struct {
    ga_t proc, type, arg;
} g_nproc[256];

static int g_nnproc;

H(CGSRegisterNotifyProc) {
    int i;
    for (i = 0; i < g_nnproc; i++)
        if (g_nproc[i].proc == ga_of(R(3)) && g_nproc[i].type == ga_of(R(4)) && g_nproc[i].arg == ga_of(R(5))) break;
    if (i == g_nnproc && g_nnproc < 256) {
        g_nproc[g_nnproc].proc = ga_of(R(3));
        g_nproc[g_nnproc].type = ga_of(R(4));
        g_nproc[g_nnproc].arg = ga_of(R(5));
        g_nnproc++;
        if (g_cgslog > 0) {
            const char *guest_where(u32, char *, int);
            char w[128];
            CGSLOG("[cgs] notify proc %s for type %llu (arg %08llx)\n", guest_where(R(3), w, sizeof w), (u64)R(4),
                (u64)R(5));
        }
    }
    R(3) = 0;
}

H(CGSRemoveNotifyProc) {
    int i;
    for (i = 0; i < g_nnproc; i++)
        if (g_nproc[i].proc == ga_of(R(3)) && g_nproc[i].type == ga_of(R(4)) && g_nproc[i].arg == ga_of(R(5))) {
            g_nproc[i] = g_nproc[--g_nnproc];
            break;
        }
    R(3) = 0;
}

/* call the procs registered for type: proc(type, data, length, arg) as guest code; data copied to guest memory */
void cgs_notify(cpu_t *c, u32 type, const void *data, u32 len) {
    int i, n = g_nnproc;
    ga_t a[4], g = 0;
    __typeof__(g_nproc) l;
    memcpy(l, g_nproc, sizeof l);
    if (len && (g = mem_alloc(0, len, MEM_ANYWHERE))) mem_copyout(g, data, len);
    for (i = 0; i < n; i++)
        if (l[i].type == type) {
            a[0] = type;
            a[1] = g;
            a[2] = len;
            a[3] = l[i].arg;
            guest_call(c, l[i].proc, 4, a);
        }
    if (g) mem_free(g, len);
    CGSLOG("[cgs] notification %u (%u bytes) told\n", type, len);
}

/* displays */
H(CGMainDisplayID) {
    R(3) = CGMainDisplayID();
}

static CGDirectDisplayID disp_map(u32 id) { /* (see cgs_call1: an unknown display is the main one) */
    extern int cgs_display_known(CGDirectDisplayID);
    return (!id || (!cgs_display_known(id) && !getenv("PPCX_NO_DISPLAYMAP"))) ? CGMainDisplayID() : id;
}

/* a mode the guest switched to but the display kept (scaled full screen: cgs_win.h) is what the main display
   reports while it lasts, as the switched display would have (the game sizes its windows and maps the mouse by it) */
static int g_req_w, g_req_h; /* (cgs_win.h) */
extern int g_notch_top;

static CGRect disp_bounds(u32 id) {
    CGDirectDisplayID d = disp_map(id);
    CGRect b = CGDisplayBounds(d);
    if (g_req_w > 0 && g_req_h > 0 && d == CGMainDisplayID() && !getenv("PPCX_NO_VIRTMODE")) {
        b.size.width = g_req_w;
        b.size.height = g_req_h;
    } else if (g_blue && g_notch_top > 0) {
        if (d == CGMainDisplayID()) {
            if (b.size.height > g_notch_top + 200) b.size.height -= g_notch_top;
        } else
            b.origin.y -= g_notch_top;
    }
    return b;
}

/* CGDisplayBitsPerPixel: today's answer for an extended-range panel is 64 (16-bit float channels); a 10.6-era
   game checked for 32 ("needs millions of colours") or set up 64-bit surfaces. At most 32 here, as the guest's
   window and full-screen buffers are 8 bits a channel. PPCX_NO_BPP32=1: as this Mac says. */
size_t CGDisplayBitsPerPixel(CGDirectDisplayID); /* (gone from the SDK headers, still in CoreGraphics) */

H(CGDisplayBitsPerPixel) {
    size_t b = CGDisplayBitsPerPixel(disp_map(R(3)));
    R(3) = ga_of((b > 32 && !getenv("PPCX_NO_BPP32") ? 32 : b));
}

/* The gamma table: 10.6's CoreGraphics reads it from its own display table (empty here): kCGErrorFailure, and
   games' fades (CGGetDisplayTransferByTable, then a darker table) gave up or logged errors. Read from this Mac.
   Setting is answered as done without changing the screen: a translated game that hung mid-fade left no black
   screen behind. PPCX_GAMMA_SET=1 sets it for real. */
H(CGGetDisplayTransferByTable) { /* (display, capacity, red *, green *, blue *, count *) */
    CGGammaValue r[1024], g[1024], b[1024];
    uint32_t cap = R(4) > 1024 ? 1024 : R(4), n = 0, i;
    CGError e = CGGetDisplayTransferByTable(disp_map(R(3)), cap, r, g, b, &n);
    if (!e)
        for (i = 0; i < n; i++) {
            if (R(5)) put_float(ga_of(R(5)) + 4 * i, r[i]);
            if (R(6)) put_float(ga_of(R(6)) + 4 * i, g[i]);
            if (R(7)) put_float(ga_of(R(7)) + 4 * i, b[i]);
        }
    if (R(8)) st32(R(8), e ? 0 : n);
    R(3) = (u32)e;
}

H(CGSetDisplayTransferByTable) { /* (display, count, red *, green *, blue *) */
    if (getenv("PPCX_GAMMA_SET") && R(4) <= 1024) {
        CGGammaValue r[1024], g[1024], b[1024];
        u32 i, v;
        for (i = 0; i < R(4); i++) {
            v = ld32(R(5) + 4 * i);
            memcpy(&r[i], &v, 4);
            v = ld32(R(6) + 4 * i);
            memcpy(&g[i], &v, 4);
            v = ld32(R(7) + 4 * i);
            memcpy(&b[i], &v, 4);
        }
        R(3) = (u32)CGSetDisplayTransferByTable(disp_map(R(3)), R(4), r, g, b);
        return;
    }
    R(3) = 0;
}

H(CGDisplayPixelsWide) {
    R(3) = (g_req_w > 0 && disp_map(R(3)) == CGMainDisplayID() && !getenv("PPCX_NO_VIRTMODE"))
               ? (u32)g_req_w
               : ga_of(CGDisplayPixelsWide(disp_map(R(3))));
}

H(CGDisplayPixelsHigh) {
    CGDirectDisplayID d = disp_map(R(3));
    u32 h = (g_req_h > 0 && d == CGMainDisplayID() && !getenv("PPCX_NO_VIRTMODE")) ? (u32)g_req_h
                                                                                   : (u32)CGDisplayPixelsHigh(d);
    if (g_blue && g_notch_top > 0 && d == CGMainDisplayID() && !(g_req_h > 0 && !getenv("PPCX_NO_VIRTMODE")) &&
        h > (u32)g_notch_top + 200)
        h -= (u32)g_notch_top;
    R(3) = h;
}

/* 32-bit: CGRect returned through r3, display in r4; 64-bit: display in r3, returned in f1-f4 */
H(CGDisplayBounds) {
    CGRect b = disp_bounds(WSZ == 8 ? R(3) : R(4));
    if (WSZ == 8) {
        memcpy(&c->fpr[1], &b, 32);
        return;
    }
    put_rect(ga_of(R(3)), (float)b.origin.x, (float)b.origin.y, (float)b.size.width, (float)b.size.height);
}

static int displays(u32 max, CGDirectDisplayID *ids, u32 *cnt) {
    /* a program not started through Launch Services gets an empty active list: then the online ones */
    int e = CGGetActiveDisplayList(max, ids, cnt);
    if (e || !*cnt) e = CGGetOnlineDisplayList(max, ids, cnt);
    return e;
}

H(CGGetActiveDisplayList) { /* (max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, k, max = R(3) > 32 ? 32 : R(3);
    int e = displays(R(4) ? max : 32, ids, &n);
    for (k = 0; R(4) && k < n; k++) st32(R(4) + 4 * k, ids[k]);
    if (R(5)) st32(R(5), n);
    R(3) = (u32)e;
}

H(CGGetOnlineDisplayList) {
    h_CGGetActiveDisplayList(c);
}

H(CGDisplayRotation) {
    double d = CGDisplayRotation(disp_map(R(3)));
    memcpy(&c->fpr[1], &d, 8);
}

/* the event plumbing HIToolbox needs at start-up */
H(__CPSRegisterWithServer) { /* (flags?, ProcessSerialNumber *out, ...) */

    struct {
        u32 hi, lo;
    } psn = {0, 0};

    int (*gcp)(void *);
    void *hs =
        dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
    int err;
    make_foreground();
    *(void **)&gcp = hs ? dlsym(hs, "GetCurrentProcess") : 0;
    err = gcp ? gcp(&psn) : -1;
    if (R(4)) {
        st32(R(4), psn.hi);
        st32(R(4) + 4, psn.lo);
    }
    CGSLOG("[cgs] CPSRegisterWithServer -> psn %u.%u (err %d)\n", psn.hi, psn.lo, err);
    R(3) = (err == 0 && psn.lo) ? 0 : 1003;
}

/* () -> a guest CFMachPort (HIToolbox installs its event source only then) */
H(CGWindowServerCFMachPort) {
    static ga_t gmp;
    if (!gmp) {
        u32 f = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
        ga_t a[5];
        u32 p = mach_new_port();
        if (f && p) {
            a[0] = 0;
            a[1] = p;
            a[2] = 0;
            a[3] = 0;
            a[4] = 0;
            gmp = guest_call(c, f, 5, a);
        }
        CGSLOG("[cgs] CGWindowServerCFMachPort -> %08llx (port %#x)\n", (u64)gmp, p);
    }
    R(3) = gmp;
}

/* ---- displays ---- */
static CGRect g_desk; /* the union of the displays */
static int g_rows, g_rb; /* desktop-sized buffers: rows, bytes per row */

static void desk_init(void) {
    CGDirectDisplayID ids[16];
    u32 n = 0, i;
    if (g_rb) return;
    displays(16, ids, &n);
    for (i = 0; i < n; i++) g_desk = i ? CGRectUnion(g_desk, CGDisplayBounds(ids[i])) : CGDisplayBounds(ids[i]);
    if (g_desk.size.width < 640) g_desk.size.width = 1920;
    if (g_desk.size.height < 480) g_desk.size.height = 1200;
    /* Programs keep a window's address and row length, so neither can grow with the desktop later. Classic runs for
       days and its menu bar follows the display: room for the widest one Mac OS 9 can have. ponytail: other programs'
       windows end at the desktop's size when they started; give each window its own row length if that matters */
    n = g_blue && g_desk.size.width < 3840 ? 3840 : (u32)g_desk.size.width;
    i = g_blue && g_desk.size.height < 2160 ? 2160 : (u32)g_desk.size.height;
    g_rb = (int)((n + 64) * 4 + 63) & ~63;
    g_rows = (int)i + 64;
}

static void put_ids(ga_t ga, ga_t gcnt, const CGDirectDisplayID *ids, u32 n, u32 max) {
    u32 k;
    for (k = 0; ga && k < n && k < max; k++) st32(ga + 4 * k, ids[k]);
    if (gcnt) st32(gcnt, n);
}

H(CGSGetActiveDisplayList) { /* (max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(3) > 32 ? 32 : R(3);
    int e = displays(R(4) ? max : 0, R(4) ? ids : 0, &n);
    put_ids(ga_of(R(4)), ga_of(R(5)), ids, n, max);
    R(3) = (u32)e;
}

H(CGSGetDisplayBounds) { /* (display, CGRect *): display 0 is the main one to 10.6 */
    CGRect b = disp_bounds(R(3));
    put_rect(ga_of(R(4)), (float)b.origin.x, (float)b.origin.y, (float)b.size.width, (float)b.size.height);
    R(3) = 0;
}

H(CGSDisplayMappingChangedSeed) {
    R(3) = 1;
}

H(CGSIsZoomed) {
    if (R(4)) st8(R(4), 0);
    R(3) = 0;
}

/* +[NSScreen screens] gives up on 0 */
H(CGSGetNumberOfDisplays) {
    CGDirectDisplayID ids[32];
    u32 n = 0;
    displays(32, ids, &n);
    R(3) = n;
}

H(CGSGetCurrentDisplayMode) { /* (display, int *) */
    NSKY(int, CGSGetCurrentDisplayMode, (u32, int *));
    int m = 1;
    if (!p_CGSGetCurrentDisplayMode || p_CGSGetCurrentDisplayMode(R(3), &m)) m = 1;
    st32(R(4), (u32)m);
    R(3) = 0;
}

/* QD's format index: 4 = 32 bpp. OAH_GD_DEPTH=16 reports the display (not windows) as 16 bpp (index 3):
   Kid Pix Deluxe 4 refuses to start without a "thousands of colors" screen (the launcher sets it). */
H(CGSGetDisplayDepth) {
    static int gdd = -1;
    if (gdd < 0) {
        const char *v = getenv("OAH_GD_DEPTH");
        gdd = v ? atoi(v) : 0;
    }
    st32(R(4), gdd == 16 ? 3 : 4);
    R(3) = 0;
}

H(CGSGetWindowDepth) {
    st32(R(5), 4);
    R(3) = 0;
}

/* the screen memory handed out (cgs_win.h shows it: "screen memory") */
static ga_t g_fb;

static ga_t desk_fb(void) {
    desk_init();
    if (!g_fb) g_fb = mem_alloc(0x40000000u, (u32)g_rows * (u32)g_rb, MEM_ANYWHERE);
    return g_fb;
}

static void fb_watch(void);

/* (display, CGPoint, void **): the address of the pixel at a point. 10.5's DigitalColor Meter copies what is under the
   pointer from there each time it draws (NULL: it crashed at its start): that much of the screen is put there first.
   ponytail: 256 points right and down of the point, the most its window shows */
H(CGSGetDisplayAddress) {
    CGPoint p = arg_point(c, 1);
    ga_t out = ga_of(R(6)), fb = desk_fb(), at;
    CGRect d = disp_bounds(R(3));
    CGImageRef im;
    CGContextRef x;
    CGColorSpaceRef cs;
    int px = (int)(p.x - d.origin.x), py = (int)(p.y - d.origin.y), w = 256, h = 256;
    if (!fb || !out || !mem_mapped(out, WSZ)) {
        R(3) = 1000;
        return;
    }
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > g_rb / 4 - 1) px = g_rb / 4 - 1;
    if (py > g_rows - 1) py = g_rows - 1;
    if (w > g_rb / 4 - px) w = g_rb / 4 - px;
    if (h > g_rows - py) h = g_rows - py;
    at = fb + (u32)py * (u32)g_rb + 4 * (u32)px;
    im = CGWindowListCreateImage(CGRectMake(d.origin.x + px, d.origin.y + py, w, h), kCGWindowListOptionOnScreenOnly,
        kCGNullWindowID, kCGWindowImageNominalResolution);
    if (im && (cs = CGColorSpaceCreateDeviceRGB())) {
        if ((x = CGBitmapContextCreate(GPTR(at), (size_t)w, (size_t)h, 8, (size_t)g_rb, cs,
                 kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Big))) {
            CGContextDrawImage(x, CGRectMake(0, 0, w, h), im);
            CGContextRelease(x);
        }
        CGColorSpaceRelease(cs);
    }
    if (im) CGImageRelease(im);
    stp(out, at);
    R(3) = 0;
}

/* no framebuffer: a private desktop-sized buffer, shown while the display is captured (fb_thread) */
H(CGSGetDisplayBaseAddress) {
    stp(R(4), desk_fb());
    fb_watch();
    R(3) = 0;
}

H(CGSGetDisplayRowBytes) {
    desk_init();
    st32(R(4), (u32)g_rb);
    R(3) = 0;
}

H(CGGetDisplaysWithRect) { /* (CGRect by value in r3-r6, max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(7) > 32 ? 32 : R(7);
    R(3) = (u32)CGGetDisplaysWithRect(arg_rect(c, 0, 1), R(8) ? max : 0, R(8) ? ids : 0, &n);
    put_ids(ga_of(R(8)), ga_of(R(9)), ids, n, max);
}

H(CGGetDisplaysWithPoint) { /* (CGPoint by value in r3-r4, max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(5) > 32 ? 32 : R(5);
    R(3) = (u32)CGGetDisplaysWithPoint(arg_point(c, 0), R(6) ? max : 0, R(6) ? ids : 0, &n);
    put_ids(ga_of(R(6)), ga_of(R(7)), ids, n, max);
}

H(CGGetDisplaysWithOpenGLDisplayMask) { /* (mask, max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(4) > 32 ? 32 : R(4);
    int e = CGGetDisplaysWithOpenGLDisplayMask((CGOpenGLDisplayMask)R(3), R(5) ? max : 0, R(5) ? ids : 0, &n);
    if ((e || !n) && R(3)) e = displays(R(5) ? max : 0, R(5) ? ids : 0, &n);
    put_ids(ga_of(R(5)), ga_of(R(6)), ids, n, max);
    R(3) = (u32)e;
}

H(CGOpenGLDisplayMaskToDisplayID) { /* (mask) -> CGDirectDisplayID */
    CGDirectDisplayID d = CGOpenGLDisplayMaskToDisplayID((CGOpenGLDisplayMask)R(3));
    if (!d && R(3)) d = CGMainDisplayID();
    R(3) = (u32)d;
}

H(CGSGetDisplaysWithRect) { /* (const CGRect *, max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(4) > 32 ? 32 : R(4);
    int e = R(3) ? CGGetDisplaysWithRect(get_rect(ga_of(R(3))), R(5) ? max : 0, R(5) ? ids : 0, &n) : 1000;
    if (getenv("PPCX_DISPTRACE"))
        fprintf(stderr, "[disp] CGSGetDisplaysWithRect(%g,%g %gx%g, max %u) -> %d, %u displays\n", R(3) ? ldf(R(3)) : 0,
            R(3) ? ldf(R(3) + WSZ) : 0, R(3) ? ldf(R(3) + 2 * WSZ) : 0, R(3) ? ldf(R(3) + 3 * WSZ) : 0, max, e, n);
    put_ids(ga_of(R(5)), ga_of(R(6)), ids, n, max);
    R(3) = (u32)e;
}

H(CGSGetDisplaysWithPoint) { /* (const CGPoint *, max, ids *, count *) */
    CGDirectDisplayID ids[32];
    u32 n = 0, max = R(4) > 32 ? 32 : R(4);
    int e = R(3) ? CGGetDisplaysWithPoint(get_point(ga_of(R(3))), R(5) ? max : 0, R(5) ? ids : 0, &n) : 1000;
    put_ids(ga_of(R(5)), ga_of(R(6)), ids, n, max);
    R(3) = (u32)e;
}

H(CGSGetDisplayPixelEncodingOfLength) { /* (display, char *, len) */
    static const char enc[] = "--------RRRRRRRRGGGGGGGGBBBBBBBB";
    if (R(4) && R(5)) {
        ga_t l = R(5) > sizeof enc ? ga_of(sizeof enc) : ga_of(R(5));
        mem_copyout(R(4), enc, l);
        st8(R(4) + l - 1, 0);
    }
    R(3) = R(4) && R(5) ? 0 : 1001;
}

/* (10.6's calls the one above; 10.4's asks its window server) */
H(CGSGetDisplayPixelEncoding) {
    R(5) = 0x41;
    h_CGSGetDisplayPixelEncodingOfLength(c);
}

H(CGSGetNumberOfDisplayModes) { /* (display, int *) */
    NSKY(int, CGSGetNumberOfDisplayModes, (u32, int *));
    int n = 0, e = p_CGSGetNumberOfDisplayModes ? p_CGSGetNumberOfDisplayModes(R(3), &n) : 1000;
    if (R(4)) st32(R(4), e ? 0 : (u32)n);
    R(3) = (u32)e;
}

/* Mac OS 9 changes a display (Classic, g_blue) inside a configuration of the window server's. The guest's is a number
   here; one at a time, as TBE does it. For other programs as before: nothing is begun, and the display isn't switched
   (cgs_win.h: full-screen windows are scaled) */
static void *g_dcfg;

H(CGSBeginDisplayConfiguration) { /* (CGSDisplayConfigRef *) */
    NSKY(int, CGSBeginDisplayConfiguration, (void **));
    int e = 0;
    if (g_blue && R(3)) {
        g_dcfg = 0;
        e = p_CGSBeginDisplayConfiguration ? p_CGSBeginDisplayConfiguration(&g_dcfg) : 1000;
        st32(R(3), g_dcfg ? 1 : 0);
    }
    R(3) = (u32)e;
}

/* macOS lists some sizes twice, and refuses those without flag 1 only when the configuration is completed: the usable
 * one of that size, or -1 */
static int mode_usable(u32 disp, int mode) {
    NSKY(int, CGSGetNumberOfDisplayModes, (u32, int *));
    NSKY(int, CGSGetDisplayModeDescriptionOfLength, (u32, u32, void *, u32));
    u32 a[0x80], b[0x80];
    int i, n = 0;
    if (!p_CGSGetNumberOfDisplayModes || !p_CGSGetDisplayModeDescriptionOfLength ||
        p_CGSGetNumberOfDisplayModes(disp, &n) || p_CGSGetDisplayModeDescriptionOfLength(disp, (u32)mode, a, 0xc8))
        return -1;
    if (a[1] & 1) return mode;
    for (i = 0; i < n; i++)
        if (!p_CGSGetDisplayModeDescriptionOfLength(disp, (u32)i, b, 0xc8) && (b[1] & 1) && b[2] == a[2] &&
            b[3] == a[3])
            return i;
    return -1;
}

H(CGSConfigureDisplayMode) { /* (ref, display, mode) */
    NSKY(int, CGSConfigureDisplayMode, (void *, u32, int));
    int m = g_dcfg ? mode_usable(R(4), (int)R(5)) : -1;
    R(3) = m < 0 || !p_CGSConfigureDisplayMode ? 1001 : (u32)p_CGSConfigureDisplayMode(g_dcfg, R(4), m);
}

H(CGSConfigureDisplayOrigin) { /* (ref, display, x, y) */
    NSKY(int, CGSConfigureDisplayOrigin, (void *, u32, int, int));
    R(3) = !g_dcfg || !p_CGSConfigureDisplayOrigin
               ? 0
               : (u32)p_CGSConfigureDisplayOrigin(g_dcfg, R(4), (int)R(5), (int)R(6));
}

H(CGSCancelDisplayConfiguration) {
    NSKY(int, CGSCancelDisplayConfiguration, (void *));
    int e = !g_dcfg || !p_CGSCancelDisplayConfiguration ? 1001 : p_CGSCancelDisplayConfiguration(g_dcfg);
    g_dcfg = 0;
    R(3) = (u32)e;
}

/* 0 for this program only: the display goes back when it ends; 1 for the session */
static u32 dcfg_complete(int option) {
    NSKY(int, CGSCompleteDisplayConfigurationWithOption, (void *, int));
    int e = !g_dcfg || !p_CGSCompleteDisplayConfigurationWithOption
                ? 0
                : p_CGSCompleteDisplayConfigurationWithOption(g_dcfg, option);
    g_dcfg = 0;
    if (!e && g_blue) {
        void appkit_notch_refresh(void);
        appkit_notch_refresh();
    }
    return (u32)e;
}

H(CGSCompleteDisplayConfiguration) {
    R(3) = dcfg_complete(0);
}

/* (never for good) */
H(CGSCompleteDisplayConfigurationWithOption) {
    R(3) = dcfg_complete((int)R(4) ? 1 : 0);
}

/* (display, mode, desc *, length): the host's, turned by the guest's TransportToHost */
H(CGSGetDisplayModeDescriptionOfLength) {
    NSKY(int, CGSGetDisplayModeDescriptionOfLength, (u32, u32, void *, u32));
    static u32 conv;
    u8 nb[0x200];
    u32 most = O64(0xc8, 0x200), len = R(6) > most ? most : R(6), m, hb, nbg;
    ga_t a[2];
    int err;
    if (!conv) conv = guest_sym("CoreGraphics", "_CGSDisplayModeDescriptionTransportToHost");
    memset(nb, 0, sizeof nb);
    err = p_CGSGetDisplayModeDescriptionOfLength ? p_CGSGetDisplayModeDescriptionOfLength(R(3), R(4), nb, 0xc8) : 1000;
    /* today's displays say 64 bits per pixel; Classic looks for the 32 a display of 10.6 had */
    if (!err && g_blue && ((u32 *)nb)[6] == 64) {
        u32 *d = (u32 *)nb;
        d[4] = 4;
        d[5] = d[2] * 4;
        d[6] = 32;
        d[7] = 8;
        memset(d + 12, 0, 0x40);
        strcpy((char *)(d + 12), "--------RRRRRRRRGGGGGGGGBBBBBBBB");
    }
    if (!err && conv && R(5)) {
        ga_t dst = ga_of(R(5));
        m = guest_scratch_mark();
        hb = guest_scratch(0x200);
        nbg = guest_scratch(0x200);
        mem_copyout(nbg, nb, 0x200);
        a[0] = hb;
        a[1] = nbg;
        guest_call(c, conv, 2, a);
        memmove(GPTR(dst), GPTR(hb), len);
        guest_scratch_release(m);
    }
    R(3) = (u32)err;
}

H(CGSGetDockRectWithReason) { /* (cid, CGRect *, int *reason) */
    NSKY(int, CGSGetDockRectWithReason, (u32, CGRect *, int *));
    CGRect r = CGRectZero;
    int why = 0;
    if (p_CGSGetDockRectWithReason) p_CGSGetDockRectWithReason(cgs_cid(), &r, &why);
    put_rect(ga_of(R(4)), (float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height);
    if (R(5)) st32(R(5), (u32)why);
    R(3) = 0;
}

/* 16: AppKit orders status items itself */
H(CGSServerOperationState) {
    R(3) = (R(3) == 16 && !getenv("OAH_NO_STATUSBAR")) ? 1 : 0;
}

/* accepted, not delivered yet: notify procs */
H(CGSAcceptOK) {
    R(3) = 0;
}

/* ---- live input state (10.6 read it from the window server's scoreboard page) ---- */
/* (the combined session state: the hardware's buttons and posted clicks - a remote desktop's or an accessibility
   tool's click did not show to a game that polls, SimCity 4) */
static volatile int g_synth_mouse_on;
static volatile unsigned g_synth_btn;
static volatile float g_synth_x, g_synth_y;

void cgs_synth_mouse(int on, unsigned btn, float x, float y) {
    g_synth_x = x;
    g_synth_y = y;
    g_synth_btn = btn;
    g_synth_mouse_on = on;
}

static unsigned btn_hid(void) {
    unsigned m = 0;
    int b;
    CGEventSourceStateID st;
    if (g_synth_mouse_on) return g_synth_btn;
    st = getenv("PPCX_BTN_HIDONLY") ? kCGEventSourceStateHIDSystemState : kCGEventSourceStateCombinedSessionState;
    for (b = 0; b < 5; b++)
        if (CGEventSourceButtonState(st, (CGMouseButton)b)) m |= 1u << b;
    return m;
}

/* Button / StillDown / WaitMouseUp */
H(Button) {
    R(3) = btn_hid() & 1;
}

/* the server numbers buttons from bit 1 */
H(CGSGetCurrentMouseButtonState) {
    if (R(4)) st32(R(4), (btn_hid() & 0x1f) << 1);
    R(3) = 0;
}

H(GetCurrentButtonState) {
    R(3) = btn_hid() & 0x1f;
}

/* r3: 0 the session's state (CGEventSourceButtonState), 1 the HID system's */
H(CGSInputButtonState) {
    if (g_synth_mouse_on) {
        R(3) = (R(3) <= 1 && R(4) < 5) ? ((g_synth_btn >> R(4)) & 1) : 0;
        return;
    }
    R(3) = (R(3) <= 1 && R(4) < 32)
               ? (CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, (CGMouseButton)R(4)) ? 1 : 0)
               : 0;
}

/* pad.c: a game controller's */
int pad_down(int k);
unsigned pad_flags(void);

H(CGSInputModifierKeyState) { /* (source?, modifier index) -> Boolean down */
    static const u32 mask[8] = {0x10000, 0x20000, 0x40000, 0x80000, 0x100000, 0x200000, 0x400000, 0x800000};
    R(3) = R(4) < 8
               ? (((CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) | pad_flags()) & mask[R(4)]) != 0)
               : 0;
}

/* (state, key code) -> held: what Classic's GetKeys asks, or keys seem to go up at once in games */
H(CGSInputKeyState) {
    R(3) = R(4) < 128 &&
           (pad_down((int)R(4)) || CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, (CGKeyCode)R(4)));
}

/* A game that polls GetKeys once a frame misses a tap between two frames (Halo's menus, ~45 ms apart, took one
   arrow press in two): keys are sampled every 8 ms from the first GetKeys on, and a press shows as held for
   150 ms at least (rhost's latch). PPCX_NO_KEYLATCH=1: the keys as they are at the call. */
static volatile double g_kdown[128];

static double kl_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void *kl_thread(void *a) {
    (void)a;
    for (;;) {
        int k;
        double t = kl_now();
        for (k = 0; k < 128; k++)
            if (pad_down(k) || CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, (CGKeyCode)k)) g_kdown[k] = t;
        usleep(8000);
    }
    return 0;
}

/* How long since the last input: the guest looked in the window server's shared memory, which it does not have, and
   the answer was whatever f1 held (an idle timer fired at once, or never). type over 30: any input.
   CGEventSourceSecondsSinceLastEventType and ...CounterForEventType (guest.c's hooks) are the public ones. */
static CGEventType ev_type(u32 t) {
    return t > 0x1e ? kCGAnyInputEventType : (CGEventType)t;
}

static void ev_secs(cpu_t *c, int state, u32 type) {
    double d = CGEventSourceSecondsSinceLastEventType((CGEventSourceStateID)state, ev_type(type));
    memcpy(&c->fpr[1], &d, 8);
}

H(CGSSecondsSinceLastInputEvent) {
    ev_secs(c, kCGEventSourceStateCombinedSessionState, R(3));
}

void cgs_fix_evsecs(cpu_t *c) {
    ev_secs(c, (int)R(3), R(4));
    hook_skip(0);
}

void cgs_fix_evcount(cpu_t *c) {
    hook_skip(CGEventSourceCounterForEventType((CGEventSourceStateID)(int)R(3), ev_type(R(4))));
}

/* Secure event input (EnableSecureEventInput; a Cocoa password field turns it on while it has the focus): other
   programs do not see what is typed. This Mac's own, on or off once each - the guest's HIToolbox counts.
   PPCX_NO_SECUREINPUT=1: accepted without effect, as before. */
/* (Carbon's) */
extern int EnableSecureEventInput(void), DisableSecureEventInput(void);
extern unsigned char IsSecureEventInputEnabled(void);

H(CGSSetSecureEventInput) { /* (connection, bool) */
    static int on;
    int want = (R(4) & 0xff) != 0;
    if (want != on && !getenv("PPCX_NO_SECUREINPUT")) {
        if (want)
            EnableSecureEventInput();
        else
            DisableSecureEventInput();
        on = want;
        CGSLOG("[cgs] secure event input %s\n", on ? "on" : "off");
    }
    R(3) = 0;
}

H(CGSIsSecureEventInputSet) {
    R(3) = IsSecureEventInputEnabled() ? 1 : 0;
}

H(CGSGetKeys) { /* (KeyMap *): keys held now, bit order as 10.6 */
    u8 b[16];
    int k;
    static int latch = -1;
    double t = 0;
    memset(b, 0, 16);
    if (latch < 0) {
        pthread_t th;
        latch = !getenv("PPCX_NO_KEYLATCH") && !pthread_create(&th, 0, kl_thread, 0);
        if (latch) pthread_detach(th);
    }
    if (latch) t = kl_now();
    for (k = 0; k < 128; k++) {
        int dn = pad_down(k) || CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, (CGKeyCode)k);
        if (dn || (latch && t - g_kdown[k] < 0.15)) {
            b[k >> 3] |= (u8)(1 << (k & 7));
            if (!dn) g_kdown[k] = 0;
        }
    }
    if (R(3))
        for (k = 0; k < 4; k++)
            st32(R(3) + 4 * (u32)k,
                (u32)b[4 * k] << 24 | (u32)b[4 * k + 1] << 16 | (u32)b[4 * k + 2] << 8 | b[4 * k + 3]);
    R(3) = 0;
}

int cgs_fs_map(CGPoint *p);
void cgs_mbm_map(CGPoint *p);
/* (the menu map too: Photoshop CS2's menu tracking also asks where the pointer is - unmapped, the pointer resting on
   the left part of the native "File" title was on the guest's wider bold "Photoshop" title, and its app menu
   replaced File's a moment after File opened: user report with a screen recording) */
static int g_warp_valid;
static CGPoint g_warp_guest, g_warp_host;

static CGPoint mouse_now(void) {
    if (g_synth_mouse_on) return CGPointMake(g_synth_x, g_synth_y);
    CGEventRef e = CGEventCreate(0);
    CGPoint p = e ? CGEventGetLocation(e) : CGPointZero;
    if (e) CFRelease(e);
    /* Preserve exact sub-pixel guest position after a scaled CGWarpMouseCursorPosition until the pointer actually
     * moves. */
    if (g_warp_valid) {
        if (fabs(p.x - g_warp_host.x) < 0.5 && fabs(p.y - g_warp_host.y) < 0.5) return g_warp_guest;
        g_warp_valid = 0;
    }
    if (g_blue && g_notch_top > 0) p.y -= g_notch_top;
    cgs_fs_map(&p);
    if (!getenv("PPCX_NO_MBMAPPOLL")) cgs_mbm_map(&p);
    return p;
}

/* (returns a CGPoint: through r3; 64-bit: 16 bytes or less come back in r3 and r4) */
H(CGSCurrentInputPointerPosition) {
    CGPoint p = mouse_now();
    if (WSZ == 8) {
        c->gpr[3] = (reg_t)d2u(p.x);
        c->gpr[4] = (reg_t)d2u(p.y);
        return;
    }
    if (R(3)) { put_point(ga_of(R(3)), (float)p.x, (float)p.y); }
    R(3) = 0;
}

H(CGSGetCurrentCursorLocation) {
    CGPoint p = mouse_now();
    if (R(4)) { put_point(ga_of(R(4)), (float)p.x, (float)p.y); }
    R(3) = 0;
}

H(CGSGetSymbolicHotKeyValue) { /* (hotkey, UniChar *, UInt16 *keycode, UInt32 *mods) */
    NSKY(int, CGSGetSymbolicHotKeyValue, (int, unsigned short *, unsigned short *, u32 *));
    unsigned short ch = 0xffff, kc = 0xffff;
    u32 mods = 0;
    int e = p_CGSGetSymbolicHotKeyValue ? p_CGSGetSymbolicHotKeyValue((int)R(3), &ch, &kc, &mods) : 1000;
    if (R(4)) st16(R(4), ch);
    if (R(5)) st16(R(5), kc);
    if (R(6)) st32(R(6), mods);
    R(3) = (u32)e;
}

/* (list, entry size, buffer, capacity, int *count): HIToolbox asks with no buffer for the count, then allocates count
   x 52 bytes on its stack. Unbridged, the call "succeeded" without writing the count: the stack's leftover became
   the size, and Photoshop CS2 died at start for a second user of the Mac (a SIGBUS at a stwux far below the stack).
   No representations: the count is 0. */
H(CGSGetSymbolicHotKeyRepresentationList) {
    if (R(7) && mem_mapped(R(7), 4)) st32(R(7), 0);
    R(3) = 0;
}

H(CGSIsSymbolicHotKeyEnabled) {
    NSKY(int, CGSIsSymbolicHotKeyEnabled, (int));
    R(3) = p_CGSIsSymbolicHotKeyEnabled ? (p_CGSIsSymbolicHotKeyEnabled((int)R(3)) != 0) : 0;
}

/* (PPCX_UPDLOG=1: how long the screen was held still) */
static double g_upd_t0;
static int g_upd_depth;
static void upd_flush_deferred(void);

H(CGSDisableUpdate) {
    NSKY(int, CGSDisableUpdate, (u32));
    if (p_CGSDisableUpdate && !getenv("OAH_NO_DISABLEUPDATE")) p_CGSDisableUpdate(cgs_cid());
    if (!g_upd_depth++) g_upd_t0 = CFAbsoluteTimeGetCurrent();
    R(3) = 0;
}

H(CGSReenableUpdate) {
    NSKY(int, CGSReenableUpdate, (u32));
    if (p_CGSReenableUpdate && !getenv("OAH_NO_DISABLEUPDATE")) p_CGSReenableUpdate(cgs_cid());
    if (g_upd_depth > 0 && !--g_upd_depth) {
        if (getenv("PPCX_UPDLOG"))
            fprintf(stderr, "[upd] screen updates held %.3f s (lr %08llx)\n", CFAbsoluteTimeGetCurrent() - g_upd_t0,
                (u64)c->lr);
        upd_flush_deferred();
    }
    R(3) = 0;
}

/* no guest-visible window properties */
H(CGSGetWindowPropertyNone) {
    if (R(6)) stp(R(6), 0);
    R(3) = 1000;
}

#include "cgs_win.h"

H(CGSGetEventPort) { /* (cid, mach_port_t *): the guest's wake-up port */
    if (!g_blue && !pthread_main_np()) { /* another thread's event loop gets a port nothing posts to */
        static u32 other;
        if (!other) other = mach_new_port();
        if (R(4)) st32(R(4), other);
        R(3) = other ? 0 : 1000;
        return;
    }
    if (!g_ev_gport) {
        u32 p = mach_new_port();
        pthread_mutex_lock(&g_evq_mu);
        g_ev_gport = p;
        pthread_mutex_unlock(&g_evq_mu);
        ev_start();
    }
    if (R(4)) st32(R(4), g_ev_gport);
    R(3) = g_ev_gport ? 0 : 1000;
}

H(CGSExtractEventRecordsFromMessage) {
    R(3) = 0;
}

/* (cid) -> a guest CGEventRef or NULL */
H(CGEventCreateNextEvent) {
    e2e_event_fetch();
    ev_start();
    if (nm_on() && pthread_main_np()) {
        g_nm_safe = 1;
        cgs_mainrl_drain();
        g_nm_safe = 0;
    }
    R(3) = ev_next_guest(c);
}

H(CGSGetNextEventRecordInternal) { /* (cid, CGSEventRecord *, size) */
    static u32 frel;
    ga_t ev;
    u32 sz = R(5) ? R(5) : EVREC_LEN;
    ga_t dst = ga_of(R(4));
    e2e_event_fetch();
    ev_start();
    if (sz > EVREC_LEN) sz = EVREC_LEN;
    if ((ev = ev_next_guest(c))) {
        ga_t a[1];
        memmove(GPTR(dst), GPTR(ev + EVREC), sz);
        if (getenv("PPCX_EVTRACE"))
            fprintf(stderr, "[ev] record %u bytes (asked %llu), type %u, +0x88 %08x\n", sz, (u64)R(5),
                ld32(ev + EVREC + 8), ld32(ev + EVREC + 0x88));
        if (!frel) frel = guest_sym("CoreFoundation", "_CFRelease");
        if (frel) {
            a[0] = ev;
            guest_call(c, frel, 1, a);
        }
    } else if (dst)
        st32(dst + 8, 0);
    R(3) = 0;
}

/* attributes this window server has no match for: accepted */
H(CGSOK) {
    R(3) = 0;
}

/* () -> the login session's dictionary (kCGSSessionUserNameKey, ...UserIDKey, ...OnConsoleKey), the caller's to
   release: this Mac's, as a guest dictionary. Unanswered it was NULL, and iDVD 7 creating a project took the user's
   name from it ("-[NSPlaceholderString initWithString:]: nil argument"). */
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);

H(CGSCopyCurrentSessionDictionary) {
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    R(3) = d ? guest_cf_from_native(c, d) : 0;
    if (d) CFRelease(d);
}

/* the public CGSessionCopyCurrentDictionary is the guest CoreGraphics' own code (it asked 10.6's window server and
   got nothing): a hook (guest.c) answers it the same way. PPCX_NO_SESSIONDICT=1: as before. */
int cgs_sessiondict_on(void) {
    return !getenv("PPCX_NO_SESSIONDICT");
}

void cgs_fix_sessiondict(cpu_t *c) {
    extern void hook_skip(ga_t);
    h_CGSCopyCurrentSessionDictionary(c);
    hook_skip(R(3));
}

#define E(name) {#name, h_##name}

static const struct {
    const char *name;
    cgs_fn fn;
} g_handlers[] = {
    E(_CGSDefaultConnection),
    {"__CGSDefaultConnection", h__CGSDefaultConnection},
    {"CGSMainConnectionID", h__CGSDefaultConnection},
    {"CGSDefaultConnectionForThread", h__CGSDefaultConnection},
    E(CGSInitialize),
    E(CGSNewConnection),
    E(CGSServerIsConnected),
    E(CGSConnectionGetPID),
    E(CGSCopyCurrentSessionDictionary),
    E(CGMainDisplayID),
    E(CGDisplayBounds),
    E(CGDisplayPixelsWide),
    E(CGDisplayPixelsHigh),
    E(CGGetActiveDisplayList),
    E(CGGetOnlineDisplayList),
    E(CGGetDisplaysWithPoint),
    E(CGDisplayRotation),
    E(__CPSRegisterWithServer),
    {"_CPSRegisterWithServer", h___CPSRegisterWithServer},
    E(CGWindowServerCFMachPort),
    E(CGSGetEventPort),
    E(CGSNewWindow),
    E(CGSNewWindowWithOpaqueShape),
    E(CGSReleaseWindow),
    E(CGSOrderWindow),
    {"CGSOrderWindowWithGroup", h_CGSOrderWindow},
    E(CGSOrderPanelIfActive),
    E(CGSSetFrontWindow),
    E(CGSOrderFrontConditionally),
    E(CGSOrderWindowList),
    {"CGSOrderWindowListWithGroups", h_CGSOrderWindowList},
    E(CGSWindowIsOrderedIn),
    E(CGSMoveWindow),
    E(CGSMoveWindowWithGroup),
    E(CGSAddWindowToWindowOrderingGroup),
    E(CGSRemoveWindowFromWindowOrderingGroup),
    E(CGSRemoveFromOrderingGroup),
    E(CGSClearWindowOrderingGroup),
    E(CGSAddWindowToWindowMovementGroup),
    E(CGSRemoveWindowFromWindowMovementGroup),
    E(CGSSetWindowShape),
    {"CGSShapeWindow", h_CGSSetWindowShape},
    {"CGSSetWindowShapeWithWeighting", h_CGSSetWindowShape},
    E(CGSSetWindowOpaqueShape),
    E(CGSLockWindowVisibleRegion),
    E(CGSUnlockWindowVisibleRegion),
    E(CGSWindowVisibleRegionSeed),
    E(CGSGetWindowDirtyRegion),
    E(CGSClearWindowDirtyRegion),
    {"CGSWindowAddRegionToDirtyShape", h_CGSOK},
    E(CGSAddDragRegion),
    E(CGSClearDragRegion),
    E(CGSWindowScrollRegion),
    {"CGSInvalidateWindowShadow", h_CGSOK},
    {"CGContextSynchronize", h_CGSOK},
    {"CGSAddTrackingArea", h_CGSOK},
    E(CGSRemoveTrackingArea),
    E(CGSAddTrackingRect),
    E(CGSAddTrackingAreas),
    E(CGSSetTrackingAreaRect),
    E(CGSRemoveTrackingAreas),
    E(CGSRemoveAllTrackingAreas),
    {"CGSSetTrackingAreaEnabled", h_CGSOK},
    {"CGSSetTrackingAreaShape", h_CGSOK},
    {"CGSCoalesceEventsInMask", h_CGSOK},
    {"CGSSetSymbolicHotKeyEnabled", h_CGSOK},
    {"CGSSetMenuBarHeight", h_CGSOK},
    E(CGSGetWindowBounds),
    E(CGSGetScreenRectForWindow),
    E(CGSGetWindowShape),
    E(CGSGetWindowTags),
    E(CGSGetWindowEventMask),
    {"CGSGetWindowAutofill", h_CGSGetWindowEventMask},
    E(CGSGetWindowWorkspaceIgnoringVisibility),
    E(CGSGetWorkspace),
    E(CGSSetWorkspace),
    E(CGSGetWindowWorkspace),
    E(CGSGetBackgroundEventMask),
    {"CGSGetCoalesceEventsMask", h_CGSGetBackgroundEventMask},
    E(CGSGetWindowType),
    E(CGSGetWindowOwner),
    E(CGSSetWindowOpacity),
    E(CGSGetWindowOpacity),
    E(CGSSetWindowAutofill),
    E(CGSSetWindowAutofillColor),
    E(CGSSetWindowLevel),
    E(CGSSetWindowLevelsForActivation),
    E(CGSGetWindowLevel),
    E(CGSSetWindowAlpha),
    E(CGSSetWindowWarp),
    E(CGSSetWindowBackgroundBlurRadius),
    E(CGSNewCIFilterByName),
    E(CGSSetCIFilterValuesFromDictionary),
    E(CGSAddWindowFilter),
    E(CGSRemoveWindowFilter),
    E(CGSReleaseCIFilter),
    E(CGSNewTransition),
    E(CGSInvokeTransition),
    E(CGSReleaseTransition),
    E(CGSSetWindowTransform),
    E(CGSSetWindowListAlpha),
    E(CGSSetWindowListBrightness),
    E(CGSSetWindowSharingState),
    E(CGSGetWindowSharingState),
    E(CGSGetWindowAlpha),
    E(CGSSetWindowEventMask),
    E(CGSSetWindowTitle),
    E(CGSGetWindowTransform),
    E(CGSCopyWindowColorSpace),
    E(CGSCopyDisplayColorSpace),
    E(CGDisplayBitsPerPixel),
    E(CGGetDisplayTransferByTable),
    E(CGSetDisplayTransferByTable),
    E(CGSFindWindowAndOwner),
    E(CGSGetWindowMouseLocation),
    E(CGSLockWindowBits),
    E(CGSLockWindowRectBits),
    E(CGSLockWindowBackingStore),
    {"CGSUnlockWindowBackingStore", h_CGSOK},
    E(CGSUnlockWindowBits),
    {"CGSUnlockWindowRectBits", h_CGSOK},
    E(CGSFlushWindow),
    {"CGSFlushWindowContentRegion", h_CGSFlushWindow},
    E(CGWindowContextCreate),
    E(CGWindowContextCreateImage),
    E(CGContextFlush),
    E(CGSGetWindowCount),
    {"CGSGetWorkspaceWindowCount", h_CGSGetWindowCount},
    E(CGSGetOnScreenWindowCount),
    E(CGSGetWindowList),
    {"CGSGetWorkspaceWindowList", h_CGSGetWindowList},
    E(CGSGetOnScreenWindowList),
    E(CGSGetWorkspaceWindowCountWithOptionsAndTags),
    E(CGSGetWorkspaceWindowListWithOptionsAndTags),
    E(CGSRegisterMenuBarWindow),
    E(CGSRegisterWindowWithSystemStatusBar),
    E(CGSUnregisterWindowWithSystemStatusBar),
    E(CGSAdjustSystemStatusBarWindows),
    E(CGSAddSurface),
    E(CGSGetConnectionProperty),
    E(CGSSetConnectionProperty),
    E(CGDisplayCurrentMode),
    E(CGDisplayAvailableModes),
    E(CGDisplayBestModeForParameters),
    E(CGDisplayBestModeForParametersAndRefreshRate),
    E(CGDisplaySwitchToMode),
    E(CGDisplayRegisterReconfigurationCallback),
    E(CGDisplayRemoveReconfigurationCallback),
    E(CGDisplayRelease),
    E(CGReleaseAllDisplays),
    E(CGDisplayCapture),
    E(CGDisplayCaptureWithOptions),
    E(CGCaptureAllDisplays),
    E(CGCaptureAllDisplaysWithOptions),
    E(CGSSetSurfaceBounds),
    E(CGSMoveSurface),
    E(CGSGetSurfaceBounds),
    E(CGSSetSurfaceOpacity),
    E(CGSGetSurfaceOpacity),
    E(CGSOrderSurface),
    E(CGSRemoveSurface),
    E(CGSBindSurface),
    E(CGSFlushSurface),
    {"CGSFlushSurfaceWithOptions", h_CGSFlushSurface},
    {"CGSHideBackstopMenuBar", h_CGSOK},
    {"CGSShowBackstopMenuBar", h_CGSOK},
    {"CGSSetMenuBarFilter", h_CGSOK},
    E(GetSystemUIMode),
    E(SetSystemUIMode),
    E(CGSGetSystemDefinedCursorDataSize),
    E(CGSGetSystemDefinedCursorData),
    E(CGSGetRegisteredCursorDataSize),
    E(CGSGetRegisteredCursorData2),
    E(CGSSetSystemDefinedCursor),
    E(CGSSetSystemDefinedCursorWithSeed),
    E(CGSCurrentCursorSeed),
    E(CGSHideCursor),
    E(CGSShowCursor),
    E(CGSObscureCursor),
    E(CGSRevealCursor),
    E(CGSSetCursorFromPremultipliedDataWithSeed),
    E(CGSSetRegisteredCursor),
    E(CGSInitCursor),
    E(CGSSystemSupportsHardwareCursor),
    {"CGSSetWindowShadowAndRimParametersWithStretch", h_CGSOK},
    {"CGSSetWindowShadowAndRimParameters", h_CGSOK},
    {"CGSSetDeferActivation", h_CGSOK},
    {"CGSSetDeferOrdering", h_CGSOK},
    {"CGSSetWindowProperty", h_CGSOK},
    {"CGSSetWindowToReleaseBackingOnOrderOut", h_CGSOK},
    {"CGSSetIgnoreAsFrontWindow", h_CGSOK},
    E(CGSSetWindowTags),
    E(CGSClearWindowTags),
    E(CGSSetHideOnDeact),
    {"CGSAddActivationRegion", h_CGSOK},
    {"CGSClearActivationRegion", h_CGSOK},
    {"CGSRemoveActivationSubregion", h_CGSOK},
    {"CGSAddButtonRegion", h_CGSOK},
    {"CGSAddButtonRegionInWindow", h_CGSOK},
    {"CGSClearButtonRegion", h_CGSOK},
    {"CGSClearButtonRegionInWindow", h_CGSOK},
    {"CGSAddDragRegionInWindow", h_CGSOK},
    {"CGSClearDragRegionInWindow", h_CGSOK},
    E(CGSRemoveDragSubregion),
    {"CGSRemoveDragSubregionInWindow", h_CGSOK},
    {"CGSLastCompletedActivation", h_CGSOK},
    {"CGSWindowDirtyRegionSeed", h_CGSOK},
    E(CGSExtractEventRecordsFromMessage),
    E(CGEventCreateNextEvent),
    E(CGSGetNextEventRecordInternal),
    {"CGSGetNextEventRecord", h_CGSGetNextEventRecordInternal},
    E(CGSGetActiveDisplayList),
    {"CGSGetOnlineDisplayList", h_CGSGetActiveDisplayList},
    {"CGSGetDisplayList", h_CGSGetActiveDisplayList},
    E(CGSGetDisplayBounds),
    E(CGSDisplayMappingChangedSeed),
    E(CGSIsZoomed),
    E(CGSGetNumberOfDisplays),
    E(CGSGetCurrentDisplayMode),
    E(CGSGetDisplayDepth),
    E(CGSGetWindowDepth),
    E(CGSGetDisplayBaseAddress),
    E(CGSGetDisplayAddress),
    E(CGSGetDisplayRowBytes),
    E(CGGetDisplaysWithRect),
    E(CGGetDisplaysWithPoint),
    E(CGGetDisplaysWithOpenGLDisplayMask),
    E(CGOpenGLDisplayMaskToDisplayID),
    E(CGSGetDisplaysWithRect),
    E(CGSGetDisplaysWithPoint),
    E(CGSGetDisplayPixelEncodingOfLength),
    E(CGSGetDisplayPixelEncoding),
    E(CGSGetDisplayModeDescriptionOfLength),
    E(CGSGetNumberOfDisplayModes),
    E(CGSBeginDisplayConfiguration),
    E(CGSConfigureDisplayMode),
    E(CGSConfigureDisplayOrigin),
    E(CGSCancelDisplayConfiguration),
    E(CGSCompleteDisplayConfiguration),
    E(CGSCompleteDisplayConfigurationWithOption),
    E(CGSGetDockRectWithReason),
    E(CGSServerOperationState),
    E(CGSRegisterNotifyProc),
    {"CGSRegisterConnectionNotifyProc", h_CGSAcceptOK},
    E(CGSRemoveNotifyProc),
    {"CGSRemoveConnectionNotifyProc", h_CGSAcceptOK},
    E(Button),
    {"StillDown", h_Button},
    {"WaitMouseUp", h_Button},
    E(CGSGetCurrentMouseButtonState),
    E(GetCurrentButtonState),
    {"GetCurrentEventButtonState", h_GetCurrentButtonState},
    E(CGSInputButtonState),
    {"CGEventSourceButtonState", h_CGSInputButtonState},
    E(CGSInputModifierKeyState),
    E(CGSInputKeyState),
    E(CGSSecondsSinceLastInputEvent),
    E(CGSSetSecureEventInput),
    E(CGSIsSecureEventInputSet),
    E(CGSGetKeys),
    E(CGPostMouseEvent),
    E(CGPostKeyboardEvent),
    E(CGPostScrollWheelEvent),
    E(CGAssociateMouseAndMouseCursorPosition),
    E(CGWarpMouseCursorPosition),
    E(CGSWarpCursorPosition),
    E(CGSCurrentInputPointerPosition),
    E(CGSGetCurrentCursorLocation),
    E(CGSGetSymbolicHotKeyValue),
    E(CGSGetSymbolicHotKeyRepresentationList),
    E(CGSIsSymbolicHotKeyEnabled),
    E(CGSDisableUpdate),
    E(CGSReenableUpdate),
    {"CGSGetWindowProperty", h_CGSGetWindowPropertyNone},
    {"CGSCopyWindowProperty", h_CGSGetWindowPropertyNone},
};

/* per patched name: its handler (or a generic call for the "i:..." display functions, or 0) */
static cgs_fn g_slot[NCGS_NAMES];
static void *g_generic[NCGS_NAMES];
static unsigned long g_calls[NCGS_NAMES];
/* a CGDisplay* call answered natively: its display ID is mapped (cgs_call1) */
static unsigned char g_isdisp[NCGS_NAMES];

/* Sheet animations (a sheet sliding out under its window's title bar): 10.6's CoreGraphics makes them itself, in
   the client - an animation object whose progress function warps the sheet (CGSSetWindowWarp) and moves the slit
   and shadow windows it made - while bridges.spec, written for the window server of the old engine, listed them
   as stubs: every sheet just appeared. These are left to the guest's code. PPCX_NO_SHEETANIM=1: stubs again. */
static int cgs_guest_own(const char *nm) {
    static const char *const own[] = {"CGSSetWindowAnimationProgress", "CGSUpdateWindowAnimationOrigin",
        "CGSUpdateWindowAnimationEdges", "CGSReleaseWindowAnimation", "CGSWindowAnimationHideSlot",
        "CGSCreateMetalSheetWindowAnimationWithParent", "CGSCreateSheetWindowAnimation"};
    static int off = -1;
    unsigned k;
    if (off < 0) off = getenv("PPCX_NO_SHEETANIM") != 0;
    if (off) return 0;
    for (k = 0; k < sizeof own / sizeof own[0]; k++)
        if (!strcmp(nm, own[k])) return 1;
    return 0;
}

/* What 10.4's CoreGraphics asks its window server in functions that 10.6 has too, with code of its own around an
 * answered one */
static int cgs_only_104(const char *nm) {
    return !strcmp(nm, "CGSGetNextEventRecord");
}

void cgs_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    u32 i, k, n = 0;
    char sym[160];
    if (strcmp(file, "CoreGraphics") && strcmp(file, "CoreGraphics.prebridge")) return;
    if (!getenv("OAH_GTB") || getenv("PPCX_NO_CGS")) return;
    for (i = 0; i < NCGS_NAMES; i++) {
        const char *nm = g_cgs_names[i].name;
        u32 v;
        if (cgs_guest_own(nm) || (cgs_only_104(nm) && !guest_tiger())) continue;
        snprintf(sym, sizeof sym, "_%s", nm);
        /* (spec names may carry the symbol's own underscore) */
        if (!(v = lookup(ctx, sym)) && !(nm[0] == '_' && (v = lookup(ctx, nm)))) continue;
        for (k = 0; k < sizeof g_handlers / sizeof g_handlers[0]; k++)
            if (!strcmp(g_handlers[k].name, nm)) {
                g_slot[i] = g_handlers[k].fn;
                break;
            }
        if (!g_slot[i] && g_cgs_names[i].sig[0] == 'i' && g_cgs_names[i].sig[1] == ':')
            g_generic[i] = dlsym(RTLD_DEFAULT, nm);
        if (g_generic[i] && !strncmp(nm, "CGDisplay", 9)) g_isdisp[i] = 1;
        st32(text + v, 0x04000000u | HC_RET | (CGS_BASE + i));
        n++;
    }
    TR(1, "[cgs] %s: %u window server functions answered here\n", file, n);
}

/* macOS 27: what a window context drew reaches the screen only after the process's main thread
   has made a pass of its run loop. After a window server call (any thread) the main thread makes
   one non-blocking pass at its next window server call and before it waits for a Mach message
   (mach.c). PPCX_MAINRL=0 turns it off. */
volatile int g_mainrl_pending;
extern volatile int g_nm_safe;
int nm_hold(void), nm_on(void);
double g_mainrl_last; /* when the main run loop last had its pass (cgs_win_flushed) */

int cgs_mainrl_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("PPCX_MAINRL");
        on = !e || atoi(e);
    }
    return on;
}

/* Gives this Mac's frameworks their turn on the main thread, for the native menu bar, Dock and windows: runs the
   native run loop for a moment, if there is something for it. */
void cgs_mainrl_drain(void) {
    static int busy;
    extern int appkit_due(int), g_in_child;
    /* not in a forked child: the host's CoreFoundation is unusable before exec (do shell script's child ran the
       run loop from its first mach_msg, CF trapped, and xACT's encode said the command died of a signal) */
    if (busy || g_in_child || !pthread_main_np() || !cgs_mainrl_on()) return;
    /* (nmenu.c: a click on a title waits for the app's event loop) */
    if (nm_hold()) {
        g_mainrl_pending = 1;
        return;
    }
    if (!appkit_due(1) && !g_mainrl_pending) return;
    busy = 1;
    g_mainrl_pending = 0;
    {
        extern double g_mainrl_last;
        g_mainrl_last = CFAbsoluteTimeGetCurrent();
    }
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
    {
        extern int appkit_take_events(void (*)(CGEventRef));
        if (appkit_take_events(ev_put_wake)) {
            pthread_mutex_lock(&g_evq_mu);
            ev_wake_locked();
            pthread_mutex_unlock(&g_evq_mu);
        }
    }
    win_move_sync();
    blue_bar_sync();
    busy = 0;
}

/* Before and after each window server call: a pass only when the last was 8 ms ago or more (AppKit's turn, every
   30 ms, aside). Every call made a pass - a run loop pass and AppKit's event fetch - and an app asking for the
   pointer's place in a loop spent half its time there: Kid Pix's Start Over effects drew a step every 0.6 s.
   A receive (mach.c) or a flushed frame still has its pass at once. PPCX_DRAIN_MS=n: n ms (0: each call) */
static void mainrl_drain_soon(void) {
    extern int appkit_due(int);
    static double gap = -1;
    if (gap < 0) gap = getenv("PPCX_DRAIN_MS") ? atof(getenv("PPCX_DRAIN_MS")) / 1000.0 : 0.008;
    if (g_mainrl_pending && gap > 0 && !appkit_due(0) && CFAbsoluteTimeGetCurrent() - g_mainrl_last < gap) return;
    g_nm_safe = 0; /* (in the middle of the app's own code) */
    cgs_mainrl_drain();
}

static int cgs_call1(cpu_t *c, u32 i) {
    if (g_slot[i]) {
        CGSLOG("[cgscall] %s r3=%llx r4=%llx r5=%llx\n", g_cgs_names[i].name, (u64)R(3), (u64)R(4), (u64)R(5));
        g_slot[i](c);
        return 0;
    }
    if (g_generic[i]) { /* "i:i...": integers in, an integer out */
        u32 (*f)(u32, u32, u32, u32) = (u32 (*)(u32, u32, u32, u32))g_generic[i];
        /* a display ID found nowhere here (one a game kept from its first Mac: Halo's 0x52440001) is the main
           display: its capture, size and cursor calls failed and Halo played in a window. PPCX_NO_DISPLAYMAP=1 */
        if (g_isdisp[i] && R(3) && !({
                extern int cgs_display_known(CGDirectDisplayID);
                cgs_display_known(R(3));
            }) &&
            !getenv("PPCX_NO_DISPLAYMAP"))
            R(3) = CGMainDisplayID();
        R(3) = f(R(3), R(4), R(5), R(6));
        return 0;
    }
    return 1;
}

/* Each window server call in an autorelease pool of its own: the AppKit calls made for it (the status items'
   and the menu bar's frames - an NSValue each from accessibilityFrame -, events, windows) autoreleased into the
   main thread's outermost pool, which is never drained while the guest runs: an idle Pages grew by ~60 objects
   a second (heap, malloc_history). PPCX_NO_CGSPOOL=1: as before. */
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
static int cgs_call_in(cpu_t *c, u32 n);

int cgs_call(cpu_t *c, u32 n) {
    static int nopool = -1;
    void *pool;
    int r;
    if (nopool < 0) nopool = getenv("PPCX_NO_CGSPOOL") != 0;
    if (nopool) return cgs_call_in(c, n);
    pool = objc_autoreleasePoolPush();
    r = cgs_call_in(c, n);
    objc_autoreleasePoolPop(pool);
    return r;
}

/* The window server call with host call number n (a CGS... function the guest called): made, then what it left to
   do for the menu bar and the status items. -1: not one of these. */
static int cgs_call_in(cpu_t *c, u32 n) {
    u32 i = n - CGS_BASE;
    if (n < CGS_BASE || i >= NCGS_NAMES) return -1;
    g_calls[i]++;
    cgs_animhide_check();
    mainrl_drain_soon();
    if (!cgs_call1(c, i)) {
        g_mainrl_pending = 1;
        if (g_mb_dirty) mb_publish(c);
        if (g_si_dirty_any) {
            g_si_dirty_any = 0;
            g_si_dirty = 1;
        }
        if (g_si_dirty) si_sync();
        {
            extern void appkit_sitem_refresh(int);
            appkit_sitem_refresh(0);
        }
        mainrl_drain_soon();
        return 0;
    }
    {
        unsigned long k = g_calls[i];
        if (k <= 2 || (k & (k - 1)) == 0)
            fprintf(stderr, "ppcx: [unbridged] %s #%lu r3=%08llx r4=%08llx r5=%08llx lr=%08llx -> 0\n",
                g_cgs_names[i].name, k, (u64)R(3), (u64)R(4), (u64)R(5), (u64)c->lr);
    }
    R(3) = 0;
    return 0;
}
