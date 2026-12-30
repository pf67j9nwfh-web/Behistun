/* revq: faults found in the 1.2.0 code review, each shown by what failed before its fix. Without an argument every
   check runs in a process of its own; "revq NAME" runs one. "snd" (45 s of silence) runs only when named.
   gcc -arch ppc -faltivec -o revq revq.c -framework Carbon -framework CoreMIDI -framework OpenGL -framework
   DirectoryService -framework QuartzCore */
#include <Carbon/Carbon.h>
#include <altivec.h>
#include <CoreMIDI/CoreMIDI.h>
#include <DirectoryService/DirectoryService.h>
#include <OpenGL/OpenGL.h>
#include <QuartzCore/CVDisplayLink.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- threads: the 1,500th thread of a run is still known to thread_get_state ---- */
static volatile int g_go;

static void *nothing(void *a) {
    return a;
}

static void *waits(void *a) {
    while (!g_go) usleep(1000);
    return a;
}

static void t_threads(void) {
    pthread_t t;
    int i, bad = 0;
    kern_return_t kr;
    ppc_thread_state_t st;
    mach_msg_type_number_t n = PPC_THREAD_STATE_COUNT;
    for (i = 0; i < 1500; i++)
        if (pthread_create(&t, 0, nothing, 0) || pthread_join(t, 0)) bad++;
    pthread_create(&t, 0, waits, 0);
    usleep(50000);
    thread_suspend(pthread_mach_thread_np(t));
    kr = thread_get_state(pthread_mach_thread_np(t), PPC_THREAD_STATE, (thread_state_t)&st, &n);
    thread_resume(pthread_mach_thread_np(t));
    g_go = 1;
    pthread_join(t, 0);
    printf("threads failed %d, state %d, has a stack pointer %d\n", bad, kr, st.__r1 != 0);
}

/* ---- fse: thousands of file-system events at once ---- */
#define NFILES 6000
static char g_dir[1024];
static int g_events, g_nopath, g_last;

static void fse_cb(ConstFSEventStreamRef s, void *i, size_t n, void *paths, const FSEventStreamEventFlags fl[],
    const FSEventStreamEventId ids[]) {
    size_t k;
    for (k = 0; k < n; k++) {
        const char *p = ((char **)paths)[k];
        if (!p || !*p)
            g_nopath++;
        else {
            g_events++;
            if (strstr(p, "/last")) g_last = 1;
        }
    }
    if (g_last) CFRunLoopStop(CFRunLoopGetCurrent());
}

static void t_fse(void) {
    char p[1100], long_name[200];
    CFStringRef d;
    CFArrayRef a;
    FSEventStreamRef s;
    int i;
    memset(long_name, 'n', 180);
    long_name[180] = 0;
    snprintf(p, sizeof p, "/tmp/revq.%d", (int)getpid());
    mkdir(p, 0755);
    realpath(p, g_dir);
    d = CFStringCreateWithCString(0, g_dir, kCFStringEncodingUTF8);
    a = CFArrayCreate(0, (const void **)&d, 1, &kCFTypeArrayCallBacks);
    s = FSEventStreamCreate(0, fse_cb, 0, a, kFSEventStreamEventIdSinceNow, 0.1, kFSEventStreamCreateFlagNone);
    FSEventStreamScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    FSEventStreamStart(s);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
    /* (a folder each: an event names a folder) */
    for (i = 0; i < NFILES; i++) {
        snprintf(p, sizeof p, "%s/%s%d", g_dir, long_name, i);
        mkdir(p, 0755);
        strcat(p, "/f");
        close(open(p, O_CREAT | O_WRONLY, 0644));
    }
    sleep(1);
    snprintf(p, sizeof p, "%s/last", g_dir);
    mkdir(p, 0755);
    strcat(p, "/f");
    close(open(p, O_CREAT | O_WRONLY, 0644));
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 15, false);
    printf("events arrived %d, without a path %d, the last one %d\n", g_events > 0, g_nopath, g_last);
    snprintf(p, sizeof p, "rm -rf '%s'", g_dir);
    system(p);
}

/* ---- cvl: a display link stopped and started again from its own callback goes on ---- */
static volatile int g_ticks;

static CVReturn tick(
    CVDisplayLinkRef l, const CVTimeStamp *now, const CVTimeStamp *out, CVOptionFlags f, CVOptionFlags *fo, void *u) {
    if (++g_ticks == 5) {
        CVDisplayLinkStop(l);
        CVDisplayLinkStart(l);
    }
    return 0;
}

static void t_cvl(void) {
    CVDisplayLinkRef l;
    int i, r;
    CVDisplayLinkCreateWithActiveCGDisplays(&l);
    CVDisplayLinkSetOutputCallback(l, tick, 0);
    r = CVDisplayLinkStart(l);
    for (i = 0; i < 40 && g_ticks < 20; i++) usleep(100000);
    printf("display link start %d, goes on after stop and start %d\n", r, g_ticks >= 20);
    CVDisplayLinkStop(l);
    CVDisplayLinkRelease(l);
}

/* ---- midi: a list of several packets of odd lengths; thru parameters with a control transform ---- */
static char g_got[256];
static volatile int g_packets;

static void midi_in(const MIDIPacketList *l, void *r, void *s) {
    const MIDIPacket *p = l->packet;
    UInt32 i, k;
    for (i = 0; i < l->numPackets; i++, p = MIDIPacketNext(p)) {
        for (k = 0; k < p->length && k < 8; k++) sprintf(g_got + strlen(g_got), "%02x", p->data[k]);
        strcat(g_got, " ");
        g_packets++;
    }
}

static void t_midi(void) {
    MIDIClientRef c;
    MIDIPortRef in;
    MIDIEndpointRef src;
    Byte buf[512];
    MIDIPacketList *l = (MIDIPacketList *)buf;
    MIDIPacket *p;
    int i;
    static const Byte a[] = {0x90, 60, 100}, b[] = {0xc0, 5}, d[] = {0x80, 60, 0, 0x90, 62, 90};
    Byte tp[sizeof(MIDIThruConnectionParams) + sizeof(MIDIControlTransform)];
    MIDIThruConnectionParams *t = (void *)tp;
    MIDIControlTransform *ct = (void *)(t + 1);
    MIDIThruConnectionRef con = 0;
    CFDataRef params, back = 0;
    OSStatus e;
    if (MIDIClientCreate(CFSTR("revq"), 0, 0, &c)) {
        printf("no MIDI\n");
        return;
    }
    MIDISourceCreate(c, CFSTR("revq source"), &src);
    MIDIInputPortCreate(c, CFSTR("in"), midi_in, 0, &in);
    MIDIPortConnectSource(in, src, 0);
    p = MIDIPacketListInit(l);
    p = MIDIPacketListAdd(l, sizeof buf, p, 1, sizeof a, a);
    p = MIDIPacketListAdd(l, sizeof buf, p, 2, sizeof b, b);
    MIDIPacketListAdd(l, sizeof buf, p, 3, sizeof d, d);
    usleep(300000);
    MIDIReceived(src, l);
    for (i = 0; i < 30 && g_packets < 3; i++) usleep(100000);
    printf("packets %s\n", g_got);
    MIDIThruConnectionParamsInitialize(t);
    t->numControlTransforms = 1;
    memset(ct, 0, sizeof *ct);
    ct->controlType = kMIDIControlType_7Bit;
    ct->remappedControlType = kMIDIControlType_7Bit;
    ct->controlNumber = 7;
    ct->transform = kMIDITransform_Scale;
    ct->param = 0x100;
    params = CFDataCreate(0, tp, sizeof tp);
    e = MIDIThruConnectionCreate(NULL, params, &con);
    if (!e) e = MIDIThruConnectionGetParams(con, &back);
    if (!e) {
        const Byte *q = CFDataGetBytePtr(back);
        const MIDIControlTransform *qc = (const void *)(q + sizeof *t);
        printf("thru: size as given %d, transforms %d, control %d, param %x\n",
            CFDataGetLength(back) == (CFIndex)sizeof tp, ((const MIDIThruConnectionParams *)q)->numControlTransforms,
            CFDataGetLength(back) >= (CFIndex)sizeof tp ? qc->controlNumber : -1,
            CFDataGetLength(back) >= (CFIndex)sizeof tp ? qc->param : -1);
        MIDIThruConnectionDispose(con);
    } else
        printf("thru: error %d\n", (int)e);
}

/* ---- tap: event taps made and given back, more than there were places for ---- */
static CGEventRef tap_cb(CGEventTapProxy p, CGEventType t, CGEventRef e, void *r) {
    return e;
}

static void t_tap(void) {
    int i, failed = 0;
    for (i = 0; i < 100; i++) {
        CFMachPortRef m = CGEventTapCreate(kCGSessionEventTap, kCGTailAppendEventTap, 1 /* listen only */,
            CGEventMaskBit(kCGEventMouseMoved), tap_cb, 0);
        if (!m) {
            failed++;
            continue;
        }
        CFMachPortInvalidate(m);
        CFRelease(m);
    }
    printf("event taps refused %d of 100\n", failed);
}

/* ---- vec: +0 and -0, rounding to nearest whatever the FPSCR says ---- */
static void t_vec(void) {
    union {
        __vector float v;
        float f[4];
        unsigned u[4];
    } a, b, r;

    a.f[0] = -0.0f;
    a.f[1] = 0.0f;
    a.f[2] = 1;
    a.f[3] = -1;
    b.f[0] = 0.0f;
    b.f[1] = -0.0f;
    b.f[2] = 2;
    b.f[3] = -2;
    r.v = vec_max(a.v, b.v);
    printf("vmaxfp %08x %08x %08x %08x\n", r.u[0], r.u[1], r.u[2], r.u[3]);
    r.v = vec_min(a.v, b.v);
    printf("vminfp %08x %08x %08x %08x\n", r.u[0], r.u[1], r.u[2], r.u[3]);
    a.f[0] = 0.5f;
    a.f[1] = 1.5f;
    a.f[2] = 2.5f;
    a.f[3] = -0.4f;
    fesetround(FE_UPWARD);
    r.v = vec_round(a.v);
    fesetround(FE_TONEAREST);
    printf("vrfin %08x %08x %08x %08x\n", r.u[0], r.u[1], r.u[2], r.u[3]);
}

/* ---- ds: record searches given up half way, more than there were places for ---- */
static void t_ds(void) {
    tDirReference dir;
    tDirNodeReference node;
    tDataBufferPtr buf;
    tDataListPtr path, names, types, attrs;
    UInt32 n;
    int i, failed = 0;
    tDirStatus e;
    if ((e = dsOpenDirService(&dir))) {
        printf("no directory service (%d)\n", (int)e);
        return;
    }
    path = dsBuildFromPath(dir, "/Local/Default", "/");
    e = dsOpenDirNode(dir, path, &node);
    if (e) {
        printf("open node %d\n", (int)e);
        return;
    }
    names = dsBuildListFromStrings(dir, kDSRecordsAll, NULL);
    types = dsBuildListFromStrings(dir, kDSStdRecordTypeUsers, NULL);
    attrs = dsBuildListFromStrings(dir, kDSNAttrRecordName, NULL);
    buf = dsDataBufferAllocate(dir, 1024);
    for (i = 0; i < 40; i++) {
        tContextData ctx = 0;
        n = 0;
        e = dsGetRecordList(node, buf, names, eDSExact, types, attrs, 0, &n, &ctx);
        if (e || !n) failed++;
        if (ctx) dsReleaseContinueData(node, ctx);
    }
    printf("directory searches failed %d of 40\n", failed);
    for (i = failed = 0; i < 40; i++) { /* a buffer too small for one record: the search is over */
        tDataBufferPtr tiny = dsDataBufferAllocate(dir, 16);
        tContextData ctx = 0;
        n = 0;
        dsGetRecordList(node, tiny, names, eDSExact, types, attrs, 0, &n, &ctx);
        dsDataBufferDeAllocate(dir, tiny);
    }
    {
        tContextData ctx = 0;
        n = 0;
        e = dsGetRecordList(node, buf, names, eDSExact, types, attrs, 0, &n, &ctx);
        printf("after 40 with a tiny buffer %d, records %d\n", (int)e, n > 0);
    }
}

/* ---- iosurf: surfaces made and released; one that is kept stays as it was ---- */
static void t_iosurf(void) {
    void *h = dlopen("/System/Library/PrivateFrameworks/IOSurface.framework/IOSurface", RTLD_NOW);
    void *(*create)(CFDictionaryRef) = h ? dlsym(h, "IOSurfaceCreate") : 0;
    void *(*base)(void *) = h ? dlsym(h, "IOSurfaceGetBaseAddress") : 0;
    size_t (*width)(void *) = h ? dlsym(h, "IOSurfaceGetWidth") : 0;
    int (*lock)(void *, unsigned, unsigned *) = h ? dlsym(h, "IOSurfaceLock") : 0,
                                           (*unlock)(void *, unsigned, unsigned *) =
                                               h ? dlsym(h, "IOSurfaceUnlock") : 0;
    const char *key[] = {"IOSurfaceWidth", "IOSurfaceHeight", "IOSurfaceBytesPerElement", "IOSurfacePixelFormat"};
    int val[] = {640, 480, 4, 'BGRA'}, i, bad = 0;
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    void *kept;
    if (!create || !base || !width || !lock || !unlock) {
        printf("no IOSurface\n");
        return;
    }
    for (i = 0; i < 4; i++)
        CFDictionarySetValue(d, CFStringCreateWithCString(0, key[i], kCFStringEncodingASCII),
            CFNumberCreate(0, kCFNumberIntType, &val[i]));
    if (!(kept = create(d))) {
        printf("no surface\n");
        return;
    }
    lock(kept, 0, 0);
    memset(base(kept), 0x5a, 640 * 4 * 480);
    unlock(kept, 0, 0);
    for (i = 0; i < 2000; i++) { /* (2.4 GB in all: more than a 32-bit program has) */
        void *s = create(d);
        if (!s || width(s) != 640) {
            bad++;
            if (s) CFRelease(s);
            continue;
        }
        lock(s, 0, 0);
        memset(base(s), i, 640 * 4 * 480);
        unlock(s, 0, 0);
        CFRelease(s);
    }
    lock(kept, 1, 0);
    {
        unsigned char *p = base(kept);
        printf("surfaces failed %d of 2000, the kept one %d %02x %02x\n", bad, (int)width(kept), p[0],
            p[640 * 4 * 480 - 1]);
    }
    unlock(kept, 1, 0);
}

/* ---- pf: OpenGL pixel formats made and destroyed ---- */
static void t_pf(void) {
    /* (10.6; before it, destroy) */
    void (*release)(CGLPixelFormatObj) = dlsym(RTLD_DEFAULT, "CGLReleasePixelFormat");
    CGLPixelFormatAttribute at[] = {kCGLPFAColorSize, 24, 0};
    int i, failed = 0;
    GLint n;
    for (i = 0; i < 300; i++) {
        CGLPixelFormatObj pf = 0;
        CGLContextObj c = 0;
        if (CGLChoosePixelFormat(at, &pf, &n) || !pf || CGLCreateContext(pf, 0, &c)) failed++;
        if (c) CGLDestroyContext(c);
        if (pf) {
            if (release)
                release(pf);
            else
                CGLDestroyPixelFormat(pf);
        }
    }
    printf("pixel formats failed %d of 300\n", failed);
}

/* ---- libc: a folder read again from a place noted before; an answer that does not fit; one address for old and new
 * ---- */
static void t_libc(void) {
    char p[200], name[300] = "", b[8];
    DIR *d;
    struct dirent *e;
    long at = 0;
    int i, n = 0, same = 0, after = 0;
    struct passwd pw, *r = 0;
    sigset_t s;
    snprintf(p, sizeof p, "/tmp/revqd.%d", (int)getpid());
    mkdir(p, 0755);
    for (i = 0; i < 700; i++) {
        snprintf(p, sizeof p, "/tmp/revqd.%d/file with a longer name %d", (int)getpid(), i);
        close(open(p, O_CREAT | O_WRONLY, 0644));
    }
    snprintf(p, sizeof p, "/tmp/revqd.%d", (int)getpid());
    d = opendir(p);
    while ((e = readdir(d))) {
        if (n++ == 100) {
            at = telldir(d);
            if ((e = readdir(d))) {
                snprintf(name, sizeof name, "%s", e->d_name);
                n++;
            }
        }
    }
    seekdir(d, at);
    e = readdir(d);
    same = e && !strcmp(e->d_name, name);
    while (e) {
        after++;
        e = readdir(d);
    }
    printf("folder: %d entries, seekdir finds the same one %d, %d from there\n", n, same, after);
    closedir(d);
    strcat(p, "/..");
    snprintf(name, sizeof name, "rm -rf /tmp/revqd.%d", (int)getpid());
    system(name);
    printf("getpwuid_r with 8 bytes: %s\n",
        getpwuid_r(getuid(), &pw, b, sizeof b, &r) == ERANGE ? "ERANGE" : "something else");
    sigemptyset(&s);
    sigaddset(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, &s, &s);
    i = sigismember(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, 0, &s);
    printf("sigprocmask with one address: was %d, is %d\n", i, sigismember(&s, SIGUSR1));
}

/* ---- snd: a sound longer than 30 s plays to its end (silent) ---- */
static void t_snd(void) {
#ifndef __LP64__
    enum { RATE = 11025, SECONDS = 45 };

    Handle h = NewHandleClear(42 + RATE * SECONDS);
    short *w = (short *)*h;
    SoundHeader *sh;
    double t0 = CFAbsoluteTimeGetCurrent(), t;
    OSErr e;
    w[0] = 1;
    w[1] = 1;
    w[2] = sampledSynth;
    *(long *)(w + 3) = initMono;
    w[5] = 1;
    w[6] = (short)(dataOffsetFlag | bufferCmd);
    w[7] = 0;
    *(long *)(w + 8) = 20;
    sh = (SoundHeader *)(*h + 20);
    sh->length = RATE * SECONDS;
    sh->sampleRate = rate11025hz;
    sh->encode = stdSH;
    sh->baseFrequency = kMiddleC;
    memset(sh->sampleArea, 0x80, RATE * SECONDS);
    e = SndPlay(0, (SndListHandle)h, false);
    t = CFAbsoluteTimeGetCurrent() - t0;
    printf("SndPlay %d, played to the end %d\n", e, t > 43 && t < 60);
#endif
}

static const struct {
    const char *name;
    void (*run)(void);
} g_checks[] = {{"threads", t_threads}, {"fse", t_fse}, {"cvl", t_cvl}, {"midi", t_midi}, {"tap", t_tap},
    {"vec", t_vec}, {"ds", t_ds}, {"iosurf", t_iosurf}, {"pf", t_pf}, {"libc", t_libc}, {"snd", t_snd}};

int main(int argc, char **argv) {
    unsigned i;
    char cmd[1200];
    setvbuf(stdout, 0, _IOLBF, 0);
    for (i = 0; i < sizeof g_checks / sizeof *g_checks; i++) {
        if (argc > 1) {
            if (!strcmp(argv[1], g_checks[i].name)) g_checks[i].run();
        } else if (g_checks[i].run != t_snd) {
            int r;
            snprintf(cmd, sizeof cmd, "'%s' %s", argv[0], g_checks[i].name);
            r = system(cmd);
            if (r) printf("%s ended with %d\n", g_checks[i].name, r);
        }
    }
    return 0;
}
