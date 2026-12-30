/* Optical drive / SCSI Task User Client plug-in bridge (SCSITaskLib: IOCFPlugInInterface,
   MMCDeviceInterface, SCSITaskDeviceInterface, SCSITaskInterface).
   10.6 DiscRecording.framework talks to optical drives through IOCreatePlugInInterfaceForService
   with kIOSCSITaskDeviceUserClientTypeID -> MMCDeviceInterface / SCSITaskDeviceInterface /
   SCSITaskInterface. 10.6 SCSITaskLib.plugin cannot open the host ARM64 SCSITaskUserClient
   (big-endian MIG + 32-bit IOVirtualRange vs 64-bit IOAddressRange), so we bridge the COM
   plug-in directly to this Mac's native SCSITaskLib, mirroring hidold.c.
   PPCX_NO_SCSI=1 disables; PPCX_SCSILOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/scsi/SCSITaskLib.h>

CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);

static int scsi_on(void) {
    return !getenv("PPCX_NO_SCSI");
}

static int scsi_log_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_SCSILOG") ? 1 : 0;
    return v;
}

#define SLOG(...)                                        \
    do {                                                 \
        if (scsi_log_on()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

enum { SK_PLUG = 1, SK_MMC, SK_DEV, SK_TASK };

#define SNOBJ 512
#define SCOMP_MAX 256
#define SSG_MAX 256
#define SMAGIC 0x53435300u

typedef struct {
    u32 cb, refcon;
    SCSIServiceResponse resp;
    SCSITaskStatus status;
    u64 count;
} scomp_t;

typedef struct {
    int kind, refs;
    u32 g;
    void *n; /* native COM interface ** */
    /* SK_DEV async callback dispatcher */
    int pfd[2];
    ga_t g_rl, g_cffd, g_src;
    scomp_t comp[SCOMP_MAX];
    int c_head, c_tail;
    /* SK_TASK state */
    int dev_slot;
    u32 cb, refcon;
    SCSITaskSGElement sg[SSG_MAX];
} sobj_t;

static sobj_t g_sobjs[SNOBJ];
static pthread_mutex_t g_slock = PTHREAD_MUTEX_INITIALIZER;
static CFRunLoopRef g_scsi_rl;
static pthread_cond_t g_rl_cond = PTHREAD_COND_INITIALIZER;

static void *scsi_rl_thread(void *arg) {
    (void)arg;
    CFRunLoopRef rl = CFRunLoopGetCurrent();
    CFRunLoopSourceContext ctx = {0};
    CFRunLoopSourceRef keep = CFRunLoopSourceCreate(NULL, 0, &ctx);
    CFRunLoopAddSource(rl, keep, kCFRunLoopDefaultMode);
    pthread_mutex_lock(&g_slock);
    g_scsi_rl = rl;
    pthread_cond_broadcast(&g_rl_cond);
    pthread_mutex_unlock(&g_slock);
    CFRunLoopRun();
    return NULL;
}

static CFRunLoopRef scsi_native_rl(void) {
    pthread_mutex_lock(&g_slock);
    if (!g_scsi_rl) {
        pthread_t th;
        pthread_create(&th, NULL, scsi_rl_thread, NULL);
        pthread_detach(th);
        while (!g_scsi_rl) pthread_cond_wait(&g_rl_cond, &g_slock);
    }
    CFRunLoopRef rl = g_scsi_rl;
    pthread_mutex_unlock(&g_slock);
    return rl;
}

static ga_t scsi_vtable(int kind);

static int sslot_new(int kind, void *n) {
    int i;
    pthread_mutex_lock(&g_slock);
    for (i = 1; i < SNOBJ; i++) {
        if (!g_sobjs[i].kind) {
            memset(&g_sobjs[i], 0, sizeof g_sobjs[i]);
            g_sobjs[i].kind = kind;
            g_sobjs[i].n = n;
            g_sobjs[i].refs = 1;
            g_sobjs[i].pfd[0] = g_sobjs[i].pfd[1] = -1;
            break;
        }
    }
    pthread_mutex_unlock(&g_slock);
    return i < SNOBJ ? i : 0;
}

static u32 sobj_new(int kind, void *n) {
    int i = sslot_new(kind, n);
    u32 g;
    if (!i) return 0;
    if (!(g = (u32)mem_alloc(0, 16, MEM_LOW))) {
        pthread_mutex_lock(&g_slock);
        g_sobjs[i].kind = 0;
        pthread_mutex_unlock(&g_slock);
        return 0;
    }
    stp(g, scsi_vtable(kind));
    st32(g + WSZ, SMAGIC | (u32)(i & 0xff));
    st32(g + WSZ + 4, (u32)i);
    g_sobjs[i].g = g;
    return g;
}

static int s_is_ours(ga_t g) {
    return g && mem_mapped(g, WSZ + 8) && (ld32(g + WSZ) & 0xffffff00u) == SMAGIC;
}

static int sslot_any(ga_t g) {
    u32 i;
    if (!s_is_ours(g)) return 0;
    i = ld32(g + WSZ + 4);
    return (i > 0 && i < SNOBJ && g_sobjs[i].kind && g_sobjs[i].g == g) ? (int)i : 0;
}

static int sslot_of(ga_t g, int kind) {
    int i = sslot_any(g);
    return (i && g_sobjs[i].kind == kind) ? i : 0;
}

#define SMMC(i) ((MMCDeviceInterface **)g_sobjs[i].n)
#define SDEV(i) ((SCSITaskDeviceInterface **)g_sobjs[i].n)
#define STASK(i) ((SCSITaskInterface **)g_sobjs[i].n)
#define SRET(v) (c->gpr[3] = (u32)(v))
#define SRET64(v)                    \
    do {                             \
        u64 _v = (u64)(v);           \
        if (WSZ == 8) {              \
            c->gpr[3] = (reg_t)_v;   \
            break;                   \
        }                            \
        c->gpr[3] = (u32)(_v >> 32); \
        c->gpr[4] = (u32)_v;         \
    } while (0)
#define SARG(k) ((k) < 8 ? c->gpr[3 + (k)] : ldp(ga_of(c->gpr[1]) + WSZ * (6 + (u32)(k))))
#define SGPTR(g, sz) ((g) && (!(sz) || mem_mapped((g), (sz))) ? GPTR(g) : NULL)

static CFUUIDBytes siid_arg(cpu_t *c) {
    CFUUIDBytes b;
    u32 w[4];
    int k;
    /* (64-bit: r4, r5) */
    for (k = 0; k < 4; k++) w[k] = WSZ == 8 ? (u32)((u64)c->gpr[4 + k / 2] >> (k & 1 ? 0 : 32)) : c->gpr[4 + k];
    for (k = 0; k < 16; k++) ((UInt8 *)&b)[k] = (UInt8)(w[k / 4] >> (24 - 8 * (k % 4)));
    return b;
}

/* ---- IUnknown ---- */
static void sf_addref(cpu_t *c) {
    int i = sslot_any(ga_of(SARG(0)));
    int r = 0;
    if (i) {
        pthread_mutex_lock(&g_slock);
        r = ++g_sobjs[i].refs;
        pthread_mutex_unlock(&g_slock);
    }
    SRET(r);
}

static void sdev_close_pipe(int i) {
    if (g_sobjs[i].pfd[0] >= 0) {
        close(g_sobjs[i].pfd[0]);
        g_sobjs[i].pfd[0] = -1;
    }
    if (g_sobjs[i].pfd[1] >= 0) {
        close(g_sobjs[i].pfd[1]);
        g_sobjs[i].pfd[1] = -1;
    }
}

static void sd_rem_rl(cpu_t *c);

/* Release: the last one frees the native object, its callback dispatcher and its slot. */
static void sf_release(cpu_t *c) {
    int i = sslot_any(ga_of(SARG(0)));
    int r;
    if (!i) {
        SRET(0);
        return;
    }
    /* (its callback dispatcher was left in the run loop) */
    if (g_sobjs[i].refs == 1 && g_sobjs[i].g_cffd) sd_rem_rl(c);
    pthread_mutex_lock(&g_slock);
    r = --g_sobjs[i].refs;
    if (r > 0) {
        pthread_mutex_unlock(&g_slock);
        SRET(r);
        return;
    }
    int kind = g_sobjs[i].kind;
    void *n = g_sobjs[i].n;
    u32 g = g_sobjs[i].g;
    sdev_close_pipe(i);
    g_sobjs[i].kind = 0;
    pthread_mutex_unlock(&g_slock);
    if (kind == SK_PLUG)
        IODestroyPlugInInterface((IOCFPlugInInterface **)n);
    else if (n)
        (*(IUnknownVTbl **)n)->Release(n);
    st32(g + WSZ, 0);
    mem_free(g, 16);
    SRET(0);
}

/* QueryInterface: the interfaces for SCSI tasks and MMC (disc) devices. */
static void sf_qi(cpu_t *c) {
    int i = sslot_any(ga_of(SARG(0)));
    ga_t out = ga_of(c->gpr[O64(8, 6)]);
    CFUUIDBytes iid = siid_arg(c);
    CFUUIDRef u = CFUUIDCreateFromUUIDBytes(NULL, iid);
    IUnknownVTbl **n = i ? (IUnknownVTbl **)g_sobjs[i].n : NULL;
    void *r = NULL;
    HRESULT h = E_NOINTERFACE;
    u32 g = 0;
    if (!i || !n) {
        SRET(E_INVALIDARG);
        CFRelease(u);
        return;
    }
    if (CFEqual(u, IUnknownUUID) || (g_sobjs[i].kind == SK_PLUG && CFEqual(u, kIOCFPlugInInterfaceID))) {
        pthread_mutex_lock(&g_slock);
        g_sobjs[i].refs++;
        pthread_mutex_unlock(&g_slock);
        g = g_sobjs[i].g;
        h = S_OK;
    } else if (CFEqual(u, kIOMMCDeviceInterfaceID)) {
        h = (*n)->QueryInterface(n, CFUUIDGetUUIDBytes(kIOMMCDeviceInterfaceID), &r);
        if (h == S_OK && r && !(g = sobj_new(SK_MMC, r))) {
            (*(IUnknownVTbl **)r)->Release(r);
            h = E_OUTOFMEMORY;
        }
    } else if (CFEqual(u, kIOSCSITaskDeviceInterfaceID)) {
        h = (*n)->QueryInterface(n, CFUUIDGetUUIDBytes(kIOSCSITaskDeviceInterfaceID), &r);
        if (h == S_OK && r && !(g = sobj_new(SK_DEV, r))) {
            (*(IUnknownVTbl **)r)->Release(r);
            h = E_OUTOFMEMORY;
        }
    } else if (CFEqual(u, kIOSCSITaskInterfaceID) && g_sobjs[i].kind == SK_TASK) {
        pthread_mutex_lock(&g_slock);
        g_sobjs[i].refs++;
        pthread_mutex_unlock(&g_slock);
        g = g_sobjs[i].g;
        h = S_OK;
    }
    if (out && mem_mapped(out, WSZ)) stp(out, g);
    SLOG("[scsi] QueryInterface(kind=%d) -> %#x, %08x\n", g_sobjs[i].kind, (unsigned)h, g);
    CFRelease(u);
    SRET(h);
}

/* ---- MMCDeviceInterface ---- */
#define MMC_PROLOG()                   \
    int i = sslot_of(SARG(0), SK_MMC); \
    if (!i) {                          \
        SRET(kIOReturnBadArgument);    \
        return;                        \
    }
#define ST_OUT(g, st)                                        \
    do {                                                     \
        if ((g) && mem_mapped((g), 4)) st32((g), (u32)(st)); \
    } while (0)

static void sm_inquiry(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    ga_t sz = ga_of(SARG(2));
    IOReturn r = (*SMMC(i))->Inquiry(SMMC(i), SGPTR(SARG(1), sz), sz, &st, SGPTR(SARG(4), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(3), st);
    SRET(r);
}

static void sm_tur(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    IOReturn r = (*SMMC(i))->TestUnitReady(SMMC(i), &st, SGPTR(SARG(2), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(1), st);
    SRET(r);
}

static void sm_getperf(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(7);
    IOReturn r = (*SMMC(i))->GetPerformance(SMMC(i), (u8)SARG(1), (u8)SARG(2), (u8)SARG(3), SARG(4), (u16)SARG(5),
        SGPTR(SARG(6), bsz), bsz, &st, SGPTR(SARG(9), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(8), st);
    SRET(r);
}

static void sm_getcfg(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(4);
    IOReturn r = (*SMMC(i))->GetConfiguration(
        SMMC(i), (u8)SARG(1), (u16)SARG(2), SGPTR(SARG(3), bsz), bsz, &st, SGPTR(SARG(6), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(5), st);
    SRET(r);
}

static void sm_modesense10(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(6);
    IOReturn r = (*SMMC(i))->ModeSense10(SMMC(i), (u8)SARG(1), (u8)SARG(2), (u8)SARG(3), (u8)SARG(4),
        SGPTR(SARG(5), bsz), bsz, &st, SGPTR(SARG(8), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(7), st);
    SRET(r);
}

static void sm_setwriteparams(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u8 bsz = (u8)SARG(2);
    IOReturn r = (*SMMC(i))->SetWriteParametersModePage(
        SMMC(i), SGPTR(SARG(1), bsz), bsz, &st, SGPTR(SARG(4), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(3), st);
    SRET(r);
}

static void sm_gettray(cpu_t *c) {
    MMC_PROLOG();
    UInt8 ts = 0;
    IOReturn r = (*SMMC(i))->GetTrayState(SMMC(i), &ts);
    if (SARG(1) && mem_mapped(SARG(1), 1)) st8(SARG(1), ts);
    SRET(r);
}

static void sm_settray(cpu_t *c) {
    MMC_PROLOG();
    SRET((*SMMC(i))->SetTrayState(SMMC(i), (UInt8)SARG(1)));
}

static void sm_readtoc(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(5);
    IOReturn r = (*SMMC(i))->ReadTableOfContents(SMMC(i), (u8)SARG(1), (u8)SARG(2), (u8)SARG(3), SGPTR(SARG(4), bsz),
        bsz, &st, SGPTR(SARG(7), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(6), st);
    SRET(r);
}

static void sm_readdiscinfo(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(2);
    IOReturn r = (*SMMC(i))->ReadDiscInformation(
        SMMC(i), SGPTR(SARG(1), bsz), bsz, &st, SGPTR(SARG(4), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(3), st);
    SRET(r);
}

static void sm_readtrackinfo(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(4);
    IOReturn r = (*SMMC(i))->ReadTrackInformation(
        SMMC(i), (u8)SARG(1), SARG(2), SGPTR(SARG(3), bsz), bsz, &st, SGPTR(SARG(6), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(5), st);
    SRET(r);
}

static void sm_readdvdstruct(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(5);
    IOReturn r = (*SMMC(i))->ReadDVDStructure(SMMC(i), SARG(1), (u8)SARG(2), (u8)SARG(3), SGPTR(SARG(4), bsz), bsz, &st,
        SGPTR(SARG(7), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(6), st);
    SRET(r);
}

static void sm_getscsidev(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_MMC);
    if (!i) {
        SRET(0);
        return;
    }
    SCSITaskDeviceInterface **d = (*SMMC(i))->GetSCSITaskDeviceInterface(SMMC(i));
    u32 g = d ? sobj_new(SK_DEV, d) : 0;
    SLOG("[scsi] GetSCSITaskDeviceInterface -> %08x\n", g);
    SRET(g);
}

static void sm_getperfv2(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(6);
    IOReturn r = (*SMMC(i))->GetPerformanceV2(SMMC(i), (u8)SARG(1), SARG(2), (u16)SARG(3), (u8)SARG(4),
        SGPTR(SARG(5), bsz), bsz, &st, SGPTR(SARG(8), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(7), st);
    SRET(r);
}

static void sm_setcdspeed(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    IOReturn r =
        (*SMMC(i))->SetCDSpeed(SMMC(i), (u16)SARG(1), (u16)SARG(2), &st, SGPTR(SARG(4), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(3), st);
    SRET(r);
}

static void sm_readfmtcap(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(2);
    IOReturn r = (*SMMC(i))->ReadFormatCapacities(
        SMMC(i), SGPTR(SARG(1), bsz), bsz, &st, SGPTR(SARG(4), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(3), st);
    SRET(r);
}

static void sm_readdiscstruct(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(6);
    IOReturn r = (*SMMC(i))->ReadDiscStructure(SMMC(i), (u8)SARG(1), SARG(2), (u8)SARG(3), (u8)SARG(4),
        SGPTR(SARG(5), bsz), bsz, &st, SGPTR(SARG(8), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(7), st);
    SRET(r);
}

static void sm_readdiscinfov2(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(3);
    IOReturn r = (*SMMC(i))->ReadDiscInformationV2(
        SMMC(i), (u8)SARG(1), SGPTR(SARG(2), bsz), bsz, &st, SGPTR(SARG(5), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(4), st);
    SRET(r);
}

static void sm_readtrackinfov2(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(5);
    IOReturn r = (*SMMC(i))->ReadTrackInformationV2(SMMC(i), (u8)SARG(1), (u8)SARG(2), SARG(3), SGPTR(SARG(4), bsz),
        bsz, &st, SGPTR(SARG(7), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(6), st);
    SRET(r);
}

static void sm_setstreaming(cpu_t *c) {
    MMC_PROLOG();
    SCSITaskStatus st = 0;
    u16 bsz = (u16)SARG(3);
    IOReturn r = (*SMMC(i))->SetStreaming(
        SMMC(i), (u8)SARG(1), SGPTR(SARG(2), bsz), bsz, &st, SGPTR(SARG(5), sizeof(SCSI_Sense_Data)));
    ST_OUT(SARG(4), st);
    SRET(r);
}

/* ---- SCSITaskDeviceInterface ---- */
static void scsi_fd_cb(cpu_t *c) {
    ga_t cffd = ga_of(SARG(0));
    int i = (int)SARG(2);
    static u32 fen;
    if (!fen) fen = guest_sym("CoreFoundation", "_CFFileDescriptorEnableCallBacks");
    if (i <= 0 || i >= SNOBJ || g_sobjs[i].kind != SK_DEV) return;
    char buf[64];
    while (g_sobjs[i].pfd[0] >= 0 && read(g_sobjs[i].pfd[0], buf, sizeof buf) > 0) {}
    if (fen && cffd) {
        ga_t a[2] = {cffd, 1 /* kCFFileDescriptorReadCallBack */};
        guest_call(c, fen, 2, a);
    }
    for (;;) {
        scomp_t item;
        pthread_mutex_lock(&g_slock);
        if (g_sobjs[i].c_head == g_sobjs[i].c_tail) {
            pthread_mutex_unlock(&g_slock);
            break;
        }
        item = g_sobjs[i].comp[g_sobjs[i].c_head];
        g_sobjs[i].c_head = (g_sobjs[i].c_head + 1) % SCOMP_MAX;
        pthread_mutex_unlock(&g_slock);
        if (item.cb) {
            ga_t a[5] = {(u32)item.resp, (u32)item.status, ga_of((item.count >> 32)), ga_of(item.count), item.refcon};
            if (WSZ == 8) {
                reg_t r[4] = {a[0], a[1], (reg_t)item.count, g2r(item.refcon)};
                guest_callr(c, item.cb, 4, r);
            } else
                guest_call(c, item.cb, 5, a);
        }
    }
}

static void sd_is_excl(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    SRET(i ? (*SDEV(i))->IsExclusiveAccessAvailable(SDEV(i)) : 0);
}

/* AddCallbackDispatcherToRunLoop: the native one goes on a run loop of ours; finished tasks reach the guest's run
   loop through a pipe. */
static void sd_add_rl(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    ga_t grl = ga_of(SARG(1));
    if (!i) {
        SRET(kIOReturnBadArgument);
        return;
    }
    IOReturn r = (*SDEV(i))->AddCallbackDispatcherToRunLoop(SDEV(i), scsi_native_rl());
    if (!r && grl && g_sobjs[i].pfd[0] < 0) {
        if (pipe(g_sobjs[i].pfd) == 0) {
            fcntl(g_sobjs[i].pfd[0], F_SETFL, O_NONBLOCK);
            fcntl(g_sobjs[i].pfd[1], F_SETFL, O_NONBLOCK);
            static u32 fmk, fsrc, fadd, fen, fcb, fcm;
            if (!fmk) fmk = guest_sym("CoreFoundation", "_CFFileDescriptorCreate");
            if (!fsrc) fsrc = guest_sym("CoreFoundation", "_CFFileDescriptorCreateRunLoopSource");
            if (!fadd) fadd = guest_sym("CoreFoundation", "_CFRunLoopAddSource");
            if (!fen) fen = guest_sym("CoreFoundation", "_CFFileDescriptorEnableCallBacks");
            if (!fcm) fcm = guest_sym("CoreFoundation", "_kCFRunLoopCommonModes");
            if (!fcb) fcb = guest_hostfn(scsi_fd_cb);
            if (fmk && fsrc && fadd && fen && fcm && fcb) {
                u32 m = guest_scratch_mark(), ctx = guest_scratch(5 * WSZ);
                memset(GPTR(ctx), 0, 5 * WSZ);
                stp(ctx + WSZ, (u32)i);
                ga_t a5[5] = {0, (u32)g_sobjs[i].pfd[0], 0, fcb, ctx};
                ga_t cffd = guest_call(c, fmk, 5, a5);
                guest_scratch_release(m);
                if (cffd) {
                    ga_t a3[3] = {0, cffd, 0};
                    ga_t src = guest_call(c, fsrc, 3, a3);
                    if (src) {
                        ga_t am[3] = {grl, src, ldp(fcm)};
                        guest_call(c, fadd, 3, am);
                        ga_t ae[2] = {cffd, 1};
                        guest_call(c, fen, 2, ae);
                        g_sobjs[i].g_rl = grl;
                        g_sobjs[i].g_cffd = cffd;
                        g_sobjs[i].g_src = src;
                    }
                }
            }
        }
    }
    SLOG("[scsi] AddCallbackDispatcherToRunLoop(rl=%08llx) -> %#x\n", (u64)grl, (unsigned)r);
    SRET(r);
}

static void sd_rem_rl(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    if (!i) return;
    (*SDEV(i))->RemoveCallbackDispatcherFromRunLoop(SDEV(i));
    if (g_sobjs[i].g_cffd) {
        static u32 finv, frel;
        if (!finv) finv = guest_sym("CoreFoundation", "_CFFileDescriptorInvalidate");
        if (!frel) frel = guest_sym("CoreFoundation", "_CFRelease");
        if (finv) {
            ga_t a[1] = {g_sobjs[i].g_cffd};
            guest_call(c, finv, 1, a);
        }
        if (frel) {
            if (g_sobjs[i].g_src) {
                ga_t a[1] = {g_sobjs[i].g_src};
                guest_call(c, frel, 1, a);
            }
            ga_t a[1] = {g_sobjs[i].g_cffd};
            guest_call(c, frel, 1, a);
        }
        g_sobjs[i].g_rl = g_sobjs[i].g_cffd = g_sobjs[i].g_src = 0;
    }
    sdev_close_pipe(i);
}

static void sd_obtain(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    IOReturn r = i ? (*SDEV(i))->ObtainExclusiveAccess(SDEV(i)) : kIOReturnBadArgument;
    SLOG("[scsi] ObtainExclusiveAccess -> %#x\n", (unsigned)r);
    SRET(r);
}

static void sd_release(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    IOReturn r = i ? (*SDEV(i))->ReleaseExclusiveAccess(SDEV(i)) : kIOReturnBadArgument;
    SLOG("[scsi] ReleaseExclusiveAccess -> %#x\n", (unsigned)r);
    SRET(r);
}

static void sd_createtask(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_DEV);
    if (!i) {
        SRET(0);
        return;
    }
    SCSITaskInterface **t = (*SDEV(i))->CreateSCSITask(SDEV(i));
    u32 g = t ? sobj_new(SK_TASK, t) : 0;
    if (g) g_sobjs[sslot_any(g)].dev_slot = i;
    SRET(g);
}

/* ---- SCSITaskInterface ---- */
#define TASK_PROLOG()                   \
    int i = sslot_of(SARG(0), SK_TASK); \
    if (!i) {                           \
        SRET(kIOReturnBadArgument);     \
        return;                         \
    }

static void st_isactive(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_TASK);
    SRET(i ? (*STASK(i))->IsTaskActive(STASK(i)) : 0);
}

static void st_setattr(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->SetTaskAttribute(STASK(i), (SCSITaskAttribute)SARG(1)));
}

static void st_getattr(cpu_t *c) {
    TASK_PROLOG();
    SCSITaskAttribute a = 0;
    IOReturn r = (*STASK(i))->GetTaskAttribute(STASK(i), &a);
    if (SARG(1) && mem_mapped(SARG(1), 4)) st32(SARG(1), (u32)a);
    SRET(r);
}

static void st_setcdb(cpu_t *c) {
    TASK_PROLOG();
    u8 sz = (u8)SARG(2);
    SRET((*STASK(i))->SetCommandDescriptorBlock(STASK(i), SGPTR(SARG(1), sz), sz));
}

static void st_getcdbsz(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_TASK);
    SRET(i ? (*STASK(i))->GetCommandDescriptorBlockSize(STASK(i)) : 0);
}

static void st_getcdb(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->GetCommandDescriptorBlock(STASK(i), SGPTR(SARG(1), 16)));
}

static void st_setsg(cpu_t *c) {
    /* (task, sgList, sgEntries, UInt64 transferCount [r6:r7], transferDirection [r8]) */
    TASK_PROLOG();
    ga_t gsg = ga_of(SARG(1));
    u8 n = (u8)SARG(2);
    u64 total = WSZ == 8 ? (u64)c->gpr[6] : ((u64)SARG(3) << 32) | (u64)SARG(4); /* (64-bit: one register) */
    u8 dir = (u8)SARG(O64(5, 4));
    /* n is u8 (0..255), always < SSG_MAX (256) */
    if (n && gsg && mem_mapped(gsg, (u32)n * 2 * WSZ)) {
        for (u8 k = 0; k < n; k++) {
            ga_t ga = ldp(gsg + (u32)k * 2 * WSZ);
            u32 gl = (u32)ldl(gsg + (u32)k * 2 * WSZ + WSZ);
            g_sobjs[i].sg[k].address = ga ? (mach_vm_address_t)(uintptr_t)GPTR(ga) : 0;
            g_sobjs[i].sg[k].length = (mach_vm_size_t)gl;
        }
    }
    SRET((*STASK(i))->SetScatterGatherEntries(STASK(i), n ? g_sobjs[i].sg : NULL, n, total, dir));
}

static void st_settimeout(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->SetTimeoutDuration(STASK(i), SARG(1)));
}

static void st_gettimeout(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_TASK);
    SRET(i ? (*STASK(i))->GetTimeoutDuration(STASK(i)) : 0);
}

static void scsi_native_comp(SCSIServiceResponse resp, SCSITaskStatus status, UInt64 count, void *refcon) {
    int i = (int)(intptr_t)refcon;
    pthread_mutex_lock(&g_slock);
    if (i > 0 && i < SNOBJ && g_sobjs[i].kind == SK_TASK) {
        int d = g_sobjs[i].dev_slot;
        u32 cb = g_sobjs[i].cb, rc = g_sobjs[i].refcon;
        if (d > 0 && d < SNOBJ && g_sobjs[d].kind == SK_DEV && cb) {
            int nxt = (g_sobjs[d].c_tail + 1) % SCOMP_MAX;
            if (nxt != g_sobjs[d].c_head) {
                g_sobjs[d].comp[g_sobjs[d].c_tail] = (scomp_t){cb, rc, resp, status, count};
                g_sobjs[d].c_tail = nxt;
            }
            int wfd = g_sobjs[d].pfd[1];
            pthread_mutex_unlock(&g_slock);
            if (wfd >= 0) {
                char b = 1;
                (void)write(wfd, &b, 1);
            }
            return;
        }
    }
    pthread_mutex_unlock(&g_slock);
}

static void st_setcb(cpu_t *c) {
    TASK_PROLOG();
    g_sobjs[i].cb = SARG(1);
    g_sobjs[i].refcon = SARG(2);
    SRET(
        (*STASK(i))->SetTaskCompletionCallback(STASK(i), g_sobjs[i].cb ? scsi_native_comp : NULL, (void *)(intptr_t)i));
}

static void st_execasync(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->ExecuteTaskAsync(STASK(i)));
}

static void st_execsync(cpu_t *c) {
    TASK_PROLOG();
    SCSITaskStatus st = 0;
    UInt64 cnt = 0;
    IOReturn r = (*STASK(i))->ExecuteTaskSync(STASK(i), SGPTR(SARG(1), sizeof(SCSI_Sense_Data)), &st, &cnt);
    ST_OUT(SARG(2), st);
    if (SARG(3) && mem_mapped(SARG(3), 8)) {
        st32(SARG(3), (u32)(cnt >> 32));
        st32(SARG(3) + 4, (u32)cnt);
    }
    SRET(r);
}

static void st_abort(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->AbortTask(STASK(i)));
}

static void st_getresp(cpu_t *c) {
    TASK_PROLOG();
    SCSIServiceResponse sr = 0;
    IOReturn r = (*STASK(i))->GetSCSIServiceResponse(STASK(i), &sr);
    if (SARG(1) && mem_mapped(SARG(1), 4)) st32(SARG(1), (u32)sr);
    SRET(r);
}

static void st_getstate(cpu_t *c) {
    TASK_PROLOG();
    SCSITaskState ts = 0;
    IOReturn r = (*STASK(i))->GetTaskState(STASK(i), &ts);
    if (SARG(1) && mem_mapped(SARG(1), 4)) st32(SARG(1), (u32)ts);
    SRET(r);
}

static void st_getstatus(cpu_t *c) {
    TASK_PROLOG();
    SCSITaskStatus ts = 0;
    IOReturn r = (*STASK(i))->GetTaskStatus(STASK(i), &ts);
    if (SARG(1) && mem_mapped(SARG(1), 4)) st32(SARG(1), (u32)ts);
    SRET(r);
}

static void st_getrealized(cpu_t *c) {
    int i = sslot_of(ga_of(SARG(0)), SK_TASK);
    SRET64(i ? (*STASK(i))->GetRealizedDataTransferCount(STASK(i)) : 0);
}

static void st_getsense(cpu_t *c) {
    TASK_PROLOG();
    SRET((*STASK(i))->GetAutoSenseData(STASK(i), SGPTR(SARG(1), sizeof(SCSI_Sense_Data))));
}

static void st_setsensebuf(cpu_t *c) {
    TASK_PROLOG();
    u8 len = (u8)SARG(2);
    SRET((*STASK(i))->SetAutoSenseDataBuffer(STASK(i), SGPTR(SARG(1), len), len));
}

static void st_reset(cpu_t *c) {
    TASK_PROLOG();
    g_sobjs[i].cb = 0;
    g_sobjs[i].refcon = 0;
    SRET((*STASK(i))->ResetForNewTask(STASK(i)));
}

/* ---- Vtables ---- */
static ga_t scsi_vtable(int kind) {
    static ga_t vt[5];
    if (vt[kind]) return vt[kind];
    void (*plug_fns[8])(cpu_t *) = {0, sf_qi, sf_addref, sf_release, 0, 0, 0, 0};
    void (*mmc_fns[25])(cpu_t *) = {0, sf_qi, sf_addref, sf_release, 0, sm_inquiry, sm_tur, sm_getperf, sm_getcfg,
        sm_modesense10, sm_setwriteparams, sm_gettray, sm_settray, sm_readtoc, sm_readdiscinfo, sm_readtrackinfo,
        sm_readdvdstruct, sm_getscsidev, sm_getperfv2, sm_setcdspeed, sm_readfmtcap, sm_readdiscstruct,
        sm_readdiscinfov2, sm_readtrackinfov2, sm_setstreaming};
    void (*dev_fns[11])(cpu_t *) = {
        0, sf_qi, sf_addref, sf_release, 0, sd_is_excl, sd_add_rl, sd_rem_rl, sd_obtain, sd_release, sd_createtask};
    void (*task_fns[25])(cpu_t *) = {0, sf_qi, sf_addref, sf_release, 0, st_isactive, st_setattr, st_getattr, st_setcdb,
        st_getcdbsz, st_getcdb, st_setsg, st_settimeout, st_gettimeout, st_setcb, st_execasync, st_execsync, st_abort,
        st_getresp, st_getstate, st_getstatus, st_getrealized, st_getsense, st_setsensebuf, st_reset};
    void (**fns)(cpu_t *) = plug_fns;
    int n = 8;
    if (kind == SK_MMC) {
        fns = mmc_fns;
        n = 25;
    }
    if (kind == SK_DEV) {
        fns = dev_fns;
        n = 11;
    }
    if (kind == SK_TASK) {
        fns = task_fns;
        n = 25;
    }
    ga_t g = mem_alloc(0, (u32)n * WSZ, MEM_ANYWHERE);
    for (int k = 0; k < n; k++) stp(g + (u32)k * WSZ, fns[k] ? guest_hostfn(fns[k]) : 0);
    if (kind != SK_PLUG) st32(g + 4 * WSZ, (1u << 16) | 0u); /* version=1, revision=0 */
    vt[kind] = g;
    return g;
}

/* ---- Entry points called from hidold.c IOCreatePlugInInterfaceForService / IODestroyPlugInInterface ---- */
static int suuid_is(cpu_t *c, ga_t gu, CFUUIDRef want) {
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

/* IOCreatePlugInInterfaceForService for a disc drive (MMC or SCSI task user client). 1: handled. */
int scsi_try_createplugin(cpu_t *c) {
    if (!scsi_on()) return 0;
    CFUUIDRef pt = NULL;
    if (suuid_is(c, ga_of(c->gpr[4]), kIOMMCDeviceUserClientTypeID))
        pt = kIOMMCDeviceUserClientTypeID;
    else if (suuid_is(c, ga_of(c->gpr[4]), kIOSCSITaskDeviceUserClientTypeID))
        pt = kIOSCSITaskDeviceUserClientTypeID;
    else
        return 0;
    io_service_t s = c->gpr[3];
    ga_t out = ga_of(c->gpr[6]), score = ga_of(c->gpr[7]);
    u32 g;
    IOCFPlugInInterface **p = NULL;
    SInt32 sc = 0;
    IOReturn r;
    if (!suuid_is(c, ga_of(c->gpr[5]), kIOCFPlugInInterfaceID)) {
        hook_skip(kIOReturnUnsupported);
        return 1;
    }
    r = IOCreatePlugInInterfaceForService(s, pt, kIOCFPlugInInterfaceID, &p, &sc);
    SLOG("[scsi] IOCreatePlugInInterfaceForService(%#x) -> %#x\n", s, (unsigned)r);
    if (r || !p) {
        if (out && mem_mapped(out, WSZ)) stp(out, 0);
        hook_skip(r ? (u32)r : kIOReturnError);
        return 1;
    }
    if (!(g = sobj_new(SK_PLUG, p))) {
        IODestroyPlugInInterface(p);
        hook_skip(kIOReturnNoMemory);
        return 1;
    }
    if (out && mem_mapped(out, WSZ)) stp(out, g);
    if (score && mem_mapped(score, 4)) st32(score, (u32)sc);
    hook_skip(kIOReturnSuccess);
    return 1;
}

int scsi_try_destroyplugin(cpu_t *c) {
    if (!sslot_of(ga_of(c->gpr[3]), SK_PLUG)) return 0;
    sf_release(c);
    hook_skip(kIOReturnSuccess);
    return 1;
}
