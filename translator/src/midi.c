/* midi.c - CoreMIDI for the guest, served by the host's CoreMIDI.

   10.6's PowerPC CoreMIDI talks to the MIDI server in Mach messages of 10.6's protocol, which
   today's server refuses (MIDIClientCreate -> -308): a PowerPC sequencer, notation program or
   synth editor saw no MIDI at all. The calls that reach the server are answered here with the
   native CoreMIDI (hooks on the guest's CoreMIDI exports, which skip the guest code): clients,
   ports, the app's own sources and destinations, the device / entity / endpoint tree,
   properties (strings and numbers; dictionaries and data through XML property lists), MIDISend,
   MIDIReceived, MIDISendSysex. Object references are the native ones (32-bit on both sides).
   A MIDIPacketList's packets follow each other directly in PowerPC code; on Apple silicon each begins at a multiple
   of 4.

   Incoming MIDI (read procedures of input ports and of the app's own destinations) and SysEx
   completions are queued by native CoreMIDI's threads and delivered on a guest thread of ours:
       +0   bcl 20,31,.+4     LR = +4
       +4   (H_MIDIWAIT)      wait: r3..r5 = the procedure's arguments, r12 = it, LR = +12
       +8   blr
       +12  mtctr r12 ; +16 bctrl
       +20  b +4
   Client notifications (MIDIClientCreate's notifyProc: setup changed, objects added / removed, a property
   changed, thru connections, serial port owner, I/O errors - the messages 10.6 knew) come from a native
   client made on a native thread of ppcx's own that runs its run loop (CoreMIDI notifies on the run loop
   of the thread that made the client, block or not, and a guest thread's native run loop never runs), as 10.6's
   big-endian MIDINotification, on the same delivery thread; newer messages are not passed on. MIDIPacketListInit / Add
   stay the guest's own. PPCX_NO_MIDI=1 leaves CoreMIDI to the guest; PPCX_MIDILOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dlfcn.h>
#include <CoreMIDI/CoreMIDI.h>

#define H_MIDIWAIT 0x2ff9u

static int midilog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_MIDILOG") ? 1 : 0;
    return v;
}

int midi_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_MIDI") ? 0 : 1;
    return v;
}

/* ---- guest CF ---- */
static u32 cf_sym(const char *n) {
    return guest_sym("CoreFoundation", n);
}

static ga_t guest_cf_string(cpu_t *c, CFStringRef s) {
    return s ? guest_cf_from_native(c, s) : 0;
}

/* a native property list (dictionary, data, ...) as a new guest one, through XML */
static ga_t gplist(cpu_t *c, CFPropertyListRef p) {
    static u32 fdata, fxml, frel;
    CFDataRef x;
    ga_t gd, g = 0;
    u32 m, b;
    ga_t a[4];
    if (!fdata) {
        fdata = cf_sym("_CFDataCreate");
        fxml = cf_sym("_CFPropertyListCreateFromXMLData");
        frel = cf_sym("_CFRelease");
    }
    if (!p || !fdata || !fxml || !(x = CFPropertyListCreateData(0, p, kCFPropertyListXMLFormat_v1_0, 0, 0))) return 0;
    m = guest_scratch_mark();
    if ((b = guest_scratch((u32)CFDataGetLength(x)))) {
        mem_copyout(b, CFDataGetBytePtr(x), (size_t)CFDataGetLength(x));
        a[0] = 0;
        a[1] = b;
        a[2] = gint((u32)CFDataGetLength(x));
        if ((gd = guest_call(c, fdata, 3, a))) {
            a[0] = 0;
            a[1] = gd;
            a[2] = 0;
            a[3] = 0;
            g = guest_call(c, fxml, 4, a);
            a[0] = gd;
            guest_call(c, frel, 1, a);
        }
    }
    guest_scratch_release(m);
    CFRelease(x);
    return g;
}

static void put_ptr(ga_t a, ga_t v) {
    if (a && mem_mapped(a, WSZ)) stp(a, v);
}

static ga_t get_ptr(ga_t a) {
    return a && mem_mapped(a, WSZ) ? ldp(a) : 0;
}

static void put_word(ga_t a, u32 v) {
    if (a && mem_mapped(a, 4)) st32(a, v);
}

static u32 get_word(ga_t a) {
    return a && mem_mapped(a, 4) ? ld32(a) : 0;
}

/* ---- packet lists ---- */
/* a guest MIDIPacketList as a native one; 0 when malformed */
static MIDIPacketList *native_packet_list(ga_t g) {
    u32 n, i, off = 4, to, total = 4, len; /* off: in the guest's list, to: in the native one */
    unsigned char *d;
    if (!g || !mem_mapped(g, 4) || (n = ld32(g)) > 65536) return 0;
    for (i = 0; i < n; i++) {
        if (!mem_mapped(g + off, 10)) return 0;
        len = ld16(g + off + 8);
        if (!mem_mapped(g + off, 10 + len)) return 0;
        off += 10 + len;
        total += (10 + len + 3) & ~3u;
    }
    if (!(d = malloc(total < 1024 ? 1024 : total))) return 0;
    memcpy(d, &n, 4);
    for (i = 0, off = to = 4; i < n; i++) {
        u64 ts = (u64)ld32(g + off) << 32 | ld32(g + off + 4);
        u16 l = ld16(g + off + 8);
        memcpy(d + to, &ts, 8);
        memcpy(d + to + 8, &l, 2);
        mem_copyin(d + to + 10, g + off + 10, l);
        off += 10 + l;
        to += (10 + l + 3) & ~3u;
    }
    return (MIDIPacketList *)d;
}

/* a native list as guest bytes (big-endian) */
static unsigned char *guest_packet_list(const MIDIPacketList *pl, u32 *size) {
    const MIDIPacket *p = &pl->packet[0];
    u32 i, n = pl->numPackets, total = 4, off = 4;
    unsigned char *d;
    for (i = 0; i < n; i++) {
        total += 10 + p->length;
        p = MIDIPacketNext(p);
    }
    if (!(d = malloc(total + 16))) return 0;
    {
        u32 be = __builtin_bswap32(n);
        memcpy(d, &be, 4);
    }
    for (i = 0, p = &pl->packet[0]; i < n; i++) {
        u64 ts = __builtin_bswap64(p->timeStamp);
        memcpy(d + off, &ts, 8);
        d[off + 8] = (unsigned char)(p->length >> 8);
        d[off + 9] = (unsigned char)p->length;
        memcpy(d + off + 10, p->data, p->length);
        off += 10 + p->length;
        p = MIDIPacketNext(p);
    }
    *size = total;
    return d;
}

/* ---- delivery to the guest ---- */
typedef struct mq {
    struct mq *next;
    ga_t proc, a1, a2, sxreq;
    int n;
    unsigned char *pl;
    u32 plsize;
    void *mem;
    int notify;
    CFStringRef pname;
} mq_t;

static pthread_mutex_t g_midi_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_midi_cond = PTHREAD_COND_INITIALIZER;
static mq_t *g_head, *g_tail;
static u32 g_stub;
static ga_t g_buf;
static u32 g_bufsize;
static int g_thread;

static void enqueue(mq_t *q) {
    pthread_mutex_lock(&g_midi_lock);
    if (g_tail)
        g_tail->next = q;
    else
        g_head = q;
    g_tail = q;
    pthread_cond_signal(&g_midi_cond);
    pthread_mutex_unlock(&g_midi_lock);
}

/* H_MIDIWAIT, the loop of the MIDI thread: waits for received packets or finished SysEx and sets up the call of the
   guest's callback. */
int midi_hostcall(cpu_t *c, u32 n) {
    mq_t *q;
    if (n != H_MIDIWAIT) return -1;
    c->lr = g_stub + 4;
    pthread_mutex_lock(&g_midi_lock);
    if (!g_head) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_cond_timedwait(&g_midi_cond, &g_midi_lock, &ts);
    }
    if ((q = g_head)) {
        g_head = q->next;
        if (!g_head) g_tail = 0;
    }
    pthread_mutex_unlock(&g_midi_lock);
    if (!q) return 0;
    /* a read procedure: (const MIDIPacketList *, readRefCon, srcConnRefCon) */
    if (q->pl) {
        if (g_bufsize < q->plsize) {
            if (g_buf) mem_free(g_buf, g_bufsize);
            g_bufsize = (q->plsize + 0xffff) & ~0xffffu;
            g_buf = mem_alloc(0, g_bufsize, MEM_ANYWHERE);
        }
        if (g_buf) mem_copyout(g_buf, q->pl, q->plsize);
        c->gpr[3] = g_buf;
        c->gpr[4] = g2r(q->a1);
        c->gpr[5] = g2r(q->a2);
        /* (a property's name: a guest CFString) */
        if (q->notify && g_buf && q->pname) stp(g_buf + 16, guest_cf_string(c, q->pname));
    } else
        c->gpr[3] = g2r(q->sxreq); /* a SysEx completion: (MIDISysexSendRequest *) */
    c->gpr[12] = canon(q->proc);
    if (q->proc && (g_buf || !q->pl)) c->lr = g_stub + 12;
    if (q->pname) CFRelease(q->pname);
    free(q->pl);
    free(q->mem);
    free(q);
    return 0;
}

static void start_thread(cpu_t *c) {
    u32 pc;
    ga_t a[4];
    if (g_thread) return;
    g_thread = 1;
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) && !(pc = guest_sym("libSystem", "_pthread_create")))
        return;
    if (!(g_stub = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return;
    st32(g_stub, 0x429f0005u);
    st32(g_stub + 4, 0x04000000u | H_MIDIWAIT);
    st32(g_stub + 8, 0x4e800020u);
    /* b +4 */
    st32(g_stub + 12, 0x7d8903a6u);
    st32(g_stub + 16, 0x4e800421u);
    st32(g_stub + 20, 0x4bfffff0u);
    a[0] = g_stub + 0x100;
    a[1] = 0;
    a[2] = g_stub;
    a[3] = 0;
    {
        u32 e = guest_call(c, pc, 4, a);
        if (midilog() || e) fprintf(stderr, "[midi] delivery thread -> %u\n", e);
    }
}

/* a guest read procedure and its refCon */
typedef struct {
    ga_t proc, ref;
} rd_t;

static void native_read_proc(const MIDIPacketList *pl, void *readRef, void *connRef) {
    rd_t *r = readRef;
    mq_t *q;
    if (!r || !pl || !r->proc || !(q = calloc(1, sizeof *q))) return;
    if (!(q->pl = guest_packet_list(pl, &q->plsize))) {
        free(q);
        return;
    }
    q->proc = r->proc;
    q->a1 = r->ref;
    q->a2 = ga_of((uintptr_t)connRef);
    q->n = 3;
    enqueue(q);
}

/* the native thread whose run loop gets the notifications */
static CFRunLoopRef g_notify_runloop;
static pthread_mutex_t g_notify_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_notify_cond = PTHREAD_COND_INITIALIZER;

static void keep_alive_timer(CFRunLoopTimerRef t, void *i) {
    (void)t;
    (void)i;
}

static void *nthread(void *arg) {
    (void)arg;
    pthread_setname_np("ppcx midi notifications");
    /* (keeps the run loop running) */
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, keep_alive_timer, 0);
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopCommonModes);
    MIDIGetNumberOfDevices(); /* (CoreMIDI notifies on the run loop of the thread that used it first: this one) */
    pthread_mutex_lock(&g_notify_lock);
    g_notify_runloop = CFRunLoopGetCurrent();
    CFRetain(g_notify_runloop);
    pthread_cond_broadcast(&g_notify_cond);
    pthread_mutex_unlock(&g_notify_lock);
    CFRunLoopRun();
    return 0;
}

static void nnotify(const MIDINotification *m, ga_t proc, ga_t ref);

static void nthread_start(void) { /* before the process's first CoreMIDI call */
    pthread_mutex_lock(&g_notify_lock);
    if (!g_notify_runloop && !getenv("PPCX_MIDI_NONOTIFY")) {
        static int started;
        pthread_t t;
        if (!started && !pthread_create(&t, 0, nthread, 0)) {
            started = 1;
            pthread_detach(t);
        }
        while (started && !g_notify_runloop) pthread_cond_wait(&g_notify_cond, &g_notify_lock);
    }
    pthread_mutex_unlock(&g_notify_lock);
}

static OSStatus nclient(CFStringRef name, MIDIClientRef *out, ga_t proc, ga_t ref) {
    __block OSStatus r = -1;
    __block MIDIClientRef o = 0;
    __block int done = 0;
    nthread_start();
    if (!g_notify_runloop) return MIDIClientCreate(name, 0, 0, out);
    CFRetain(name);
    CFRunLoopPerformBlock(g_notify_runloop, kCFRunLoopCommonModes, ^{
      r = MIDIClientCreateWithBlock(name, &o, ^(const MIDINotification *m) { nnotify(m, proc, ref); });
      pthread_mutex_lock(&g_notify_lock);
      done = 1;
      pthread_cond_broadcast(&g_notify_cond);
      pthread_mutex_unlock(&g_notify_lock);
    });
    CFRunLoopWakeUp(g_notify_runloop);
    pthread_mutex_lock(&g_notify_lock);
    while (!done) pthread_cond_wait(&g_notify_cond, &g_notify_lock);
    pthread_mutex_unlock(&g_notify_lock);
    CFRelease(name);
    *out = o;
    return r;
}

/* a native client notification for the guest's notifyProc(const MIDINotification *, void *refCon) */
static void nnotify(const MIDINotification *m, ga_t proc, ga_t ref) {
    mq_t *q;
    unsigned char *b;
    u32 sz, id = (u32)m->messageID, w[6] = {0}, nw = 2, k;
    /* (kMIDIMsgSetupChanged .. kMIDIMsgIOError: 10.6's) */
    if (!proc || id < 1 || id > 7 || !(q = calloc(1, sizeof *q))) return;
    w[0] = id;
    switch (id) {
    case kMIDIMsgObjectAdded:
    case kMIDIMsgObjectRemoved: {
        const MIDIObjectAddRemoveNotification *a = (const void *)m;
        w[2] = a->parent;
        w[3] = (u32)a->parentType;
        w[4] = a->child;
        w[5] = (u32)a->childType;
        nw = 6;
        break;
    }
    case kMIDIMsgPropertyChanged: {
        const MIDIObjectPropertyChangeNotification *p = (const void *)m;
        w[2] = p->object;
        w[3] = (u32)p->objectType;
        w[4] = 0;
        nw = O64(5, 6);
        if (p->propertyName) q->pname = CFRetain(p->propertyName);
        break;
    }
    case kMIDIMsgIOError: {
        const MIDIIOErrorNotification *e = (const void *)m;
        w[2] = e->driverDevice;
        w[3] = (u32)e->errorCode;
        nw = 4;
        break;
    }
    default: break;
    }
    sz = nw * 4;
    w[1] = sz;
    if (!(b = malloc(sz))) {
        free(q);
        return;
    }
    for (k = 0; k < nw; k++) {
        b[4 * k] = w[k] >> 24;
        b[4 * k + 1] = w[k] >> 16;
        b[4 * k + 2] = w[k] >> 8;
        b[4 * k + 3] = w[k];
    }
    q->pl = b;
    q->plsize = sz;
    q->proc = proc;
    q->a1 = ref;
    q->notify = 1;
    q->n = 2;
    if (midilog()) fprintf(stderr, "[midi] notification %u for %08llx\n", id, (u64)proc);
    enqueue(q);
}

typedef struct {
    MIDISysexSendRequest n;
    ga_t g, proc;
    unsigned char data[1];
} sx_t;

static void sxdone(MIDISysexSendRequest *n) {
    sx_t *x = (sx_t *)n;
    mq_t *q;
    /* bytesToSend 0, complete */
    if (mem_mapped(x->g, O64(24, 40))) {
        st32(x->g + O64(8, 16), 0);
        (*(u8 *)GPTR(x->g + O64(12, 20))) = 1;
    }
    if (!x->proc || !(q = calloc(1, sizeof *q))) {
        free(x);
        return;
    }
    q->proc = x->proc;
    q->sxreq = x->g;
    q->n = 1;
    q->mem = x;
    enqueue(q);
}

/* The property-name constants (kMIDIPropertyName, ...) of 10.6's CoreMIDI are set by its own client
   set-up, which no longer runs: each one still NULL gets a guest CFString of the native constant's text. */
static void consts(cpu_t *c) {
    static int done;
    static const char *const n[] = {"Name", "Manufacturer", "Model", "UniqueID", "DeviceID", "ReceiveChannels",
        "TransmitChannels", "MaxSysExSpeed", "AdvanceScheduleTimeMuSec", "IsEmbeddedEntity", "IsBroadcast",
        "SingleRealtimeEntity", "ConnectionUniqueID", "Offline", "Private", "DriverOwner", "FactoryPatchNameFile",
        "UserPatchNameFile", "NameConfiguration", "Image", "DriverVersion", "SupportsGeneralMIDI", "SupportsMMC",
        "CanRoute", "ReceivesClock", "ReceivesMTC", "ReceivesNotes", "ReceivesProgramChanges", "ReceivesBankSelectMSB",
        "ReceivesBankSelectLSB", "TransmitsBankSelectMSB", "TransmitsBankSelectLSB", "TransmitsClock", "TransmitsMTC",
        "TransmitsNotes", "TransmitsProgramChanges", "PanDisruptsStereo", "IsSampler", "IsDrumMachine", "IsMixer",
        "IsEffectUnit", "MaxReceiveChannels", "MaxTransmitChannels", "DriverDeviceEditorApp", "SupportsShowControl",
        "DisplayName", 0};
    int i;
    if (done) return;
    nthread_start(); /* (first: client notifications, above) */
    MIDIGetNumberOfDevices(); /* (the native constants are set by its own set-up) */
    done = 1;
    for (i = 0; n[i]; i++) {
        char sym[64];
        CFStringRef *nv;
        u32 g;
        snprintf(sym, sizeof sym, "kMIDIProperty%s", n[i]);
        nv = dlsym(RTLD_DEFAULT, sym);
        snprintf(sym, sizeof sym, "_kMIDIProperty%s", n[i]);
        g = guest_sym("CoreMIDI", sym);
        if (!nv || !*nv || !g || !mem_mapped(g, WSZ) || ldp(g)) continue;
        stp(g, guest_cf_string(c, *nv));
    }
    if (midilog())
        fprintf(stderr, "[midi] property names: kMIDIPropertyName %08llx\n",
            (u64)(ldp(guest_sym("CoreMIDI", "_kMIDIPropertyName"))));
}

/* A real client's notification port is a source of the run loop it was made on, so CFRunLoopRun() waits. Ours come on
   another thread: with nothing else there, a Leopard or Tiger program's loop returned at once and the program quit
   (10.6's main loop always waits). An idle source stands in for it. */
static void loop_source(cpu_t *c) {
    static int done;
    u32 m = guest_scratch_mark(), x;
    ga_t s, a[3];
    u32 mode, fc, fg, fa;
    if (done) return;
    done = 1;
    mode = guest_sym("CoreFoundation", "_kCFRunLoopDefaultMode");
    fc = guest_sym("CoreFoundation", "_CFRunLoopSourceCreate");
    fg = guest_sym("CoreFoundation", "_CFRunLoopGetCurrent");
    fa = guest_sym("CoreFoundation", "_CFRunLoopAddSource");
    if (mode && fc && fg && fa && (x = guest_scratch(10 * WSZ))) {
        memset(GPTR(x), 0, 10 * WSZ); /* (CFRunLoopSourceContext: version 0, never signalled) */
        a[0] = 0;
        a[1] = 0;
        a[2] = x;
        s = guest_call(c, fc, 3, a);
        if (s) {
            a[0] = guest_call(c, fg, 0, a);
            a[1] = s;
            a[2] = ldp(mode);
            guest_call(c, fa, 3, a);
        }
    }
    guest_scratch_release(m);
}

/* ---- the calls ---- */
enum {
    MC_CLIENTCREATE,
    MC_CLIENTDISPOSE,
    MC_INPORT,
    MC_OUTPORT,
    MC_PORTDISPOSE,
    MC_CONNECT,
    MC_DISCONNECT,
    MC_NDEV,
    MC_DEV,
    MC_DEV_NENT,
    MC_DEV_ENT,
    MC_ENT_NSRC,
    MC_ENT_SRC,
    MC_ENT_NDST,
    MC_ENT_DST,
    MC_ENT_DEV,
    MC_NSRC,
    MC_SRC,
    MC_NDST,
    MC_DST,
    MC_EP_ENT,
    MC_DSTCREATE,
    MC_SRCCREATE,
    MC_EPDISPOSE,
    MC_NEXT,
    MC_EXT,
    MC_GETINT,
    MC_SETINT,
    MC_GETSTR,
    MC_SETSTR,
    MC_GETDATA,
    MC_GETDICT,
    MC_GETPROPS,
    MC_FINDUID,
    MC_SEND,
    MC_SYSEX,
    MC_RECEIVED,
    MC_FLUSH,
    MC_RESTART,
    MC_GETREFCONS,
    MC_SETREFCONS,
    MC_THRUCREATE,
    MC_THRUDISPOSE,
    MC_THRUGET,
    MC_THRUSET,
    MC_THRUFIND,
    MC_N
};

static const char *const g_name[MC_N] = {"MIDIClientCreate", "MIDIClientDispose", "MIDIInputPortCreate",
    "MIDIOutputPortCreate", "MIDIPortDispose", "MIDIPortConnectSource", "MIDIPortDisconnectSource",
    "MIDIGetNumberOfDevices", "MIDIGetDevice", "MIDIDeviceGetNumberOfEntities", "MIDIDeviceGetEntity",
    "MIDIEntityGetNumberOfSources", "MIDIEntityGetSource", "MIDIEntityGetNumberOfDestinations",
    "MIDIEntityGetDestination", "MIDIEntityGetDevice", "MIDIGetNumberOfSources", "MIDIGetSource",
    "MIDIGetNumberOfDestinations", "MIDIGetDestination", "MIDIEndpointGetEntity", "MIDIDestinationCreate",
    "MIDISourceCreate", "MIDIEndpointDispose", "MIDIGetNumberOfExternalDevices", "MIDIGetExternalDevice",
    "MIDIObjectGetIntegerProperty", "MIDIObjectSetIntegerProperty", "MIDIObjectGetStringProperty",
    "MIDIObjectSetStringProperty", "MIDIObjectGetDataProperty", "MIDIObjectGetDictionaryProperty",
    "MIDIObjectGetProperties", "MIDIObjectFindByUniqueID", "MIDISend", "MIDISendSysex", "MIDIReceived",
    "MIDIFlushOutput", "MIDIRestart", "MIDIEndpointGetRefCons", "MIDIEndpointSetRefCons", "MIDIThruConnectionCreate",
    "MIDIThruConnectionDispose", "MIDIThruConnectionGetParams", "MIDIThruConnectionSetParams",
    "MIDIThruConnectionFind"};

static void swap16_at(u8 *p) {
    u8 t = p[0];
    p[0] = p[1];
    p[1] = t;
}

static void swap32_at(u8 *p) {
    u8 t0 = p[0], t1 = p[1];
    p[0] = p[3];
    p[1] = p[2];
    p[2] = t1;
    p[3] = t0;
}

static void swap_thru_params(u8 *b, size_t len, int to_native) {
    /* MIDIThruConnectionParams: version(4), numSources(4), sources[8]*(8), numDest(4), dest[8]*(8),
       channelMap[16]+low/hi(4)=20 bytes, 6*MIDITransform(4)=24 bytes at 160, 8 filter bytes,
       numControlTransforms(2) at 192, numMaps(2), reserved3[4](8), then at 204 controls[n]*(8), maps[m]*(128) */
    size_t i, off;
    u16 nctrl = 0;
    if (len < sizeof(MIDIThruConnectionParams)) return;
    if (!to_native) memcpy(&nctrl, b + 192, 2);
    swap32_at(b + 0);
    swap32_at(b + 4);
    for (i = 0; i < 8; i++) {
        swap32_at(b + 8 + i * 8);
        swap32_at(b + 12 + i * 8);
    }
    swap32_at(b + 72);
    for (i = 0; i < 8; i++) {
        swap32_at(b + 76 + i * 8);
        swap32_at(b + 80 + i * 8);
    }
    for (i = 0; i < 12; i++) swap16_at(b + 160 + i * 2);
    for (i = 0; i < 6; i++) swap16_at(b + 192 + i * 2);
    if (to_native) memcpy(&nctrl, b + 192, 2);
    off = sizeof(MIDIThruConnectionParams);
    for (i = 0; i < nctrl && off + 8 <= len; i++, off += 8) {
        swap16_at(b + off + 2);
        swap16_at(b + off + 4);
        swap16_at(b + off + 6);
    }
}

static CFDataRef native_thru_params(cpu_t *c, ga_t gdata) {
    static u32 flen, fptr;
    ga_t a[1] = {gdata}, len, ptr;
    u8 *buf;
    CFDataRef d;
    if (!gdata) return 0;
    if (!flen) flen = guest_sym("CoreFoundation", "_CFDataGetLength");
    if (!fptr) fptr = guest_sym("CoreFoundation", "_CFDataGetBytePtr");
    if (!flen || !fptr) return 0;
    len = guest_call(c, flen, 1, a);
    ptr = guest_call(c, fptr, 1, a);
    if (!len || len > (1u << 20) || !ptr || !mem_mapped(ptr, len)) return 0;
    if (!(buf = malloc(len))) return 0;
    mem_copyin(buf, ptr, len);
    swap_thru_params(buf, len, 1);
    d = CFDataCreate(NULL, buf, (CFIndex)len);
    free(buf);
    return d;
}

/* One CoreMIDI function (which: MC_...) the guest called, made with this Mac's. */
static void midi_call(cpu_t *c, int which) {
    reg_t *R = c->gpr;
    u32 r = 0;
    CFStringRef s = 0;
    consts(c);
    switch (which) {
    case MC_CLIENTCREATE: {
        MIDIClientRef o = 0;
        loop_source(c);
        s = guest_cfstring_native(c, ga_of(R[3]));
        /* a notifyProc: notifications (above). PPCX_MIDI_NONOTIFY=1: none, as before */
        if (R[4] && !getenv("PPCX_MIDI_NONOTIFY")) {
            ga_t proc = ga_of(R[4]), ref = ga_of(R[5]);
            r = (u32)nclient(s ? s : CFSTR("PowerPC app"), &o, proc, ref);
            if (!r) start_thread(c);
        } else
            r = (u32)MIDIClientCreate(s ? s : CFSTR("PowerPC app"), 0, 0, &o);
        put_word(ga_of(R[6]), o);
        break;
    }
    case MC_CLIENTDISPOSE: r = (u32)MIDIClientDispose(R[3]); break;
    case MC_INPORT:
    case MC_DSTCREATE: {
        MIDIPortRef o = 0;
        rd_t *rd = calloc(1, sizeof *rd);
        s = guest_cfstring_native(c, ga_of(R[4]));
        if (rd) {
            rd->proc = ga_of(R[5]);
            rd->ref = ga_of(R[6]);
        }
        if (which == MC_INPORT)
            r = (u32)MIDIInputPortCreate(R[3], s ? s : CFSTR("in"), native_read_proc, rd, &o);
        else
            r = (u32)MIDIDestinationCreate(R[3], s ? s : CFSTR("in"), native_read_proc, rd, &o);
        put_word(ga_of(R[7]), o);
        if (!r)
            start_thread(c);
        else
            free(rd);
        break;
    }
    case MC_OUTPORT: {
        MIDIPortRef o = 0;
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDIOutputPortCreate(R[3], s ? s : CFSTR("out"), &o);
        put_word(ga_of(R[5]), o);
        break;
    }
    case MC_SRCCREATE: {
        MIDIEndpointRef o = 0;
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDISourceCreate(R[3], s ? s : CFSTR("out"), &o);
        put_word(ga_of(R[5]), o);
        break;
    }
    case MC_PORTDISPOSE: r = (u32)MIDIPortDispose(R[3]); break;
    case MC_EPDISPOSE: r = (u32)MIDIEndpointDispose(R[3]); break;
    case MC_CONNECT: r = (u32)MIDIPortConnectSource(R[3], R[4], (void *)(uintptr_t)R[5]); break;
    case MC_DISCONNECT: r = (u32)MIDIPortDisconnectSource(R[3], R[4]); break;
    case MC_NDEV: r = (u32)MIDIGetNumberOfDevices(); break;
    case MC_DEV: r = MIDIGetDevice(R[3]); break;
    case MC_DEV_NENT: r = (u32)MIDIDeviceGetNumberOfEntities(R[3]); break;
    case MC_DEV_ENT: r = MIDIDeviceGetEntity(R[3], R[4]); break;
    case MC_ENT_NSRC: r = (u32)MIDIEntityGetNumberOfSources(R[3]); break;
    case MC_ENT_SRC: r = MIDIEntityGetSource(R[3], R[4]); break;
    case MC_ENT_NDST: r = (u32)MIDIEntityGetNumberOfDestinations(R[3]); break;
    case MC_ENT_DST: r = MIDIEntityGetDestination(R[3], R[4]); break;
    case MC_ENT_DEV: {
        MIDIDeviceRef d = 0;
        r = (u32)MIDIEntityGetDevice(R[3], &d);
        put_word(ga_of(R[4]), d);
        break;
    }
    case MC_NSRC: r = (u32)MIDIGetNumberOfSources(); break;
    case MC_SRC: r = MIDIGetSource(R[3]); break;
    case MC_NDST: r = (u32)MIDIGetNumberOfDestinations(); break;
    case MC_DST: r = MIDIGetDestination(R[3]); break;
    case MC_EP_ENT: {
        MIDIEntityRef e = 0;
        r = (u32)MIDIEndpointGetEntity(R[3], &e);
        put_word(ga_of(R[4]), e);
        break;
    }
    case MC_NEXT: r = (u32)MIDIGetNumberOfExternalDevices(); break;
    case MC_EXT: r = MIDIGetExternalDevice(R[3]); break;
    case MC_GETINT: {
        SInt32 v = 0;
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDIObjectGetIntegerProperty(R[3], s, &v);
        if (!r) put_word(ga_of(R[5]), (u32)v);
        break;
    }
    case MC_SETINT:
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDIObjectSetIntegerProperty(R[3], s, (SInt32)R[5]);
        break;
    case MC_GETSTR: {
        CFStringRef v = 0;
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDIObjectGetStringProperty(R[3], s, &v);
        put_ptr(ga_of(R[5]), !r && v ? guest_cf_string(c, v) : 0);
        if (v) CFRelease(v);
        break;
    }
    case MC_SETSTR: {
        CFStringRef v = guest_cfstring_native(c, ga_of(R[5]));
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)MIDIObjectSetStringProperty(R[3], s, v);
        if (v) CFRelease(v);
        break;
    }
    case MC_GETDATA:
    case MC_GETDICT: {
        CFTypeRef v = 0;
        s = guest_cfstring_native(c, ga_of(R[4]));
        r = (u32)(which == MC_GETDATA ? MIDIObjectGetDataProperty(R[3], s, (CFDataRef *)&v)
                                      : MIDIObjectGetDictionaryProperty(R[3], s, (CFDictionaryRef *)&v));
        put_ptr(ga_of(R[5]), !r && v ? gplist(c, v) : 0);
        if (v) CFRelease(v);
        break;
    }
    case MC_GETPROPS: {
        CFPropertyListRef v = 0;
        r = (u32)MIDIObjectGetProperties(R[3], &v, (Boolean)(R[5] & 0xff));
        put_ptr(ga_of(R[4]), !r && v ? gplist(c, v) : 0);
        if (v) CFRelease(v);
        break;
    }
    case MC_FINDUID: {
        MIDIObjectRef o = 0;
        MIDIObjectType t = 0;
        r = (u32)MIDIObjectFindByUniqueID((MIDIUniqueID)R[3], &o, &t);
        put_word(ga_of(R[4]), o);
        put_word(ga_of(R[5]), (u32)t);
        break;
    }
    case MC_SEND:
    case MC_RECEIVED: {
        MIDIPacketList *pl = native_packet_list(which == MC_SEND ? ga_of(R[5]) : ga_of(R[4]));
        if (!pl) {
            r = (u32)kMIDIMessageSendErr;
            break;
        }
        r = (u32)(which == MC_SEND ? MIDISend(R[3], R[4], pl) : MIDIReceived(R[3], pl));
        free(pl);
        break;
    }
    /* MIDISysexSendRequest: dest, data, bytesToSend, complete, (pad), proc, refCon */
    case MC_SYSEX: {
        ga_t g = ga_of(R[3]), data;
        u32 len;
        sx_t *x;
        if (!mem_mapped(g, O64(24, 40))) {
            r = (u32)-50;
            break;
        }
        data = get_ptr(g + WSZ);
        len = get_word(g + 2 * WSZ);
        if (len > (16u << 20) || (len && !mem_mapped(data, len)) || !(x = calloc(1, sizeof *x + len))) {
            r = (u32)-50;
            break;
        }
        mem_copyin(x->data, data, len);
        x->g = g;
        x->proc = get_ptr(g + O64(16, 24));
        x->n.destination = get_word(g);
        x->n.data = x->data;
        x->n.bytesToSend = len;
        x->n.complete = false;
        x->n.completionProc = sxdone;
        x->n.completionRefCon = 0;
        if (x->proc) start_thread(c);
        if ((r = (u32)MIDISendSysex(&x->n))) free(x);
        break;
    }
    case MC_FLUSH: r = (u32)MIDIFlushOutput(R[3]); break;
    case MC_RESTART: r = (u32)MIDIRestart(); break;
    case MC_GETREFCONS: {
        void *a = 0, *b = 0;
        r = (u32)MIDIEndpointGetRefCons(R[3], &a, &b);
        put_ptr(ga_of(R[4]), ga_of((uintptr_t)a));
        put_ptr(ga_of(R[5]), ga_of((uintptr_t)b));
        break;
    }
    case MC_SETREFCONS: r = (u32)MIDIEndpointSetRefCons(R[3], (void *)(uintptr_t)R[4], (void *)(uintptr_t)R[5]); break;
    case MC_THRUCREATE: {
        CFDataRef pd = native_thru_params(c, ga_of(R[4]));
        MIDIThruConnectionRef ref = 0;
        s = R[3] ? guest_cfstring_native(c, ga_of(R[3])) : NULL;
        r = pd ? (u32)MIDIThruConnectionCreate(s, pd, &ref) : (u32)-50;
        if (!r) put_word(ga_of(R[5]), ref);
        if (pd) CFRelease(pd);
        break;
    }
    case MC_THRUDISPOSE: r = (u32)MIDIThruConnectionDispose(R[3]); break;
    case MC_THRUGET: {
        CFDataRef pd = 0;
        r = (u32)MIDIThruConnectionGetParams(R[3], &pd);
        if (!r && pd) {
            CFIndex len = CFDataGetLength(pd);
            u8 *buf = len > 0 ? malloc((size_t)len) : 0;
            if (buf) {
                memcpy(buf, CFDataGetBytePtr(pd), (size_t)len);
                swap_thru_params(buf, (size_t)len, 0);
                {
                    CFDataRef gd = CFDataCreate(NULL, buf, len);
                    put_ptr(ga_of(R[4]), gd ? gplist(c, gd) : 0);
                    if (gd) CFRelease(gd);
                }
                free(buf);
            } else
                put_ptr(ga_of(R[4]), 0);
        } else
            put_ptr(ga_of(R[4]), 0);
        if (pd) CFRelease(pd);
        break;
    }
    case MC_THRUSET: {
        CFDataRef pd = native_thru_params(c, ga_of(R[4]));
        r = pd ? (u32)MIDIThruConnectionSetParams(R[3], pd) : (u32)-50;
        if (pd) CFRelease(pd);
        break;
    }
    case MC_THRUFIND: {
        CFDataRef list = 0;
        s = R[3] ? guest_cfstring_native(c, ga_of(R[3])) : NULL;
        r = (u32)MIDIThruConnectionFind(s, &list);
        if (!r && list) {
            CFIndex len = CFDataGetLength(list), n = len / 4, k;
            u8 *buf = len > 0 ? malloc((size_t)len) : 0;
            if (buf) {
                memcpy(buf, CFDataGetBytePtr(list), (size_t)len);
                for (k = 0; k < n; k++) swap32_at(buf + k * 4);
                {
                    CFDataRef gd = CFDataCreate(NULL, buf, len);
                    put_ptr(ga_of(R[4]), gd ? gplist(c, gd) : 0);
                    if (gd) CFRelease(gd);
                }
                free(buf);
            } else
                put_ptr(ga_of(R[4]), 0);
        } else
            put_ptr(ga_of(R[4]), 0);
        if (list) CFRelease(list);
        break;
    }
    }
    if (s) CFRelease(s);
    if (midilog())
        fprintf(stderr, "[midi] %s(%llx, %llx, %llx) -> %d\n", g_name[which], (u64)R[3], (u64)R[4], (u64)R[5], (int)r);
    hook_skip(r);
}

#define FIX(n)                    \
    void midi_fix_##n(cpu_t *c) { \
        midi_call(c, MC_##n);     \
    }
FIX(CLIENTCREATE)
FIX(CLIENTDISPOSE)
FIX(INPORT)
FIX(OUTPORT)
FIX(PORTDISPOSE)
FIX(CONNECT)
FIX(DISCONNECT)
FIX(NDEV)
FIX(DEV)
FIX(DEV_NENT)
FIX(DEV_ENT)
FIX(ENT_NSRC)
FIX(ENT_SRC)
FIX(ENT_NDST)
FIX(ENT_DST)
FIX(ENT_DEV)
FIX(NSRC)
FIX(SRC)
FIX(NDST)
FIX(DST)
FIX(EP_ENT)
FIX(DSTCREATE)
FIX(SRCCREATE)
FIX(EPDISPOSE)
FIX(NEXT)
FIX(EXT)
FIX(GETINT)
FIX(SETINT)
FIX(GETSTR)
FIX(SETSTR)
FIX(GETDATA)
FIX(GETDICT)
FIX(GETPROPS)
FIX(FINDUID)
FIX(SEND)
FIX(SYSEX)
FIX(RECEIVED)
FIX(FLUSH)
FIX(RESTART)
FIX(GETREFCONS)
FIX(SETREFCONS)
FIX(THRUCREATE)
FIX(THRUDISPOSE)
FIX(THRUGET)
FIX(THRUSET)
FIX(THRUFIND)
