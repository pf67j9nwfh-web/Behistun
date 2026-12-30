/* tap.c - Quartz event taps for the guest.

   10.6's CGEventTapCreate asked its window server for the tap; with no such server here it returned NULL, so a
   program watching input (a key logger for macros, a hot-key utility, a mouse-gesture tool) got nothing.
   Now a tap is made with this Mac's CGEventTapCreate (CGEventTapCreateForPid for CGEventTapCreateForPSN, this
   process). A listen-only tap stays one. An active tap (kCGEventTapOptionDefault) is made active here too when
   this Mac allows it (Accessibility): each event waits for the guest's callback (on the guest's thread) for up
   to PPCX_TAP_WAITMS (250) ms, and what it returned is applied - NULL drops the event; a changed or another
   event changes its type, flags, keycode, characters and location - and events it posted with
   CGEventTapPostEvent go on before it. A callback too slow (its thread busy elsewhere) does not hold the user's
   input: the event goes on unchanged, and so do the next ones, unwaited, until the guest has caught up with
   them. Without Accessibility (or PPCX_TAP_LISTENONLY=1) an active tap is a listen-only one. The tap runs on
   a thread of ours; its events are queued and handed to
   the guest's callback on the thread whose run loop holds the tap's source: the guest's tap is a CFMachPort on a
   port of ours, whose callout is the bridged CGGetEventTapList told apart by its context (TAP_MAGIC). Each event
   reaches the guest as a guest CGEvent made with the guest's own CoreGraphics (type, location, flags,
   timestamp, the mouse, key and scroll fields, the typed characters).
   This Mac asks for Input Monitoring permission before a tap may see keys (as 10.6 wanted "access for assistive
   devices"); without it CGEventTapCreate is NULL, as it was on 10.6. kCGEventTapDisabledByTimeout /
   ByUserInput are passed on (also after the program's own CGEventTapEnable false, as 10.6 did: tapq) and a tap
   disabled by a timeout is enabled again. PPCX_NO_EVENTTAPS=1: NULL as before;
   PPCX_TAPLOG=1 logs.
   CGEventPost / CGEventPostToPSN: 10.6's sent the event to its window server, absent here ("Window Server is not
   available"); the guest's event is now made again as one of this Mac's (type, flags, location, keycode,
   characters, the mouse, key and scroll fields) and posted with this Mac's CGEventPost / CGEventPostToPid
   (allowed with Accessibility, as 10.6 wanted "access for assistive devices"; without it, and for this process's
   own PSN, the event goes into the app's own queue as CGPostMouseEvent's does). CGPostKeyboardEvent and
   CGPostScrollWheelEvent (10.6's older calls) the same way. PPCX_NO_EVENTPOST=1: as before. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <Carbon/Carbon.h>

#define R(n) (c->gpr[n])
#define NTAP 64
#define TAP_MAGIC 0x7a9e0000u /* + the tap's place in g_taps: its CFMachPort context's info */
#define QMAX 512

static int taplog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_TAPLOG") != 0;
    return v;
}

static int tap_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_EVENTTAPS");
    return v;
}

/* an event an active tap waits on: the guest's answer (refs: the waiting thread and the queue) */
typedef struct pend {
    int refs, done, drop, abandoned, valid, hasloc, nuc, nposts;
    int ty;
    u64 flags;
    s64 keycode;
    CGPoint loc;
    UniChar uc[32];
    CGEventRef posts[8];
} pend_t;

typedef struct {
    int used, signaled, enabled, active, lagging;
    pend_t *qp[QMAX], *cur;
    CFMachPortRef ntap;
    CFRunLoopSourceRef nsrc;
    mach_port_t port;
    ga_t gmp;
    u32 cb;
    ga_t refcon;
    u64 mask;
    CGEventRef q[QMAX];
    int qh, qn;
} tap_t;

static tap_t g_taps[NTAP];
static pthread_mutex_t g_tap_lock = PTHREAD_MUTEX_INITIALIZER;
static CFRunLoopRef g_tap_rl;
static pthread_cond_t g_tap_cv = PTHREAD_COND_INITIALIZER, g_tap_done_cv = PTHREAD_COND_INITIALIZER;

static int tap_waitms(void) {
    static int v = -1;
    if (v < 0) {
        const char *s = getenv("PPCX_TAP_WAITMS");
        v = s ? atoi(s) : 250;
        if (v < 1) v = 1;
    }
    return v;
}

static void pend_put(pend_t *p) { /* (g_tap_lock held) */
    int i;
    if (!p || --p->refs) return;
    for (i = 0; i < p->nposts; i++)
        if (p->posts[i]) CFRelease(p->posts[i]);
    free(p);
}

static int is_key(int ty) {
    return ty == kCGEventKeyDown || ty == kCGEventKeyUp || ty == kCGEventFlagsChanged;
}

static int is_mouse(int ty) {
    return (ty >= 1 && ty <= 7) || (ty >= 25 && ty <= 27) || ty == kCGEventScrollWheel;
}

/* the guest's answer applied to a native event: what differs */
static void res_apply(CGEventRef e, const pend_t *p) {
    if (p->ty != (int)CGEventGetType(e)) CGEventSetType(e, (CGEventType)p->ty);
    if (p->flags != (u64)CGEventGetFlags(e)) CGEventSetFlags(e, (CGEventFlags)p->flags);
    if (is_key(p->ty)) {
        UniChar b[32];
        UniCharCount n = 0;
        if (p->keycode != CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode))
            CGEventSetIntegerValueField(e, kCGKeyboardEventKeycode, p->keycode);
        if (p->ty != kCGEventFlagsChanged) {
            CGEventKeyboardGetUnicodeString(e, 32, &n, b);
            if ((int)n != p->nuc || memcmp(b, p->uc, 2 * (size_t)p->nuc))
                CGEventKeyboardSetUnicodeString(e, (UniCharCount)p->nuc, p->uc);
        }
    }
    if (p->hasloc) {
        CGPoint q = CGEventGetLocation(e);
        if (q.x - p->loc.x > 0.5 || p->loc.x - q.x > 0.5 || q.y - p->loc.y > 0.5 || p->loc.y - q.y > 0.5)
            CGEventSetLocation(e, p->loc);
    }
}

static tap_t *tap_of(ga_t gmp) {
    int k;
    if (!gmp) return 0;
    for (k = 0; k < NTAP; k++)
        if (g_taps[k].used && g_taps[k].gmp == gmp) return &g_taps[k];
    return 0;
}

static void *tap_thread(void *a) {
    (void)a;
    pthread_mutex_lock(&g_tap_lock);
    g_tap_rl = CFRunLoopGetCurrent();
    CFRetain(g_tap_rl);
    pthread_cond_broadcast(&g_tap_cv);
    pthread_mutex_unlock(&g_tap_lock);
    /* (a run loop with no source returns at once: a timer far away keeps it) */
    for (;;) {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(
            0, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, (CFRunLoopTimerCallBack)(void *)CFRunLoopStop, 0);
        CFRunLoopAddTimer(g_tap_rl, t, kCFRunLoopCommonModes);
        CFRelease(t);
        CFRunLoopRun();
    }
    return 0;
}

static CFRunLoopRef tap_rl(void) {
    static int started;
    pthread_mutex_lock(&g_tap_lock);
    if (!started) {
        pthread_t t;
        started = 1;
        pthread_create(&t, 0, tap_thread, 0);
        pthread_detach(t);
    }
    while (!g_tap_rl) pthread_cond_wait(&g_tap_cv, &g_tap_lock);
    pthread_mutex_unlock(&g_tap_lock);
    return g_tap_rl;
}

static void tap_signal(tap_t *t) { /* (g_tap_lock held) */
    mach_msg_header_t h;
    if (t->signaled || !t->port) return;
    memset(&h, 0, sizeof h);
    h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    h.msgh_size = sizeof h;
    /* 'TAPE' */
    h.msgh_remote_port = t->port;
    h.msgh_id = 0x54415045;
    if (mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS)
        t->signaled = 1;
}

static int type_ok(CGEventType ty) {
    return (ty >= 1 && ty <= 12) || ty == 14 || (ty >= 22 && ty <= 27) || ty == kCGEventTapDisabledByTimeout ||
           ty == kCGEventTapDisabledByUserInput;
}

/* This Mac's event tap has an event: it goes to the guest's callback through the tap's Mach port, and for an active
   tap the answer is waited for. */
static CGEventRef tap_native_cb(CGEventTapProxy proxy, CGEventType ty, CGEventRef e, void *info) {
    tap_t *t = info;
    pend_t *p = 0;
    int ok = 0;
    pthread_mutex_lock(&g_tap_lock);
    if (t->used) {
        if (ty == kCGEventTapDisabledByTimeout || ty == kCGEventTapDisabledByUserInput) {
            if (t->enabled && t->ntap) CGEventTapEnable(t->ntap, true);
        }
        if (type_ok(ty) &&
            (ty >= 64 || ((t->mask >> ty) & 1) || ty == kCGEventTapDisabledByTimeout ||
                ty == kCGEventTapDisabledByUserInput) &&
            t->qn < QMAX) {
            CGEventRef cp =
                (ty == kCGEventTapDisabledByTimeout || ty == kCGEventTapDisabledByUserInput) ? 0 : CGEventCreateCopy(e);
            if (cp || ty >= 64) {
                if (!cp) cp = CGEventCreate(0), CGEventSetType(cp, ty);
                if (t->active && t->enabled && !t->lagging && ty < 64 && (p = calloc(1, sizeof *p))) p->refs = 2;
                t->q[(t->qh + t->qn) % QMAX] = cp;
                t->qp[(t->qh + t->qn) % QMAX] = p;
                t->qn++;
                tap_signal(t);
            }
        }
    }
    if (p) { /* (an active tap: wait for the guest's answer) */
        struct timeval tv;
        struct timespec ts;
        long ns;
        gettimeofday(&tv, 0);
        ns = tv.tv_usec * 1000L + (long)tap_waitms() * 1000000L;
        ts.tv_sec = tv.tv_sec + ns / 1000000000L;
        ts.tv_nsec = ns % 1000000000L;
        while (!p->done && t->used)
            if (pthread_cond_timedwait(&g_tap_done_cv, &g_tap_lock, &ts)) break;
        if (p->done)
            ok = 1;
        else {
            p->abandoned = 1;
            t->lagging = 1;
            if (taplog())
                fprintf(stderr, "[tap] the guest's callback is late: events pass unchanged until it catches up\n");
        }
    }
    pthread_mutex_unlock(&g_tap_lock);
    if (ok) {
        int i;
        for (i = 0; i < p->nposts; i++) CGEventTapPostEvent(proxy, p->posts[i]);
        if (p->drop)
            e = 0;
        else if (p->valid)
            res_apply(e, p);
        if (taplog())
            fprintf(stderr, "[tap] event type %u: %s%s, %d posted\n", (unsigned)ty, p->drop ? "dropped" : "passed",
                !p->drop && p->valid ? " (as the guest left it)" : "", p->nposts);
    }
    if (p) {
        pthread_mutex_lock(&g_tap_lock);
        pend_put(p);
        pthread_mutex_unlock(&g_tap_lock);
    }
    return e;
}

/* the characters of a key event that carries none (this Mac's taps see some events before they are given their
   text): the keycode through the current keyboard layout, with the event's modifiers */
static UniCharCount key_chars(CGEventRef e, UniChar *b, UniCharCount max) {
    TISInputSourceRef src;
    CFDataRef d;
    UInt32 dead = 0, mods = 0;
    UniCharCount n = 0;
    CGEventFlags f = CGEventGetFlags(e);
    if (!(src = TISCopyCurrentKeyboardLayoutInputSource())) return 0;
    d = (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData);
    if (f & kCGEventFlagMaskShift) mods |= shiftKey >> 8;
    if (f & kCGEventFlagMaskAlphaShift) mods |= alphaLock >> 8;
    if (f & kCGEventFlagMaskAlternate) mods |= optionKey >> 8;
    if (f & kCGEventFlagMaskControl) mods |= controlKey >> 8;
    if (f & kCGEventFlagMaskCommand) mods |= cmdKey >> 8;
    if (d)
        UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(d),
            (UInt16)CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode),
            CGEventGetType(e) == kCGEventKeyUp ? kUCKeyActionUp : kUCKeyActionDown, mods, LMGetKbdType(),
            kUCKeyTranslateNoDeadKeysBit, &dead, max, &n, b);
    CFRelease(src);
    return n;
}

static u32 cgsym(const char *n) {
    return guest_sym("CoreGraphics", n);
}

static ga_t gcall(cpu_t *c, const char *fn, int n, ga_t a0, ga_t a1, ga_t a2, ga_t a3) {
    u32 f = cgsym(fn);
    ga_t a[4] = {a0, a1, a2, a3};
    return f ? guest_call(c, f, n, a) : 0;
}

/* fn(event, [field,] v): v a 64-bit integer - two registers in a 32-bit program, one in a 64-bit one */
static void gcall64(cpu_t *c, const char *fn, ga_t ge, int field, u64 v) {
    u32 f = cgsym(fn);
    reg_t a[4];
    int n = 0;
    if (!f) return;
    a[n++] = g2r(ge);
    if (field >= 0) a[n++] = (reg_t)field;
    if (WSZ == 8)
        a[n++] = (reg_t)v;
    else {
        a[n++] = (reg_t)(v >> 32);
        a[n++] = (reg_t)(u32)v;
    }
    guest_callr(c, f, n, a);
}

static u64 gget64(cpu_t *c, const char *fn, int n, ga_t ge, u32 field) {
    ga_t hi = gcall(c, fn, n, ge, field, 0, 0);
    return WSZ == 8 ? (u64)c->ret_w3 : (u64)hi << 32 | c->ret_r4;
}

static u32 fbits(double d) {
    float f = (float)d;
    u32 v;
    memcpy(&v, &f, 4);
    return v;
}

/* a guest CGEvent like this native one */
static ga_t guest_event(cpu_t *c, CGEventRef e) {
    static const int fields[] = {kCGMouseEventNumber, kCGMouseEventClickState, kCGMouseEventButtonNumber,
        kCGMouseEventDeltaX, kCGMouseEventDeltaY, kCGMouseEventSubtype, kCGKeyboardEventAutorepeat,
        kCGKeyboardEventKeycode, kCGKeyboardEventKeyboardType, kCGScrollWheelEventDeltaAxis1,
        kCGScrollWheelEventDeltaAxis2, kCGScrollWheelEventDeltaAxis3, kCGScrollWheelEventFixedPtDeltaAxis1,
        kCGScrollWheelEventFixedPtDeltaAxis2, kCGScrollWheelEventPointDeltaAxis1, kCGScrollWheelEventPointDeltaAxis2,
        kCGScrollWheelEventInstantMouser, kCGEventSourceUnixProcessID};
    CGEventType ty = CGEventGetType(e);
    ga_t ge = gcall(c, "_CGEventCreate", 1, 0, 0, 0, 0);
    u32 k;
    CGPoint p;
    u64 v;
    if (!ge) return 0;
    gcall(c, "_CGEventSetType", 2, ge, (u32)ty, 0, 0);
    if (ty >= 64) return ge;
    p = CGEventGetLocation(e);
    if (WSZ == 8) {
        reg_t r[3] = {g2r(ge), cgf_bits(p.x), cgf_bits(p.y)};
        u32 f = cgsym("_CGEventSetLocation");
        if (f) guest_callr(c, f, 3, r);
    } else
        gcall(c, "_CGEventSetLocation", 3, ge, fbits(p.x), fbits(p.y), 0);
    v = (u64)CGEventGetFlags(e);
    gcall64(c, "_CGEventSetFlags", ge, -1, v);
    v = (u64)CGEventGetTimestamp(e);
    gcall64(c, "_CGEventSetTimestamp", ge, -1, v);
    for (k = 0; k < sizeof fields / sizeof fields[0]; k++) {
        s64 iv = CGEventGetIntegerValueField(e, (CGEventField)fields[k]);
        if (iv) gcall64(c, "_CGEventSetIntegerValueField", ge, fields[k], (u64)iv);
    }
    if (ty == kCGEventKeyDown || ty == kCGEventKeyUp) {
        UniChar b[32];
        UniCharCount n = 0;
        u32 m = guest_scratch_mark(), gb = guest_scratch(64), i;
        CGEventKeyboardGetUnicodeString(e, 32, &n, b);
        if (!n) n = key_chars(e, b, 32);
        if (taplog()) fprintf(stderr, "[tap] key event: %lu characters (%04x)\n", (unsigned long)n, n ? b[0] : 0);
        if (gb && n) {
            for (i = 0; i < n; i++) st16(gb + 2 * i, b[i]);
            gcall(c, "_CGEventKeyboardSetUnicodeString", 3, ge, ga_of(n), gb, 0);
        }
        guest_scratch_release(m);
    }
    return ge;
}

/* what a guest CGEvent says (type, flags, keycode, characters, location) */
static void guest_extract(cpu_t *c, ga_t ge, pend_t *p) {
    u32 m;
    p->ty = (int)gcall(c, "_CGEventGetType", 1, ge, 0, 0, 0);
    p->flags = gget64(c, "_CGEventGetFlags", 1, ge, 0);
    if (is_key(p->ty)) {
        u32 gb, gn, i;
        p->keycode = (s64)gget64(c, "_CGEventGetIntegerValueField", 2, ge, kCGKeyboardEventKeycode);
        m = guest_scratch_mark();
        gb = guest_scratch(64);
        gn = guest_scratch(WSZ);
        if (gb && gn) {
            stl(gn, 0);
            gcall(c, "_CGEventKeyboardGetUnicodeString", 4, ge, 32, gn, gb);
            p->nuc = (int)ldl(gn);
            if (p->nuc > 32) p->nuc = 32;
            for (i = 0; i < (u32)p->nuc; i++) p->uc[i] = ld16(gb + 2 * i);
        }
        guest_scratch_release(m);
    }
    if (is_mouse(p->ty) && WSZ == 8) { /* (CGPoint of doubles, in r3 and r4) */
        gcall(c, "_CGEventGetLocation", 1, ge, 0, 0, 0);
        p->loc.x = cgf_reg(c->ret_w3);
        p->loc.y = cgf_reg(c->ret_w4);
        p->hasloc = 1;
    } else if (is_mouse(p->ty)) { /* (CGPoint of floats, through a hidden pointer) */
        u32 r;
        float x, y;
        u32 v;
        m = guest_scratch_mark();
        r = guest_scratch(8);
        if (r) {
            st32(r, 0);
            st32(r + 4, 0);
            gcall(c, "_CGEventGetLocation", 2, r, ge, 0, 0);
            v = ld32(r);
            memcpy(&x, &v, 4);
            v = ld32(r + 4);
            memcpy(&y, &v, 4);
            p->loc.x = x;
            p->loc.y = y;
            p->hasloc = 1;
        }
        guest_scratch_release(m);
    }
    p->valid = 1;
}

/* one of this Mac's events like a guest CGEvent */
static CGEventRef native_of_guest(cpu_t *c, ga_t ge) {
    static const int fields[] = {kCGMouseEventNumber, kCGMouseEventClickState, kCGMouseEventButtonNumber,
        kCGMouseEventDeltaX, kCGMouseEventDeltaY, kCGMouseEventSubtype, kCGKeyboardEventAutorepeat,
        kCGKeyboardEventKeyboardType, kCGScrollWheelEventDeltaAxis1, kCGScrollWheelEventDeltaAxis2,
        kCGScrollWheelEventDeltaAxis3, kCGScrollWheelEventFixedPtDeltaAxis1, kCGScrollWheelEventFixedPtDeltaAxis2,
        kCGScrollWheelEventPointDeltaAxis1, kCGScrollWheelEventPointDeltaAxis2, kCGScrollWheelEventInstantMouser,
        kCGEventSourceUserData};
    pend_t r;
    CGEventRef e;
    u32 k;
    memset(&r, 0, sizeof r);
    guest_extract(c, ge, &r);
    if (r.ty <= 0 || r.ty >= 64 || !(e = CGEventCreate(0))) return 0;
    CGEventSetType(e, (CGEventType)r.ty);
    res_apply(e, &r);
    for (k = 0; k < sizeof fields / sizeof fields[0]; k++) {
        s64 v = (s64)gget64(c, "_CGEventGetIntegerValueField", 2, ge, (u32)fields[k]);
        if (v) CGEventSetIntegerValueField(e, (CGEventField)fields[k], v);
    }
    return e;
}

static int post_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_EVENTPOST");
    return v;
}

void cgs_post_own(CGEventRef e); /* cgs_win.h */

static void post_native(u32 loc, CGEventRef e) { /* (e taken) */
    static int acc = -1;
    if (acc < 0) acc = CGPreflightPostEventAccess() ? 1 : 0;
    if (taplog())
        fprintf(stderr, "[tap] post (location %u, type %u keycode %lld)%s\n", loc, (unsigned)CGEventGetType(e),
            CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode),
            acc ? "" : ": no Accessibility, to the app itself");
    if (!acc) {
        cgs_post_own(e);
        return;
    }
    CGEventPost(loc <= 2 ? (CGEventTapLocation)loc : kCGHIDEventTap, e);
    CFRelease(e);
}

/* CGEventPost(tap location, event) */
void br_CGEventPost(cpu_t *c) {
    CGEventRef e;
    if (!post_on() || !R(4) || !(e = native_of_guest(c, ga_of(R(4))))) return;
    post_native(R(3), e);
}

/* CGPostKeyboardEvent(CGCharCode, CGKeyCode, boolean_t down) -> CGError */
void br_CGPostKeyboardEvent(cpu_t *c) {
    CGEventRef e;
    UniChar ch = (UniChar)(R(3) & 0xffff);
    if (!post_on()) {
        R(3) = 0;
        return;
    }
    if ((e = CGEventCreateKeyboardEvent(0, (CGKeyCode)(R(4) & 0xffff), (R(5) & 0xff) != 0))) {
        if (ch) CGEventKeyboardSetUnicodeString(e, 1, &ch);
        post_native(kCGHIDEventTap, e);
    }
    R(3) = 0;
}

/* CGPostScrollWheelEvent(wheelCount, wheel1, ...) -> CGError (lines) */
void br_CGPostScrollWheelEvent(cpu_t *c) {
    CGEventRef e;
    u32 n = R(3);
    if (!post_on() || n < 1 || n > 3) {
        R(3) = n < 1 || n > 3 ? 1001 : 0;
        return;
    }
    if ((e = CGEventCreateScrollWheelEvent(0, kCGScrollEventUnitLine, n, (int32_t)R(4), (int32_t)R(5), (int32_t)R(6))))
        post_native(kCGHIDEventTap, e);
    R(3) = 0;
}

/* CGEventPostToPSN(ProcessSerialNumber *, event): the process's pid from this Mac's Process Manager (the guest's
   serial numbers are this Mac's) */
void br_CGEventPostToPSN(cpu_t *c) {
    static OSStatus (*gpid)(const ProcessSerialNumber *, pid_t *);
    ProcessSerialNumber psn;
    pid_t pid = 0;
    CGEventRef e;
    if (!post_on() || !R(3) || !R(4)) return;
    if (!gpid) gpid = (OSStatus (*)(const ProcessSerialNumber *, pid_t *))dlsym(RTLD_DEFAULT, "GetProcessPID");
    psn.highLongOfPSN = ld32(R(3));
    psn.lowLongOfPSN = ld32(R(3) + 4);
    if (!gpid || gpid(&psn, &pid) || pid <= 0) {
        if (taplog())
            fprintf(stderr, "[tap] CGEventPostToPSN: no process %u.%u\n", (unsigned)psn.highLongOfPSN,
                (unsigned)psn.lowLongOfPSN);
        return;
    }
    if (!(e = native_of_guest(c, ga_of(R(4))))) return;
    if (taplog())
        fprintf(stderr, "[tap] CGEventPostToPSN(pid %d, type %u)%s\n", (int)pid, (unsigned)CGEventGetType(e),
            pid == getpid() ? ": this process" : "");
    if (pid == getpid()) {
        cgs_post_own(e);
        return;
    }
    CGEventPostToPid(pid, e);
    CFRelease(e);
}

/* the guest's callout: deliver the queued events to its callback on this thread */
static void tap_perform(cpu_t *c, tap_t *t) {
    int guard = 0;
    for (;;) {
        CGEventRef e;
        ga_t ge, gret, a[4];
        u32 cb;
        ga_t rc, gmp;
        CGEventType ty;
        pend_t *p;
        pthread_mutex_lock(&g_tap_lock);
        t->signaled = 0;
        if (!t->qn) t->lagging = 0; /* (caught up: an active tap waits again) */
        if (!t->used || !t->qn || guard++ > QMAX) {
            pthread_mutex_unlock(&g_tap_lock);
            return;
        }
        e = t->q[t->qh];
        p = t->qp[t->qh];
        t->qh = (t->qh + 1) % QMAX;
        t->qn--;
        cb = t->cb;
        rc = t->refcon;
        gmp = t->gmp;
        /* (too late: the event went on) */
        if (p && p->abandoned) {
            pend_put(p);
            p = 0;
        }
        t->cur = p;
        pthread_mutex_unlock(&g_tap_lock);
        ty = CGEventGetType(e);
        ge = guest_event(c, e);
        CFRelease(e);
        gret = 0;
        if (ge && cb) {
            /* (proxy: the tap) */
            a[0] = gmp;
            a[1] = (u32)ty;
            a[2] = ge;
            a[3] = rc;
            gret = guest_call(c, cb, 4, a);
            if (taplog())
                fprintf(stderr, "[tap] %08llx: event type %u to the guest's callback -> %08llx\n", (u64)gmp,
                    (unsigned)ty, (u64)gret);
            if (p) {
                if (gret)
                    guest_extract(c, gret, p);
                else
                    p->drop = 1;
            }
        }
        if (p) {
            pthread_mutex_lock(&g_tap_lock);
            t->cur = 0;
            p->done = 1;
            pthread_cond_broadcast(&g_tap_done_cv);
            pend_put(p);
            pthread_mutex_unlock(&g_tap_lock);
        }
        if (!ge || !cb) continue;
        /* (a new event: released after use, as 10.6 did) */
        if (gret && gret != ge) {
            u32 rel = guest_sym("CoreFoundation", "_CFRelease");
            a[0] = gret;
            if (rel) guest_call(c, rel, 1, a);
        }
        a[0] = ge;
        {
            u32 rel = guest_sym("CoreFoundation", "_CFRelease");
            if (rel) guest_call(c, rel, 1, a);
        }
    }
}

/* the guest's CFMachPort is gone (its context's release callback, with the info): so is the tap */
static void tap_released(cpu_t *c) {
    u32 k = R(3) - TAP_MAGIC;
    tap_t *t;
    CFMachPortRef n;
    CFRunLoopSourceRef s;
    mach_port_t port;
    if (k >= NTAP) return;
    t = &g_taps[k];
    pthread_mutex_lock(&g_tap_lock);
    if (!t->used) {
        pthread_mutex_unlock(&g_tap_lock);
        return;
    }
    n = t->ntap;
    s = t->nsrc;
    port = t->port;
    for (; t->qn; t->qn--, t->qh = (t->qh + 1) % QMAX) {
        CFRelease(t->q[t->qh]);
        pend_put(t->qp[t->qh]);
    }
    t->used = 0;
    t->ntap = 0;
    t->nsrc = 0;
    t->port = 0;
    t->gmp = 0;
    pthread_cond_broadcast(&g_tap_done_cv); /* (an event that waits for its answer goes on) */
    pthread_mutex_unlock(&g_tap_lock);
    if (taplog()) fprintf(stderr, "[tap] tap %u released\n", k);
    if (n) {
        CFMachPortInvalidate(n);
        CFRelease(n);
    }
    if (s) CFRelease(s);
    if (port) mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
}

/* CGEventTapCreate (forpid: ...ForPSN): a native tap, and the guest's Mach port and record for it. */
static void tap_create(cpu_t *c, int forpid) {
    u64 mask = WSZ == 8 ? (u64)R(6) : (u64)R(6) << 32 | R(7);
    u32 cb = R(O64(8, 7));
    ga_t refcon = ga_of(R(O64(9, 8)));
    u32 loc = R(3), place = R(4), opts = R(5);
    tap_t *t = 0;
    int k;
    CFMachPortRef n;
    u32 fmp, tramp, mk, ctx;
    ga_t a[5];
    static u32 frelease;
    if (!tap_on() || !cb) {
        R(3) = 0;
        return;
    }
    pthread_mutex_lock(&g_tap_lock);
    for (k = 0; k < NTAP; k++)
        if (!g_taps[k].used) {
            t = &g_taps[k];
            memset(t, 0, sizeof *t);
            t->used = 1;
            break;
        }
    pthread_mutex_unlock(&g_tap_lock);
    if (!t) {
        R(3) = 0;
        return;
    }
    t->cb = cb;
    t->refcon = refcon;
    t->mask = mask;
    t->enabled = 1;
    t->active = opts == kCGEventTapOptionDefault && !getenv("PPCX_TAP_LISTENONLY");
    /* (the mask may name event types this Mac's taps refuse: those of 10.6 only) */
    for (;;) {
        CGEventTapOptions o = t->active ? kCGEventTapOptionDefault : kCGEventTapOptionListenOnly;
        n = forpid
                ? CGEventTapCreateForPid(getpid(), (CGEventTapPlacement)place, o, (CGEventMask)mask, tap_native_cb, t)
                : CGEventTapCreate(loc <= 2 ? (CGEventTapLocation)loc : kCGSessionEventTap, (CGEventTapPlacement)place,
                      o, (CGEventMask)mask, tap_native_cb, t);
        if (n || !t->active) break;
        if (taplog()) fprintf(stderr, "[tap] no active tap (Accessibility?): a listen-only one\n");
        t->active = 0;
    }
    if (taplog())
        fprintf(stderr, "[tap] CGEventTapCreate%s(location %u, place %u, options %u, mask %#llx) -> native %p%s\n",
            forpid ? "ForPSN" : "", loc, place, opts, (unsigned long long)mask, (void *)n,
            t->active ? " (active)" : "");
    fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
    tramp = cgsym("_CGGetEventTapList");
    if (!n || !fmp || !tramp ||
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &t->port) != KERN_SUCCESS) {
        if (n) {
            CFMachPortInvalidate(n);
            CFRelease(n);
        }
        t->used = 0;
        R(3) = 0;
        return;
    }
    mk = guest_scratch_mark();
    ctx = guest_scratch(5 * WSZ);
    memset(GPTR(ctx), 0, 5 * WSZ);
    stp(ctx + WSZ, TAP_MAGIC + (u32)k);
    if (!frelease) frelease = guest_hostfn(tap_released);
    stp(ctx + 3 * WSZ, frelease); /* { version, info, retain, release, description } */
    a[0] = 0;
    a[1] = t->port;
    a[2] = tramp;
    a[3] = ctx;
    a[4] = 0;
    t->gmp = guest_call(c, fmp, 5, a);
    guest_scratch_release(mk);
    if (!t->gmp) {
        CFMachPortInvalidate(n);
        CFRelease(n);
        mach_port_mod_refs(mach_task_self(), t->port, MACH_PORT_RIGHT_RECEIVE, -1);
        t->used = 0;
        R(3) = 0;
        return;
    }
    t->ntap = n;
    t->nsrc = CFMachPortCreateRunLoopSource(0, n, 0);
    CFRunLoopAddSource(tap_rl(), t->nsrc, kCFRunLoopCommonModes);
    CFRunLoopWakeUp(tap_rl());
    R(3) = t->gmp;
}

void br_CGEventTapCreate(cpu_t *c) {
    tap_create(c, 0);
}

void br_CGEventTapCreateForPSN(cpu_t *c) {
    tap_create(c, 1);
}

void br_CGEventTapEnable(cpu_t *c) {
    tap_t *t = tap_of(ga_of(R(3)));
    if (t) {
        t->enabled = R(4) & 0xff ? 1 : 0;
        CGEventTapEnable(t->ntap, t->enabled);
        if (taplog()) fprintf(stderr, "[tap] %08llx enabled %d\n", (u64)R(3), t->enabled);
    }
}

void br_CGEventTapIsEnabled(cpu_t *c) {
    tap_t *t = tap_of(ga_of(R(3)));
    R(3) = t && t->ntap ? (u32)CGEventTapIsEnabled(t->ntap) : 0;
}

/* CGEventTapPostEvent(proxy, event) from an active tap's callback: the event goes on before the one the callback
   was given (from the tap's own thread, with the proxy it was given); otherwise (listen-only, or the callback
   late) nothing - an event posted to the session again would come back to this tap */
void br_CGEventTapPostEvent(cpu_t *c) {
    tap_t *t = tap_of(ga_of(R(3)));
    ga_t ge = ga_of(R(4));
    pend_t r;
    CGEventRef ne;
    if (!t || !ge) return;
    memset(&r, 0, sizeof r);
    guest_extract(c, ge, &r);
    if (!(ne = CGEventCreate(0))) return;
    CGEventSetType(ne, (CGEventType)r.ty);
    res_apply(ne, &r);
    pthread_mutex_lock(&g_tap_lock);
    if (t->cur && !t->cur->abandoned && t->cur->nposts < 8) {
        t->cur->posts[t->cur->nposts++] = ne;
        ne = 0;
    }
    pthread_mutex_unlock(&g_tap_lock);
    if (taplog())
        fprintf(stderr, "[tap] %08llx: CGEventTapPostEvent type %d%s\n", (u64)R(3), r.ty,
            ne ? " (not from an active tap's callback: not posted)" : "");
    if (ne) CFRelease(ne);
}

/* CGGetEventTapList(max, list, count *): the guest's own taps are not listed (0). Also the guest callout of our
   taps' CFMachPorts: (port, msg, size, info = TAP_MAGIC + the tap's place) */
int ax_obs_perform(cpu_t *c, ga_t gmp, u32 info); /* ax.c: an accessibility observer's stand-in */

void br_CGGetEventTapList(cpu_t *c) {
    tap_t *t;
    int ours = (u32)R(6) - TAP_MAGIC < NTAP;
    if (!ours && R(6) && ax_obs_perform(c, ga_of(R(3)), R(6))) return;
    if (ours && (t = tap_of(ga_of(R(3))))) {
        tap_perform(c, t);
        return;
    }
    if (R(5)) st32(R(5), 0);
    R(3) = 0;
}
