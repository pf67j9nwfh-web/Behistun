/* The old HID plug-in interfaces (IOHIDDeviceInterface, 121 and 122, IOHIDQueueInterface and
   IOHIDOutputTransactionInterface), as games and HID Utilities used them before Mac OS X 10.5.
   IOCreatePlugInInterfaceForService(service, kIOHIDDeviceUserClientTypeID, ...) reached 10.6's IOHIDLib,
   whose user client cannot work here: PowerPC programs got no interface (tests/periph hidold). The plug-in
   is this Mac's: the guest gets objects of its own (a word for the function table, a word for the native
   interface's slot) whose functions are host functions (guest_hostfn) calling the native interface.
   Event structures are translated (IOHIDEventStruct is 28 bytes, big-endian, in the guest); element lists
   and matching dictionaries go through CF. Callbacks (removal, event callouts, set-value and report
   completions, interrupt reports) come from this Mac's run loop and are called by the guest's main thread
   (svc.c hid_queue_guest_call). PPCX_NO_HIDOLD=1 leaves it to the guest; PPCX_HIDLOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/hid/IOHIDLib.h>

ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
void hid_queue_guest_call(u32 fn, int n, const ga_t *args, ga_t gbuf, const void *hbuf, ga_t len);
CFPropertyListRef svc_nplist(cpu_t *c, ga_t g);

int hidold_on(void) {
    return !getenv("PPCX_NO_HIDOLD");
}

static int hid_log_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_HIDLOG") ? 1 : 0;
    return v;
}

#define HLOG(...)                                       \
    do {                                                \
        if (hid_log_on()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

enum { K_PLUG = 1, K_DEV, K_QUEUE, K_TRANS, K_USBDEV, K_USBIF };

#define NOBJ 256

typedef struct {
    int kind, refs;
    u32 g; /* the guest object */
    /* the native interface (IOCFPlugInInterface **, IOHIDDeviceInterface122 **, ...) */
    void *n;
    int dev; /* a queue's / transaction's device slot */
    ga_t cb, target, refcon; /* removal callback (device), event callout (queue) */
    /* interrupt report handler (device) */
    ga_t rbuf, rsize;
    u32 rcb;
    ga_t rtarget, rrefcon;
    void *hrbuf;
    ga_t gsrc; /* the guest run loop source handed out */
    CFRunLoopSourceRef nsrc; /* the native one, on this Mac's main run loop */
} hobj_t;

static hobj_t g_objects[NOBJ];
static pthread_mutex_t g_hid_lock = PTHREAD_MUTEX_INITIALIZER;

static int slot_new(int kind, void *n) {
    int i;
    pthread_mutex_lock(&g_hid_lock);
    for (i = 1; i < NOBJ; i++)
        if (!g_objects[i].kind) {
            memset(&g_objects[i], 0, sizeof g_objects[i]);
            g_objects[i].kind = kind;
            g_objects[i].n = n;
            g_objects[i].refs = 1;
            break;
        }
    pthread_mutex_unlock(&g_hid_lock);
    return i < NOBJ ? i : 0;
}

static ga_t vtable_of(int kind);

/* the guest object: [function table][slot] */
static u32 obj_new(int kind, void *n) {
    int i = slot_new(kind, n);
    u32 g;
    if (!i) return 0;
    if (!(g = (u32)mem_alloc(0, 16, MEM_LOW))) {
        g_objects[i].kind = 0;
        return 0;
    }
    stp(g, vtable_of(kind));
    st32(g + WSZ, 0x48494f00u | (u32)i);
    st32(g + WSZ + 4, (u32)i);
    g_objects[i].g = g;
    return g;
}

static int slot_of(ga_t g, int kind) {
    u32 i;
    if (!g || !mem_mapped(g, WSZ + 8) || (ld32(g + WSZ) & 0xffffff00u) != 0x48494f00u) return 0;
    i = ld32(g + WSZ + 4);
    if (i == 0 || i >= NOBJ || g_objects[i].kind != kind || g_objects[i].g != g) return 0;
    return (int)i;
}

static int is_ours(ga_t g) {
    return g && mem_mapped(g, WSZ + 8) && (ld32(g + WSZ) & 0xffffff00u) == 0x48494f00u;
}

#define DEV(i) ((IOHIDDeviceInterface122 **)g_objects[i].n)
#define QUE(i) ((IOHIDQueueInterface **)g_objects[i].n)
#define TRN(i) ((IOHIDOutputTransactionInterface **)g_objects[i].n)
#define RET(v) (c->gpr[3] = (u32)(v))
#define ARG(k) ((k) < 8 ? c->gpr[3 + (k)] : ldp(ga_of(c->gpr[1]) + WSZ * (6 + (u32)(k))))

/* IOHIDEventStruct: guest {type, cookie, value, timestamp (2 words), longValueSize, longValue} */
static void ev_out(ga_t g, const IOHIDEventStruct *e) {
    st32(g, (u32)e->type);
    st32(g + 4, (u32)(uintptr_t)e->elementCookie);
    st32(g + 8, (u32)e->value);
    /* (long values are not passed on) */
    st32(g + 12, e->timestamp.hi);
    st32(g + 16, e->timestamp.lo);
    st32(g + 20, 0);
    stp(g + 24, 0);
    if (e->longValue) free(e->longValue);
}

static void event_to_guest(ga_t g, IOHIDEventStruct *e) {
    memset(e, 0, sizeof *e);
    e->type = (IOHIDElementType)ld32(g);
    e->elementCookie = (IOHIDElementCookie)(uintptr_t)ld32(g + 4);
    e->value = (SInt32)ld32(g + 8);
    e->timestamp.hi = ld32(g + 12);
    e->timestamp.lo = ld32(g + 16);
}

static int event_ptr_ok(ga_t g) {
    return g && mem_mapped(g, 24 + WSZ);
}

/* a guest run loop source to hand out (never signalled: the native one is on this Mac's main run loop) */
static void nop_fn(cpu_t *c) {
    (void)c;
}

static ga_t guest_dummy_source(cpu_t *c) {
    static u32 fcreate, perform;
    u32 m, ctx;
    ga_t a[3], r;
    if (!fcreate) fcreate = guest_sym("CoreFoundation", "_CFRunLoopSourceCreate");
    if (!perform) perform = guest_hostfn(nop_fn);
    if (!fcreate || !perform) return 0;
    m = guest_scratch_mark();
    ctx = guest_scratch(10 * WSZ);
    stp(ctx + 9 * WSZ, perform); /* version 0: ... perform */
    a[0] = 0;
    a[1] = 0;
    a[2] = ctx;
    r = guest_call(c, fcreate, 3, a);
    guest_scratch_release(m);
    return r;
}

static IOReturn usb_async_source(cpu_t *c, int i, ga_t out);

static IOReturn async_source(cpu_t *c, int i, ga_t out) {
    IOReturn r = kIOReturnSuccess;
    if (g_objects[i].kind == K_USBDEV || g_objects[i].kind == K_USBIF) return usb_async_source(c, i, out);
    if (!g_objects[i].nsrc) {
        CFRunLoopSourceRef s = NULL;
        if (g_objects[i].kind == K_DEV)
            r = (*DEV(i))->createAsyncEventSource(DEV(i), &s);
        else if (g_objects[i].kind == K_QUEUE)
            r = (*QUE(i))->createAsyncEventSource(QUE(i), &s);
        else if (g_objects[i].kind == K_TRANS)
            r = (*TRN(i))->createAsyncEventSource(TRN(i), &s);
        if (!r && s) {
            g_objects[i].nsrc = s;
            CFRunLoopAddSource(CFRunLoopGetMain(), s, kCFRunLoopDefaultMode);
        }
    }
    if (!r && !g_objects[i].gsrc) g_objects[i].gsrc = guest_dummy_source(c);
    if (out && mem_mapped(out, WSZ)) stp(out, r ? 0 : g_objects[i].gsrc);
    return r;
}

#include "hidold_usb.h"

static IOReturn usb_async_source(cpu_t *c, int i, ga_t out) {
    static dispatch_once_t once;
    IOReturn r = kIOReturnSuccess;
    if (!g_objects[i].nsrc) {
        CFRunLoopSourceRef s = NULL;
        dispatch_once_f(&once, NULL, usb_thread_start);
        r = g_objects[i].kind == K_USBDEV ? (*USBD(i))->CreateDeviceAsyncEventSource(USBD(i), &s)
                                          : (*USBI(i))->CreateInterfaceAsyncEventSource(USBI(i), &s);
        if (!r && s && g_url) {
            g_objects[i].nsrc = s;
            CFRunLoopAddSource(g_url, s, kCFRunLoopDefaultMode);
            CFRunLoopWakeUp(g_url);
            g_objects[i].gsrc = usb_guest_source(c, i);
        }
    }
    if (guest_ok(out, WSZ)) stp(out, r ? 0 : g_objects[i].gsrc);
    return r;
}

/* ---- IUnknown ---- */
static int slot_any(ga_t g) {
    u32 i;
    if (!is_ours(g)) return 0;
    i = ld32(g + WSZ + 4);
    return i && i < NOBJ && g_objects[i].kind && g_objects[i].g == g ? (int)i : 0;
}

static void f_addref(cpu_t *c) {
    int i = slot_any(ga_of(ARG(0)));
    if (i) g_objects[i].refs++;
    RET(i ? g_objects[i].refs : 0);
}

/* Release of any of the objects here: the last one frees the native object, its run loop sources and its slot. */
static void f_release(cpu_t *c) {
    int i = slot_any(ga_of(ARG(0)));
    int r;
    if (!i) {
        RET(0);
        return;
    }
    r = --g_objects[i].refs;
    if (r <= 0) {
        IUnknownVTbl **n = (IUnknownVTbl **)g_objects[i].n;
        if (g_objects[i].kind == K_USBDEV || g_objects[i].kind == K_USBIF) usb_forget(i);
        if (g_objects[i].nsrc) {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), g_objects[i].nsrc, kCFRunLoopDefaultMode);
            g_objects[i].nsrc = NULL;
        }
        if (g_objects[i].kind == K_PLUG)
            IODestroyPlugInInterface((IOCFPlugInInterface **)n);
        else if (n)
            (*n)->Release(n);
        free(g_objects[i].hrbuf);
        st32(g_objects[i].g + WSZ, 0);
        mem_free(g_objects[i].g, 16);
        g_objects[i].kind = 0;
        r = 0;
    }
    RET(r);
}

static CFUUIDBytes iid_arg(cpu_t *c) { /* REFIID by value: r4-r7 (64-bit: r4, r5) */
    CFUUIDBytes b;
    u32 w[4];
    int k;
    for (k = 0; k < 4; k++) w[k] = WSZ == 8 ? (u32)((u64)c->gpr[4 + k / 2] >> (k & 1 ? 0 : 32)) : c->gpr[4 + k];
    for (k = 0; k < 16; k++) ((UInt8 *)&b)[k] = (UInt8)(w[k / 4] >> (24 - 8 * (k % 4)));
    return b;
}

static void hid_query_interface(cpu_t *c) { /* QueryInterface(this, REFIID, LPVOID *) */
    int i = slot_any(ga_of(ARG(0)));
    ga_t out = ga_of(c->gpr[O64(8, 6)]);
    CFUUIDBytes iid = iid_arg(c);
    CFUUIDRef u = CFUUIDCreateFromUUIDBytes(NULL, iid);
    IUnknownVTbl **n = i ? (IUnknownVTbl **)g_objects[i].n : NULL;
    void *r = NULL;
    HRESULT h = E_NOINTERFACE;
    u32 g = 0;
    if (!i || !n) {
        RET(E_INVALIDARG);
        CFRelease(u);
        return;
    }
    if (CFEqual(u, IUnknownUUID) || (g_objects[i].kind == K_PLUG && CFEqual(u, kIOCFPlugInInterfaceID))) {
        g_objects[i].refs++;
        g = g_objects[i].g;
        h = S_OK;
    } else if (g_objects[i].kind == K_PLUG &&
               (CFEqual(u, kIOHIDDeviceInterfaceID) || CFEqual(u, kIOHIDDeviceInterfaceID121) ||
                   CFEqual(u, kIOHIDDeviceInterfaceID122))) {
        /* always the 1.2.2 interface natively: the 1.0 and 1.2.1 tables are its beginning */
        h = (*n)->QueryInterface(n, CFUUIDGetUUIDBytes(kIOHIDDeviceInterfaceID122), &r);
        if (h == S_OK && r && !(g = obj_new(K_DEV, r))) {
            ((IUnknownVTbl **)r)[0]->Release(r);
            h = E_OUTOFMEMORY;
        }
    } else if (g_objects[i].kind == K_PLUG)
        h = usb_query(n, u, &g);
    if (out && mem_mapped(out, WSZ)) stp(out, g);
    HLOG("[hidold] QueryInterface (%s) -> %#x, %08x\n", g_objects[i].kind == K_PLUG ? "plug-in" : "object", (unsigned)h,
        g);
    CFRelease(u);
    RET(h);
}

/* ---- IOCFPlugInInterface: Probe, Start, Stop ---- */
static void f_plug_probe(cpu_t *c) {
    if (ARG(3) && mem_mapped(ARG(3), 4)) st32(ARG(3), 0);
    RET(kIOReturnSuccess);
}

static void f_plug_start(cpu_t *c) {
    (void)c;
    RET(kIOReturnSuccess);
}

static void f_plug_stop(cpu_t *c) {
    (void)c;
    RET(kIOReturnSuccess);
}

/* ---- IOHIDDeviceInterface (122) ---- */
static int devarg(cpu_t *c) {
    return slot_of(ga_of(ARG(0)), K_DEV);
}

static void f_dev_cres(cpu_t *c) {
    int i = devarg(c);
    RET(i ? async_source(c, i, ARG(1)) : kIOReturnBadArgument);
}

static void f_dev_gres(cpu_t *c) {
    int i = devarg(c);
    RET(i ? g_objects[i].gsrc : 0);
}

static void f_dev_cport(cpu_t *c) {
    int i = devarg(c);
    mach_port_t p = 0;
    IOReturn r = i ? (*DEV(i))->createAsyncPort(DEV(i), &p) : kIOReturnBadArgument;
    if (ARG(1) && mem_mapped(ARG(1), 4)) st32(ARG(1), p);
    RET(r);
}

static void f_dev_gport(cpu_t *c) {
    int i = devarg(c);
    RET(i ? (*DEV(i))->getAsyncPort(DEV(i)) : 0);
}

static void f_dev_open(cpu_t *c) {
    int i = devarg(c);
    IOReturn r = i ? (*DEV(i))->open(DEV(i), ARG(1)) : kIOReturnBadArgument;
    HLOG("[hidold] open -> %#x\n", r);
    RET(r);
}

static void f_dev_close(cpu_t *c) {
    int i = devarg(c);
    RET(i ? (*DEV(i))->close(DEV(i)) : kIOReturnBadArgument);
}

static void n_removal(void *target, IOReturn result, void *refcon, void *sender) {
    int i = (int)(intptr_t)target;
    ga_t a[4];
    (void)refcon;
    (void)sender;
    if (i <= 0 || i >= NOBJ || g_objects[i].kind != K_DEV || !g_objects[i].cb) return;
    a[0] = g_objects[i].target;
    a[1] = (u32)result;
    a[2] = g_objects[i].refcon;
    a[3] = g_objects[i].g;
    hid_queue_guest_call(g_objects[i].cb, 4, a, 0, NULL, 0);
}

static void f_dev_setremoval(cpu_t *c) { /* setRemovalCallback(this, cb, target, refcon) */
    int i = devarg(c);
    IOReturn r;
    if (!i) {
        RET(kIOReturnBadArgument);
        return;
    }
    g_objects[i].cb = ga_of(ARG(1));
    g_objects[i].target = ga_of(ARG(2));
    g_objects[i].refcon = ga_of(ARG(3));
    r = (*DEV(i))->setRemovalCallback(DEV(i), ARG(1) ? n_removal : NULL, (void *)(intptr_t)i, NULL);
    RET(r);
}

static void f_dev_getvalue(cpu_t *c) { /* getElementValue(this, cookie, IOHIDEventStruct *) */
    int i = devarg(c);
    IOHIDEventStruct e;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    memset(&e, 0, sizeof e);
    r = (*DEV(i))->getElementValue(DEV(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e);
    if (!r) ev_out(ga_of(ARG(2)), &e);
    RET(r);
}

static void f_dev_queryvalue(cpu_t *c) { /* queryElementValue(this, cookie, ev, timeout, cb, target, refcon) */
    int i = devarg(c);
    IOHIDEventStruct e;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    event_to_guest(ga_of(ARG(2)), &e);
    r = (*DEV(i))->queryElementValue(DEV(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e, ARG(3), NULL, NULL, NULL);
    if (!r) ev_out(ga_of(ARG(2)), &e);
    if (ARG(4)) {
        ga_t a[4] = {ga_of(ARG(5)), (u32)r, ga_of(ARG(6)), ga_of(ARG(0))};
        hid_queue_guest_call(ARG(4), 4, a, 0, NULL, 0);
    }
    RET(r);
}

static void f_dev_setvalue(cpu_t *c) { /* setElementValue(this, cookie, ev, timeout, cb, target, refcon) */
    int i = devarg(c);
    IOHIDEventStruct e;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    event_to_guest(ga_of(ARG(2)), &e);
    r = (*DEV(i))->setElementValue(DEV(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e, ARG(3), NULL, NULL, NULL);
    if (ARG(4)) {
        ga_t a[4] = {ga_of(ARG(5)), (u32)r, ga_of(ARG(6)), ga_of(ARG(0))};
        hid_queue_guest_call(ARG(4), 4, a, 0, NULL, 0);
    }
    RET(r);
}

static void f_dev_startall(cpu_t *c) {
    int i = devarg(c);
    RET(i ? (*DEV(i))->startAllQueues(DEV(i)) : kIOReturnBadArgument);
}

static void f_dev_stopall(cpu_t *c) {
    int i = devarg(c);
    RET(i ? (*DEV(i))->stopAllQueues(DEV(i)) : kIOReturnBadArgument);
}

static void f_dev_allocqueue(cpu_t *c) {
    int i = devarg(c);
    IOHIDQueueInterface **q;
    u32 g = 0;
    if (i && (q = (*DEV(i))->allocQueue(DEV(i))) && !(g = obj_new(K_QUEUE, q))) (*q)->Release(q);
    if (g) g_objects[ld32(g + WSZ + 4)].dev = i;
    RET(g);
}

static void f_dev_alloctrans(cpu_t *c) {
    int i = devarg(c);
    IOHIDOutputTransactionInterface **t;
    u32 g = 0;
    if (i && (t = (*DEV(i))->allocOutputTransaction(DEV(i))) && !(g = obj_new(K_TRANS, t))) (*t)->Release(t);
    if (g) g_objects[ld32(g + WSZ + 4)].dev = i;
    RET(g);
}

/* setReport(this, type, id, buffer, size, timeout, cb, target, refcon) */
static void f_dev_setreport(cpu_t *c) {
    int i = devarg(c);
    ga_t sz = ga_of(ARG(4));
    void *b;
    IOReturn r;
    if (!i || sz > (1u << 20) || (sz && !mem_mapped(ARG(3), sz)) || !(b = malloc(sz ? sz : 1))) {
        RET(kIOReturnBadArgument);
        return;
    }
    mem_copyin(b, ARG(3), sz);
    r = (*DEV(i))->setReport(DEV(i), (IOHIDReportType)ARG(1), ARG(2), b, sz, ARG(5), NULL, NULL, NULL);
    free(b);
    if (ARG(6)) {
        ga_t a[5] = {ga_of(ARG(7)), (u32)r, ga_of(ARG(8)), ga_of(ARG(0)), gint(sz)};
        hid_queue_guest_call(ARG(6), 5, a, 0, NULL, 0);
    }
    RET(r);
}

/* getReport(this, type, id, buffer, UInt32 *size, timeout, cb, target, refcon) */
static void f_dev_getreport(cpu_t *c) {
    int i = devarg(c);
    ga_t psz = ga_of(ARG(4));
    u32 sz;
    void *b;
    IOReturn r;
    UInt32 n;
    if (!i || !psz || !mem_mapped(psz, 4) || (sz = ld32(psz)) > (1u << 20) || (sz && !mem_mapped(ARG(3), sz)) ||
        !(b = calloc(1, sz ? sz : 1))) {
        RET(kIOReturnBadArgument);
        return;
    }
    n = sz;
    r = (*DEV(i))->getReport(DEV(i), (IOHIDReportType)ARG(1), ARG(2), b, &n, ARG(5), NULL, NULL, NULL);
    if (!r) {
        if (n > sz) n = sz;
        mem_copyout(ARG(3), b, n);
        st32(psz, n);
    }
    free(b);
    if (ARG(6)) {
        ga_t a[5] = {ga_of(ARG(7)), (u32)r, ga_of(ARG(8)), ga_of(ARG(0)), gint(n)};
        hid_queue_guest_call(ARG(6), 5, a, 0, NULL, 0);
    }
    RET(r);
}

static void f_dev_copyelements(cpu_t *c) { /* copyMatchingElements(this, CFDictionaryRef, CFArrayRef *) */
    int i = devarg(c);
    CFDictionaryRef m = NULL;
    CFArrayRef a = NULL;
    IOReturn r;
    ga_t g = 0;
    if (!i) {
        RET(kIOReturnBadArgument);
        return;
    }
    if (ARG(1)) {
        CFPropertyListRef p = svc_nplist(c, ga_of(ARG(1)));
        if (p && CFGetTypeID(p) == CFDictionaryGetTypeID())
            m = (CFDictionaryRef)p;
        else if (p)
            CFRelease(p);
    }
    r = (*DEV(i))->copyMatchingElements(DEV(i), m, &a);
    if (!r && a) g = guest_cf_from_native(c, a);
    if (ARG(2) && mem_mapped(ARG(2), WSZ)) stp(ARG(2), g);
    HLOG("[hidold] copyMatchingElements -> %#x, %ld elements\n", r, a ? (long)CFArrayGetCount(a) : -1L);
    if (a) CFRelease(a);
    if (m) CFRelease(m);
    RET(r);
}

static void n_report(void *target, IOReturn result, void *refcon, void *sender, uint32_t size) {
    int i = (int)(intptr_t)target;
    ga_t a[5];
    (void)refcon;
    (void)sender;
    if (i <= 0 || i >= NOBJ || g_objects[i].kind != K_DEV || !g_objects[i].rcb) return;
    if (size > g_objects[i].rsize) size = g_objects[i].rsize;
    a[0] = g_objects[i].rtarget;
    a[1] = (u32)result;
    a[2] = g_objects[i].rrefcon;
    a[3] = g_objects[i].g;
    a[4] = gint(size);
    hid_queue_guest_call(g_objects[i].rcb, 5, a, g_objects[i].rbuf, g_objects[i].hrbuf, size);
}

/* setInterruptReportHandlerCallback(this, buffer, size, cb, target, refcon) */
static void f_dev_setinterrupt(cpu_t *c) {
    int i = devarg(c);
    ga_t sz = ga_of(ARG(2));
    IOReturn r;
    if (!i || sz > (1u << 20) || !mem_mapped(ARG(1), sz ? sz : 1)) {
        RET(kIOReturnBadArgument);
        return;
    }
    free(g_objects[i].hrbuf);
    g_objects[i].hrbuf = calloc(1, sz ? sz : 1);
    g_objects[i].rbuf = ga_of(ARG(1));
    g_objects[i].rsize = sz;
    g_objects[i].rcb = ARG(3);
    g_objects[i].rtarget = ga_of(ARG(4));
    g_objects[i].rrefcon = ga_of(ARG(5));
    r = (*DEV(i))->setInterruptReportHandlerCallback(
        DEV(i), g_objects[i].hrbuf, sz, ARG(3) ? n_report : NULL, (void *)(intptr_t)i, NULL);
    RET(r);
}

/* ---- IOHIDQueueInterface ---- */
static int queue_slot_arg(cpu_t *c) {
    return slot_of(ga_of(ARG(0)), K_QUEUE);
}

static void f_q_cres(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? async_source(c, i, ARG(1)) : kIOReturnBadArgument);
}

static void f_q_gres(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? g_objects[i].gsrc : 0);
}

static void f_q_cport(cpu_t *c) {
    int i = queue_slot_arg(c);
    mach_port_t p = 0;
    IOReturn r = i ? (*QUE(i))->createAsyncPort(QUE(i), &p) : kIOReturnBadArgument;
    if (ARG(1) && mem_mapped(ARG(1), 4)) st32(ARG(1), p);
    RET(r);
}

static void f_q_gport(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->getAsyncPort(QUE(i)) : 0);
}

static void f_q_create(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->create(QUE(i), ARG(1), ARG(2)) : kIOReturnBadArgument);
}

static void f_q_dispose(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->dispose(QUE(i)) : kIOReturnBadArgument);
}

static void f_q_add(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->addElement(QUE(i), (IOHIDElementCookie)(uintptr_t)ARG(1), ARG(2)) : kIOReturnBadArgument);
}

static void f_q_remove(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->removeElement(QUE(i), (IOHIDElementCookie)(uintptr_t)ARG(1)) : kIOReturnBadArgument);
}

static void f_q_has(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? ((*QUE(i))->hasElement(QUE(i), (IOHIDElementCookie)(uintptr_t)ARG(1)) ? 1 : 0) : 0);
}

static void f_q_start(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->start(QUE(i)) : kIOReturnBadArgument);
}

static void f_q_stop(cpu_t *c) {
    int i = queue_slot_arg(c);
    RET(i ? (*QUE(i))->stop(QUE(i)) : kIOReturnBadArgument);
}

/* getNextEvent(this, IOHIDEventStruct *, AbsoluteTime (r5, r6), timeoutMS (r7)) */
static void f_q_next(cpu_t *c) {
    int i = queue_slot_arg(c);
    IOHIDEventStruct e;
    AbsoluteTime t;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(1)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    memset(&e, 0, sizeof e);
    if (WSZ == 8) {
        t.hi = (u32)((u64)c->gpr[5] >> 32);
        t.lo = (u32)c->gpr[5];
    } else {
        t.hi = c->gpr[5];
        t.lo = c->gpr[6];
    }
    r = (*QUE(i))->getNextEvent(QUE(i), &e, t, c->gpr[O64(7, 6)]);
    if (!r) ev_out(ga_of(ARG(1)), &e);
    RET(r);
}

static void n_callout(void *target, IOReturn result, void *refcon, void *sender) {
    int i = (int)(intptr_t)target;
    ga_t a[4];
    (void)refcon;
    (void)sender;
    if (i <= 0 || i >= NOBJ || g_objects[i].kind != K_QUEUE || !g_objects[i].cb) return;
    a[0] = g_objects[i].target;
    a[1] = (u32)result;
    a[2] = g_objects[i].refcon;
    a[3] = g_objects[i].g;
    hid_queue_guest_call(g_objects[i].cb, 4, a, 0, NULL, 0);
}

static void f_q_setcallout(cpu_t *c) { /* setEventCallout(this, cb, target, refcon) */
    int i = queue_slot_arg(c);
    if (!i) {
        RET(kIOReturnBadArgument);
        return;
    }
    g_objects[i].cb = ga_of(ARG(1));
    g_objects[i].target = ga_of(ARG(2));
    g_objects[i].refcon = ga_of(ARG(3));
    RET((*QUE(i))->setEventCallout(QUE(i), ARG(1) ? n_callout : NULL, (void *)(intptr_t)i, NULL));
}

static void f_q_getcallout(cpu_t *c) { /* getEventCallout(this, cb *, target *, refcon *) */
    int i = queue_slot_arg(c);
    int k;
    if (!i) {
        RET(kIOReturnBadArgument);
        return;
    }
    for (k = 1; k <= 3; k++)
        if (ARG(k) && mem_mapped(ARG(k), WSZ))
            stp(ARG(k), k == 1 ? g_objects[i].cb : k == 2 ? g_objects[i].target : g_objects[i].refcon);
    RET(kIOReturnSuccess);
}

/* ---- IOHIDOutputTransactionInterface ---- */
static int transaction_slot_arg(cpu_t *c) {
    return slot_of(ga_of(ARG(0)), K_TRANS);
}

static void f_t_cres(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? async_source(c, i, ARG(1)) : kIOReturnBadArgument);
}

static void f_t_gres(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? g_objects[i].gsrc : 0);
}

static void f_t_cport(cpu_t *c) {
    int i = transaction_slot_arg(c);
    mach_port_t p = 0;
    IOReturn r = i ? (*TRN(i))->createAsyncPort(TRN(i), &p) : kIOReturnBadArgument;
    if (ARG(1) && mem_mapped(ARG(1), 4)) st32(ARG(1), p);
    RET(r);
}

static void f_t_gport(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->getAsyncPort(TRN(i)) : 0);
}

static void f_t_create(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->create(TRN(i)) : kIOReturnBadArgument);
}

static void f_t_dispose(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->dispose(TRN(i)) : kIOReturnBadArgument);
}

static void f_t_add(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->addElement(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1)) : kIOReturnBadArgument);
}

static void f_t_remove(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->removeElement(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1)) : kIOReturnBadArgument);
}

static void f_t_has(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? ((*TRN(i))->hasElement(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1)) ? 1 : 0) : 0);
}

static void f_t_setdef(cpu_t *c) {
    int i = transaction_slot_arg(c);
    IOHIDEventStruct e;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    event_to_guest(ga_of(ARG(2)), &e);
    RET((*TRN(i))->setElementDefault(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e));
}

static void f_t_getdef(cpu_t *c) {
    int i = transaction_slot_arg(c);
    IOHIDEventStruct e;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    memset(&e, 0, sizeof e);
    r = (*TRN(i))->getElementDefault(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e);
    if (!r) ev_out(ga_of(ARG(2)), &e);
    RET(r);
}

static void f_t_setval(cpu_t *c) {
    int i = transaction_slot_arg(c);
    IOHIDEventStruct e;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    event_to_guest(ga_of(ARG(2)), &e);
    RET((*TRN(i))->setElementValue(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e));
}

static void f_t_getval(cpu_t *c) {
    int i = transaction_slot_arg(c);
    IOHIDEventStruct e;
    IOReturn r;
    if (!i || !event_ptr_ok(ga_of(ARG(2)))) {
        RET(kIOReturnBadArgument);
        return;
    }
    memset(&e, 0, sizeof e);
    r = (*TRN(i))->getElementValue(TRN(i), (IOHIDElementCookie)(uintptr_t)ARG(1), &e);
    if (!r) ev_out(ga_of(ARG(2)), &e);
    RET(r);
}

static void f_t_commit(cpu_t *c) { /* commit(this, timeout, cb, target, refcon) */
    int i = transaction_slot_arg(c);
    IOReturn r;
    if (!i) {
        RET(kIOReturnBadArgument);
        return;
    }
    r = (*TRN(i))->commit(TRN(i), ARG(1), NULL, NULL, NULL);
    if (ARG(2)) {
        ga_t a[4] = {ga_of(ARG(3)), (u32)r, ga_of(ARG(4)), ga_of(ARG(0))};
        hid_queue_guest_call(ARG(2), 4, a, 0, NULL, 0);
    }
    RET(r);
}

static void f_t_clear(cpu_t *c) {
    int i = transaction_slot_arg(c);
    RET(i ? (*TRN(i))->clear(TRN(i)) : kIOReturnBadArgument);
}

/* the function tables, in the order of the headers (after IUNKNOWN_C_GUTS: _reserved, QueryInterface, AddRef, Release)
 */
static ga_t make_vtable(void (**f)(cpu_t *), int n, u32 verword) {
    ga_t t = mem_alloc(0, WSZ * (u32)(n + 5), MEM_ANYWHERE);
    u32 w = 0;
    int k;
    if (!t) return 0;
    stp(t + w, 0);
    w += WSZ;
    stp(t + w, guest_hostfn(hid_query_interface));
    w += WSZ;
    stp(t + w, guest_hostfn(f_addref));
    w += WSZ;
    stp(t + w, guest_hostfn(f_release));
    w += WSZ;
    if (verword) {
        st32(t + w, verword);
        w += WSZ;
    }
    for (k = 0; k < n; k++, w += WSZ) stp(t + w, guest_hostfn(f[k]));
    return t;
}

/* The guest's function table for one kind of object (K_...), made at its first use: each entry is a host function. */
static ga_t vtable_of(int kind) {
    static ga_t vt[7];
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if (!vt[kind]) {
        /* version 1, revision 0 */
        if (kind == K_PLUG) {
            void (*f[])(cpu_t *) = {f_plug_probe, f_plug_start, f_plug_stop};
            vt[kind] = make_vtable(f, 3, 0x00010000u);
        } else if (kind == K_DEV) {
            void (*f[])(cpu_t *) = {f_dev_cres, f_dev_gres, f_dev_cport, f_dev_gport, f_dev_open, f_dev_close,
                f_dev_setremoval, f_dev_getvalue, f_dev_setvalue, f_dev_queryvalue, f_dev_startall, f_dev_stopall,
                f_dev_allocqueue, f_dev_alloctrans, f_dev_setreport, f_dev_getreport, f_dev_copyelements,
                f_dev_setinterrupt};
            vt[kind] = make_vtable(f, 18, 0);
        } else if (kind == K_QUEUE) {
            void (*f[])(cpu_t *) = {f_q_cres, f_q_gres, f_q_cport, f_q_gport, f_q_create, f_q_dispose, f_q_add,
                f_q_remove, f_q_has, f_q_start, f_q_stop, f_q_next, f_q_setcallout, f_q_getcallout};
            vt[kind] = make_vtable(f, 14, 0);
        } else if (kind == K_TRANS) {
            void (*f[])(cpu_t *) = {f_t_cres, f_t_gres, f_t_cport, f_t_gport, f_t_create, f_t_dispose, f_t_add,
                f_t_remove, f_t_has, f_t_setdef, f_t_getdef, f_t_setval, f_t_getval, f_t_commit, f_t_clear};
            vt[kind] = make_vtable(f, 15, 0);
        } else if (kind == K_USBDEV)
            vt[kind] = make_vtable(g_usbdev_fns, (int)(sizeof g_usbdev_fns / sizeof *g_usbdev_fns), 0);
        else if (kind == K_USBIF)
            vt[kind] = make_vtable(g_usbif_fns, (int)(sizeof g_usbif_fns / sizeof *g_usbif_fns), 0);
    }
    pthread_mutex_unlock(&mu);
    return vt[kind];
}

/* IOCreatePlugInInterfaceForService(service, pluginType, interfaceType, IOCFPlugInInterface ***, SInt32 *score) */
static int uuid_is(cpu_t *c, ga_t gu, CFUUIDRef want) {
    static u32 fstr;
    ga_t a[2], gs;
    CFStringRef s, w;
    int r;
    if (!gu) return 0;
    if (!fstr) fstr = guest_sym("CoreFoundation", "_CFUUIDCreateString");
    if (!fstr) return 0;
    a[0] = 0;
    a[1] = gu;
    if (!(gs = guest_call(c, fstr, 2, a))) return 0;
    s = guest_cfstring_native(c, gs);
    guest_cf_release(c, gs);
    if (!s) return 0;
    w = CFUUIDCreateString(NULL, want);
    r = CFStringCompare(s, w, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    CFRelease(s);
    CFRelease(w);
    return r;
}

int scsi_try_createplugin(cpu_t *c);
int scsi_try_destroyplugin(cpu_t *c);

/* IOCreatePlugInInterfaceForService: for a HID or USB device (or a SCSI one, scsi.c) the native plug-in is made and
   the guest gets an object that stands for it. Any other type is left to the guest. */
void hidold_fix_createplugin(cpu_t *c) {
    io_service_t s = c->gpr[3];
    ga_t out = ga_of(c->gpr[6]), score = ga_of(c->gpr[7]);
    u32 g;
    IOCFPlugInInterface **p = NULL;
    SInt32 sc = 0;
    IOReturn r;
    CFUUIDRef ty = kIOHIDDeviceUserClientTypeID;
    if (scsi_try_createplugin(c)) return;
    if (usblib_on() && uuid_is(c, ga_of(c->gpr[4]), kIOUSBDeviceUserClientTypeID))
        ty = kIOUSBDeviceUserClientTypeID;
    else if (usblib_on() && uuid_is(c, ga_of(c->gpr[4]), kIOUSBInterfaceUserClientTypeID))
        ty = kIOUSBInterfaceUserClientTypeID;
    /* other plug-ins: the guest's IOKit */
    else if (!uuid_is(c, ga_of(c->gpr[4]), kIOHIDDeviceUserClientTypeID))
        return;
    if (!uuid_is(c, ga_of(c->gpr[5]), kIOCFPlugInInterfaceID)) {
        hook_skip(kIOReturnUnsupported);
        return;
    }
    r = IOCreatePlugInInterfaceForService(s, ty, kIOCFPlugInInterfaceID, &p, &sc);
    HLOG("[hidold] IOCreatePlugInInterfaceForService(%#x) natively -> %#x\n", s, r);
    if (r || !p) {
        if (out && mem_mapped(out, WSZ)) stp(out, 0);
        hook_skip(r ? (u32)r : kIOReturnError);
        return;
    }
    if (!(g = obj_new(K_PLUG, p))) {
        IODestroyPlugInInterface(p);
        hook_skip(kIOReturnNoMemory);
        return;
    }
    if (out && mem_mapped(out, WSZ)) stp(out, g);
    if (score && mem_mapped(score, 4)) st32(score, (u32)sc);
    hook_skip(kIOReturnSuccess);
}

/* IODestroyPlugInInterface(IOCFPlugInInterface **): ours are released here */
void hidold_fix_destroyplugin(cpu_t *c) {
    if (scsi_try_destroyplugin(c)) return;
    int i = slot_of(ga_of(c->gpr[3]), K_PLUG);
    if (!i) return;
    f_release(c);
    hook_skip(kIOReturnSuccess);
}
