/* hidold_usb.h (included by hidold.c): USB devices and interfaces as programs reach them through IOUSBLib - label
   printers, scanners' and synths' own drivers, programmers, dongles, data loggers. IOCreatePlugInInterfaceForService
   with kIOUSBDeviceUserClientTypeID or kIOUSBInterfaceUserClientTypeID went to 10.6's IOUSBLib, whose user client
   cannot work here. As for HID, the guest gets objects whose functions call this Mac's IOUSBLib: IOUSBDeviceInterface
   100 to 320 and IOUSBInterfaceInterface 100 to 300 (each table is the beginning of the next). Requests and frame lists
   are translated; descriptors and data stay as the bus has them. Completions come to a thread of ours and are called on
   the run loop the guest put the event source on. A device this Mac's own driver holds answers
   kIOReturnExclusiveAccess, as it did. ponytail: the four low latency functions answer kIOReturnUnsupported (their
   buffers are not in guest memory). PPCX_NO_USBLIB=1: left to the guest; PPCX_HIDLOG=1 logs. */
#include <IOKit/usb/IOUSBLib.h>
#include <mach/mach.h>
#include <dispatch/dispatch.h>
#define USBD(i) ((IOUSBDeviceInterface320 **)g_objects[i].n)
#define USBI(i) ((IOUSBInterfaceInterface300 **)g_objects[i].n)
#define UD                             \
    int i = slot_of(ARG(0), K_USBDEV); \
    if (!i) {                          \
        RET(kIOReturnBadArgument);     \
        return;                        \
    }
#define UI                            \
    int i = slot_of(ARG(0), K_USBIF); \
    if (!i) {                         \
        RET(kIOReturnBadArgument);    \
        return;                       \
    }

static int usblib_on(void) {
    return !getenv("PPCX_NO_USBLIB");
}

static void *guest_ptr(ga_t a) {
    return a ? (void *)GPTR(a) : NULL;
}

static int guest_ok(ga_t a, u32 n) {
    return a && mem_mapped(a, n);
}

/* a value got through a pointer: 8, 16, 32 or 64 bits */
#define GETV(NAME, SLOT, CALL, T, ST)    \
    static void NAME(cpu_t *c) {         \
        SLOT T v = 0;                    \
        IOReturn r = CALL;               \
        if (!r && ARG(1)) ST(ARG(1), v); \
        RET(r);                          \
    }
#define PLAIN(NAME, SLOT, CALL)              \
    static void NAME(cpu_t *c) {             \
        SLOT IOReturn r = CALL;              \
        HLOG("[usb] " #NAME " -> %#x\n", r); \
        RET(r);                              \
    }

/* requests: { type, request, value, index, length, data, lenDone[, noDataTimeout, completionTimeout] } */
static void req_in(ga_t g, IOUSBDevRequestTO *q, int to) {
    memset(q, 0, sizeof *q);
    q->bmRequestType = ld8(g);
    q->bRequest = ld8(g + 1);
    q->wValue = ld16(g + 2);
    q->wIndex = ld16(g + 4);
    q->wLength = ld16(g + 6);
    q->pData = guest_ptr(ldp(g + 8));
    if (to) {
        q->noDataTimeout = ld32(g + 12 + WSZ);
        q->completionTimeout = ld32(g + 16 + WSZ);
    }
}

#define REQ_SIZE(to) (12 + WSZ + ((to) ? 8 : 0))

/* a call under way: its guest callback, and what is written into guest memory first */
typedef struct uasync {
    struct uasync *next;
    int i;
    u32 cb;
    ga_t refcon, garg, gout;
    IOUSBDevRequestTO q;
    IOUSBIsocFrame *fr;
    u32 nfr, n;
    IOReturn r;
} uasync_t;

static uasync_t *g_udone, **g_udone_tail = &g_udone;
static pthread_mutex_t g_udone_mu = PTHREAD_MUTEX_INITIALIZER;
static mach_port_t g_uport[NOBJ];
/* this Mac's sources are served by a thread of ours: the main thread is the guest's */
static CFRunLoopRef g_url;

static void usb_wake(int i) {
    mach_msg_header_t h = {MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0), sizeof h, g_uport[i], 0, 0, 0x55534231};
    /* (full: one is waiting already) */
    if (g_uport[i] && mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, 0, 0, 0))
        HLOG("[usb] wake not sent\n");
}

static void usb_done(void *ref, IOReturn r, void *arg) { /* on our thread */
    uasync_t *a = ref;
    HLOG("[usb] completion %#x, %lu\n", r, (unsigned long)(uintptr_t)arg);
    a->r = r;
    a->n = (u32)(uintptr_t)arg;
    a->next = NULL;
    pthread_mutex_lock(&g_udone_mu);
    *g_udone_tail = a;
    g_udone_tail = &a->next;
    pthread_mutex_unlock(&g_udone_mu);
    usb_wake(a->i);
}

static uasync_t *usb_pop(int i) {
    uasync_t **q, *a = NULL;
    pthread_mutex_lock(&g_udone_mu);
    for (q = &g_udone; *q; q = &(*q)->next)
        if ((*q)->i == i) {
            a = *q;
            if (!(*q = a->next)) g_udone_tail = q;
            break;
        }
    pthread_mutex_unlock(&g_udone_mu);
    return a;
}

/* (CFMachPortRef, msg, size, info): on the run loop the guest put the source on */
static void usb_callout(cpu_t *c) {
    int i = (int)ARG(3);
    uasync_t *a;
    u32 k;
    if (i <= 0 || i >= NOBJ) return;
    while ((a = usb_pop(i))) {
        ga_t v[3] = {a->refcon, (u32)a->r, a->n};
        if (a->fr) {
            v[2] = a->garg;
            for (k = 0; k < a->nfr; k++) {
                st32(a->garg + 8 * k, (u32)a->fr[k].frStatus);
                st16(a->garg + 8 * k + 4, a->fr[k].frReqCount);
                st16(a->garg + 8 * k + 6, a->fr[k].frActCount);
            }
        } else if (a->gout)
            st32(a->gout, a->n);
        guest_call(c, a->cb, 3, v);
        free(a->fr);
        free(a);
    }
}

static void *usb_thread(void *sem) {
    CFRunLoopSourceContext x = {0};
    CFRunLoopSourceRef keep = CFRunLoopSourceCreate(NULL, 0, &x);
    pthread_setname_np("ppcx USB");
    g_url = CFRunLoopGetCurrent();
    CFRunLoopAddSource(g_url, keep, kCFRunLoopDefaultMode);
    dispatch_semaphore_signal(sem);
    for (;;) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1e9, false);
    return NULL;
}

static void usb_thread_start(void *x) {
    pthread_t t;
    dispatch_semaphore_t s = dispatch_semaphore_create(0);
    (void)x;
    if (!pthread_create(&t, NULL, usb_thread, s)) {
        pthread_detach(t);
        dispatch_semaphore_wait(s, DISPATCH_TIME_FOREVER);
    }
}

/* the source handed to the guest: a CFMachPort's, on a port of ours */
static ga_t usb_guest_source(cpu_t *c, int i) {
    static u32 fmp, fsrc, out;
    ga_t a[5];
    u32 m, x;
    ga_t mp;
    mach_port_limits_t lim = {1};
    if (!fmp) fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
    if (!fsrc) fsrc = guest_sym("CoreFoundation", "_CFMachPortCreateRunLoopSource");
    if (!out) out = guest_hostfn(usb_callout);
    if (!fmp || !fsrc || !out || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &g_uport[i])) return 0;
    mach_port_insert_right(mach_task_self(), g_uport[i], g_uport[i], MACH_MSG_TYPE_MAKE_SEND);
    mach_port_set_attributes(
        mach_task_self(), g_uport[i], MACH_PORT_LIMITS_INFO, (mach_port_info_t)&lim, MACH_PORT_LIMITS_INFO_COUNT);
    m = guest_scratch_mark();
    x = guest_scratch(5 * WSZ);
    stp(x + WSZ, (u32)i);
    a[0] = 0;
    a[1] = g_uport[i];
    a[2] = out;
    a[3] = x;
    a[4] = 0;
    mp = guest_call(c, fmp, 5, a);
    guest_scratch_release(m);
    if (!mp) return 0;
    a[0] = 0;
    a[1] = mp;
    a[2] = 0;
    return guest_call(c, fsrc, 3, a);
}

/* released: its source goes, and what was still to be told */
static void usb_forget(int i) {
    uasync_t *a;
    if (g_objects[i].nsrc && g_url) {
        CFRunLoopRemoveSource(g_url, g_objects[i].nsrc, kCFRunLoopDefaultMode);
        g_objects[i].nsrc = NULL;
    }
    while ((a = usb_pop(i))) {
        free(a->fr);
        free(a);
    }
    g_uport[i] = 0; /* (the port stays the guest's CFMachPort's) */
}

static uasync_t *uasync(int i, u32 cb, ga_t refcon) {
    uasync_t *a = cb ? calloc(1, sizeof *a) : NULL;
    if (a) {
        a->i = i;
        a->cb = cb;
        a->refcon = refcon;
    }
    return a;
}

/* ---- both: event sources ---- */
static int usb_slot(cpu_t *c) {
    int i = slot_of(ga_of(ARG(0)), K_USBDEV);
    return i ? i : slot_of(ga_of(ARG(0)), K_USBIF);
}

static void u_cres(cpu_t *c) {
    int i = usb_slot(c);
    RET(i ? async_source(c, i, ARG(1)) : kIOReturnBadArgument);
}

static void u_gres(cpu_t *c) {
    int i = usb_slot(c);
    RET(i ? g_objects[i].gsrc : 0);
}

static void u_cport(cpu_t *c) {
    int i = usb_slot(c);
    mach_port_t p = 0;
    IOReturn r = !i                              ? kIOReturnBadArgument
                 : g_objects[i].kind == K_USBDEV ? (*USBD(i))->CreateDeviceAsyncPort(USBD(i), &p)
                                                 : (*USBI(i))->CreateInterfaceAsyncPort(USBI(i), &p);
    if (guest_ok(ga_of(ARG(1)), 4)) st32(ARG(1), p);
    RET(r);
}

static void u_gport(cpu_t *c) {
    int i = usb_slot(c);
    RET(!i                              ? 0
        : g_objects[i].kind == K_USBDEV ? (*USBD(i))->GetDeviceAsyncPort(USBD(i))
                                        : (*USBI(i))->GetInterfaceAsyncPort(USBI(i)));
}

static void u_unsup(cpu_t *c) {
    RET(kIOReturnUnsupported);
}

/* ---- IOUSBDeviceInterface ---- */
PLAIN(ud_open, UD, (*USBD(i))->USBDeviceOpen(USBD(i)))
PLAIN(ud_close, UD, (*USBD(i))->USBDeviceClose(USBD(i)))
GETV(ud_class, UD, (*USBD(i))->GetDeviceClass(USBD(i), &v), UInt8, st8)
GETV(ud_sub, UD, (*USBD(i))->GetDeviceSubClass(USBD(i), &v), UInt8, st8)
GETV(ud_proto, UD, (*USBD(i))->GetDeviceProtocol(USBD(i), &v), UInt8, st8)
GETV(ud_vendor, UD, (*USBD(i))->GetDeviceVendor(USBD(i), &v), UInt16, st16)
GETV(ud_product, UD, (*USBD(i))->GetDeviceProduct(USBD(i), &v), UInt16, st16)
GETV(ud_release, UD, (*USBD(i))->GetDeviceReleaseNumber(USBD(i), &v), UInt16, st16)
GETV(ud_addr, UD, (*USBD(i))->GetDeviceAddress(USBD(i), &v), USBDeviceAddress, st16)
GETV(ud_power, UD, (*USBD(i))->GetDeviceBusPowerAvailable(USBD(i), &v), UInt32, st32)
GETV(ud_nconf, UD, (*USBD(i))->GetNumberOfConfigurations(USBD(i), &v), UInt8, st8)
GETV(ud_loc, UD, (*USBD(i))->GetLocationID(USBD(i), &v), UInt32, st32)
GETV(ud_getconf, UD, (*USBD(i))->GetConfiguration(USBD(i), &v), UInt8, st8)
GETV(ud_msi, UD, (*USBD(i))->USBGetManufacturerStringIndex(USBD(i), &v), UInt8, st8)
GETV(ud_psi, UD, (*USBD(i))->USBGetProductStringIndex(USBD(i), &v), UInt8, st8)
GETV(ud_ssi, UD, (*USBD(i))->USBGetSerialNumberStringIndex(USBD(i), &v), UInt8, st8)
GETV(ud_info, UD, (*USBD(i))->GetUSBDeviceInformation(USBD(i), &v), UInt32, st32)
GETV(ud_speed, UD, (*USBD(i))->GetDeviceSpeed(USBD(i), &v), UInt8, st8)
PLAIN(ud_setconf, UD, (*USBD(i))->SetConfiguration(USBD(i), (UInt8)ARG(1)))
PLAIN(ud_reset, UD, (*USBD(i))->ResetDevice(USBD(i)))
PLAIN(ud_seize, UD, (*USBD(i))->USBDeviceOpenSeize(USBD(i)))
PLAIN(ud_suspend, UD, (*USBD(i))->USBDeviceSuspend(USBD(i), (ARG(1) & 0xff) != 0))
PLAIN(ud_abort0, UD, (*USBD(i))->USBDeviceAbortPipeZero(USBD(i)))
PLAIN(ud_reenum, UD, (*USBD(i))->USBDeviceReEnumerate(USBD(i), (UInt32)ARG(1)))

static void ud_confdesc(cpu_t *c) { /* (this, index, IOUSBConfigurationDescriptorPtr *): a copy, kept */
    UD IOUSBConfigurationDescriptorPtr d = NULL;
    IOReturn r = (*USBD(i))->GetConfigurationDescriptorPtr(USBD(i), (UInt8)ARG(1), &d);
    ga_t g = 0;
    u32 n;
    if (!r && d) {
        n = OSReadLittleInt16(d, 2);
        if ((g = mem_alloc(0, n < 16 ? 16 : n, MEM_ANYWHERE)))
            memcpy(GPTR(g), d, n);
        else
            r = kIOReturnNoMemory;
    }
    if (guest_ok(ga_of(ARG(2)), WSZ)) stp(ARG(2), g);
    RET(r);
}

#define FRAME(NAME, SLOT, CALL)                    \
    static void NAME(cpu_t *c) {                   \
        SLOT UInt64 f = 0;                         \
        AbsoluteTime t;                            \
        u64 tv;                                    \
        IOReturn r;                                \
        memset(&t, 0, sizeof t);                   \
        r = CALL;                                  \
        memcpy(&tv, &t, 8);                        \
        if (guest_ok(ARG(1), 8)) st64(ARG(1), f);  \
        if (guest_ok(ARG(2), 8)) st64(ARG(2), tv); \
        RET(r);                                    \
    }
FRAME(ud_frame, UD, (*USBD(i))->GetBusFrameNumber(USBD(i), &f, &t))
FRAME(ud_uframe, UD, (*USBD(i))->GetBusMicroFrameNumber(USBD(i), &f, &t))
FRAME(ud_framet, UD, (*USBD(i))->GetBusFrameNumberWithTime(USBD(i), &f, &t))
FRAME(ui_frame, UI, (*USBI(i))->GetBusFrameNumber(USBI(i), &f, &t))
FRAME(ui_uframe, UI, (*USBI(i))->GetBusMicroFrameNumber(USBI(i), &f, &t))
FRAME(ui_framet, UI, (*USBI(i))->GetBusFrameNumberWithTime(USBI(i), &f, &t))

static void versions_out(cpu_t *c, IOReturn r, NumVersion a, NumVersion b) {
    u32 v;
    memcpy(&v, &a, 4);
    if (guest_ok(ga_of(ARG(1)), 4)) st32(ARG(1), v);
    memcpy(&v, &b, 4);
    if (guest_ok(ga_of(ARG(2)), 4)) st32(ARG(2), v);
    RET(r);
}

static void ud_ver(cpu_t *c) {
    UD NumVersion a, b;
    IOReturn r;
    memset(&a, 0, 4);
    memset(&b, 0, 4);
    r = (*USBD(i))->GetIOUSBLibVersion(USBD(i), &a, &b);
    versions_out(c, r, a, b);
}

static void ui_ver(cpu_t *c) {
    UI NumVersion a, b;
    IOReturn r;
    memset(&a, 0, 4);
    memset(&b, 0, 4);
    r = (*USBI(i))->GetIOUSBLibVersion(USBI(i), &a, &b);
    versions_out(c, r, a, b);
}

static void dev_request(cpu_t *c, int to) {
    UD IOUSBDevRequestTO q;
    ga_t g = ga_of(ARG(1));
    IOReturn r;
    if (!guest_ok(g, REQ_SIZE(to))) {
        RET(kIOReturnBadArgument);
        return;
    }
    req_in(g, &q, to);
    r = to ? (*USBD(i))->DeviceRequestTO(USBD(i), &q) : (*USBD(i))->DeviceRequest(USBD(i), (IOUSBDevRequest *)&q);
    st32(g + 8 + WSZ, q.wLenDone);
    HLOG("[usb] request %02x %02x %04x %04x %u -> %#x, %u bytes\n", q.bmRequestType, q.bRequest, q.wValue, q.wIndex,
        q.wLength, r, q.wLenDone);
    RET(r);
}

static void ud_req(cpu_t *c) {
    dev_request(c, 0);
}

static void ud_reqto(cpu_t *c) {
    dev_request(c, 1);
}

static void dev_request_async(cpu_t *c, int to) {
    UD ga_t g = ga_of(ARG(1));
    IOReturn r;
    uasync_t *a;
    if (!guest_ok(g, REQ_SIZE(to)) || !(a = uasync(i, ARG(2), ga_of(ARG(3))))) {
        RET(kIOReturnBadArgument);
        return;
    }
    req_in(g, &a->q, to);
    a->gout = g + 8 + WSZ;
    r = to ? (*USBD(i))->DeviceRequestAsyncTO(USBD(i), &a->q, usb_done, a)
           : (*USBD(i))->DeviceRequestAsync(USBD(i), (IOUSBDevRequest *)&a->q, usb_done, a);
    if (r) free(a);
    RET(r);
}

static void ud_reqa(cpu_t *c) {
    dev_request_async(c, 0);
}

static void ud_reqato(cpu_t *c) {
    dev_request_async(c, 1);
}

static void find_in(ga_t g, IOUSBFindInterfaceRequest *q) {
    q->bInterfaceClass = ld16(g);
    q->bInterfaceSubClass = ld16(g + 2);
    q->bInterfaceProtocol = ld16(g + 4);
    q->bAlternateSetting = ld16(g + 6);
}

static void ud_iter(cpu_t *c) {
    UD IOUSBFindInterfaceRequest q;
    io_iterator_t it = 0;
    IOReturn r;
    if (!guest_ok(ga_of(ARG(1)), 8) || !guest_ok(ga_of(ARG(2)), 4)) {
        RET(kIOReturnBadArgument);
        return;
    }
    find_in(ga_of(ARG(1)), &q);
    r = (*USBD(i))->CreateInterfaceIterator(USBD(i), &q, &it);
    st32(ARG(2), it);
    RET(r);
}

static void ud_morepower(cpu_t *c) {
    UD UInt32 v = 0;
    IOReturn r = (*USBD(i))->RequestExtraPower(USBD(i), (UInt32)ARG(1), (UInt32)ARG(2), &v);
    if (guest_ok(ga_of(ARG(3)), 4)) st32(ARG(3), v);
    RET(r);
}
PLAIN(ud_lesspower, UD, (*USBD(i))->ReturnExtraPower(USBD(i), (UInt32)ARG(1), (UInt32)ARG(2)))

static void ud_extrapower(cpu_t *c) {
    UD UInt32 v = 0;
    IOReturn r = (*USBD(i))->GetExtraPowerAllocated(USBD(i), (UInt32)ARG(1), &v);
    if (guest_ok(ga_of(ARG(2)), 4)) st32(ARG(2), v);
    RET(r);
}

/* ---- IOUSBInterfaceInterface ---- */
PLAIN(ui_open, UI, (*USBI(i))->USBInterfaceOpen(USBI(i)))
PLAIN(ui_close, UI, (*USBI(i))->USBInterfaceClose(USBI(i)))
PLAIN(ui_seize, UI, (*USBI(i))->USBInterfaceOpenSeize(USBI(i)))
GETV(ui_class, UI, (*USBI(i))->GetInterfaceClass(USBI(i), &v), UInt8, st8)
GETV(ui_sub, UI, (*USBI(i))->GetInterfaceSubClass(USBI(i), &v), UInt8, st8)
GETV(ui_proto, UI, (*USBI(i))->GetInterfaceProtocol(USBI(i), &v), UInt8, st8)
GETV(ui_vendor, UI, (*USBI(i))->GetDeviceVendor(USBI(i), &v), UInt16, st16)
GETV(ui_product, UI, (*USBI(i))->GetDeviceProduct(USBI(i), &v), UInt16, st16)
GETV(ui_release, UI, (*USBI(i))->GetDeviceReleaseNumber(USBI(i), &v), UInt16, st16)
GETV(ui_conf, UI, (*USBI(i))->GetConfigurationValue(USBI(i), &v), UInt8, st8)
GETV(ui_num, UI, (*USBI(i))->GetInterfaceNumber(USBI(i), &v), UInt8, st8)
GETV(ui_alt, UI, (*USBI(i))->GetAlternateSetting(USBI(i), &v), UInt8, st8)
GETV(ui_neps, UI, (*USBI(i))->GetNumEndpoints(USBI(i), &v), UInt8, st8)
GETV(ui_loc, UI, (*USBI(i))->GetLocationID(USBI(i), &v), UInt32, st32)
GETV(ui_dev, UI, (*USBI(i))->GetDevice(USBI(i), &v), io_service_t, st32)
GETV(ui_si, UI, (*USBI(i))->USBInterfaceGetStringIndex(USBI(i), &v), UInt8, st8)
GETV(ui_bw, UI, (*USBI(i))->GetBandwidthAvailable(USBI(i), &v), UInt32, st32)
GETV(ui_flt, UI, (*USBI(i))->GetFrameListTime(USBI(i), &v), UInt32, st32)
PLAIN(ui_setalt, UI, (*USBI(i))->SetAlternateInterface(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_pstat, UI, (*USBI(i))->GetPipeStatus(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_pabort, UI, (*USBI(i))->AbortPipe(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_preset, UI, (*USBI(i))->ResetPipe(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_pclear, UI, (*USBI(i))->ClearPipeStall(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_pclear2, UI, (*USBI(i))->ClearPipeStallBothEnds(USBI(i), (UInt8)ARG(1)))
PLAIN(ui_policy, UI, (*USBI(i))->SetPipePolicy(USBI(i), (UInt8)ARG(1), (UInt16)ARG(2), (UInt8)ARG(3)))

static void if_request(cpu_t *c, int to) { /* (this, pipe, request) */
    UI IOUSBDevRequestTO q;
    ga_t g = ga_of(ARG(2));
    IOReturn r;
    if (!guest_ok(g, REQ_SIZE(to))) {
        RET(kIOReturnBadArgument);
        return;
    }
    req_in(g, &q, to);
    r = to ? (*USBI(i))->ControlRequestTO(USBI(i), (UInt8)ARG(1), &q)
           : (*USBI(i))->ControlRequest(USBI(i), (UInt8)ARG(1), (IOUSBDevRequest *)&q);
    st32(g + 8 + WSZ, q.wLenDone);
    HLOG("[usb] pipe %u request %02x %02x -> %#x, %u bytes\n", (unsigned)ARG(1), q.bmRequestType, q.bRequest, r,
        q.wLenDone);
    RET(r);
}

static void ui_req(cpu_t *c) {
    if_request(c, 0);
}

static void ui_reqto(cpu_t *c) {
    if_request(c, 1);
}

static void if_request_async(cpu_t *c, int to) {
    UI ga_t g = ga_of(ARG(2));
    IOReturn r;
    uasync_t *a;
    if (!guest_ok(g, REQ_SIZE(to)) || !(a = uasync(i, ARG(3), ga_of(ARG(4))))) {
        RET(kIOReturnBadArgument);
        return;
    }
    req_in(g, &a->q, to);
    a->gout = g + 8 + WSZ;
    r = to ? (*USBI(i))->ControlRequestAsyncTO(USBI(i), (UInt8)ARG(1), &a->q, usb_done, a)
           : (*USBI(i))->ControlRequestAsync(USBI(i), (UInt8)ARG(1), (IOUSBDevRequest *)&a->q, usb_done, a);
    if (r) free(a);
    RET(r);
}

static void ui_reqa(cpu_t *c) {
    if_request_async(c, 0);
}

static void ui_reqato(cpu_t *c) {
    if_request_async(c, 1);
}

static void ui_pprop(cpu_t *c) { /* (this, pipe, dir *, number *, type *, max *, interval *) */
    UI UInt8 d = 0, n = 0, t = 0, v = 0;
    UInt16 m = 0;
    IOReturn r = (*USBI(i))->GetPipeProperties(USBI(i), (UInt8)ARG(1), &d, &n, &t, &m, &v);
    if (!r) {
        if (ARG(2)) st8(ARG(2), d);
        if (ARG(3)) st8(ARG(3), n);
        if (ARG(4)) st8(ARG(4), t);
        if (ARG(5)) st16(ARG(5), m);
        if (ARG(6)) st8(ARG(6), v);
    }
    RET(r);
}

static void ui_eprop(cpu_t *c) { /* (this, alt, endpoint, dir, type *, max *, interval *) */
    UI UInt8 t = 0, v = 0;
    UInt16 m = 0;
    IOReturn r = (*USBI(i))->GetEndpointProperties(USBI(i), (UInt8)ARG(1), (UInt8)ARG(2), (UInt8)ARG(3), &t, &m, &v);
    if (!r) {
        if (ARG(4)) st8(ARG(4), t);
        if (ARG(5)) st16(ARG(5), m);
        if (ARG(6)) st8(ARG(6), v);
    }
    RET(r);
}

static void if_read(cpu_t *c, int to) { /* (this, pipe, buffer, UInt32 *size[, noData, completion]) */
    UI UInt32 n;
    IOReturn r;
    if (!guest_ok(ga_of(ARG(3)), 4)) {
        RET(kIOReturnBadArgument);
        return;
    }
    n = ld32(ARG(3));
    r = to ? (*USBI(i))->ReadPipeTO(
                 USBI(i), (UInt8)ARG(1), guest_ptr(ga_of(ARG(2))), &n, (UInt32)ARG(4), (UInt32)ARG(5))
           : (*USBI(i))->ReadPipe(USBI(i), (UInt8)ARG(1), guest_ptr(ga_of(ARG(2))), &n);
    st32(ARG(3), n);
    HLOG("[usb] read pipe %u -> %#x, %u bytes\n", (unsigned)ARG(1), r, n);
    RET(r);
}

static void ui_read(cpu_t *c) {
    if_read(c, 0);
}

static void ui_readto(cpu_t *c) {
    if_read(c, 1);
}
PLAIN(ui_write, UI, (*USBI(i))->WritePipe(USBI(i), (UInt8)ARG(1), guest_ptr(ARG(2)), (UInt32)ARG(3)))
PLAIN(ui_writeto, UI,
    (*USBI(i))->WritePipeTO(USBI(i), (UInt8)ARG(1), guest_ptr(ARG(2)), (UInt32)ARG(3), (UInt32)ARG(4), (UInt32)ARG(5)))

/* (this, pipe, buffer, size[, noData, completion], callback, refcon) */
static void if_rwa(cpu_t *c, int wr, int to) {
    UI int k = to ? 6 : 4;
    uasync_t *a = uasync(i, ARG(k), ga_of(ARG(k + 1)));
    IOReturn r;
    UInt8 p = (UInt8)ARG(1);
    void *b = guest_ptr(ga_of(ARG(2)));
    UInt32 n = (UInt32)ARG(3);
    if (!a) {
        RET(kIOReturnBadArgument);
        return;
    }
    if (to)
        r = wr ? (*USBI(i))->WritePipeAsyncTO(USBI(i), p, b, n, (UInt32)ARG(4), (UInt32)ARG(5), usb_done, a)
               : (*USBI(i))->ReadPipeAsyncTO(USBI(i), p, b, n, (UInt32)ARG(4), (UInt32)ARG(5), usb_done, a);
    else
        r = wr ? (*USBI(i))->WritePipeAsync(USBI(i), p, b, n, usb_done, a)
               : (*USBI(i))->ReadPipeAsync(USBI(i), p, b, n, usb_done, a);
    if (r) free(a);
    RET(r);
}

static void ui_reada(cpu_t *c) {
    if_rwa(c, 0, 0);
}

static void ui_writea(cpu_t *c) {
    if_rwa(c, 1, 0);
}

static void ui_readato(cpu_t *c) {
    if_rwa(c, 0, 1);
}

static void ui_writeato(cpu_t *c) {
    if_rwa(c, 1, 1);
}

/* (this, pipe, buffer, UInt64 frame, count, IOUSBIsocFrame *, callback, refcon) */
static void if_isoc(cpu_t *c, int wr) {
    UI int w = WSZ == 8 ? 0 : 1;
    u64 f = WSZ == 8 ? (u64)c->gpr[6] : (u64)(u32)c->gpr[6] << 32 | (u32)c->gpr[7];
    u32 n = ARG(4 + w);
    ga_t g = ga_of(ARG(5 + w));
    u32 k;
    uasync_t *a;
    IOReturn r;
    if (!n || n > 65536 || !guest_ok(g, 8 * n) || !(a = uasync(i, ARG(6 + w), ga_of(ARG(7 + w))))) {
        RET(kIOReturnBadArgument);
        return;
    }
    if (!(a->fr = calloc(n, sizeof *a->fr))) {
        free(a);
        RET(kIOReturnNoMemory);
        return;
    }
    a->nfr = n;
    a->garg = g;
    for (k = 0; k < n; k++) a->fr[k].frReqCount = ld16(g + 8 * k + 4);
    r = wr ? (*USBI(i))->WriteIsochPipeAsync(USBI(i), (UInt8)ARG(1), guest_ptr(ga_of(ARG(2))), f, n, a->fr, usb_done, a)
           : (*USBI(i))->ReadIsochPipeAsync(USBI(i), (UInt8)ARG(1), guest_ptr(ga_of(ARG(2))), f, n, a->fr, usb_done, a);
    if (r) {
        free(a->fr);
        free(a);
    }
    RET(r);
}

static void ui_isocr(cpu_t *c) {
    if_isoc(c, 0);
}

static void ui_isocw(cpu_t *c) {
    if_isoc(c, 1);
}

/* descriptors found in the configuration: copies in guest memory, each remembered with its own */
static struct {
    const void *n;
    u32 g;
} g_usbdesc[512];

static int g_nusbdesc;

static u32 desc_out(const IOUSBDescriptorHeader *d) {
    int k;
    u32 g;
    if (!d) return 0;
    for (k = 0; k < g_nusbdesc; k++)
        if (g_usbdesc[k].n == d) {
            memcpy(GPTR(g_usbdesc[k].g), d, d->bLength);
            return g_usbdesc[k].g;
        }
    if (g_nusbdesc >= 512 || !(g = (u32)mem_alloc(0, 256, MEM_LOW))) return 0;
    memcpy(GPTR(g), d, d->bLength);
    g_usbdesc[g_nusbdesc].n = d;
    g_usbdesc[g_nusbdesc++].g = g;
    return g;
}

static const void *desc_in(u32 g) {
    int k;
    if (g)
        for (k = 0; k < g_nusbdesc; k++)
            if (g_usbdesc[k].g == g) return g_usbdesc[k].n;
    return NULL;
}

static void ui_nextdesc(cpu_t *c) {
    int i = slot_of(ga_of(ARG(0)), K_USBIF);
    if (!i) {
        RET(0);
        return;
    }
    RET(desc_out((*USBI(i))->FindNextAssociatedDescriptor(USBI(i), desc_in(ARG(1)), (UInt8)ARG(2))));
}

static void ui_nextalt(cpu_t *c) {
    int i = slot_of(ga_of(ARG(0)), K_USBIF);
    IOUSBFindInterfaceRequest q;
    if (!i || !guest_ok(ga_of(ARG(2)), 8)) {
        RET(0);
        return;
    }
    find_in(ga_of(ARG(2)), &q);
    RET(desc_out((*USBI(i))->FindNextAltInterface(USBI(i), desc_in(ARG(1)), &q)));
}

/* the tables, in the header's order */
static void (*g_usbdev_fns[])(cpu_t *) = {u_cres, u_gres, u_cport, u_gport, ud_open, ud_close, ud_class, ud_sub,
    ud_proto, ud_vendor, ud_product, ud_release, ud_addr, ud_power, ud_speed, ud_nconf, ud_loc, ud_confdesc, ud_getconf,
    ud_setconf, ud_frame, ud_reset, ud_req, ud_reqa, ud_iter,
    /* 197, 245 */
    ud_seize, ud_reqto, ud_reqato, ud_suspend, ud_abort0, ud_msi, ud_psi, ud_ssi, /* 182 */ ud_reenum,
    /* 187 */ ud_uframe, ud_ver, ud_framet, /* 300 */ ud_info, ud_morepower, ud_lesspower, ud_extrapower /* 320 */};
static void (*g_usbif_fns[])(cpu_t *) = {u_cres, u_gres, u_cport, u_gport, ui_open, ui_close, ui_class, ui_sub,
    ui_proto, ui_vendor, ui_product, ui_release, ui_conf, ui_num, ui_alt, ui_neps, ui_loc, ui_dev, ui_setalt, ui_frame,
    ui_req, ui_reqa, ui_pprop, ui_pstat, ui_pabort, ui_preset, ui_pclear, ui_read, ui_write, ui_reada, ui_writea,
    /* 183 */
    ui_isocr, ui_isocw, /* 100 */ ui_reqto, ui_reqato, ui_readto, ui_writeto, ui_readato, ui_writeato, ui_si,
    /* 182 */ ui_seize,
    /* 197 */
    ui_pclear2, ui_policy, ui_bw, ui_eprop, /* 190 */ u_unsup, u_unsup, u_unsup, u_unsup,
    /* 192: low latency */ ui_uframe, ui_flt, ui_ver, ui_nextdesc, ui_nextalt, /* 220, 245 */ ui_framet /* 300 */};

/* QueryInterface on the plug-in: 0 when it is not one of these */
static HRESULT usb_query(IUnknownVTbl **n, CFUUIDRef u, u32 *g) {
    CFUUIDRef dv[] = {kIOUSBDeviceInterfaceID100, kIOUSBDeviceInterfaceID182, kIOUSBDeviceInterfaceID187,
        kIOUSBDeviceInterfaceID197, kIOUSBDeviceInterfaceID245, kIOUSBDeviceInterfaceID300, kIOUSBDeviceInterfaceID320},
              iv[] = {kIOUSBInterfaceInterfaceID100, kIOUSBInterfaceInterfaceID182, kIOUSBInterfaceInterfaceID183,
                  kIOUSBInterfaceInterfaceID190, kIOUSBInterfaceInterfaceID192, kIOUSBInterfaceInterfaceID197,
                  kIOUSBInterfaceInterfaceID220, kIOUSBInterfaceInterfaceID245, kIOUSBInterfaceInterfaceID300};
    unsigned k;
    int kind = 0;
    void *r = NULL;
    HRESULT h;
    for (k = 0; k < sizeof dv / sizeof *dv; k++)
        if (CFEqual(u, dv[k])) kind = K_USBDEV;
    for (k = 0; k < sizeof iv / sizeof *iv; k++)
        if (CFEqual(u, iv[k])) kind = K_USBIF;
    if (!kind || !usblib_on()) return E_NOINTERFACE;
    /* always the newest natively: the older tables are its beginning */
    h = (*n)->QueryInterface(
        n, CFUUIDGetUUIDBytes(kind == K_USBDEV ? kIOUSBDeviceInterfaceID320 : kIOUSBInterfaceInterfaceID300), &r);
    if (h == S_OK && r && !(*g = obj_new(kind, r))) {
        ((IUnknownVTbl **)r)[0]->Release(r);
        h = E_OUTOFMEMORY;
    }
    return h;
}
