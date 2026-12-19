/* ax.c - PowerPC apps' accessibility on this Mac (VoiceOver, System Events UI scripting, window managers).
   10.6's HIServices serves accessibility from the app: AppKit or HIToolbox call
   _AXUIElementRegisterServerWithRunLoop(callbacks, userData, runLoop), and HIServices answers a client's MIG
   requests ("com.apple.axserver", registered per process) by calling those callbacks. The guest registers its server
   with Behistun's name broker, where no client of this Mac looks. Today's HIServices has the same function and the
   same callback table (19 slots, by the same index: CopyAttributeNames, CopyAttributeValue, IsAttributeSettable,
   SetAttributeValue, CopyActionNames, CopyActionDescription, PerformAction, CopyElementAtPosition, AddNotification,
   RemoveNotification, (observer gone), GetAttributeValueCount, CopyAttributeValues, CopyParameterizedAttributeNames,
   CopyParameterizedAttributeValue, CopyMultipleAttributeValues, GetWindow, ...) - measured in both binaries.
   So when the guest registers, ppcx registers with this Mac's HIServices too, on a thread of its own; each request
   comes to one of our callbacks, is handed to the guest's main thread (at its event pull, as Apple Events are),
   runs the guest's own callback, and the answer goes back. CF values cross both ways: strings, numbers, booleans,
   arrays, dictionaries, data, URLs, attributed strings (as their text), AXValues (points, sizes, rects: 32-bit
   floats there, CGFloat here; ranges), and elements (by their data and id: _AXUIElementGetData /
   _AXUIElementCreateWithData on each side).
   Notifications: a client's AddNotification gives the app a cookie (the observer) that the app posts to with
   _AXUIElementPostNotificationWithInfo(cookie, notification, element, info). The guest gets a stand-in cookie (a
   guest observer cookie with no port, 'BHAX' and an index); the guest's posts to a stand-in go to this Mac's HIServices with the real cookie.
   PPCX_NO_AXBRIDGE=1 turns it off; PPCX_AXLOG=1 logs requests. */
#include "ppcx.h"
#include <CoreFoundation/CoreFoundation.h>
#include <ApplicationServices/ApplicationServices.h>
#include <pthread.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>

int ax_on(void) { static int v = -1; if (v < 0) v = getenv("PPCX_NO_AXBRIDGE") ? 0 : 1; return v; }
static int axlog(void) { static int v = -1; if (v < 0) v = getenv("PPCX_AXLOG") ? 1 : 0; return v; }
#define AL(...) do { if (axlog()) fprintf(stderr, "[ax] " __VA_ARGS__); } while (0)
void cgs_ev_wake(void);

/* the host's private HIServices functions */
static int (*h_register)(const void *cb, void *ud, CFRunLoopRef rl);
static AXUIElementRef (*h_create)(CFDataRef data, uint32_t id);
static int (*h_getdata)(AXUIElementRef e, CFDataRef *data, uint32_t *id);
static int (*h_post)(CFTypeRef cookie, CFStringRef notification, AXUIElementRef element, CFDictionaryRef info);

static u32 g_gcb[20], g_gud;                  /* the guest's callback table and user data */
static __thread int t_client;                 /* (h2g: this Mac's elements as the client's stand-ins, below) */
static cpu_t *g_main_c;                       /* (the guest thread that answers its own server: ax_dispatch's) */
static u32 tok_make(cpu_t *c, AXUIElementRef e); static int tok_index(cpu_t *c, u32 o); static AXUIElementRef tok_at(int i);
static int g_started;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;

enum { K_NAMES, K_VALUE, K_SETTABLE, K_SET, K_ACTNAMES, K_ACTDESC, K_PERFORM, K_ATPOS, K_ADDN, K_REMN, K_DEAD,
       K_COUNT, K_VALUES, K_PNAMES, K_PVALUE, K_MULTI, K_WINDOW, K_N };
static const char *const g_kname[K_N] = { "CopyAttributeNames", "CopyAttributeValue", "IsAttributeSettable", "SetAttributeValue",
    "CopyActionNames", "CopyActionDescription", "PerformAction", "CopyElementAtPosition", "AddNotification", "RemoveNotification",
    "ObserverGone", "GetAttributeValueCount", "CopyAttributeValues", "CopyParameterizedAttributeNames",
    "CopyParameterizedAttributeValue", "CopyMultipleAttributeValues", "GetWindow" };

typedef struct req {
    int k, done, abandoned, err;
    CFDataRef data; uint32_t id;
    CFTypeRef a1, a2;                         /* attribute / action / notification; value / parameter */
    long n1, n2; float x, y;
    CFTypeRef cookie;
    CFTypeRef out; long nout; uint32_t wout; int bout;
    struct req *next;
} req_t;
static req_t *g_head, *g_tail;

/* ---- stand-in cookies for observers ---- */
#define NCOOKIE 256
static CFTypeRef g_cookies[NCOOKIE];          /* host cookies by index (retained) */

/* ---- guest CF helpers ---- */
static u32 gsym(const char *lib, const char *s, u32 *cache) { if (!*cache) *cache = guest_sym(lib, s); return *cache; }
#define GF(name) static u32 f_##name; if (!gsym("CoreFoundation", "_" #name, &f_##name)) return 0
static u32 gcall1(cpu_t *c, u32 f, u32 a0) { u32 a[1] = { a0 }; return f ? guest_call(c, f, 1, a) : 0; }

static u32 g_tid_str, g_tid_num, g_tid_bool, g_tid_arr, g_tid_dict, g_tid_data, g_tid_url, g_tid_astr, g_tid_null, g_tid_date, g_tid_elem, g_tid_val;
static void tids(cpu_t *c) {
    static int done; static u32 f[12];
    static const char *const n[12] = { "_CFStringGetTypeID", "_CFNumberGetTypeID", "_CFBooleanGetTypeID", "_CFArrayGetTypeID", "_CFDictionaryGetTypeID",
        "_CFDataGetTypeID", "_CFURLGetTypeID", "_CFAttributedStringGetTypeID", "_CFNullGetTypeID", "_CFDateGetTypeID", "_AXUIElementGetTypeID", "_AXValueGetTypeID" };
    u32 *t[12] = { &g_tid_str, &g_tid_num, &g_tid_bool, &g_tid_arr, &g_tid_dict, &g_tid_data, &g_tid_url, &g_tid_astr, &g_tid_null, &g_tid_date, &g_tid_elem, &g_tid_val };
    int i;
    if (done) return;
    for (i = 0; i < 12; i++) { f[i] = guest_sym(i < 10 ? "CoreFoundation" : "HIServices", n[i]); *t[i] = f[i] ? guest_call(c, f[i], 0, NULL) : 0xffffffffu; }
    done = 1;
}

static CFTypeRef g2h(cpu_t *c, u32 o, int depth);
/* a guest CFString as a host one (any length, UTF-16) */
static CFStringRef g2h_str(cpu_t *c, u32 s) {
    static u32 flen, fchars; u32 n, m, b, i; UniChar *u; CFStringRef r;
    if (!gsym("CoreFoundation", "_CFStringGetLength", &flen) || !gsym("CoreFoundation", "_CFStringGetCharacters", &fchars)) return NULL;
    n = gcall1(c, flen, s);
    if (n > 4u << 20) return NULL;
    m = guest_scratch_mark(); b = guest_scratch(2 * n + 2);
    {   u32 aa[4] = { s, 0, n, b }; guest_call(c, fchars, 4, aa); }   /* (CFStringGetCharacters(s, CFRange{0, n}, buf): the range is two words) */
    u = malloc(2 * (size_t)n + 2);
    for (i = 0; i < n; i++) u[i] = (UniChar)ld16(b + 2 * i);
    guest_scratch_release(m);
    r = CFStringCreateWithCharacters(NULL, u, n);
    free(u);
    return r;
}
static CFTypeRef g2h(cpu_t *c, u32 o, int depth) {
    static u32 fid, fnflt, fnval, farrn, farrv, fdcnt, fdkv, fdlen, fdptr, furlstr, fastr, fdabs, fgetdata, fvtype, fvval;
    u32 t, m, a[4];
    if (!o || depth > 24) return NULL;
    tids(c);
    if (!gsym("CoreFoundation", "_CFGetTypeID", &fid)) return NULL;
    t = gcall1(c, fid, o);
    if (t == g_tid_str) return g2h_str(c, o);
    if (t == g_tid_bool) { static u32 ft; gsym("CoreFoundation", "_kCFBooleanTrue", &ft); return CFRetain(ft && o == ld32(ft) ? kCFBooleanTrue : kCFBooleanFalse); }
    if (t == g_tid_null) return CFRetain(kCFNull);
    if (t == g_tid_num) {
        CFNumberRef r; u32 b;
        if (!gsym("CoreFoundation", "_CFNumberIsFloatType", &fnflt) || !gsym("CoreFoundation", "_CFNumberGetValue", &fnval)) return NULL;
        m = guest_scratch_mark(); b = guest_scratch(8);
        if (gcall1(c, fnflt, o) & 0xff) { double d; u64 u; a[0] = o; a[1] = kCFNumberFloat64Type; a[2] = b; guest_call(c, fnval, 3, a); u = ld64(b); memcpy(&d, &u, 8); r = CFNumberCreate(NULL, kCFNumberFloat64Type, &d); }
        else { long long v; a[0] = o; a[1] = kCFNumberSInt64Type; a[2] = b; guest_call(c, fnval, 3, a); v = (long long)ld64(b); r = CFNumberCreate(NULL, kCFNumberSInt64Type, &v); }
        guest_scratch_release(m);
        return r;
    }
    if (t == g_tid_arr) {
        u32 n, i; CFMutableArrayRef r = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        if (!gsym("CoreFoundation", "_CFArrayGetCount", &farrn) || !gsym("CoreFoundation", "_CFArrayGetValueAtIndex", &farrv)) return r;
        n = gcall1(c, farrn, o);
        for (i = 0; i < n && i < 100000; i++) {
            CFTypeRef v; a[0] = o; a[1] = i;
            v = g2h(c, guest_call(c, farrv, 2, a), depth + 1);
            CFArrayAppendValue(r, v ? v : kCFNull);
            if (v) CFRelease(v);
        }
        return r;
    }
    if (t == g_tid_dict) {
        u32 n, i, ks, vs; CFMutableDictionaryRef r = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (!gsym("CoreFoundation", "_CFDictionaryGetCount", &fdcnt) || !gsym("CoreFoundation", "_CFDictionaryGetKeysAndValues", &fdkv)) return r;
        n = gcall1(c, fdcnt, o); if (n > 10000) n = 10000;
        m = guest_scratch_mark(); ks = guest_scratch(4 * n + 4); vs = guest_scratch(4 * n + 4);
        a[0] = o; a[1] = ks; a[2] = vs; guest_call(c, fdkv, 3, a);
        for (i = 0; i < n; i++) {
            CFTypeRef k = g2h(c, ld32(ks + 4 * i), depth + 1), v = k ? g2h(c, ld32(vs + 4 * i), depth + 1) : NULL;
            if (k && v) CFDictionarySetValue(r, k, v);
            if (k) CFRelease(k);
            if (v) CFRelease(v);
        }
        guest_scratch_release(m);
        return r;
    }
    if (t == g_tid_data) {
        u32 n, p;
        if (!gsym("CoreFoundation", "_CFDataGetLength", &fdlen) || !gsym("CoreFoundation", "_CFDataGetBytePtr", &fdptr)) return NULL;
        n = gcall1(c, fdlen, o); p = gcall1(c, fdptr, o);
        return CFDataCreate(NULL, n && p ? (const UInt8 *)GPTR(p) : (const UInt8 *)"", n && p ? n : 0);
    }
    if (t == g_tid_url) {
        CFStringRef s; CFURLRef r;
        if (!gsym("CoreFoundation", "_CFURLGetString", &furlstr)) return NULL;
        s = g2h_str(c, gcall1(c, furlstr, o));
        r = s ? CFURLCreateWithString(NULL, s, NULL) : NULL;
        if (s) CFRelease(s);
        return r;
    }
    if (t == g_tid_astr) {                     /* (the text, without its attributes) */
        CFStringRef s; CFAttributedStringRef r;
        if (!gsym("CoreFoundation", "_CFAttributedStringGetString", &fastr)) return NULL;
        s = g2h_str(c, gcall1(c, fastr, o));
        if (!s) return NULL;
        r = CFAttributedStringCreate(NULL, s, NULL); CFRelease(s);
        return r;
    }
    if (t == g_tid_date) {
        double d; u64 u;
        if (!gsym("CoreFoundation", "_CFDateGetAbsoluteTime", &fdabs)) return NULL;
        gcall1(c, fdabs, o); u = c->ret_f1; memcpy(&d, &u, 8);
        return CFDateCreate(NULL, d);
    }
    if (t == g_tid_elem) {
        u32 pd, pid, gd, id; CFDataRef hd; AXUIElementRef r = NULL; int ti;
        if ((ti = tok_index(c, o)) >= 0) return tok_at(ti);   /* (a stand-in for another app's element: the client below) */
        if (!h_create || !gsym("HIServices", "__AXUIElementGetData", &fgetdata)) return NULL;
        m = guest_scratch_mark(); pd = guest_scratch(4); pid = guest_scratch(4);
        a[0] = o; a[1] = pd; a[2] = pid;
        if (!guest_call(c, fgetdata, 3, a)) {
            gd = ld32(pd); id = ld32(pid);
            hd = (CFDataRef)g2h(c, gd, depth + 1);
            r = h_create(hd, id);
            if (hd) CFRelease(hd);
        }
        guest_scratch_release(m);
        return r;
    }
    if (t == g_tid_val) {
        u32 ty, b; AXValueRef r = NULL;
        if (!gsym("HIServices", "_AXValueGetType", &fvtype) || !gsym("HIServices", "_AXValueGetValue", &fvval)) return NULL;
        ty = gcall1(c, fvtype, o);
        m = guest_scratch_mark(); b = guest_scratch(32);
        a[0] = o; a[1] = ty; a[2] = b;
        if (guest_call(c, fvval, 3, a) & 0xff) {
            float f[4]; int k; for (k = 0; k < 4; k++) { u32 w = ld32(b + 4 * k); memcpy(&f[k], &w, 4); }
            if (ty == kAXValueCGPointType) { CGPoint p = CGPointMake(f[0], f[1]); r = AXValueCreate(ty, &p); }
            else if (ty == kAXValueCGSizeType) { CGSize s = CGSizeMake(f[0], f[1]); r = AXValueCreate(ty, &s); }
            else if (ty == kAXValueCGRectType) { CGRect rc = CGRectMake(f[0], f[1], f[2], f[3]); r = AXValueCreate(ty, &rc); }
            else if (ty == kAXValueCFRangeType) { CFRange rg = CFRangeMake((s32)ld32(b), (s32)ld32(b + 4)); r = AXValueCreate(ty, &rg); }
            else if (ty == kAXValueAXErrorType) { AXError e = (AXError)(s32)ld32(b); r = AXValueCreate(ty, &e); }
        }
        guest_scratch_release(m);
        return r;
    }
    AL("unconverted guest type %u\n", t);
    return NULL;
}

/* host -> guest */
static u32 h2g(cpu_t *c, CFTypeRef o) {
    static u32 fdc, fcwd, fstr, fvc;
    CFTypeID t; u32 m, r = 0, a[4];
    if (!o) return 0;
    t = CFGetTypeID(o);
    if (t == CFStringGetTypeID()) {
        CFIndex n = CFStringGetLength((CFStringRef)o), i; UniChar *u;
        if (!gsym("CoreFoundation", "_CFStringCreateWithCharacters", &fstr)) return 0;
        u = malloc(2 * (size_t)n + 2); CFStringGetCharacters((CFStringRef)o, CFRangeMake(0, n), u);
        m = guest_scratch_mark(); { u32 b = guest_scratch(2 * (u32)n + 2); for (i = 0; i < n; i++) st16(b + 2 * (u32)i, u[i]); a[0] = 0; a[1] = b; a[2] = (u32)n; r = guest_call(c, fstr, 3, a); }
        guest_scratch_release(m); free(u);
        return r;
    }
    if (t == CFDataGetTypeID()) {
        CFIndex n = CFDataGetLength((CFDataRef)o);
        if (!gsym("CoreFoundation", "_CFDataCreate", &fdc)) return 0;
        m = guest_scratch_mark(); { u32 b = guest_scratch((u32)n + 1); memcpy(GPTR(b), CFDataGetBytePtr((CFDataRef)o), (size_t)n); a[0] = 0; a[1] = b; a[2] = (u32)n; r = guest_call(c, fdc, 3, a); }
        guest_scratch_release(m);
        return r;
    }
    if (t == AXUIElementGetTypeID()) {
        CFDataRef d = NULL; uint32_t id = 0; u32 gd;
        if (t_client) { pid_t p = 0; if (AXUIElementGetPid((AXUIElementRef)o, &p) || p != getpid() || !h_getdata) return tok_make(c, (AXUIElementRef)o); }
        if (!h_getdata || !gsym("HIServices", "__AXUIElementCreateWithData", &fcwd) || h_getdata((AXUIElementRef)o, &d, &id)) return 0;
        gd = d ? h2g(c, d) : 0;
        a[0] = gd; a[1] = id; r = guest_call(c, fcwd, 2, a);
        if (gd) guest_cf_release(c, gd);
        return r;
    }
    if (t == AXValueGetTypeID()) {
        AXValueType ty = AXValueGetType((AXValueRef)o); u32 b;
        if (!gsym("HIServices", "_AXValueCreate", &fvc)) return 0;
        m = guest_scratch_mark(); b = guest_scratch(32);
        if (ty == kAXValueCGPointType) { CGPoint p; AXValueGetValue(o, ty, &p); float f[2] = { (float)p.x, (float)p.y }; u32 w; memcpy(&w, &f[0], 4); st32(b, w); memcpy(&w, &f[1], 4); st32(b + 4, w); }
        else if (ty == kAXValueCGSizeType) { CGSize s; AXValueGetValue(o, ty, &s); float f[2] = { (float)s.width, (float)s.height }; u32 w; memcpy(&w, &f[0], 4); st32(b, w); memcpy(&w, &f[1], 4); st32(b + 4, w); }
        else if (ty == kAXValueCGRectType) { CGRect rc; int k; AXValueGetValue(o, ty, &rc); float f[4] = { (float)rc.origin.x, (float)rc.origin.y, (float)rc.size.width, (float)rc.size.height }; for (k = 0; k < 4; k++) { u32 w; memcpy(&w, &f[k], 4); st32(b + 4 * k, w); } }
        else if (ty == kAXValueCFRangeType) { CFRange rg; AXValueGetValue(o, ty, &rg); st32(b, (u32)rg.location); st32(b + 4, (u32)rg.length); }
        else { guest_scratch_release(m); return 0; }
        a[0] = ty; a[1] = b; r = guest_call(c, fvc, 2, a);
        guest_scratch_release(m);
        return r;
    }
    return guest_cf_from_native(c, o);          /* strings above; numbers, booleans, arrays, dictionaries, URLs */
}

/* ---- the queue: host server thread -> guest main thread ---- */
static int submit(req_t *r) {
    struct timespec ts; int err;
    pthread_mutex_lock(&g_mx);
    r->next = NULL;
    if (g_tail) g_tail->next = r; else g_head = r;
    g_tail = r;
    pthread_mutex_unlock(&g_mx);
    cgs_ev_wake();
    clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 5;
    pthread_mutex_lock(&g_mx);
    while (!r->done) if (pthread_cond_timedwait(&g_cv, &g_mx, &ts)) break;
    if (!r->done) { r->abandoned = 1; pthread_mutex_unlock(&g_mx); AL("%s: the app did not answer in 5 s\n", g_kname[r->k]); return kAXErrorCannotComplete; }
    err = r->err;
    pthread_mutex_unlock(&g_mx);
    return err;
}
static req_t *rnew(int k, CFDataRef d, uint32_t id) {
    req_t *r = calloc(1, sizeof *r);
    r->k = k; r->id = id; r->data = d ? CFRetain(d) : NULL;
    return r;
}
static void rfree(req_t *r) {
    if (r->data) CFRelease(r->data);
    if (r->a1) CFRelease(r->a1);
    if (r->a2) CFRelease(r->a2);
    if (r->out) CFRelease(r->out);
    free(r);
}
#define TAKE_OUT(r, dst) do { if (dst) { *(dst) = (r)->out; (r)->out = NULL; } } while (0)
static int finish(req_t *r, int err) { pthread_mutex_lock(&g_mx); int ab = r->abandoned; pthread_mutex_unlock(&g_mx); if (!ab) rfree(r); return err; }
/* (an abandoned request is freed by the dispatcher when it gets to it) */

static int cb_names(CFDataRef d, uint32_t id, CFArrayRef *out, void *ud) { req_t *r = rnew(K_NAMES, d, id); int e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_value(CFDataRef d, uint32_t id, CFStringRef at, CFTypeRef *out, void *ud) { req_t *r = rnew(K_VALUE, d, id); int e; r->a1 = CFRetain(at); e = submit(r); if (!r->abandoned) TAKE_OUT(r, out); return finish(r, e); }
static int cb_settable(CFDataRef d, uint32_t id, CFStringRef at, CFBooleanRef *out, void *ud) { req_t *r = rnew(K_SETTABLE, d, id); int e; r->a1 = CFRetain(at); e = submit(r); if (!r->abandoned && out) *out = r->bout ? kCFBooleanTrue : kCFBooleanFalse; return finish(r, e); }
/* (IsAttributeSettable's answer is a CFBoolean on both sides, not a Boolean: a host crash in CFBooleanGetValue otherwise) */
static int cb_set(CFDataRef d, uint32_t id, CFStringRef at, CFTypeRef v, void *ud) { req_t *r = rnew(K_SET, d, id); int e; r->a1 = CFRetain(at); r->a2 = v ? CFRetain(v) : NULL; e = submit(r); return finish(r, e); }
static int cb_actnames(CFDataRef d, uint32_t id, CFArrayRef *out, void *ud) { req_t *r = rnew(K_ACTNAMES, d, id); int e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_actdesc(CFDataRef d, uint32_t id, CFStringRef act, CFStringRef *out, void *ud) { req_t *r = rnew(K_ACTDESC, d, id); int e; r->a1 = CFRetain(act); e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_perform(CFDataRef d, uint32_t id, CFStringRef act, void *ud) { req_t *r = rnew(K_PERFORM, d, id); int e; r->a1 = CFRetain(act); e = submit(r); return finish(r, e); }
static int cb_atpos(CFDataRef d, uint32_t id, float x, float y, AXUIElementRef *out, void *ud) { req_t *r = rnew(K_ATPOS, d, id); int e; r->x = x; r->y = y; e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_addn(CFDataRef d, uint32_t id, CFTypeRef cookie, CFStringRef n, void *ud) { req_t *r = rnew(K_ADDN, d, id); int e; r->a1 = CFRetain(n); r->cookie = cookie; e = submit(r); return finish(r, e); }
static int cb_remn(CFDataRef d, uint32_t id, CFTypeRef cookie, CFStringRef n, void *ud) { req_t *r = rnew(K_REMN, d, id); int e; r->a1 = CFRetain(n); r->cookie = cookie; e = submit(r); return finish(r, e); }
static int cb_dead(CFTypeRef cookie, void *ud) { req_t *r = rnew(K_DEAD, NULL, 0); int e; r->cookie = cookie; e = submit(r); return finish(r, e); }
static int cb_count(CFDataRef d, uint32_t id, CFStringRef at, CFIndex *out, void *ud) { req_t *r = rnew(K_COUNT, d, id); int e; r->a1 = CFRetain(at); e = submit(r); if (!r->abandoned && out) *out = r->nout; return finish(r, e); }
static int cb_values(CFDataRef d, uint32_t id, CFStringRef at, CFIndex idx, CFIndex max, CFArrayRef *out, void *ud) { req_t *r = rnew(K_VALUES, d, id); int e; r->a1 = CFRetain(at); r->n1 = idx; r->n2 = max; e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_pnames(CFDataRef d, uint32_t id, CFArrayRef *out, void *ud) { req_t *r = rnew(K_PNAMES, d, id); int e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_pvalue(CFDataRef d, uint32_t id, CFStringRef at, CFTypeRef p, CFTypeRef *out, void *ud) { req_t *r = rnew(K_PVALUE, d, id); int e; r->a1 = CFRetain(at); r->a2 = p ? CFRetain(p) : NULL; e = submit(r); if (!r->abandoned) TAKE_OUT(r, out); return finish(r, e); }
static int cb_multi(CFDataRef d, uint32_t id, CFArrayRef ats, long opts, CFArrayRef *out, void *ud) { req_t *r = rnew(K_MULTI, d, id); int e; r->a1 = CFRetain(ats); r->n1 = opts; e = submit(r); if (!r->abandoned) TAKE_OUT(r, (CFTypeRef *)out); return finish(r, e); }
static int cb_window(CFDataRef d, uint32_t id, uint32_t *out, void *ud) { req_t *r = rnew(K_WINDOW, d, id); int e = submit(r); if (!r->abandoned && out) *out = r->wout; return finish(r, e); }
static int cb_none(void) { return kAXErrorCannotComplete; }
static int cb_17(void *a0, void *a1, void *a2, void *a3, void *a4, void *a5) { AL("slot 17 (%p %p %p %p %p %p)\n", a0, a1, a2, a3, a4, a5); return kAXErrorCannotComplete; }
static int cb_18(void *a0, void *a1, void *a2, void *a3, void *a4, void *a5) { AL("slot 18 (%p %p %p %p %p %p)\n", a0, a1, a2, a3, a4, a5); return kAXErrorCannotComplete; }

static void *g_hcb[19];
static void *server_thread(void *u) {
    int e;
    (void)u;
    pthread_setname_np("ppcx accessibility");
    e = h_register(g_hcb, NULL, CFRunLoopGetCurrent());
    fprintf(stderr, "ppcx: accessibility for this Mac's clients: %s (%d)\n", e ? "could not register" : "registered", e);
    if (e) return NULL;
    for (;;) CFRunLoopRun();
    return NULL;
}

/* _AXUIElementRegisterServerWithRunLoop(callbacks, userData, runLoop) in the guest: note its table, let it register
   (its own clients), and register with this Mac's HIServices */
void ax_reg_fix(cpu_t *c) {
    u32 cb = c->gpr[3], ud = c->gpr[4]; int i; pthread_t t;
    if (!cb) return;
    for (i = 0; i < K_N; i++) g_gcb[i] = ld32(cb + 4 * i);
    g_gud = ud;
    AL("guest server registered: callbacks at %#x, user data %#x\n", cb, ud);
    if (g_started) return;
    h_register = (int (*)(const void *, void *, CFRunLoopRef))dlsym(RTLD_DEFAULT, "_AXUIElementRegisterServerWithRunLoop");
    h_create = (AXUIElementRef (*)(CFDataRef, uint32_t))dlsym(RTLD_DEFAULT, "_AXUIElementCreateWithData");
    h_getdata = (int (*)(AXUIElementRef, CFDataRef *, uint32_t *))dlsym(RTLD_DEFAULT, "_AXUIElementGetData");
    h_post = (int (*)(CFTypeRef, CFStringRef, AXUIElementRef, CFDictionaryRef))dlsym(RTLD_DEFAULT, "_AXUIElementPostNotificationWithInfo");
    if (!h_register || !h_create || !h_getdata) { fprintf(stderr, "ppcx: accessibility: this Mac's HIServices lacks the server functions\n"); return; }
    g_hcb[K_NAMES] = (void *)cb_names; g_hcb[K_VALUE] = (void *)cb_value; g_hcb[K_SETTABLE] = (void *)cb_settable; g_hcb[K_SET] = (void *)cb_set;
    g_hcb[K_ACTNAMES] = (void *)cb_actnames; g_hcb[K_ACTDESC] = (void *)cb_actdesc; g_hcb[K_PERFORM] = (void *)cb_perform; g_hcb[K_ATPOS] = (void *)cb_atpos;
    g_hcb[K_ADDN] = (void *)cb_addn; g_hcb[K_REMN] = (void *)cb_remn; g_hcb[K_DEAD] = (void *)cb_dead; g_hcb[K_COUNT] = (void *)cb_count;
    g_hcb[K_VALUES] = (void *)cb_values; g_hcb[K_PNAMES] = (void *)cb_pnames; g_hcb[K_PVALUE] = (void *)cb_pvalue; g_hcb[K_MULTI] = (void *)cb_multi;
    g_hcb[K_WINDOW] = (void *)cb_window; g_hcb[17] = (void *)cb_17; g_hcb[18] = (void *)cb_18;
    g_started = 1;
    pthread_create(&t, NULL, server_thread, NULL);
    pthread_detach(t);
}

/* the guest's post to an observer: to this Mac's HIServices when the cookie is one of our stand-ins */
static u32 g_cookie_tid;                      /* the guest's AXObserverCookie type, seen at the first stand-in */
static int cookie_index(cpu_t *c, u32 gc) {
    static u32 fid;
    if (!gc || !g_cookie_tid || !gsym("CoreFoundation", "_CFGetTypeID", &fid) || gcall1(c, fid, gc) != g_cookie_tid) return -1;
    if (ld32(gc + 0xc) != 0x42484158u) return -1;          /* 'BHAX' */
    return ld32(gc + 0x10) < NCOOKIE ? (int)ld32(gc + 0x10) : -1;
}
void ax_post_fix(cpu_t *c) {                    /* _AXUIElementPostNotificationWithInfo(cookie, notification, element, info) */
    u32 gc = c->gpr[3], gn = c->gpr[4], ge = c->gpr[5], gi = c->gpr[6]; int k; CFStringRef n; CFTypeRef e, info; int r;
    if (!g_started || !h_post || (k = cookie_index(c, gc)) < 0) return;
    pthread_mutex_lock(&g_mx); CFTypeRef hc = g_cookies[k] ? CFRetain(g_cookies[k]) : NULL; pthread_mutex_unlock(&g_mx);
    if (!hc) { hook_skip((u32)kAXErrorInvalidUIElementObserver); return; }
    n = g2h_str(c, gn); e = g2h(c, ge, 0); info = gi ? g2h(c, gi, 0) : NULL;
    r = n && e ? h_post(hc, n, (AXUIElementRef)e, (CFDictionaryRef)info) : kAXErrorIllegalArgument;
    if (axlog()) { char b[128] = ""; if (n) CFStringGetCString(n, b, sizeof b, kCFStringEncodingUTF8); AL("notification %s -> %d\n", b, r); }
    if (n) CFRelease(n);
    if (e) CFRelease(e);
    if (info) CFRelease(info);
    CFRelease(hc);
    hook_skip((u32)r);
}

/* a stand-in guest cookie for a host one: a real guest observer cookie (HIToolbox and AppKit keep and compare
   them as such; a CFData in its place trapped in HIToolbox), made with no port, 'BHAX' and our index in its other
   two fields (the same index for the same host cookie) */
static u32 cookie_for(cpu_t *c, CFTypeRef hc, int make) {
    static u32 fcc, fid; int i, free_i = -1; u32 a[3], r;
    pthread_mutex_lock(&g_mx);
    for (i = 0; i < NCOOKIE; i++) { if (g_cookies[i] && CFEqual(g_cookies[i], hc)) break; if (!g_cookies[i] && free_i < 0) free_i = i; }
    if (i == NCOOKIE) { if (!make || free_i < 0) { pthread_mutex_unlock(&g_mx); return 0; } i = free_i; g_cookies[i] = CFRetain(hc); }
    pthread_mutex_unlock(&g_mx);
    if (!gsym("HIServices", "__AXObserverCookieCreate", &fcc)) { AL("no __AXObserverCookieCreate in the guest\n"); return 0; }
    a[0] = 0; a[1] = 0x42484158u; a[2] = (u32)i; r = guest_call(c, fcc, 3, a);
    if (r && !g_cookie_tid && gsym("CoreFoundation", "_CFGetTypeID", &fid)) g_cookie_tid = gcall1(c, fid, r);
    return r;
}
static void cookie_drop(CFTypeRef hc) {
    int i;
    pthread_mutex_lock(&g_mx);
    for (i = 0; i < NCOOKIE; i++) if (g_cookies[i] && CFEqual(g_cookies[i], hc)) { CFRelease(g_cookies[i]); g_cookies[i] = NULL; }
    pthread_mutex_unlock(&g_mx);
}

/* ---- the guest's main thread, at its event pull ---- */
static void run_one(cpu_t *c, req_t *r) {
    u32 m = guest_scratch_mark(), out = guest_scratch(8), gd = 0, g1 = 0, g2 = 0, a[8], f = r->k < K_N ? g_gcb[r->k] : 0, res = (u32)kAXErrorCannotComplete;
    int n = 0, rel_out = 1;
    st32(out, 0); st32(out + 4, 0);
    if (!f) { r->err = kAXErrorAPIDisabled; guest_scratch_release(m); return; }
    if (r->data) gd = h2g(c, r->data);
    if (r->a1) g1 = h2g(c, r->a1);
    if (r->a2) g2 = h2g(c, r->a2);
    a[0] = gd; a[1] = r->id;
    switch (r->k) {
    case K_NAMES: case K_ACTNAMES: case K_PNAMES: a[2] = out; a[3] = g_gud; n = 4; break;
    case K_VALUE: case K_ACTDESC: a[2] = g1; a[3] = out; a[4] = g_gud; n = 5; break;
    case K_SETTABLE: case K_COUNT: a[2] = g1; a[3] = out; a[4] = g_gud; n = 5; rel_out = 0; break;
    case K_SET: a[2] = g1; a[3] = g2; a[4] = g_gud; n = 5; rel_out = 0; break;
    case K_PERFORM: a[2] = g1; a[3] = g_gud; n = 4; rel_out = 0; break;
    case K_ATPOS: {                              /* (float x in f1, y in f2; their GPR slots r5, r6 skipped) */
        double dx = r->x, dy = r->y; u64 ux, uy; memcpy(&ux, &dx, 8); memcpy(&uy, &dy, 8);
        c->fpr[1] = ux; c->fpr[2] = uy; a[2] = 0; a[3] = 0; a[4] = out; a[5] = g_gud; n = 6; break; }
    case K_ADDN: case K_REMN: {
        u32 gc = cookie_for(c, r->cookie, r->k == K_ADDN);
        if (!gc) { r->err = 0; goto done; }
        a[2] = gc; a[3] = g1; a[4] = g_gud; n = 5; rel_out = 0;   /* (data, id, cookie, notification, user data) */
        res = guest_call(c, f, n, a);
        guest_cf_release(c, gc);
        if (r->k == K_REMN) { /* (the stand-in stays while others may still hold it) */ }
        r->err = (s32)res;
        goto done; }
    case K_DEAD: {
        u32 gc = cookie_for(c, r->cookie, 0);
        if (gc) { a[0] = gc; a[1] = g_gud; guest_call(c, f, 2, a); guest_cf_release(c, gc); }
        cookie_drop(r->cookie);
        r->err = 0; goto done; }
    case K_VALUES: a[2] = g1; a[3] = (u32)r->n1; a[4] = (u32)r->n2; a[5] = out; a[6] = g_gud; n = 7; break;
    case K_PVALUE: a[2] = g1; a[3] = g2; a[4] = out; a[5] = g_gud; n = 6; break;
    case K_MULTI: a[2] = g1; a[3] = (u32)r->n1; a[4] = out; a[5] = g_gud; n = 6; break;
    case K_WINDOW: a[2] = out; a[3] = g_gud; n = 4; rel_out = 0; break;
    }
    res = guest_call(c, f, n, a);
    r->err = (s32)res;
    if (r->k == K_SETTABLE) { static u32 ft; gsym("CoreFoundation", "_kCFBooleanTrue", &ft); r->bout = ft && ld32(out) && ld32(out) == ld32(ft); }
    else if (r->k == K_COUNT) r->nout = (s32)ld32(out);
    else if (r->k == K_WINDOW) r->wout = ld32(out);
    else if (rel_out && ld32(out)) { r->out = g2h(c, ld32(out), 0); guest_cf_release(c, ld32(out)); }
done:
    if (gd) guest_cf_release(c, gd);
    if (g1) guest_cf_release(c, g1);
    if (g2) guest_cf_release(c, g2);
    guest_scratch_release(m);
    if (axlog()) {
        char b[128] = "";
        if (r->a1 && CFGetTypeID(r->a1) == CFStringGetTypeID()) CFStringGetCString(r->a1, b, sizeof b, kCFStringEncodingUTF8);
        AL("%s %s (id %u) -> %d%s\n", g_kname[r->k], b, r->id, r->err, r->out ? " (a value)" : "");
    }
}
void ax_dispatch(cpu_t *c) {
    g_main_c = c;
    for (;;) {
        req_t *r; int ab;
        pthread_mutex_lock(&g_mx);
        r = g_head;
        if (r) { g_head = r->next; if (!g_head) g_tail = NULL; }
        ab = r ? r->abandoned : 0;
        pthread_mutex_unlock(&g_mx);
        if (!r) return;
        if (!ab) {
            u64 f1 = c->fpr[1], f2 = c->fpr[2];
            run_one(c, r);
            c->fpr[1] = f1; c->fpr[2] = f2;
        }
        pthread_mutex_lock(&g_mx);
        ab = r->abandoned; r->done = 1;
        pthread_cond_broadcast(&g_cv);
        pthread_mutex_unlock(&g_mx);
        if (ab) rfree(r);
    }
}

/* ==== the other way: the guest as a client of this Mac's applications ====
   A PowerPC utility (a window manager, a macro or UI-scripting tool, a screen reader) asks other applications
   for their elements: 10.6's HIServices sent those requests to each app's "com.apple.axserver", which no app of
   this Mac answers (-25204, kAXErrorCannotComplete). The guest's client calls are now this Mac's: an element of
   another app is a stand-in guest element (made with the guest's own _AXUIElementCreateWithData from 'BHAX'
   'CLNT' and an index in a table of this Mac's elements; the same element, the same index, so CFEqual holds)
   and each call on one goes to this Mac's HIServices (values converted as for the server above, elements in
   them as stand-ins). An element of this very process (the guest app itself, seen through the system-wide
   element) comes back as the guest's own element (its data and id: the server above made it), and the guest's
   own elements keep going to its own HIServices. Observers: a stand-in observer (a guest CFMachPort on a port
   of ours, whose callout is the bridged CGGetEventTapList told apart by its context, as tap.c's taps) whose run
   loop source the guest adds as usual; this Mac's observer runs on a thread of ours and its notifications are
   handed to the guest's callback on the guest's thread. AXAPIEnabled / AXIsProcessTrusted answer whether this
   Mac lets ppcx use accessibility (System Settings, Privacy, Accessibility). While the guest's main thread waits
   in a client call, requests to its own server (above) are answered meanwhile. PPCX_NO_AXCLIENT=1: as before. */
static int axc_on(void) { static int v = -1; if (v < 0) v = ax_on() && !getenv("PPCX_NO_AXCLIENT"); return v; }
static CFMutableDictionaryRef g_tok_idx; static CFMutableArrayRef g_tok;
static pthread_mutex_t g_tok_mx = PTHREAD_MUTEX_INITIALIZER;
#define TOK_M1 0x42484158u                    /* 'BHAX' */
#define TOK_M2 0x434c4e54u                    /* 'CLNT' */
#define AXO_MAGIC 0x7a9e7a91u
static void axc_syms(void) {
    if (!h_create) h_create = (AXUIElementRef (*)(CFDataRef, uint32_t))dlsym(RTLD_DEFAULT, "_AXUIElementCreateWithData");
    if (!h_getdata) h_getdata = (int (*)(AXUIElementRef, CFDataRef *, uint32_t *))dlsym(RTLD_DEFAULT, "_AXUIElementGetData");
}
static u32 tok_make(cpu_t *c, AXUIElementRef e) {
    static u32 fcwd, fdc; u32 idx = 0, m, b, gd, a[3], r; CFNumberRef n; int i;
    pthread_mutex_lock(&g_tok_mx);
    if (!g_tok) { g_tok = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks); g_tok_idx = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks); }
    if ((n = CFDictionaryGetValue(g_tok_idx, e))) { CFNumberGetValue(n, kCFNumberSInt32Type, &i); idx = (u32)i; }
    else { i = (int)CFArrayGetCount(g_tok); idx = (u32)i; CFArrayAppendValue(g_tok, e); n = CFNumberCreate(NULL, kCFNumberSInt32Type, &i); CFDictionarySetValue(g_tok_idx, e, n); CFRelease(n); }
    pthread_mutex_unlock(&g_tok_mx);
    if (!gsym("HIServices", "__AXUIElementCreateWithData", &fcwd) || !gsym("CoreFoundation", "_CFDataCreate", &fdc)) return 0;
    m = guest_scratch_mark(); b = guest_scratch(12);
    st32(b, TOK_M1); st32(b + 4, TOK_M2); st32(b + 8, idx);
    a[0] = 0; a[1] = b; a[2] = 12; gd = guest_call(c, fdc, 3, a);
    guest_scratch_release(m);
    if (!gd) return 0;
    a[0] = gd; a[1] = idx; r = guest_call(c, fcwd, 2, a);
    guest_cf_release(c, gd);
    return r;
}
/* the index of a stand-in guest element; -1 for any other object */
static int tok_index(cpu_t *c, u32 o) {
    static u32 fid, fgetdata, fdlen, fdptr; u32 m, pd, pid, a[3], gd, p; int r = -1;
    if (!o || !g_tok) return -1;
    tids(c);
    if (!gsym("CoreFoundation", "_CFGetTypeID", &fid) || gcall1(c, fid, o) != g_tid_elem) return -1;
    if (!gsym("HIServices", "__AXUIElementGetData", &fgetdata) || !gsym("CoreFoundation", "_CFDataGetLength", &fdlen) || !gsym("CoreFoundation", "_CFDataGetBytePtr", &fdptr)) return -1;
    m = guest_scratch_mark(); pd = guest_scratch(4); pid = guest_scratch(4); st32(pd, 0);
    a[0] = o; a[1] = pd; a[2] = pid;
    if (!guest_call(c, fgetdata, 3, a) && (gd = ld32(pd)) && gcall1(c, fdlen, gd) == 12 && (p = gcall1(c, fdptr, gd)) && ld32(p) == TOK_M1 && ld32(p + 4) == TOK_M2) r = (int)ld32(p + 8);
    guest_scratch_release(m);
    return r;
}
static AXUIElementRef tok_at(int i) {
    AXUIElementRef e = NULL;
    pthread_mutex_lock(&g_tok_mx);
    if (g_tok && i >= 0 && i < CFArrayGetCount(g_tok)) e = (AXUIElementRef)CFRetain(CFArrayGetValueAtIndex(g_tok, i));
    pthread_mutex_unlock(&g_tok_mx);
    return e;
}
static AXUIElementRef arg_elem(cpu_t *c, u32 g) { int i; return axc_on() && (i = tok_index(c, g)) >= 0 ? tok_at(i) : NULL; }
/* host -> guest with this Mac's elements as stand-ins (arrays and dictionaries element by element) */
static u32 h2g_client(cpu_t *c, CFTypeRef o) {
    static u32 fam, fapp, fdm, fdset, acb, kcb, vcb; CFTypeID t; u32 r, a[3];
    if (!o) return 0;
    t = CFGetTypeID(o);
    if (t == CFArrayGetTypeID()) {
        CFIndex n = CFArrayGetCount(o), i;
        if (!gsym("CoreFoundation", "_CFArrayCreateMutable", &fam) || !gsym("CoreFoundation", "_CFArrayAppendValue", &fapp) || !gsym("CoreFoundation", "_kCFTypeArrayCallBacks", &acb)) return 0;
        a[0] = 0; a[1] = 0; a[2] = acb; r = guest_call(c, fam, 3, a);
        for (i = 0; r && i < n; i++) { u32 v = h2g_client(c, CFArrayGetValueAtIndex(o, i)); if (v) { a[0] = r; a[1] = v; guest_call(c, fapp, 2, a); guest_cf_release(c, v); } }
        return r;
    }
    if (t == CFDictionaryGetTypeID()) {
        CFIndex n = CFDictionaryGetCount(o), i; const void **ks, **vs;
        if (!gsym("CoreFoundation", "_CFDictionaryCreateMutable", &fdm) || !gsym("CoreFoundation", "_CFDictionarySetValue", &fdset)
            || !gsym("CoreFoundation", "_kCFTypeDictionaryKeyCallBacks", &kcb) || !gsym("CoreFoundation", "_kCFTypeDictionaryValueCallBacks", &vcb)) return 0;
        { u32 b[4] = { 0, 0, kcb, vcb }; r = guest_call(c, fdm, 4, b); }
        ks = malloc(sizeof(void *) * (size_t)(n + 1)); vs = malloc(sizeof(void *) * (size_t)(n + 1));
        CFDictionaryGetKeysAndValues(o, ks, vs);
        for (i = 0; r && i < n; i++) {
            u32 k = h2g_client(c, ks[i]), v = k ? h2g_client(c, vs[i]) : 0;
            if (k && v) { u32 b[3] = { r, k, v }; guest_call(c, fdset, 3, b); }
            if (k) guest_cf_release(c, k);
            if (v) guest_cf_release(c, v);
        }
        free(ks); free(vs);
        return r;
    }
    t_client = 1; r = h2g(c, o); t_client = 0;
    return r;
}
static void st_out(cpu_t *c, u32 out, CFTypeRef v) { if (out) st32(out, v ? h2g_client(c, v) : 0); }

/* ---- calls on this Mac's side: on a thread of ours when the guest's main thread (its own server's) waits ---- */
enum { J_NAMES, J_VALUE, J_COUNT, J_VALUES, J_SETTABLE, J_SET, J_PNAMES, J_PVALUE, J_ACTNAMES, J_ACTDESC, J_PERFORM, J_ATPOS, J_MULTI, J_POSTKEY };
typedef struct { int op, done; AXUIElementRef e; CFTypeRef s, v; CFIndex i1, i2; float x, y; CFTypeRef out; CFIndex nout; Boolean bout; AXError err; } hj_t;
static void hj_do(hj_t *j) {
    switch (j->op) {
    case J_NAMES: j->err = AXUIElementCopyAttributeNames(j->e, (CFArrayRef *)&j->out); break;
    case J_VALUE: j->err = AXUIElementCopyAttributeValue(j->e, j->s, &j->out); break;
    case J_COUNT: j->err = AXUIElementGetAttributeValueCount(j->e, j->s, &j->nout); break;
    case J_VALUES: j->err = AXUIElementCopyAttributeValues(j->e, j->s, j->i1, j->i2, (CFArrayRef *)&j->out); break;
    case J_SETTABLE: j->err = AXUIElementIsAttributeSettable(j->e, j->s, &j->bout); break;
    case J_SET: j->err = AXUIElementSetAttributeValue(j->e, j->s, j->v); break;
    case J_PNAMES: j->err = AXUIElementCopyParameterizedAttributeNames(j->e, (CFArrayRef *)&j->out); break;
    case J_PVALUE: j->err = AXUIElementCopyParameterizedAttributeValue(j->e, j->s, j->v, &j->out); break;
    case J_ACTNAMES: j->err = AXUIElementCopyActionNames(j->e, (CFArrayRef *)&j->out); break;
    case J_ACTDESC: j->err = AXUIElementCopyActionDescription(j->e, j->s, (CFStringRef *)&j->out); break;
    case J_PERFORM: j->err = AXUIElementPerformAction(j->e, j->s); break;
    case J_ATPOS: { AXUIElementRef h = NULL; j->err = AXUIElementCopyElementAtPosition(j->e, j->x, j->y, &h); j->out = h; break; }
    case J_MULTI: j->err = AXUIElementCopyMultipleAttributeValues(j->e, j->s, (AXCopyMultipleAttributeOptions)j->i1, (CFArrayRef *)&j->out); break;
    case J_POSTKEY:
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        j->err = AXUIElementPostKeyboardEvent(j->e, (CGCharCode)j->i1, (CGKeyCode)j->i2, j->bout);
#pragma clang diagnostic pop
        break;
    }
}
static hj_t *g_job; static pthread_mutex_t g_job_mx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_job_cv = PTHREAD_COND_INITIALIZER;
static void *job_thread(void *u) {
    (void)u;
    pthread_setname_np("ppcx accessibility client");
    pthread_mutex_lock(&g_job_mx);
    for (;;) {
        hj_t *j;
        while (!g_job) pthread_cond_wait(&g_job_cv, &g_job_mx);
        j = g_job; g_job = NULL;
        pthread_mutex_unlock(&g_job_mx);
        hj_do(j);
        pthread_mutex_lock(&g_job_mx);
        j->done = 1; pthread_cond_broadcast(&g_job_cv);
    }
    return NULL;
}
static void host_run(cpu_t *c, hj_t *j) {
    static int started;
    if (!g_started || c != g_main_c) { hj_do(j); return; }
    pthread_mutex_lock(&g_job_mx);
    if (!started) { pthread_t t; started = 1; pthread_create(&t, NULL, job_thread, NULL); pthread_detach(t); }
    while (g_job) { pthread_mutex_unlock(&g_job_mx); ax_dispatch(c); usleep(1000); pthread_mutex_lock(&g_job_mx); }
    g_job = j; pthread_cond_broadcast(&g_job_cv);
    while (!j->done) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 5000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&g_job_cv, &g_job_mx, &ts);
        if (!j->done) { pthread_mutex_unlock(&g_job_mx); ax_dispatch(c); pthread_mutex_lock(&g_job_mx); }
    }
    pthread_mutex_unlock(&g_job_mx);
}
static void axc_log(const char *what, CFTypeRef s, AXError err) {
    char b[128] = "";
    if (!axlog()) return;
    if (s && CFGetTypeID(s) == CFStringGetTypeID()) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
    AL("client %s %s -> %d\n", what, b, (int)err);
}
/* each of the guest's calls: (element, ...) - a stand-in's go to this Mac; any other element: the guest's own call */
static void axc_call(cpu_t *c, int op, u32 out, int kind) {   /* kind 0: a value out; 1: no out; 2: count; 3: Boolean */
    static const char *const nm[] = { "CopyAttributeNames", "CopyAttributeValue", "GetAttributeValueCount", "CopyAttributeValues", "IsAttributeSettable",
        "SetAttributeValue", "CopyParameterizedAttributeNames", "CopyParameterizedAttributeValue", "CopyActionNames", "CopyActionDescription",
        "PerformAction", "CopyElementAtPosition", "CopyMultipleAttributeValues", "PostKeyboardEvent" };
    hj_t j; memset(&j, 0, sizeof j);
    if (!(j.e = arg_elem(c, c->gpr[3]))) return;
    j.op = op;
    switch (op) {
    case J_VALUE: case J_COUNT: case J_SETTABLE: case J_ACTDESC: case J_PERFORM: j.s = g2h(c, c->gpr[4], 0); break;
    case J_VALUES: j.s = g2h(c, c->gpr[4], 0); j.i1 = (s32)c->gpr[5]; j.i2 = (s32)c->gpr[6]; break;
    case J_SET: case J_PVALUE: j.s = g2h(c, c->gpr[4], 0); j.v = g2h(c, c->gpr[5], 0); break;
    case J_MULTI: j.s = g2h(c, c->gpr[4], 0); j.i1 = (s32)c->gpr[5]; break;
    case J_ATPOS: { double dx, dy; memcpy(&dx, &c->fpr[1], 8); memcpy(&dy, &c->fpr[2], 8); j.x = (float)dx; j.y = (float)dy; break; }
    case J_POSTKEY: j.i1 = c->gpr[4] & 0xffff; j.i2 = c->gpr[5] & 0xffff; j.bout = (c->gpr[6] & 0xff) != 0; break;
    }
    if (op != J_NAMES && op != J_PNAMES && op != J_ACTNAMES && op != J_ATPOS && op != J_POSTKEY && !j.s) j.err = kAXErrorIllegalArgument;
    else host_run(c, &j);
    axc_log(nm[op], j.s, j.err);
    if (!j.err && out) {
        if (kind == 0) st_out(c, out, j.out);
        else if (kind == 2) st32(out, (u32)j.nout);
        else if (kind == 3) st8(out, j.bout ? 1 : 0);
    }
    if (j.out) CFRelease(j.out);
    if (j.s) CFRelease(j.s);
    if (j.v) CFRelease(j.v);
    CFRelease(j.e);
    hook_skip((u32)j.err);
}
void axc_names_fix(cpu_t *c)    { axc_call(c, J_NAMES, c->gpr[4], 0); }
void axc_value_fix(cpu_t *c)    { axc_call(c, J_VALUE, c->gpr[5], 0); }
void axc_count_fix(cpu_t *c)    { axc_call(c, J_COUNT, c->gpr[5], 2); }
void axc_values_fix(cpu_t *c)   { axc_call(c, J_VALUES, c->gpr[7], 0); }
void axc_settable_fix(cpu_t *c) { axc_call(c, J_SETTABLE, c->gpr[5], 3); }
void axc_set_fix(cpu_t *c)      { axc_call(c, J_SET, 0, 1); }
void axc_pnames_fix(cpu_t *c)   { axc_call(c, J_PNAMES, c->gpr[4], 0); }
void axc_pvalue_fix(cpu_t *c)   { axc_call(c, J_PVALUE, c->gpr[6], 0); }
void axc_actnames_fix(cpu_t *c) { axc_call(c, J_ACTNAMES, c->gpr[4], 0); }
void axc_actdesc_fix(cpu_t *c)  { axc_call(c, J_ACTDESC, c->gpr[5], 0); }
void axc_perform_fix(cpu_t *c)  { axc_call(c, J_PERFORM, 0, 1); }
void axc_atpos_fix(cpu_t *c)    { axc_call(c, J_ATPOS, c->gpr[6], 0); }   /* (element r3, x f1, y f2 - their GPR slots skipped -, out r6) */
void axc_multi_fix(cpu_t *c)    { axc_call(c, J_MULTI, c->gpr[6], 0); }
void axc_postkey_fix(cpu_t *c)  { axc_call(c, J_POSTKEY, 0, 1); }
/* AXUIElementGetPid(element, pid_t *) */
void axc_getpid_fix(cpu_t *c) {
    AXUIElementRef e = arg_elem(c, c->gpr[3]); pid_t p = 0; AXError err;
    if (!e) return;
    err = AXUIElementGetPid(e, &p);
    if (!err && c->gpr[4]) st32(c->gpr[4], (u32)p);
    CFRelease(e); hook_skip((u32)err);
}
/* AXUIElementSetMessagingTimeout(element, float) */
void axc_timeout_fix(cpu_t *c) {
    AXUIElementRef e = arg_elem(c, c->gpr[3]); double d; AXError err;
    if (!e) return;
    memcpy(&d, &c->fpr[1], 8); err = AXUIElementSetMessagingTimeout(e, (float)d);
    CFRelease(e); hook_skip((u32)err);
}
/* AXUIElementCreateApplication(pid): another process's - a stand-in; this one's: the guest's own */
void axc_createapp_fix(cpu_t *c) {
    pid_t p = (pid_t)c->gpr[3]; AXUIElementRef e; u32 r;
    if (!axc_on() || p == getpid() || p <= 0) return;
    axc_syms();
    if (!(e = AXUIElementCreateApplication(p))) { hook_skip(0); return; }
    r = tok_make(c, e); CFRelease(e);
    AL("client CreateApplication(%d) -> a stand-in\n", (int)p);
    hook_skip(r);
}
void axc_createsys_fix(cpu_t *c) {
    AXUIElementRef e; u32 r;
    if (!axc_on()) return;
    axc_syms();
    if (!(e = AXUIElementCreateSystemWide())) { hook_skip(0); return; }
    r = tok_make(c, e); CFRelease(e);
    hook_skip(r);
}
void axc_enabled_fix(cpu_t *c) { (void)c; if (!axc_on()) return; hook_skip(AXIsProcessTrusted() ? 1 : 0); }

/* ---- observers ---- */
#define NOBS 64
#define OQ 512
typedef struct { int used, signaled; AXObserverRef h; u32 gmp, gsrc, cb; mach_port_t port; } obs_t;
static obs_t g_obs[NOBS];
static struct { int oi; AXUIElementRef e; CFStringRef n; u32 refcon; } g_oq[OQ];
static int g_oqh, g_oqn;
static pthread_mutex_t g_obs_mx = PTHREAD_MUTEX_INITIALIZER;
static CFRunLoopRef g_obs_rl; static pthread_cond_t g_obs_cv = PTHREAD_COND_INITIALIZER;
static void *obs_thread(void *u) {
    (void)u;
    pthread_setname_np("ppcx accessibility observers");
    pthread_mutex_lock(&g_obs_mx); g_obs_rl = CFRunLoopGetCurrent(); CFRetain(g_obs_rl); pthread_cond_broadcast(&g_obs_cv); pthread_mutex_unlock(&g_obs_mx);
    for (;;) {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, (CFRunLoopTimerCallBack)(void *)CFRunLoopStop, 0);
        CFRunLoopAddTimer(g_obs_rl, t, kCFRunLoopCommonModes); CFRelease(t);
        CFRunLoopRun();
    }
    return NULL;
}
static CFRunLoopRef obs_rl(void) {
    static int started;
    pthread_mutex_lock(&g_obs_mx);
    if (!started) { pthread_t t; started = 1; pthread_create(&t, NULL, obs_thread, NULL); pthread_detach(t); }
    while (!g_obs_rl) pthread_cond_wait(&g_obs_cv, &g_obs_mx);
    pthread_mutex_unlock(&g_obs_mx);
    return g_obs_rl;
}
static void obs_signal(obs_t *o) {            /* (g_obs_mx held) */
    mach_msg_header_t h;
    if (o->signaled || !o->port) return;
    memset(&h, 0, sizeof h);
    h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0); h.msgh_size = sizeof h;
    h.msgh_remote_port = o->port; h.msgh_id = 0x4158424f;   /* 'AXBO' */
    if (mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS) o->signaled = 1;
}
static void obs_native_cb(AXObserverRef ob, AXUIElementRef e, CFStringRef n, void *refcon) {
    int i;
    pthread_mutex_lock(&g_obs_mx);
    for (i = 0; i < NOBS; i++) if (g_obs[i].used && g_obs[i].h == ob) break;
    if (i < NOBS && g_oqn < OQ) {
        int k = (g_oqh + g_oqn) % OQ;
        g_oq[k].oi = i; g_oq[k].e = (AXUIElementRef)CFRetain(e); g_oq[k].n = (CFStringRef)CFRetain(n); g_oq[k].refcon = (u32)(uintptr_t)refcon; g_oqn++;
        obs_signal(&g_obs[i]);
    }
    pthread_mutex_unlock(&g_obs_mx);
}
static obs_t *obs_of(u32 g) { int i; if (!g) return NULL; for (i = 0; i < NOBS; i++) if (g_obs[i].used && g_obs[i].gmp == g) return &g_obs[i]; return NULL; }
/* AXObserverCreate(pid, callback, AXObserverRef *out) */
void axc_obscreate_fix(cpu_t *c) {
    pid_t p = (pid_t)c->gpr[3]; u32 cb = c->gpr[4], out = c->gpr[5], fmp, tramp, mk, ctx, a[5]; AXObserverRef h = NULL; AXError err; obs_t *o = NULL; int i;
    if (!axc_on() || p == getpid() || p <= 0 || !cb || !out) return;
    fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort"); tramp = guest_sym("CoreGraphics", "_CGGetEventTapList");
    if (!fmp || !tramp) return;
    if ((err = AXObserverCreate(p, obs_native_cb, &h))) { AL("client AXObserverCreate(%d) -> %d\n", (int)p, (int)err); hook_skip((u32)err); return; }
    pthread_mutex_lock(&g_obs_mx);
    for (i = 0; i < NOBS; i++) if (!g_obs[i].used) { o = &g_obs[i]; memset(o, 0, sizeof *o); o->used = 1; break; }
    pthread_mutex_unlock(&g_obs_mx);
    if (!o || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &o->port) != KERN_SUCCESS) { if (o) o->used = 0; CFRelease(h); hook_skip((u32)kAXErrorCannotComplete); return; }
    o->h = h; o->cb = cb;
    mk = guest_scratch_mark(); ctx = guest_scratch(20);
    st32(ctx, 0); st32(ctx + 4, AXO_MAGIC); st32(ctx + 8, 0); st32(ctx + 12, 0); st32(ctx + 16, 0);
    a[0] = 0; a[1] = o->port; a[2] = tramp; a[3] = ctx; a[4] = 0;
    o->gmp = guest_call(c, fmp, 5, a);
    guest_scratch_release(mk);
    if (!o->gmp) { pthread_mutex_lock(&g_obs_mx); o->used = 0; pthread_mutex_unlock(&g_obs_mx); CFRelease(h); hook_skip((u32)kAXErrorCannotComplete); return; }
    CFRunLoopAddSource(obs_rl(), AXObserverGetRunLoopSource(h), kCFRunLoopCommonModes);
    CFRunLoopWakeUp(obs_rl());
    st32(out, o->gmp);
    AL("client AXObserverCreate(%d) -> a stand-in %#x\n", (int)p, o->gmp);
    hook_skip(0);
}
/* AXObserverGetRunLoopSource(observer): the stand-in's guest source (made once, kept) */
void axc_obssrc_fix(cpu_t *c) {
    obs_t *o = obs_of(c->gpr[3]); u32 f, a[3];
    if (!o) return;
    if (!o->gsrc && (f = guest_sym("CoreFoundation", "_CFMachPortCreateRunLoopSource"))) { a[0] = 0; a[1] = o->gmp; a[2] = 0; o->gsrc = guest_call(c, f, 3, a); }
    hook_skip(o->gsrc);
}
/* AXObserverAddNotification(observer, element, notification, refcon) / Remove (observer, element, notification) */
static void obs_addrem(cpu_t *c, int add) {
    obs_t *o = obs_of(c->gpr[3]); AXUIElementRef e; CFStringRef n; AXError err;
    if (!o) return;
    e = arg_elem(c, c->gpr[4]); n = (CFStringRef)g2h(c, c->gpr[5], 0);
    if (!e || !n) err = kAXErrorIllegalArgument;
    else err = add ? AXObserverAddNotification(o->h, e, n, (void *)(uintptr_t)c->gpr[6]) : AXObserverRemoveNotification(o->h, e, n);
    axc_log(add ? "AXObserverAddNotification" : "AXObserverRemoveNotification", n, err);
    if (e) CFRelease(e);
    if (n) CFRelease(n);
    hook_skip((u32)err);
}
void axc_obsadd_fix(cpu_t *c) { obs_addrem(c, 1); }
void axc_obsrem_fix(cpu_t *c) { obs_addrem(c, 0); }
/* the stand-in observer's callout (tap.c's CGGetEventTapList, AXO_MAGIC): its queued notifications to the guest's callback */
int ax_obs_perform(cpu_t *c, u32 gmp, u32 info) {
    obs_t *o; int guard = 0;
    if (info != AXO_MAGIC || !(o = obs_of(gmp))) return 0;
    for (;;) {
        int k, found = -1; AXUIElementRef e = NULL; CFStringRef n = NULL; u32 refcon = 0, ge, gn, a[4];
        pthread_mutex_lock(&g_obs_mx);
        o->signaled = 0;
        for (k = 0; k < g_oqn; k++) if (g_obs[g_oq[(g_oqh + k) % OQ].oi].gmp == gmp) { found = (g_oqh + k) % OQ; break; }
        if (found < 0 || guard++ > OQ) { pthread_mutex_unlock(&g_obs_mx); return 1; }
        e = g_oq[found].e; n = g_oq[found].n; refcon = g_oq[found].refcon;
        /* (take it out: the ones before it, of other observers, move up one) */
        for (k = found; k != g_oqh; k = (k + OQ - 1) % OQ) g_oq[k] = g_oq[(k + OQ - 1) % OQ];
        g_oqh = (g_oqh + 1) % OQ; g_oqn--;
        pthread_mutex_unlock(&g_obs_mx);
        ge = h2g_client(c, e); gn = h2g_client(c, n);
        if (axlog()) { char b[128] = ""; CFStringGetCString(n, b, sizeof b, kCFStringEncodingUTF8); AL("client notification %s to the guest's observer %#x\n", b, gmp); }
        if (ge && gn) { a[0] = gmp; a[1] = ge; a[2] = gn; a[3] = refcon; guest_call(c, o->cb, 4, a); }
        if (ge) guest_cf_release(c, ge);
        if (gn) guest_cf_release(c, gn);
        CFRelease(e); CFRelease(n);
    }
}
int axc_want(void) { return axc_on(); }
