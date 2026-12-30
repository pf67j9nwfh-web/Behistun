/* The Classic subsystem TBE shim: makes TruBlueEnvironment, the program that runs Mac OS 9 ("TBE" below), work on
   systems other than the Mac OS X 10.4 it was made for: Mac OS X 10.5, and Behistun's userland on today's macOS.
   Loaded through an LC_LOAD_DYLIB command that classic/app/tbepatch.c adds to TruBlueEnvironment. It stands in for
   functions TBE calls (DYLD_INTERPOSE: cl_X in place of X) and draws, moves and orders Mac OS 9's windows itself.

   Names: cl_ for everything of this file, then often the part it belongs to:
     cl_queue_  the events for TBE                cl_menuhold_  the screen held between two menus
     cl_outline_  outlines drawn while dragging   cl_ovl  overlays (Mac OS X windows over Mac OS 9's)
     cl_dm_, cl_vd_  display modes, depths      cid, wid, sid  a window server connection, window, surface */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <Carbon/Carbon.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <pthread.h>
#include <mach/mach_time.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/time.h>

/* ---- settings: environment (only when run by root), then /Library/Behistun/classic.conf (KEY=VALUE lines) ---- */
#include <dlfcn.h>
#include <dirent.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/getsect.h>
#include <stdarg.h>
#include <syslog.h>
#include <mach/ppc/thread_status.h>
#include <sys/mount.h>
#include <sys/attr.h>
#include <sys/types.h>
#include <IOKit/IOKitLib.h>
#include <sys/mman.h>
#include <servers/bootstrap.h>
#include <CoreAudio/CoreAudio.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <SystemConfiguration/SystemConfiguration.h>
/* TruBlueEnvironment is setuid root, so files whose name a user can choose or predict (the log, the control files in
   /tmp, the Apple Event relay's files) are opened as that user: settid(2) changes this thread's identity only. */
#ifndef SYS_settid
#define SYS_settid 285
#endif
static void cl_as_user(void) {
    if (getuid()) syscall(SYS_settid, getuid(), getgid());
}

/* back to root, from cl_as_user (-101: KAUTH_UID_NONE) */
static void cl_as_root(void) {
    if (getuid()) syscall(SYS_settid, (uid_t)-101, (gid_t)-101);
}

static char cfg_buf[4096];

static double cl_now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

/* when a display last changed its mode: Mac OS 9 takes seconds to come to terms with it */
static volatile double cl_mode_time;
static volatile double cl_child_start; /* when the last Mac OS 9 application registered */

/* A setting of the shim: from the environment (only when run by root), or else from the settings file, read once.
   The value is in a static buffer: the next call overwrites it. NULL if there is none. */
static const char *cfg_get(const char *k) {
    static int loaded;
    const char *v = getuid() ? 0 : getenv(k); /* not from a user's environment: setuid */
    char *p;
    size_t kl = strlen(k);
    if (v) return v;
    if (!loaded) {
        FILE *f = fopen(
            getenv("CLASSIC_CONF") && getuid() == geteuid() ? getenv("CLASSIC_CONF") : "/Library/Behistun/classic.conf",
            "r");
        loaded = 1;
        if (f) {
            size_t n = fread(cfg_buf, 1, sizeof cfg_buf - 1, f);
            cfg_buf[n] = 0;
            fclose(f);
        }
    }
    for (p = cfg_buf; *p;) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        if (!strncmp(p, k, kl) && p[kl] == '=') {
            if (e) *e = '\n';
            {
                static char out[512];
                char *q = p + kl + 1;
                size_t n = e ? (size_t)(e - q) : strlen(q);
                if (n >= sizeof out) n = sizeof out - 1;
                memcpy(out, q, n);
                out[n] = 0;
                return out;
            }
        }
        if (e) {
            *e = '\n';
            p = e + 1;
        } else
            break;
    }
    return NULL;
}

/* ---- Import rebinding (works on 10.4 and 10.5, with or without DYLD_INSERT_LIBRARIES) ----
   Each DYLD_INTERPOSE(repl, orig) registers {"_orig", repl}; at load time classic_rebind() rewrites the main
   executable's (TruBlueEnvironment's) __la_symbol_ptr/__nl_symbol_ptr entries for "_orig" to point at repl.
   The shim's own calls to orig are bound separately and still reach the real function. */

struct cl_rebind {
    const char *name;
    void *repl;
};

#define DYLD_INTERPOSE(_repl, _orig)                          \
    __attribute__((used)) static struct cl_rebind _rb_##_orig \
        __attribute__((section("__DATA,__cl_rebind"))) = {"_" #_orig, (void *)&_repl};
/* PowerPC Macs with 10.4 have Classic already, and the Classic subsystem only adds to it: the Mac OS 9 Finder, more
   numbers of colours, and what goes with them. Everything else there stays Apple's: just these calls are hooked. */
static int cl_tiger(void);
/* The Classic subsystem draws Classic's windows itself (always, but on such a Mac it can be turned off) */
static int cl_own_gfx(void);
#define CL_TIGER_HOOKS                                                                                                                                                      \
    "_CPLAddPrinterToClassic _CFPreferencesCopyValue _CFPreferencesCopyAppValue _PBReadSync _CPSRegisterChild _CPSUnregisterChild _CPSSignalAppReady _CPSSetFrontProcess "  \
    "_CPSDequeueServiceReq _CPSCompleteServiceReq _CPSPBGetProcessInfo _CPSMarkChildWindow _aeCheckinApp _AESendMessage _AESendWithMach _CGSGetNextEventRecordFromMessage " \
    "_AudioDeviceStart _AudioDeviceStop _abort _CFBundleCopyResourceURLForLocalization _CFStringCreateWithCString _vm_deallocate _vm_allocate _vm_protect "
#define CL_TIGER_GFX                                                                                                                                                                \
    "_CGDisplaySwitchToMode _CGDisplayCapture _CGDisplayRelease _CGLSetFullScreen _CGLClearDrawable _CGLDestroyContext _CGLSetSurface _CGSSetClassicBufferingMode "                 \
    "_CGSSetClassicWindowFlushMode _CGSRegisterNotifyProc _CGSGetNumberOfDisplayModes _CGSNewRegionWithRect _CGSGetDisplayModeDescriptionOfLength _CGSGetCurrentDisplayMode "       \
    "_CGSConfigureDisplayMode _CGSConfigureDisplayOrigin _CGSCompleteDisplayConfiguration _CGSCancelDisplayConfiguration _CGSGetDisplayPixelEncoding _CGDisplayBitsPerPixel "       \
    "_CGDisplayCanSetPalette _CGPaletteCreateWithDisplay _CGSSetDisplayPalette _CGSFlushClassicShape _CGSDisplayCanHWFill _CGSDisplayCanHWCopy _CGSSetWindowTags _CGBlt_copyBytes " \
    "_CGSGetDisplayBaseAddress _CGSGetDisplayRowBytes _CGSGetDisplayDepth _CGSNewWindow _CGSSetWindowShape _CGSLockWindowVisibleRegion _CGSUnlockWindowVisibleRegion "              \
    "_CGSWindowVisibleRegionSeed _CGSGetWindowDirtyRegion _CGSClearWindowDirtyRegion _CGSOrderWindow _CGSSetWindowLevel "
/* only: 0 = all hooks, else just these imports (each name followed by a space) */
static int cl_rosetta(void);

/* Redirects the calls of one loaded image to the replacements in the __cl_rebind section, by writing over its
   symbol pointers. only: a list of names to limit it to, or NULL. */
static void classic_rebind_image(const struct mach_header *mh, intptr_t slide, const char *only) {
    const struct load_command *lc = (const struct load_command *)(mh + 1);
    const struct symtab_command *st = 0;
    const struct dysymtab_command *dy = 0;
    const struct segment_command *linkedit = 0, *segs[16];
    int nseg = 0;
    struct cl_rebind *rb;
    unsigned long rbsize = 0, nrb, i, j, done = 0;
    Dl_info di;
    if (!dladdr((void *)&classic_rebind_image, &di)) return;
    rb = (struct cl_rebind *)getsectdatafromheader(
        (const struct mach_header *)di.dli_fbase, "__DATA", "__cl_rebind", &rbsize);
    if (!rb) return;
    { /* getsectdatafromheader returns the section's vmaddr as linked; add the dylib's slide */
        const struct mach_header *sh = (const struct mach_header *)di.dli_fbase;
        uint32_t k;
        for (k = 0; k < _dyld_image_count(); k++)
            if (_dyld_get_image_header(k) == sh) {
                rb = (struct cl_rebind *)((char *)getsectdatafromheader(sh, "__DATA", "__cl_rebind", &rbsize) +
                                          _dyld_get_image_vmaddr_slide(k));
                break;
            }
    }
    nrb = rbsize / sizeof *rb;
    for (i = 0; i < mh->ncmds; i++, lc = (const struct load_command *)((const char *)lc + lc->cmdsize)) {
        if (lc->cmd == LC_SYMTAB)
            st = (const struct symtab_command *)lc;
        else if (lc->cmd == LC_DYSYMTAB)
            dy = (const struct dysymtab_command *)lc;
        else if (lc->cmd == LC_SEGMENT) {
            const struct segment_command *sc = (const struct segment_command *)lc;
            if (!strcmp(sc->segname, "__LINKEDIT"))
                linkedit = sc;
            else if (nseg < 16)
                segs[nseg++] = sc;
        }
    }
    if (!st || !dy || !linkedit) {
        fprintf(stderr, "[classic] rebind: no symtab\n");
        return;
    }
    {
        const char *base = (const char *)(linkedit->vmaddr + slide - linkedit->fileoff);
        const struct nlist *syms = (const struct nlist *)(base + st->symoff);
        const char *strs = base + st->stroff;
        const uint32_t *ind = (const uint32_t *)(base + dy->indirectsymoff);
        int s;
        for (s = 0; s < nseg; s++) {
            const struct section *sec = (const struct section *)(segs[s] + 1);
            for (j = 0; j < segs[s]->nsects; j++, sec++) {
                uint32_t type = sec->flags & SECTION_TYPE, k, n;
                void **ptrs;
                if (type != S_LAZY_SYMBOL_POINTERS && type != S_NON_LAZY_SYMBOL_POINTERS) continue;
                ptrs = (void **)(sec->addr + slide);
                n = sec->size / sizeof(void *);
                for (k = 0; k < n; k++) {
                    uint32_t si = ind[sec->reserved1 + k];
                    const char *nm;
                    unsigned long r;
                    if (si & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)) continue;
                    nm = strs + syms[si].n_un.n_strx;
                    /* rhost.c has it there */
                    if (!strcmp(nm, "_CPLAddPrinterToClassic") && dlsym(RTLD_DEFAULT, "classic_picture_diff")) continue;
                    if (only) {
                        char w[80];
                        snprintf(w, sizeof w, "%s ", nm);
                        if (!strstr(only, w)) continue;
                    }
                    for (r = 0; r < nrb; r++)
                        if (!strcmp(nm, rb[r].name)) {
                            ptrs[k] = rb[r].repl;
                            done++;
                        }
                }
            }
        }
    }
    fprintf(stderr, "[classic] rebind: %lu pointer(s) redirected for %lu hook(s)%s%s\n", done, nrb, only ? ", " : "",
        only ? only : "");
}

static void classic_rebind(void) {
    uint32_t i;
    /* on 10.4 inserted libraries come before the program */
    for (i = 0; i < _dyld_image_count() && _dyld_get_image_header(i)->filetype != MH_EXECUTE; i++);
    if (i == _dyld_image_count()) i = 0;
    if (cl_tiger()) {
        classic_rebind_image(_dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), CL_TIGER_HOOKS);
        if (cl_own_gfx())
            classic_rebind_image(_dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), CL_TIGER_GFX);
        return;
    }
    classic_rebind_image(_dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), 0);
    /* PrintCore (CPLAddPrinterToClassic, CPLSetDefaultPrinterInClassic) looks for LaserWriter 8 and its preferences
       with FindFolder(kClassicDomain), which 10.5 no longer knows, so no Mac OS X printer reached Mac OS 9 */
    for (i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "/PrintCore.framework/"))
            classic_rebind_image(
                _dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), "_FindFolder _FSFindFolder ");
}

extern OSStatus CPSSetNotifications(UInt32 mask);

static OSStatus my_CPSSetNotifications(UInt32 mask) {
    OSStatus e = CPSSetNotifications(mask);
    if (e)
        fprintf(stderr, "[classic] CPSSetNotifications(0x%lx) = %ld -> forcing noErr\n", (unsigned long)mask, (long)e);
    return noErr;
}
DYLD_INTERPOSE(my_CPSSetNotifications, CPSSetNotifications)

/* TBE's own errors (which of Classic's files it couldn't copy into the System Folder, and why) only went to the system
 * log */

static void cl_vsyslog(int pri, const char *fmt, va_list ap) {
    va_list b;
    size_t n = strlen(fmt);
    va_copy(b, ap);
    fprintf(stderr, "[TBE] ");
    vfprintf(stderr, fmt, b);
    va_end(b);
    if (!n || fmt[n - 1] != '\n') fputc('\n', stderr);
    vsyslog(pri, fmt, ap);
}
DYLD_INTERPOSE(cl_vsyslog, vsyslog)
static int cl_rosetta(void);
/* 10.4 on an Intel Mac refuses this; nothing that Classic needs depends on it */
extern OSStatus CPSRegisterWithServer(long kind);

static OSStatus cl_CPSRegisterWithServer(long kind) {
    OSStatus e = CPSRegisterWithServer(kind);
    if (e || cl_rosetta()) fprintf(stderr, "[classic] CPSRegisterWithServer(%ld) = %ld\n", kind, (long)e);
    return cl_rosetta() ? noErr : e;
}
DYLD_INTERPOSE(cl_CPSRegisterWithServer, CPSRegisterWithServer)

/* ---- Host PSN translation ----
   TBE and Mac OS 9 index their process tables with bits 16-24 of a PSN's low word: 10.4 hands out (n << 17) | 1, one
   even slot each. 10.5's look like 0x1f01f ((n << 12) | n), so a dozen processes shared slots 0-3 ("CPS PSN is already
   in use"), and when the front process sat in an odd one (n = 0x10-0x1f, 0x30-0x3f, ..., as at login) Mac OS 9 stopped
   at the end of startup. TBE and Mac OS 9 see a PSN of ours for each host process instead, translated back on the way
   out: (generation << 25) | (slot << 17) | 1, a slot being reused once its process is gone. (The number can't be
   computed from 10.5's, which only ever grows: after some 215 program launches since the Mac started, the front
   process's slot was past what Mac OS 9 can take and Classic hung at the end of its startup.) Our Mac OS 9 children
   have generation 0 and slots 0x20-0x7f; host processes slots 1-0x1f, then 0x80-0xbf. */
#define CL_HSLOTS 0xc0

static int cl_host_104(void) {
    static int v = -1;
    if (v < 0) {
        SInt32 g = 0;
        Gestalt(gestaltSystemVersion, &g);
        v = g < 0x1050 && cl_rosetta();
    }
    return v;
}

static struct {
    UInt32 host, mac;
    unsigned long used;
} cl_psn_slots[CL_HSLOTS];

static pthread_mutex_t cl_psn_slots_lock = PTHREAD_MUTEX_INITIALIZER;

/* The number Mac OS 9 gets for a Mac OS X process (low half of its PSN). TBE keeps processes in a table by bits 16
   to 31, which the numbers of newer systems don't fit: each gets a slot and a number in 10.4's form.
   cl_psn_to_host goes back. */
static UInt32 cl_psn_to_guest(UInt32 low) {
    static unsigned long tick;
    static UInt32 gen;
    UInt32 n = low >> 12, r;
    int i, pass, best = -1;
    if (!n) return low;
    /* ours. (10.6: 0x4245241, (n << 12) + n - a little) But 10.4 numbers its own that way too: on an Intel Mac those
     * need a translation */
    if ((low & 0x1ffff) == 1) {
        if (!cl_host_104()) return low;
        for (i = 1; i < CL_HSLOTS; i++)
            if (cl_psn_slots[i].mac == low) return low;
    }
    pthread_mutex_lock(&cl_psn_slots_lock);
    tick++;
    for (i = 1; i < CL_HSLOTS; i++)
        if (cl_psn_slots[i].host == low) {
            cl_psn_slots[i].used = tick;
            r = cl_psn_slots[i].mac;
            pthread_mutex_unlock(&cl_psn_slots_lock);
            return r;
        }
    /* a free slot; else the least recently used one of a process that is gone; else of any */
    for (pass = 0; pass < 3 && best < 0; pass++)
        for (i = 1; i < CL_HSLOTS; i++) {
            ProcessSerialNumber p = {0, 0};
            pid_t pid = 0;
            if (i == 0x20) i = 0x80;
            p.lowLongOfPSN = cl_psn_slots[i].host;
            if (pass == 0) {
                if (!cl_psn_slots[i].host) {
                    best = i;
                    break;
                }
                continue;
            }
            if (pass == 1 && GetProcessPID(&p, &pid) == noErr && pid > 0) continue;
            if (best < 0 || cl_psn_slots[i].used < cl_psn_slots[best].used) best = i;
        }
    /* 10.4's own numbers look the same: ours are from 0x80000001 on there, or Mac OS 9 goes in circles through the list
     * of programs when one is equal */
    if (++gen > 0x3f) gen = 1;
    cl_psn_slots[best].host = low;
    cl_psn_slots[best].used = tick;
    r = cl_psn_slots[best].mac = (cl_host_104() ? 0x80000000 : 0) | (gen << 25) | ((UInt32)best << 17) | 1;
    pthread_mutex_unlock(&cl_psn_slots_lock);
    return r;
}

static UInt32 cl_psn_to_host(UInt32 low) {
    int i = (low >> 17) & 0xff;
    return (low & 0x1ffff) == 1 && (low >> 25) && i < CL_HSLOTS && cl_psn_slots[i].mac == low ? cl_psn_slots[i].host
                                                                                              : low;
}

/* a call's PSN argument (a pointer, or 0), as the host wants it: points a at a translated copy */
#define CL_PSN_IN(a)                                                                       \
    ProcessSerialNumber a##_h;                                                             \
    if ((unsigned long)(a) > 0x1000) {                                                     \
        a##_h = *(const ProcessSerialNumber *)(a);                                         \
        if (!a##_h.highLongOfPSN) a##_h.lowLongOfPSN = cl_psn_to_host(a##_h.lowLongOfPSN); \
        a = (long)&a##_h;                                                                  \
    }

static void cl_psn_out(long a) {
    ProcessSerialNumber *p = (ProcessSerialNumber *)a;
    if ((unsigned long)a > 0x1000 && !p->highLongOfPSN) p->lowLongOfPSN = cl_psn_to_guest(p->lowLongOfPSN);
}

/* 10.4's process calls (CPS) ask 10.4's window server, which isn't there in Behistun's translator (1003); 10.6's asked
   Launch Services. There the Process Manager, which the translator answers, does their work: host_CPSx, in place of
   every CPSx that this file calls below. */
#define CL_CPS8 long a, long b, long c, long d, long e, long f, long g, long h
#define CL_CPS_REAL(fn)                                             \
    extern long fn(long, long, long, long, long, long, long, long); \
    if (!cl_host_104()) return fn(a, b, c, d, e, f, g, h);

/* parent (2), date (2), flavour, attributes, type, creator, pid */
static long cl_info9(const ProcessSerialNumber *psn, UInt32 *w, char *path, size_t max) {
    ProcessInfoRec i;
    ProcessSerialNumber me = {0, 0};
    Boolean own = 0;
    pid_t pid = 0;
    FSRef r;
    OSErr e;
    memset(&i, 0, sizeof i);
    i.processInfoLength = sizeof i;
    if ((e = GetProcessInformation(psn, &i))) return e;
    GetProcessPID(psn, &pid);
    GetCurrentProcess(&me);
    SameProcess(psn, &me, &own);
    memset(w, 0, 36);
    w[0] = i.processLauncher.highLongOfPSN;
    w[1] = i.processLauncher.lowLongOfPSN;
    w[4] = own ? 2 : 3;
    w[5] = i.processMode & modeOnlyBackground;
    w[6] = i.processType;
    w[7] = i.processSignature;
    w[8] = pid;
    if (path && (GetProcessBundleLocation(psn, &r) || FSRefMakePath(&r, (UInt8 *)path, max))) *path = 0;
    return 0;
}

static long host_CPSGetProcessInfo(CL_CPS8) {
    CL_CPS_REAL(CPSGetProcessInfo) {
        UInt32 w[9];
        char path[1024];
        CFStringRef n = 0;
        long r = cl_info9((const ProcessSerialNumber *)a, w, path, sizeof path);
        if (r) return r;
        if (b) memcpy((void *)b, w, sizeof w);
        if (c && d > 0) strlcpy((char *)c, path, d);
        if (e) *(long *)e = strlen(path);
        if (f && g > 0) {
            *(char *)f = 0;
            if (!CopyProcessName((const ProcessSerialNumber *)a, &n) && n) {
                CFStringGetCString(n, (char *)f, g, kCFStringEncodingUTF8);
                CFRelease(n);
            }
        }
        return 0;
    }
}

static long host_CPSPBGetProcessInfo(CL_CPS8) {
    CL_CPS_REAL(CPSPBGetProcessInfo) {
        UInt32 *w = (UInt32 *)b;
        char path[1024];
        size_t n;
        long r = w ? cl_info9((const ProcessSerialNumber *)a, w + 1, path, sizeof path) : paramErr;
        if (r) return r;
        n = strlen(path) + 1;
        w[18] = n;
        if (w[17] && w[16] >= n) memcpy((void *)w[17], path, n);
        return 0;
    }
}

static void cl_dset_str(CFMutableDictionaryRef, const char *, const char *),
    cl_dset_num(CFMutableDictionaryRef, const char *, CFNumberType, const void *),
    cl_dset_bool(CFMutableDictionaryRef, const char *, int), cl_ostype_str(OSType, char *);

/* The dictionary 10.4 has about a process, put together from public calls on a system that has no such function. */
static long host_CPSProcessInformationCopyDictionary(CL_CPS8) {
    CL_CPS_REAL(CPSProcessInformationCopyDictionary) {
        const ProcessSerialNumber *psn = (const ProcessSerialNumber *)a;
        UInt32 w[9];
        char path[1024], t[5];
        CFMutableDictionaryRef m;
        CFStringRef n = 0;
        SInt32 v;
        SInt64 x;
        FSRef r;
        CFURLRef u;
        CFBundleRef bu;
        if (!psn || cl_info9(psn, w, path, sizeof path) ||
            !(m = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks)))
            return 0;
        x = (SInt64)psn->highLongOfPSN << 32 | psn->lowLongOfPSN;
        cl_dset_num(m, "PSN", kCFNumberSInt64Type, &x);
        x = (SInt64)w[0] << 32 | w[1];
        if (x) cl_dset_num(m, "ParentPSN", kCFNumberSInt64Type, &x);
        cl_dset_num(m, "Flavor", kCFNumberSInt32Type, &w[4]);
        cl_dset_num(m, "Attributes", kCFNumberSInt32Type, &w[5]);
        cl_dset_num(m, "pid", kCFNumberSInt32Type, &w[8]);
        v = 0;
        cl_dset_num(m, "LSUIPresentationMode", kCFNumberSInt32Type, &v);
        cl_dset_bool(m, "LSBackgroundOnly", w[5] & modeOnlyBackground);
        cl_dset_bool(m, "LSUIElement", 0);
        cl_dset_bool(m, "IsHiddenAttr", !IsProcessVisible(psn));
        cl_dset_bool(m, "IsCheckedInAttr", 1);
        cl_dset_bool(m, "RequiresCarbon", 0);
        cl_dset_bool(m, "RequiresClassic", 0);
        cl_dset_bool(m, "LSSystemWillDisplayDeathNotification", 0);
        if (w[6]) {
            cl_ostype_str(w[6], t);
            cl_dset_str(m, "FileType", t);
        }
        if (w[7]) {
            cl_ostype_str(w[7], t);
            cl_dset_str(m, "FileCreator", t);
        }
        if (!CopyProcessName(psn, &n) && n) {
            CFDictionarySetValue(m, kCFBundleNameKey, n);
            CFRelease(n);
        }
        /* (the system's encoding: UTF-8) */
        if (!GetProcessBundleLocation(psn, &r) && (u = CFURLCreateFromFSRef(0, &r))) {
            if ((n = CFURLCopyFileSystemPath(u, kCFURLPOSIXPathStyle))) {
                CFDictionarySetValue(m, CFSTR("BundlePath"), n);
                CFDictionarySetValue(m, kCFBundleExecutableKey, n);
                CFRelease(n);
            }
            if ((bu = CFBundleCreate(0, u))) {
                if (CFBundleGetIdentifier(bu))
                    CFDictionarySetValue(m, kCFBundleIdentifierKey, CFBundleGetIdentifier(bu));
                CFRelease(bu);
            }
            CFRelease(u);
        }
        return (long)m;
    }
}

static long host_CPSSignalAppReady(CL_CPS8) {
    CL_CPS_REAL(CPSSignalAppReady) return 0;
}

static long host_CPSGetFrontProcess(CL_CPS8) {
    CL_CPS_REAL(CPSGetFrontProcess) return GetFrontProcess((ProcessSerialNumber *)a);
}

static long host_CPSGetNextProcess(CL_CPS8) {
    CL_CPS_REAL(CPSGetNextProcess) return GetNextProcess((ProcessSerialNumber *)a);
}

static long host_CPSSetFrontProcess(CL_CPS8) {
    CL_CPS_REAL(CPSSetFrontProcess) return SetFrontProcess((const ProcessSerialNumber *)a);
}

static long host_CPSPostShowReq(CL_CPS8) {
    CL_CPS_REAL(CPSPostShowReq) return ShowHideProcess((const ProcessSerialNumber *)a, true);
}

static long host_CPSPostHideReq(CL_CPS8) {
    CL_CPS_REAL(CPSPostHideReq) return ShowHideProcess((const ProcessSerialNumber *)a, false);
}

static void cl_showhide_all(const ProcessSerialNumber *but, Boolean show) {
    ProcessSerialNumber p = {0, kNoProcess};
    Boolean same;
    ProcessInfoRec i;
    while (!GetNextProcess(&p)) {
        memset(&i, 0, sizeof i);
        i.processInfoLength = sizeof i;
        same = 0;
        if (GetProcessInformation(&p, &i) || (i.processMode & modeOnlyBackground) ||
            (but && !SameProcess(&p, but, &same) && same))
            continue;
        ShowHideProcess(&p, show);
    }
}

static long host_CPSPostHideMostReq(CL_CPS8) {
    CL_CPS_REAL(CPSPostHideMostReq) cl_showhide_all((const ProcessSerialNumber *)a, false);
    return 0;
}

static long host_CPSPostShowAllReq(CL_CPS8) {
    CL_CPS_REAL(CPSPostShowAllReq) cl_showhide_all(0, true);
    return 0;
}

/* path, its length, flags, -, { -, Apple event, its length, -, asynchronous reference }, -> process: as 10.6's */
static long host_CPSPBLaunchApplication(CL_CPS8) {
    CL_CPS_REAL(CPSPBLaunchApplication) {
        char path[1025];
        FSRef r;
        LSApplicationParameters lp;
        AppleEvent ev = {typeNull, 0};
        const UInt32 *w = (const UInt32 *)e;
        long err;
        if (!a || !b || (unsigned long)b > 1024 || !e || !f) return 1001;
        memcpy(path, (const void *)a, b);
        path[b] = 0;
        if ((err = FSPathMakeRef((const UInt8 *)path, &r, 0))) return err;
        memset(&lp, 0, sizeof lp);
        lp.application = &r;
        lp.flags = c & 0x390200;
        lp.asyncLaunchRefCon = (void *)w[4];
        if (w[1] && w[2] && !AEUnflattenDesc((Ptr)w[1], &ev)) lp.initialEvent = &ev;
        err = LSOpenApplication(&lp, (ProcessSerialNumber *)f);
        if (lp.initialEvent) AEDisposeDesc(&ev);
        return err;
    }
}

static long host_CPSLaunchApplication(CL_CPS8) {
    CL_CPS_REAL(CPSLaunchApplication) {
        UInt32 w[13];
        memset(w, 0, sizeof w);
        w[4] = e;
        return host_CPSPBLaunchApplication(a, b, c, d, (long)w, f, g, h);
    }
}

#define CPSGetProcessInfo host_CPSGetProcessInfo
#define CPSPBGetProcessInfo host_CPSPBGetProcessInfo
#define CPSProcessInformationCopyDictionary host_CPSProcessInformationCopyDictionary
#define CPSSignalAppReady host_CPSSignalAppReady
#define CPSGetFrontProcess host_CPSGetFrontProcess
#define CPSGetNextProcess host_CPSGetNextProcess
#define CPSSetFrontProcess host_CPSSetFrontProcess
#define CPSPostShowReq host_CPSPostShowReq
#define CPSPostHideReq host_CPSPostHideReq
#define CPSPostHideMostReq host_CPSPostHideMostReq
#define CPSPostShowAllReq host_CPSPostShowAllReq
#define CPSPBLaunchApplication host_CPSPBLaunchApplication
#define CPSLaunchApplication host_CPSLaunchApplication
extern long CPSGetCurrentProcess(long, long, long, long, long, long, long, long);

static long cl_CPSGetCurrentProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CPSGetCurrentProcess(a, b, c, d, e, f, g, h);
    if (r) {
        static int n;
        if (n++ < 3) fprintf(stderr, "[classic] CPSGetCurrentProcess = %ld\n", r);
        if (a && cl_rosetta()) r = GetCurrentProcess((ProcessSerialNumber *)a);
    }
    if (r == 0) cl_psn_out(a);
    return r;
}
DYLD_INTERPOSE(cl_CPSGetCurrentProcess, CPSGetCurrentProcess)

/* Leopard stubs CPSRegisterChild (returns kCGErrorNotImplemented = 1006). TBE registers the
   Blue Box ('APPL'/'bbox') and later each Mac OS 9 app as child processes. Milestone 1: make every
   child the TBE process itself (single-process Classic, like TBE's own 0x1cc branch).
   PPC ABI: args 1-8 in r3-r10, args 9-12 on the stack at 0x38..0x44. */
extern OSStatus CPSRegisterChild(ProcessSerialNumber *outPSN, const ProcessSerialNumber *parent, UInt32 a3,
    UInt32 flags, const char *name, UInt32 nameLen, OSType type, OSType creator, ProcessSerialNumber *outPSN2,
    UInt32 *out1, UInt32 *out2, UInt32 *out3);

/* 10.4 on a PowerPC Mac: the number its window server gave */
static UInt32 cl_add_kid(OSType type, OSType creator, const char *path, UInt32 plen);
static UInt32 cl_native_low;
static int cl_take_doc(OSType creator, UInt32 *type, UInt32 *buf, UInt32 *size);

/* TBE announces a Mac OS 9 program to the window server's process list. Systems after 10.4 refuse: then the program
   gets a made-up PSN and an entry in cl_kids, and with it any document it was opened for. */
static OSStatus my_CPSRegisterChild(ProcessSerialNumber *outPSN, const ProcessSerialNumber *parent, UInt32 a3,
    UInt32 flags, const char *name, UInt32 nameLen, OSType type, OSType creator, ProcessSerialNumber *outPSN2,
    UInt32 *out1, UInt32 *out2, UInt32 *out3) {
    OSStatus e = cl_rosetta() ? 1006
                              : CPSRegisterChild(
                                    outPSN, parent, a3, flags, name, nameLen, type, creator, outPSN2, out1, out2, out3);
    ProcessSerialNumber me = {0, 0};
    if (e != 1006 /* kCGErrorNotImplemented: only 10.5+ */) {
        fprintf(stderr, "[classic] CPSRegisterChild(name=\"%.*s\" type='%.4s' creator='%.4s') = %ld (native), %lx\n",
            (int)(name ? nameLen : 0), name ? name : "", (char *)&type, (char *)&creator, (long)e,
            outPSN ? (unsigned long)outPSN->lowLongOfPSN : 0);
        if (!e && outPSN && !(type == 'APPL' && creator == 'bbox')) {
            cl_native_low = outPSN->lowLongOfPSN;
            cl_add_kid(type, creator, name, name ? nameLen : 0);
            cl_native_low = 0;
        }
        return e;
    }
    GetCurrentProcess(&me);
    cl_psn_out((long)&me);
    fprintf(stderr, "[classic] CPSRegisterChild(name=\"%.*s\" type='%.4s' creator='%.4s' flags=0x%lx) = %ld (faked)\n",
        (int)(name ? nameLen : 0), name ? name : "", (char *)&type, (char *)&creator, (unsigned long)flags, (long)e);
    /* The Blue Box itself ('bbox' APPL) is TBE; every other child (the 'FNDR' Classic Support, each Mac OS 9 app)
       gets its own fake PSN so the Mac OS 9 Process Manager can tell them apart. */
    /* Tiger-style low word (index << 16 | 1): TBE's BALSetProcessID indexes its process table with bits 16..31. */
    if (!(type == 'APPL' && creator == 'bbox')) {
        me.highLongOfPSN = 0;
        me.lowLongOfPSN = cl_add_kid(type, creator, name, name ? nameLen : 0);
    }
    cl_child_start = cl_now();
    fprintf(stderr, "[classic]   -> child PSN %lu.0x%lx\n", (unsigned long)me.highLongOfPSN,
        (unsigned long)me.lowLongOfPSN);
    if (outPSN) *outPSN = me;
    if (outPSN2 && outPSN2 != outPSN) *outPSN2 = me;
    if (out1) *out1 = 0;
    if (out2) *out2 = 0;
    if (out3) *out3 = 0;
    if (out1 && out2 && out3 && cl_take_doc(creator, out1, out2, out3))
        fprintf(stderr, "[classic]   with a document to open\n");
    return noErr;
}
DYLD_INTERPOSE(my_CPSRegisterChild, CPSRegisterChild)

/* ---- Symbols TruBlueEnvironment imports that Mac OS X 10.5 no longer exports. ----
   classic/app/tbepatch.c switches these imports to dynamic lookup so dyld finds them here. */

/* Private CF, removed in 10.5. Returns the next DST transition after 'at' (0 if none). */
__attribute__((visibility("default"))) CFAbsoluteTime _CFTimeZoneGetNextDSTSwitch(CFTimeZoneRef tz, CFAbsoluteTime at) {
    if (!tz) return 0.0;
    static CFAbsoluteTime (*f)(CFTimeZoneRef, CFAbsoluteTime);
    if (!f)
        f = (CFAbsoluteTime (*)(CFTimeZoneRef, CFAbsoluteTime))dlsym(
            RTLD_DEFAULT, "CFTimeZoneGetNextDaylightSavingTimeTransition");
    return f ? f(tz, at) : 0.0;
}

/* Private CGS. Its partner CGSReleaseGenericObj is a deprecated no-op on 10.5, so retain is too. */
__attribute__((visibility("default"))) void *CGSRetainGenericObj(void *obj) {
    return obj;
}

/* ---- BAL (Blue Abstraction Layer) hooks: TBE's table of host callbacks used by Mac OS 9. ----
   Table addresses are for TruBlueEnvironment from Classic-1840000~78 (Mac OS X 10.4, md5 65ddf692...). */

static void dump_mem(const char *tag, unsigned long addr, unsigned long len) {
    unsigned char buf[256];
    vm_size_t got = 0;
    unsigned long i;
    if (len > sizeof buf) len = sizeof buf;
    if (vm_read_overwrite(mach_task_self(), addr, len, (vm_address_t)buf, &got) != KERN_SUCCESS) {
        fprintf(stderr, "[classic] %s @0x%lx unreadable\n", tag, addr);
        return;
    }
    fprintf(stderr, "[classic] %s @0x%lx:", tag, addr);
    for (i = 0; i < got; i++) {
        if (i % 16 == 0) fprintf(stderr, "\n   ");
        fprintf(stderr, " %02x", buf[i]);
    }
    fprintf(stderr, "\n    ascii: ");
    for (i = 0; i < got; i++) fputc(buf[i] >= 32 && buf[i] < 127 ? buf[i] : '.', stderr);
    fputc('\n', stderr);
}

typedef long (*bal_fn)(long, long, long, long, long, long, long, long);

/* Mac OS 9's current process: CurApName (low memory 0x910, Pascal string; TBE maps Mac OS 9's memory at 0) - tells
   which Mac OS 9 process a host call was made for */
static const char *cl_curapp(void) {
    static char o[40];
    unsigned char raw[32];
    vm_size_t got = 0;
    unsigned i, n;
    if (vm_read_overwrite(mach_task_self(), 0x910, sizeof raw, (vm_address_t)raw, &got) != KERN_SUCCESS || !got)
        return "?";
    n = raw[0];
    if (n > 31) n = 31;
    for (i = 0; i < n; i++) o[i] = (raw[i + 1] >= 32 && raw[i + 1] < 127) ? raw[i + 1] : '?';
    o[n] = 0;
    return o;
}

static int cl_nprobe;
static unsigned long cl_pzone, cl_paddr[16];

/* "!stack": the threads that run on a Mac OS 9 stack: registers and the top of the stack */

/* Debugging: writes the registers and the top of the stack of each thread that is running on Mac OS 9's memory to
   the log. */
static void cl_os9_stack(const char *why) {
    thread_act_array_t th;
    mach_msg_type_number_t n, i;
    if (task_threads(mach_task_self(), &th, &n)) return;
    for (i = 0; i < n; i++) {
        ppc_thread_state_t st;
        mach_msg_type_number_t c = PPC_THREAD_STATE_COUNT;
        unsigned long w[160], k;
        vm_size_t got = 0;
        int m, sus;
        if (th[i] == mach_thread_self()) continue;
        sus = thread_suspend(th[i]) == 0;
        if (!thread_get_state(th[i], PPC_THREAD_STATE, (thread_state_t)&st, &c) && st.r1 > 0x1000 && st.r1 < 0x20000000)
            vm_read_overwrite(mach_task_self(), st.r1, sizeof w, (vm_address_t)w, &got);
        if (sus) thread_resume(th[i]);
        if (!got) continue;
        fprintf(stderr, "[stack] %s thread %d pc %08x lr %08x sp %08x\n", why, (int)i, st.srr0, st.lr, st.r1);
        for (k = 0; k < 160; k += 8) {
            fprintf(stderr, "[stack] ");
            for (m = 0; m < 8; m++) fprintf(stderr, " %08lx", w[k + m]);
            fputc(10, stderr);
        }
        {
            unsigned int *r = &st.r0;
            fprintf(stderr, "[stack] regs");
            for (m = 0; m < 32; m++) fprintf(stderr, " %x", r[m]);
            fputc(10, stderr);
        }
    }
    vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof *th);
}

/* "!watch ms": log every change of some Mac OS 9 low-memory globals for that long, with times */
static void *cl_watch_thread(void *arg) {
    static const struct {
        unsigned long a;
        int n;
        const char *nm;
    } w[] = {{0x172, 1, "MBState"}, {0x16e, 4, "MBTicks"}, {0x14c, 4, "EventQueue"}, {0xa26, 2, "TheMenu"},
        {0xb54, 4, "MenuDisable"}, {0x9d6, 4, "WindowList"}, {0x9ee, 2, "DragHook"}, {0xa64, 4, "CurActivate"},
        {0xa68, 4, "CurDeactive"}, {0x828, 4, "MTemp"}, {0x82c, 4, "RawMouse"}, {0x830, 4, "Mouse"},
        {0x8cd, 1, "CrsrBusy"}, {0x910, 16, "CurApName"}, {0x144, 2, "SysEvtMask"}, {0x5e0a2434, 4, "RingWrite"},
        {0x5e0a2438, 4, "RingRead"}, {0x5e0a2188, 1, "TBEbuttons"}, {0, 0, 0}};

    unsigned char old[24][16];
    int i, k, first = 1;
    struct timeval t0, t;
    long lim = (long)arg;
    gettimeofday(&t0, 0);
    for (;;) {
        long ms;
        gettimeofday(&t, 0);
        ms = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_usec - t0.tv_usec) / 1000;
        if (ms > lim) break;
        for (i = 0; w[i].nm; i++)
            if (first || memcmp(old[i], (void *)w[i].a, w[i].n)) {
                char b[80] = "";
                memcpy(old[i], (void *)w[i].a, w[i].n);
                for (k = 0; k < w[i].n; k++) sprintf(b + 2 * k, "%02x", old[i][k]);
                fprintf(stderr, "[watch] %5ld ticks %lx %s %s\n", ms, *(unsigned long *)0x16a, w[i].nm, b);
                if (w[i].a == 0x14c && *(unsigned long *)0x14c && cfg_get("CLASSIC_WATCH_STACK"))
                    cl_os9_stack("event queued");
                /* qLink, qType, what, message, when, where, modifiers */
                if (w[i].a == 0x14c) {
                    unsigned long q = *(unsigned long *)0x14c;
                    int g = 0;
                    unsigned char e[24];
                    vm_size_t got;
                    while (q && g++ < 6 &&
                           vm_read_overwrite(mach_task_self(), q, 22, (vm_address_t)e, &got) == KERN_SUCCESS) {
                        fprintf(stderr,
                            "[watch]       event what %d message %08lx when %lx at v%d h%d modifiers %04x\n",
                            *(short *)(e + 6), *(unsigned long *)(e + 8), *(unsigned long *)(e + 12),
                            *(short *)(e + 16), *(short *)(e + 18), *(unsigned short *)(e + 20));
                        q = *(unsigned long *)e;
                    }
                }
            }
        first = 0;
        usleep(50);
    }
    fprintf(stderr, "[watch] end\n");
    return 0;
}

static volatile int bal_window;
static bal_fn orig_ReportMiscError, orig_EnablerVersionCheck, orig_ShutDown, orig_ReStart;

static long hk_ReportMiscError(long a, long b, long c, long d, long e, long f, long g, long h) {
    fprintf(stderr, "[classic] BALReportMiscError(%ld / 0x%lx, 0x%lx, 0x%lx, 0x%lx)\n", a, a, b, c, d);
    dump_mem("arg1", a, 128);
    dump_mem("arg2", b, 64);
    return orig_ReportMiscError(a, b, c, d, e, f, g, h);
}

static long hk_EnablerVersionCheck(long a, long b, long c, long d, long e, long f, long g, long h) {
    fprintf(stderr, "[classic] BALEnablerVersionCheck(0x%lx, 0x%lx)\n", a, b);
    return orig_EnablerVersionCheck(a, b, c, d, e, f, g, h);
}

static long hk_ShutDown(long a, long b, long c, long d, long e, long f, long g, long h) {
    fprintf(stderr, "[classic] BALShutDown(0x%lx)\n", a);
    return orig_ShutDown(a, b, c, d, e, f, g, h);
}

static long hk_ReStart(long a, long b, long c, long d, long e, long f, long g, long h) {
    fprintf(stderr, "[classic] BALReStart(0x%lx)\n", a);
    return orig_ReStart(a, b, c, d, e, f, g, h);
}

/* Mac OS 9's video driver asks where the screen is (BALVDStatusGetBaseAddr / BALVIStatusGetBaseAddr) */
static bal_fn orig_VDGetBase, orig_VIGetBase;

static long hk_VDGetBase(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = orig_VDGetBase(a, b, c, d, e, f, g, h);
    static int n;
    if (n++ < 20)
        fprintf(stderr, "[classic] BALVDStatusGetBaseAddr(0x%lx) = %ld -> 0x%lx\n", a, r, b ? *(unsigned long *)b : 0);
    return r;
}

static long hk_VIGetBase(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = orig_VIGetBase(a, b, c, d, e, f, g, h);
    static int n;
    if (n++ < 20)
        fprintf(stderr, "[classic] BALVIStatusGetBaseAddr(0x%lx) = %ld -> 0x%lx\n", a, r, b ? *(unsigned long *)b : 0);
    return r;
}

static void hook_slot(unsigned long slot, unsigned long expect, void *repl, bal_fn *orig, const char *name) {
    bal_fn *p = (bal_fn *)slot;
    if ((unsigned long)*p != expect) {
        fprintf(stderr, "[classic] %s slot 0x%lx = 0x%lx (expected 0x%lx), not hooked\n", name, slot, (unsigned long)*p,
            expect);
        return;
    }
    *orig = *p;
    *p = (bal_fn)repl;
}

/* BALDiskGetStartupDiskFromPrefs reads CFPreferencesCopyValue(key=0x5e0997f4, app=0x5e099804,
   user=**0x5e0986e0, host=**0x5e0986dc); dict keys 0x5e099814, 0x5e099824 (runtime CFStrings in __bss). */
static bal_fn orig_GetStartupDiskFromPrefs;

static long hk_GetStartupDiskFromPrefs(long a, long b, long c, long d, long e, long f, long g, long h) {
    return orig_GetStartupDiskFromPrefs(a, b, c, d, e, f, g, h);
}

/* ---- Mac OS 9 debug console: BALDebug_* (C string / hex / dec / newline) and BALDebugStr (Pascal). ---- */
static char dbg_line[1024];
static int dbg_len;
static int dbg_rate_n;
static time_t dbg_rate_t;

static void dbg_put(const char *s) {
    while (*s && dbg_len < (int)sizeof dbg_line - 1) dbg_line[dbg_len++] = *s++;
}

static void dbg_flush(void) {
    time_t now = time(0);
    if (now != dbg_rate_t) {
        dbg_rate_t = now;
        dbg_rate_n = 0;
    }
    dbg_line[dbg_len] = 0;
    if (++dbg_rate_n <= 5) fprintf(stderr, "[os9] %s\n", dbg_line);
    dbg_len = 0;
}

static void read_cstr(unsigned long a, char *out, int max) {
    vm_size_t got = 0;
    int i;
    out[0] = 0;
    if (vm_read_overwrite(mach_task_self(), a, max - 1, (vm_address_t)out, &got) != KERN_SUCCESS) {
        snprintf(out, max, "<%lx?>", a);
        return;
    }
    out[got] = 0;
    for (i = 0; out[i]; i++)
        if ((unsigned char)out[i] < 32 && out[i] != '\t') out[i] = ' ';
}

static bal_fn o_dcs, o_dhex, o_ddec, o_dnl, o_dstr;

/* Put in place of TBE's functions that write to a debugger (o_ is the original): a C string, a number in hexadecimal
   and in decimal, a line's end, and Mac OS 9's DebugStr. They write to the log, then do what they did. */
static long h_dcs(long a, long b, long c, long d, long e, long f, long g, long h) {
    char t[256];
    read_cstr(a, t, sizeof t);
    dbg_put(t);
    return o_dcs(a, b, c, d, e, f, g, h);
}

static long h_dhex(long a, long b, long c, long d, long e, long f, long g, long h) {
    char t[16];
    snprintf(t, sizeof t, "%lx", a);
    dbg_put(t);
    return o_dhex(a, b, c, d, e, f, g, h);
}

static long h_ddec(long a, long b, long c, long d, long e, long f, long g, long h) {
    char t[16];
    snprintf(t, sizeof t, "%ld", a);
    dbg_put(t);
    return o_ddec(a, b, c, d, e, f, g, h);
}

static long h_dnl(long a, long b, long c, long d, long e, long f, long g, long h) {
    dbg_flush();
    return o_dnl(a, b, c, d, e, f, g, h);
}

static long h_dstr(long a, long b, long c, long d, long e, long f, long g, long h) {
    char t[260];
    unsigned n;
    read_cstr(a, t, sizeof t);
    n = (unsigned char)t[0];
    t[n + 1 < sizeof t ? n + 1 : sizeof t - 1] = 0;
    fprintf(stderr, "[os9 DebugStr] %s\n", t + 1);
    return o_dstr(a, b, c, d, e, f, g, h);
}

/* "!fslog N": log the next N failing host File Manager calls (vref_fix.h) */
static bal_fn o_fsd;
static int fsd_n;
static int fsd_all = 1;
static volatile int fsd_err_budget;

/* BALFSDispatch(selector, ParamBlockRec *pb, ...): log the Mac File Manager call and its ioResult.
   pb: ioTrap @6 (short), ioResult @16 (short), ioNamePtr @18, ioVRefNum @22 (short), ioDirID @48 (HFileParam). */
static long h_fsd(long a, long b, long c, long d, long e, long f, long g, long h) {
    long in = a > 0x1000 ? *(long *)(a + 48) : 0, r = o_fsd(a, b, c, d, e, f, g, h);
    if (a > 0x1000 && *(unsigned short *)(a + 6) == 0xa002) return r;
    if (a > 0x1000 && fsd_all && fsd_n++ < atoi(cfg_get("CLASSIC_FS_LOG"))) { /* CLASSIC_FS_LOG=N */
        unsigned char *pb = (unsigned char *)a;
        char nm[64] = "";
        unsigned long np = *(unsigned long *)(pb + 18);
        if (np > 0x1000 && np < 0x40000000) {
            unsigned n = *(unsigned char *)np;
            if (n > 60) n = 60;
            memcpy(nm, (char *)np + 1, n);
            nm[n] = 0;
        }
        fprintf(stderr,
            "[fs] %lx %lx %lx %lx in %ld/%ld %ld %ld trap=0x%04x ioResult=%d vref=%d index=%d dirID=%ld name='%s' ret=%ld\n",
            a, b, c, g & 0xffff, in, *(long *)(pb + 78), *(long *)(pb + 82), *(long *)(pb + 90),
            *(unsigned short *)(pb + 6), *(short *)(pb + 16), *(short *)(pb + 22), *(short *)(pb + 28),
            *(long *)(pb + 48), nm, r);
    }
    return r;
}

/* ---- host File Manager call log (CLASSIC_HOSTFS_LOG=N: first N calls of each kind) ---- */
static int hfs_lim = -1;

static int hfs_on(int *n) {
    if (hfs_lim < 0) {
        const char *v = cfg_get("CLASSIC_HOSTFS_LOG");
        hfs_lim = v ? atoi(v) : 0;
    }
    return ++*n <= hfs_lim;
}

static int fs_trace(OSErr e);

static OSStatus my_FSPathMakeRef(const UInt8 *p, FSRef *r, Boolean *d) {
    static int n;
    OSStatus e = FSPathMakeRef(p, r, d);
    if (hfs_on(&n) || fs_trace(e)) fprintf(stderr, "[host] FSPathMakeRef(\"%s\") = %ld\n", p, (long)e);
    if (p && strstr((const char *)p, "TruBlueEnvironment") && cfg_get("CLASSIC_BT_TBEPATH")) {
        unsigned long *fp = (unsigned long *)__builtin_frame_address(0);
        int i;
        for (i = 0; i < 14 && fp && ((unsigned long)fp & 3) == 0 && (unsigned long)fp > 0x1000; i++) {
            Dl_info di;
            unsigned long lr = fp[2];
            if (dladdr((void *)lr, &di) && di.dli_sname)
                fprintf(stderr, "    bt %2d %08lx %s+0x%lx\n", i, lr, di.dli_sname, lr - (unsigned long)di.dli_saddr);
            else
                fprintf(stderr, "    bt %2d %08lx %s\n", i, lr, di.dli_fname ? di.dli_fname : "?");
            fp = (unsigned long *)fp[0];
        }
    }
    return e;
}
DYLD_INTERPOSE(my_FSPathMakeRef, FSPathMakeRef)

static OSErr my_FSGetCatalogInfo(
    const FSRef *r, FSCatalogInfoBitmap w, FSCatalogInfo *ci, HFSUniStr255 *nm, FSSpec *sp, FSRef *par) {
    static int n;
    OSErr e = FSGetCatalogInfo(r, w, ci, nm, sp, par);
    if (hfs_on(&n) || fs_trace(e))
        fprintf(stderr, "[host] FSGetCatalogInfo(bits=0x%lx) = %d -> vol=%d node=%lu\n", (unsigned long)w, e,
            (ci && (w & kFSCatInfoVolume)) ? ci->volume : 0,
            (ci && (w & kFSCatInfoNodeID)) ? (unsigned long)ci->nodeID : 0);
    if (sp && !e && cfg_get("CLASSIC_SPEC_LOG"))
        fprintf(stderr, "[host]   FSGetCatalogInfo spec vref %d dir %ld\n", sp->vRefNum, (long)sp->parID);
    return e;
}
DYLD_INTERPOSE(my_FSGetCatalogInfo, FSGetCatalogInfo)

static int my_statfs(const char *p, struct statfs *b) {
    static int n;
    int r = statfs(p, b);
    if (hfs_on(&n) || fs_trace(r))
        fprintf(stderr, "[host] statfs(\"%s\") = %d -> on=%s from=%s fsid=%lx:%lx\n", p, r, r ? "" : b->f_mntonname,
            r ? "" : b->f_mntfromname, r ? 0 : (unsigned long)b->f_fsid.val[0],
            r ? 0 : (unsigned long)b->f_fsid.val[1]);
    return r;
}
DYLD_INTERPOSE(my_statfs, statfs)

/* Mac OS 9 finds its System Folder by the disk's "blessed folder" for Mac OS 9. TBE writes the chosen System Folder
   there each time and goes on with it only if that worked. The disk Mac OS X starts from belongs to root, and on an
   Intel Mac TBE is the user: Mac OS 9 then had no System Folder and stopped with "file system map inconsistent". TBE's
   own copy is all that Mac OS 9 needs. */
static int cl_setattrlist(const char *p, void *al, void *buf, size_t sz, unsigned long opt) {
    struct attrlist *a = (struct attrlist *)al;
    int r = setattrlist(p, al, buf, sz, opt);
    if (r && a && a->commonattr == ATTR_CMN_FNDRINFO && a->volattr == ATTR_VOL_INFO) {
        fprintf(stderr, "[classic] blessed folder of %s: not written (%s)\n", p, strerror(errno));
        r = 0;
    }
    return r;
}
DYLD_INTERPOSE(cl_setattrlist, setattrlist)

static int my_getattrlist(const char *p, void *al, void *buf, size_t sz, unsigned long opt) {
    static int n;
    int r = getattrlist(p, al, buf, sz, opt);
    struct attrlist *a = (struct attrlist *)al;
    if (hfs_on(&n) || fs_trace(r)) {
        fprintf(stderr, "[host] getattrlist(\"%s\", common=0x%lx vol=0x%lx dir=0x%lx file=0x%lx, sz=%lu) = %d", p,
            (unsigned long)a->commonattr, (unsigned long)a->volattr, (unsigned long)a->dirattr,
            (unsigned long)a->fileattr, (unsigned long)sz, r);
        if (!r) {
            unsigned long *w = (unsigned long *)buf, i;
            fprintf(stderr, " data:");
            for (i = 0; i < sz / 4 && i < 9; i++) fprintf(stderr, " %08lx", w[i]);
        }
        fputc('\n', stderr);
    }
    return r;
}
DYLD_INTERPOSE(my_getattrlist, getattrlist)

/* ---- Blue Box volume: on 10.4 CarbonCore maps vRefNum -1 to the volume set by _FSSetBlueBoxVolume(dev_t);
   10.5 still stores it but no longer maps it. We do the mapping for TBE's calls. ---- */
static long bb_dev = -1;
static short bb_host = 0;
static int bb_count;

static short bb_lookup(long dev) {
    ItemCount k;
    for (k = 1; k < 64; k++) {
        FSVolumeRefNum v;
        HParamBlockRec pb;
        GetVolParmsInfoBuffer p;
        struct stat sb;
        char path[64];
        if (FSGetVolumeInfo(kFSInvalidVolumeRefNum, k, &v, kFSVolInfoNone, NULL, NULL, NULL)) break;
        memset(&pb, 0, sizeof pb);
        memset(&p, 0, sizeof p);
        pb.ioParam.ioVRefNum = v;
        pb.ioParam.ioBuffer = (Ptr)&p;
        pb.ioParam.ioReqCount = sizeof p;
        if (PBHGetVolParmsSync(&pb) || p.vMVersion < 3 || !p.vMDeviceID) continue;
        snprintf(path, sizeof path, "/dev/%s", (char *)p.vMDeviceID);
        if (!stat(path, &sb) && (long)sb.st_rdev == dev) return v;
    }
    return 0;
}

static int bb_fix(short *v, const char *who) {
    if (*v != -1 || bb_dev == -1) return 0;
    if (!bb_host) {
        bb_host = bb_lookup(bb_dev);
        fprintf(stderr, "[classic] Blue Box volume dev 0x%lx = host vRefNum %d\n", bb_dev, bb_host);
    }
    if (!bb_host) return 0;
    if (bb_count++ < 3) fprintf(stderr, "[classic] %s: vRefNum -1 -> %d\n", who, bb_host);
    *v = bb_host;
    return 1;
}

/* for the Intel version's desktop database */
__attribute__((visibility("default"))) short classic_host_vref(short v) {
    bb_fix(&v, "desktop database");
    return v;
}

static int hfs_log_vref(int s) {
    static int n;
    return s && hfs_on(&n);
}

/* "!fslog N": log the next N failing host File Manager calls; "!fslog -N": the next N calls, failing or not.
   nsvErr (-35) is always logged (first 40). */
static volatile int fsd_trace_all;

static int fs_trace(OSErr e) {
    static int n35;
    if (e == nsvErr && n35++ < 40) return 1;
    if (fsd_trace_all > 0) {
        fsd_trace_all--;
        return 1;
    }
    return e && fsd_err_budget > 0 && fsd_err_budget--;
}

/* name, directory and index of a File Manager parameter block, for the host-call log */
static const char *cl_pbdesc(void *pb) {
    static char out[160];
    char nm[70] = "";
    unsigned char raw[64];
    vm_size_t got = 0;
    unsigned long np = *(unsigned long *)((char *)pb + 18); /* not a name in every kind of block: read it safely */
    if (np > 0x1000 && vm_read_overwrite(mach_task_self(), np, sizeof raw, (vm_address_t)raw, &got) == KERN_SUCCESS &&
        got) {
        unsigned n = raw[0], i;
        if (n > got - 1) n = got - 1;
        if (n > 63) n = 63;
        for (i = 0; i < n; i++) nm[i] = (raw[i + 1] >= 32 && raw[i + 1] < 127) ? raw[i + 1] : '?';
        nm[n] = 0;
    }
    snprintf(out, sizeof out, "<%s> name '%s' index %d dirID %ld", cl_curapp(), nm, *(short *)((char *)pb + 28),
        *(long *)((char *)pb + 48));
    return out;
}

/* 10.5 reports bSupportsExtendedFileSecurity (bit 28, ACLs) in vMExtendedAttributes; 10.4 doesn't. Mac OS 9's
   QuickTime 5 takes a different path for such volumes and fails to open movies with "no such volume" (-35).
   Hide the bit (CLASSIC_KEEP_ACL_BIT=1 keeps it). */
static void cl_fix_volparms(void *pb, OSErr e) {
    const char *k = cfg_get("CLASSIC_KEEP_ACL_BIT");
    HIOParam *io = (HIOParam *)pb;
    GetVolParmsInfoBuffer *b = (GetVolParmsInfoBuffer *)io->ioBuffer;
    if (e || !b || (k && atoi(k)) || io->ioActCount < 24) return;
    b->vMExtendedAttributes &= ~(1UL << 28);
}

#include "vref_fix.h"
/* "Use the Mac OS 9 Finder" (Apple's hidden preference UseRealFinder). Mac OS 9 would then launch "Finder" instead of
   Classic Support, but Classic's list of programs that must not run ('disl' 1 in the Classic and System files, checked
   by the Process Manager at 0x1772c of its PEF) has the Finder on it, so all one gets is system error 41, on 10.4 too.
   And even when it is allowed, a Finder in Classic Support's place gets no events, and nobody calls
   BALDoServiceRequests, which is Classic Support's job (it closes the startup window and brings Mac OS X's requests).
   So: TBE is told that the preference is off, Classic Support runs as always, and the Finder is started beside it, like
   an application. Here: take the Finder off the list as Mac OS 9 reads it. The files stay as they are. Entries: 50
   bytes, type, creator, two versions, name. */
static int classic_sysfolder_path(char *out, size_t n);
#define CL_FINDER_KEY CFSTR("UseRealFinder")

static int cl_real_finder(void) {
    CFPropertyListRef v;
    int n = 1;
    CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    v = CFPreferencesCopyValue(
        CL_FINDER_KEY, CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    if (v && CFGetTypeID(v) == CFBooleanGetTypeID())
        n = CFBooleanGetValue(v);
    else if (v && CFGetTypeID(v) == CFNumberGetTypeID())
        CFNumberGetValue(v, kCFNumberIntType, &n);
    if (v) CFRelease(v);
    return n != 0;
}

static int cl_is_finder_key(CFStringRef k) {
    return k && CFGetTypeID(k) == CFStringGetTypeID() && CFEqual(k, CL_FINDER_KEY);
}

static CFPropertyListRef cl_CFPreferencesCopyValue(CFStringRef k, CFStringRef a, CFStringRef u, CFStringRef h) {
    return cl_is_finder_key(k) ? NULL : CFPreferencesCopyValue(k, a, u, h);
}
DYLD_INTERPOSE(cl_CFPreferencesCopyValue, CFPreferencesCopyValue)

static CFPropertyListRef cl_CFPreferencesCopyAppValue(CFStringRef k, CFStringRef a) {
    return cl_is_finder_key(k) ? NULL : CFPreferencesCopyAppValue(k, a);
}
DYLD_INTERPOSE(cl_CFPreferencesCopyAppValue, CFPreferencesCopyAppValue)

static void cl_allow_finder(char *b, long n) {
    static const char e[16] = "FNDRMACS\0\0\0\0\0\0\0";
    long i;
    if (n < 200 || n > 0x100000 || !b) return;
    for (i = 0; i + 58 <= n; i++)
        if (b[i] == 'F' && !memcmp(b + i, e, 16) && !memcmp(b + i + 50, "cdevdlsu", 8)) {
            memcpy(b + i + 4, "\0\0\0\0", 4);
            fprintf(stderr, "[classic] the Finder is allowed to run\n");
        }
    for (i = 0; i + 58 <= n; i++)
        if (b[i + 4] == 's' &&
            (!memcmp(b + i, "appesdev\0\0\0\0\0\0\0", 16) || !memcmp(b + i, "APPCsdev\0\0\0\0\0\0\0", 16))) {
            memcpy(b + i + 4, "\0\0\0\0", 4);
            fprintf(stderr, "[classic] the Control Strip is allowed to run\n");
        }
}

/* When a full Mac OS 9 has the extension Desktop PrintMonitor, the Finder makes desktop printers out of the printers of
   Mac OS X and puts folders for them on the desktop, and the jobs stay there and fail with error -877. It leaves that
   alone if there is no file with that name (in its STR# 7200, in its language) in the Extensions folder. So it gets to
   read another name there. */
static unsigned char cl_dtp_name[32];

static void cl_no_desktop_printers(short ref, unsigned char *b, long n) {
    int len = cl_dtp_name[0];
    unsigned char *q = b, *e = b + n - len;
    FSRef r;
    HFSUniStr255 nm;
    FSCatalogInfo ci;
    if (!len || n <= len || n > 0x100000 || !b) return;
    for (; q < e && (q = memchr(q, len, e - q)); q++) {
        if (memcmp(q, cl_dtp_name, len + 1)) continue;
        if (FSGetForkCBInfo(ref, 0, NULL, NULL, NULL, &r, &nm) || !nm.length ||
            FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, 0, 0, 0) ||
            ((FileInfo *)ci.finderInfo)->fileCreator != 'MACS')
            return;
        q[len] = '_';
        fprintf(stderr, "[classic] no desktop printers in the Mac OS 9 Finder: Mac OS X does the printing\n");
    }
}

/* Started like an application, it gets the memory its SIZE resource asks for, 940 KB. That is gone after some fifty
   changes of the number of colours, or with many windows, and then its windows stay empty. Give it 8 MB, in the same
   way: in the file it is a length of 10 bytes, flags, and what it would like and what it needs at least. */
static void cl_more_for_finder(short ref, unsigned char *b, long n) {
    static const unsigned char ten[4] = {0, 0, 0, 10};
    unsigned char *q = b, *e = b + n - 14;
    UInt32 v[2];
    static int told;
    if (n < 14 || n > 0x100000 || !b) return;
    for (; q <= e && (q = memchr(q, 10, e - q + 4)); q++) {
        FSRef r;
        HFSUniStr255 nm;
        UInt8 path[1024];
        char sys[1024];
        if (q < b + 3 || q - 3 > e || memcmp(q - 3, ten, 4)) continue;
        memcpy(v, q + 3, 8);
        if (v[0] < 0x40000 || v[0] >= 0x800000 || v[1] > v[0] || v[1] < 0x8000 || (v[0] & 0x3ff) || (v[1] & 0x3ff))
            continue;
        /* a resource fork */
        if (FSGetForkCBInfo(ref, 0, NULL, NULL, NULL, &r, &nm) || !nm.length || FSRefMakePath(&r, path, sizeof path))
            return;
        classic_sysfolder_path(sys, sizeof sys - 8);
        strcat(sys, "/Finder");
        if (strcmp((char *)path, sys)) return;
        v[0] = 0x800000;
        v[1] = 0x200000;
        memcpy(q + 3, v, 8);
        if (!told++) fprintf(stderr, "[classic] 8 MB for the Mac OS 9 Finder\n");
    }
}

#include "fs_errlog.h"

/* ---- Folder Manager: Classic domain (kClassicDomain = -32762). 10.4 answered it from the Classic prefs;
   10.5 returns fnfErr, and TruBlueEnvironment's main thread then exits. ---- */
static const struct {
    OSType t;
    const char *sub;
} classic_folders[] = {{'macs', ""}, {'extn', "Extensions"}, {'ctrl', "Control Panels"}, {'pref', "Preferences"},
    {'font', "Fonts"}, {'amnu', "Apple Menu Items"}, {'strt', "Startup Items"}, {'shdf', "Shutdown Items"},
    {'appr', "Appearance"}, {'asup', "Application Support"}, {'csnd', "Control Strip Modules"}, {'favs', "Favorites"},
    {'help', "Help"}, {'cmnu', "Contextual Menu Items"}, {0xC4736372 /* f-scr */, "Scripting Additions"},
    {0x736372C4 /* scr-f */, "Scripts"}, {0x616578C4 /* aex-f */, "../Applications (Mac OS 9)/Apple Extras"},
    {'apps', "../Applications (Mac OS 9)"}, {0x617374C4 /* ast-f */, "../Applications (Mac OS 9)/Assistants"},
    {'ctrb', "Control Strip Modules"}, {'ilgf', "Internet Plug-Ins"}, {'prof', "ColorSync Profiles"},
    {'texx', "Text Encodings"}, {'ppdf', "Printer Descriptions"}, {'lang', "Language & Region Support"},
    {'flnt', "Launcher Items"}, {'macD', "Desktop Folder"}, {0, 0}};

static int classic_sysfolder_path(char *out, size_t n) {
    CFDictionaryRef d = (CFDictionaryRef)CFPreferencesCopyValue(
        CFSTR("SystemFolder"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    int ok = 0;
    if (d && CFGetTypeID(d) == CFDictionaryGetTypeID()) {
        CFStringRef p = (CFStringRef)CFDictionaryGetValue(d, CFSTR("FullPath"));
        if (p && CFGetTypeID(p) == CFStringGetTypeID()) ok = CFStringGetCString(p, out, n, kCFStringEncodingUTF8);
    }
    if (d) CFRelease(d);
    if (!ok) {
        strncpy(out, "/System Folder", n);
        out[n - 1] = 0;
    }
    return 1;
}

/* These folders have other names in a Mac OS 9 in another language. Its System file has a list, 'nfd#': the number of
   folders (2 bytes) and 4 bytes, then for each one its type, flags, 'relf' for one in another folder, that folder's
   type, 'icon', the icon and 4 bytes, the name (in the script of that Mac OS 9, filled up to an even length) and 4
   bytes. */
extern OSStatus UpgradeScriptInfoToTextEncoding(ScriptCode, LangCode, RegionCode, ConstStr255Param, TextEncoding *);

static struct {
    OSType t, in;
    char name[256];
} cl_folder_names[160];

static int cl_nfolder_names = -1;
static TextEncoding cl_os9_enc = kTextEncodingMacRoman;

/* Not with the Resource Manager: Classic reads its language from the same file at the same time on another thread, and
 * closing it here would close it there. */
/* no len: just whether there is one of this type */
static unsigned char *cl_rsrc(short f, SInt64 size, OSType want, short id, UInt32 *len) {
    UInt32 h[4], l, i, j;
    unsigned char *m = 0, *r = 0, *t;
    ByteCount n;
    if (FSReadFork(f, fsFromStart, 0, 16, h, &n) || (SInt64)h[1] + h[3] > size || h[3] < 30 || h[3] > 0x200000 ||
        !(m = malloc(h[3])))
        return 0;
    if (!FSReadFork(f, fsFromStart, h[1], h[3], m, &n) && (l = *(UInt16 *)(m + 24)) + 2 <= h[3]) {
        /* the list of types */
        t = m + l;
        l = h[3] - l;
        for (i = 0; *(UInt16 *)t != 0xffff && i <= *(UInt16 *)t && 10 + 8 * i <= l; i++)
            if (*(UInt32 *)(t + 2 + 8 * i) == want) {
                if (!len) return m;
                for (j = 0; j <= *(UInt16 *)(t + 6 + 8 * i); j++) {
                    UInt32 at = *(UInt16 *)(t + 8 + 8 * i) + 12 * j, sz;
                    if (at + 12 > l) break;
                    if (*(short *)(t + at) != id) continue;
                    at = h[0] + (*(UInt32 *)(t + at + 4) & 0xffffff);
                    if (!FSReadFork(f, fsFromStart, at, 4, &sz, &n) && sz && sz < 0x100000 && (r = malloc(sz))) {
                        if (FSReadFork(f, fsFromStart, at + 4, sz, r, &n)) {
                            free(r);
                            r = 0;
                        } else
                            *len = sz;
                    }
                    goto done;
                }
            }
    }
done:
    free(m);
    return r;
}

static int cl_system_file(const char *sys, FSRef *r) /* it has another name in some languages: go by its type */
{
    DIR *d = opendir(sys);
    struct dirent *e;
    int found = 0;
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        char p[1280];
        FSCatalogInfo ci;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", sys, e->d_name);
        if (FSPathMakeRef((UInt8 *)p, r, 0) ||
            FSGetCatalogInfo(r, kFSCatInfoFinderInfo | kFSCatInfoNodeFlags, &ci, 0, 0, 0) ||
            (ci.nodeFlags & kFSNodeIsDirectoryMask) || ((FileInfo *)ci.finderInfo)->fileType != 'zsys')
            continue;
        found = 1;
    }
    closedir(d);
    return found;
}

static short cl_open_rsrc(FSRef *r, SInt64 *size) {
    HFSUniStr255 rn;
    FSCatalogInfo ci;
    short f;
    if (FSGetCatalogInfo(r, kFSCatInfoRsrcSizes, &ci, 0, 0, 0)) return -1;
    *size = ci.rsrcLogicalSize;
    FSGetResourceForkName(&rn);
    return FSOpenFork(r, rn.length, rn.unicode, fsRdPerm, &f) ? -1 : f;
}

/* Reads the names of the special folders in this Mac OS 9 (resource 'nfd#' of the System file), which differ by
   language, and with them its script and text encoding. Done once. */
static void cl_read_nfd(const char *sys) {
    DIR *d;
    short f = -1;
    SInt64 size = 0;
    unsigned char *b;
    UInt32 len = 0;
    TextEncoding enc = kTextEncodingMacRoman;
    int script = 0, lang = 0, n = 0;
    FSRef r;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    if (cl_nfolder_names >= 0 || !(d = opendir(sys))) {
        if (cl_nfolder_names < 0) cl_nfolder_names = 0;
        pthread_mutex_unlock(&m);
        return;
    }
    closedir(d);
    if (cl_system_file(sys, &r)) f = cl_open_rsrc(&r, &size);
    if (f != -1) {
        if ((b = cl_rsrc(f, size, 'itlc', 0, &len))) {
            if (len >= 2) script = *(short *)b;
            free(b);
        }
        if ((b = cl_rsrc(f, size, 'itlb', script, &len))) {
            if (len >= 14) lang = ((short *)b)[6];
            free(b);
        }
        if (UpgradeScriptInfoToTextEncoding(script, lang, kTextRegionDontCare, 0, &enc))
            enc = script;
        else
            enc = GetTextEncodingBase(enc);
        if ((b = cl_rsrc(f, size, 'nfd#', 0, &len))) {
            UInt32 q = 6;
            int left = len > 6 ? *(UInt16 *)b : 0;
            for (; left-- > 0 && q + 29 <= len && n < 160;) {
                int nl = b[q + 28];
                CFStringRef c;
                if (q + 29 + nl > len) break;
                if (nl && *(UInt32 *)(b + q + 8) == 'relf' &&
                    (c = CFStringCreateWithBytes(0, b + q + 29, nl, enc, false))) {
                    if (CFStringGetFileSystemRepresentation(
                            c, cl_folder_names[n].name, sizeof cl_folder_names[0].name) &&
                        !strchr(cl_folder_names[n].name, '/')) {
                        cl_folder_names[n].t = *(UInt32 *)(b + q);
                        cl_folder_names[n].in = *(UInt32 *)(b + q + 12);
                        n++;
                    }
                    CFRelease(c);
                }
                q += 28 + ((nl + 2) & ~1) + 4;
            }
            free(b);
        }
        FSCloseFork(f);
    }
    cl_os9_enc = enc;
    cl_nfolder_names = n;
    pthread_mutex_unlock(&m);
    /* for the titles of printed documents */
    {
        char p[64], w[12];
        int o;
        snprintf(p, sizeof p, "/tmp/classic-%d.script", (int)getuid());
        cl_as_user();
        unlink(p);
        if ((o = open(p, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644)) >= 0) {
            write(o, w, snprintf(w, sizeof w, "%d\n", script));
            close(o);
        }
        cl_as_root();
    }
    fprintf(stderr, "[classic] Mac OS 9 has script %d, language %d; %d folder names (encoding %lx)\n", script, lang, n,
        (unsigned long)enc);
}

/* the folder of this type in the System Folder, by the name it has there */
static int cl_nfd_path(const char *sys, OSType t, char *out, size_t n) {
    int i, depth = 0;
    char tail[1024] = "", x[1024];
    if (cl_nfolder_names < 0) cl_read_nfd(sys);
    while (t != 'macs' && depth++ < 4) {
        for (i = 0; i < cl_nfolder_names && cl_folder_names[i].t != t; i++);
        if (i == cl_nfolder_names) return 0;
        snprintf(x, sizeof x, "/%s%s", cl_folder_names[i].name, tail);
        strcpy(tail, x);
        t = cl_folder_names[i].in;
    }
    if (t != 'macs' || !tail[0]) return 0;
    snprintf(out, n, "%s%s", sys, tail);
    return 1;
}

/* FindFolder for the Classic domain, which newer systems no longer have: the folder of type t inside the chosen Mac
   OS 9 System Folder. */
static OSErr classic_findfolder(OSType t, Boolean create, FSRef *ref) {
    char path[1024];
    int i;
    OSStatus e;
    classic_sysfolder_path(path, sizeof path);
    for (i = 0; classic_folders[i].t; i++)
        if (classic_folders[i].t == t) break;
    if (!classic_folders[i].t) {
        fprintf(stderr, "[classic] FindFolder(kClassicDomain, '%.4s'): unknown type\n", (char *)&t);
        return fnfErr;
    }
    {
        const char *skip = cfg_get("CLASSIC_FF_SKIP");
        char hex[16];
        snprintf(hex, sizeof hex, "%08lx", (unsigned long)t);
        if (skip && strstr(skip, hex)) {
            fprintf(stderr, "[classic] FindFolder(kClassicDomain, '%.4s'): skipped by config\n", (char *)&t);
            return fnfErr;
        }
    }
    if (*classic_folders[i].sub) {
        char own[1024];
        int has = strncmp(classic_folders[i].sub, "../", 3) && cl_nfd_path(path, t, own, sizeof own);
        strlcat(path, "/", sizeof path);
        strlcat(path, classic_folders[i].sub, sizeof path);
        /* the English name only if just that one is there */
        if (has && (!access(own, F_OK) || access(path, F_OK))) strlcpy(path, own, sizeof path);
    }
    e = FSPathMakeRef((const UInt8 *)path, ref, NULL);
    if (e == fnfErr && create && mkdir(path, 0775) == 0) e = FSPathMakeRef((const UInt8 *)path, ref, NULL);
    fprintf(stderr, "[classic] FindFolder(kClassicDomain, '%.4s') -> \"%s\" = %ld\n", (char *)&t, path, (long)e);
    return (OSErr)e;
}

static OSErr vf_FSFindFolder(short v, OSType t, Boolean c, FSRef *r) {
    if (v == kClassicDomain && !cl_tiger()) return classic_findfolder(t, c, r);
    bb_fix(&v, "FSFindFolder");
    return FSFindFolder(v, t, c, r);
}
DYLD_INTERPOSE(vf_FSFindFolder, FSFindFolder)

static OSErr vf_FindFolder(short v, OSType t, Boolean c, short *fv, long *fd) {
    if (v == kClassicDomain) {
        FSRef r;
        FSCatalogInfo ci;
        OSErr e = classic_findfolder(t, c, &r);
        if (!e) e = FSGetCatalogInfo(&r, kFSCatInfoVolume | kFSCatInfoNodeID, &ci, NULL, NULL, NULL);
        if (!e) {
            if (fv) *fv = ci.volume;
            if (fd) *fd = ci.nodeID;
        }
        return e;
    }
    bb_fix(&v, "FindFolder");
    return FindFolder(v, t, c, fv, fd);
}
DYLD_INTERPOSE(vf_FindFolder, FindFolder)

/* Private CarbonCore: TBE tells the File Manager which host volume is the Blue Box (Classic) volume. */

static void my_FSSetBlueBoxVolume(long v)
/* gone in 10.6 */
{
    fprintf(stderr, "[classic] _FSSetBlueBoxVolume(%ld / 0x%lx)\n", v, v);
    bb_dev = v;
    bb_host = 0;
    {
        void (*f)(long) = (void (*)(long))dlsym(RTLD_DEFAULT, "_FSSetBlueBoxVolume");
        if (f && (void *)f != (void *)my_FSSetBlueBoxVolume) f(v);
    }
}
__attribute__((used)) static struct cl_rebind _rb_fsset
    __attribute__((section("__DATA,__cl_rebind"))) = {"__FSSetBlueBoxVolume", (void *)&my_FSSetBlueBoxVolume};

/* Classic brings files for the System Folder in 15 languages, by the number of Mac OS 9's language, and gives up if it
   has none for it. Tiger never had any for the others (Polish, Russian, Greek, Czech, Turkish...). The files that
   matter are the same in all of them, so those get the English ones; Flemish the Dutch ones. A language that 10.4 has,
   but this Mac lacks, is for Classic Setup. Numbers after the last one on Classic's list give it something that isn't a
   name. */
static CFURLRef cl_CFBundleCopyResourceURLForLocalization(
    CFBundleRef b, CFStringRef name, CFStringRef type, CFStringRef dir, CFStringRef loc) {
    static const char *has[] = {"English", "French", "German", "Italian", "Dutch", "sv", "Spanish", "da", "pt", "no",
        "Japanese", "fi", "zh_TW", "ko", "zh_CN", 0};
    CFURLRef u = CFBundleCopyResourceURLForLocalization(b, name, type, dir, loc);
    char l[64] = "";
    int i;
    if (u || !loc || !CFStringGetCString(loc, l, sizeof l, kCFStringEncodingUTF8)) return u;
    for (i = 0; has[i]; i++)
        if (!strcmp(l, has[i])) {
            fprintf(stderr, "[classic] Classic's files for \"%s\" aren't installed\n", l);
            return 0;
        }
    if (!strcmp(l, "Flemish")) u = CFBundleCopyResourceURLForLocalization(b, name, type, dir, CFSTR("Dutch"));
    if (!u) u = CFBundleCopyResourceURLForLocalization(b, name, type, dir, CFSTR("English"));
    fprintf(
        stderr, "[classic] 10.4 has no files for \"%s\": the %s ones\n", l, strcmp(l, "Flemish") ? "English" : "Dutch");
    return u;
}
DYLD_INTERPOSE(cl_CFBundleCopyResourceURLForLocalization, CFBundleCopyResourceURLForLocalization)

static CFStringRef cl_CFStringCreateWithCString(CFAllocatorRef a, const char *c, CFStringEncoding e) {
    if ((unsigned long)c + 1 < 0x1001) {
        fprintf(stderr, "[classic] a language that Classic doesn't know\n");
        c = "English";
    }
    return CFStringCreateWithCString(a, c, e);
}
DYLD_INTERPOSE(cl_CFStringCreateWithCString, CFStringCreateWithCString)

/* Before a disk is ejected, Mac OS X asks every program that uses the File Manager. Classic has a thread to answer, but
   from 10.5 on the File Manager also has the main thread do it, which is Mac OS 9's: a game that never pauses there
   kept every disk of the Mac from being ejected, and disk images from being made. */
extern OSStatus _FSScheduleFileVolumeOperations(CFRunLoopRef, CFStringRef);

static OSStatus cl_FSScheduleFileVolumeOperations(CFRunLoopRef l, CFStringRef mode) {
    OSStatus r = _FSScheduleFileVolumeOperations(l, mode),
             (*un)(CFRunLoopRef, CFStringRef) = dlsym(RTLD_DEFAULT, "_FSUnscheduleFileVolumeOperations");
    CFRunLoopRef (*mainloop)(void) = dlsym(RTLD_DEFAULT, "CFRunLoopGetMain"), m = mainloop ? mainloop() : 0;
    if (!cl_tiger() && !cl_host_104() && un && m && m != l) {
        long a = un(m, kCFRunLoopCommonModes), b = un(m, kCFRunLoopDefaultMode);
        fprintf(stderr, "[classic] disks: answered by a thread of their own (%ld, %ld, %ld)\n", (long)r, a, b);
    }
    return r;
}
DYLD_INTERPOSE(cl_FSScheduleFileVolumeOperations, _FSScheduleFileVolumeOperations)

/* ---- CPS call log (CLASSIC_CPS_LOG=N: first N calls of each) ---- */
typedef long (*cps8)(long, long, long, long, long, long, long, long);
static int cps_lim = -1;

static int cps_on(int *n) {
    if (cps_lim < 0) {
        const char *v = cfg_get("CLASSIC_CPS_LOG");
        cps_lim = v ? atoi(v) : 0;
    }
    return ++*n <= cps_lim;
}

static void cl_exit_report_(const char *why);
extern long CPSDequeueServiceReq(long, long, long, long, long, long, long, long);
extern long CPSCompleteServiceReq(long, long, long, long, long, long, long, long);
static int cl_is_105(void);

/* TBE calls this once, as it exits after Mac OS 9's Restart, to start Classic again. 10.5 follows garbage in the
   request and crashes. Leave a note instead: Behistun Subsystem for Classic.app sees that TBE has gone and starts it.
 */
static long cl_CPSLaunchApplication(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_is_105() || cl_host_104()) {
        char p[64];
        int fd;
        snprintf(p, sizeof p, "/tmp/classic-%d.restart", (int)getuid());
        cl_as_user();
        unlink(p);
        fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd >= 0) close(fd);
        cl_as_root();
        fprintf(stderr, "[classic] Mac OS 9 was restarted: the Classic subsystem starts Classic again\n");
        return 0;
    }
    return CPSLaunchApplication(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CPSLaunchApplication, CPSLaunchApplication)

/* a Mac OS 9 application: a file with a resource fork, no 'carb' resource, not Mach-O. 10.5 answers -10828 for these;
   10.6 tries to start them itself and crashes. */
static int cl_is_os9_app(const char *path) {
    struct stat st;
    FSRef r;
    FSCatalogInfo ci;
    int fd;
    UInt32 m = 0;
    short rf;
    int os9;
    HFSUniStr255 rn;
    unsigned char *b;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return 0;
    if ((fd = open(path, O_RDONLY)) >= 0) {
        read(fd, &m, 4);
        close(fd);
    }
    if (m == 0xfeedface || m == 0xcefaedfe || m == 0xcafebabe || (m >> 16) == 0x2321) return 0;
    if (FSPathMakeRef((const UInt8 *)path, &r, 0) ||
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo | kFSCatInfoRsrcSizes, &ci, 0, 0, 0) || !ci.rsrcLogicalSize)
        return 0;
    FSGetResourceForkName(&rn);
    if (FSOpenFork(&r, rn.length, rn.unicode, fsRdPerm, &rf)) return 1;
    os9 = !(b = cl_rsrc(rf, ci.rsrcLogicalSize, 'carb', 0, NULL));
    free(b);
    FSCloseFork(rf);
    return os9;
}

/* Mac OS 9's print jobs on an Intel Mac with 10.4. LaserWriter 8 has the printer's little application (PrinterProxy)
   open the job, a file with PostScript in it. PrinterProxy looks for "%!PS" at the start and, on Intel, gets the four
   letters the wrong way round: it took the job for a text, and TextEdit printed a hundred pages of program. A name that
   ends with .ps convinces it too, so it gets a copy with one. (LaserWriter 8 still wants its own file: it says that it
   can't print when that is gone.) */
static int cl_name_jobs(AppleEvent *ae) {
    AEDescList in = {typeNull, 0}, out = {typeNull, 0};
    long n = 0, i;
    int hits = 0;
    OSStatus e;
    if (!cl_host_104() || AEGetParamDesc(ae, keyDirectObject, typeAEList, &in)) return 0;
    AECountItems(&in, &n);
    e = AECreateList(NULL, 0, 0, &out);
    for (i = 1; i <= n && !e; i++) {
        FSRef r;
        AEKeyword k;
        DescType t;
        Size sz;
        UInt8 path[1024];
        char to[1040], m[4] = "", *b;
        int fd;
        AliasHandle a = NULL;
        if ((e = AEGetNthPtr(&in, i, typeFSRef, &k, &t, &r, sizeof r, &sz)) ||
            (e = FSRefMakePath(&r, path, sizeof path)))
            break;
        b = strrchr((char *)path, '/');
        b = b ? b + 1 : (char *)path;
        if (!strncmp(b, "TemporaryCustom_PS_File", 23) && strcmp(b + strlen(b) - 3, ".ps") &&
            (fd = open((char *)path, O_RDONLY)) >= 0) {
            read(fd, m, 4);
            close(fd);
            snprintf(to, sizeof to, "%s.ps", path);
            if (!memcmp(m, "%!PS", 4)) {
                int j, o = -1, ok = 0;
                ssize_t got;
                char *buf = malloc(65536);
                for (j = 2; (o = open(to, O_WRONLY | O_CREAT | O_EXCL, 0600)) < 0 && errno == EEXIST && j < 1000; j++)
                    snprintf(to, sizeof to, "%s.%d.ps", path, j);
                if (buf && o >= 0 && (fd = open((char *)path, O_RDONLY)) >= 0) {
                    while ((got = read(fd, buf, 65536)) > 0 && write(o, buf, got) == got);
                    ok = !got;
                    close(fd);
                }
                if (o >= 0) close(o);
                free(buf);
                if (ok && !FSPathMakeRef((UInt8 *)to, &r, NULL))
                    hits++;
                else if (o >= 0)
                    unlink(to);
            }
        }
        if (!(e = FSNewAliasMinimal(&r, &a)) && a) {
            HLock((Handle)a);
            e = AEPutPtr(&out, 0, typeAlias, *a, GetHandleSize((Handle)a));
            DisposeHandle((Handle)a);
        }
    }
    if (hits && !e) e = AEPutParamDesc(ae, keyDirectObject, &out);
    if (hits) fprintf(stderr, "[print] a job of Mac OS 9 for PrinterProxy (%ld)\n", (long)e);
    AEDisposeDesc(&in);
    AEDisposeDesc(&out);
    return hits && !e;
}

int cl_paper_job(const char *app, unsigned long *b);

/* the same for the event in a launch request: flags (2: there is one), the flattened event, its size, 'aevt' */
static void cl_name_launch_jobs(const char *path, unsigned long *b) {
    AppleEvent ae = {typeNull, 0};
    Size n = 0;
    static char *mine;
    const char *x = path ? strrchr(path, '/') : 0;
    if (!cl_host_104() || !x || strcmp(x, "/PrinterProxy") || (unsigned long)b < 0x1000 || !(b[0] & 2) ||
        b[3] != 'aevt' || AEUnflattenDesc((Ptr)b[1], &ae))
        return;
    if (cl_name_jobs(&ae)) {
        free(mine);
        n = AESizeOfFlattenedDesc(&ae);
        if ((mine = malloc(n)) && !AEFlattenDesc(&ae, mine, n, &n)) {
            b[1] = (unsigned long)mine;
            b[2] = n;
        }
    }
    AEDisposeDesc(&ae);
}

/* Mac OS 9 offers everything it launches (Apple menu items...) to the host first. For a Mac OS 9 program 10.4 answers
   1027 and Mac OS 9 launches it itself; 10.5's LaunchServices says kLSNoClassicEnvironmentErr, which Mac OS 9 takes
   for a failure. */
static long cl_CPSPBLaunchApplication(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int n;
    cl_name_launch_jobs((const char *)a, (unsigned long *)e);
    long r0 = cl_paper_job((const char *)a, (unsigned long *)e) ? 0
              : a && cl_is_os9_app((const char *)a)             ? -10828
                                                                : CPSPBLaunchApplication(a, b, c, d, e, f, g, h),
         r = r0 == -10828 ? 1027 : r0;
    if (cps_on(&n) || r != r0) {
        fprintf(
            stderr, "[cps] <%s> CPSPBLaunchApplication(0x%lx, 0x%lx, 0x%lx, 0x%lx) = %ld", cl_curapp(), a, b, c, d, r);
        if (a > 0x1000 && a < 0xf0000000 && (a & 3) == 0) {
            unsigned long *p = (unsigned long *)a;
            fprintf(stderr, "  [*a: %lx %lx]", p[0], p[1]);
        }
        fputc(10, stderr);
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSPBLaunchApplication, CPSPBLaunchApplication)
extern long CPSMarkChildWindow(long, long, long, long, long, long, long, long);
static int cl_is_105(void);
/* 10.4 tied each window to its Classic child process (CPSMarkChildWindow) and removed a child's windows when it
   went away; 10.5 returns -600 (Behistun another number). Remember the owner ourselves (see CPSUnregisterChild). */
#define CL_NWIN 512 /* Classic's windows, all programs together */

static struct {
    long wid;
    UInt32 low;
    unsigned char t[64];
} cl_wowner[CL_NWIN];

static int cl_nwowner;

static long cl_CPSMarkChildWindow(long a, long b, long c, long d, long e, long f, long g, long h) {
    CL_PSN_IN(b) static int n;
    long r = CPSMarkChildWindow(a, b, c, d, e, f, g, h);
    UInt32 low = ((unsigned long)b > 0x1000 && (b & 3) == 0) ? ((UInt32 *)b)[1] : 0;
    if (cps_on(&n) || cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[cps] CPSMarkChildWindow(0x%lx, %lx, %lx, %lx; psn %lx) = %ld <%s>\n", a, b, c, d,
            (unsigned long)low, r, cl_curapp());
    if ((cl_is_105() || (cl_tiger() && !r)) && low && (low & 0xffff) == 1) {
        int i;
        for (i = 0; i < cl_nwowner && cl_wowner[i].wid != a; i++);
        if (i == cl_nwowner && cl_nwowner < CL_NWIN) cl_nwowner++;
        if (i < CL_NWIN) {
            cl_wowner[i].wid = a;
            cl_wowner[i].low = low;
            cl_wowner[i].t[0] = 255;
        }
        return 0;
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSMarkChildWindow, CPSMarkChildWindow)
extern long CPSOverrideKeyRegistration(long, long, long, long, long, long, long, long);

static long cl_CPSOverrideKeyRegistration(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int n;
    long r = CPSOverrideKeyRegistration(a, b, c, d, e, f, g, h);
    if (cps_on(&n)) {
        fprintf(stderr, "[cps] CPSOverrideKeyRegistration(0x%lx, 0x%lx, 0x%lx, 0x%lx) = %ld", a, b, c, d, r);
        if (a > 0x1000 && a < 0xf0000000 && (a & 3) == 0) {
            unsigned long *p = (unsigned long *)a;
            fprintf(stderr, "  [*a: %lx %lx]", p[0], p[1]);
        }
        fputc(10, stderr);
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSOverrideKeyRegistration, CPSOverrideKeyRegistration)
extern long CPSUnoverrideKeyRegistration(long, long, long, long, long, long, long, long);

static long cl_CPSUnoverrideKeyRegistration(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int n;
    long r = CPSUnoverrideKeyRegistration(a, b, c, d, e, f, g, h);
    if (cps_on(&n)) {
        fprintf(stderr, "[cps] CPSUnoverrideKeyRegistration(0x%lx, 0x%lx, 0x%lx, 0x%lx) = %ld", a, b, c, d, r);
        if (a > 0x1000 && a < 0xf0000000 && (a & 3) == 0) {
            unsigned long *p = (unsigned long *)a;
            fprintf(stderr, "  [*a: %lx %lx]", p[0], p[1]);
        }
        fputc(10, stderr);
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSUnoverrideKeyRegistration, CPSUnoverrideKeyRegistration)

/* Mac OS X applications that Mac OS 9 has "quit" (cl_finder_quits_host) stay out of its list for a minute: Corel's
   installer asked those it still found there again and again. If something still waits after that, it asks again */
static struct {
    UInt32 low;
    time_t t;
} cl_gone[64];

static void cl_gone_add(UInt32 low) {
    int i, k = 0;
    for (i = 0; i < 64; i++) {
        if (cl_gone[i].low == low) {
            k = i;
            break;
        }
        if (cl_gone[i].t < cl_gone[k].t) k = i;
    }
    cl_gone[k].low = low;
    cl_gone[k].t = time(0);
}

static int cl_is_gone(UInt32 low) {
    int i;
    for (i = 0; i < 64; i++)
        if (cl_gone[i].low == low && time(0) - cl_gone[i].t < 60) return 1;
    return 0;
}

/* TBE itself isn't in the process list on 10.4; on 10.5 it is (type '????', no name): leave it out. */
static int cl_skip_self(const ProcessSerialNumber *p) {
    static int on = -1;
    pid_t pid = 0;
    if (on < 0) {
        const char *v = cfg_get("CLASSIC_LIST_TBE");
        on = !(v && atoi(v));
    }
    if (!on || GetProcessPID(p, &pid)) return 0;
    if (pid == getpid() || (!p->highLongOfPSN && cl_is_gone(p->lowLongOfPSN))) return 1;
    { /* nor the Dock stand-ins of the Mac OS 9 applications: Mac OS 9's own menu lists the real ones already */

        static struct {
            pid_t pid;
            int proxy;
        } c[64];

        static int n;
        int i;
        for (i = 0; i < 64; i++)
            if (c[i].pid == pid) return c[i].proxy;
        {
            struct kinfo_proc k;
            size_t l = sizeof k;
            int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid}, y;
            if (sysctl(mib, 4, &k, &l, 0, 0) || l < sizeof k) return 0;
            y = !strncmp(k.kp_proc.p_comm, "ClassicDockProxy", 15) /* 10.5 leaves out the 16th letter on Intel */;
            /* it may not have its own name yet: look again */
            if (!y && time(0) - k.kp_proc.p_starttime.tv_sec < 15) return 0;
            i = n++ & 63;
            c[i].proxy = y;
            c[i].pid = pid;
            return y;
        }
    }
}

static long cl_CPSGetNextProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int n;
    long r;
    if (a) ((ProcessSerialNumber *)a)->lowLongOfPSN = cl_psn_to_host(((ProcessSerialNumber *)a)->lowLongOfPSN);
    r = CPSGetNextProcess(a, b, c, d, e, f, g, h);
    while (r == 0 && a && cl_skip_self((ProcessSerialNumber *)a)) r = CPSGetNextProcess(a, b, c, d, e, f, g, h);
    if (r == 0) cl_psn_out(a);
    if (cps_on(&n)) {
        fprintf(stderr, "[cps] CPSGetNextProcess(0x%lx, 0x%lx, 0x%lx, 0x%lx) = %ld", a, b, c, d, r);
        if (a > 0x1000 && a < 0xf0000000 && (a & 3) == 0) {
            unsigned long *p = (unsigned long *)a;
            fprintf(stderr, "  [*a: %lx %lx]", p[0], p[1]);
        }
        fputc(10, stderr);
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSGetNextProcess, CPSGetNextProcess)

/* ---- the Classic subsystem launch requests: 10.5's window server never queues Classic service requests, so we do.
   Request layout (as dequeued on 10.4): +0 type (0 = launch), +4 id, +8/+c requester PSN, +10 flags (0x00070000),
   +18 data (vm_allocate'd, TBE vm_deallocates it) = POSIX path of the app, +1c data size, +20/+24 PSN. ---- */
extern void sys_icache_invalidate(void *, size_t);

/* type 0: launch path; 2/3: hide/show the child low */
struct cl_req {
    UInt32 type, low;
    char path[1024];
};
static struct cl_req cl_requests[32];
static int cl_requests_head, cl_requests_tail;
static pthread_mutex_t cl_qm = PTHREAD_MUTEX_INITIALIZER;
/* Hide Others: the application that stays */
static UInt32 cl_keep_low;
static time_t cl_keep_until;
static volatile int cl_keep_step;

static void cl_tell_proxy(UInt32 low, int hidden) {
    char b[16];
    CFStringRef o;
    snprintf(b, sizeof b, "%lx", (unsigned long)low);
    o = CFStringCreateWithCString(0, b, kCFStringEncodingASCII);
    CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(),
        hidden ? CFSTR("io.github.behistun.classic.hidden") : CFSTR("io.github.behistun.classic.shown"), o, 0, true);
    CFRelease(o);
}

/* hide/show requests Mac OS 9 is working on */
static struct {
    UInt32 id, low;
    int hide;
} cl_hs_req[32];

static void cl_set_hidden(UInt32 low, int on);
static UInt32 cl_next_id = 0x43530001; /* 'CS' 0001 */

static int cl_dequeue(struct cl_req *out) {
    int ok = 0;
    pthread_mutex_lock(&cl_qm);
    if (cl_requests_head != cl_requests_tail) {
        *out = cl_requests[cl_requests_head];
        cl_requests_head = (cl_requests_head + 1) % 32;
        ok = 1;
    }
    pthread_mutex_unlock(&cl_qm);
    return ok;
}

static volatile double cl_done_at; /* when Mac OS 9 had last finished opening something */
static volatile double cl_term_at; /* when Mac OS 9 was told to end a program by force */
/* the application that was forced to quit last: once only, ending it again while Mac OS 9 is still at it hangs Mac OS 9
 */
static UInt32 cl_killed;
/* Mac OS 9 crashes when it is told to open or end something while it is still ending an application: one at a time */
static struct cl_child *cl_kid(UInt32 low);
static volatile UInt32 cl_out_id;
static volatile double cl_out_t;
static char cl_out_name[256];
static volatile double cl_kill_end, cl_kill_start;

static void cl_settle(void) {
    double t0 = cl_now();
    int b;
    do {
        pthread_mutex_lock(&cl_qm);
        b = cl_requests_head != cl_requests_tail || cl_out_id;
        pthread_mutex_unlock(&cl_qm);
        if (cl_kill_end < cl_kill_start && cl_now() - cl_kill_start < 14)
            b = 1;
        else if (cl_now() - cl_kill_end < 1.5)
            b = 1;
        if (cl_now() - cl_mode_time < 8) b = 1;
        if (b) usleep(100000);
    } while (b && cl_now() - t0 < 15);
}

static void cl_enqueue_req(UInt32 type, UInt32 low, const char *path) {
    pthread_mutex_lock(&cl_qm);
    if ((cl_requests_tail + 1) % 32 != cl_requests_head) {
        cl_requests[cl_requests_tail].type = type;
        cl_requests[cl_requests_tail].low = low;
        strlcpy(cl_requests[cl_requests_tail].path, path, sizeof cl_requests[cl_requests_tail].path);
        cl_requests_tail = (cl_requests_tail + 1) % 32;
    }
    pthread_mutex_unlock(&cl_qm);
}

static void cl_enqueue(const char *path) {
    cl_enqueue_req(0, 0, path);
}

extern long CPSDequeueServiceReq(long, long, long, long, long, long, long, long);
extern long CPSCompleteServiceReq(long, long, long, long, long, long, long, long);
/* is Mac OS 9 running this program just now? (its name there has 31 characters at most; compared up to the first that
 * isn't ASCII) */
static const char *cl_kid_name(UInt32 low);
static const char *cl_curapp(void);

static int cl_is_cur(UInt32 low) {
    const char *k = cl_kid_name(low), *c = cl_curapp();
    int i;
    for (i = 0; i < 31 && k[i] && !(k[i] & 0x80) && c[i] != '?'; i++)
        if (k[i] != c[i] && !(k[i] == ':' && c[i] == '/')) return 0;
    return i == 31 || k[i] || !c[i];
}

/* A program has to end itself: when another one that happens to run takes the request, Mac OS 9 takes the program's
   memory away in the middle of ending it, and then crashes or opens nothing any more. So the request waits for its
   program (cl_kill_check asks again), for a while. */
static volatile int cl_kill_early;

static int cl_kill_waits(void) {
    int w;
    pthread_mutex_lock(&cl_qm);
    w = cl_requests_head != cl_requests_tail && cl_requests[cl_requests_head].type == 1 &&
        cl_now() - cl_kill_start < 8 && cl_kid(cl_requests[cl_requests_head].low) &&
        !cl_is_cur(cl_requests[cl_requests_head].low);
    pthread_mutex_unlock(&cl_qm);
    if (w) cl_kill_early = 1;
    return w;
}

/* TBE asks for its next job. Hands out what cl_launch_thread has queued (0: open a file, 1: end, 2: hide, 3: show a
   program), or else what the system has. */
static long cl_CPSDequeueServiceReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    struct cl_req rq;
    if (a && !cl_kill_waits() && cl_dequeue(&rq)) {
        UInt32 *r = (UInt32 *)a;
        vm_address_t buf = 0;
        size_t len = strlen(rq.path);
        if (rq.type) { /* +8/+c: the process to terminate, hide or show */
            if (rq.type == 1) cl_term_at = cl_now();
            memset(r, 0, 0x28);
            r[0] = rq.type;
            r[1] = cl_next_id++;
            r[3] = rq.low;
            if (rq.type != 1) cl_hs_req[r[1] % 32].id = r[1];
            cl_hs_req[r[1] % 32].low = rq.low;
            cl_hs_req[r[1] % 32].hide = rq.type == 2;
            fprintf(stderr, "[classic] service request %08lx: %s child %lx (in %s)\n", (unsigned long)r[1],
                rq.type == 1   ? "terminate"
                : rq.type == 2 ? "hide"
                               : "show",
                (unsigned long)rq.low, cl_curapp());
            cl_out_name[0] = 0;
            cl_out_t = cl_now();
            cl_out_id = r[1];
            return 0;
        }
        if (vm_allocate(mach_task_self(), &buf, len, TRUE) == KERN_SUCCESS) {
            memcpy((void *)buf, rq.path, len);
            memset(r, 0, 0x28);
            r[0] = 0;
            r[1] = cl_next_id++;
            r[4] = 0x00070000;
            r[6] = (UInt32)buf;
            r[7] = len;
            fprintf(stderr, "[classic] service request %08lx: launch \"%s\"\n", (unsigned long)r[1], rq.path);
            strlcpy(cl_out_name, strrchr(rq.path, '/') ? strrchr(rq.path, '/') + 1 : rq.path, sizeof cl_out_name);
            cl_out_t = cl_now();
            cl_out_id = r[1];
            return 0;
        }
    }
    {
        long res = CPSDequeueServiceReq(a, b, c, d, e, f, g, h);
        if (res == 0 && a && ((UInt32 *)a)[0] == 1) {
            cl_killed = ((UInt32 *)a)[3];
            cl_term_at = cl_now();
        }
        if (res == 0 && a && cfg_get("CLASSIC_CPS_LOG")) dump_mem("CPSDequeueServiceReq buffer (native)", a, 64);
        return res;
    }
}
DYLD_INTERPOSE(cl_CPSDequeueServiceReq, CPSDequeueServiceReq)

/* Mac OS 9 asks the host to open items it can't open itself - Apple menu items, Control Panels and other Finder
   jobs that Classic Support hands to Mac OS X - with LSOpenCFURLRef. On 10.5 LaunchServices refuses anything that
   needs Classic (kLSNoClassicEnvironmentErr, -10828), so take those back into Classic ourselves. */
static long cl_LSOpenCFURLRef(CFURLRef u, CFURLRef *out) {
    long r = LSOpenCFURLRef(u, out);
    char p[1024] = "";
    if (u) CFURLGetFileSystemRepresentation(u, true, (UInt8 *)p, sizeof p);
    fprintf(stderr, "[classic] LSOpenCFURLRef(\"%s\") = %ld\n", p, r);
    if (r == -10828 && p[0]) {
        /* not here: this runs on Mac OS 9's own thread, which has to keep running to launch the item. Hand the
           path to the FIFO thread, as the Classic subsystem would. */
        char fifo[64], line[1100];
        int fd, n;
        snprintf(fifo, sizeof fifo, "/tmp/classic-%d.fifo", (int)getuid());
        n = snprintf(line, sizeof line, "%s\n", p);
        if ((fd = open(fifo, O_WRONLY | O_NONBLOCK)) >= 0) {
            r = write(fd, line, n) == n ? 0 : -10828;
            close(fd);
        }
        fprintf(stderr, "[classic]   opened in Classic: %ld\n", r);
    }
    return r;
}
DYLD_INTERPOSE(cl_LSOpenCFURLRef, LSOpenCFURLRef)

static long cl_CPSCompleteServiceReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cfg_get("CLASSIC_GFX_LOG") && cl_term_at && cl_now() - cl_term_at < 5) cl_exit_report_("done");
    if ((a & 0xffff0000) == 0x43530000) {
        fprintf(stderr, "[classic] service request %08lx completed: %ld (in %s, %.2f)\n", a, b, cl_curapp(), cl_now());
        if (cl_out_id == (UInt32)a) {
            cl_out_id = 0;
            cl_done_at = cl_now();
        }
        /* the window server does this on 10.4 */
        if (cl_hs_req[a % 32].id == (UInt32)a) {
            cl_hs_req[a % 32].id = 0;
            if (!b) cl_set_hidden(cl_hs_req[a % 32].low, cl_hs_req[a % 32].hide);
        }
        return 0;
    }
    return CPSCompleteServiceReq(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CPSCompleteServiceReq, CPSCompleteServiceReq)

/* Per-user control files: <dir>/classic-<uid>.fifo takes paths to open in Classic, one per line;
   <dir>/classic-<uid>.ready exists while Mac OS 9 is up (written when the Finder stand-in registers). */
static int cl_clip_alerts = -1;

static const char *cl_fifo_path(void) {
    static char p[128];
    if (!p[0]) snprintf(p, sizeof p, "/tmp/classic-%d.fifo", (int)getuid());
    return p;
}

static void cl_quit_child(UInt32 low);

static const char *cl_ready_path(void) {
    static char p[128];
    if (!p[0]) snprintf(p, sizeof p, "/tmp/classic-%d.ready", (int)getuid());
    return p;
}

static const char *cl_asleep_path(void) {
    static char p[128];
    if (!p[0]) snprintf(p, sizeof p, "/tmp/classic-%d.asleep", (int)getuid());
    return p;
}

static void cl_colors_file(int bits) /* for the pane on 10.4: the number of colours, if it isn't millions */
{
    char p[128], b[8];
    int fd;
    if (!cl_tiger()) return;
    snprintf(p, sizeof p, "/tmp/classic-%d.colors", (int)getuid());
    cl_as_user();
    unlink(p);
    if (bits != 32 && (fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600)) >= 0) {
        write(fd, b, snprintf(b, sizeof b, "%d\n", bits));
        close(fd);
    }
    cl_as_root();
}

static const char *cl_curapp(void);
/* Classic ends by itself: which way it went (a developer's log only) */
static void cl_exit_report_(const char *why);

static void cl_exit_report(void) {
    cl_exit_report_("exit");
}

static void cl_exit_report_(const char *why) {
    UInt32 sp = (UInt32)__builtin_frame_address(0), b[3];
    vm_size_t got;
    int i;
    fprintf(stderr, "[%s] in %s, main thread %d\n", why, cl_curapp(), pthread_main_np());
    for (i = 0; i < 30 && sp; i++) {
        got = 0;
        if (vm_read_overwrite(mach_task_self(), sp, 12, (vm_address_t)b, &got) || got != 12) break;
        fprintf(stderr, "[%s] frame %08lx lr %08lx\n", why, (unsigned long)sp, (unsigned long)b[2]);
        if (b[0] <= sp) break;
        sp = b[0];
    }
}

static void cl_ready_cleanup(void) {
    char p[128];
    cl_exit_report();
    cl_colors_file(32);
    snprintf(p, sizeof p, "/tmp/classic-%d.apps", (int)getuid());
    cl_as_user();
    unlink(cl_ready_path());
    unlink(cl_asleep_path());
    unlink(cl_fifo_path());
    unlink(p);
    cl_as_root();
}

static void cl_mark_ready(UInt32 fndr) { /* line 1: TBE's pid; line 2: the Finder stand-in's (Classic Support's) fake
                                            PSN, for Classic.prefPane/.menu */
    int fd;
    cl_as_user();
    fd = open(cl_ready_path(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    cl_as_root();
    if (fd >= 0) {
        char b[64];
        int n = snprintf(b, sizeof b, "%d\n%lx\n", (int)getpid(), (unsigned long)fndr);
        write(fd, b, n);
        fchown(fd, getuid(), getgid());
        close(fd);
    }
    atexit(cl_ready_cleanup);
}

typedef long (*bal_do_service_fn)(void);
#define TBE_DoServiceRequests ((bal_do_service_fn)0x5e04e228)
static struct cl_child *cl_kid_by_type(OSType type);
static OSStatus cl_open_document(const char *path);
static OSStatus cl_open_with(const char *app, const char *doc);
static void cl_ae_relay(const char *req, const char *rep, UInt32 low);
static int cl_kids_used(int i);
static struct cl_child *cl_kid_at(int i);
static void cl_front_request(unsigned long low);
static int cl_open_running(const char *path);
static void cl_colors(int bits);
static void cl_awake(void);
static void cl_synth(UInt32 type, UInt16 sub, UInt32 low);
static void cl_poke(void);
static int cl_child_hidden(UInt32 low), cl_is_child(UInt32 low);
struct cl_child;
static OSStatus cl_send_simple_ae(struct cl_child *k, AEEventClass cls, AEEventID id);
static struct cl_child *cl_kid_by_type(OSType type);
static void *cl_fb_base_ext(void);
static void cl_finder_start(void);
static void cl_finder_window(int if_none);
/* is this call made for the real Mac OS 9 Finder? (While Mac OS 9 starts, its Process Manager runs under the name
 * "Finder" too.) */
static int cl_in_finder(void);
static void cl_quit_kid(int i);
static void cl_finder_port_name(void);
static void cl_end_front(UInt32 low);
static void *cl_finder_switch(void *on);

static void cl_finder_toggle(int on) {
    pthread_t t;
    if (!pthread_create(&t, 0, cl_finder_switch, (void *)(long)on)) pthread_detach(t);
}

static const char *cl_kid_name(UInt32 low);
static const char *cl_curapp(void);
static UInt32 cl_kid_low(int i);
static void cl_tiger_front(UInt32 low);
static volatile double cl_finder_front, cl_finder_born; /* when it came to the front, when it started */
static int cl_finder_ran; /* the real Finder has run since Classic started */
static OSType cl_kid_type(int i);
static int cl_kids_used_any(int i);
static int cl_app_type(OSType t);

/* applications (and Classic desk accessories / appe) are launched by service request, everything else via odoc */
static int cl_is_application(const char *path) {
    FSRef ref;
    FSCatalogInfo ci;
    FileInfo *fi = (FileInfo *)ci.finderInfo;
    if (FSPathMakeRef((const UInt8 *)path, &ref, NULL)) return 1;
    if (FSGetCatalogInfo(&ref, kFSCatInfoFinderInfo | kFSCatInfoNodeFlags, &ci, NULL, NULL, NULL)) return 1;
    if (ci.nodeFlags & kFSNodeIsDirectoryMask) return 0;
    return fi->fileType == 'APPL' || fi->fileType == 'appe' || fi->fileType == 'APPC' || fi->fileType == 'APPD' ||
           fi->fileType == 'dfil' || fi->fileType == 'cdev' || fi->fileType == 'FNDR';
}

/* Mac OS 9 says it is ready before its last startup step, Classic Support UI, has run. A program that opens in between
   and changes the number of colours does so behind our back, and its picture comes out garbled. The Intel version,
   which starts more slowly, runs into that when a program is opened to start Classic: programs wait there until that
   step is over. */
static volatile time_t cl_ready_at, cl_csui_done;
static UInt32 cl_front_low;

static int cl_csui_runs(void) {
    int i;
    for (i = 0; i < 256; i++)
        if (cl_kids_used_any(i) && cl_kid_type(i) == 'csui') return 1;
    return 0;
}

static volatile uint64_t cl_idled;

static void cl_wait_started(void) {
    static int intel = -1;
    int i, calm = 0;
    uint64_t was = cl_idled, at = mach_absolute_time();
    if (intel < 0) intel = dlsym(RTLD_DEFAULT, "classic_picture_diff") != 0;
    if (!intel || cl_csui_done == 1) return;
    for (i = 0; i < 200; i++) {
        time_t now = time(0);
        if (cl_csui_done && now > cl_csui_done + 1) break;
        /* it didn't come (on a slow Mac it takes more than half a minute) */
        if (cl_ready_at && now > cl_ready_at + 70) break;
        { /* it only comes when Classic Startup isn't there. Otherwise: when Mac OS 9 has had little to do for a second
           */
            uint64_t t = mach_absolute_time(), d = cl_idled;
            calm = d - was > (t - at) / 2 ? calm + 1 : 0;
            was = d;
            at = t;
            if (cl_ready_at && now > cl_ready_at + 5 && !cl_csui_runs() && (calm >= 2 || now > cl_ready_at + 30)) break;
        }
        usleep(500000);
    }
    cl_csui_done = 1;
}

/* until Mac OS 9 has had little to do for a second, but not longer than this */
static void cl_calm(double max) {
    double end = cl_now() + max;
    int calm = 0;
    uint64_t was = cl_idled, at = mach_absolute_time(), t, d;
    while (cl_now() < end && calm < 4) {
        usleep(250000);
        t = mach_absolute_time();
        d = cl_idled;
        calm = d - was > (t - at) / 2 ? calm + 1 : 0;
        was = d;
        at = t;
    }
}

/* End an application: bring it to the front first and wait until it is there and at rest. Mac OS 9 (10.4's too) crashes
   or hangs when one that isn't in front is ended; and one that is just putting up a dialog stays, and after a second
   time Mac OS 9 opens nothing any more. */
static void cl_end_front(UInt32 low) {
    int n = 0, same = 0;
    cl_front_low = low;
    cl_synth(0x15, 2, low);
    cl_poke();
    usleep(500000);
    while (n++ < 80 && same < 10) {
        usleep(100000);
        same += cl_is_cur(low);
    }
    cl_calm(6);
    if (!cl_is_child(low) && !cl_kid(low)) return;
    /* handled in TBE's own event loop, not on this thread */
    cl_killed = low;
    cl_kill_start = cl_now();
    cl_enqueue_req(1, low, "");
    cl_synth(0x15, 0x10, low);
    cl_poke();
}

static void cl_event_record(const char *hex);

/* Classic Startup, which shows Mac OS 9 starting up, is opened at the same time as this: wait until it is there. TBE
 * asks once */

static kern_return_t cl_bootstrap_look_up(mach_port_t bp, char *name, mach_port_t *port) {
    kern_return_t r = bootstrap_look_up(bp, name, port);
    int i;
    if (r && name && !strcmp(name, "Classic_Helper") && getenv("CLASSIC_STARTUP")) {
        /* (the first time ever, Tiger's font server looks at all fonts first: 12 s) */
        for (i = 0; i < 800 && r; i++) {
            usleep(50000);
            r = bootstrap_look_up(bp, name, port);
        }
        fprintf(stderr, "[classic] Classic Startup: %d after %d ms\n", r, i * 50);
        unsetenv("CLASSIC_STARTUP");
    }
    return r;
}
DYLD_INTERPOSE(cl_bootstrap_look_up, bootstrap_look_up)

/* Reads the command pipe, where Behistun Subsystem for Classic and the Dock stand-ins write one request a line: the
   path of something to open, or a command that begins with "!". The commands that look into memory are for
   debugging and off unless CLASSIC_DEBUG_COMMANDS=1. */
static void *cl_launch_thread(void *arg) {
    const char *fifo = cl_fifo_path();
    cl_as_user();
    unlink(cl_asleep_path());
    unlink(fifo);
    mkfifo(fifo, 0600);
    cl_as_root();
    fprintf(stderr, "[classic] launch requests: %s\n", fifo);
    for (;;) {
        char line[1100];
        FILE *f;
        cl_as_user();
        f = fopen(fifo, "r");
        cl_as_root();
        if (!f) {
            sleep(1);
            continue;
        }
        while (fgets(line, sizeof line, f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            if (!n) continue;
            if (line[0] == '!') { /* commands */
                /* the others read and write this (root) process's memory: only if root said so in shim.conf */
                if (strcmp(line, "!quitapps") && strncmp(line, "!quit ", 6) && strncmp(line, "!kill ", 6) &&
                    strncmp(line, "!front ", 7) && strncmp(line, "!hide ", 6) && strncmp(line, "!show ", 6) &&
                    strncmp(line, "!openwith ", 10) && strncmp(line, "!aerelay ", 9) && strcmp(line, "!finder on") &&
                    strcmp(line, "!finder off") && strncmp(line, "!colors ", 8) && strncmp(line, "!clipalerts ", 12) &&
                    strcmp(line, "!finderwin") && strcmp(line, "!finderdock") && strncmp(line, "!event ", 7) &&
                    strncmp(line, "!rebuild ", 9)) {
                    const char *dbg = cfg_get("CLASSIC_DEBUG_COMMANDS");
                    if (!dbg || dbg[0] != '1') {
                        fprintf(stderr, "[classic] \"%.20s\": debugging commands are off\n", line);
                        continue;
                    }
                }
                int x, y, w, hh;
                unsigned int col;
                if (!strcmp(line, "!quitapps")) { /* ask every Mac OS 9 application to quit (they may ask to save) */
                    /* not the Finder: it has nothing to save, and ending it by force can stop all of Mac OS 9 */
                    int i;
                    for (i = 0; i < 256; i++)
                        if (cl_kids_used(i) && cl_kid_type(i) != 'FNDR') cl_quit_kid(i);
                    continue;
                }
                /* the pane's checkbox */
                if (!strcmp(line, "!finder on")) {
                    cl_finder_toggle(1);
                    continue;
                }
                /* it can only be ended by force, and that can stop Mac OS 9: not while something else is open. Then it
                 * is hidden, and gone when Classic starts the next time */
                if (!strcmp(line, "!finder off")) {
                    int i, others = 0;
                    for (i = 0; i < 256; i++)
                        if (cl_kids_used(i) && cl_kid_type(i) != 'FNDR' && cl_app_type(cl_kid_type(i))) others++;
                    for (i = 0; i < 256; i++)
                        if (cl_kids_used(i) && cl_kid_type(i) == 'FNDR') {
                            if (!others)
                                cl_quit_kid(i);
                            else {
                                fprintf(stderr,
                                    "[classic] %d other(s) open: the Mac OS 9 Finder is hidden, not ended\n", others);
                                cl_enqueue_req(2, cl_kid_low(i), "");
                                cl_poke();
                            }
                        }
                    if (!others) cl_finder_toggle(0);
                    continue;
                }
                /* chosen in the Classic subsystem: bits per pixel */
                if (!strncmp(line, "!colors ", 8)) {
                    cl_colors(atoi(line + 8));
                    continue;
                }
                /* File > Hide Clipboard Alerts */
                if (!strncmp(line, "!clipalerts ", 12)) {
                    cl_clip_alerts = atoi(line + 12);
                    continue;
                }
                /* "Open Mac OS 9 Finder Window" */
                if (!strcmp(line, "!finderwin")) {
                    cl_finder_window(0);
                    continue;
                }
                /* its Dock icon was clicked */
                if (!strcmp(line, "!finderdock")) {
                    cl_finder_window(1);
                    continue;
                }
                if (!strncmp(line, "!rebuild ", 9)) { /* the pane's Rebuild Desktop, on Intel */
                    FSRef r3;
                    FSCatalogInfo c3;
                    static DTPBRec dp3;
                    if (FSPathMakeRef((const UInt8 *)line + 9, &r3, 0) ||
                        FSGetCatalogInfo(&r3, kFSCatInfoVolume, &c3, 0, 0, 0))
                        continue;
                    memset(&dp3, 0, sizeof dp3);
                    dp3.ioVRefNum = c3.volume;
                    fprintf(stderr, "[classic] rebuild the desktop of %s: %d\n", line + 9, PBDTRebuildAsync(&dp3));
                    continue;
                }
                /* a click or key in the startup window (Classic Startup) */
                if (!strncmp(line, "!event ", 7)) {
                    cl_event_record(line + 7);
                    continue;
                }
                /* Force Quit of its Dock icon: as on 10.4, Mac OS 9 ends the application */
                if (!strncmp(line, "!kill ", 6)) {
                    UInt32 low = strtoul(line + 6, 0, 16);
                    if (cl_is_child(low) && (low != cl_killed || cl_now() - cl_kill_start > 16)) {
                        /* one that is still starting would stay half-started */
                        {
                            double t = cl_now() + 25;
                            while (cl_now() < t &&
                                   (cl_out_id || cl_now() - cl_child_start < 3 || cl_now() - cl_done_at < 3))
                                usleep(200000);
                        }
                        if (low != cl_killed) cl_settle();
                        if (!cl_is_child(low)) continue;
                        cl_end_front(low);
                    }
                    continue;
                }
                if (!strncmp(line, "!quit ", 6)) { /* ask one Mac OS 9 application to quit (Dock icon's Quit) */
                    {
                        UInt32 q = (UInt32)strtoul(line + 6, 0, 16);
                        int i, f = 0;
                        for (i = 0; i < 256; i++)
                            if (cl_kids_used(i) && cl_kid_type(i) == 'FNDR' && cl_kid_low(i) == q) {
                                cl_quit_kid(i);
                                f = 1;
                            }
                        if (!f) {
                            double t = cl_now() + 5;
                            while (cl_now() - cl_child_start < 4 && cl_now() < t) usleep(100000);
                            cl_quit_child(q);
                        }
                    }
                    continue;
                }
                if (!strncmp(line, "!find ", 6)) { /* look for a string in Mac OS 9's memory */
                    static char ck[65536 + 64];
                    unsigned long ad2;
                    vm_size_t g2;
                    int hits = 0;
                    size_t L2 = strlen(line + 6);
                    for (ad2 = 0; ad2 < 0x20000000 && hits < 12; ad2 += 65536) {
                        unsigned long q2;
                        g2 = 0;
                        if (vm_read_overwrite(mach_task_self(), ad2, 65536, (vm_address_t)ck, &g2) != KERN_SUCCESS)
                            continue;
                        for (q2 = 0; q2 + L2 <= g2 && hits < 12; q2++)
                            if (ck[q2] == line[6] && !memcmp(ck + q2, line + 6, L2)) {
                                hits++;
                                dump_mem("find", (ad2 + q2) & ~15UL, 160);
                            }
                    }
                    fprintf(stderr, "[find] %d hits for \"%s\"\n", hits, line + 6);
                    continue;
                }
                if (!strncmp(line, "!poke ", 6)) { /* "!poke addr word": change a word of Mac OS 9 code (debugging) */
                    char *e3;
                    unsigned long a3 = strtoul(line + 6, &e3, 16), w3 = strtoul(e3, 0, 16);
                    kern_return_t kr = vm_protect(mach_task_self(), a3 & ~4095UL, 4096, 0,
                        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY);
                    if (!kr) *(volatile unsigned long *)a3 = w3;
                    sys_icache_invalidate((void *)a3, 4);
                    fprintf(stderr, "[poke] %08lx = %08lx (%d)\n", a3, w3, kr);
                    continue;
                }
                if (!strncmp(line, "!findw ", 7)) { /* "!findw w w ...": look for words in Mac OS 9's memory */
                    static char ck[65536];
                    unsigned long pw[8], ad2, q2;
                    int np = 0, hits = 0;
                    char *e3 = line + 7;
                    vm_size_t g2;
                    while (np < 8 && *e3) {
                        char *b3 = e3;
                        pw[np] = strtoul(b3, &e3, 16);
                        if (e3 == b3) break;
                        np++;
                    }
                    for (ad2 = 0; np && ad2 < 0x90000000 && hits < 12; ad2 += 65536) {
                        g2 = 0;
                        if (vm_read_overwrite(mach_task_self(), ad2, 65536, (vm_address_t)ck, &g2) != KERN_SUCCESS)
                            continue;
                        for (q2 = 0; q2 + 4 * np <= g2; q2 += 4)
                            if (!memcmp(ck + q2, pw, 4 * np)) {
                                hits++;
                                fprintf(stderr, "[findw] %08lx\n", ad2 + q2);
                            }
                    }
                    fprintf(stderr, "[findw] %d hits\n", hits);
                    continue;
                }
                /* "!probe zone addr": count passes through a Mac OS 9 PowerPC instruction (not a branch) and keep r3-r6
                   and the caller's r31, by a detour through memory allocated from zone up, which must be within 32 MB
                   of addr (0x41002000). "!probes" lists them. */
                if (!strncmp(line, "!probe ", 7)) {
                    char *e3;
                    unsigned long z = strtoul(line + 7, &e3, 16), a3 = strtoul(e3, 0, 16), *t, d3;
                    int i3 = cl_nprobe;
                    if (i3 >= 16) continue;
                    if (!i3) {
                        vm_address_t za = z;
                        for (; za < z + 0x800000 && vm_allocate(mach_task_self(), &za, 8192, 0); za += 0x10000);
                        cl_pzone = za;
                        fprintf(stderr, "[probe] zone %08lx\n", (unsigned long)za);
                    }
                    z = cl_pzone + 128 * i3;
                    t = (unsigned long *)z;
                    d3 = z + 96;
                    vm_protect(mach_task_self(), z & ~4095UL, 8192, 0,
                        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY);
                    vm_protect(mach_task_self(), a3 & ~4095UL, 4096, 0,
                        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY);
                    {
                        int q3, bad = 0;
                        for (q3 = 0; q3 < 32; q3++)
                            if (t[q3]) bad = 1;
                        if (bad) {
                            fprintf(stderr, "[probe] zone %08lx is in use\n", z);
                            continue;
                        }
                    }
                    t[0] = 0x3d800000 | (((d3 + 0x8000) >> 16) & 0xffff); /* lis r12,hi(d3) */
                    t[1] = 0x398c0000 | (d3 & 0xffff); /* addi r12,r12,lo(d3) */
                    /* stw r3-r6,r31 */
                    t[2] = 0x906c0004;
                    t[3] = 0x908c0008;
                    t[4] = 0x90ac000c;
                    t[5] = 0x90cc0010;
                    t[6] = 0x93ec0014;
                    /* count (r11) */
                    t[7] = 0x816c0000;
                    t[8] = 0x396b0001;
                    t[9] = 0x916c0000;
                    t[10] = 0x904c0018; /* stw r2 */
                    t[11] = *(unsigned long *)a3;
                    t[12] = 0x48000000 | ((a3 + 4 - (z + 48)) & 0x3fffffc);
                    sys_icache_invalidate(t, 52);
                    cl_paddr[i3] = a3;
                    cl_nprobe++;
                    *(volatile unsigned long *)a3 = 0x48000000 | ((z - a3) & 0x3fffffc);
                    sys_icache_invalidate((void *)a3, 4);
                    fprintf(stderr, "[probe] #%d at %08lx (was %08lx)\n", i3, a3, t[11]);
                    continue;
                }
                if (!strcmp(line, "!probes")) {
                    int i3;
                    for (i3 = 0; i3 < cl_nprobe; i3++) {
                        unsigned long *d3 = (unsigned long *)(cl_pzone + 128 * i3 + 96);
                        fprintf(stderr,
                            "[probe] #%d %08lx: %lu passes, r3 %08lx r4 %08lx r5 %08lx r6 %08lx r31 %08lx r2 %08lx\n",
                            i3, cl_paddr[i3], d3[0], d3[1], d3[2], d3[3], d3[4], d3[5], d3[6]);
                    }
                    continue;
                }
                if (!strncmp(line, "!stack", 6)) {
                    int st_n = atoi(line + 6), st_i;
                    for (st_i = 0; st_i < (st_n > 0 ? st_n : 1); st_i++) {
                        cl_os9_stack("now");
                        usleep(1700);
                    }
                    continue;
                }
                if (!strncmp(line, "!watch ", 7)) {
                    pthread_t wt;
                    pthread_create(&wt, 0, cl_watch_thread, (void *)atol(line + 7));
                    continue;
                }
                if (!strncmp(line, "!peek ", 6)) {
                    unsigned long ad = strtoul(line + 6, 0, 16);
                    int ln = 64;
                    char *sp2 = strchr(line + 6, ' ');
                    if (sp2) ln = atoi(sp2 + 1);
                    dump_mem("peek", ad, ln);
                    if (cfg_get("CLASSIC_PEEK_CF")) {
                        CFStringRef ds = CFCopyDescription((CFTypeRef)ad);
                        char b3[512] = "";
                        if (ds) {
                            CFStringGetCString(ds, b3, sizeof b3, kCFStringEncodingUTF8);
                            CFRelease(ds);
                        }
                        fprintf(stderr, "[peek] CF: %s\n", b3);
                    }
                    continue;
                }
                /* TBE's host<->Mac OS 9 volume table (TBE @0x5e087f5c: blocks of 7 x 0x94-byte entries, +4 host
                 * vRefNum, +8 Mac OS 9 vRefNum) */
                if (!strcmp(line, "!voltab")) {
                    unsigned long *blk = *(unsigned long **)0x5e087f5c;
                    int b2 = 0, i2;
                    while (blk && b2++ < 8) {
                        for (i2 = 0; i2 < 7; i2++) {
                            char *en = (char *)blk + 4 + i2 * 0x94;
                            fprintf(stderr, "[voltab] blk %p #%d host %d os9 %d  words %08lx %08lx %08lx %08lx\n", blk,
                                i2, *(short *)(en + 4), *(short *)(en + 8), ((unsigned long *)en)[0],
                                ((unsigned long *)en)[1], ((unsigned long *)en)[2], ((unsigned long *)en)[3]);
                        }
                        blk = (unsigned long *)blk[0];
                    }
                    continue;
                }
                if (!strncmp(line, "!balwin ", 8)) {
                    bal_window = atoi(line + 8);
                    fprintf(stderr, "[classic] logging the next %d BAL calls (needs CLASSIC_BAL_LOG)\n", bal_window);
                    continue;
                }
                if (!strncmp(line, "!fslog ", 7)) {
                    int nn = atoi(line + 7);
                    if (nn < 0)
                        fsd_trace_all = -nn;
                    else
                        fsd_err_budget = nn;
                    fprintf(stderr, "[classic] logging the next %d failing / %d File Manager calls\n", fsd_err_budget,
                        fsd_trace_all);
                    continue;
                }
                if (!strncmp(line, "!aerelay ", 9)) { /* "!aerelay <request file>\t<reply file>[\t<psn>]" */
                    /* optional third field: the target's PSN (else Classic Support) */
                    char *tab = strchr(line + 9, '\t'), *tab2;
                    if (tab) {
                        *tab = 0;
                        tab2 = strchr(tab + 1, '\t');
                        if (tab2) *tab2 = 0;
                        cl_ae_relay(line + 9, tab + 1, tab2 ? (UInt32)strtoul(tab2 + 1, 0, 16) : 0);
                    }
                    continue;
                }
                if (!strncmp(line, "!openwith ", 10)) { /* "!openwith <app path>\t<document path>" */
                    char *tab = strchr(line + 10, '\t');
                    if (tab) {
                        *tab = 0;
                        cl_wait_started();
                        cl_open_with(line + 10, tab + 1);
                    }
                    continue;
                }
                /* hide or show one Mac OS 9 application */
                if (!strncmp(line, "!hide ", 6) || !strncmp(line, "!show ", 6)) {
                    UInt32 low = strtoul(line + 6, 0, 16);
                    int hide = line[1] == 'h';
                    if (hide && low == cl_keep_low && time(0) < cl_keep_until) {
                        cl_tell_proxy(low, 0);
                        continue;
                    }
                    if (cl_is_child(low) && cl_child_hidden(low) != hide) {
                        cl_enqueue_req(hide ? 2 : 3, low, "");
                        TBE_DoServiceRequests();
                    }
                    continue;
                }
                if (!strncmp(line, "!front ", 7)) { /* bring a Mac OS 9 application to the front */
                    unsigned long low = strtoul(line + 7, 0, 16);
                    /* hiding the others makes the host activate a stand-in */
                    if (time(0) < cl_keep_until && low != cl_keep_low) low = cl_keep_low;
                    cl_front_request(low);
                    continue;
                }
                if (!strcmp(line, "!shutdown") || !strcmp(line, "!restart")) {
                    /* ask Mac OS 9 to shut down the way the Finder's Special menu does: 'aevt'/'shut' (or 'rest') to
                       the Finder stand-in; Mac OS 9 quits its applications (they may ask to save) and then TBE exits */
                    cl_send_simple_ae(cl_kid_by_type('FNDR'), kCoreEventClass, line[1] == 's' ? 'shut' : 'rest');
                    continue;
                }
                /* debug: write-protect one page of a shadow row */
                if (sscanf(line, "!protect %d", &y) == 1 && cl_fb_base_ext()) {
                    unsigned long pg = ((unsigned long)cl_fb_base_ext() + (unsigned long)y * 10240 + 1600) & ~4095UL;
                    fprintf(stderr, "[classic] protect page %lx: %d\n", pg, mprotect((void *)pg, 4096, PROT_READ));
                    continue;
                }
                /* debug: change the protection of any range */
                {
                    unsigned long va, len;
                    int pr;
                    if (sscanf(line, "!vprot %lx %lx %d", &va, &len, &pr) == 3) {
                        fprintf(stderr, "[classic] vprot %lx+%lx -> %d: %d\n", va, len, pr,
                            vm_protect(mach_task_self(), va, len, 0, pr));
                        continue;
                    }
                }
                if (sscanf(line, "!unprotect %d", &y) == 1 && cl_fb_base_ext()) {
                    unsigned long pg = ((unsigned long)cl_fb_base_ext() + (unsigned long)y * 10240 + 1600) & ~4095UL;
                    fprintf(stderr, "[classic] unprotect page %lx: %d\n", pg,
                        mprotect((void *)pg, 4096, PROT_READ | PROT_WRITE));
                    continue;
                }
                if (sscanf(line, "!fill %d %d %d %d %x", &x, &y, &w, &hh, &col) == 5 && cl_fb_base_ext()) {
                    int i, j;
                    for (j = y; j < y + hh; j++)
                        for (i = x; i < x + w; i++) ((UInt32 *)((char *)cl_fb_base_ext() + j * 10240))[i] = col;
                    fprintf(stderr, "[classic] filled %d,%d %dx%d with %06x in the shadow\n", x, y, w, hh, col);
                }
                continue;
            }
            fprintf(stderr, "[classic] launch request \"%s\"\n", line);
            /* It's open: to the front. Asking Mac OS 9 to open it again waits for a program that is busy, a game
             * mostly, and then "Classic is not responding" came up */
            if (cl_open_running(line)) continue;
            cl_wait_started();
            cl_settle();
            if (!cl_is_application(line) && cl_open_document(line) != fnfErr) continue;
            cl_enqueue(line);
            TBE_DoServiceRequests();
        }
        fclose(f);
    }
    return 0;
}

static int cl_in_finder(void) {
    int i;
    if (strcmp(cl_curapp(), "Finder")) return 0;
    for (i = 0; i < 256; i++)
        if (cl_kids_used(i) && cl_kid_type(i) == 'FNDR') return 1;
    return 0;
}

/* ask an application to quit. The Finder would quit all the others and Classic too, so it is ended like by Force Quit
 * (it has nothing to save) */
static void cl_quit_kid(int i) {
    /* one that has just been opened wouldn't hear it */
    {
        double t = cl_now() + 5;
        while (cl_now() - cl_child_start < 4 && cl_now() < t) usleep(100000);
    }
    if (!cl_kids_used(i)) return;
    if (cl_kid_type(i) != 'FNDR') {
        cl_send_simple_ae(cl_kid_at(i), kCoreEventClass, kAEQuitApplication);
        return;
    }
    if (cl_tiger()) {
        ProcessSerialNumber p = {0, 0};
        p.lowLongOfPSN = cl_kid_low(i);
        fprintf(stderr, "[classic] ending the Mac OS 9 Finder: %ld\n", (long)KillProcess(&p));
        return;
    }
    /* while something opens, Mac OS 9 would crash */
    {
        UInt32 low = cl_kid_low(i);
        while (cl_now() - cl_child_start < 5) usleep(200000);
        cl_settle();
        if (cl_kid_low(i) != low) return;
    }
    cl_end_front(cl_kid_low(i));
}

/* start the System Folder's Finder beside Classic Support (unless it runs) */
static void cl_finder_start(void) {
    char p[1024];
    int i;
    /* it may have been hidden */
    for (i = 0; i < 256; i++)
        if (cl_kids_used(i) && cl_kid_type(i) == 'FNDR') {
            cl_enqueue_req(3, cl_kid_low(i), "");
            cl_poke();
            return;
        }
    classic_sysfolder_path(p, sizeof p - 8);
    strcat(p, "/Finder");
    if (access(p, F_OK)) {
        fprintf(stderr, "[classic] no Finder at %s\n", p);
        return;
    }
    fprintf(stderr, "[classic] starting the Mac OS 9 Finder\n");
    cl_finder_port_name();
    cl_enqueue(p);
}

static void classic_start_launcher(void) {
    pthread_t th;
    const char *v = cfg_get("CLASSIC_LAUNCH_FIFO");
    if (v && atoi(v) == 0) return;
    pthread_create(&th, 0, cl_launch_thread, 0);
}

/* ---- Fake Classic child processes (10.5 has no CPS child processes). Each Mac OS 9 process registered through
   CPSRegisterChild gets a Tiger-style PSN {0, slot<<16 | 1} with an EVEN slot >= 0x40: TBE's ID table (0x80 headers x
   0x200 slots) reserves even slots (state 0xff) for CPS PSNs and uses odd ones for its own MP objects; 10.4's
   WindowServer only hands out even PSN indexes; CPS calls on such PSNs are emulated here. ---- */
/* Mac OS 9 processes that are applications to Mac OS X (Dock tile, menus): as on 10.4 that includes desk accessories,
   Apple menu applications and control panels, not background processes ('appe', the Finder stand-in 'FNDR') */
static int cl_app_type(OSType t) {
    return t == 'APPL' || t == 'APPD' || t == 'APPC' || t == 'dfil' || t == 'cdev' || t == 'FNDR';
}

struct cl_child {
    UInt32 low;
    OSType type, creator;
    char name[64];
    char path[256];
    int used;
    mach_port_t aeport;
};
static struct cl_child cl_kids[256];
static pthread_mutex_t cl_kids_lock = PTHREAD_MUTEX_INITIALIZER;
static UInt32 cl_front_low; /* last Classic child brought to front */
static UInt32 cl_last_app_low; /* last Classic application registered */
static ProcessSerialNumber cl_self; /* TBE's own PSN */
static struct cl_child *cl_kid(UInt32 low);

static int cl_is_fake(const ProcessSerialNumber *p) {
    if (cl_tiger()) return 0; /* they are real there */
    return p && (unsigned long)p > 0x1000 && cl_kid(p->lowLongOfPSN) != 0 && p->highLongOfPSN == 0 &&
           (p->lowLongOfPSN & 0xffff) == 1 && (p->lowLongOfPSN >> 16) >= 0x40 && (p->lowLongOfPSN >> 16) <= 0x1fe &&
           !((p->lowLongOfPSN >> 16) & 1);
}

static struct cl_child *cl_kid(UInt32 low) {
    struct cl_child *k = &cl_kids[((low >> 16) >> 1) & 0xff];
    return (k->used && k->low == low) ? k : 0;
}

static const char *cl_kid_name(UInt32 low) {
    struct cl_child *k = cl_kid(low);
    return k ? k->name : "";
}

static struct cl_child *cl_kid_by_type(OSType type) {
    int i;
    for (i = 0; i < 256; i++)
        if (cl_kids[i].used && cl_kids[i].type == type && !(type == 'FNDR' && cl_kids[i].creator != 'bbox'))
            return &cl_kids[i];
    return 0;
}

/* Find the Mac OS 9 application for a creator code: the desktop database first, then a scan of the usual folders. */
static int cl_find_app_scan(const char *dir, OSType creator, char *out, size_t outlen, int depth) {
    DIR *d;
    struct dirent *e;
    int found = 0;
    if (depth < 0 || !(d = opendir(dir))) return 0;
    while (!found && (e = readdir(d))) {
        char p[1024];
        FSRef ref;
        FSCatalogInfo ci;
        FileInfo *fi = (FileInfo *)ci.finderInfo;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (FSPathMakeRef((const UInt8 *)p, &ref, NULL) ||
            FSGetCatalogInfo(&ref, kFSCatInfoFinderInfo | kFSCatInfoNodeFlags, &ci, NULL, NULL, NULL))
            continue;
        if (ci.nodeFlags & kFSNodeIsDirectoryMask) {
            if (!strstr(e->d_name, ".app")) found = cl_find_app_scan(p, creator, out, outlen, depth - 1);
        } else if ((fi->fileType == 'APPL' || fi->fileType == 'APPC' || fi->fileType == 'APPD') &&
                   fi->fileCreator == creator) {
            strlcpy(out, p, outlen);
            found = 1;
        }
    }
    closedir(d);
    return found;
}

/* The Mac OS 9 application with this creator: searches the usual folders, then asks the disks' desktop databases. 1
   if found, with its path in out. */
static int cl_find_app(OSType creator, char *out, size_t outlen) {
    /* the disk with the System Folder first, then the startup disk */
    char sys[1024], a9[1100], *q;
    const char *dirs[5];
    int i, n = 0;
    classic_sysfolder_path(sys, sizeof sys);
    strlcpy(a9, sys, sizeof a9);
    if ((q = strrchr(a9, '/'))) *q = 0;
    strlcat(a9, "/Applications (Mac OS 9)", sizeof a9);
    dirs[n++] = a9;
    if (strcmp(a9, "/Applications (Mac OS 9)")) dirs[n++] = "/Applications (Mac OS 9)";
    dirs[n++] = sys;
    dirs[n++] = "/Applications";
    dirs[n] = 0;
    for (i = 0; dirs[i]; i++)
        if (cl_find_app_scan(dirs[i], creator, out, outlen, dirs[i + 1] ? 3 : 1)) return 1;
    /* somewhere else: ask the desktop databases of the disks, as the Finder did */
    for (i = 1;; i++) {
        FSVolumeRefNum v;
        OSErr e = FSGetVolumeInfo(0, i, &v, kFSVolInfoNone, NULL, NULL, NULL);
        DTPBRec dt;
        Str63 nm;
        int k;
        short ref;
        if (e == nsvErr) break;
        if (e) {
            if (i > 200) break;
            continue;
        }
        memset(&dt, 0, sizeof dt);
        dt.ioVRefNum = v;
        if (PBDTGetPath(&dt)) continue;
        ref = dt.ioDTRefNum;
        for (k = 0; k < 20; k++) {
            FSRefParam pb;
            FSRef r;
            FSCatalogInfo ci;
            FileInfo *fi = (FileInfo *)ci.finderInfo;
            memset(&dt, 0, sizeof dt);
            nm[0] = 0;
            dt.ioNamePtr = nm;
            dt.ioDTRefNum = ref;
            dt.ioIndex = k;
            dt.ioFileCreator = creator;
            if (PBDTGetAPPLSync(&dt)) break;
            memset(&pb, 0, sizeof pb);
            pb.ioNamePtr = nm;
            pb.ioVRefNum = v;
            ((HParamBlockRec *)&pb)->fileParam.ioDirID = dt.ioAPPLParID;
            pb.newRef = &r;
            if (PBMakeFSRefSync(&pb) || FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL) ||
                fi->fileCreator != creator ||
                (fi->fileType != 'APPL' && fi->fileType != 'APPC' && fi->fileType != 'APPD'))
                continue;
            if (!FSRefMakePath(&r, (UInt8 *)out, outlen) && !strstr(out, "/.Trash")) return 1;
        }
    }
    return 0;
}

static struct cl_child *cl_kid_by_creator(OSType creator) {
    int i;
    for (i = 0; i < 256; i++)
        if (cl_kids[i].used && cl_kids[i].creator == creator && cl_app_type(cl_kids[i].type)) return &cl_kids[i];
    return 0;
}

/* Send 'aevt'/'odoc' with an alias of path to a Classic process, through the Apple Event port TBE listens on for it. */
/* Mac OS 9 answers our own events although they ask for no reply. The answers go to TBE's Apple Event port, which
   nobody reads: after about six the port is full, and the next answer stops all of Mac OS 9 (its only thread sits in
   AESendMessage) for more than a minute. Remember the return IDs of what we send and drop the answers. */
static SInt32 cl_noans[64];
static int cl_noans_n;

static void cl_expect_no_answer(const AppleEvent *ae) {
    SInt32 id = 0;
    DescType t;
    Size z;
    if (!AEGetAttributePtr(ae, keyReturnIDAttr, typeSInt32, &t, &id, sizeof id, &z)) cl_noans[cl_noans_n++ & 63] = id;
}

/* The answer to an event of cl_ae_relay. 10.6 doesn't match an answer from Mac OS 9 with the call that waits for it, so
   take it on its way out. */
static struct {
    volatile int waiting;
    SInt32 id;
    AppleEvent answer;
} cl_relay;

static pthread_mutex_t cl_relaym = PTHREAD_MUTEX_INITIALIZER;

static int cl_relay_answer(const AppleEvent *ae) {
    AEEventClass c = 0;
    AEEventID e = 0;
    SInt32 id = 0;
    DescType t;
    Size z;
    int ok = 0;
    if (cl_relay.waiting != 1) return 0;
    if (AEGetAttributePtr(ae, keyEventClassAttr, typeType, &t, &c, sizeof c, &z) ||
        AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t, &e, sizeof e, &z))
        return 0;
    if (c != kCoreEventClass || e != kAEAnswer ||
        AEGetAttributePtr(ae, keyReturnIDAttr, typeSInt32, &t, &id, sizeof id, &z))
        return 0;
    pthread_mutex_lock(&cl_relaym);
    if (cl_relay.waiting == 1 && (SInt16)id == (SInt16)cl_relay.id && !AEDuplicateDesc(ae, &cl_relay.answer)) {
        cl_relay.waiting = 2;
        ok = 1;
    }
    pthread_mutex_unlock(&cl_relaym);
    return ok;
}

static OSStatus cl_relay_send(AppleEvent *ae, AppleEvent *reply) {
    OSStatus e;
    DescType t;
    Size z;
    int i, got;
    e = AEGetAttributePtr(ae, keyReturnIDAttr, typeSInt32, &t, &cl_relay.id, sizeof cl_relay.id, &z);
    if (e) return e;
    cl_relay.waiting = 1;
    e = AESendMessage(ae, NULL, kAEQueueReply, kAEDefaultTimeout);
    for (i = 0; !e && i < 100 && cl_relay.waiting == 1; i++) usleep(50000);
    pthread_mutex_lock(&cl_relaym);
    got = cl_relay.waiting == 2;
    if (got) *reply = cl_relay.answer;
    cl_relay.waiting = 0;
    pthread_mutex_unlock(&cl_relaym);
    return e ? e : got ? noErr : errAETimeout;
}

static int cl_unwanted_answer(const AppleEvent *ae) {
    AEEventClass c = 0;
    AEEventID e = 0;
    SInt32 id = 0;
    DescType t;
    Size z;
    int i;
    if (AEGetAttributePtr(ae, keyEventClassAttr, typeType, &t, &c, sizeof c, &z) ||
        AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t, &e, sizeof e, &z))
        return 0;
    if (c != kCoreEventClass || e != kAEAnswer ||
        AEGetAttributePtr(ae, keyReturnIDAttr, typeSInt32, &t, &id, sizeof id, &z))
        return 0;
    for (i = 0; i < 64 && i < cl_noans_n; i++)
        if ((SInt16)cl_noans[i] == (SInt16)id) return 1;
    return 0;
}

/* its Apple Event port, or, where 10.4 knows it, its number */
static OSStatus cl_kid_address(struct cl_child *k, mach_port_t port, AEDesc *target) {
    ProcessSerialNumber p = {0, 0};
    if (!cl_tiger()) return AECreateDesc(typeMachPort, &port, sizeof port, target);
    p.lowLongOfPSN = k->low;
    return AECreateDesc(typeProcessSerialNumber, &p, sizeof p, target);
}

static OSStatus cl_send_simple_ae(struct cl_child *k, AEEventClass cls, AEEventID id) {
    AEDesc target = {typeNull, 0};
    AppleEvent ae = {typeNull, 0};
    OSStatus err;
    mach_port_t port;
    if (!k || !(port = k->aeport)) return procNotFound;
    err = cl_kid_address(k, port, &target);
    if (!err) err = AECreateAppleEvent(cls, id, &target, kAutoGenerateReturnID, kAnyTransactionID, &ae);
    if (!err) cl_expect_no_answer(&ae);
    if (!err) err = AESendMessage(&ae, NULL, kAENoReply | kAECanInteract | kAECanSwitchLayer, kAEDefaultTimeout);
    fprintf(stderr, "[classic] '%.4s'/'%.4s' -> %s (port 0x%x): %ld\n", (char *)&cls, (char *)&id, k->name, port,
        (long)err);
    AEDisposeDesc(&ae);
    AEDisposeDesc(&target);
    return err;
}

static OSStatus cl_make_odoc(const AEDesc *target, const char *path, AppleEvent *ae) {
    FSRef ref;
    AliasHandle al = 0;
    AEDesc list = {typeNull, 0};
    OSStatus err;
    if ((err = FSPathMakeRef((const UInt8 *)path, &ref, NULL))) return err;
    if ((err = FSNewAlias(NULL, &ref, &al))) return err;
    err = AECreateAppleEvent(kCoreEventClass, kAEOpenDocuments, target, kAutoGenerateReturnID, kAnyTransactionID, ae);
    if (!err) err = AECreateList(NULL, 0, false, &list);
    if (!err) {
        HLock((Handle)al);
        err = AEPutPtr(&list, 1, typeAlias, *al, GetHandleSize((Handle)al));
        HUnlock((Handle)al);
    }
    if (!err) err = AEPutParamDesc(ae, keyDirectObject, &list);
    AEDisposeDesc(&list);
    DisposeHandle((Handle)al);
    return err;
}

static OSStatus cl_send_odoc(struct cl_child *k, const char *path) {
    AEDesc target = {typeNull, 0};
    AppleEvent ae = {typeNull, 0};
    OSStatus err;
    mach_port_t port = k->aeport;
    if (!port) return procNotFound;
    err = cl_kid_address(k, port, &target);
    if (!err) err = cl_make_odoc(&target, path, &ae);
    if (!err) cl_expect_no_answer(&ae);
    if (!err) err = AESendMessage(&ae, NULL, kAENoReply | kAECanInteract | kAECanSwitchLayer, kAEDefaultTimeout);
    fprintf(stderr, "[classic] odoc \"%s\" -> %s (port 0x%x): %ld\n", path, k->name, port, (long)err);
    AEDisposeDesc(&ae);
    AEDisposeDesc(&target);
    return err;
}

static void cl_enqueue(const char *path);
typedef long (*bal_do_service_fn2)(void);

/* Launch an application with a document. On 10.4 the window server gives TBE the event the application is launched with
   when TBE registers the new process: its type, a buffer (vm_allocate'd, TBE frees it) with the flattened event, and
   the size. Mac OS 9 makes the launch parameters from it: the only thing that applications from before System 7 look
   at, and others get just the 'odoc', without the 'oapp' that makes an empty window. */
/* state 1: waiting for the application, 2: given to it */
static struct {
    volatile int state;
    OSType creator;
    vm_address_t buf;
    Size size;
} cl_doc;

static int cl_take_doc(OSType creator, UInt32 *type, UInt32 *buf, UInt32 *size) {
    if (cl_doc.state != 1 || cl_doc.creator != creator) return 0;
    *type = typeAppleEvent;
    *buf = cl_doc.buf;
    *size = cl_doc.size;
    cl_doc.state = 2;
    return 1;
}

/* Starts an application that isn't running, with a document. The document goes along with the launch (cl_take_doc
   gives it to TBE); if TBE didn't take it, it is sent afterwards. */
static OSStatus cl_launch_with(const char *app, OSType cr, const char *doc) {
    AEDesc target = {typeNull, 0};
    AppleEvent ae = {typeNull, 0};
    struct cl_child *k = 0;
    int i, given;
    OSStatus e;
    cl_doc.creator = cr;
    cl_doc.buf = 0;
    e = AECreateDesc(typeApplSignature, &cr, sizeof cr, &target);
    if (!e) e = cl_make_odoc(&target, doc, &ae);
    if (!e) {
        cl_doc.size = AESizeOfFlattenedDesc(&ae);
        if (vm_allocate(mach_task_self(), &cl_doc.buf, cl_doc.size, TRUE)) e = memFullErr;
    }
    if (!e) e = AEFlattenDesc(&ae, (Ptr)cl_doc.buf, cl_doc.size, NULL);
    if (!e)
        cl_doc.state = 1;
    else
        fprintf(stderr, "[classic] no launch event for \"%s\": %ld\n", doc, (long)e);
    AEDisposeDesc(&ae);
    AEDisposeDesc(&target);
    cl_enqueue(app);
    ((bal_do_service_fn2)0x5e04e228)();
    for (i = 0; i < 300 && !((k = cl_kid_by_creator(cr)) && k->aeport); i++) usleep(100000);
    given = cl_doc.state == 2;
    cl_doc.state = 0;
    if (!given && cl_doc.buf) vm_deallocate(mach_task_self(), cl_doc.buf, cl_doc.size);
    if (!k || !k->aeport) return procNotFound;
    if (given) return noErr;
    sleep(2);
    return cl_send_odoc(k, doc);
}

/* Open a document: launch its creator application in Classic if needed, then send it 'odoc'. */
static OSStatus cl_open_document(const char *path) {
    FSRef ref;
    FSCatalogInfo ci;
    FileInfo *fi = (FileInfo *)ci.finderInfo;
    char app[1024], dir[1024], *q;
    struct cl_child *k;
    if (FSPathMakeRef((const UInt8 *)path, &ref, NULL) ||
        FSGetCatalogInfo(&ref, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL))
        return fnfErr;
    if (!(k = cl_kid_by_creator(fi->fileCreator))) {
        /* games often have it next to their files */
        strlcpy(dir, path, sizeof dir);
        if ((q = strrchr(dir, '/')) && q != dir) *q = 0;
        if (!cl_find_app_scan(dir, fi->fileCreator, app, sizeof app, 0) &&
            !cl_find_app(fi->fileCreator, app, sizeof app)) {
            fprintf(stderr, "[classic] no Mac OS 9 application for creator '%.4s' of \"%s\"\n",
                (char *)&fi->fileCreator, path);
            return afpItemNotFound;
        }
        fprintf(stderr, "[classic] opening \"%s\" with \"%s\"\n", path, app);
        return cl_launch_with(app, fi->fileCreator, path);
    }
    return cl_send_odoc(k, path);
}

/* Relay an Apple Event to the Finder stand-in (Classic Support) and wait for its reply. Used by the UI shim for the
   Classic pane's Memory/Versions tab ('bevt'/'rpri', 'bevt'/'rver'): req and rep are files holding flattened
   descriptors (AEFlattenDesc), the request event and the reply. */
static void cl_ae_relay(const char *req, const char *rep, UInt32 low) {
    struct cl_child *k = low ? cl_kid(low) : cl_kid_by_type('FNDR');
    AEDesc in = {typeNull, 0}, target = {typeNull, 0};
    AppleEvent ae = {typeNull, 0}, reply = {typeNull, 0};
    OSStatus err = procNotFound;
    OSType cls = 0, eid = 0;
    DescType t;
    Size sz;
    long i, n = 0;
    char *buf = 0, tmp[1100];
    FILE *f;
    long len = 0;
    mach_port_t port = k ? k->aeport : 0;
    cl_as_user();
    f = fopen(req, "rb");
    cl_as_root();
    if (f) {
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        rewind(f);
        buf = malloc(len > 0 ? len : 1);
        if (buf && fread(buf, 1, len, f) != (size_t)len) len = 0;
        fclose(f);
    }
    if (port && buf && len > 0 && !(err = AEUnflattenDesc(buf, &in))) {
        AEGetAttributePtr(&in, keyEventClassAttr, typeType, &t, &cls, sizeof cls, &sz);
        AEGetAttributePtr(&in, keyEventIDAttr, typeType, &t, &eid, sizeof eid, &sz);
        err = AECreateDesc(typeMachPort, &port, sizeof port, &target);
        if (!err) err = AECreateAppleEvent(cls, eid, &target, kAutoGenerateReturnID, kAnyTransactionID, &ae);
        if (!err && !AECountItems(&in, &n))
            for (i = 1; i <= n; i++) {
                AEKeyword kw;
                AEDesc d;
                if (!AEGetNthDesc(&in, i, typeWildCard, &kw, &d)) {
                    AEPutParamDesc(&ae, kw, &d);
                    AEDisposeDesc(&d);
                }
            }
        /* 5 s */
        if (!err) {
            SInt32 v = 0;
            Gestalt(gestaltSystemVersion, &v);
            err = v >= 0x1060 || cl_rosetta() ? cl_relay_send(&ae, &reply)
                                              : AESendMessage(&ae, &reply, kAEWaitReply, 300);
        }
    }
    fprintf(stderr, "[classic] AE relay '%.4s'/'%.4s' -> %s: %ld\n", (char *)&cls, (char *)&eid, k ? k->name : "?",
        (long)err);
    snprintf(tmp, sizeof tmp, "%s.tmp", rep);
    cl_as_user();
    if ((f = fopen(tmp, "wb"))) {
        if (!err) {
            Size fl = AESizeOfFlattenedDesc(&reply);
            char *ob = malloc(fl);
            if (ob && !AEFlattenDesc(&reply, ob, fl, &fl)) fwrite(ob, 1, fl, f);
            free(ob);
        }
        fclose(f);
        rename(tmp, rep);
    }
    cl_as_root();
    free(buf);
    AEDisposeDesc(&in);
    AEDisposeDesc(&target);
    AEDisposeDesc(&ae);
    AEDisposeDesc(&reply);
}

/* "Open With": open a document with a given Mac OS 9 application (launched first if it isn't running). */
static OSStatus cl_open_with(const char *app, const char *doc) {
    FSRef ref;
    FSCatalogInfo ci;
    FileInfo *fi = (FileInfo *)ci.finderInfo;
    struct cl_child *k = 0;
    OSType cr;
    int i;
    if (FSPathMakeRef((const UInt8 *)app, &ref, NULL) ||
        FSGetCatalogInfo(&ref, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL))
        return fnfErr;
    cr = fi->fileCreator;
    for (i = 0; i < 256 && !k; i++)
        if (cl_kids[i].used && cl_app_type(cl_kids[i].type) && !strcmp(cl_kids[i].path, app)) k = &cl_kids[i];
    if (!k) k = cl_kid_by_creator(cr);
    if (!k) {
        fprintf(stderr, "[classic] opening \"%s\" with \"%s\" (Open With)\n", doc, app);
        return cl_launch_with(app, cr, doc);
    }
    return cl_send_odoc(k, doc);
}

/* /tmp/classic-<uid>.apps: the running Mac OS 9 applications, one "psnlow<TAB>creator<TAB>name<TAB>path" per line,
   for Behistun Subsystem for Classic.app (Classic applications have no Dock icons on 10.5) */
static void cl_write_apps_file(void) {
    char p[128], tmp[140];
    FILE *f;
    int i;
    snprintf(p, sizeof p, "/tmp/classic-%d.apps", (int)getuid());
    snprintf(tmp, sizeof tmp, "%s.new", p);
    cl_as_user();
    if (!(f = fopen(tmp, "w"))) {
        cl_as_root();
        return;
    }
    for (i = 0; i < 256; i++)
        if (cl_kids[i].used && cl_app_type(cl_kids[i].type) && cl_kids[i].creator != 'bbox')
            fprintf(f, "%lx\t%.4s\t%s\t%s\n", (unsigned long)cl_kids[i].low, (char *)&cl_kids[i].creator,
                cl_kids[i].name, cl_kids[i].path);
    fclose(f);
    rename(tmp, p);
    cl_as_root();
}

static void cl_self_psn(void) {
    if (!cl_self.lowLongOfPSN) GetCurrentProcess(&cl_self);
}

/* Mac OS 9 path of a Classic child as 10.4 reports it ("/System Folder/Classic Support",
   "/System Folder/Apple Menu Items/Calculator"). */
static void cl_child_path(struct cl_child *k, char *path, size_t n) {
    if ((k->type == 'FNDR' && k->creator == 'bbox')) {
        static char sys[1024];
        if (!sys[0]) classic_sysfolder_path(sys, sizeof sys);
        snprintf(path, n, "%s/Classic Support", sys);
    } else if (k->path[0] == '/')
        snprintf(path, n, "%s", k->path);
    else
        snprintf(path, n, "/%s", k->name);
}

/* Mac OS 9 opens a port for the Apple Events of each process, Mac OS X's too, and names it after the process's file and
   creator. The Finder of Mac OS X got "Finder" and MACS first, so the Mac OS 9 Finder had no port and scripts couldn't
   talk to it. So Mac OS 9 gets to know Mac OS X's Finder (LaunchExtProcess, which asks for a name of 64 bytes) with
   another creator. Whoever asks later hears its real one, or, while the Mac OS 9 Finder is on, another name and
   creator: then "Finder" is the Mac OS 9 Finder. */
static int cl_finder9 = -1;
static volatile int cl_finder_new;

static void cl_host_finder_info(UInt32 *w) {
    char *q;
    if (cl_finder9 < 0) cl_finder9 = cl_real_finder();
    if (w[13] == 64) {
        w[8] = 'MACX';
        cl_finder_new = 1;
        return;
    }
    if (!cl_finder9) return;
    w[8] = 'MACX';
    if (w[14] && w[13] >= 16) strcpy((char *)w[14], "Mac OS X Finder");
    /* its file: Finder.app, not Finder */
    if (w[17] && w[16] >= w[18] && (q = strstr((char *)w[17], "/Contents/"))) {
        *q = 0;
        w[18] = strlen((char *)w[17]) + 1;
    }
}

/* 64 KB of Mac OS 9's memory and a little more, for a search. Only pages in use: looking at the others would take
 * memory for them. */
static long cl_look(unsigned long a, char *buf) {
    char in[18];
    int i, any = 0;
    memset(in, 0, sizeof in);
    if (mincore((caddr_t)a, 65536 + 4096, in)) {
        memset(in, 0, sizeof in);
        if (mincore((caddr_t)a, 65536, in)) return 0;
    }
    for (i = 0; i < 17; i++) {
        vm_size_t got = 0, n = i < 16 ? 4096 : 64;
        if (!(in[i] & 1) ||
            vm_read_overwrite(mach_task_self(), a + 4096 * i, n, (vm_address_t)buf + 4096 * i, &got) != KERN_SUCCESS)
            memset(buf + 4096 * i, 0, n);
        else
            any = 1;
    }
    return any ? 65536 + 64 : 0;
}

/* Mac OS 9's Process Manager calls the Finder's port "Classic Finder" when it runs in Classic, and AppleScript looks
   for "Finder". The name is in the Process Manager's data. */
static void cl_finder_port_name(void) {
    static const char was[] = "\016Classic Finder\000\006Finder";
    static char buf[65536 + 64];
    static int done;
    unsigned long a;
    int n = 0;
    if (done) return;
    for (a = 0x10000; a < 0x10000000 && !n; a += 65536) {
        long got = cl_look(a, buf);
        char *p = buf, *e;
        if (!got) continue;
        for (e = buf + got - (long)sizeof was; p < e && (p = memchr(p, 14, e - p)); p++)
            if (!memcmp(p, was, sizeof was - 1)) {
                char *q = (char *)a + (p - buf);
                vm_protect(mach_task_self(), (vm_address_t)q & ~4095UL, 8192, 0,
                    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY);
                memcpy(q, "\006Finder\000", 8);
                n++;
            }
    }
    if (n) done = 1;
    fprintf(stderr, "[classic] the Mac OS 9 Finder's port is called Finder (%d)\n", n);
}

/* the creator in Mac OS 9's own record of Mac OS X's Finder: at +4 type, +8 creator, +24 process serial number */
static void cl_finder_creator(void) {
    static char buf[65536 + 64];
    unsigned long a;
    OSType now = cl_finder9 > 0 ? 'MACX' : 'MACS', type = 'FNDR';
    int n = 0;
    for (a = 0x10000; a < 0x40000000; a += 65536) {
        long got = cl_look(a, buf);
        char *p = buf, *e;
        if (!got) continue;
        for (e = buf + got - 0x28; p < e && (p = memchr(p, 'F', e - p)); p++) {
            UInt32 c, hi, lo;
            if (memcmp(p, &type, 4)) continue;
            memcpy(&c, p + 4, 4);
            memcpy(&hi, p + 0x20, 4);
            memcpy(&lo, p + 0x24, 4);
            if ((c == 'MACX' || c == 'MACS') && !hi && cl_psn_to_host(lo) != lo && !cl_kid(lo)) {
                *(volatile UInt32 *)(a + (p - buf) + 4) = now;
                n++;
            }
        }
    }
    fprintf(stderr, "[classic] Mac OS X's Finder is %.4s in Mac OS 9 (%d)\n", (char *)&now, n);
}

/* the setting changed while Classic runs */
static void *cl_finder_switch(void *on) {
    cl_finder9 = on != 0;
    cl_finder_creator();
    if (on) {
        cl_finder_start();
        TBE_DoServiceRequests();
    }
    return 0;
}

/* CPSPBGetProcessInfo(PSN *, info block, flags, ...): Mac OS 9's Process Manager asks the host about a process -
   e.g. when the Apple menu opens a desk accessory. Our child PSNs are fake (10.5 has no CPS children): answer for
   them with TBE's own process, patched with the child's type, creator and PSN. */
static long cl_CPSPBGetProcessInfo(long a, long b, long c, long d, long e, long f, long g, long h) {
    ProcessSerialNumber p = {0, 0};
    long r;
    static int n;
    struct cl_child *k = 0;
    if (a) memcpy(&p, (void *)a, sizeof p);
    if (cl_is_fake(&p)) k = cl_kid(p.lowLongOfPSN);
    if (k) {
        ProcessSerialNumber self;
        cl_self_psn();
        self = cl_self;
        r = CPSPBGetProcessInfo((long)&self, b, c, d, e, f, g, h);
        /* make it look like 10.4's answer for a Classic child (seen on Tiger): +8 parent PSN low (1 for the Finder
           stand-in, else the Finder stand-in), +c TBE's pid, +14 0 (a Classic process; TBE's own answer has 2 here,
           so Mac OS 9 sent Apple Events for its own processes out to Mac OS X), +18 flags, +1c type, +20 creator. */
        if (!r && b) {
            UInt32 *w = (UInt32 *)b;
            struct cl_child *fk = cl_kid_by_type('FNDR');
            w[2] = (k->type == 'FNDR' && k->creator == 'bbox') ? 1 : (fk ? fk->low : 1);
            w[3] = getpid();
            w[5] = 0;
            w[6] = (k->type == 'FNDR' && k->creator == 'bbox') ? 0x400 : 0;
            w[7] = k->type;
            w[8] = k->creator;
            w[9] = 0xffffffff;
            if (cfg_get("CLASSIC_PI_W4")) w[4] = strtoul(cfg_get("CLASSIC_PI_W4"), 0, 16);
            /* +0x40 buffer length, +0x44 buffer, +0x48 length needed: the process's path, which TBE turns into
               the FSSpec Mac OS 9 gets for the process (LaunchApplication's caller). TBE's own path made Mac OS 9
               give up on Apple menu items; 10.4 gives the Mac OS 9 path of the Classic process. */
            {
                char path[300];
                size_t L;
                cl_child_path(k, path, sizeof path);
                L = strlen(path) + 1;
                w[18] = L;
                if (w[17] && w[16] >= L) memcpy((void *)w[17], path, L);
            }
        }
    }
    /* it quits every process it knows when it quits, restarts or shuts down: show it none of Mac OS X's */
    else if (cl_in_finder() && !(cl_tiger() && cl_kid(p.lowLongOfPSN))) {
        static int nf;
        if (nf++ < 6)
            fprintf(stderr, "[classic] CPSPBGetProcessInfo(%lx) for the Finder: no such process\n",
                a ? (unsigned long)((ProcessSerialNumber *)a)->lowLongOfPSN : 0);
        r = procNotFound;
    } else if (a && !p.highLongOfPSN && cl_is_gone(cl_psn_to_host(p.lowLongOfPSN)))
        return procNotFound;
    else {
        CL_PSN_IN(a) r = CPSPBGetProcessInfo(a, b, c, d, e, f, g, h);
        if (!r && b) ((UInt32 *)b)[2] = cl_psn_to_guest(((UInt32 *)b)[2]);
        if (!r && b && ((UInt32 *)b)[7] == 'FNDR' && ((UInt32 *)b)[8] == 'MACS') cl_host_finder_info((UInt32 *)b);
        if (cfg_get("CLASSIC_NAMELOG") && !r && b)
            fprintf(stderr, "[name] PB %s: %lx %.8s %s %s\n", cl_curapp(),
                a ? (unsigned long)((ProcessSerialNumber *)a)->lowLongOfPSN : 0, (char *)b + 28,
                ((UInt32 *)b)[13] ? (char *)((UInt32 *)b)[14] : "-",
                ((UInt32 *)b)[17] ? (char *)((UInt32 *)b)[17] : "-");
    }
    if (cps_on(&n) || r) {
        fprintf(stderr, "[cps] <%s> CPSPBGetProcessInfo(psn %lx.%lx%s, %lx, %lx, %lx) = %ld\n", cl_curapp(),
            (unsigned long)p.highLongOfPSN, (unsigned long)p.lowLongOfPSN, k ? " fake" : "", b, c, d, r);
        if (b) dump_mem("CPSPBGetProcessInfo block", b, 0x60);
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSPBGetProcessInfo, CPSPBGetProcessInfo)

/* Same for the dictionary form (Mac OS 9 asks for it right after CPSPBGetProcessInfo when it opens an Apple menu
   item): 10.4 returns a dictionary for a Classic child, 10.5 NULL for our fake PSNs - answer with TBE's. */
static void cl_dset_str(CFMutableDictionaryRef d, const char *k, const char *v) {
    CFStringRef ks = CFStringCreateWithCString(0, k, kCFStringEncodingUTF8),
                vs = CFStringCreateWithCString(0, v, kCFStringEncodingMacRoman);
    if (ks && vs) CFDictionarySetValue(d, ks, vs);
    if (ks) CFRelease(ks);
    if (vs) CFRelease(vs);
}

static void cl_dset_num(CFMutableDictionaryRef d, const char *k, CFNumberType t, const void *v) {
    CFStringRef ks = CFStringCreateWithCString(0, k, kCFStringEncodingUTF8);
    CFNumberRef n = CFNumberCreate(0, t, v);
    if (ks && n) CFDictionarySetValue(d, ks, n);
    if (ks) CFRelease(ks);
    if (n) CFRelease(n);
}

static void cl_dset_bool(CFMutableDictionaryRef d, const char *k, int v) {
    CFStringRef ks = CFStringCreateWithCString(0, k, kCFStringEncodingUTF8);
    if (ks) {
        CFDictionarySetValue(d, ks, v ? kCFBooleanTrue : kCFBooleanFalse);
        CFRelease(ks);
    }
}

static void cl_ostype_str(OSType t, char *o) {
    o[0] = t >> 24;
    o[1] = t >> 16;
    o[2] = t >> 8;
    o[3] = t;
    o[4] = 0;
}

/* Build the dictionary 10.4 gives for a Classic child (seen on Tiger: FileType/FileCreator, the Mac OS 9 path as
   CFBundleExecutable/BundlePath, Flavor 0, Attributes 0x400 for Classic Support, PSN). 10.5 knows nothing of our
   fake PSNs; given TBE's own dictionary (Flavor 2, type '????') Mac OS 9 doesn't go on to launch the Apple menu item.
 */
static CFDictionaryRef cl_child_dict(struct cl_child *k) {
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    char t[5], c[5], path[300];
    SInt32 zero = 0, attr = (k->type == 'FNDR' && k->creator == 'bbox') ? 0x400 : 0, sess = 256;
    SInt64 psn = k->low;
    int fndr = (k->type == 'FNDR' && k->creator == 'bbox');
    cl_ostype_str(k->type, t);
    cl_ostype_str(k->creator, c);
    cl_child_path(k, path, sizeof path);
    cl_dset_bool(d, "IsHiddenAttr", 0);
    cl_dset_num(d, "SessionID", kCFNumberSInt32Type, &sess);
    cl_dset_bool(d, "LSBackgroundOnly", fndr);
    cl_dset_str(d, "FileCreator", c);
    cl_dset_num(d, "LSUIPresentationMode", kCFNumberSInt32Type, &zero);
    cl_dset_num(d, "Attributes", kCFNumberSInt32Type, &attr);
    cl_dset_bool(d, "RequiresCarbon", 0);
    cl_dset_str(d, "CFBundleExecutable", path);
    cl_dset_num(d, "PSN", kCFNumberSInt64Type, &psn);
    cl_dset_bool(d, "IsCheckedInAttr", 1);
    cl_dset_bool(d, "RequiresClassic", 0);
    cl_dset_bool(d, "LSSystemWillDisplayDeathNotification", 0);
    cl_dset_str(d, "FileType", t);
    cl_dset_bool(d, "LSUIElement", 0);
    cl_dset_str(d, "CFBundleName", fndr ? "Classic Support" : k->name);
    cl_dset_str(d, "BundlePath", path);
    cl_dset_num(d, "Flavor", kCFNumberSInt32Type, &zero);
    if (!fndr) {
        struct cl_child *fk = cl_kid_by_type('FNDR');
        SInt64 par = fk ? fk->low : 1;
        cl_dset_num(d, "ParentPSN", kCFNumberSInt64Type, &par);
    }
    {
        CFDictionaryRef r = CFDictionaryCreateCopy(0, d);
        CFRelease(d);
        return r;
    }
}

/* For a Mac OS 9 program the dictionary is made here; for other processes it is the system's, with their numbers
   changed into those Mac OS 9 knows. */
static long cl_CPSProcessInformationCopyDictionary(long a, long b, long c, long d, long e, long f, long g, long h) {
    ProcessSerialNumber p = {0, 0};
    long r;
    static int n;
    struct cl_child *k = 0;
    if (a) memcpy(&p, (void *)a, sizeof p);
    if (cl_is_fake(&p)) k = cl_kid(p.lowLongOfPSN);
    if ((k || cfg_get("CLASSIC_CPS_DICT_ANY")) && cfg_get("CLASSIC_CPS_DICT_BALWIN"))
        bal_window = atoi(cfg_get("CLASSIC_CPS_DICT_BALWIN"));
    if ((k || cfg_get("CLASSIC_CPS_DICT_ANY")) && cfg_get("CLASSIC_CPS_DICT_FSLOG"))
        fsd_trace_all = atoi(cfg_get("CLASSIC_CPS_DICT_FSLOG"));
    if (k && !cfg_get("CLASSIC_CPS_TBE_DICT"))
        r = (long)cl_child_dict(k);
    else if (k) {
        ProcessSerialNumber self;
        cl_self_psn();
        self = cl_self;
        r = CPSProcessInformationCopyDictionary((long)&self, b, c, d, e, f, g, h);
    } else {
        CL_PSN_IN(a) r = CPSProcessInformationCopyDictionary(a, b, c, d, e, f, g, h);
        if (r) {
            CFMutableDictionaryRef m = CFDictionaryCreateMutableCopy(0, 0, (CFDictionaryRef)r);
            static const char *ks[] = {"PSN", "ParentPSN"};
            int i;
            for (i = 0; m && i < 2; i++) {
                CFStringRef kn = CFStringCreateWithCString(0, ks[i], kCFStringEncodingUTF8);
                CFNumberRef v = CFDictionaryGetValue(m, kn);
                SInt64 x;
                if (v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, kCFNumberSInt64Type, &x) &&
                    !(x >> 32)) {
                    x = cl_psn_to_guest((UInt32)x);
                    cl_dset_num(m, ks[i], kCFNumberSInt64Type, &x);
                }
                CFRelease(kn);
            }
            if (m) {
                CFRelease((CFTypeRef)r);
                r = (long)m;
            }
        }
    }
    if (cps_on(&n) || !r) {
        fprintf(stderr, "[cps] CPSProcessInformationCopyDictionary(psn %lx.%lx%s, %lx) = %lx\n",
            (unsigned long)p.highLongOfPSN, (unsigned long)p.lowLongOfPSN, k ? " fake" : "", b, r);
        if (r && cfg_get("CLASSIC_CPS_DICT_LOG")) {
            CFStringRef ds = CFCopyDescription((CFTypeRef)r);
            static char buf[32768];
            buf[0] = 0;
            if (ds) {
                CFStringGetCString(ds, buf, sizeof buf, kCFStringEncodingUTF8);
                CFRelease(ds);
            }
            fprintf(stderr, "    %s\n", buf);
        }
    }
    return r;
}
DYLD_INTERPOSE(cl_CPSProcessInformationCopyDictionary, CPSProcessInformationCopyDictionary)

static void cl_quit_child(UInt32 low) {
    struct cl_child *k = cl_kid(low);
    int i;
    /* it has only just started */
    if (k && cl_app_type(k->type))
        for (i = 0;
            i < 6 && cl_kid(low) == k && cl_send_simple_ae(k, kCoreEventClass, kAEQuitApplication) == procNotFound; i++)
            sleep(1);
}

/* Enters a Mac OS 9 program into cl_kids and returns the low half of its PSN: an unused made-up one, or
   cl_native_low if the system gave it one. */
static UInt32 cl_add_kid(OSType type, OSType creator, const char *path, UInt32 plen) {
    static UInt32 next = 0x40;
    UInt32 low; /* even slots only: TBE reserves even ID slots (state 0xff) for PSNs */
    struct cl_child *k;
    const char *b;
    int i;
    pthread_mutex_lock(&cl_kids_lock);
    for (i = 0; i < 96; i++) {
        low = (next << 16) | 1;
        next += 2;
        if (next > 0xfe) next = 0x40;
        if (cl_host_104()) {
            ProcessSerialNumber p = {0, 0};
            pid_t pid = 0;
            p.lowLongOfPSN = low;
            if (GetProcessPID(&p, &pid) == noErr && pid > 0) continue;
        }
        if (!cl_kids[((low >> 16) >> 1) & 0xff].used) break;
    }
    if (cl_native_low) low = cl_native_low;
    k = &cl_kids[((low >> 16) >> 1) & 0xff];
    memset(k, 0, sizeof *k);
    k->used = 1;
    k->low = low;
    k->type = type;
    k->creator = creator;
    if (type == 'FNDR' && creator != 'bbox') {
        cl_finder_ran = 1;
        cl_finder_born = cl_now();
    }
    if (path) {
        if (plen >= sizeof k->path) plen = sizeof k->path - 1;
        memcpy(k->path, path, plen);
        k->path[plen] = 0;
    }
    b = strrchr(k->path, '/');
    strlcpy(k->name, b ? b + 1 : k->path, sizeof k->name);
    /* opened from Mac OS X: it comes to the front */
    if (cl_app_type(type) && creator != 'bbox') {
        cl_last_app_low = low;
        if (cl_out_id) cl_front_low = low;
    }
    pthread_mutex_unlock(&cl_kids_lock);
    cl_write_apps_file();
    return low;
}

/* ---- Synthesized window-server process notifications. 10.4's WindowServer tells TBE about front-process
   changes with event records (type 0x14 = Classic activated [psn = previous front], 0x13 = deactivated
   [psn = Classic front child], 0x15 sub 2 = front process is now psn). 10.5 sends none, so a watcher thread
   detects front changes and queues records; TBE's event loop (0x5e050be8) calls CGSGetNextEventRecordFromMessage
   until it fails, so queued records are handed out after the real ones; a dummy message with id 'CLAS' sent to
   TBE's window-server event port wakes the loop. ---- */
#define CL_POKE_ID 0x434c4153
#define CL_SQ_MASK 127
static unsigned char cl_queue[CL_SQ_MASK + 1][0xac];
static int cl_queue_head, cl_queue_tail;
static pthread_mutex_t cl_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int cl_poke_pending;
static void cl_poke(void);
static mach_port_t cl_evt_port;
static unsigned char cl_last_rec[0xac];
static int cl_have_last;
static int cl_front_on_tbe = -1;
static ProcessSerialNumber cl_last_host;

static int cl_synth_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *s = cfg_get("CLASSIC_SYNTH");
        v = s ? atoi(s) : 1;
    }
    return v;
}

/* a Mac OS X application has quit: steps until Mac OS 9 is told again which of its own is in front */
static volatile int cl_after_quit;

/* Queues a made-up window server event for Mac OS 9: 0x13 and 0x14 when Classic comes to the front, 0x15 for a
   change of the front process (sub 2) or its end (sub 8). psnlow: the process it is about. */
static void cl_synth(UInt32 type, UInt16 sub, UInt32 psnlow) {
    /* its window server says it. (8: the Mac OS 9 Finder only thinks that a program has quit) */
    if (cl_tiger() && !(type == 0x15 && sub == 8)) return;
    unsigned char *r;
    if (type == 0x15 && sub == 8) cl_after_quit = 4;
    if (!cl_kid(psnlow)) psnlow = cl_psn_to_guest(psnlow);
    if (!cl_synth_on()) return;
    pthread_mutex_lock(&cl_queue_lock);
    if (((cl_queue_tail + 1) & CL_SQ_MASK) != cl_queue_head) {
        r = cl_queue[cl_queue_tail];
        memset(r, 0, 0xac);
        *(UInt32 *)(r + 0) = 0x00020000;
        *(UInt32 *)(r + 4) = 0xac;
        *(UInt32 *)(r + 8) = type;
        if (cl_have_last) {
            memcpy(r + 0x18, cl_last_rec + 0x18, 8);
            memcpy(r + 0x58, cl_last_rec + 0x58, 4);
            memcpy(r + 0x60, cl_last_rec + 0x60, 8);
        }
        if (type == 0x13 || type == 0x14) {
            *(UInt32 *)(r + 0x24) = 0x40;
            *(UInt16 *)(r + 0x6e) = 0x40;
        } else {
            *(UInt16 *)(r + 0x6c) = sub;
            *(UInt16 *)(r + 0x6e) = sub;
        }
        *(UInt32 *)(r + 0x74) = psnlow;
        cl_queue_tail = (cl_queue_tail + 1) & CL_SQ_MASK;
        fprintf(
            stderr, "[synth] queued type 0x%lx sub 0x%x psn %lx\n", (unsigned long)type, sub, (unsigned long)psnlow);
    }
    pthread_mutex_unlock(&cl_queue_lock);
    cl_awake();
}

/* An event that Classic Startup passes on while Mac OS 9 starts up in its window, as a record in hexadecimal. On 10.4
   it comes with CPSPostEventTo, addressed to a process that Mac OS 9 registers, which only 10.4's Core Graphics knows
   about. */
static void cl_event_record(const char *hex) {
    unsigned char r[0xac];
    int i;
    unsigned int b;
    for (i = 0; i < 0xac && sscanf(hex + 2 * i, "%2x", &b) == 1; i++) r[i] = b;
    if (i < 0xac) return;
    *(UInt32 *)(r + 0) = 0x00020000;
    *(UInt32 *)(r + 4) = 0xac;
    pthread_mutex_lock(&cl_queue_lock);
    if (cl_have_last && !*(UInt32 *)(r + 0x18) && !*(UInt32 *)(r + 0x1c)) memcpy(r + 0x18, cl_last_rec + 0x18, 8);
    if (((cl_queue_tail + 1) & CL_SQ_MASK) != cl_queue_head) {
        memcpy(cl_queue[cl_queue_tail], r, 0xac);
        cl_queue_tail = (cl_queue_tail + 1) & CL_SQ_MASK;
    }
    pthread_mutex_unlock(&cl_queue_lock);
    cl_poke();
}

/* 1: a mouse-down and what comes after it wait, 1 and 2: Mac OS 9 isn't told yet that it is in front: cl_strip_click */
static volatile int cl_click_held;

/* Mac OS 9 takes the pointer's place from its mouse driver, which looks 60 times a second, not from the click. A click
   right after a movement (a busy Mac hands over both at once) counted where the pointer was before: selected text
   wasn't dragged, a click went elsewhere. So a press waits until the pointer has been there for two of those looks; the
   poll thread asks again every 10 ms. */
/* with cl_queue_lock. 1: not yet, 2: dst is a movement to the place of the press, which comes later */
static int cl_press_early(void *dst) {
    static float x = -1, y = -1;
    static uint64_t at;
    static double tms;
    const unsigned char *q = cl_queue[cl_queue_head];
    UInt32 t = *(UInt32 *)(q + 8);
    float nx = *(float *)(q + 0xc), ny = *(float *)(q + 0x10);
    int press = t == 1 || t == 3 || t == 25;
    uint64_t now;
    if (!press && t != 5 && t != 6 && t != 7 && t != 27) return 0;
    if (!tms) {
        mach_timebase_info_data_t i;
        mach_timebase_info(&i);
        tms = 1e6 * i.denom / i.numer;
    }
    now = mach_absolute_time();
    if (nx != x || ny != y) {
        x = nx;
        y = ny;
        at = now;
        if (press) {
            memcpy(dst, q, 0xac);
            *(UInt32 *)((char *)dst + 8) = 5;
            return 2;
        }
    }
    return press && now - at < 34 * tms;
}

static int cl_synth_pop(void *dst) {
    int ok = 0;
    pthread_mutex_lock(&cl_queue_lock);
    if (cl_queue_head != cl_queue_tail && !cl_click_held && (ok = cl_press_early(dst))) {
        pthread_mutex_unlock(&cl_queue_lock);
        return ok == 2;
    }
    if (cl_queue_head != cl_queue_tail && !(cl_click_held == 1 && *(UInt32 *)(cl_queue[cl_queue_head] + 8) == 1)) {
        memcpy(dst, cl_queue[cl_queue_head], 0xac);
        cl_queue_head = (cl_queue_head + 1) & CL_SQ_MASK;
        ok = 1;
    }
    pthread_mutex_unlock(&cl_queue_lock);
    return ok;
}

static void cl_poke(void) {
    mach_msg_header_t m;
    kern_return_t kr;
    if (!cl_evt_port) {
        fprintf(stderr, "[synth] no event port yet\n");
        return;
    }
    if (cl_poke_pending) return;
    cl_poke_pending = 1;
    memset(&m, 0, sizeof m);
    m.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    m.msgh_size = sizeof m;
    m.msgh_remote_port = cl_evt_port;
    m.msgh_id = CL_POKE_ID;
    kr = mach_msg(&m, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 50, MACH_PORT_NULL);
    if (kr) {
        cl_poke_pending = 0;
        fprintf(stderr, "[synth] poke failed %x\n", kr);
    }
}

/* The shim's own Carbon calls (LaunchServices check-in, TransformProcessType) give TBE a default window-server
   connection, and 10.5 routes the process's keyboard (and some mouse) events there instead of TBE's own
   connection. Drain the default connection and hand its events to TBE. */
extern long CGSGetNextEventRecord(long cid, void *rec, long len);
extern long _CGSDefaultConnection(void);
static long cl_tbe_cid;

/* Moves the events that newer systems send to the process's default connection into the queue Mac OS 9 reads. */
static void cl_forward_default_events(void) {
    static int on = -1;
    long cid;
    unsigned char buf[0xac];
    int i;
    if (on < 0) {
        const char *v = cfg_get("CLASSIC_EVT_FORWARD");
        on = v ? atoi(v) : 1;
    }
    if (!on || !cl_tbe_cid) return;
    cid = _CGSDefaultConnection();
    if (!cid || cid == cl_tbe_cid) return;
    for (i = 0; i < 16; i++) {
        memset(buf, 0, sizeof buf);
        if (CGSGetNextEventRecord(cid, buf, sizeof buf) != 0) break;
        if (*(UInt32 *)(buf + 8) == 0) break;
        {
            static int n;
            if (cfg_get("CLASSIC_EVT_LOG") && n++ < atoi(cfg_get("CLASSIC_EVT_LOG")))
                fprintf(stderr, "[fwd] type 0x%lx from conn %lx\n", (unsigned long)*(UInt32 *)(buf + 8), cid);
        }
        pthread_mutex_lock(&cl_queue_lock);
        if (((cl_queue_tail + 1) & CL_SQ_MASK) != cl_queue_head) {
            memcpy(cl_queue[cl_queue_tail], buf, 0xac);
            cl_queue_tail = (cl_queue_tail + 1) & CL_SQ_MASK;
        }
        pthread_mutex_unlock(&cl_queue_lock);
    }
}

/* Mac OS 9 wakes up 60 times a second, and an application that waits for the user (a blinking insertion point) then has
   a look round every time: a fifth of the processor for nothing. When nothing happens (no events for some seconds,
   hardly any drawing, no sound, few files, and Mac OS 9 waits most of the time), its timers and waits come at most
   every cl_lazy milliseconds. What has become due meanwhile is done then (the clock stays right), and an event, a file
   or the network still wakes it at once. CLASSIC_LAZY=ms, 0: never. */
static volatile int cl_lazy;
static volatile uint64_t cl_awake_at, cl_idled;
static volatile unsigned long cl_draws;
static volatile int cl_sounds;
static unsigned long cl_files_ext(void);

static void cl_awake(void) {
    cl_awake_at = mach_absolute_time();
    if (cl_lazy) {
        cl_lazy = 0;
        __asm__ volatile("sync");
        if (*(volatile long *)0x5e08db1c) semaphore_signal(*(volatile long *)0x5e08db1c);
    }
}

/* Once a second: is Mac OS 9 idle (little drawn, few files, no sound)? After three quiet seconds its timers may
   wait longer (cl_lazy), which lets the processor rest. */
static void cl_lazy_check(void) /* now and then */
{
    static int ms = -1;
    static double tms;
    static uint64_t t0, idled;
    static unsigned long draws, files;
    static int shown;
    uint64_t t = mach_absolute_time();
    double d;
    int quiet;
    if (ms < 0) {
        const char *v = cfg_get("CLASSIC_LAZY");
        mach_timebase_info_data_t i;
        mach_timebase_info(&i);
        tms = 1e6 * i.denom / i.numer;
        ms = v ? atoi(v) : 60;
        if (ms > 200) ms = 200;
    }
    if (!ms || (d = (t - t0) / tms) < 900) return;
    /* not while Mac OS 9 starts: its last steps can then wait for ever */
    if (!cl_ready_at || time(0) < cl_ready_at + 30) cl_awake_at = t;
    quiet = cl_idled - idled > (t - t0) / 2 && (cl_draws - draws) * 1000 / d < 4.5 &&
            (cl_files_ext() - files) * 1000 / d < 25 && cl_sounds <= 0;
    if (cfg_get("CLASSIC_LAZY_LOG"))
        fprintf(stderr, "[lazy] %d: idle %.0f of %.0f ms, %lu drawn, %lu files, %d sounds\n", cl_lazy,
            (cl_idled - idled) / tms, d, cl_draws - draws, cl_files_ext() - files, cl_sounds);
    t0 = t;
    idled = cl_idled;
    draws = cl_draws;
    files = cl_files_ext();
    if (!quiet)
        cl_awake();
    else if (!cl_lazy && t - cl_awake_at > 3000 * tms) {
        cl_lazy = ms;
        if (!shown++) fprintf(stderr, "[classic] nothing to do: Mac OS 9's timers wait up to %d ms\n", ms);
    }
}

/* 10.5's window server only signals TBE's event port now and then: poll the event stream. Every message on that port
   makes Mac OS 9 do some work and ends its sleep (preference "Put Classic to sleep when it is inactive"), so look here,
   on this thread, and send one only when there are events; and a few times a second when awake, for what TBE does by
   the way. */
static void cl_gather(long cid, long len);
#define CL_ASLEEP (*(volatile long *)0x5e0837bc == 0x80)

/* Wakes TBE when there are events for it: newer systems don't send its port a message for each one. Also mends
   TBE's idle timer after a sleep without an end. */
static void *cl_poll_thread(void *arg) {
    const char *v = cfg_get("CLASSIC_EVT_POLL");
    int ms = v ? atoi(v) : 10, n = 0, always = cfg_get("CLASSIC_EVT_POLL_ALWAYS") != 0;
    if (ms <= 0) return 0;
    while (!cl_evt_port) usleep(200000);
    for (;;) {
        usleep(ms * 1000);
        { /* after such a sleep TBE waits for Mac OS 9 to say again that it is idle, which it does not if no application
             was opened */
            volatile unsigned long *due = (volatile unsigned long *)0x5e0837c0,
                                   *iv = (volatile unsigned long *)0x5e0837c8;
            if (*(volatile long *)0x5e0837bc == 0x40 && due[0] == ~0UL && due[1] == ~0UL &&
                !(iv[0] == ~0UL && iv[1] == ~0UL)) {
                unsigned long long d =
                    ((unsigned long long (*)(void))0x5e00fc40)() + ((unsigned long long)iv[0] << 32 | iv[1]);
                due[1] = (unsigned long)d;
                __asm__ volatile("sync");
                due[0] = (unsigned long)(d >> 32);
            }
        }
        if (!always && cl_tbe_cid) {
            cl_gather(cl_tbe_cid, 0xac);
            if (cl_queue_head == cl_queue_tail && (CL_ASLEEP || ++n * ms < 200)) continue;
        }
        n = 0;
        cl_poke();
    }
    return 0;
}
static struct cl_child *cl_kid(UInt32 low);
static UInt32 cl_kid_low(int i);

static UInt32 cl_front_kid(void) {
    if (cl_front_low && cl_kid(cl_front_low) && !cl_child_hidden(cl_front_low)) return cl_front_low;
    if (cl_last_app_low && cl_kid(cl_last_app_low) && !cl_child_hidden(cl_last_app_low)) return cl_last_app_low;
    {
        int i;
        for (i = 255; i >= 0; i--)
            if (cl_kids_used(i) && !cl_child_hidden(cl_kid_low(i))) return cl_kid_low(i);
    }
    return 0;
}

static int cl_tbe_is_front(void) {
    ProcessSerialNumber f;
    cl_self_psn();
    return GetFrontProcess(&f) == 0 && f.highLongOfPSN == cl_self.highLongOfPSN &&
           f.lowLongOfPSN == cl_self.lowLongOfPSN;
}

/* When Classic becomes the active application, bring all of TBE's windows (kept in their relative order) above
   other applications' windows, as 10.4's window server did when a Classic process came to the front. */
extern long CGSOrderWindow(long, long, long, long, long, long, long, long);
extern long CGSGetOnScreenWindowList(long cid, long target, long count, long *list, long *outCount);
extern long CGSWindowIsOrderedIn(long, long, unsigned char *);
extern long CGSGetWindowBounds(long cid, long wid, CGRect *r);
static int cl_is_105(void);

static void cl_raise_windows(void) {
    long wids[CL_NWIN], n = 0, i;
    static int on = -1;
    if (on < 0) {
        const char *v = cfg_get("CLASSIC_RAISE");
        on = v ? atoi(v) : 1;
    }
    if (!on || !cl_tbe_cid) return;
    if (CGSGetOnScreenWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &n) != 0) return;
    if (cfg_get("CLASSIC_GFX_LOG")) {
        fprintf(stderr, "[gfx] raise");
        for (i = 0; i < n; i++) fprintf(stderr, " %lx", wids[i]);
        fprintf(stderr, "\n");
    }
    for (i = n - 1; i >= 0; i--) CGSOrderWindow(cl_tbe_cid, wids[i], 1 /* above */, 0, 0, 0, 0, 0);
}

/* Classic has come to the front by a click on one of its windows: the Mac OS 9 application that window belongs to,
   as 10.4's window server told it; otherwise 0 */
static UInt32 cl_clicked_kid(void) {
    static CFArrayRef (*list)(UInt32, UInt32);
    static int looked;
    CGEventRef e;
    CGPoint p;
    CFArrayRef l;
    long i, n;
    UInt32 low = 0;
    int k;
    if (!looked) {
        looked = 1;
        list = (CFArrayRef (*)(UInt32, UInt32))dlsym(RTLD_DEFAULT, "CGWindowListCopyWindowInfo");
    }
    if (!list ||
        CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, kCGEventLeftMouseDown) > 1 ||
        !(e = CGEventCreate(NULL)))
        return 0;
    p = CGEventGetLocation(e);
    CFRelease(e);
    if (!(l = list(1 /* on screen */, 0))) return 0;
    for (i = 0, n = CFArrayGetCount(l); i < n; i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(l, i), b = CFDictionaryGetValue(d, CFSTR("kCGWindowBounds"));
        CFNumberRef v;
        SInt32 layer = 0, pid = 0, wid = 0;
        CGRect r = {{0, 0}, {0, 0}};
        float *f[4] = {&r.origin.x, &r.origin.y, &r.size.width, &r.size.height};
        static const char *q[4] = {"X", "Y", "Width", "Height"};
        if ((v = CFDictionaryGetValue(d, CFSTR("kCGWindowLayer")))) CFNumberGetValue(v, kCFNumberSInt32Type, &layer);
        if (layer || !b) continue; /* the menu bar, the Dock */
        for (k = 0; k < 4; k++) {
            CFStringRef s = CFStringCreateWithCString(NULL, q[k], kCFStringEncodingASCII);
            if ((v = CFDictionaryGetValue(b, s))) CFNumberGetValue(v, kCFNumberFloat32Type, f[k]);
            CFRelease(s);
        }
        if (!CGRectContainsPoint(r, p)) continue;
        if ((v = CFDictionaryGetValue(d, CFSTR("kCGWindowOwnerPID")))) CFNumberGetValue(v, kCFNumberSInt32Type, &pid);
        if ((v = CFDictionaryGetValue(d, CFSTR("kCGWindowNumber")))) CFNumberGetValue(v, kCFNumberSInt32Type, &wid);
        if (pid == getpid())
            for (k = 0; k < cl_nwowner; k++)
                if (cl_wowner[k].wid == wid) low = cl_wowner[k].low;
        break;
    }
    CFRelease(l);
    return low && cl_kid(low) && !cl_child_hidden(low) ? low : 0;
}

static pthread_mutex_t cl_fm = PTHREAD_MUTEX_INITIALIZER;
static double cl_asked; /* when a program was asked for by name (its Dock icon) */

/* Mac OS 9 is told that its program low comes to the front. The Dock icon's stand-in is in front for a moment only,
   often between two looks of cl_front_check, which then saw no change and told Mac OS 9 nothing: the click was lost. So
   say it here as well */
static void cl_front_now(UInt32 low) {
    cl_asked = cl_now();
    if (!cl_tbe_is_front()) {
        ProcessSerialNumber s = cl_self;
        SetFrontProcess(&s);
    }
    /* otherwise the watcher says it */
    if (cl_front_on_tbe == 1) {
        cl_raise_windows();
        cl_synth(0x15, 2, low);
        cl_poke();
    }
}

static int cl_sliding(void) /* Behistun: macOS is on its way from one desktop (Space) to another */
{
    static OSStatus (*cur)(long, int *);
    static int looked;
    int n;
    if (!looked) {
        looked = 1;
        if (dlsym(RTLD_DEFAULT, "classic_picture_diff")) cur = dlsym(RTLD_DEFAULT, "CGSGetWorkspace");
    }
    return cur && cl_tbe_cid && cur(cl_tbe_cid, &n) != 0;
}

/* Notices when Classic comes to the front or leaves it, and tells Mac OS 9 with the events 10.4 would have sent. */
static void cl_front_check(void) {
    if (cl_click_held) return;
    ProcessSerialNumber f;
    int on;
    pthread_mutex_lock(&cl_fm);
    cl_self_psn();
    if (GetFrontProcess(&f) == 0) {
        on = f.highLongOfPSN == cl_self.highLongOfPSN && f.lowLongOfPSN == cl_self.lowLongOfPSN;
        /* raising a window on the old one now would take the user back there */
        if (on && !cl_front_on_tbe && cl_sliding())
            ;
        else if (on != cl_front_on_tbe) {
            UInt32 kid = cl_front_kid(), hit = on && cl_now() - cl_asked > 1 ? cl_clicked_kid() : 0;
            if (hit) kid = hit;
            if (on) {
                cl_raise_windows();
                cl_synth(0x14, 0, cl_last_host.lowLongOfPSN);
                if (kid) cl_synth(0x15, 2, kid);
            } else if (cl_front_on_tbe == 1) {
                if (kid) cl_synth(0x13, 0, kid);
                cl_synth(0x15, 2, f.lowLongOfPSN);
            }
            if (on || cl_front_on_tbe == 1) cl_poke();
            cl_front_on_tbe = on;
        } else if (!on && f.lowLongOfPSN != cl_last_host.lowLongOfPSN) {
            cl_synth(0x15, 2, f.lowLongOfPSN);
            cl_poke();
        }
        if (!on) cl_last_host = f;
    }
    pthread_mutex_unlock(&cl_fm);
}

/* Mac OS X applications that start (4) or quit (8): Mac OS 9 keeps its own list of processes, to find the ones it sends
   Apple Events to */
static void cl_process_check(void) {
    static UInt32 known[256], now[256];
    static int nk = -1;
    int n = 0, i, j;
    ProcessSerialNumber p = {0, kNoProcess};
    if (cl_finder_new && ++cl_finder_new > 3) {
        cl_finder_new = 0;
        cl_finder_creator();
    }
    while (n < 256 && GetNextProcess(&p) == noErr)
        if (!cl_skip_self(&p)) now[n++] = p.lowLongOfPSN;
    if (nk >= 0) {
        int any = 0;
        for (i = 0; i < n; i++) {
            for (j = 0; j < nk && known[j] != now[i]; j++);
            if (j == nk) {
                cl_synth(0x15, 4, now[i]);
                any = 1;
            }
        }
        for (i = 0; i < nk; i++) {
            for (j = 0; j < n && now[j] != known[i]; j++);
            if (j == n) {
                cl_synth(0x15, 8, known[i]);
                any = 1;
            }
        }
        if (any) cl_poke();
    }
    memcpy(known, now, sizeof now);
    nk = n;
}

/* after Hide Others: hiding the front Mac OS X application brings the next one forward, still visible, and Mac OS 9
   then loses track of who is in front. Go over them again and put the application that stays back in front. */
static void cl_host_show_all(int show);

static void cl_keep_front(void) {
    int k = --cl_keep_step;
    if (k == 9 || k == 5) cl_host_show_all(0);
    if ((k == 7 || k == 3) && !cl_tbe_is_front()) {
        ProcessSerialNumber s;
        cl_self_psn();
        s = cl_self;
        SetFrontProcess(&s);
    }
    if (k == 0 && cl_kid(cl_keep_low)) {
        cl_raise_windows();
        cl_synth(0x15, 2, cl_keep_low);
        cl_poke();
    }
}

static long cl_mbar_wid;
extern long CGSNewRegionWithRect(const CGRect *r, long *out);
extern long CGSReleaseRegion(long region);
extern long CGSSetWindowLevel(long, long, long, long, long, long, long, long);
extern long CGSSetWindowTags(long, long, long, long, long, long, long, long);
static int cl_own_flush(long cid, CGRect dirty);

/* Full-screen programs hide Mac OS 9's menu bar. 10.4's Classic then told SystemUIServer and the Dock to go away with a
   notification 10.5 doesn't know, and the menu bar on screen is another application's (Classic has none of its own).
   Put a window over it; like all of Classic's windows it shows the piece of the shadow framebuffer behind it. */
static long cl_cover_window(CGRect r) {
    static long wid;
    static CGRect cw;
    long reg = 0;
    int nw = 0;
    UInt32 tags[2] = {0x8, 0};
    static OSStatus (*neww)(long, int, float, float, long, int *);
    static int (*mask)(long, long, int);
    if (wid && CGRectEqualToRect(cw, r)) return wid;
    if (!neww) {
        neww = dlsym(RTLD_DEFAULT, "CGSNewWindow");
        mask = dlsym(RTLD_DEFAULT, "CGSSetWindowEventMask");
    }
    if (wid) {
        CGSOrderWindow(cl_tbe_cid, wid, 0, 0, 0, 0, 0, 0);
        wid = 0;
    }
    if (!neww || CGSNewRegionWithRect(&r, &reg) || !reg) return 0;
    if (neww(cl_tbe_cid, 2, 0, 0, reg, &nw) == 0 && nw) {
        wid = nw;
        cw = r;
        CGSSetWindowTags(cl_tbe_cid, wid, (long)tags, 32, 0, 0, 0, 0);
        CGSSetWindowLevel(cl_tbe_cid, wid, 26, 0, 0, 0, 0, 0);
        if (mask) mask(cl_tbe_cid, wid, 0x5e); /* mouse buttons and moves */
    }
    CGSReleaseRegion(reg);
    return wid;
}

static int cl_cover_clean(CGDirectDisplayID d, int w, int h, long *wids, long n, long cover);
/* the window a program draws in with OpenGL or QuickDraw 3D */
static volatile long cl_gl_wid;
static void *volatile cl_gl_ctx;
extern long CGSGetWindowLevel(long cid, long wid, long *level);

/* Notices a Mac OS 9 program that fills a display and has hidden the menu bar. Then macOS's menu bar and Dock are
   hidden, and a window of our own, or the program's 3D window, covers the place where the menu bar was. All goes
   back when the program is gone. */
static void cl_kiosk_check(void) {
    static int on;
    static long cover, high, level;
    long top = 0;
    int want = 0;
    unsigned char oi = 1;
    CGRect cr, on_r = CGRectZero;
    long wids[CL_NWIN], n = 0, i;
    static CGDirectDisplayID kd;
    if (!cl_is_105() || !cl_tbe_cid) return;
    if (cl_mbar_wid && cl_front_on_tbe == 1 && cl_front_kid() &&
        CGSWindowIsOrderedIn(cl_tbe_cid, cl_mbar_wid, &oi) == 0) {
        CGRect r, m;
        CGDirectDisplayID all[16];
        CGDisplayCount nd = 0, k;
        CGGetActiveDisplayList(16, all, &nd);
        /* TBE empties its shape instead */
        if (oi && CGSGetWindowBounds(cl_tbe_cid, cl_mbar_wid, &m) == 0 && CGRectIsEmpty(m)) oi = 0;
        { /* The Mac OS 9 Finder always has a menu bar, but stays without when it comes forward because another
             application quit: tell TBE once more */
            static int bare, told;
            UInt32 low = cl_front_kid();
            struct cl_child *k = cl_kid(low);
            if (!oi && k && k->type == 'FNDR' && !strcmp(cl_curapp(), k->name)) {
                if (++bare % 5 == 0 && told < 4) {
                    told++;
                    cl_synth(0x13, 0, low);
                    cl_synth(0x14, 0, cl_last_host.lowLongOfPSN);
                    cl_synth(0x15, 2, low);
                    cl_poke();
                }
                oi = 1;
            } else
                bare = told = 0;
        }
        if (!oi && CGSGetOnScreenWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &n) == 0)
            for (i = 0; i < n && !top; i++)
                if (wids[i] != cl_mbar_wid && CGSGetWindowBounds(cl_tbe_cid, wids[i], &r) == 0)
                    for (k = 0; k < nd; k++)
                        if (CGRectContainsRect(r, CGDisplayBounds(all[k])) && (!want || all[k] == kd)) {
                            want = 1;
                            kd = all[k];
                            if (wids[i] == cl_gl_wid) top = wids[i];
                            break;
                        }
        if (want) on_r = CGDisplayBounds(kd);
        /* a smaller picture on a larger display: in front of the cover */
        if (want && !top)
            for (i = 0; i < n; i++)
                if (wids[i] == cl_gl_wid && !CGSGetWindowBounds(cl_tbe_cid, wids[i], &r) &&
                    CGRectIntersectsRect(r, CGRectMake(on_r.origin.x, on_r.origin.y, on_r.size.width, 22)))
                    top = wids[i];
        /* between two 3D pictures (a game loads): the last one stays */
        if (want && !top && high)
            for (i = 0; i < n; i++)
                if (wids[i] == high && !CGSGetWindowBounds(cl_tbe_cid, high, &r) && CGRectContainsRect(r, on_r))
                    top = high;
    }
    /* for a moment only, while a program starts or changes its windows: macOS's menu bar would flash */
    {
        static int off;
        if (want)
            off = 0;
        else if (on && ++off < 4)
            return;
    }
    /* 3D pictures aren't in the framebuffer that the cover shows: then the program's own window goes in front of the
     * menu bar */
    { /* a window that comes up while the 3D window is raised (an alert, mostly) belongs in front of it: the 3D window
         goes back down until it's gone */
        static long behind[CL_NWIN], below, front;
        static int nb;
        CGRect r;
        int j;
        if (top) {
            if (top != below) {
                below = top;
                front = 0;
                memcpy(behind, wids, sizeof behind);
                nb = n;
            }
            for (i = 0; i < n && !front; i++) {
                for (j = 0; j < nb && behind[j] != wids[i]; j++);
                if (j == nb && wids[i] != cl_mbar_wid && wids[i] != cover && wids[i] != top &&
                    !CGSGetWindowBounds(cl_tbe_cid, wids[i], &r) && r.size.width >= 60 && r.size.height >= 30)
                    front = wids[i];
            }
            if (front) {
                for (i = 0; i < n && wids[i] != front; i++);
                if (i == n) front = 0;
            }
            if (front && high) {
                CGSSetWindowLevel(cl_tbe_cid, high, level, 0, 0, 0, 0, 0);
                CGSOrderWindow(cl_tbe_cid, high, -1, front, 0, 0, 0, 0);
                fprintf(stderr, "[classic] window %lx in front of the 3D window\n", front);
                high = 0;
            }
            if (front) top = 0;
        } else if (!want)
            below = front = 0;
    }
    if (top != high) {
        if (high) CGSSetWindowLevel(cl_tbe_cid, high, level, 0, 0, 0, 0, 0);
        if (top && !CGSGetWindowLevel(cl_tbe_cid, top, &level)) {
            CGSSetWindowLevel(cl_tbe_cid, top, 26, 0, 0, 0, 0, 0);
            CGSOrderWindow(cl_tbe_cid, top, 1, 0, 0, 0, 0, 0);
        }
        fprintf(stderr, "[classic] 3D window over the menu bar: %lx (was %lx)\n", top, high);
        high = top;
    }
    /* neither Dock nor menu bar over it. On another display than the main one the cover has to do: hidden, they would
     * be gone from the main one, too */
    {
        static int bare;
        if (bare != (want || top)) {
            bare = want || top;
            SetSystemUIMode(bare && kd == CGMainDisplayID() ? kUIModeAllHidden : kUIModeNormal, 0);
        }
    }
    if (want != on) {
        on = want;
        /* macOS's menu bar is higher than Mac OS 9's: 30 points, 37 below a camera housing */
        if (want && (cover = cl_cover_window(CGRectMake(on_r.origin.x, on_r.origin.y, on_r.size.width, 40)))) {
            CGSOrderWindow(cl_tbe_cid, cover, 1, 0, 0, 0, 0, 0);
            if (high) CGSOrderWindow(cl_tbe_cid, high, 1, 0, 0, 0, 0, 0);
            if (CGSGetWindowBounds(cl_tbe_cid, cover, &cr) == 0) cl_own_flush(cl_tbe_cid, cr);
        } else if (!want && cover) {
            CGSOrderWindow(cl_tbe_cid, cover, 0, 0, 0, 0, 0, 0);
            cover = 0;
        }
        fprintf(stderr, "[classic] full-screen Mac OS 9 program: %s (cover window %lx)\n",
            want ? "menu bar covered" : "gone", cover);
    }
    /* Mac OS 9 can paint its menu bar once more after the program has hidden it */
    if (want && !top && cl_cover_clean(kd, on_r.size.width, 22, wids, n, cover)) {
        cl_own_flush(cl_tbe_cid, CGRectMake(on_r.origin.x, on_r.origin.y, on_r.size.width, 40));
    }
}

/* Disks that came or went, for TBE's handler (0x5e01ed04). Tiger's CarbonCore calls it in the middle of any file call,
   on any thread. The handler makes such calls itself, holding a lock: when the next disk came meanwhile, it was called
   within itself and waited for that lock for ever. So the notes are kept here, and cl_volume_check hands them over one
   at a time. 10.6 doesn't deliver them, and Tiger's nothing about disks that went or came back: those are looked for
   here. */
struct cl_vnote {
    UInt32 link;
    UInt16 type;
    SInt16 vol;
    UInt32 context;
    SInt16 err;
    UInt16 pad[24];
};
static struct cl_vnote cl_volume_notes[64];
static int cl_nvolume_notes;
static pthread_mutex_t cl_volume_notes_lock = PTHREAD_MUTEX_INITIALIZER;

static long cl_volume_note(const void *m) {
    pthread_mutex_lock(&cl_volume_notes_lock);
    if (cl_nvolume_notes < 64) {
        memset(&cl_volume_notes[cl_nvolume_notes], 0, sizeof cl_volume_notes[0]);
        memcpy(&cl_volume_notes[cl_nvolume_notes++], m, 14);
    }
    pthread_mutex_unlock(&cl_volume_notes_lock);
    return 0;
}

extern long RequestVolumeNotification(void *proc, void *context);

static long cl_RequestVolumeNotification(void *proc, void *context) {
    return RequestVolumeNotification((unsigned long)proc == 0x5e01ed04 ? (void *)cl_volume_note : proc, context);
}
DYLD_INTERPOSE(cl_RequestVolumeNotification, RequestVolumeNotification)

/* Tells Mac OS 9 about disks that have come or gone, by calling TBE's own handler (0x5e01ed04) with a note. */
static void cl_volume_check(void) {
    static FSVolumeRefNum known[128];
    static int nk = -1, on = -1;
    FSVolumeRefNum now[128];
    int n = 0, i, j;
    struct cl_vnote note;
    int told = 0;
    if (on < 0) on = dlsym(RTLD_DEFAULT, "classic_picture_diff") != 0;
    if (!on || !*(volatile unsigned char *)0x5e095fc0) return;
    while (n < 128 && FSGetVolumeInfo(kFSInvalidVolumeRefNum, n + 1, &now[n], kFSVolInfoNone, 0, 0, 0) == noErr) n++;
    for (;;) {
        pthread_mutex_lock(&cl_volume_notes_lock);
        if ((i = cl_nvolume_notes)) {
            note = cl_volume_notes[0];
            memmove(cl_volume_notes, cl_volume_notes + 1, --cl_nvolume_notes * sizeof note);
        }
        pthread_mutex_unlock(&cl_volume_notes_lock);
        if (!i) break;
        if (!note.type) told = 1;
        fprintf(stderr, "[classic] volume %d: note %d (%d)\n", note.vol, note.type, note.err);
        ((long (*)(void *))0x5e01ed04)(&note);
    }
    if (nk >= 0) {
        for (i = 0; i < nk; i++) {
            for (j = 0; j < n && now[j] != known[i]; j++);
            if (j == n) {
                fprintf(stderr, "[classic] volume %d is gone\n", known[i]);
                memset(&note, 0, sizeof note);
                note.type = 4;
                note.vol = known[i];
                ((long (*)(void *))0x5e01ed04)(&note);
            }
        }
        for (i = 0; i < n; i++) {
            for (j = 0; j < nk && known[j] != now[i]; j++);
            if (j == nk) break;
        }
        if (i < n && !told) {
            fprintf(stderr, "[classic] new volume %d\n", now[i]);
            memset(&note, 0, sizeof note);
            note.vol = now[i];
            ((long (*)(void *))0x5e01ed04)(&note);
        }
    }
    memcpy(known, now, sizeof now);
    nk = n;
}

/* When a Mac OS 9 application quits and another one comes forward, Classic stays the front process of Mac OS X, so TBE
   isn't activated and leaves its menu bar hidden: Mac OS X's stayed on screen. Tell TBE once more, and which
   application it is: the one with the front window. */
static volatile int cl_kid_quit;

/* For some seconds after an application quit: if the next one is in front without a menu bar, it is activated once
   more. */
static void cl_kid_quit_check(void) {
    long wids[CL_NWIN], n = 0, i;
    int j;
    UInt32 low = 0;
    unsigned char oi = 0;
    CGRect m;
    if (!cl_kid_quit) return;
    cl_kid_quit--;
    if (cl_front_on_tbe != 1 || !cl_tbe_cid || !cl_mbar_wid || !cl_tbe_is_front()) return;
    if (cl_kid_quit % 6 != 3 || CGSWindowIsOrderedIn(cl_tbe_cid, cl_mbar_wid, &oi)) return;
    if (oi && CGSGetWindowBounds(cl_tbe_cid, cl_mbar_wid, &m) == 0 && CGRectIsEmpty(m)) oi = 0;
    if (CGSGetOnScreenWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &n) == 0)
        for (i = 0; i < n && !low; i++)
            if (wids[i] != cl_mbar_wid)
                for (j = 0; j < cl_nwowner; j++)
                    if (cl_wowner[j].wid == wids[i]) {
                        struct cl_child *k = cl_kid(cl_wowner[j].low);
                        if (k && cl_app_type(k->type) && k->creator != 'bbox' && !cl_child_hidden(k->low)) low = k->low;
                    }
    if (low)
        cl_front_low = low;
    else
        low = cl_front_kid();
    if (oi || !low) return;
    fprintf(stderr, "[classic] an application quit, %lx is in front without a menu bar: re-activating\n",
        (unsigned long)low);
    cl_synth(0x13, 0, low);
    cl_synth(0x14, 0, cl_last_host.lowLongOfPSN);
    cl_synth(0x15, 2, low);
    cl_poke();
}

/* If the application that quits had just been in front, Mac OS 9 puts another one of Mac OS X's in front in its own
 * books */
static void cl_quit_front(void) {
    UInt32 kid = cl_front_kid();
    if (!cl_after_quit || --cl_after_quit || cl_front_on_tbe != 1 || !cl_tbe_is_front()) return;
    /* one is just being opened (Classic's startup window quits then): once it's there */
    if (!kid || cl_out_id || cl_now() - cl_done_at < 1) {
        cl_after_quit = 1;
        return;
    }
    {
        cl_synth(0x15, 2, kid);
        cl_poke();
    }
}

/* A full-screen program that is forced to quit, or crashes, leaves its cover over everything and the screen in its
   resolution. (On 10.4 too.) What it changed is noted here, and put back when it is gone. */
/* raw: the window server's number of the mode; width and height alone may be the Retina version or not */
static struct {
    long disp, raw;
    UInt32 low;
    CFDictionaryRef mode;
} cl_was[8];

extern long CGSGetCurrentDisplayMode(long disp, long *mode);

/* and where all the displays were: the others move when one changes its size, and stay there */
static struct {
    CGDisplayCount n;
    CGDirectDisplayID d[16];
    CGRect b[16];
} cl_layout;

/* for the Classic subsystem application, which puts the displays back if Classic itself ends before the program does:
 * display, width, height, bits, refresh rate */
static void cl_mode_file(void) {
    char p[64], b[1200];
    int i, fd, n = 0;
    snprintf(p, sizeof p, "/tmp/classic-%d.modes", (int)getuid());
    for (i = 0; i < 8; i++)
        if (cl_was[i].low) {
            long v[3] = {0, 0, 0};
            double r = 0;
            const CFStringRef k[3] = {kCGDisplayWidth, kCGDisplayHeight, kCGDisplayBitsPerPixel};
            CFNumberRef x;
            int j;
            for (j = 0; j < 3; j++)
                if ((x = CFDictionaryGetValue(cl_was[i].mode, k[j]))) CFNumberGetValue(x, kCFNumberLongType, &v[j]);
            if ((x = CFDictionaryGetValue(cl_was[i].mode, kCGDisplayRefreshRate)))
                CFNumberGetValue(x, kCFNumberDoubleType, &r);
            n += snprintf(b + n, sizeof b - n, "%lx %ld %ld %ld %g %ld\n", (unsigned long)cl_was[i].disp, v[0], v[1],
                v[2], r, cl_was[i].raw);
        }
    for (i = 0; n && i < (int)cl_layout.n; i++)
        n += snprintf(b + n, sizeof b - n, "@%x %d %d\n", (unsigned)cl_layout.d[i], (int)cl_layout.b[i].origin.x,
            (int)cl_layout.b[i].origin.y);
    cl_as_user();
    unlink(p);
    if (n && (fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0600)) >= 0) {
        write(fd, b, n);
        close(fd);
    }
    cl_as_root();
}

static void cl_mode_note(long disp) {
    int i, e = -1;
    UInt32 low = cl_front_low;
    for (i = 0; i < 8; i++) {
        if (cl_was[i].low && cl_was[i].disp == disp) return;
        if (!cl_was[i].low && e < 0) e = i;
    }
    if (e < 0 || !low || !cl_kid(low) || !(cl_was[e].mode = CGDisplayCurrentMode((CGDirectDisplayID)disp))) return;
    for (i = 0; i < 8 && !cl_was[i].low; i++);
    if (i == 8) {
        CGGetActiveDisplayList(16, cl_layout.d, &cl_layout.n);
        for (i = 0; i < (int)cl_layout.n; i++) cl_layout.b[i] = CGDisplayBounds(cl_layout.d[i]);
    }
    CFRetain(cl_was[e].mode);
    if (CGSGetCurrentDisplayMode(disp, &cl_was[e].raw)) cl_was[e].raw = -1;
    cl_was[e].disp = disp;
    cl_was[e].low = low;
    cl_mode_file();
}

static volatile int cl_own_change; /* Mac OS 9 has changed a display itself */

static void cl_layout_back(void) /* once all have their size again */
{
    CGDirectDisplayID d[16];
    CGDisplayCount n = 0, i;
    CGDisplayConfigRef c;
    int moved = 0;
    for (i = 0; i < 8; i++)
        if (cl_was[i].low) return;
    if (cl_layout.n < 2 || CGGetActiveDisplayList(16, d, &n) || n != cl_layout.n) return;
    for (i = 0; i < n; i++) {
        CGRect b = CGDisplayBounds(cl_layout.d[i]);
        if (!CGSizeEqualToSize(b.size, cl_layout.b[i].size)) return;
        if (!CGPointEqualToPoint(b.origin, cl_layout.b[i].origin)) moved = 1;
    }
    if (!moved || CGBeginDisplayConfiguration(&c)) return;
    for (i = 0; i < n; i++)
        CGConfigureDisplayOrigin(c, cl_layout.d[i], cl_layout.b[i].origin.x, cl_layout.b[i].origin.y);
    cl_own_change = 0; /* it is told of this */
    fprintf(stderr, "[gfx] the displays go back to their places: %d\n",
        (int)CGCompleteDisplayConfiguration(c, kCGConfigureForSession));
}

static void cl_mode_forget(int i) {
    CFRelease(cl_was[i].mode);
    cl_was[i].low = 0;
    cl_mode_file();
    cl_layout_back();
}

static void cl_follow_outside(long disp);
/* full-screen OpenGL: the display is captured, switched, and the context drawn to all of it */
extern int CGLSetFullScreen(void *ctx), CGLClearDrawable(void *ctx), CGLDestroyContext(void *ctx);
static void *volatile cl_fs_ctx;
static volatile CGDirectDisplayID cl_fs_disp;
static volatile UInt32 cl_fs_low;

static CGDisplayErr cl_CGDisplayCapture(CGDirectDisplayID d) {
    CGDisplayErr r;
    cl_mode_note((long)d);
    if (!(r = CGDisplayCapture(d))) {
        cl_fs_disp = d;
        cl_fs_low = cl_front_low;
    }
    return r;
}

static CGDisplayErr cl_CGDisplayRelease(CGDirectDisplayID d) {
    if (d == cl_fs_disp) cl_fs_disp = 0;
    return CGDisplayRelease(d);
}

static CGDisplayErr cl_CGDisplaySwitchToMode(CGDirectDisplayID d, CFDictionaryRef m) {
    cl_mode_time = cl_now();
    return CGDisplaySwitchToMode(d, m);
}
DYLD_INTERPOSE(cl_CGDisplaySwitchToMode, CGDisplaySwitchToMode)
/* For the whole session, like Mac OS 9's own changes: what CGDisplaySwitchToMode does ends with this process, and the
 * display would go to the program's resolution then */
extern long CGSConfigureDisplayMode(void *cfg, long disp, long mode);

static CGError cl_mode_back(int i) {
    CGDirectDisplayID d = (CGDirectDisplayID)cl_was[i].disp;
    CGDisplayConfigRef c;
    CGError e;
    cl_mode_time = cl_now();
    if ((e = CGBeginDisplayConfiguration(&c))) return e;
    if ((cl_was[i].raw < 0 || CGSConfigureDisplayMode(c, d, cl_was[i].raw)) &&
        (e = CGConfigureDisplayMode(c, d, cl_was[i].mode))) {
        CGCancelDisplayConfiguration(c);
        return e;
    }
    return CGCompleteDisplayConfiguration(c, kCGConfigureForSession);
}

extern int CGLSetSurface(void *ctx, int cid, int wid, int sid);

static int cl_CGLSetSurface(void *c, int cid, int wid, int sid) {
    int r = CGLSetSurface(c, cid, wid, sid);
    if (!r) {
        cl_gl_wid = wid;
        cl_gl_ctx = c;
    }
    return r;
}
DYLD_INTERPOSE(cl_CGLSetSurface, CGLSetSurface)

static int cl_CGLSetFullScreen(void *c) {
    int r = CGLSetFullScreen(c);
    if (!r) cl_fs_ctx = c;
    return r;
}

static int cl_CGLClearDrawable(void *c) {
    if (c == cl_fs_ctx) cl_fs_ctx = 0;
    if (c == cl_gl_ctx) cl_gl_wid = 0;
    return CGLClearDrawable(c);
}

static int cl_CGLDestroyContext(void *c) {
    if (c == cl_fs_ctx) cl_fs_ctx = 0;
    if (c == cl_gl_ctx) cl_gl_wid = 0;
    return CGLDestroyContext(c);
}
DYLD_INTERPOSE(cl_CGDisplayCapture, CGDisplayCapture)
DYLD_INTERPOSE(cl_CGDisplayRelease, CGDisplayRelease)
DYLD_INTERPOSE(cl_CGLSetFullScreen, CGLSetFullScreen)
DYLD_INTERPOSE(cl_CGLClearDrawable, CGLClearDrawable)
DYLD_INTERPOSE(cl_CGLDestroyContext, CGLDestroyContext)

/* Cleans up after a full-screen program that is gone: releases its display, removes its cover window and restores
   the resolution, if Mac OS 9 hasn't done so within 1.5 seconds. */
static void cl_left_check(void) {
    static int gone;
    int i, dead = 0;
    long wids[CL_NWIN], n = 0, lv;
    for (i = 0; i < 8 && !(cl_was[i].low && !cl_kid(cl_was[i].low)); i++);
    if (i == 8) {
        gone = 0;
        return;
    }
    if (++gone < 10) return; /* 1.5 s for Mac OS 9 to do it itself */
    gone = 0;
    dead = cl_was[i].low == cl_killed;
    if (cl_fs_disp && !cl_kid(cl_fs_low)) {
        CGDirectDisplayID d = cl_fs_disp;
        void *c = cl_fs_ctx;
        dead = 1;
        cl_fs_disp = 0;
        cl_fs_ctx = 0;
        if (c) CGLClearDrawable(c);
        for (i = 0; i < 8; i++)
            if (cl_was[i].low && cl_was[i].disp == (long)d) cl_mode_back(i);
        CGDisplayRelease(d);
        fprintf(stderr, "[gfx] a full-screen program is gone: its display is released\n");
    }
    if (cl_tbe_cid && CGSGetOnScreenWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &n) == 0)
        while (n-- > 0)
            if (!CGSGetWindowLevel(cl_tbe_cid, wids[n], &lv) && lv >= CGShieldingWindowLevel()) {
                dead = 1;
                CGSOrderWindow(cl_tbe_cid, wids[n], 0, 0, 0, 0, 0, 0);
                fprintf(stderr, "[gfx] the cover of a full-screen program that is gone is removed\n");
            }
    for (i = 0; i < 8; i++)
        if (cl_was[i].low && !cl_kid(cl_was[i].low)) {
            CGRect b = CGDisplayBounds((CGDirectDisplayID)cl_was[i].disp);
            long w = 0, h = 0;
            CFNumberRef v;
            if ((v = CFDictionaryGetValue(cl_was[i].mode, kCGDisplayWidth))) CFNumberGetValue(v, kCFNumberLongType, &w);
            if ((v = CFDictionaryGetValue(cl_was[i].mode, kCGDisplayHeight)))
                CFNumberGetValue(v, kCFNumberLongType, &h);
            if (dead) {
                if (w != (long)b.size.width || h != (long)b.size.height)
                    fprintf(stderr, "[gfx] display %lx goes back to %ldx%ld: %d\n", cl_was[i].disp, w, h,
                        (int)cl_mode_back(i));
                else
                    cl_follow_outside(cl_was[i].disp);
            }
            cl_mode_forget(i);
        }
}

/* When a program is ended by force, Mac OS 9 gives its memory back and then still takes a few steps on the program's
   stack. On a real Mac the memory is still there; Classic (10.4's too) has handed it to Mac OS X by then: it crashes,
   or opens nothing any more. So such memory stays a while longer. Classic gives memory back with vm_deallocate,
   vm_allocate at the same place and vm_protect(none), and takes it into use again with vm_protect. */
static struct {
    vm_address_t a;
    vm_size_t n;
    double t;
} cl_late[16];

static pthread_mutex_t cl_late_m = PTHREAD_MUTEX_INITIALIZER;

static int cl_late_find(vm_address_t a, vm_size_t n) {
    int i;
    for (i = 0; i < 16; i++)
        if (cl_late[i].n == n && cl_late[i].a == a) return i;
    return -1;
}

static kern_return_t cl_vm_deallocate(vm_map_t t, vm_address_t a, vm_size_t n) {
    int i;
    unsigned long from = (unsigned long)__builtin_return_address(0);
    if (from == 0x5e031b60 && n && cl_term_at && cl_now() - cl_term_at < 20) {
        pthread_mutex_lock(&cl_late_m);
        for (i = 0; i < 16 && cl_late[i].n; i++);
        if (i < 16) {
            cl_late[i].a = a;
            cl_late[i].n = n;
            cl_late[i].t = cl_now();
        }
        pthread_mutex_unlock(&cl_late_m);
        if (i < 16) {
            fprintf(stderr, "[classic] memory of an ended program (%lx+%lx) stays a while\n", (long)a, (long)n);
            return KERN_SUCCESS;
        }
    }
    return vm_deallocate(t, a, n);
}
DYLD_INTERPOSE(cl_vm_deallocate, vm_deallocate)

static kern_return_t cl_vm_allocate(vm_map_t t, vm_address_t *a, vm_size_t n, int anywhere) {
    int i = -1;
    if (!(anywhere & 1) && a) {
        pthread_mutex_lock(&cl_late_m);
        i = cl_late_find(*a, n);
        pthread_mutex_unlock(&cl_late_m);
    }
    return i >= 0 ? KERN_SUCCESS : vm_allocate(t, a, n, anywhere);
}
DYLD_INTERPOSE(cl_vm_allocate, vm_allocate)

/* now it goes: fresh, empty memory in its place, as Classic had asked for (cl_late_m held) */
static void cl_late_drop(int i) {
    vm_address_t a = cl_late[i].a;
    vm_size_t n = cl_late[i].n;
    cl_late[i].n = 0;
    vm_deallocate(mach_task_self(), a, n);
    vm_allocate(mach_task_self(), &a, n, 0);
    vm_protect(mach_task_self(), a, n, 0, VM_PROT_NONE);
    vm_inherit(mach_task_self(), a, n, VM_INHERIT_NONE);
}

static kern_return_t cl_vm_protect(vm_map_t t, vm_address_t a, vm_size_t n, boolean_t m, vm_prot_t p) {
    int i;
    kern_return_t r;
    pthread_mutex_lock(&cl_late_m);
    if (!p && cl_late_find(a, n) >= 0) {
        pthread_mutex_unlock(&cl_late_m);
        return KERN_SUCCESS;
    }
    /* in use again: without what the ended program left there */
    for (i = 0; i < 16; i++)
        if (cl_late[i].n && a < cl_late[i].a + cl_late[i].n && a + n > cl_late[i].a) cl_late_drop(i);
    r = vm_protect(t, a, n, m, p);
    pthread_mutex_unlock(&cl_late_m);
    return r;
}
DYLD_INTERPOSE(cl_vm_protect, vm_protect)

static void cl_late_check(void) {
    int i;
    for (i = 0; i < 16; i++)
        if (cl_late[i].n && cl_now() - cl_late[i].t > 15) {
            pthread_mutex_lock(&cl_late_m);
            if (cl_late[i].n && cl_now() - cl_late[i].t > 15) cl_late_drop(i);
            pthread_mutex_unlock(&cl_late_m);
        }
}

/* one had to be ended twice: after that Mac OS 9 often opens nothing any more, with 10.4's Classic too */
static int cl_kill_hard;

/* An application that is forced to quit while Classic goes to the background can stay, half ended: bring it forward and
 * end it once more */
static void cl_kill_check(void) {
    static int step;
    UInt32 low = cl_killed;
    double e;
    if (cl_kill_early) {
        cl_kill_early = 0;
        if (cl_kid(low)) {
            cl_synth(0x15, 0x10, low);
            cl_poke();
        }
    }
    if (!low || !cl_kid(low) || cl_kill_end >= cl_kill_start) {
        step = 0;
        return;
    }
    e = cl_now() - cl_kill_start;
    if (e < 1) step = 0;
    if (e > 9 && step == 0) {
        step = 1;
        cl_kill_hard = 1;
        fprintf(stderr, "[classic] %lx is still there: once more\n", (unsigned long)low);
        cl_front_request(low);
    } else if (e > 13 && step == 1) {
        step = 2;
        cl_enqueue_req(1, low, "");
        cl_synth(0x15, 0x10, low);
        cl_poke();
    }
}

/* Mac OS 9 doesn't get round to opening something: the program in front keeps it busy, or it has crashed (then 10.4's
 * Classic just sat there). Ask. */
static void *cl_stuck_ask(void *arg) {
    UInt32 id = cl_out_id;
    CFOptionFlags o = 0;
    SInt32 e = 0;
    CFUserNotificationRef u;
    const void *k[4], *v[4];
    CFDictionaryRef d;
    CFStringRef n = CFStringCreateWithCString(0, cl_out_name, kCFStringEncodingUTF8), t;
    t = CFStringCreateWithFormat(0, 0,
        cl_kill_hard
            ? CFSTR(
                  "Mac OS 9 hasn%Ct opened %C%@%C yet. It has probably stopped working since a program was forced to quit. If you force Classic to quit, it starts again when you open something, but changes in open Mac OS 9 documents that are not saved are lost.")
            : CFSTR(
                  "Mac OS 9 hasn%Ct opened %C%@%C yet. Another Mac OS 9 program may be busy, or Mac OS 9 has stopped working. If you force Classic to quit, changes in open Mac OS 9 documents that are not saved are lost."),
        (UniChar)0x2019, (UniChar)0x201c, n ? n : CFSTR("the file"), (UniChar)0x201d);
    fprintf(stderr, "[classic] \"%s\" isn't opening: asking\n", cl_out_name);
    k[0] = kCFUserNotificationAlertHeaderKey;
    v[0] = CFSTR("Classic is not responding.");
    k[1] = kCFUserNotificationAlertMessageKey;
    v[1] = t;
    k[2] = kCFUserNotificationDefaultButtonTitleKey;
    v[2] = CFSTR("Wait");
    k[3] = kCFUserNotificationAlternateButtonTitleKey;
    v[3] = CFSTR("Force Classic to Quit");
    d = CFDictionaryCreate(0, k, v, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if ((u = CFUserNotificationCreate(0, 180, kCFUserNotificationCautionAlertLevel, &e, d))) {
        /* it has opened after all */
        while (CFUserNotificationReceiveResponse(u, 1, &o))
            if (cl_out_id != id) {
                CFUserNotificationCancel(u);
                o = 0;
                break;
            }
        if (cl_out_id == id && (o & 3) == kCFUserNotificationAlternateResponse) {
            fprintf(stderr, "[classic] forced to quit\n");
            cl_ready_cleanup();
            kill(getpid(), SIGKILL);
        }
        CFRelease(u);
    }
    CFRelease(d);
    CFRelease(t);
    if (n) CFRelease(n);
    return 0;
}

static void cl_stuck_check(void) {
    static UInt32 asked;
    static double lim;
    pthread_t th;
    if (!lim) {
        const char *v = cfg_get("CLASSIC_STUCK_S");
        lim = v && atof(v) > 0 ? atof(v) : 30;
    }
    if (!cl_out_id || !cl_out_name[0] || cl_out_id == asked ||
        cl_now() - cl_out_t < (cl_kill_hard && lim > 10 ? 10 : lim) || !cl_ready_at || time(0) < cl_ready_at + 45)
        return;
    asked = cl_out_id;
    if (!pthread_create(&th, 0, cl_stuck_ask, 0)) pthread_detach(th);
}

/* The name of each window for Mission Control, where all of Mac OS 9's programs are one: the window's own title and its
   program's name. The titles are in Mac OS 9's list of windows (low memory 0x9d6), which is that of the program that
   runs just now: looked at again and again */
static int cl_peek(UInt32 a, void *to, int n) {
    vm_size_t got = 0;
    return a >= 0x100 && !vm_read_overwrite(mach_task_self(), a, n, (vm_address_t)to, &got) && got == (vm_size_t)n;
}

static void cl_set_title(int i, const unsigned char *t, TextEncoding enc) {
    static long (*set)(long, long, CFStringRef);
    static int looked;
    struct cl_child *k = cl_kid(cl_wowner[i].low);
    CFStringRef n, w, s;
    if (!looked) {
        looked = 1;
        if (dlsym(RTLD_DEFAULT, "classic_picture_diff")) set = dlsym(RTLD_DEFAULT, "CGSSetWindowTitle");
    }
    memcpy(cl_wowner[i].t, t, t[0] + 1);
    if (!set || !k || !k->name[0]) return;
    n = CFStringCreateWithCString(NULL, k->name, enc);
    w = CFStringCreateWithPascalString(NULL, t, enc);
    if (n && w) {
        s = !t[0] || CFEqual(n, w) ? CFRetain(n) : CFStringCreateWithFormat(NULL, NULL, CFSTR("%@ - %@"), w, n);
        if (s) {
            set(cl_tbe_cid, cl_wowner[i].wid, s);
            CFRelease(s);
        }
    }
    if (n) CFRelease(n);
    if (w) CFRelease(w);
}

/* the next visible window of the program that runs just now: its bounds (top, left, bottom, right) and title. *a: 0 at
 * first */
static int cl_next_window(UInt32 *a, SInt16 b[4], unsigned char t[64]) {
    unsigned char w[0x94];
    UInt32 h, p;
    int k;
    for (k = 0; k < 40; k++) {
        if (!(*a ? cl_peek(*a + 0x90, a, 4) : cl_peek(0x9d6, a, 4)) || !*a || !cl_peek(*a, w, sizeof w)) return 0;
        /* its structure region's bounds */
        memcpy(&h, w + 0x72, 4);
        if (!w[0x6e] || !cl_peek(h, &p, 4) || !cl_peek(p + 2, b, 8)) continue;
        if (t) {
            t[0] = 0;
            memcpy(&h, w + 0x86, 4);
            if (h && (!cl_peek(h, &p, 4) || !cl_peek(p, t, 1) || t[0] > 63 || !cl_peek(p, t, t[0] + 1))) continue;
        }
        return 1;
    }
    return 0;
}

static void cl_title_check(void) {
    UInt32 a = 0;
    unsigned char t[64];
    SInt16 b[4];
    char was[40];
    int i, k;
    TextEncoding enc = GetApplicationTextEncoding();
    if (!cl_tbe_cid) return;
    for (i = 0; i < cl_nwowner; i++)
        if (cl_wowner[i].t[0] == 255) cl_set_title(i, (const unsigned char *)"", enc);
    strcpy(was, cl_curapp());
    for (k = 0; k < 40 && cl_next_window(&a, b, t); k++)
        for (i = 0; i < cl_nwowner; i++) {
            CGRect r;
            struct cl_child *c = cl_kid(cl_wowner[i].low);
            if (!c || !cl_is_cur(c->low) || !memcmp(cl_wowner[i].t, t, t[0] + 1) ||
                CGSGetWindowBounds(cl_tbe_cid, cl_wowner[i].wid, &r) || fabs(r.origin.y - b[0]) > 3 ||
                fabs(r.origin.x - b[1]) > 3 || fabs(r.size.height - (b[2] - b[0])) > 3 ||
                fabs(r.size.width - (b[3] - b[1])) > 3 || strcmp(was, cl_curapp()))
                continue;
            cl_set_title(i, t, enc);
            break;
        }
}

static void *cl_front_thread(void *arg) {
    while (!cl_evt_port) usleep(200000);
    for (;;) {
        static int n;
        usleep(150000);
        cl_front_check();
        cl_quit_front();
        cl_kid_quit_check();
        cl_kiosk_check();
        cl_kill_check();
        cl_late_check();
        cl_stuck_check();
        cl_left_check();
        cl_lazy_check();
        if (cl_keep_step) cl_keep_front();
        if (n % 3 == 0) cl_title_check();
        if (++n % 6 == 0) {
            cl_process_check();
            cl_volume_check();
        }
    }
    return 0;
}

/* On 10.4 the Dock has no icon for the Mac OS 9 Finder, whose desktop is behind Mac OS X's: when it is chosen in Mac OS
   9's application menu and has no window, open one. (Not right after it has started.) */
static void cl_tiger_front(UInt32 low) {
    struct cl_child *k = cl_kid(low);
    static UInt32 was;
    if (k && low != was && k->type == 'FNDR' && k->creator != 'bbox') cl_finder_front = cl_now();
    was = low;
    if (k) cl_front_low = low;
    cl_front_on_tbe = k != 0;
}

static void *cl_tiger_thread(void *arg) {
    while (!cl_evt_port) usleep(200000);
    for (;;) {
        double f = cl_finder_front;
        ProcessSerialNumber p;
        usleep(150000);
        if (GetFrontProcess(&p) == noErr && !p.highLongOfPSN) cl_tiger_front(p.lowLongOfPSN);
        if (f && cl_now() - f > 0.6) {
            cl_finder_front = 0;
            if (cl_now() - cl_finder_born > 15 && cl_front_on_tbe == 1) cl_finder_window(1);
        }
        cl_left_check();
        cl_late_check();
        cl_lazy_check();
    }
    return 0;
}

extern long CGSWindowIsOrderedIn(long, long, unsigned char *);
static int cl_is_105(void);

/* Spaces: an application that comes forward and has windows, but none in the space on screen, takes the user to them
   (the Dock does that for the host's applications, unless the user turned it off) */
static void cl_space_follow(UInt32 low) {
    static OSStatus (*cur)(long, int *), (*set)(long, int), (*win)(long, long, int *);
    static int init;
    int now = 0, to = 0, i;
    Boolean ok = false;
    if (!init) {
        cur = dlsym(RTLD_DEFAULT, "CGSGetWorkspace");
        set = dlsym(RTLD_DEFAULT, "CGSSetWorkspace");
        win = dlsym(RTLD_DEFAULT, "CGSGetWindowWorkspace");
        init = 1;
    }
    if (!cl_is_105() || !cur || !set || !win || !cl_tbe_cid || cur(cl_tbe_cid, &now)) return;
    for (i = 0; i < cl_nwowner; i++) {
        /* a window that was never shown has no space (error 1001); one in another space isn't "ordered in" */
        int w = 0;
        if (cl_wowner[i].low != low || win(cl_tbe_cid, cl_wowner[i].wid, &w) || w <= 0) continue;
        if (w == now) return;
        if (w < 1000) to = w; /* larger: on every space */
    }
    if (!to) return;
    CFPreferencesAppSynchronize(CFSTR("com.apple.dock"));
    if (!CFPreferencesGetAppBooleanValue(CFSTR("workspaces-auto-swoosh"), CFSTR("com.apple.dock"), &ok) && ok) return;
    fprintf(stderr, "[classic] child %lx is in space %d, not %d: %ld\n", (unsigned long)low, to, now,
        (long)set(cl_tbe_cid, to));
}

/* Is the window out, on this desktop (Space) or another? (Behistun; elsewhere: on this one) */
static int cl_win_shown(long wid) {
    static long (*win)(long, long, int *);
    static int looked;
    unsigned char in = 0;
    int sp = 0;
    if (!looked) {
        looked = 1;
        if (dlsym(RTLD_DEFAULT, "classic_picture_diff"))
            win = dlsym(RTLD_DEFAULT, "CGSGetWindowWorkspaceIgnoringVisibility");
    }
    if (win) return !win(cl_tbe_cid, wid, &sp) && sp > 0;
    return !CGSWindowIsOrderedIn(cl_tbe_cid, wid, &in) && in;
}

/* Has this Mac OS 9 application a window on screen? The Finder's desktop (as large as the display) doesn't count. */
static int cl_has_window(UInt32 low) {
    int i, n = 0;
    CGRect d = CGDisplayBounds(CGMainDisplayID());
    for (i = 0; cl_tbe_cid && i < cl_nwowner; i++) {
        CGRect r;
        if (cl_wowner[i].low != low || !cl_win_shown(cl_wowner[i].wid) ||
            CGSGetWindowBounds(cl_tbe_cid, cl_wowner[i].wid, &r))
            continue;
        if ((r.size.width >= d.size.width && r.size.height >= d.size.height - 40) || r.size.width < 40 ||
            r.size.height < 12)
            continue;
        n++;
    }
    return n;
}

/* The Mac OS 9 Finder has no "New Window", and its desktop with the disks is behind Mac OS X's. Open the window of the
   disk Mac OS 9 is on, as a double-click on it does; with if_none only if the Finder has no window yet. Starts the
   Finder if needed. */
static void cl_finder_window(int if_none) {
    struct cl_child *k = 0;
    struct statfs f;
    char sys[1024];
    int i, t, n = 0;
    for (t = 0; t < 300; t++) {
        for (i = 0, k = 0; i < 256 && !k; i++)
            if (cl_kids[i].used && cl_kids[i].type == 'FNDR' && cl_kids[i].creator != 'bbox') k = &cl_kids[i];
        if (k && k->aeport) break;
        if (if_none) return;
        if (!t && !cl_real_finder()) {
            fprintf(stderr, "[classic] the Mac OS 9 Finder is turned off; no window\n");
            return;
        }
        if (!t) {
            cl_finder_start();
            TBE_DoServiceRequests();
        }
        usleep(100000);
    }
    if (!k || !k->aeport) return;
    if (t) sleep(3); /* it has just started */
    cl_front_request(k->low);
    if (if_none && (n = cl_has_window(k->low))) return;
    classic_sysfolder_path(sys, sizeof sys);
    if (statfs(sys, &f)) return;
    fprintf(stderr, "[classic] Mac OS 9 Finder window for \"%s\": %ld\n", f.f_mntonname,
        (long)cl_send_odoc(k, f.f_mntonname));
}

static void cl_child_to_front(UInt32 low) {
    cl_front_low = low;
    cl_space_follow(low);
    if (!cl_synth_on()) return;
    if (cl_tbe_is_front() && cl_front_on_tbe == 1) {
        /* When the last Mac OS 9 application quits, TBE hides its menu bar (the Finder stand-in has none) and only
           shows it again on activation. Classic stays the front host process here, so no activation arrives:
           send one (deactivate + activate) so the next application gets its menu bar. */
        unsigned char oi = 1;
        if (cl_mbar_wid && cl_tbe_cid && CGSWindowIsOrderedIn(cl_tbe_cid, cl_mbar_wid, &oi) == 0 && !oi) {
            fprintf(stderr, "[classic] menu bar hidden while Classic is front: re-activating\n");
            cl_synth(0x13, 0, low);
            cl_synth(0x14, 0, cl_last_host.lowLongOfPSN);
        }
    }
    cl_front_now(low);
}

static int cl_own_flush(long cid, CGRect dirty);
static int cl_lut_dirty_ext(void);
static int cl_leopard_gfx;
static int cl_refresh(int all);
static volatile int cl_cover_new;
static void cl_heal(void);
static void cl_watch_displays(void);

/* Shows what was drawn straight into the framebuffer: looks every CLASSIC_REFRESH_MS (500), or every 25 ms while
   the picture keeps changing. Also watches for changed displays. */
static void *cl_refresh_thread(void *arg) {
    const char *v = cfg_get("CLASSIC_REFRESH_MS");
    int ms = v ? atoi(v) : 500;
    if (ms <= 0) return 0;
    /* a game that draws straight to the screen is watched closely until it has been still for a second */
    for (;;) {
        static int busy;
        int k, lut = 0;
        for (k = 0; k < (busy                                 ? 25
                            : cl_lazy && cl_front_on_tbe != 1 ? 2 * ms
                                                              : ms) &&
                    !(lut = cl_lut_dirty_ext()) && !(k && cl_cover_new);
            k += 25)
            usleep(25000);
        if (cl_cover_new) {
            cl_cover_new = 0;
            lut = 1;
            cl_heal();
        }
        if (cl_refresh(lut))
            busy = 40;
        else if (busy)
            busy--;
        if (busy % 20 == 0) cl_watch_displays();
    }
    return 0;
}

static int cl_kids_used(int i) {
    return cl_kids[i].used && cl_app_type(cl_kids[i].type) && cl_kids[i].creator != 'bbox';
}

static struct cl_child *cl_kid_at(int i) {
    return &cl_kids[i];
}

static UInt32 cl_kid_low(int i) {
    return cl_kids[i].low;
}

static int cl_kids_used_any(int i) {
    return cl_kids[i].used;
}

static OSType cl_kid_type(int i) {
    return cl_kids[i].type;
}

/* Hidden Mac OS 9 applications. Mac OS 9 hides an application itself (its menu's Hide, or our service request) and
   reports it by setting attribute 0x400000 of the process; 10.4 then tells every application (notifications 0x20
   hidden, 0x40 shown). */
static UInt32 cl_hid[64];

static int cl_child_hidden(UInt32 low) {
    int i;
    for (i = 0; i < 64; i++)
        if (low && cl_hid[i] == low) return 1;
    return 0;
}

static void cl_set_hidden(UInt32 low, int on) {
    int i, was = cl_child_hidden(low);
    if (was == !!on) return;
    for (i = 0; i < 64; i++)
        if (cl_hid[i] == (on ? 0 : low)) {
            cl_hid[i] = on ? low : 0;
            break;
        }
    fprintf(stderr, "[classic] child %lx %s\n", (unsigned long)low, on ? "hidden" : "shown");
    cl_synth(0x15, on ? 0x20 : 0x40, low);
    cl_poke();
    cl_tell_proxy(low, on);
    /* as on 10.4, the application that was in front before comes forward */
    if (on && low == cl_front_low && cl_front_on_tbe == 1) {
        ProcessSerialNumber h = cl_last_host;
        if (h.lowLongOfPSN || h.highLongOfPSN) SetFrontProcess(&h);
    }
}

static int cl_is_child(UInt32 low) {
    return cl_kid(low) != 0;
}

static void cl_front_request(unsigned long low) {
    if (!cl_kid((UInt32)low)) return;
    if (cl_tiger()) {
        ProcessSerialNumber s = {0, 0};
        s.lowLongOfPSN = low;
        SetFrontProcess(&s);
        return;
    }
    cl_front_low = (UInt32)low;
    cl_space_follow((UInt32)low);
    cl_front_now((UInt32)low);
}

static int cl_open_running(const char *path) {
    int i;
    UInt32 low = 0;
    for (i = 0; i < 256; i++)
        if (cl_kids[i].used && cl_app_type(cl_kids[i].type) && cl_kids[i].type != 'FNDR' &&
            !strcmp(cl_kids[i].path, path))
            low = cl_kids[i].low;
    if (!low || low == cl_killed) return 0;
    if (cl_child_hidden(low)) {
        cl_enqueue_req(3, low, "");
        cl_poke();
    }
    cl_front_request(low);
    return 1;
}

static void classic_start_synth(void) {
    pthread_t th;
    if (!cl_synth_on()) return;
    if (cl_tiger()) {
        pthread_create(&th, 0, cl_tiger_thread, 0);
        if (cl_own_gfx()) pthread_create(&th, 0, cl_refresh_thread, 0);
        return;
    }
    pthread_create(&th, 0, cl_front_thread, 0);
    pthread_create(&th, 0, cl_poll_thread, 0);
    pthread_create(&th, 0, cl_refresh_thread, 0);
}

/* For a Mac OS 9 program: TBE's own information with the program's type, creator, PSN and name put in. For others
   the system's, with translated PSNs. */
static long cl_CPSGetProcessInfo(long a, long b, long c, long d, long e, long f, long g, long h) {
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    struct cl_child *k;
    if (cl_is_fake(p) && (k = cl_kid(p->lowLongOfPSN))) {
        long r;
        cl_self_psn();
        r = CPSGetProcessInfo((long)&cl_self, b, c, d, e, f, g, h);
        /* 10.4 on an Intel Mac doesn't know TBE. An error would tell Mac OS 9 that Classic isn't in front, and it
         * closes a menu that stays open after a click */
        if (r) {
            static int n;
            if (!n++) fprintf(stderr, "[cps] no information about this process (%ld)\n", r);
            if (b) memset((void *)b, 0, 0x2c);
            r = 0;
        }
        if (b) {
            UInt32 *w = (UInt32 *)b;
            w[0] = cl_self.highLongOfPSN;
            w[1] = cl_psn_to_guest(cl_self.lowLongOfPSN);
            w[4] = 0; /* flavour: 0 = Classic (TBE itself has 2). Mac OS 9 asks through BAL 0x162c (TBE 0x5e060408)
                         whether a Classic process is in front and closes click-to-open menus if not */
            w[6] = k->type;
            w[7] = k->creator;
            w[8] = 0xffffffff;
        }
        if (e) {
            UInt32 *w = (UInt32 *)e;
            w[0] = 0;
            w[1] = k->low;
        }
        if (f && g > 0) strlcpy((char *)f, k->name, (size_t)g);
        return r == 0 ? 0 : r;
    }
    {
        CL_PSN_IN(a) long r = CPSGetProcessInfo(a, b, c, d, e, f, g, h);
        if (r == 0) {
            cl_psn_out(b);
            cl_psn_out(e);
        }
        return r;
    }
}
DYLD_INTERPOSE(cl_CPSGetProcessInfo, CPSGetProcessInfo)
#define CL_PSN_REDIRECT(fn)                                                               \
    extern long fn(long, long, long, long, long, long, long, long);                       \
    static long cl_##fn(long a, long b, long c, long d, long e, long f, long g, long h) { \
        if (cl_is_fake((const ProcessSerialNumber *)a)) {                                 \
            cl_self_psn();                                                                \
            {                                                                             \
                long r = fn((long)&cl_self, b, c, d, e, f, g, h);                         \
                static int n;                                                             \
                if (n++ < 5)                                                              \
                    fprintf(stderr, "[cps] " #fn "(child %lx -> TBE) = %ld\n",            \
                        ((const ProcessSerialNumber *)a)->lowLongOfPSN, r);               \
                return 0;                                                                 \
            }                                                                             \
        }                                                                                 \
        { CL_PSN_IN(a) return fn(a, b, c, d, e, f, g, h); }                               \
    }                                                                                     \
    DYLD_INTERPOSE(cl_##fn, fn)

/* A Mac OS 9 program has finished starting: it comes to the front. When it is Classic Support (the Finder
   stand-in), Mac OS 9 as a whole is ready. */
static long cl_CPSSignalAppReady(long a, long b, long c, long d, long e, long f, long g, long h) {
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    if (cl_is_fake(p)) {
        struct cl_child *k = cl_kid(p->lowLongOfPSN);
        long r;
        cl_self_psn();
        r = CPSSignalAppReady((long)&cl_self, b, c, d, e, f, g, h);
        fprintf(stderr, "[cps] CPSSignalAppReady(child %lx) = %ld\n", (unsigned long)p->lowLongOfPSN, r);
        if (k && cl_app_type(k->type) && k->creator != 'bbox') cl_child_to_front(p->lowLongOfPSN);
        if (k && (k->type == 'FNDR' && k->creator == 'bbox') && k->creator == 'bbox') {
            if (cl_real_finder()) cl_finder_start();
            cl_mark_ready(p->lowLongOfPSN);
            cl_ready_at = time(0);
            fprintf(stderr, "[classic] Mac OS 9 is ready\n");
        }
        return 0;
    }
    if (cl_tiger()) {
        UInt32 low = (unsigned long)a > 0x1000 ? p->lowLongOfPSN : 0;
        struct cl_child *k = cl_kid(low);
        long r = CPSSignalAppReady(a, b, c, d, e, f, g, h);
        if (k && k->type == 'FNDR' && k->creator == 'bbox') {
            if (cl_real_finder()) {
                cl_finder_start();
                TBE_DoServiceRequests();
            }
            cl_mark_ready(low);
            cl_ready_at = time(0);
            fprintf(stderr, "[classic] Mac OS 9 is ready\n");
        }
        return r;
    }
    { CL_PSN_IN(a) return CPSSignalAppReady(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSSignalAppReady, CPSSignalAppReady)

/* Mac OS 9's application menu (Hide <application>, Hide Others, Show All) asks the host, which on 10.4 sends the
   request back to Classic for each of its applications. 10.5 knows only TBE: do that part here. */
static void cl_say(const char *cmd, UInt32 low) {
    char b[64];
    int fd, n;
    const char *p = cl_fifo_path();
    n = snprintf(b, sizeof b, "%s %lx\n", cmd, (unsigned long)low);
    if ((fd = open(p, O_WRONLY | O_NONBLOCK | O_NOFOLLOW)) >= 0) {
        write(fd, b, n);
        close(fd);
    }
}

/* the host's own applications: 10.5 refuses the all-in-one requests from TBE (1010) */
static void cl_host_show_all(int show) {
    ProcessSerialNumber p = {0, kNoProcess};
    while (GetNextProcess(&p) == 0) {
        ProcessInfoRec i;
        memset(&i, 0, sizeof i);
        i.processInfoLength = sizeof i;
        /* the stand-ins follow their applications */
        if (GetProcessInformation(&p, &i) || (i.processMode & modeOnlyBackground) || cl_skip_self(&p)) continue;
        if (!!IsProcessVisible(&p) != show) ShowHideProcess(&p, show);
    }
}

static long cl_CPSPostShowReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_is_fake((const ProcessSerialNumber *)a)) {
        cl_say("!show", ((const ProcessSerialNumber *)a)->lowLongOfPSN);
        return 0;
    }
    { CL_PSN_IN(a) return CPSPostShowReq(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSPostShowReq, CPSPostShowReq)

static long cl_CPSPostHideReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_is_fake((const ProcessSerialNumber *)a)) {
        cl_say("!hide", ((const ProcessSerialNumber *)a)->lowLongOfPSN);
        return 0;
    }
    { CL_PSN_IN(a) return CPSPostHideReq(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSPostHideReq, CPSPostHideReq)

static long cl_CPSPostHideMostReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    UInt32 low = 0;
    int i;
    long r;
    if (cl_is_fake((const ProcessSerialNumber *)a)) {
        low = ((const ProcessSerialNumber *)a)->lowLongOfPSN;
        cl_self_psn();
        /* its Dock stand-in is one of the "others" for the host */
        cl_keep_low = low;
        cl_keep_until = time(0) + 3;
        if ((r = CPSPostHideMostReq((long)&cl_self, b, c, d, e, f, g, h)) != 0) cl_host_show_all(0);
        cl_keep_step = 12;
    } else {
        CL_PSN_IN(a) r = CPSPostHideMostReq(a, b, c, d, e, f, g, h);
    }
    fprintf(stderr, "[cps] hide others than %lx = %ld\n", (unsigned long)low, r);
    for (i = 0; i < 256; i++)
        if (cl_kids_used(i) && cl_kid_low(i) != low) cl_say("!hide", cl_kid_low(i));
    return 0;
}
DYLD_INTERPOSE(cl_CPSPostHideMostReq, CPSPostHideMostReq)

static long cl_CPSPostShowAllReq(long a, long b, long c, long d, long e, long f, long g, long h) {
    int i;
    long r = CPSPostShowAllReq(a, b, c, d, e, f, g, h);
    fprintf(stderr, "[cps] show all = %ld\n", r);
    if (r) cl_host_show_all(1);
    for (i = 0; i < 64; i++)
        if (cl_hid[i]) cl_say("!show", cl_hid[i]);
    return 0;
}
DYLD_INTERPOSE(cl_CPSPostShowAllReq, CPSPostShowAllReq)
CL_PSN_REDIRECT(CPSBringNextToFront)
extern long CPSSetProcessAttributesForPSN(long, long, long, long, long, long, long, long);

static long cl_CPSSetProcessAttributesForPSN(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_is_fake((const ProcessSerialNumber *)a)) {
        UInt32 low = ((const ProcessSerialNumber *)a)->lowLongOfPSN;
        if (b & 0x400000)
            cl_set_hidden(low, 1);
        else if (c & 0x400000)
            cl_set_hidden(low, 0);
        /* one Mac OS 9 application, not all of Classic */
        b &= ~0x400000;
        c &= ~0x400000;
        if (!b && !c) return 0;
        cl_self_psn();
        CPSSetProcessAttributesForPSN((long)&cl_self, b, c, d, e, f, g, h);
        return 0;
    }
    { CL_PSN_IN(a) return CPSSetProcessAttributesForPSN(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSSetProcessAttributesForPSN, CPSSetProcessAttributesForPSN)

static long cl_CPSSetFrontProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    if (cl_is_fake(p)) {
        int was = cl_tbe_is_front() && cl_front_on_tbe == 1;
        long r = 0;
        cl_self_psn();
        if (!was) r = CPSSetFrontProcess((long)&cl_self, b, c, d, e, f, g, h);
        fprintf(stderr, "[cps] CPSSetFrontProcess(child %lx -> TBE) = %ld\n", (unsigned long)p->lowLongOfPSN, r);
        cl_child_to_front(p->lowLongOfPSN);
        return 0;
    }
    { CL_PSN_IN(a) return CPSSetFrontProcess(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSSetFrontProcess, CPSSetFrontProcess)

static long cl_CPSGetFrontProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CPSGetFrontProcess(a, b, c, d, e, f, g, h);
    ProcessSerialNumber *p = (ProcessSerialNumber *)a;
    cl_self_psn();
    if (r == 0 && p && p->highLongOfPSN == cl_self.highLongOfPSN && p->lowLongOfPSN == cl_self.lowLongOfPSN &&
        cl_front_low && cl_kid(cl_front_low)) {
        p->highLongOfPSN = 0;
        p->lowLongOfPSN = cl_front_low;
    }
    /* not for ours: 10.4's own look the same, and Mac OS 9 closed its menus after a click because Classic didn't seem
       to be in front */
    else if (r == 0)
        cl_psn_out(a);
    return r;
}
DYLD_INTERPOSE(cl_CPSGetFrontProcess, CPSGetFrontProcess)
extern long CPSUnregisterChild(long, long, long, long, long, long, long, long);

/* A Mac OS 9 program has quit: removes it from cl_kids, takes its windows off the screen and forgets them. */
static long cl_CPSUnregisterChild(long a, long b, long c, long d, long e, long f, long g, long h) {
    int quit = 0;
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    struct cl_child *k;
    if (cl_is_fake(p) || (cl_tiger() && (unsigned long)a > 0x1000 && cl_kid(p->lowLongOfPSN))) {
        if ((k = cl_kid(p->lowLongOfPSN))) {
            if (cfg_get("CLASSIC_GFX_LOG") && cl_term_at && cl_now() - cl_term_at < 5) cl_exit_report_("gone");
            fprintf(stderr, "[classic] child %lx (%s) exited (in %s, %.2f)\n", (unsigned long)k->low, k->name,
                cl_curapp(), cl_now());
            if (k->type == 'csui' && !cl_csui_done) cl_csui_done = time(0);
            quit = cl_app_type(k->type) && k->creator != 'bbox';
            k->used = 0;
            if (p->lowLongOfPSN == cl_killed) cl_kill_end = cl_now();
        }
        cl_write_apps_file();
        /* one that quit while hidden: its place was never free again */
        {
            int i;
            for (i = 0; i < 64; i++)
                if (cl_hid[i] == p->lowLongOfPSN) cl_hid[i] = 0;
        }
        if (cl_tiger()) {
            int i;
            for (i = 0; i < cl_nwowner; i++)
                if (cl_wowner[i].low == p->lowLongOfPSN) {
                    cl_wowner[i] = cl_wowner[--cl_nwowner];
                    i--;
                }
            if (cl_front_low == p->lowLongOfPSN) cl_front_low = 0;
            return CPSUnregisterChild(a, b, c, d, e, f, g, h);
        }
        {
            int i, m = 0;
            for (i = 0; i < cl_nwowner; i++)
                if (cl_wowner[i].low == p->lowLongOfPSN) {
                    /* the menu bar, which was drawn again while this application (a full-screen game) was in front, is
                     * for all of them */
                    if (cl_wowner[i].wid == cl_mbar_wid) {
                        cl_wowner[i].low = 0;
                        continue;
                    }
                    if (cl_tbe_cid) CGSOrderWindow(cl_tbe_cid, cl_wowner[i].wid, 0, 0, 0, 0, 0, 0);
                    cl_wowner[i] = cl_wowner[--cl_nwowner];
                    i--;
                    m++;
                }
            if (m) fprintf(stderr, "[classic]   ordered out %d window(s) of the child\n", m);
        }
        if (cl_front_low == p->lowLongOfPSN) cl_front_low = 0;
        if (quit) cl_kid_quit = 21;
        return 0;
    }
    { CL_PSN_IN(a) return CPSUnregisterChild(a, b, c, d, e, f, g, h); }
}
DYLD_INTERPOSE(cl_CPSUnregisterChild, CPSUnregisterChild)

/* Private AE server check-in for a (Classic child) process. Logged; see classic child faking. */
extern long aeCheckinApp(long, long, long, long, long, long, long, long);

/* Returns the port a process gets its Apple events on. A Mac OS 9 program with a made-up PSN gets a new port here;
   for TBE on 10.6, whose call fails, it is the port it is registered with. */
static long cl_aeCheckinApp(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r;
    if (cl_is_fake((const ProcessSerialNumber *)a)) {
        mach_port_t port = MACH_PORT_NULL;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
        mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
        if (e) *(UInt32 *)e = 0;
        {
            struct cl_child *k = cl_kid(((const ProcessSerialNumber *)a)->lowLongOfPSN);
            if (k) k->aeport = port;
        }
        fprintf(stderr, "[cps] aeCheckinApp(child %lx) faked -> port 0x%x\n",
            ((const ProcessSerialNumber *)a)->lowLongOfPSN, port);
        return port;
    }
    { CL_PSN_IN(a) r = aeCheckinApp(a, b, c, d, e, f, g, h); }
    if (cl_tiger()) {
        struct cl_child *k = (unsigned long)a > 0x1000 ? cl_kid(((const ProcessSerialNumber *)a)->lowLongOfPSN) : 0;
        if (k) k->aeport = (mach_port_t)r;
        return r;
    }
    /* 10.6: -600 */
    if (!r) {
        mach_port_t p = AEGetRegisteredMachPort();
        if (p) {
            r = p;
            if (e) *(UInt32 *)e = 0;
            fprintf(stderr, "[cps] aeCheckinApp: the Apple event port is 0x%x\n", p);
        }
    }
    fprintf(stderr, "[cps] aeCheckinApp(psn %lx.%lx, 0x%lx, name, 0x%lx, out=0x%lx) = 0x%lx  out=%lx\n",
        a ? ((unsigned long *)a)[0] : 0, a ? ((unsigned long *)a)[1] : 0, b, d, e, r, e ? *(unsigned long *)e : 0);
    if (c) {
        char t[256] = "";
        CFStringGetCString((CFStringRef)c, t, sizeof t, kCFStringEncodingUTF8);
        fprintf(stderr, "[cps]   name \"%s\"\n", t);
    }
    return r;
}
DYLD_INTERPOSE(cl_aeCheckinApp, aeCheckinApp)

/* ---- window-server event log: TBE's events come through CGSGetNextEventRecordFromMessage ----
   record: +8 type (0x15 = process notification), +0x6c subtype, +0x70/+0x74 PSN */
extern long CGSGetNextEventRecordFromMessage(long, long, long, long, long, long, long, long);

static void cl_log_evt(const char *src, const unsigned char *rec) {
    static int lim = -1, n;
    UInt32 t = *(UInt32 *)(rec + 8);
    if (lim < 0) {
        const char *v = cfg_get("CLASSIC_EVT_LOG");
        lim = v ? atoi(v) : 0;
    }
    if (!lim || n >= lim) return;
    if (!(t == 0x15 || t == 0x13 || t == 0x14 || cfg_get("CLASSIC_EVT_ALL"))) return;
    n++;
    {
        struct timeval tv;
        gettimeofday(&tv, 0);
        fprintf(stderr, "%ld.%03d ", (long)tv.tv_sec % 1000, (int)(tv.tv_usec / 1000));
    }
    fprintf(stderr, "[evt:%s] type 0x%lx sub 0x%x psn %lx.%lx loc %d,%d\n", src, (unsigned long)t,
        *(UInt16 *)(rec + 0x6c), (unsigned long)*(UInt32 *)(rec + 0x70), (unsigned long)*(UInt32 *)(rec + 0x74),
        (int)*(float *)(rec + 0xc), (int)*(float *)(rec + 0x10));
    if (cfg_get("CLASSIC_EVT_DUMP")) dump_mem("evt", (long)rec, 0xa0);
}

/* Pull everything pending from TBE's own connection and from the process's default connection (where 10.5
   routes keyboard, mouse-up/drag and process notifications), merge by timestamp (+0x1c), and queue it. */
static pthread_mutex_t cl_gather_m = PTHREAD_MUTEX_INITIALIZER;
static void cl_gather1(long cid, long len);

static void cl_gather(long cid, long len) {
    pthread_mutex_lock(&cl_gather_m);
    cl_gather1(cid, len);
    pthread_mutex_unlock(&cl_gather_m);
}

static void cl_outline_event(const unsigned char *rec);

/* A click on a window of a background program (the Control Strip: Mac OS 9 names no application for its window) while a
   Mac OS X application is in front. Mac OS 9 hears of no movement of the pointer while it is behind, and the strip
   opened the menu where the pointer was at the click before. So it hears where the pointer is and of the press a little
   later, and only then that it is in front: a click right after that is lost */
static void *cl_strip_wait(void *x) {
    usleep(50000);
    cl_click_held = 2;
    cl_poke();
    usleep(150000);
    cl_click_held = 0;
    return x;
}

static int cl_strip_click(long wid) {
    int i;
    pthread_t t;
    if (cl_tiger() || !wid || wid == cl_mbar_wid || cl_click_held) return 0;
    for (i = 0; i < cl_nwowner; i++)
        if (cl_wowner[i].wid == wid) return 0;
    cl_click_held = 1;
    if (pthread_create(&t, 0, cl_strip_wait, 0))
        cl_click_held = 0;
    else
        pthread_detach(t);
    return 1;
}

/* Collects the waiting events of TBE's connection and of the process's default one, corrects what newer systems
   fill in differently (window, event number, clicks), sorts them by time and queues them for Mac OS 9. */
static void cl_gather1(long cid, long len) {
    static unsigned char tmp[64][0xac];
    int nt = 0, i, j, k;
    long dcid = 0;
    static int fwd = -1;
    if (fwd < 0) {
        const char *v = cfg_get("CLASSIC_EVT_FORWARD");
        fwd = v ? atoi(v) : 1;
    }
    if (len > 0xac) len = 0xac;
    for (k = 0; k < 2; k++) {
        long c2 = k == 0 ? cid : (fwd ? (dcid = _CGSDefaultConnection()) : 0);
        if (!c2 || (k == 1 && c2 == cid)) continue;
        while (nt < 64) {
            memset(tmp[nt], 0, 0xac);
            if (CGSGetNextEventRecord(c2, tmp[nt], len) != 0 || *(UInt32 *)(tmp[nt] + 8) == 0) break;
            cl_awake();
            { /* Mouse events that 10.5 routes to the default connection (mouse-up, drags, moves) carry that
                 connection's window number (+0x2c, +0x64), not the TBE window the mouse went down in. Mac OS 9
                 then never sees the button come up in the window it is tracking - menus (the Apple menu, sticky
                 menus) and drags misbehave. Give them the window of the last mouse-down, as 10.4 does. */
                static UInt32 down_wid;
                UInt32 t = *(UInt32 *)(tmp[nt] + 8);
                if (k == 0 && (t == 1 || t == 3 || t == 25))
                    down_wid = *(UInt32 *)(tmp[nt] + 0x2c);
                else if (k == 1 && down_wid && (t == 2 || t == 4 || t == 5 || t == 6 || t == 7 || t == 26 || t == 27)) {
                    *(UInt32 *)(tmp[nt] + 0x2c) = down_wid;
                    *(UInt32 *)(tmp[nt] + 0x64) = down_wid;
                }
            }
            { /* 10.4 gives a mouse-down and its mouse-up the same event number (+0x6c) and click count (+0x70); 10.5
                 can leave them 0 (seen with posted events). Pair them up. */
                static UInt32 num = 1, d_num, d_clicks;
                UInt32 *q = (UInt32 *)tmp[nt], t = q[2];
                if ((t >= 1 && t <= 7) || (t >= 25 && t <= 27))
                    q[0x24 / 4] &= cfg_get("CLASSIC_KEEP_FLAGS") ? ~0UL : 0xffff0000UL;
                if (t == 1 || t == 3 || t == 25) {
                    if (!q[0x6c / 4] || (q[0x6c / 4] == d_num && !cfg_get("CLASSIC_KEEP_NUM"))) {
                        if (++num == d_num) num++;
                        q[0x6c / 4] = num;
                    }
                    if (!q[0x70 / 4]) q[0x70 / 4] = 1;
                    d_num = q[0x6c / 4];
                    d_clicks = q[0x70 / 4];
                } else if ((t == 2 || t == 4 || t == 26) && d_num) {
                    q[0x6c / 4] = d_num;
                    if (!q[0x70 / 4]) q[0x70 / 4] = d_clicks;
                }
            }
            if (*(UInt32 *)(tmp[nt] + 8) == 1 && cl_front_on_tbe != 1 && nt < 63 &&
                cl_strip_click(*(UInt32 *)(tmp[nt] + 0x28))) {
                memcpy(tmp[nt + 1], tmp[nt], 0xac);
                *(UInt32 *)(tmp[nt] + 8) = 5;
                nt++;
            }
            cl_log_evt(k ? "dflt" : "tbe", tmp[nt]);
            cl_outline_event(tmp[nt]);
            nt++;
        }
    }
    if (!nt) return;
    /* stable insertion sort by 64-bit timestamp */
    for (i = 1; i < nt; i++) {
        unsigned char x[0xac];
        unsigned long long tx;
        memcpy(x, tmp[i], 0xac);
        tx = *(unsigned long long *)(x + 0x1c);
        for (j = i; j > 0 && *(unsigned long long *)(tmp[j - 1] + 0x1c) > tx; j--) memcpy(tmp[j], tmp[j - 1], 0xac);
        memcpy(tmp[j], x, 0xac);
    }
    memcpy(cl_last_rec, tmp[nt - 1], 0xac);
    cl_have_last = 1;
    pthread_mutex_lock(&cl_queue_lock);
    for (i = 0; i < nt; i++)
        if (((cl_queue_tail + 1) & CL_SQ_MASK) != cl_queue_head) {
            memcpy(cl_queue[cl_queue_tail], tmp[i], 0xac);
            cl_queue_tail = (cl_queue_tail + 1) & CL_SQ_MASK;
        }
    pthread_mutex_unlock(&cl_queue_lock);
}

/* TBE got a message and asks for the event in it. It is given the next one of our queue, which cl_gather has
   filled; an empty event ends its loop. */
static long cl_CGSGetNextEventRecordFromMessage(long a, long b, long c, long d, long e, long f, long g, long h) {
    mach_msg_header_t *mh = (mach_msg_header_t *)b;
    static int merge = -1;
    if (merge < 0) {
        const char *v = cfg_get("CLASSIC_EVT_MERGE");
        merge = v ? atoi(v) : 1;
    }
    if (!cl_tbe_cid) cl_tbe_cid = a;
    if (mh && (unsigned long)mh > 0x1000) {
        if (mh->msgh_id == CL_POKE_ID)
            cl_poke_pending = 0;
        else if (!cl_evt_port && mh->msgh_local_port) {
            cl_evt_port = mh->msgh_local_port;
            fprintf(stderr, "[synth] event port %x (msg id %d)\n", cl_evt_port, mh->msgh_id);
        }
    }
    if (cl_tiger()) { /* as they come. 0x15, 2: which application is in front now */
        long r;
        const unsigned char *q = (const unsigned char *)c;
        /* ours */
        if (mh && (unsigned long)mh > 0x1000 && mh->msgh_id == CL_POKE_ID) {
            if (c && !cl_synth_pop((void *)c)) memset((void *)c, 0, d > 0xac ? 0xac : d);
            return 0;
        }
        r = CGSGetNextEventRecordFromMessage(a, b, c, d, e, f, g, h);
        if (r == 0 && c && *(UInt32 *)(q + 8)) {
            UInt32 t = *(UInt32 *)(q + 8), low = *(UInt32 *)(q + 0x74);
            cl_awake();
            if (t == 0x15 && *(UInt16 *)(q + 0x6c) == 2) { cl_tiger_front(low); }
            cl_outline_event(q);
        }
        return r;
    }
    if (!merge) {
        long r = CGSGetNextEventRecordFromMessage(a, b, c, d, e, f, g, h);
        if (r == 0 && c && *(UInt32 *)(c + 8)) {
            cl_log_evt("tbe", (unsigned char *)c);
            memcpy(cl_last_rec, (void *)c, 0xac);
            cl_have_last = 1;
            return r;
        }
        if (c && cl_synth_pop((void *)c)) return 0;
        return r;
    }
    if (!c) return CGSGetNextEventRecordFromMessage(a, b, c, d, e, f, g, h);
    cl_gather(a, d);
    if (cl_synth_pop((void *)c)) {
        /* trace what Mac OS 9 does after a mouse-up */
        if (*(UInt32 *)(c + 8) == 2 && cfg_get("CLASSIC_UP_BALWIN")) bal_window = atoi(cfg_get("CLASSIC_UP_BALWIN"));
        static int pn;
        if (cfg_get("CLASSIC_SYNTH_LOG") && pn++ < 400)
            fprintf(stderr, "[deliver] %.3f type 0x%lx sub 0x%x psn %lx\n", cl_now(), (unsigned long)*(UInt32 *)(c + 8),
                *(UInt16 *)(c + 0x6c), (unsigned long)*(UInt32 *)(c + 0x74));
        return 0;
    }
    memset((void *)c, 0, d > 0xac ? 0xac : d); /* null event ends TBE's read loop */
    return 0;
}
DYLD_INTERPOSE(cl_CGSGetNextEventRecordFromMessage, CGSGetNextEventRecordFromMessage)

/* CLASSIC_INPUT_LOG=n: log what the input-state calls answer, when an answer changes */
static int cl_input_log(void) {
    static int v = -1;
    if (v < 0) {
        const char *s = cfg_get("CLASSIC_INPUT_LOG");
        v = s ? atoi(s) : 0;
    }
    return v;
}

#define CL_INLOG(fn)                                                                       \
    extern long fn(long, long, long, long, long, long, long, long);                        \
    static long cl_##fn(long a, long b, long c, long d, long e, long f, long g, long h) {  \
        long r = fn(a, b, c, d, e, f, g, h);                                               \
        static long last = 0x12345678;                                                     \
        static int n;                                                                      \
        if (cl_input_log() && r != last && n++ < cl_input_log()) {                         \
            last = r;                                                                      \
            fprintf(stderr, "[input] " #fn "(%lx, %lx, %lx, %lx) = %lx\n", a, b, c, d, r); \
        }                                                                                  \
        return r;                                                                          \
    }                                                                                      \
    DYLD_INTERPOSE(cl_##fn, fn)
CL_INLOG(CGSInputKeyState)
CL_INLOG(CGSInputModifierKeyState)
CL_INLOG(CGSCurrentKeyboardEventSeed)
CL_INLOG(NXOpenEventStatus)
CL_INLOG(NXEventSystemInfo)
CL_INLOG(CGSShieldCursor)
CL_INLOG(CGSWarpCursorPosition)
CL_INLOG(CGSHardwareCursorActive)
extern long CGSGetCurrentCursorLocation(long, void *);

static long cl_CGSGetCurrentCursorLocation(long cid, void *pt) {
    long r = CGSGetCurrentCursorLocation(cid, pt);
    static int n;
    static float lx = -1, ly = -1;
    if (cfg_get("CLASSIC_CURSOR_LOG") && pt && (((float *)pt)[0] != lx || ((float *)pt)[1] != ly) && n++ < 300) {
        lx = ((float *)pt)[0];
        ly = ((float *)pt)[1];
        {
            struct timeval tv;
            gettimeofday(&tv, 0);
            fprintf(stderr, "%ld.%03d [cursor] CGSGetCurrentCursorLocation(%lx) = %ld -> %.0f,%.0f\n",
                (long)tv.tv_sec % 1000, (int)(tv.tv_usec / 1000), cid, r, lx, ly);
        }
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSGetCurrentCursorLocation, CGSGetCurrentCursorLocation)
/* ---- Classic buffering (Classic draws into the framebuffer; the window server buffers that for its windows) ---- */
#define CL_LOGWRAP(fn, lim)                                                                                 \
    extern long fn(long, long, long, long, long, long, long, long);                                         \
    static long cl_##fn(long a, long b, long c, long d, long e, long f, long g, long h) {                   \
        long r = fn(a, b, c, d, e, f, g, h);                                                                \
        static int n, bad;                                                                                  \
        if (cfg_get("CLASSIC_GFX_LOG") && (n++ < (lim) || (r && bad++ < 20)))                               \
            fprintf(stderr, "[gfx] " #fn "(%lx, %lx, %lx, %lx, %lx) = %ld (0x%lx)\n", a, b, c, d, e, r, r); \
        return r;                                                                                           \
    }                                                                                                       \
    DYLD_INTERPOSE(cl_##fn, fn)
/* On 10.5, keep the window server out of Classic mode: its Classic code paths write window contents straight to
   the screen when Classic windows change (stale pixels end up in the Dock's retained full-screen layer).
   The shim draws Classic's buffer into the windows itself. */
extern long CGSSetClassicBufferingMode(long, long, long, long, long, long, long, long);

static long cl_CGSSetClassicBufferingMode(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int skip = -1;
    long r;
    if (skip < 0) {
        const char *v = cfg_get("CLASSIC_NO_SERVER_CLASSIC");
        SInt32 gv = 0;
        Gestalt(gestaltSystemVersion, &gv);
        skip = v ? atoi(v) : cl_own_gfx();
    }
    r = skip ? 0 : CGSSetClassicBufferingMode(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSSetClassicBufferingMode(%lx, %ld) = %ld%s\n", a, b, r,
            skip ? " (not sent to the window server)" : "");
    return r;
}
DYLD_INTERPOSE(cl_CGSSetClassicBufferingMode, CGSSetClassicBufferingMode)
CL_LOGWRAP(CGSIsClassicBuffered, 20)
/* 10.5 CoreGraphics refuses CGSSetClassicWindowFlushMode (1010) unless a private "classic enabled" byte is set;
   nothing in 10.5 sets it, so TBE falls back to unbuffered direct-to-framebuffer drawing. Set it ourselves. */
extern long CGSSetClassicWindowFlushMode(long, long, long, long, long, long, long, long);

/* cl_leopard_gfx: set when 10.5 CoreGraphics needed the flush-mode fix (declared above) */
static long cl_CGSSetClassicWindowFlushMode(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSSetClassicWindowFlushMode(a, b, c, d, e, f, g, h);
    const char *v = cfg_get("CLASSIC_FORCE_FLUSHMODE");
    if (cl_host_104() || (cl_tiger() && cl_own_gfx())) {
        cl_leopard_gfx = 1;
        fprintf(stderr, "[gfx] CGSSetClassicWindowFlushMode(%ld) = %ld on 10.4: the Classic subsystem draws\n", a, r);
        return 0;
    }
    if (r == 1010 && (!v || atoi(v))) {
        unsigned char *fn = (unsigned char *)CGSSetClassicWindowFlushMode;
        UInt32 *ins = (UInt32 *)fn;
        /* expect: mfspr r0,lr ; bcl 20,31,+4 ; mfspr r10,lr ; mtspr lr,r0 ; addis r2,r10,HI ; lbz r0,LO(r2) */
        if (ins[0] == 0x7c0802a6 && ins[1] == 0x429f0005 && (ins[4] >> 16) == 0x3c4a && (ins[5] >> 16) == 0x8802) {
            long hi = (short)(ins[4] & 0xffff), lo = (short)(ins[5] & 0xffff);
            unsigned char *flag = fn + 8 + (hi << 16) + lo;
            *flag = 1;
            cl_leopard_gfx = 1;
            r = CGSSetClassicWindowFlushMode(a, b, c, d, e, f, g, h);
            fprintf(
                stderr, "[gfx] forced classic flush flag at %p; CGSSetClassicWindowFlushMode(%ld) = %ld\n", flag, a, r);
        } else
            fprintf(stderr, "[gfx] CGSSetClassicWindowFlushMode: unexpected code %08lx %08lx %08lx %08lx\n",
                (unsigned long)ins[0], (unsigned long)ins[1], (unsigned long)ins[4], (unsigned long)ins[5]);
    }
    if (cfg_get("CLASSIC_GFX_LOG")) fprintf(stderr, "[gfx] CGSSetClassicWindowFlushMode(%lx) = %ld\n", a, r);
    return r;
}
DYLD_INTERPOSE(cl_CGSSetClassicWindowFlushMode, CGSSetClassicWindowFlushMode)
/* ---- Own Classic flush. 10.5's window server blits the Classic buffer straight to the screen inside the shape,
   on top of whatever window is there (Dock's full-screen layer, Finder windows), and the compositor then paints
   over it. Instead, copy the dirty part of the Classic buffer into TBE's own windows through window contexts. ---- */
extern long CGSFlushClassicShape(long, long, long, long, long, long, long, long);
extern long CGSBoundingShapeGetRegion(long shape, long *region);
extern long CGSGetRegionBounds(long region, CGRect *r);
extern long CGSReleaseRegion(long region);
extern long CGSGetOnScreenWindowList(long cid, long target, long count, long *list, long *outCount);
extern long CGSGetWindowList(long cid, long target, long count, long *list, long *outCount);
extern long CGSWindowIsOrderedIn(long cid, long wid, unsigned char *out);
extern long CGSGetWindowBounds(long cid, long wid, CGRect *r);
extern CGContextRef CGWindowContextCreate(long cid, long wid, void *opts);
/* ---- 256 and thousands of colours ----
   Old programs switch the display to 256 colours. Really doing that gives every Mac OS X window wrong colours (and
   on 10.5 nothing reaches the screen that Classic draws), so the display stays at millions: Mac OS 9 sees the mode it
   asked for, draws into the shadow framebuffer in that format, and the flush converts it with the palette Mac OS 9 has
   set. Only a change of resolution reaches the hardware. CLASSIC_VIRTUAL_DEPTH=0 turns this off. */
extern long CGSConfigureDisplayMode(void *cfg, long disp, long mode);
extern long CGSConfigureDisplayOrigin(void *cfg, long disp, long x, long y);
extern long CGSCompleteDisplayConfiguration(void *cfg);
extern long CGSCancelDisplayConfiguration(void *cfg);
extern long CGSGetCurrentDisplayMode(long disp, long *mode);
extern long CGSGetDisplayModeDescriptionOfLength(long disp, long i, long *desc, long len);
extern long CGSGetDisplayPixelEncoding(long disp, char *out);
extern long CGSSetDisplayPalette(long disp, void *pal);
extern CGDeviceColor CGSPaletteGetColorAtIndex(void *pal, int i);
extern long CGSRegisterNotifyProc(void (*proc)(int, void *, unsigned, void *), int type, void *arg);

/* id: what Mac OS 9's side calls it (its place in the list), rid: the window server */
struct cl_dmode {
    long id, w, h, bpp, hz, rid;
};

/* What Mac OS 9 knows about a display. Each has its own framebuffer, row size, depth, modes and palette. */
struct cl_disp {
    long id;
    int used;
    /* Mac OS 9's framebuffer (depth: CGSGetDisplayDepth's code) */
    void *base;
    long rowbytes, depth;
    size_t size;
    void *shadow;
    struct cl_dmode dm[1024];
    int ndm;
    volatile int vdepth; /* bytes per pixel Mac OS 9 sees, 0 = the real ones */
    volatile int vbits; /* 1, 2 or 4: several pixels in a byte (vdepth is 1 then); else 0 */
    volatile long vmode, vreal, vw; /* the mode Mac OS 9 thinks is on, the real one behind it, its width */
    int vpend, vnoop;
    struct cl_dmode vnew;
    long vnewreal;
    UInt32 lut[256];
    volatile int lut_dirty;
    /* its size, number of modes, mode and modes while it was there */
    CGSize last;
    volatile long rn;
    long rmax, rcur, (*volatile rd)[0x21];
};

#define CL_NDISP 16
static struct cl_disp cl_disps[CL_NDISP];
static pthread_mutex_t cl_dispm = PTHREAD_MUTEX_INITIALIZER;

/* (today's CGDisplayIsActive says yes for a display that is gone) */
static int cl_disp_here(CGDirectDisplayID id) {
    CGDirectDisplayID d[CL_NDISP];
    CGDisplayCount n = 0, i;
    if (CGGetActiveDisplayList(CL_NDISP, d, &n)) return 1;
    for (i = 0; i < n; i++)
        if (d[i] == id) return 1;
    return 0;
}

static struct cl_disp *cl_disp_for(long id) {
    int i;
    struct cl_disp *D = 0;
    pthread_mutex_lock(&cl_dispm);
    for (i = 0; i < CL_NDISP && !D; i++)
        if (cl_disps[i].used && cl_disps[i].id == id) D = &cl_disps[i];
    for (i = 0; i < CL_NDISP && !D; i++)
        if (!cl_disps[i].used) {
            D = &cl_disps[i];
            D->id = id;
            D->used = 1;
        }
    /* all taken: a display that is gone makes room. Its framebuffer stays, Mac OS 9 may still draw there. */
    for (i = 0; i < CL_NDISP && !D; i++)
        if (!cl_disp_here((CGDirectDisplayID)cl_disps[i].id)) {
            D = &cl_disps[i];
            memset(D, 0, sizeof *D);
            D->id = id;
            D->used = 1;
        }
    pthread_mutex_unlock(&cl_dispm);
    return D ? D : &cl_disps[CL_NDISP - 1];
}

/* What the window server says about a display's modes; for one that is gone, what it said before */
extern long CGSGetNumberOfDisplayModes(long disp, long *n);
extern long CGSGetCurrentDisplayMode(long disp, long *mode);

static long cl_raw_GetNumberOfDisplayModes(long disp, long *n) {
    struct cl_disp *D = cl_disp_for(disp);
    long r;
    if (D->rn && !cl_disp_here(disp)) {
        *n = D->rn;
        return 0;
    }
    /* a display just plugged in changes its list. The old table isn't freed, another thread may be at it */
    r = CGSGetNumberOfDisplayModes(disp, n);
    if (r == 0 && *n > 0 && *n != D->rn) {
        if (*n > D->rmax) {
            long (*t)[0x21] = calloc(*n, sizeof *t);
            if (!t) return r;
            D->rn = 0;
            D->rd = t;
            D->rmax = *n;
        }
        D->rn = *n;
    }
    return r;
}

static long cl_raw_GetDisplayModeDescriptionOfLength(long disp, long i, long *d, long len) {
    struct cl_disp *D = cl_disp_for(disp);
    long r;
    size_t z = len < (long)sizeof *D->rd ? (size_t)len : sizeof *D->rd;
    if (D->rn && !cl_disp_here(disp)) {
        if (i < 0 || i >= D->rn) return 1001;
        memcpy(d, D->rd[i], z);
        return 0;
    }
    r = CGSGetDisplayModeDescriptionOfLength(disp, i, d, len);
    if (r == 0 && i >= 0 && i < D->rn && z == sizeof *D->rd) memcpy(D->rd[i], d, z);
    return r;
}

static long cl_raw_GetCurrentDisplayMode(long disp, long *mode) {
    struct cl_disp *D = cl_disp_for(disp);
    long r;
    if (D->rn && !cl_disp_here(disp)) {
        *mode = D->rcur;
        return 0;
    }
    r = CGSGetCurrentDisplayMode(disp, mode);
    if (r == 0) D->rcur = *mode;
    return r;
}

static CGRect cl_all_displays(void) {
    CGDirectDisplayID d[16];
    CGDisplayCount n = 0, i;
    CGRect u = CGDisplayBounds(CGMainDisplayID());
    if (CGGetActiveDisplayList(16, d, &n) == 0)
        for (i = 0; i < n; i++) u = CGRectUnion(u, CGDisplayBounds(d[i]));
    return u;
}

static int cl_vcfgreal, cl_vbusy;
/* what TBE wants called when the displays are about to change (100) and have changed (101), and its arguments */
static void (*cl_display_proc[2])(int, void *, unsigned, void *);
static void *cl_display_proc_arg[2];
static int cl_is_105(void);

static int cl_vd_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *v = cfg_get("CLASSIC_VIRTUAL_DEPTH");
        on = cl_own_gfx() && !(v && !atoi(v));
    }
    return on;
}

static long cl_CGSRegisterNotifyProc(void (*proc)(int, void *, unsigned, void *), int type, void *arg) {
    if (type == 100 || type == 101) {
        cl_display_proc[type - 100] = proc;
        cl_display_proc_arg[type - 100] = arg;
    }
    return CGSRegisterNotifyProc(proc, type, arg);
}
DYLD_INTERPOSE(cl_CGSRegisterNotifyProc, CGSRegisterNotifyProc)

static struct cl_dmode *cl_dm_rid(struct cl_disp *D, long id) {
    int i, b = -1;
    for (i = 0; i < D->ndm; i++)
        if (D->dm[i].rid == id && D->dm[i].bpp >= 8 && (b < 0 || D->dm[i].bpp > D->dm[b].bpp)) b = i;
    return b < 0 ? 0 : &D->dm[b];
}

static struct cl_dmode *cl_dm_id(struct cl_disp *D, long id) {
    int i;
    for (i = 0; i < D->ndm; i++)
        if (D->dm[i].id == id) return &D->dm[i];
    return 0;
}

/* 16 and 4 colours, and black and white. No Mac OS X display has them, but some old programs want just that.
   TruBlueEnvironment makes its list from what the window server offers: add these to every resolution that has 256
   colours, next to it (it numbers the resolutions in the order of the list). Mac OS 9 draws into its framebuffer as it
   does with 256 colours, and cl_own_flush_locked unpacks it. Its Display Manager wants the depth modes in this order:
   0x80 black and white, 4, 16, 256 colours, thousands, 0x85 millions (without them, 0x80 is 256 colours).
   CLASSIC_LOW_DEPTHS=0: without. */
extern long CGSGetNumberOfDisplayModes(long disp, long *n);

static struct {
    long disp;
    int n;

    struct {
        short real, bits;
    } e[512];
} cl_mode_lists[CL_NDISP];

static int cl_low_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *v = cfg_get("CLASSIC_LOW_DEPTHS");
        on = cl_vd_on() && !(v && !atoi(v));
    }
    return on;
}

static int cl_rowbytes(long w, int bits) {
    return (int)(((w * bits + 7) / 8 + 31) & ~31);
}

/* The display's list of modes as Mac OS 9 sees it: the real ones the window server accepts, and after each
   resolution those with fewer colors that the display lacks. cl_mode_lists keeps which real mode is behind each. */
static long cl_CGSGetNumberOfDisplayModes(long disp, long *n) {
    long r = cl_raw_GetNumberOfDisplayModes(disp, n), i, d[0x21], w = 0, h = 0, hz = 0, real = *n;
    int k, m = 0, at8 = -1, at32 = -1, has16 = 0;
    long cur = -1;
    if (r || !cl_low_on() || real > 300) return r;
    k = cl_disp_for(disp) - cl_disps;
    cl_raw_GetCurrentDisplayMode(disp, &cur);
    for (i = 0; i <= real; i++) {
        memset(d, 0, sizeof d);
        if (i < real && cl_raw_GetDisplayModeDescriptionOfLength(disp, i, d, sizeof d)) continue;
        /* listed, but the window server refuses to switch to it: a game that got 640 x 480 offered there would fail,
         * now it takes the next larger one */
        if (i < real && !(d[1] & 1) && i != cur) continue;
        if (i == real || (i && (d[2] != w || d[3] != h || d[9] != hz))) { /* the end of a resolution */
            /* The display of a virtual Mac has millions of colours and nothing else: thousands and 256 colours are
             * added, too. */
            int b;
            if (at32 >= 0)
                for (b = at8 >= 0 ? 4 : has16 ? 8 : 16; b && m < 510; b >>= 1) {
                    cl_mode_lists[k].e[m].real = at8 >= 0 ? at8 : at32;
                    cl_mode_lists[k].e[m++].bits = b;
                }
            at8 = at32 = -1;
            has16 = 0;
        }
        if (i == real || m >= 510) continue;
        w = d[2];
        h = d[3];
        hz = d[9];
        if (d[6] == 8) at8 = i;
        if (d[6] == 16) has16 = 1;
        if (d[6] == 32) at32 = i;
        cl_mode_lists[k].e[m].real = i;
        cl_mode_lists[k].e[m++].bits = 0;
    }
    cl_mode_lists[k].disp = disp;
    cl_mode_lists[k].n = m;
    *n = m;
    return r;
}
DYLD_INTERPOSE(cl_CGSGetNumberOfDisplayModes, CGSGetNumberOfDisplayModes)

/* TruBlueEnvironment's own records: a display has 0x84 bytes (0x0c its place, 0x20 bits per pixel now, 0x70 number of
 * modes, 0x74 the modes of 0x94 bytes: 4 depth mode, 0x24 bits per pixel) */
static char *cl_tbe_displays(int *n) {
    char *s = *(char **)0x5e0a3530;
    if (!s) return 0;
    *n = *(int *)(s + 0x14);
    if (*n < 0 || *n > 20) *n = 0;
    return *(char **)(s + 0x10);
}

/* A real Mac's window server lists every display there can be, plugged in or not. TruBlueEnvironment counts them once,
   before it has its record, and makes room for that many: here the ones that are on now, and a display plugged in later
   was written over other things. Room for 20, as much as it ever asks for. ponytail: Mac OS 9 counts them once, too, so
   a display plugged in later is used when Classic starts again. Empty places from the start, as on a real Mac, made it
   mirror all displays at 640 x 480, and so did keeping a display that is gone as switched off. */
extern long CGSGetDisplayList(long max, long *ids, long *n);

/* The displays for TruBlueEnvironment, which numbers them by their place here: the main one, then the others in the
   order they came. One that is gone stays, as on a real Mac, where a display can come back; it counts as on, but lies
   on the main one (cl_disp_gone). */
static long cl_display_list(long max, long *ids, long *n) {
    static long known[20];
    static int nk;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    CGDirectDisplayID d[CL_NDISP];
    CGDisplayCount c = 0;
    int i, k;
    if (CGGetActiveDisplayList(CL_NDISP, d, &c) || !c) return 1000;
    pthread_mutex_lock(&m);
    for (i = 0; i < (int)c; i++) {
        for (k = 0; k < nk && known[k] != (long)d[i]; k++);
        /* full: in the place of one that is gone */
        if (k == nk && nk == 20) {
            for (k = nk - 1; k > 0 && cl_disp_here(known[k]); k--);
            known[k] = d[i];
        }
        if (k == nk) known[nk++] = d[i];
        if (d[i] == CGMainDisplayID()) {
            for (; k > 0; k--) known[k] = known[k - 1];
            known[0] = d[i];
        }
    }
    for (i = 0; ids && i < nk && i < max; i++) ids[i] = known[i];
    if (n) *n = nk;
    pthread_mutex_unlock(&m);
    return 0;
}

static long cl_CGSGetDisplayList(long max, long *ids, long *n) {
    long r = cl_own_gfx() ? cl_display_list(max, ids, n) : CGSGetDisplayList(max, ids, n);
    if (r == 0 && n && !*(char **)0x5e0a3530) *n = 20;
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayList, CGSGetDisplayList)
extern long CGSGetActiveDisplayList(long max, long *ids, long *n);

static long cl_CGSGetActiveDisplayList(long max, long *ids, long *n) {
    return cl_own_gfx() ? cl_display_list(max, ids, n) : CGSGetActiveDisplayList(max, ids, n);
}
DYLD_INTERPOSE(cl_CGSGetActiveDisplayList, CGSGetActiveDisplayList)

/* QuickDraw keeps the length of a row in 14 bits: 4095 pixels with millions of colours. On a wider display (real
   pixels, not a Retina display's points) Mac OS 9 has the left part of it; 3840 needs no padding at any depth.
   CLASSIC_MAX_WIDTH: another limit */
static long cl_max_width(void) {
    static long w;
    if (!w) {
        const char *v = cfg_get("CLASSIC_MAX_WIDTH");
        w = v ? atoi(v) & ~255 : 0;
        if (w < 640 || w > 3840) w = 3840;
    }
    return w;
}

/* millions: its own framebuffer's, whatever the window server says */
static long cl_disp_rb(long disp) {
    struct cl_disp *D = cl_disp_for(disp);
    long w = D->last.width > 0 && !cl_disp_here(disp) ? (long)D->last.width
                                                      : (long)CGDisplayPixelsWide((CGDirectDisplayID)disp);
    return cl_rowbytes(w > cl_max_width() ? cl_max_width() : w, 32);
}

static void cl_low_codes(long disp) {
    int n = 0, i, k;
    char *t = cl_low_on() ? cl_tbe_displays(&n) : 0;
    if (!t) return;
    for (i = 0; i < n; i++, t += 0x84)
        if (*(long *)t == disp && *(char **)(t + 0x74))
            for (k = 0; k < *(int *)(t + 0x70); k++) {
                char *m = *(char **)(t + 0x74) + 0x94 * k;
                int b = *(int *)(m + 0x24);
                *(int *)(m + 4) = b == 1 ? 0x80 : b == 2 ? 0x81 : b == 4 ? 0x82 : b == 8 ? 0x83 : b == 32 ? 0x85 : 0x84;
            }
}

extern long CGSNewRegionWithRect(const CGRect *r, long *out);

/* it calls this right after noting the depth of a display */
static long cl_CGSNewRegionWithRect(const CGRect *r, long *reg) {
    int n = 0, i;
    char *t = cl_low_on() ? cl_tbe_displays(&n) : 0;
    for (i = 0; t && i < n; i++)
        if ((char *)r == t + 0x84 * i + 0xc) {
            int b = cl_disp_for(*(long *)(t + 0x84 * i))->vbits;
            if (b) *(int *)(t + 0x84 * i + 0x20) = b;
        }
    return CGSNewRegionWithRect(r, reg);
}
DYLD_INTERPOSE(cl_CGSNewRegionWithRect, CGSNewRegionWithRect)

/* Describes mode i of the list made above. For a mode with fewer colors, the description of the real one is changed
   to say so. Also remembers each mode for cl_CGSConfigureDisplayMode. */
static long cl_CGSGetDisplayModeDescriptionOfLength(long disp, long i, long *d, long len) {
    long r, vi = -1, rid;
    int k, b = 0;
    k = cl_disp_for(disp) - cl_disps;
    if (cl_low_on() && cl_mode_lists[k].disp == disp && i >= 0 && i < cl_mode_lists[k].n) {
        vi = i;
        b = cl_mode_lists[k].e[i].bits;
        i = cl_mode_lists[k].e[i].real;
    }
    r = cl_raw_GetDisplayModeDescriptionOfLength(disp, i, d, len);
    /* TruBlueEnvironment takes a mode's place in the list for its number */
    rid = r == 0 && len >= 4 ? d[0] : 0;
    if (r == 0 && vi >= 0 && len >= 4) d[0] = vi;
    if (r == 0 && b && len >= 0x28) {
        /* as a real mode says it: kind of depth, bits of a colour, the pixel's layout */
        if (d[6] == 32 && len >= 0x70) {
            memset(d + 0xc, 0, 0x40);
            d[4] = b == 16 ? 3 : 2;
            d[7] = b == 16 ? 5 : 2;
            strcpy((char *)(d + 0xc), b == 16 ? "-RRRRRGGGGGBBBBB" : "PPPPPPPP");
        }
        d[5] = cl_rowbytes(d[2], b);
        d[6] = b;
    }
    if (r == 0 && len >= 0x28 && d[2] > cl_max_width()) {
        d[2] = cl_max_width();
        d[5] = cl_rowbytes(d[2], d[6]);
    }
    if (r == 0 && len >= 0x28) {
        struct cl_disp *D = cl_disp_for(disp);
        struct cl_dmode *m = cl_dm_id(D, d[0]);
        if (!m && D->ndm < 1024) m = &D->dm[D->ndm++];
        if (m) {
            m->id = d[0];
            m->w = d[2];
            m->h = d[3];
            m->bpp = d[6];
            m->hz = d[9];
            m->rid = rid;
        }
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayModeDescriptionOfLength, CGSGetDisplayModeDescriptionOfLength)

static long cl_CGSGetCurrentDisplayMode(long disp, long *mode) {
    long r = cl_raw_GetCurrentDisplayMode(disp, mode);
    struct cl_disp *D = cl_disp_for(disp);
    cl_low_codes(disp);
    if (r == 0 && mode && D->vdepth) {
        if (*mode == D->vreal)
            *mode = D->vmode;
        else if (!cl_vbusy) {
            fprintf(stderr, "[gfx] display %lx was changed from outside: Mac OS 9 follows\n", disp);
            D->vdepth = D->vbits = 0;
        }
    }
    if (r == 0 && mode && !(D->vdepth && *mode == D->vmode)) {
        struct cl_dmode *m = cl_dm_rid(D, *mode);
        if (m) *mode = m->id;
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSGetCurrentDisplayMode, CGSGetCurrentDisplayMode)
static int cl_user_bits = 32; /* the number of colours the user has chosen for Mac OS 9, in bits per pixel */

/* Mac OS 9 asks for a mode. If only its number of colors is not today's, the display stays or changes to a mode
   with millions of colors of that size, and the difference is only noted (vpend) until the configuration is
   completed. */
static long cl_CGSConfigureDisplayMode(void *cfg, long disp, long mode) {
    struct cl_disp *D = cl_disp_for(disp);
    struct cl_dmode *m = cl_dm_id(D, mode);
    long cur = -1, real = -1, r;
    int i;
    cl_mode_note(disp);
    cl_mode_time = cl_now();
    if (!cl_vd_on() || !m || cl_raw_GetCurrentDisplayMode(disp, &cur)) {
        cl_vcfgreal = 1;
        r = CGSConfigureDisplayMode(cfg, disp, m ? m->rid : mode);
        fprintf(stderr,
            "[gfx] Mac OS 9 asks for display %lx mode %ld: passed on = %ld (virtual %d, known %d of %d, now %ld)\n",
            disp, mode, r, cl_vd_on(), m != 0, D->ndm, cur);
        return r;
    }
    if (m->bpp == 32)
        real = m->rid;
    else {
        for (i = 0; i < D->ndm && real < 0; i++)
            if (D->dm[i].rid == cur && D->dm[i].bpp == 32 && D->dm[i].w == m->w && D->dm[i].h == m->h) real = cur;
        for (i = 0; i < D->ndm && real < 0; i++)
            if (D->dm[i].bpp == 32 && D->dm[i].w == m->w && D->dm[i].h == m->h && D->dm[i].hz == m->hz)
                real = D->dm[i].rid;
        for (i = 0; i < D->ndm && real < 0; i++)
            if (D->dm[i].bpp == 32 && D->dm[i].w == m->w && D->dm[i].h == m->h) real = D->dm[i].rid;
        if (real < 0 && m->bpp < 8) return 1001;
        if (real < 0) {
            cl_vcfgreal = 1;
            return CGSConfigureDisplayMode(cfg, disp, m->rid);
        }
    }
    { /* When a program changes one display, Mac OS 9 puts the others back to the colours it has in its own preferences:
         not over the number the user has chosen in the Classic subsystem */
        static long last;
        static double at;
        struct cl_dmode *now = D->vdepth ? cl_dm_id(D, D->vmode) : 0;
        if (now && now->bpp == cl_user_bits && real == cur && m->bpp != now->bpp && last && last != disp &&
            cl_now() - at < 3) {
            fprintf(stderr, "[gfx] display %lx keeps its %ld bits\n", disp, now->bpp);
            m = now;
            mode = now->id;
        } else {
            last = disp;
            at = cl_now();
        }
    }
    D->vpend = 1;
    D->vnew = *m;
    D->vnewreal = real;
    fprintf(stderr, "[gfx] Mac OS 9 asks for display %lx: %ldx%ld, %ld bits (mode %ld): real mode %ld%s\n", disp, m->w,
        m->h, m->bpp, mode, real, real == cur ? ", already on" : "");
    if (real == cur) {
        D->vnoop = 1;
        return 0;
    }
    r = CGSConfigureDisplayMode(cfg, disp, real);
    if (r == 0)
        cl_vcfgreal = 1;
    else
        D->vpend = 0;
    return r;
}
DYLD_INTERPOSE(cl_CGSConfigureDisplayMode, CGSConfigureDisplayMode)

static long cl_CGSConfigureDisplayOrigin(void *cfg, long disp, long x, long y) {
    cl_vcfgreal = 1;
    return CGSConfigureDisplayOrigin(cfg, disp, x, y);
}
DYLD_INTERPOSE(cl_CGSConfigureDisplayOrigin, CGSConfigureDisplayOrigin)

/* Nothing changed for the window server, so tell TBE ourselves. Its state (0x1b4 of its record): 0 nothing going on, 1
   Mac OS 9 is changing a display and waits for the news, 2 Mac OS 9 has been told of a change and hasn't looked yet. */
static int cl_disp_state(void) {
    char *t = ((char *(*)(void))0x5e056c0c)();
    return t ? *(volatile int *)(t + 0x1b4) : 0;
}

static pthread_mutex_t cl_note_turn = PTHREAD_MUTEX_INITIALIZER;

static void cl_note_displays(void) {
    int i;
    for (i = 0; i < 2; i++) {
        usleep(20000);
        if (cl_display_proc[i]) cl_display_proc[i](100 + i, 0, 0, cl_display_proc_arg[i]);
    }
}

/* a display was plugged in or out, moved or has another mode: nobody else tells Mac OS 9 here. Called four times a
 * second; told once it has settled */
static void *cl_notify_thread(void *arg);

/* Notices when displays are added, removed or changed from outside, and tells Mac OS 9 once they have been the same
   for two looks. */
static void cl_watch_displays(void) {
    static struct {
        CGDisplayCount n;
        CGDirectDisplayID d[16];
        CGRect b[16];
    } now, was, told;

    static int first = 1, front;
    CGDisplayCount i;
    pthread_t t;
    memset(&now, 0, sizeof now);
    if (CGGetActiveDisplayList(16, now.d, &now.n) || !now.n) return;
    for (i = 0; i < now.n; i++) now.b[i] = CGDisplayBounds(now.d[i]);
    if (first) {
        first = 0;
        was = told = now;
        return;
    }
    /* macOS puts the Finder in front of it then */
    if (memcmp(&now, &was, sizeof now) && front && !cl_tbe_is_front()) {
        ProcessSerialNumber s;
        cl_self_psn();
        s = cl_self;
        SetFrontProcess(&s);
    }
    front = cl_tbe_is_front();
    if (!memcmp(&now, &was, sizeof now) && memcmp(&now, &told, sizeof now) && !cl_disp_state()) {
        /* it knows; told again, it moves full-screen windows by a pixel (Nanosaur's menu stayed black) */
        int own = cl_own_change && now.n == told.n;
        cl_own_change = 0;
        /* (the ones beside it have moved with it) */
        for (i = 0; i < now.n; i++)
            if (now.d[i] != told.d[i]) own = 0;
        told = now;
        if (!own) fprintf(stderr, "[gfx] %d display(s) now: Mac OS 9 is told\n", (int)now.n);
        if (!own && pthread_create(&t, 0, cl_notify_thread, 0) == 0) pthread_detach(t);
    }
    was = now;
}

/* the answer to a change of Mac OS 9's own that needed nothing from the window server */
static void *cl_notify_thread(void *arg) {
    pthread_mutex_lock(&cl_note_turn);
    cl_note_displays();
    pthread_mutex_unlock(&cl_note_turn);
    return 0;
}

static pthread_mutex_t cl_draw_lock = PTHREAD_MUTEX_INITIALIZER;
static void cl_fb_clear(struct cl_disp *D, int depth);

/* Mac OS 9's standard colours, until it or a program sets others */
static void cl_std_colors(struct cl_disp *D, int bits) {
    static const UInt32 c16[16] = {0xffffff, 0xfcf305, 0xff6402, 0xdd0806, 0xf20884, 0x4600a5, 0x0000d4, 0x02abea,
        0x1fb714, 0x006411, 0x562c05, 0x90713a, 0xc0c0c0, 0x808080, 0x404040, 0};
    static const unsigned char ramp[10] = {0xee, 0xdd, 0xbb, 0xaa, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11};
    int i;
    if (bits == 4)
        memcpy(D->lut, c16, sizeof c16);
    else if (bits < 4)
        for (i = 0; i < 1 << bits; i++) D->lut[i] = 0x10101 * (255 - 255 * i / ((1 << bits) - 1));
    else if (bits == 8) {
        for (i = 0; i < 215; i++)
            D->lut[i] =
                (UInt32)(5 - i / 36) * 0x33 << 16 | (UInt32)(5 - i / 6 % 6) * 0x33 << 8 | (UInt32)(5 - i % 6) * 0x33;
        for (i = 0; i < 10; i++) {
            D->lut[215 + i] = (UInt32)ramp[i] << 16;
            D->lut[225 + i] = (UInt32)ramp[i] << 8;
            D->lut[235 + i] = ramp[i];
            D->lut[245 + i] = 0x10101 * ramp[i];
        }
        D->lut[255] = 0;
    }
}

/* Sets the depth Mac OS 9 draws with, to the mode of the same size with that many bits. The display itself stays as
   it is. */
static int cl_set_bits(struct cl_disp *D, int bits) /* seen by Mac OS 9 only. 1: a change */
{
    long cur = 0;
    struct cl_dmode *r, *t = 0;
    int i;
    if (!cl_vd_on() ||
        (D->vbits       ? D->vbits
            : D->vdepth ? D->vdepth * 8
                        : 32) == bits ||
        cl_raw_GetCurrentDisplayMode(D->id, &cur) || !(r = cl_dm_rid(D, cur)) || r->bpp != 32)
        return 0;
    if (bits != 32)
        for (i = 0; i < D->ndm; i++)
            if (D->dm[i].bpp == bits && D->dm[i].w == r->w && D->dm[i].h == r->h && (!t || D->dm[i].hz == r->hz))
                t = &D->dm[i];
    if (bits != 32 && !t) {
        fprintf(stderr, "[gfx] display %lx has no mode with %d bits for %ldx%ld (%d modes)\n", D->id, bits, r->w, r->h,
            D->ndm);
        return 0;
    }
    pthread_mutex_lock(&cl_draw_lock);
    D->vmode = t ? t->id : r->id;
    D->vreal = cur;
    D->vw = r->w;
    D->vdepth = !t ? 0 : bits < 8 ? 1 : bits / 8;
    D->vbits = t && bits < 8 ? bits : 0;
    cl_fb_clear(D, !t ? 4 : bits < 8 ? 1 : bits / 8);
    if (t) cl_std_colors(D, bits);
    pthread_mutex_unlock(&cl_draw_lock);
    fprintf(stderr, "[gfx] display %lx: %d bits for Mac OS 9\n", D->id, bits);
    return 1;
}

/* The user's number of colours for the displays that are marked. In a thread of its own, one at a time, and only while
   TBE has nothing else going on with the displays: a change in the middle of another one made TBE and Mac OS 9 wait for
   each other for ever, or use a list of displays that was gone. */
static struct {
    volatile int run, again;
    volatile char d[CL_NDISP];
} cl_recolor;

static pthread_mutex_t cl_recolor_m = PTHREAD_MUTEX_INITIALIZER;

/* Carries out changes of the number of colors that the user asked for, one at a time and with a pause, once Mac OS
   9 has finished with the displays. Ends when nothing is waiting. */
static void *cl_recolor_thread(void *arg) {
    int i, k, n, changed;
    for (;;) {
        changed = 0;
        for (k = 0; k < 1000 && cl_disp_state(); k++) usleep(10000);
        pthread_mutex_lock(&cl_note_turn);
        if (!cl_disp_state() || k == 1000) {
            pthread_mutex_lock(&cl_recolor_m);
            cl_recolor.again = 0;
            pthread_mutex_unlock(&cl_recolor_m);
            for (n = i = 0; i < CL_NDISP; i++)
                if (cl_recolor.d[i]) {
                    cl_recolor.d[i] = 0;
                    if (cl_disps[i].used && cl_disp_here((CGDirectDisplayID)cl_disps[i].id))
                        n += cl_set_bits(&cl_disps[i], cl_user_bits);
                }
            if (n) cl_note_displays();
            changed = n;
            if (k == 1000) fprintf(stderr, "[gfx] Mac OS 9 hasn't finished with the displays (%d)\n", cl_disp_state());
        }
        pthread_mutex_unlock(&cl_note_turn);
        /* Mac OS 9 then tells its programs, which draw everything again. Several changes a second were too many of
           these messages: the Finder ran out of memory and never came to rest. So the next one waits a little, and only
           the last wish counts. */
        if (changed) {
            for (k = 0; k < 1000 && cl_disp_state(); k++) usleep(10000);
            usleep(800000);
        }
        pthread_mutex_lock(&cl_recolor_m);
        for (k = i = 0; i < CL_NDISP; i++) k |= cl_recolor.d[i];
        if (!cl_recolor.again && !k) {
            cl_recolor.run = 0;
            pthread_mutex_unlock(&cl_recolor_m);
            return 0;
        }
        pthread_mutex_unlock(&cl_recolor_m);
    }
}

static void cl_recolor_go(void) {
    pthread_t t;
    pthread_mutex_lock(&cl_recolor_m);
    cl_recolor.again = 1;
    if (!cl_recolor.run && !pthread_create(&t, 0, cl_recolor_thread, 0)) {
        cl_recolor.run = 1;
        pthread_detach(t);
    }
    pthread_mutex_unlock(&cl_recolor_m);
}

static void cl_colors(int bits) {
    int i;
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16) bits = 32;
    cl_user_bits = bits;
    cl_colors_file(bits);
    cl_mode_time = cl_now();
    for (i = 0; i < CL_NDISP; i++) cl_recolor.d[i] = 1;
    cl_recolor_go();
}

/* a program's number of colours, seen by Mac OS 9 only: back to the user's */
static void cl_follow_outside(long disp) {
    cl_recolor.d[cl_disp_for(disp) - cl_disps] = 1;
    cl_recolor_go();
}

/* Puts the noted modes into effect. If only the number of colors changes, the real configuration is cancelled and
   Mac OS 9 is told by our own thread. If the real change fails, the old values come back. */
static long cl_CGSCompleteDisplayConfiguration(void *cfg) {
    long r;
    int i, vn = 0, noop;

    struct {
        int d, b;
        long m, r, w;
    } o[CL_NDISP];

    for (i = 0; i < CL_NDISP; i++)
        if (cl_disps[i].vnoop) vn = 1;
    noop = vn && !cl_vcfgreal;
    cl_vbusy = 1;
    pthread_mutex_lock(&cl_draw_lock);
    for (i = 0; i < CL_NDISP; i++) {
        struct cl_disp *D = &cl_disps[i];
        o[i].d = D->vdepth;
        o[i].b = D->vbits;
        o[i].m = D->vmode;
        o[i].r = D->vreal;
        o[i].w = D->vw;
        if (!D->vpend) continue;
        D->vmode = D->vnew.id;
        D->vreal = D->vnewreal;
        D->vw = D->vnew.w;
        D->vdepth = D->vnew.bpp == 32 ? 0 : D->vnew.bpp < 8 ? 1 : D->vnew.bpp / 8;
        D->vbits = D->vnew.bpp < 8 ? D->vnew.bpp : 0;
        cl_fb_clear(D, D->vnew.bpp < 8 ? 1 : D->vnew.bpp / 8);
    }
    pthread_mutex_unlock(&cl_draw_lock);
    r = noop ? CGSCancelDisplayConfiguration(cfg) : CGSCompleteDisplayConfiguration(cfg);
    if (!r && !noop) cl_own_change = 1;
    for (i = 0; i < CL_NDISP; i++) {
        struct cl_disp *D = &cl_disps[i];
        if (r && !noop && D->vpend) {
            D->vdepth = o[i].d;
            D->vbits = o[i].b;
            D->vmode = o[i].m;
            D->vreal = o[i].r;
            D->vw = o[i].w;
        }
        D->vpend = D->vnoop = 0;
    }
    if (noop) {
        pthread_t t;
        r = 0;
        if (pthread_create(&t, 0, cl_notify_thread, 0) == 0) pthread_detach(t);
    }
    cl_vcfgreal = cl_vbusy = 0;
    return r;
}
DYLD_INTERPOSE(cl_CGSCompleteDisplayConfiguration, CGSCompleteDisplayConfiguration)

static long cl_CGSCancelDisplayConfiguration(void *cfg) {
    int i;
    for (i = 0; i < CL_NDISP; i++) cl_disps[i].vpend = cl_disps[i].vnoop = 0;
    cl_vcfgreal = 0;
    return CGSCancelDisplayConfiguration(cfg);
}
DYLD_INTERPOSE(cl_CGSCancelDisplayConfiguration, CGSCancelDisplayConfiguration)

static long cl_CGSGetDisplayPixelEncoding(long disp, char *out) {
    long r = CGSGetDisplayPixelEncoding(disp, out);
    int v = cl_disp_for(disp)->vdepth;
    if (r == 0 && out && v) strcpy(out, v == 1 ? "PPPPPPPP" : "-RRRRRGGGGGBBBBB");
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayPixelEncoding, CGSGetDisplayPixelEncoding)

static size_t cl_CGDisplayBitsPerPixel(CGDirectDisplayID d) {
    int v = cl_disp_for((long)d)->vdepth;
    return v ? v * 8 : CGDisplayBitsPerPixel(d);
}
DYLD_INTERPOSE(cl_CGDisplayBitsPerPixel, CGDisplayBitsPerPixel)

static boolean_t cl_CGDisplayCanSetPalette(CGDirectDisplayID d) {
    int v = cl_disp_for((long)d)->vdepth;
    return v ? v == 1 : CGDisplayCanSetPalette(d);
}
DYLD_INTERPOSE(cl_CGDisplayCanSetPalette, CGDisplayCanSetPalette)

static CGDirectPaletteRef cl_CGPaletteCreateWithDisplay(CGDirectDisplayID d) {
    return cl_disp_for((long)d)->vdepth ? CGPaletteCreateDefaultColorPalette() : CGPaletteCreateWithDisplay(d);
}
DYLD_INTERPOSE(cl_CGPaletteCreateWithDisplay, CGPaletteCreateWithDisplay)

static UInt32 cl_byte_of_unit(float f) {
    return f <= 0 ? 0 : f >= 1 ? 255 : (UInt32)(f * 255 + 0.5f);
}

static long cl_CGSSetDisplayPalette(long disp, void *pal) {
    int i, ch = 0;
    struct cl_disp *D = cl_disp_for(disp);
    if (cfg_get("CLASSIC_GFX_LOG")) fprintf(stderr, "[gfx] palette for display %lx\n", disp);
    if (pal)
        for (i = 0; i < 256; i++) {
            CGDeviceColor c = CGSPaletteGetColorAtIndex(pal, i);
            UInt32 v = cl_byte_of_unit(c.red) << 16 | cl_byte_of_unit(c.green) << 8 | cl_byte_of_unit(c.blue);
            if (v != D->lut[i]) {
                D->lut[i] = v;
                ch = 1;
            }
        }
    if (ch && D->vdepth == 1) D->lut_dirty = 1; /* the refresh thread redraws: programs animate palettes */
    return D->vdepth || (cl_vd_on() && CGDisplayBitsPerPixel((CGDirectDisplayID)disp) != 8)
               ? 0
               : CGSSetDisplayPalette(disp, pal);
}
DYLD_INTERPOSE(cl_CGSSetDisplayPalette, CGSSetDisplayPalette)

static void *cl_fb_base_ext(void) {
    return cl_disp_for((long)CGMainDisplayID())->base;
}

static int cl_lut_dirty_ext(void) {
    int i, d = 0;
    for (i = 0; i < CL_NDISP; i++)
        if (cl_disps[i].lut_dirty) {
            d = 1;
            cl_disps[i].lut_dirty = 0;
        }
    return d;
}

/* Mac OS 9 may have drawn its menu bar again after the full-screen program painted its window, and the program doesn't
   know that it should paint there again: if there is one plain colour below, it goes on to the top */
static int cl_cover_clean(CGDirectDisplayID d, int w, int h, long *wids, long n, long cover) {
    struct cl_disp *D = cl_disp_for((long)d);
    int b = D->depth == 4 ? 4 : D->depth == 3 ? 2 : D->depth == 2 || D->depth == 1 ? 1 : 0, y, x, k = 0;
    char *p = D->base, *l;
    CGRect o = CGDisplayBounds(d), r[16];
    long i;
    if (D->vbits || !p || !b || D->rowbytes < w * b || (size_t)(D->rowbytes * (h + 3)) > D->size) return 0;
    /* the windows in front of the program's background (a game's own, smaller than the display) stay as they are */
    for (i = 0; i < n && k < 16; i++)
        if (wids[i] != cl_mbar_wid && wids[i] != cover && !CGSGetWindowBounds(cl_tbe_cid, wids[i], &r[k]) &&
            !CGRectIsEmpty(r[k]) && !CGRectContainsRect(r[k], o)) {
            r[k] = CGRectOffset(r[k], -o.origin.x, -o.origin.y);
            k++;
        }
#define CL_BARE(X, Y)                                                             \
    ({                                                                            \
        int q;                                                                    \
        for (q = 0; q < k && !CGRectContainsPoint(r[q], CGPointMake(X, Y)); q++); \
        q == k;                                                                   \
    })
    p += D->rowbytes * h;
    if (!CL_BARE(0, h)) return 0;
    /* more than one colour */
    for (y = h; y < h + 3; y += 2)
        for (l = (char *)D->base + D->rowbytes * y, x = 0; x < w; x++)
            if (memcmp(l + x * b, p, b) && CL_BARE(x, y)) return 0;
    /* only a menu bar: it has a shadow, a line of one colour, at the bottom */
    {
        char *m = 0;
        for (l = (char *)D->base + D->rowbytes * (h - 2), x = 1; x < w; x++)
            if (CL_BARE(x, h - 2)) {
                if (!m) m = l + x * b;
                if (memcmp(l + x * b, m, b)) return 0;
            }
        if (!m || !memcmp(m, p, b)) return 0;
    }
    for (y = 0; y < h; y++)
        for (l = (char *)D->base + D->rowbytes * y, x = 0; x < w; x++)
            if (CL_BARE(x, y)) memcpy(l + x * b, p, b);
    return 1;
}

/* white */
static void cl_fb_clear(struct cl_disp *D, int depth) {
    D->depth = 0; /* no flush until TBE has asked for the new one */
    if (D->base && D->size) memset(D->base, depth == 1 ? 0 : 0xff, D->size);
}

struct cl_wctx {
    long wid;
    CGContextRef ctx;
};
static struct cl_wctx cl_wctx[CL_NWIN];
static CGColorSpaceRef cl_disp_cs(long id);

/* The drawing context of a window, made the first time and kept in cl_wctx. The caller holds cl_draw_lock. */
static CGContextRef cl_window_ctx(long cid, long wid) {
    int i, fr = -1;
    for (i = 0; i < CL_NWIN; i++) {
        if (cl_wctx[i].wid == wid && cl_wctx[i].ctx) return cl_wctx[i].ctx;
        if (fr < 0 && !cl_wctx[i].ctx) fr = i;
    }
    if (fr < 0) {
        fr = 0;
        CGContextRelease(cl_wctx[0].ctx);
        cl_wctx[0].ctx = 0;
    }
    { /* its colours are the display's: nothing to convert */
        static long (*scs)(long, long, CGColorSpaceRef);
        static int looked;
        if (!looked) {
            looked = 1;
            if (dlsym(RTLD_DEFAULT, "classic_picture_diff"))
                scs = (long (*)(long, long, CGColorSpaceRef))dlsym(RTLD_DEFAULT, "CGSSetWindowColorSpace");
        }
        if (scs) {
            CGColorSpaceRef c = cl_disp_cs((long)CGMainDisplayID());
            long e = scs(cid, wid, c);
            if (cfg_get("CLASSIC_GFX_LOG")) fprintf(stderr, "[gfx] colour space of window %lx: %ld\n", wid, e);
            CGColorSpaceRelease(c);
        }
    }
    cl_wctx[fr].ctx = CGWindowContextCreate(cid, wid, 0);
    cl_wctx[fr].wid = wid;
    return cl_wctx[fr].ctx;
}

static int cl_is_105(void);

/* "Overlay" windows: TBE windows above the Dock's full-screen layer (level >= 20, i.e. the Mac OS 9 menu bar,
   which TBE reshapes to show pull-down menus). On 10.5, shrinking such a window exposes the Dock's retained layer,
   which keeps the stale pixels. So keep overlay windows full-screen and non-opaque, and paint only inside the
   shape TBE asked for (the "logical" shape), transparent elsewhere. */
struct cl_ovl {
    long wid;
    int level, nrects, active;
    CGRect rects[64];
};
static struct cl_ovl cl_ovl[8];
static void cl_menu_drawn(void);
static int cl_menu_logging(void);

static struct cl_ovl *cl_ovl_find(long wid, int create) {
    int i;
    for (i = 0; i < 8; i++)
        if (cl_ovl[i].wid == wid && cl_ovl[i].level) return &cl_ovl[i];
    if (!create) return 0;
    for (i = 0; i < 8; i++)
        if (!cl_ovl[i].level) {
            memset(&cl_ovl[i], 0, sizeof cl_ovl[i]);
            cl_ovl[i].wid = wid;
            return &cl_ovl[i];
        }
    return 0;
}

static int cl_own_flush_locked(long cid, CGRect dirty);

static int cl_disp_dep(struct cl_disp *D, CGRect *b) /* bytes per pixel and place, or 0 */
{
    int dep = D->depth == 4 ? 4 : D->depth == 3 ? 2 : D->depth == 2 || D->depth == 1 ? 1 : 0;
    if (!D->used || !D->base || D->rowbytes <= 0 || !dep || (D->vdepth && dep != D->vdepth) ||
        !cl_disp_here((CGDirectDisplayID)D->id))
        return 0;
    *b = CGDisplayBounds((CGDirectDisplayID)D->id);
    if (D->vbits) {
        if (b->size.width * D->vbits > D->rowbytes * 8) b->size.width = D->rowbytes * 8 / D->vbits;
    } else if (b->size.width * dep > D->rowbytes)
        b->size.width = D->rowbytes / dep;
    if (D->size && b->size.height * D->rowbytes > D->size) b->size.height = D->size / D->rowbytes;
    return CGRectIsEmpty(*b) ? 0 : dep;
}

/* On Intel Macs the engine compares the picture with the one of the last time, much faster than this can draw it.
   The part of r that has changed; 0: nothing. *all: draw everything */
static int (*cl_diff)(void *, UInt32, UInt32, UInt32, UInt32 *);
static volatile int cl_flush_all;

/* Has anything in r changed on display di since it was last looked at? 1 if so, with the changed part in out. */
static int cl_changed(int di, CGRect r, CGRect *out) {
    struct cl_disp *D = &cl_disps[di];
    CGRect b, q;
    int dep;
    UInt32 v[4];
    if (!(dep = cl_disp_dep(D, &b))) return 0;
    q = CGRectIntegral(CGRectIntersection(r, b));
    if (CGRectIsEmpty(q)) return 0;
    v[0] = (UInt32)(q.origin.x - b.origin.x) * dep;
    v[1] = (UInt32)(q.origin.y - b.origin.y);
    v[2] = v[0] + (UInt32)q.size.width * dep;
    v[3] = v[1] + (UInt32)q.size.height;
    if (D->vbits) {
        int pp = 8 / D->vbits;
        v[0] /= pp;
        v[2] = (v[2] + pp - 1) / pp;
        v[0] &= ~3;
        v[2] = (v[2] + 3) & ~3;
        if (cl_diff(D->base, D->rowbytes, ((UInt32)b.size.width + pp - 1) / pp, (UInt32)b.size.height, v) != 1)
            return 0;
        *out = CGRectMake(b.origin.x + v[0] * pp, b.origin.y + v[1], (v[2] - v[0]) * pp, v[3] - v[1]);
        return 1;
    }
    v[0] &= ~3;
    v[2] = (v[2] + 3) & ~3;
    if (cl_diff(D->base, D->rowbytes, (UInt32)b.size.width * dep, (UInt32)b.size.height, v) != 1) return 0;
    *out = CGRectMake(b.origin.x + v[0] / dep, b.origin.y + v[1], (v[2] + dep - 1) / dep - v[0] / dep, v[3] - v[1]);
    return 1;
}

static int cl_refresh(int all) /* now and then, for what was drawn without telling. Was there any? */
{
    static double full;
    int di, k = 0;
    CGRect r, w = CGRectMake(-16384, -16384, 32768, 32768);
    if (!cl_leopard_gfx || !cl_tbe_cid) return 0;
    if (!cl_diff || all || cl_now() - full > 10) {
        full = cl_now();
        cl_own_flush(cl_tbe_cid, w);
        return 0;
    }
    for (di = 0; di < CL_NDISP; di++)
        if (cl_changed(di, w, &r)) {
            k = 1;
            cl_draws++;
            cl_own_flush(cl_tbe_cid, r);
        }
    return k;
}

/* Mac OS 9 says it has drawn in r: copies the part that really changed into the windows. Returns how many pieces
   were drawn. */
static int cl_flush_changed(long cid, CGRect r) /* what Mac OS 9 has drawn */
{
    static int looked;
    int di, k = 0;
    CGRect q;
    if (!looked) {
        looked = 1;
        cl_diff = (int (*)(void *, UInt32, UInt32, UInt32, UInt32 *))dlsym(RTLD_DEFAULT, "classic_picture_diff");
    }
    if (!cl_diff) return cl_own_flush(cid, r);
    /* windows have changed */
    if (cl_flush_all > 0) {
        cl_flush_all--;
        k = cl_own_flush(cid, r);
        if (cl_menu_logging())
            fprintf(stderr, "[menu] %.3f flush %d,%d %dx%d\n", cl_now(), (int)r.origin.x, (int)r.origin.y,
                (int)r.size.width, (int)r.size.height);
        cl_menu_drawn();
        return k;
    }
    for (di = 0; di < CL_NDISP; di++)
        if (cl_changed(di, r, &q)) {
            k += cl_own_flush(cid, q);
            if (cl_menu_logging())
                fprintf(stderr, "[menu] %.3f drawn %d,%d %dx%d\n", cl_now(), (int)q.origin.x, (int)q.origin.y,
                    (int)q.size.width, (int)q.size.height);
        }
    if (k) cl_menu_drawn();
    return k;
}

static int cl_drag_win, cl_drag_holding(void);
static CGRect cl_drag_held;
static long cl_drag_wid, cl_drag_reg;

static int cl_own_flush(long cid, CGRect dirty) {
    int k;
    pthread_mutex_lock(&cl_draw_lock);
    /* an outline, which has a window of its own (cl_drag_shape). A Classic window's: the others stay as they are until
     * it is gone. Otherwise only the outline itself is left out */
    if (cl_drag_win) {
        int on = cl_drag_holding();
        cl_drag_held = CGRectUnion(cl_drag_held, dirty);
        if (on && cl_drag_win == 1) {
            pthread_mutex_unlock(&cl_draw_lock);
            return 0;
        }
        dirty = cl_drag_held;
        if (!on)
            cl_drag_win = 0;
        else if (cl_drag_reg)
            CGSGetRegionBounds(cl_drag_reg, &cl_drag_held);
    }
    k = cl_own_flush_locked(cid, dirty);
    pthread_mutex_unlock(&cl_draw_lock);
    return k;
}

/* the colour space of the display, so that nothing is converted (slow, above all on Intel Macs) */
static CGColorSpaceRef cl_disp_cs(long id) {
    static CGColorSpaceRef (*cp)(CGDirectDisplayID);
    static int looked;
    CGColorSpaceRef c = 0;
    if (!looked) {
        looked = 1;
        cp = (CGColorSpaceRef (*)(CGDirectDisplayID))dlsym(RTLD_DEFAULT, "CGDisplayCopyColorSpace");
    }
    if (cp && dlsym(RTLD_DEFAULT, "classic_picture_diff")) c = cp((CGDirectDisplayID)id);
    return c ? c : CGColorSpaceCreateDeviceRGB();
}

/* What is being dragged. TBE's window for it (level 999) has the shape of the old and the new outline together: on 10.4
   the framebuffer is the screen, and so what was behind the old one shows again. Here it is not, and white and doubled
   lines showed. So only what has been drawn since the button went down (cl_outline, below); the rest is transparent.
   Outlines come from elsewhere: cl_drag_shape. */
static void cl_drag_pixels(int di, long x0, long y0, long w, long h, UInt32 *q);
static void cl_drag_picture(int di, long cid, long wid, CGColorSpaceRef cs);

/* the windows over all displays that got just one, disp (cl_one_display). Mac OS 9 has painted over what is behind them
   on the others, too: those windows keep their picture. ponytail: "behind" is "made before"; the window server's order
   if a program ever puts an old window in front of such a one */
static struct {
    long wid, disp;
} cl_cut[8];

/* (a program that quits leaves it, hidden) */
static int cl_behind_cut(long wid, long disp) {
    int i;
    for (i = 0; i < 8; i++)
        if (cl_cut[i].wid && cl_cut[i].disp != disp && wid < cl_cut[i].wid) {
            unsigned char oi = 0;
            if (!CGSWindowIsOrderedIn(cl_tbe_cid, cl_cut[i].wid, &oi) && oi) return 1;
        }
    return 0;
}

extern long CGSDiffRegion(long a, long b, long *out), CGSIntersectRegion(long a, long b, long *out),
    CGSRegionEnumerator(long region), CGSNewRegionWithRect(const CGRect *r, long *out);
extern CGRect *CGSNextRect(long en);
extern long CGSReleaseRegionEnumerator(long en);
/* outlines, below */
static double cl_outline_kept; /* there is a picture from when the button went down, and when it was let go */

/* in pixels of the display, "to" is behind the end */
struct cl_line {
    short vert, at, from, to;
};

static volatile int cl_outline_down;
static int cl_outline_mode = -1;
static pthread_mutex_t cl_outline_lock = PTHREAD_MUTEX_INITIALIZER;

static struct {
    char *was;
    size_t size;
    long wid, w, h;
    CGContextRef ctx;
    int shown, n, missed;
    struct cl_line l[32];
} cl_outline[CL_NDISP];

/* Mac OS 9 has one picture of the screen, in which the windows of its front program cover the others'. macOS shows them
   apart, on several desktops (Spaces) and in Mission Control, and a piece of the front window showed in the ones
   behind. So those keep what they had there. The part of in that is not under a window of the front program; 0: all of
   it. ponytail: only the front program's; two windows of one program, or two behind it, still show in each other */
static volatile int cl_cover_new; /* the front windows are others, or elsewhere: everything has to be sent again */
/* where they are, and were when the mouse button went down */
static CGRect cl_covers[24], cl_covers_at_down[24];
static int cl_ncovers, cl_ncovers_at_down;
static int cl_healing; /* cl_heal */

static long cl_cut_rects(CGRect in, const CGRect *rs, int n) /* in without them; 0: they don't touch it */
{
    long left = 0, x, d;
    int i;
    for (i = 0; i < n; i++)
        if (CGRectIntersectsRect(rs[i], in)) {
            if (!left && CGSNewRegionWithRect(&in, &left)) return 0;
            x = d = 0;
            if (!CGSNewRegionWithRect(&rs[i], &x) && !CGSDiffRegion(left, x, &d) && d) {
                CGSReleaseRegion(left);
                left = d;
            }
            if (x) CGSReleaseRegion(x);
        }
    return left;
}

/* The part of rectangle "in" of a window that windows of the front Mac OS 9 program don't cover. Mac OS 9's picture
   shows those there, so it mustn't be copied into this window. Returns a region to release, or 0 for no limit. */
static long cl_uncovered(long wid, CGRect in) {
    CGRect rs[24];
    int i, n = 0;
    long left, x, d = 0;
    UInt32 low = cl_front_kid(), own = 0;
    struct cl_ovl *o;
    UInt32 a = 0;
    SInt16 b[4];
    if (!dlsym(RTLD_DEFAULT, "classic_picture_diff")) return 0;
    for (i = 0; i < cl_nwowner; i++)
        if (cl_wowner[i].wid == wid) own = cl_wowner[i].low;
    if (!own || own == low || wid == cl_mbar_wid) return 0;
    for (i = 0; i < cl_nwowner && n < 24; i++)
        if (cl_wowner[i].low == low && cl_wowner[i].wid != cl_mbar_wid &&
            !CGSGetWindowBounds(cl_tbe_cid, cl_wowner[i].wid, &rs[n]) && rs[n].size.width > 1 &&
            cl_win_shown(cl_wowner[i].wid) && !((o = cl_ovl_find(cl_wowner[i].wid, 0)) && o->active))
            n++;
    /* a new window, or one that has moved, is in Mac OS 9's picture before its window here follows */
    if (cl_is_cur(low))
        while (n < 24 && cl_next_window(&a, b, 0)) {
            CGRect q = CGRectMake(b[1], b[0], b[3] - b[1], b[2] - b[0]);
            for (i = 0; i < n && !CGRectEqualToRect(q, rs[i]); i++);
            /* (not the desktop) */
            if (i == n && q.size.width > 1 && q.size.width < 32000 && !(q.origin.x <= 0 && q.origin.y <= 0))
                rs[n++] = q;
        }
    if (n != cl_ncovers || memcmp(rs, cl_covers, n * sizeof *rs)) {
        cl_ncovers = n;
        memcpy(cl_covers, rs, n * sizeof *rs);
        cl_cover_new = 1;
    }
    if (cl_healing) { /* what they cover now and didn't then */
        if (!(left = cl_cut_rects(in, rs, n)) || CGSNewRegionWithRect(&in, &x)) {
            if (left) CGSReleaseRegion(left);
            return 0;
        }
        if (CGSDiffRegion(x, left, &d)) d = 0;
        CGSReleaseRegion(x);
        CGSReleaseRegion(left);
        for (i = 0; d && i < cl_ncovers_at_down; i++) {
            x = left = 0;
            if (!CGSNewRegionWithRect(&cl_covers_at_down[i], &x) && !CGSDiffRegion(d, x, &left) && left) {
                CGSReleaseRegion(d);
                d = left;
            }
            if (x) CGSReleaseRegion(x);
        }
        return d;
    }
    return cl_cut_rects(in, rs, n);
}

/* Copies the changed rectangle from the framebuffers into each window on it, with the colors converted if Mac OS 9
   has fewer. Leaves out what isn't the window's own: the menu bar, other programs' windows in front, a drag
   outline. While cl_healing, it copies the picture kept at the mouse-down instead. The caller holds cl_draw_lock.
   Returns how many windows were drawn. */
static int cl_own_flush_locked(long cid, CGRect dirty) {
    long wids[CL_NWIN], n = 0, i;
    CGColorSpaceRef cs;
    int drew = 0, di;
    static UInt32 *conv;
    static size_t convn;
    CGRect db[CL_NDISP];
    int ddep[CL_NDISP], any = 0;
    CGRect mb = CGRectZero;
    long wl = 0, ml = 0;
    for (di = 0; di < CL_NDISP; di++) { /* the displays Mac OS 9 has a framebuffer for, and where they are */
        struct cl_disp *D = &cl_disps[di];
        int dep = D->depth == 4 ? 4 : D->depth == 3 ? 2 : D->depth == 2 || D->depth == 1 ? 1 : 0;
        ddep[di] = 0;
        if (!D->used || !D->base || D->rowbytes <= 0 || !dep || (D->vdepth && dep != D->vdepth) ||
            !cl_disp_here((CGDirectDisplayID)D->id))
            continue;
        db[di] = CGDisplayBounds((CGDirectDisplayID)D->id);
        if (D->vbits) {
            if (db[di].size.width * D->vbits > D->rowbytes * 8) db[di].size.width = D->rowbytes * 8 / D->vbits;
        } else if (db[di].size.width * dep > D->rowbytes)
            db[di].size.width = D->rowbytes / dep;
        if (D->size && db[di].size.height * D->rowbytes > D->size) db[di].size.height = D->size / D->rowbytes;
        if (!CGRectIsEmpty(db[di])) {
            ddep[di] = dep;
            any = 1;
        }
    }
    if (!any) return 0;
    {
        long e = CGSGetWindowList(cid, cid, CL_NWIN, wids, &n);
        static int dn;
        static long lastn = -1;
        if (cfg_get("CLASSIC_GFX_LOG") && n != lastn && dn++ < 40) {
            int q;
            lastn = n;
            fprintf(stderr, "[gfx] onscreen list(%lx) = %ld n=%ld:", cid, e, n);
            for (q = 0; q < n && q < 10; q++) fprintf(stderr, " %lx", wids[q]);
            fprintf(stderr, "\n");
        }
        if (e != 0) return 0;
    }
    /* the menu bar is in front of a program's window that covers the display, and in the framebuffer too: left out of
       that window. Behind today's transparent menu bar of macOS it showed as soon as another application was in front
     */
    {
        static CGRect last;
        unsigned char oi = 0;
        if (cl_mbar_wid && !CGSWindowIsOrderedIn(cid, cl_mbar_wid, &oi) && oi &&
            !CGSGetWindowBounds(cid, cl_mbar_wid, &mb) && !CGRectIsEmpty(mb)) {
            mb.size.height = 21;
            last = mb;
        }
        /* TBE has just taken it away, its picture is still there */
        else
            mb = cl_front_on_tbe != 1 || !cl_tbe_is_front() ? last : CGRectZero;
        CGSGetWindowLevel(cid, cl_mbar_wid, &ml);
    }
    cs = cl_disp_cs((long)CGMainDisplayID());
    /* a window can lie across two displays */
    for (i = 0; i < n; i++)
        for (di = 0; di < CL_NDISP; di++)
            if (ddep[di]) {
                struct cl_disp *D = &cl_disps[di];
                int dep = ddep[di];
                const char *base = cl_healing ? cl_outline[di].was : (const char *)D->base;
                CGRect wr, in;
                CGContextRef ctx;
                CGDataProviderRef dp;
                CGImageRef im;
                size_t x0, y0, w, h;
                if (CGSGetWindowBounds(cid, wids[i], &wr) != 0 || cl_behind_cut(wids[i], D->id)) continue;
                /* never draw into windows that are not on screen: on 10.5 their flushed bits reach the screen anyway
                   and stay behind in retained layers (the Dock's full-screen window); they are repainted when ordered
                   in */
                {
                    unsigned char oi = 0;
                    if (CGSWindowIsOrderedIn(cid, wids[i], &oi) == 0 && !oi) continue;
                }
                in = CGRectIntegral(CGRectIntersection(wr, dirty));
                /* stay inside the framebuffer: windows parked off screen (e.g. at 16384,16384) must not read past it */
                if (!CGRectIsEmpty(in)) in = CGRectIntersection(in, db[di]);
                if (wids[i] != cl_mbar_wid && in.origin.y < mb.origin.y + mb.size.height &&
                    CGRectIntersectsRect(in, mb) && !CGSGetWindowLevel(cid, wids[i], &wl) && wl < ml) {
                    float cut = mb.origin.y + mb.size.height - in.origin.y;
                    if (cut >= in.size.height) continue;
                    in.origin.y += cut;
                    in.size.height -= cut;
                }
                if (CGRectIsEmpty(in)) continue;
                x0 = (size_t)(in.origin.x - db[di].origin.x);
                y0 = (size_t)(in.origin.y - db[di].origin.y);
                w = (size_t)in.size.width;
                h = (size_t)in.size.height;
                if (!w || !h || (cl_healing && (!base || !cl_outline[di].w || y0 + h > cl_outline[di].h))) continue;
                if (!(ctx = cl_window_ctx(cid, wids[i]))) continue;
                if (wids[i] == cl_drag_wid && cl_drag_win) {
                    if (cl_drag_win == 3) cl_drag_picture(di, cid, wids[i], cs);
                    continue;
                }
                if (wids[i] == cl_drag_wid) {
                    if (convn < w * h) {
                        free(conv);
                        convn = w * h;
                        conv = malloc(convn * 4);
                        if (!conv) {
                            convn = 0;
                            continue;
                        }
                    }
                    cl_drag_pixels(di, x0, y0, w, h, conv);
                    dp = CGDataProviderCreateWithData(0, conv, w * h * 4, 0);
                    im = CGImageCreate(w, h, 8, 32, w * 4, cs, kCGImageAlphaPremultipliedFirst, dp, 0, false,
                        kCGRenderingIntentDefault);
                } else if (dep == 4) {
                    dp = CGDataProviderCreateWithData(
                        0, (char *)base + y0 * D->rowbytes + x0 * 4, (h - 1) * D->rowbytes + w * 4, 0);
                    im = CGImageCreate(w, h, 8, 32, D->rowbytes, cs, kCGImageAlphaNoneSkipFirst, dp, 0, false,
                        kCGRenderingIntentDefault);
                } else { /* 256 or thousands of colours: convert */
                    size_t y, x;
                    if (convn < w * h) {
                        free(conv);
                        convn = w * h;
                        conv = malloc(convn * 4);
                        if (!conv) {
                            convn = 0;
                            continue;
                        }
                    }
                    for (y = 0; y < h; y++) {
                        const unsigned char *src =
                            (const unsigned char *)base + (y0 + y) * D->rowbytes + (D->vbits ? 0 : x0 * dep);
                        UInt32 *q = conv + y * w;
                        if (D->vbits) {
                            int bi = D->vbits, m = (1 << bi) - 1, pp = 8 / bi;
                            for (x = 0; x < w; x++) {
                                size_t X = x0 + x;
                                q[x] = D->lut[src[X / pp] >> (8 - bi - X % pp * bi) & m];
                            }
                        } else if (dep == 1)
                            for (x = 0; x < w; x++) q[x] = D->lut[src[x]];
                        else {
                            const UInt16 *s2 = (const UInt16 *)src;
                            for (x = 0; x < w; x++) {
                                UInt32 v = s2[x], R = v >> 10 & 31, G = v >> 5 & 31, B = v & 31;
                                q[x] = (R << 3 | R >> 2) << 16 | (G << 3 | G >> 2) << 8 | (B << 3 | B >> 2);
                            }
                        }
                    }
                    dp = CGDataProviderCreateWithData(0, conv, w * h * 4, 0);
                    im = CGImageCreate(
                        w, h, 8, 32, w * 4, cs, kCGImageAlphaNoneSkipFirst, dp, 0, false, kCGRenderingIntentDefault);
                }
                CGContextSaveGState(ctx);
                if (!cl_host_104() && !cl_tiger())
                    CGContextSetBlendMode(ctx, (CGBlendMode)17 /* kCGBlendModeCopy, 10.5 */);
                CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
                {
                    struct cl_ovl *o = cl_ovl_find(wids[i], 0);
                    long away;
                    CGRect dst =
                        CGRectMake(in.origin.x - wr.origin.x, wr.size.height - (in.origin.y - wr.origin.y) - h, w, h);
                    if (cl_healing && ((o && o->active) || !(away = cl_uncovered(wids[i], in))))
                        ;
                    else if (o && o->active) {
                        int k;
                        CGRect cr[64];
                        int nc = 0;
                        CGContextClearRect(ctx, dst);
                        for (k = 0; k < o->nrects && nc < 64; k++) {
                            CGRect g = CGRectIntersection(o->rects[k], in);
                            if (CGRectIsEmpty(g)) continue;
                            cr[nc++] = CGRectMake(g.origin.x - wr.origin.x,
                                wr.size.height - (g.origin.y - wr.origin.y) - g.size.height, g.size.width,
                                g.size.height);
                        }
                        if (nc) {
                            CGContextClipToRects(ctx, cr, nc);
                            CGContextDrawImage(ctx, dst, im);
                        }
                    } else if (cl_healing || (away = cl_uncovered(wids[i], in)) || (cl_drag_win >= 2 && cl_drag_reg)) {
                        long all = away, rest = 0, en;
                        CGRect *z, cr[256];
                        int nc = 0;
                        if (away && !(cl_drag_win >= 2 && cl_drag_reg)) {
                            rest = away;
                            all = 0;
                        }
                        if ((rest || ((all || !CGSNewRegionWithRect(&in, &all)) && all &&
                                         !CGSDiffRegion(all, cl_drag_reg, &rest))) &&
                            rest && (en = CGSRegionEnumerator(rest))) {
                            while ((z = CGSNextRect(en)) && nc < 256)
                                cr[nc++] = CGRectMake(z->origin.x - wr.origin.x,
                                    wr.size.height - (z->origin.y - wr.origin.y) - z->size.height, z->size.width,
                                    z->size.height);
                            CGSReleaseRegionEnumerator(en);
                        }
                        if (all) CGSReleaseRegion(all);
                        if (rest) CGSReleaseRegion(rest);
                        if (nc) {
                            CGContextClipToRects(ctx, cr, nc);
                            CGContextDrawImage(ctx, dst, im);
                        }
                    } else
                        CGContextDrawImage(ctx, dst, im);
                }
                CGContextRestoreGState(ctx);
                CGContextFlush(ctx);
                CGImageRelease(im);
                CGDataProviderRelease(dp);
                drew++;
            }
    CGColorSpaceRelease(cs);
    return drew;
}

/* A dragged window's outline is in Mac OS 9's picture, and so in the windows behind. The last one is wiped out together
   with the window's arrival there, and stayed in them under it. So they get back what was there when the button went
   down */
static void cl_heal(void) {
    if (!cl_outline_kept || (cl_outline_kept > 1 && cl_now() - cl_outline_kept > 1.5)) return;
    pthread_mutex_lock(&cl_outline_lock);
    pthread_mutex_lock(&cl_draw_lock);
    cl_healing = 1;
    cl_own_flush_locked(cl_tbe_cid, CGRectMake(-16384, -16384, 32768, 32768));
    cl_healing = 0;
    pthread_mutex_unlock(&cl_draw_lock);
    pthread_mutex_unlock(&cl_outline_lock);
}

extern long CGSSetWindowOpacity(long cid, long wid, long opaque);
extern long CGSSetWindowTags(long, long, long, long, long, long, long, long);
/* Outlines. While a window is dragged or resized, Mac OS 9 draws its outline over everything, straight into the
   framebuffer. On 10.4 that is the screen. Here only Classic's windows are shown, and the outline ends at their edges.
   So: keep the picture of the moment the button went down, look for thin lines that have been drawn since, and show the
   parts outside Classic's windows in a transparent window over everything, for as long as the button is down.
   CLASSIC_OUTLINE=0: off, 2: log. */
static void *cl_outline_thread(void *a);

/* At a mouse-down, keeps a copy of the framebuffer: Mac OS 9 draws the outline of a dragged window by inverting
   pixels, and cl_outline_thread finds it by comparing. At mouse-up it ends. */
static void cl_outline_event(const unsigned char *rec) /* before Mac OS 9 gets it */
{
    UInt32 t = *(const UInt32 *)(rec + 8);
    int di;
    static int started;
    if (t == 2) {
        cl_outline_down = 0;
        if (cl_outline_kept) cl_outline_kept = cl_now();
        return;
    }
    if (t != 1 || !cl_leopard_gfx) return;
    cl_outline_kept = 0;
    if (cl_outline_mode < 0) {
        const char *v = cfg_get("CLASSIC_OUTLINE");
        cl_outline_mode = v ? atoi(v) : 1;
    }
    if (!cl_outline_mode) return;
    /* a menu */
    {
        CGEventRef e = CGEventCreate(0);
        CGPoint p = CGPointMake(0, 100);
        if (e) {
            p = CGEventGetLocation(e);
            CFRelease(e);
        }
        if (p.y >= 0 && p.y < 22 && CGRectContainsPoint(CGDisplayBounds(CGMainDisplayID()), p)) return;
    }
    pthread_mutex_lock(&cl_outline_lock);
    for (di = 0; di < CL_NDISP; di++) {
        struct cl_disp *D = &cl_disps[di];
        CGRect b;
        size_t n;
        if (D->vbits || !cl_disp_dep(D, &b)) {
            cl_outline[di].w = 0;
            continue;
        }
        n = D->rowbytes * (size_t)b.size.height;
        if (cl_outline[di].size < n) {
            free(cl_outline[di].was);
            cl_outline[di].was = malloc(n);
            cl_outline[di].size = cl_outline[di].was ? n : 0;
        }
        cl_outline[di].w = cl_outline[di].was ? (long)b.size.width : 0;
        cl_outline[di].h = (long)b.size.height;
        if (cl_outline[di].was) {
            memcpy(cl_outline[di].was, D->base, n);
            memcpy(cl_covers_at_down, cl_covers, sizeof cl_covers);
            cl_ncovers_at_down = cl_ncovers;
            cl_outline_kept = 1;
        }
    }
    pthread_mutex_unlock(&cl_outline_lock);
    cl_outline_down = 1;
    if (!started) {
        pthread_t th;
        started = 1;
        pthread_create(&th, 0, cl_outline_thread, 0);
        pthread_detach(th);
    }
}

/* has this pixel been drawn since? */
#define OLD(x, y)                                                                                \
    (dep == 4      ? ((volatile UInt32 *)(now + (y) * rb))[x] != ((UInt32 *)(was + (y) * rb))[x] \
        : dep == 2 ? ((volatile UInt16 *)(now + (y) * rb))[x] != ((UInt16 *)(was + (y) * rb))[x] \
                   : now[(y) * rb + (x)] != was[(y) * rb + (x)])

static void cl_drag_pixels(int di, long x0, long y0, long w, long h, UInt32 *q) {
    struct cl_disp *D = &cl_disps[di];
    CGRect b;
    int dep = cl_disp_dep(D, &b);
    long x, y, rb = D->rowbytes;
    const char *now = D->base, *was = cl_outline[di].was;
    if (!dep || !was || D->vbits || x0 + w > cl_outline[di].w || y0 + h > cl_outline[di].h ||
        rb * cl_outline[di].h > (long)cl_outline[di].size) {
        memset(q, 0, w * h * 4);
        return;
    }
    for (y = y0; y < y0 + h; y++)
        for (x = x0; x < x0 + w; x++, q++) {
            UInt32 v;
            if (!OLD(x, y)) {
                *q = 0;
                continue;
            }
            v = dep == 4   ? ((UInt32 *)(now + y * rb))[x]
                : dep == 2 ? ((UInt16 *)(now + y * rb))[x]
                           : D->lut[(unsigned char)now[y * rb + x]];
            if (dep == 2) v = (v >> 10 & 31) * 255 / 31 << 16 | (v >> 5 & 31) * 255 / 31 << 8 | (v & 31) * 255 / 31;
            *q = 0xff000000 | v;
        }
}

#define OLP(v, at, i) ((v) ? OLD(at, i) : OLD(i, at))

static int cl_outline_runs(int v, long at, long len, long lim, const char *now, const char *was, long rb, int dep,
    const CGRect *ex, int nex, CGPoint o, struct cl_line *out, int max, long *ends,
    int *nends) { /* the lines along a column (v) or a row; dotted ones too */
    long i, a = -1, last = -9, thin = 0, n = 0, k;
    int c = 0;
    if (at < 0 || at >= lim) return 0;
    for (i = 0; i <= len; i++) {
        int hit = i < len && OLP(v, at, i);
        if (hit) {
            if (a < 0) {
                a = i;
                thin = n = 0;
            }
            last = i;
            n++;
            if ((at < 2 || !OLP(v, at - 2, i)) && (at + 2 >= lim || !OLP(v, at + 2, i))) thin++;
        } else if (a >= 0 && (i - last > 3 || i == len)) {
            if (last - a >= 23 && n * 3 >= last - a && thin * 4 >= n * 3) {
                long p = a, e = last + 1;
                if (ends && *nends + 2 <= 64) {
                    ends[(*nends)++] = a;
                    ends[(*nends)++] = last;
                }
                while (p < e && c < max) { /* without what Classic's windows show themselves */
                    long to = e;
                    int in = 0;
                    for (k = 0; k < nex; k++) {
                        long x0 = (long)(ex[k].origin.x - o.x), y0 = (long)(ex[k].origin.y - o.y),
                             x1 = x0 + (long)ex[k].size.width, y1 = y0 + (long)ex[k].size.height, c0 = v ? x0 : y0,
                             c1 = v ? x1 : y1, s0 = v ? y0 : x0, s1 = v ? y1 : x1;
                        if (at < c0 || at >= c1) continue;
                        if (p >= s0 && p < s1) {
                            p = s1;
                            in = 1;
                            break;
                        }
                        if (s0 > p && s0 < to) to = s0;
                    }
                    if (in) continue;
                    out[c].vert = v;
                    out[c].at = at;
                    out[c].from = p;
                    out[c].to = to;
                    c++;
                    p = to;
                }
            }
            a = -1;
        }
    }
    return c;
}

/* Finds the lines of a drag outline on display di: long straight runs of pixels that are inverted compared with the
   copy. ex: rectangles to leave out. Fills out (32 at most) and returns their number. */
static int cl_outline_find(int di, const CGRect *ex, int nex, struct cl_line *out) {
    struct cl_disp *D = &cl_disps[di];
    CGRect b;
    int dep = cl_disp_dep(D, &b), n = 0, nc = 0, nr = 0, ne = 0, i, k;
    long w = cl_outline[di].w, h = cl_outline[di].h, x, y, rb = D->rowbytes, col[16], row[24], ends[64];
    static unsigned char cnt[8192];
    static short hx[64];
    const char *now, *was = cl_outline[di].was;
    if (!dep || !w || (long)b.size.width != w || (long)b.size.height != h || w > 8192 || h > 8192 ||
        rb * h > (long)cl_outline[di].size)
        return 0;
    now = D->base;
    memset(cnt, 0, w);
    for (y = 8; y + 1 < h; y += 16) { /* columns: two rows in sixteen */
        long q;
        for (q = y; q < y + 2; q++) {
            int m = 0;
            if (memcmp(now + q * rb, was + q * rb, w * dep) == 0) continue;
            for (x = 0; x < w && m < 64; x++)
                if (OLD(x, q)) hx[m++] = x;
            if (m < 64)
                while (m) {
                    m--;
                    if (cnt[hx[m]] < 255) cnt[hx[m]]++;
                }
        }
    }
    for (x = 0; x < w && nc < 16; x++)
        if (cnt[x] >= 2) col[nc++] = x;
    for (i = 0; i < nc; i++)
        n += cl_outline_runs(1, col[i], h, w, now, was, rb, dep, ex, nex, b.origin, out + n, 32 - n, ends, &ne);
    memset(cnt, 0, h);
    for (x = 40; x + 1 < w; x += 128) {
        long q;
        for (q = x; q < x + 2; q++) {
            int m = 0;
            for (y = 0; y < h && m < 32; y++)
                if (OLD(q, y)) hx[m++] = y;
            if (m < 32)
                while (m) {
                    m--;
                    if (cnt[hx[m]] < 255) cnt[hx[m]]++;
                }
        }
    }
    for (i = 0; i < ne; i++)
        for (k = -1; k <= 1; k++)
            if (ends[i] + k >= 0 && ends[i] + k < h) cnt[ends[i] + k] = 2;
    for (y = 0; y < h && nr < 24; y++)
        if (cnt[y] >= 2) row[nr++] = y;
    for (i = 0; i < nr; i++)
        n += cl_outline_runs(0, row[i], w, h, now, was, rb, dep, ex, nex, b.origin, out + n, 32 - n, 0, 0);
    return n;
}

/* Shows n outline lines in a transparent window over display di, or takes the window away if n is 0. */
static void cl_outline_show(int di, const struct cl_line *l, int n) {
    static OSStatus (*neww)(long, int, float, float, long, int *);
    static int (*mask)(long, long, int);
    static long own[CL_NDISP][2];
    long cid = _CGSDefaultConnection();
    int i;
    CGRect b = CGDisplayBounds((CGDirectDisplayID)cl_disps[di].id);
    long w = (long)b.size.width, h = (long)b.size.height;
    /* only draw while it is on screen: otherwise it stays behind there (see cl_own_flush_locked) */
    if (!n && !cl_outline[di].shown) return;
    if (n && cl_outline[di].wid && (own[di][0] != w || own[di][1] != h)) {
        extern long CGSReleaseWindow(long, long);
        CGContextRelease(cl_outline[di].ctx);
        CGSReleaseWindow(cid, cl_outline[di].wid);
        cl_outline[di].wid = 0;
        cl_outline[di].ctx = 0;
        cl_outline[di].n = cl_outline[di].shown = 0;
    }
    if (n && !cl_outline[di].wid) {
        /* clicks go through it; no shadow */
        CGRect r = CGRectMake(0, 0, w, h);
        long reg = 0;
        int nw = 0;
        UInt32 tags[2] = {0x208, 0};
        if (!neww) {
            neww = dlsym(RTLD_DEFAULT, "CGSNewWindow");
            mask = dlsym(RTLD_DEFAULT, "CGSSetWindowEventMask");
        }
        if (!neww || CGSNewRegionWithRect(&r, &reg) || !reg) return;
        i = neww(cid, 2, b.origin.x, b.origin.y, reg, &nw);
        CGSReleaseRegion(reg);
        if (i || !nw) return;
        cl_outline[di].wid = nw;
        own[di][0] = w;
        own[di][1] = h;
        CGSSetWindowOpacity(cid, nw, 0);
        CGSSetWindowTags(cid, nw, (long)tags, 32, 0, 0, 0, 0);
        CGSSetWindowLevel(cid, nw, 500, 0, 0, 0, 0, 0);
        if (mask) mask(cid, nw, 0);
        cl_outline[di].ctx = CGWindowContextCreate(cid, nw, 0);
        if (!cl_outline[di].ctx) return;
        CGContextClearRect(cl_outline[di].ctx, r);
        if (cl_outline_mode > 1) fprintf(stderr, "[outline] window %x for display %d\n", nw, di);
    }
    if (n && !cl_outline[di].shown && cl_outline[di].ctx) {
        CGSOrderWindow(cid, cl_outline[di].wid, 1, 0, 0, 0, 0, 0);
        cl_outline[di].shown = 1;
    }
    if (cl_outline[di].ctx && (n != cl_outline[di].n || (n && memcmp(l, cl_outline[di].l, n * sizeof *l)))) {
        CGContextRef c = cl_outline[di].ctx;
        CGRect r;
        int k;
        for (i = 0; i < cl_outline[di].n; i++) {
            struct cl_line *q = &cl_outline[di].l[i];
            r = q->vert ? CGRectMake(q->at, h - q->to, 1, q->to - q->from)
                        : CGRectMake(q->from, h - q->at - 1, q->to - q->from, 1);
            CGContextClearRect(c, r);
        }
        CGContextSetShouldAntialias(c, 0);
        CGContextSetLineWidth(c, 1);
        for (k = 0; k < 2; k++) { /* dark and light dots, to be seen on anything */
            float dash[2] = {1, 1};
            if (k)
                CGContextSetRGBStrokeColor(c, 1, 1, 1, 0.55);
            else
                CGContextSetRGBStrokeColor(c, 0, 0, 0, 0.9);
            CGContextSetLineDash(c, k, dash, 2);
            for (i = 0; i < n; i++) {
                const struct cl_line *q = &l[i];
                CGContextBeginPath(c);
                if (q->vert) {
                    CGContextMoveToPoint(c, q->at + 0.5, h - q->to);
                    CGContextAddLineToPoint(c, q->at + 0.5, h - q->from);
                } else {
                    CGContextMoveToPoint(c, q->from, h - q->at - 0.5);
                    CGContextAddLineToPoint(c, q->to, h - q->at - 0.5);
                }
                CGContextStrokePath(c);
            }
        }
        CGContextFlush(c);
        if (n) memcpy(cl_outline[di].l, l, n * sizeof *l);
        cl_outline[di].n = n;
    }
    if (!n) {
        CGSOrderWindow(cid, cl_outline[di].wid, 0, 0, 0, 0, 0, 0);
        cl_outline[di].shown = 0;
    }
}

/* While the mouse button is down, looks for a drag outline every 20 ms outside the windows that show it themselves,
   and has it drawn. */
static void *cl_outline_thread(void *a) {
    for (;;) {
        int di, nex = 0, i, looks = 0, dragging;
        CGRect ex[80];
        long wids[CL_NWIN], n = 0;
        uint64_t t0;
        while (!cl_outline_down) usleep(15000);
        t0 = mach_absolute_time();
        while (cl_outline_down) {
            usleep(20000);
            if (!CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft)) {
                cl_outline_down = 0;
                break;
            }
            nex = dragging = 0;
            if (CGSGetWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &n) == 0)
                for (i = 0; i < n && nex < 64; i++) {
                    CGRect r;
                    unsigned char oi = 0;
                    struct cl_ovl *o;
                    int k;
                    if (CGSWindowIsOrderedIn(cl_tbe_cid, wids[i], &oi) || !oi ||
                        CGSGetWindowBounds(cl_tbe_cid, wids[i], &r))
                        continue;
                    /* that one shows the outline itself */
                    if (wids[i] == cl_drag_wid) {
                        dragging = 1;
                        continue;
                    }
                    if ((o = cl_ovl_find(wids[i], 0)) && o->active) {
                        for (k = 0; k < o->nrects && nex < 80; k++) ex[nex++] = o->rects[k];
                        continue;
                    }
                    for (k = 0; k < CL_NDISP; k++)
                        if (cl_disps[k].used &&
                            r.size.width >= CGDisplayBounds((CGDirectDisplayID)cl_disps[k].id).size.width &&
                            r.size.height >= CGDisplayBounds((CGDirectDisplayID)cl_disps[k].id).size.height - 40)
                            break;
                    if (k < CL_NDISP) { /* the desktop of the Mac OS 9 Finder doesn't count, a full-screen game does */
                        int q;
                        struct cl_child *c = 0;
                        for (q = 0; q < cl_nwowner; q++)
                            if (cl_wowner[q].wid == wids[i]) c = cl_kid(cl_wowner[q].low);
                        if (!c || c->type == 'FNDR') continue;
                    }
                    ex[nex++] = r;
                }
            pthread_mutex_lock(&cl_outline_lock);
            looks++;
            for (di = 0; di < CL_NDISP; di++)
                if (cl_outline[di].w) {
                    struct cl_line l[32];
                    int m;
                    memset(l, 0, sizeof l);
                    m = dragging ? 0 : cl_outline_find(di, ex, nex, l);
                    /* between taking it away and drawing it at the next place */
                    if (!m && cl_outline[di].shown && ++cl_outline[di].missed < 3) continue;
                    if (m) cl_outline[di].missed = 0;
                    cl_outline_show(di, l, m);
                }
            pthread_mutex_unlock(&cl_outline_lock);
        }
        for (di = 0; di < CL_NDISP; di++) cl_outline_show(di, 0, 0);
        if (cl_outline_mode > 1) {
            mach_timebase_info_data_t tb;
            mach_timebase_info(&tb);
            fprintf(stderr, "[outline] looked %d times in %.0f ms, %d windows\n", looks,
                (mach_absolute_time() - t0) * (double)tb.numer / tb.denom / 1e6, nex);
        }
    }
    return 0;
}

static long cl_CGSFlushClassicShape(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int own = -1;
    long reg = 0;
    CGRect r;
    if (own < 0) {
        const char *v = cfg_get("CLASSIC_OWN_FLUSH");
        own = v ? atoi(v) : cl_leopard_gfx;
    }
    if (!own) return CGSFlushClassicShape(a, b, c, d, e, f, g, h);
    if (b && CGSBoundingShapeGetRegion(b, &reg) == 0 && reg) {
        if (CGSGetRegionBounds(reg, &r) == 0) {
            int k = cl_flush_changed(a, r);
            if (k > 0) cl_draws++;
            static int n;
            if (cfg_get("CLASSIC_GFX_LOG") && n++ < 30)
                fprintf(stderr, "[gfx] own flush %d,%d %dx%d -> %d window(s)\n", (int)r.origin.x, (int)r.origin.y,
                    (int)r.size.width, (int)r.size.height, k);
        }
        CGSReleaseRegion(reg);
    }
    return 0;
}
DYLD_INTERPOSE(cl_CGSFlushClassicShape, CGSFlushClassicShape)
CL_LOGWRAP(CGSFillClassicBuffer, 20)
/* 10.5: hardware fills/copies go straight to the screen (into the topmost retained window, e.g. the Dock's
   full-screen layer), not into Classic's buffer. Report no acceleration so Mac OS 9 draws in software. */
extern long CGSDisplayCanHWFill(long, long, long, long, long, long, long, long);

static long cl_CGSDisplayCanHWFill(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSDisplayCanHWFill(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSDisplayCanHWFill = %ld%s\n", r, cl_leopard_gfx ? " (refused)" : "");
    return cl_leopard_gfx ? 0 : r;
}
DYLD_INTERPOSE(cl_CGSDisplayCanHWFill, CGSDisplayCanHWFill)
extern long CGSDisplayCanHWCopy(long, long, long, long, long, long, long, long);

static long cl_CGSDisplayCanHWCopy(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSDisplayCanHWCopy(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSDisplayCanHWCopy = %ld%s\n", r, cl_leopard_gfx ? " (refused)" : "");
    return cl_leopard_gfx ? 0 : r;
}
DYLD_INTERPOSE(cl_CGSDisplayCanHWCopy, CGSDisplayCanHWCopy)
/* TBE tags every window with bits 0x2 and 0x40000 (tag words at *c, c[1]; count d). */
extern long CGSSetWindowTags(long, long, long, long, long, long, long, long);

static long cl_CGSSetWindowTags(long a, long b, long c, long d, long e, long f, long g, long h) {
    /* 10.5: this tag makes window changes leave stale pixels in the Dock layer. 0x2 = fade out during Expose */
    long r;
    UInt32 save[2] = {0, 0};
    const char *v = cfg_get("CLASSIC_TAG_DROP");
    UInt32 drop = v ? strtoul(v, 0, 16) : (cl_own_gfx() ? 0x40000 : 0);
    if (c) {
        save[0] = ((UInt32 *)c)[0];
        save[1] = ((UInt32 *)c)[1];
        ((UInt32 *)c)[0] &= ~drop;
        /* 10.5 draws a drop shadow around every window; 10.4 draws none around Classic's windows.
           Add the no-shadow tag (0x8) to each Classic window (CLASSIC_WINDOW_SHADOWS=1 keeps the shadows). */
        {
            const char *ws = cfg_get("CLASSIC_WINDOW_SHADOWS");
            if (cl_own_gfx() && !(ws && atoi(ws))) ((UInt32 *)c)[0] |= 0x8;
        }
    }
    r = (c && !((UInt32 *)c)[0] && !((UInt32 *)c)[1]) ? 0 : CGSSetWindowTags(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSSetWindowTags(%lx, %lx, %08lx %08lx, %ld) drop %lx = %ld\n", a, b,
            (unsigned long)save[0], (unsigned long)save[1], d, (unsigned long)drop, r);
    if (c) { ((UInt32 *)c)[0] = save[0]; }
    return r;
}
DYLD_INTERPOSE(cl_CGSSetWindowTags, CGSSetWindowTags)
/* CGBlt_copyBytes(widthBytes, height, src, dst, srcRowBytes, dstRowBytes): QuickDraw's blits into the screen go
   through here. Log its result on 10.5 and do the copy ourselves (CLASSIC_OWN_BLT=1, default on 10.5). */
extern long CGBlt_copyBytes(long, long, long, long, long, long, long, long);

static long cl_CGBlt_copyBytes(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int own = -1;
    static int n;
    if (own < 0) {
        const char *v = cfg_get("CLASSIC_OWN_BLT");
        own = v ? atoi(v) : cl_own_gfx();
    }
    if (cfg_get("CLASSIC_GFX_LOG") && n++ < 20)
        fprintf(stderr, "[gfx] CGBlt_copyBytes(w %ld, h %ld, src %lx, dst %lx, srb %ld, drb %ld)\n", a, b, c, d, e, f);
    if (own && a > 0 && b > 0 && c && d && e >= a && f >= a && a <= 65536 && b <= 8192) {
        long y;
        if ((unsigned long)d > (unsigned long)c) {
            for (y = b - 1; y >= 0; y--) memmove((char *)d + y * f, (const char *)c + y * e, (size_t)a);
        } else
            for (y = 0; y < b; y++) memmove((char *)d + y * f, (const char *)c + y * e, (size_t)a);
        return 0;
    }
    {
        static int rn;
        if (rn++ < 40)
            fprintf(stderr,
                "[gfx] CGBlt_copyBytes not handled: (w %ld, h %ld, src %lx, dst %lx, srb %ld, drb %ld, %lx, %lx)\n", a,
                b, c, d, e, f, g, h);
    }
    return CGBlt_copyBytes(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGBlt_copyBytes, CGBlt_copyBytes)
CL_LOGWRAP(CGSDisplayHWFill, 20)
CL_LOGWRAP(CGSDisplayHWCopy, 20)
CL_LOGWRAP(CGSDisplayHWSync, 5)
extern long CGSGetDisplayBaseAddress(long, long, long, long, long, long, long, long);

/* Gives Mac OS 9 a framebuffer of its own instead of the screen's. */
static long cl_CGSGetDisplayBaseAddress(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSGetDisplayBaseAddress(a, b, c, d, e, f, g, h);
    /* On 10.5 the address is the real (composited) framebuffer: Mac OS 9 drawing there lands on screen under and
       over other windows. Give it a private shadow buffer instead; our own flush copies it into TBE's windows. */
    if (r == 0 && b && *(void **)b) {
        static int use = -1;
        struct cl_disp *D = cl_disp_for(a);
        if (use < 0) {
            const char *v = cfg_get("CLASSIC_SHADOW_FB");
            use = v ? atoi(v) : cl_own_gfx();
        }
        if (use) {
            CGDirectDisplayID disp = (CGDirectDisplayID)a;
            size_t now = cl_disp_rb(a) * CGDisplayPixelsHigh(disp);
            /* (or a display came back with more pixels than any mode it had) */
            if (!D->shadow || (now > D->size && cl_disp_here(disp))) {
                size_t sz = cl_disp_rb(a) * (CGDisplayPixelsHigh(disp) + 64);
                int mi;
                /* the resolution can grow later */
                for (mi = 0; mi < D->ndm; mi++) {
                    size_t z = ((D->dm[mi].w * 4 + 255) & ~255) * (D->dm[mi].h + 64);
                    if (z > sz) sz = z;
                }
                vm_address_t va = 0;
                const char *sa = disp == CGMainDisplayID() ? cfg_get("CLASSIC_SHADOW_ADDR") : 0;
                kern_return_t kr = KERN_FAILURE;
                if (sa) {
                    va = strtoul(sa, 0, 16);
                    kr = vm_allocate(mach_task_self(), &va, round_page(sz), VM_FLAGS_FIXED);
                    if (kr) va = 0;
                }
                if (kr == KERN_SUCCESS ||
                    vm_allocate(mach_task_self(), &va, round_page(sz), VM_FLAGS_ANYWHERE) == KERN_SUCCESS) {
                    pthread_mutex_lock(&cl_draw_lock);
                    D->shadow = (void *)va;
                    D->size = round_page(sz);
                    D->base = D->shadow;
                    pthread_mutex_unlock(&cl_draw_lock);
                    fprintf(stderr, "[gfx] display %lx: shadow framebuffer %p (%lu bytes) replaces %p\n", a, D->shadow,
                        (unsigned long)sz, *(void **)b);
                }
            }
            if (D->shadow) *(void **)b = D->shadow;
        }
        D->base = *(void **)b;
    }
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSGetDisplayBaseAddress(%lx) = %ld -> %p\n", a, r, b ? *(void **)b : 0);
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayBaseAddress, CGSGetDisplayBaseAddress)
extern long CGSGetDisplayRowBytes(long, long, long, long, long, long, long, long);

static long cl_CGSGetDisplayRowBytes(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSGetDisplayRowBytes(a, b, c, d, e, f, g, h);
    struct cl_disp *D = cl_disp_for(a);
    if (r == 0 && b && D->vdepth)
        *(long *)b = D->vbits ? cl_rowbytes(D->vw, D->vbits) : (D->vw * D->vdepth + 31) & ~31;
    else if (r == 0 && b && D->shadow)
        *(long *)b = cl_disp_rb(a);
    if (r == 0 && b) D->rowbytes = *(long *)b;
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSGetDisplayRowBytes(%lx) = %ld -> %ld\n", a, r, b ? *(long *)b : 0);
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayRowBytes, CGSGetDisplayRowBytes)
extern long CGSGetDisplayDepth(long, long, long, long, long, long, long, long);

static long cl_CGSGetDisplayDepth(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSGetDisplayDepth(a, b, c, d, e, f, g, h);
    struct cl_disp *D = cl_disp_for(a);
    /* a code: 1 = 8 bits grey, 2 = 8 bits colour, 3 = 16, 4 = 32 */
    if (r == 0 && b && D->vdepth) *(long *)b = D->vdepth == 1 ? 2 : 3;
    if (r == 0 && b) D->depth = *(long *)b;
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSGetDisplayDepth(%lx) = %ld -> %ld\n", a, r, b ? *(long *)b : 0);
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayDepth, CGSGetDisplayDepth)
extern long CGSGetDisplayBounds(long disp, CGRect *b);
extern long CGSGetDisplayHardwareBounds(long disp, CGRect *b);

/* A display that is gone: Mac OS 9 keeps it until Classic starts again, and moves the windows on a display along with
   it. So it lies on the main one, in its own size: its windows come to where they can be reached, and Mac OS 9 draws
   them on both (only the main one is shown, cl_disp_here). ponytail: a window beyond a smaller main display's edge
   stays out of reach until the program closes it or the display is back */
static void cl_disp_gone(long disp, CGRect *b) {
    struct cl_disp *D;
    if (!disp || !b) return;
    D = cl_disp_for(disp);
    if (cl_disp_here((CGDirectDisplayID)disp)) {
        D->last = b->size;
        return;
    }
    if (D->last.width > 0) b->size = D->last;
    /* (at the very same corner Mac OS 9 takes the two for mirrored and gives both one size) */
    b->origin = CGDisplayBounds(CGMainDisplayID()).origin;
    b->origin.y += 22;
}

static long cl_CGSGetDisplayBounds(long disp, CGRect *b) {
    long r = CGSGetDisplayBounds(disp, b);
    if (r == 0) cl_disp_gone(disp, b);
    if (r == 0 && b && b->size.width > cl_max_width()) b->size.width = cl_max_width();
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayBounds, CGSGetDisplayBounds)

static long cl_CGSGetDisplayHardwareBounds(long disp, CGRect *b) {
    long r = CGSGetDisplayHardwareBounds(disp, b);
    if (r == 0 && b && b->size.width > cl_max_width()) b->size.width = cl_max_width();
    return r;
}
DYLD_INTERPOSE(cl_CGSGetDisplayHardwareBounds, CGSGetDisplayHardwareBounds)
CL_LOGWRAP(CGSSetWindowEventMask, 20)

/* 10.5 and later, and 10.4 on an Intel Mac (under Rosetta), whose window server and process manager have no Classic
 * either */
static int cl_rosetta(void) /* rhost.dylib is there; or Tiger's files in Behistun's translator (OAH_GTB) */
{
    static int v = -1;
    SInt32 g = 0;
    if (v < 0) {
        Gestalt(gestaltSystemVersion, &g);
        v = dlsym(RTLD_DEFAULT, "classic_picture_diff") || (g < 0x1050 && getenv("OAH_GTB"));
    }
    return v;
}

static int cl_is_105(void) {
    static int v = -1;
    if (v < 0) {
        SInt32 g = 0;
        Gestalt(gestaltSystemVersion, &g);
        v = g >= 0x1050 || cl_rosetta();
    }
    return v;
}

static int cl_tiger(void) {
    static int v = -1;
    if (v < 0) {
        SInt32 g = 0;
        Gestalt(gestaltSystemVersion, &g);
        v = g < 0x1050 && !cl_rosetta();
    }
    return v;
}

static int cl_own_gfx(void) {
    static int v = -1;
    const char *s;
    CFPropertyListRef p;
    if (v >= 0) return v;
    if (!cl_tiger()) return v = cl_is_105();
    if ((s = cfg_get("CLASSIC_OWN_GFX"))) return v = atoi(s) != 0;
    p = CFPreferencesCopyValue(
        CFSTR("ClassicColors"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    v = !(p && CFGetTypeID(p) == CFBooleanGetTypeID() && !CFBooleanGetValue(p));
    if (p) CFRelease(p);
    return v;
}

extern long CGSNewWindow(long, long, long, long, long, long, long, long);

/* TBE asks for retained windows (backing type 0). 10.5 emulates retained windows through the screen, so when one
   shrinks or moves, its old pixels stay behind in other retained layers (the Dock's full-screen window turns
   white). With our own flush, buffered windows work, so ask for those on 10.5. */
static long cl_CGSNewWindow(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r, bt = b;
    const char *v = cfg_get("CLASSIC_BUFFERED_WINDOWS");
    if (b == 0 && (v ? atoi(v) : cl_own_gfx())) bt = 2;
    r = CGSNewWindow(a, bt, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_GFX_LOG"))
        fprintf(stderr, "[gfx] CGSNewWindow(%lx, type %ld->%ld, %lx, %lx, %lx) = %ld -> wid %lx\n", a, b, bt, c, d, e,
            r, (r == 0 && d > 0x1000) ? *(long *)d : 0);
    return r;
}
DYLD_INTERPOSE(cl_CGSNewWindow, CGSNewWindow)
CL_LOGWRAP(CGSAddSurface, 10)
CL_LOGWRAP(CGSOrderSurface, 10)
CL_LOGWRAP(CGSSetSurfaceBounds, 10)
CL_LOGWRAP(CGSShapeSurface, 10)
extern long CGSSetWindowShape(long cid, long wid, float x, float y, long region, long f, long g, long h);
/* windows we ordered out because TBE gave them an empty shape */
static long cl_hidden[CL_NWIN];
static int cl_nhidden;

static int cl_hidden_remove(long wid) {
    int k;
    for (k = 0; k < cl_nhidden; k++)
        if (cl_hidden[k] == wid) {
            cl_hidden[k] = cl_hidden[--cl_nhidden];
            return 1;
        }
    return 0;
}

static void cl_hidden_add(long wid) {
    if (cl_nhidden < CL_NWIN) cl_hidden[cl_nhidden++] = wid;
}

extern long CGSWindowIsOrderedIn(long cid, long wid, unsigned char *out);

static int CGSWindowIsOrderedIn_(long cid, long wid) {
    unsigned char v = 1;
    if (CGSWindowIsOrderedIn(cid, wid, &v) != 0) return 1;
    return v != 0;
}

extern long CGSRegionEnumerator(long region);
extern CGRect *CGSNextRect(long en);
extern long CGSReleaseRegionEnumerator(long en);
extern long CGSSetWindowOpacity(long cid, long wid, long opaque);
extern long CGSNewRegionWithRect(const CGRect *r, long *out);
/* Menus. The Mac OS 9 menu bar and its open menu are one window. From one menu to the next the window server gets three
   things to show: the window without the old menu, the window with room for the new one (and what was behind it), and
   the menu when Mac OS 9 has drawn it. That flickers. So hold the screen when a menu closes, for 70 ms or until the
   next one opens, and then until that one is drawn: nothing new for CLASSIC_MENU_QUIET (45) ms, at most
   CLASSIC_MENU_HOLD (140; 0: off) ms. */
extern long CGSDisableUpdate(long cid), CGSReenableUpdate(long cid);
static pthread_mutex_t cl_menuhold_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cl_menuhold_cond = PTHREAD_COND_INITIALIZER;
/* held now; the two limits; the next menu is open */
static int cl_menuhold_on, cl_menuhold_quiet = 45, cl_menuhold_open, cl_menuhold_max = -1, cl_menuhold_log;
/* when it was held, when something was last drawn, when the window last changed its shape */
static volatile double cl_menuhold_from, cl_menuhold_last, cl_menuhold_shape;

static void *cl_menuhold_thread(void *arg) {
    for (;;) {
        double from;
        pthread_mutex_lock(&cl_menuhold_lock);
        while (!cl_menuhold_on) pthread_cond_wait(&cl_menuhold_cond, &cl_menuhold_lock);
        from = cl_menuhold_from;
        pthread_mutex_unlock(&cl_menuhold_lock);
        for (;;) {
            double t = cl_now();
            if (!cl_menuhold_open ? t - cl_menuhold_shape >= 0.07
                                  : t - cl_menuhold_last >= cl_menuhold_quiet / 1000.0 ||
                                        t - cl_menuhold_shape >= cl_menuhold_max / 1000.0)
                break;
            if (t - from >= 0.4) break;
            usleep(3000);
        }
        pthread_mutex_lock(&cl_menuhold_lock);
        cl_menuhold_on = 0;
        CGSReenableUpdate(cl_tbe_cid);
        pthread_mutex_unlock(&cl_menuhold_lock);
        if (cl_menuhold_log) fprintf(stderr, "[menu] %.3f shown after %.0f ms\n", cl_now(), (cl_now() - from) * 1000);
    }
    return 0;
}

static int cl_menu_logging(void) {
    return cl_menuhold_log;
}

static void cl_menu_drawn(void) {
    if (cl_menuhold_on) cl_menuhold_last = cl_now();
}

/* The menu bar's window gets a new shape, which means that a menu opens or closes. Holds the screen until the menu
   is drawn (cl_menuhold_thread ends it), so that no empty menu flashes up. */
static void cl_menu_hold(long region) {
    CGRect r = CGRectZero;
    if (region) CGSGetRegionBounds(region, &r);
    if (cl_menuhold_max < 0) {
        const char *v = cfg_get("CLASSIC_MENU_HOLD"), *q = cfg_get("CLASSIC_MENU_QUIET");
        pthread_t t;
        cl_menuhold_log = cfg_get("CLASSIC_MENU_LOG") != 0;
        if (q && atoi(q) > 0) cl_menuhold_quiet = atoi(q);
        cl_menuhold_max = v ? atoi(v) : 140;
        if (cl_menuhold_max > 500) cl_menuhold_max = 500;
        if (cl_menuhold_max > 0 && !pthread_create(&t, 0, cl_menuhold_thread, 0))
            pthread_detach(t);
        else
            cl_menuhold_max = 0;
    }
    if (cl_menuhold_log) {
        fprintf(stderr, "[menu] %.3f shape %d,%d %dx%d\n", cl_now(), (int)r.origin.x, (int)r.origin.y,
            (int)r.size.width, (int)r.size.height);
    }
    if (!cl_menuhold_max || !cl_tbe_cid) return;
    pthread_mutex_lock(&cl_menuhold_lock);
    cl_menuhold_last = cl_menuhold_shape = cl_now();
    cl_menuhold_open = r.size.height > 40;
    if (!cl_menuhold_on) {
        cl_menuhold_on = 1;
        cl_menuhold_from = cl_menuhold_last;
        CGSDisableUpdate(cl_tbe_cid);
        pthread_cond_signal(&cl_menuhold_cond);
    }
    pthread_mutex_unlock(&cl_menuhold_lock);
}

/* Outlines of what is dragged. TBE has a window for them (cl_drag_wid) and gives it their shape each time. Reading the
   outline from the framebuffer showed the old and the new one, and a new shape is white for a moment. So draw the shape
   itself, once, and then only move the window. For a window that is moved or resized the shape is the outline. For all
   else it is the old and the new outline together; what two shapes in a row share is the outline that was new in the
   first and old in the second. With that, each shape says where the new one is. */
extern long CGSMoveWindow(long cid, long wid, const CGPoint *p);

/* a shape: a byte for each pixel */
struct cl_bits {
    int x, y, w, h;
    unsigned char *b;
};

static int cl_drag_holding(void) {
    unsigned char oi = 0;
    return !CGSWindowIsOrderedIn(cl_tbe_cid, cl_drag_wid, &oi) && oi;
}

static int cl_bit_at(const struct cl_bits *s, int x, int y) {
    x -= s->x;
    y -= s->y;
    return s->b && x >= 0 && y >= 0 && x < s->w && y < s->h && s->b[y * s->w + x];
}

/* Shows the picture s of a drag as a gray outline in the drag window: moves the window if it is the picture already
   shown, else draws it again. 1 if it worked. */
static int cl_drag_draw(long cid, long wid, const struct cl_bits *s, struct cl_bits *shown) {
    CGRect q = CGRectMake(s->x, s->y, s->w, s->h), d = CGRectMake(0, 0, s->w, s->h);
    long box = 0;
    UInt32 *px;
    CGContextRef ctx;
    int i, x, y;
    if (shown->b && shown->w == s->w && shown->h == s->h && !memcmp(shown->b, s->b, s->w * s->h))
        return CGSMoveWindow(cid, wid, &q.origin) == 0;
    if (!(px = calloc(s->w * s->h, 4))) return 0;
    for (y = i = 0; y < s->h; y++)
        for (x = 0; x < s->w; x++, i++)
            if (s->b[i]) px[i] = ((x >> 1) + (y >> 1)) & 1 ? 0xffffffff : 0xff000000;
    if (CGSNewRegionWithRect(&q, &box) || !box) {
        free(px);
        return 0;
    }
    CGSDisableUpdate(cid);
    i = CGSSetWindowShape(cid, wid, 0, 0, box, 0, 0, 0) == 0;
    CGSReleaseRegion(box);
    pthread_mutex_lock(&cl_draw_lock);
    if (i && (i = (ctx = cl_window_ctx(cid, wid)) != 0)) {
        CGColorSpaceRef cs = cl_disp_cs((long)CGMainDisplayID());
        CGDataProviderRef dp = CGDataProviderCreateWithData(0, px, s->w * s->h * 4, 0);
        CGImageRef im = CGImageCreate(
            s->w, s->h, 8, 32, s->w * 4, cs, kCGImageAlphaPremultipliedFirst, dp, 0, false, kCGRenderingIntentDefault);
        CGContextClearRect(ctx, d);
        CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
        CGContextDrawImage(ctx, d, im);
        CGContextFlush(ctx);
        CGImageRelease(im);
        CGDataProviderRelease(dp);
        CGColorSpaceRelease(cs);
        free(shown->b);
        *shown = *s;
        if ((shown->b = malloc(s->w * s->h))) memcpy(shown->b, s->b, s->w * s->h);
    }
    pthread_mutex_unlock(&cl_draw_lock);
    CGSReenableUpdate(cid);
    free(px);
    return i;
}

/* r: this shape, p: the one before. o: the outline, and where it was; it is put where it is now. 1: found */
static int cl_drag_new(const struct cl_bits *r, const struct cl_bits *p, struct cl_bits *o) {
    int x, y, bx = r->x > p->x ? r->x : p->x, by = r->y > p->y ? r->y : p->y,
              bw = (r->x + r->w < p->x + p->w ? r->x + r->w : p->x + p->w) - bx,
              bh = (r->y + r->h < p->y + p->h ? r->y + r->h : p->y + p->h) - by, nx, ny, total = 0, miss = 0;
    struct cl_bits n;
    /* learn it, or know it better: where the two outlines cross there are pixels too many at first */
    if (p->b && bw > 0 && bh > 0 && (!o->b || (bw <= o->w && bh <= o->h))) {
        int same = o->b && bw == o->w && bh == o->h;
        if (!same) {
            free(o->b);
            if (!(o->b = malloc(bw * bh))) return 0;
            o->w = bw;
            o->h = bh;
        }
        for (y = 0; y < bh; y++)
            for (x = 0; x < bw; x++) {
                unsigned char v = cl_bit_at(r, bx + x, by + y) && cl_bit_at(p, bx + x, by + y);
                if (same)
                    o->b[y * bw + x] &= v;
                else
                    o->b[y * bw + x] = v;
            }
        o->x = bx;
        o->y = by;
    }
    if (!o->b) return 0;
    nx = r->x < o->x ? r->x : r->x + r->w - o->w;
    ny = r->y < o->y ? r->y : r->y + r->h - o->h;
    n = *o;
    n.x = nx;
    n.y = ny;
    for (y = r->y; y < r->y + r->h; y++)
        for (x = r->x; x < r->x + r->w; x++)
            if (r->b[(y - r->y) * r->w + x - r->x]) {
                total++;
                if (!cl_bit_at(o, x, y) && !cl_bit_at(&n, x, y)) miss++;
            }
    /* it isn't so */
    if (miss * 25 > total) {
        free(o->b);
        o->b = 0;
        return 0;
    }
    o->x = nx;
    o->y = ny;
    return 1;
}
static struct cl_bits cl_drag_o;

/* an icon: Mac OS 9 has mixed it with what is behind it, so it comes from the framebuffer, as soon as it is there */
static void cl_drag_picture(int di, long cid, long wid, CGColorSpaceRef cs) {
    struct cl_bits *o = &cl_drag_o;
    CGRect b, d = CGRectMake(0, 0, o->w, o->h);
    int dep = cl_disp_dep(&cl_disps[di], &b), i, n = 0, have = 0;
    UInt32 *px;
    CGContextRef ctx;
    CGDataProviderRef dp;
    CGImageRef im;
    /* ponytail: partly off the display it keeps its last picture */
    if (!dep || !o->b || !CGRectContainsRect(b, CGRectMake(o->x, o->y, o->w, o->h)) || !(px = malloc(o->w * o->h * 4)))
        return;
    cl_drag_pixels(di, o->x - (long)b.origin.x, o->y - (long)b.origin.y, o->w, o->h, px);
    for (i = 0; i < o->w * o->h; i++)
        if (o->b[i]) {
            n++;
            if (px[i]) have++;
        } else
            px[i] = 0;
    if (have * 10 >= n * 8 && (ctx = cl_window_ctx(cid, wid))) {
        dp = CGDataProviderCreateWithData(0, px, o->w * o->h * 4, 0);
        im = CGImageCreate(
            o->w, o->h, 8, 32, o->w * 4, cs, kCGImageAlphaPremultipliedFirst, dp, 0, false, kCGRenderingIntentDefault);
        CGContextClearRect(ctx, d);
        CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
        CGContextDrawImage(ctx, d, im);
        CGContextFlush(ctx);
        CGImageRelease(im);
        CGDataProviderRelease(dp);
    }
    free(px);
}

/* Mac OS 9 gives the drag window the shape of what is dragged; from it the outline to show is worked out. */
static int cl_drag_shape(long cid, long wid, long reg) /* 1: done */
{
    static struct cl_bits shown, prev;
    static long lastwid;
    static int window;
    struct cl_bits s;
    CGRect q, *z;
    long en, wids[CL_NWIN], nw = 0;
    int i, y, kind;
    double area = 0;
    if (!cl_own_gfx() || CGSGetRegionBounds(reg, &q) || CGRectIsEmpty(q)) return 0;
    if (wid != lastwid) { /* a new one: is it a window's? */
        CGRect r;
        lastwid = wid;
        window = 0;
        pthread_mutex_lock(&cl_draw_lock);
        free(shown.b);
        free(prev.b);
        free(cl_drag_o.b);
        shown.b = prev.b = cl_drag_o.b = 0;
        pthread_mutex_unlock(&cl_draw_lock);
        if (!CGSGetWindowList(cl_tbe_cid, cl_tbe_cid, CL_NWIN, wids, &nw))
            for (i = 0; i < nw; i++)
                if (wids[i] != wid && wids[i] != cl_mbar_wid && CGSWindowIsOrderedIn_(cl_tbe_cid, wids[i]) &&
                    !CGSGetWindowBounds(cl_tbe_cid, wids[i], &r) && fabs(r.origin.x - q.origin.x) <= 2 &&
                    fabs(r.origin.y - q.origin.y) <= 2 && fabs(r.size.width - q.size.width) <= 2 &&
                    fabs(r.size.height - q.size.height) <= 2)
                    window = 1;
    }
    s.x = (int)q.origin.x;
    s.y = (int)q.origin.y;
    s.w = (int)q.size.width;
    s.h = (int)q.size.height;
    if (!(en = CGSRegionEnumerator(reg))) return 0;
    if (!(s.b = calloc(s.w, s.h))) {
        CGSReleaseRegionEnumerator(en);
        return 0;
    }
    while ((z = CGSNextRect(en))) {
        area += z->size.width * z->size.height;
        for (y = (int)z->origin.y; y < (int)CGRectGetMaxY(*z); y++)
            memset(s.b + (y - s.y) * s.w + (int)z->origin.x - s.x, 1, (int)z->size.width);
    }
    CGSReleaseRegionEnumerator(en);
    pthread_mutex_lock(&cl_draw_lock);
    if (cl_drag_reg) {
        CGSReleaseRegion(cl_drag_reg);
        cl_drag_reg = 0;
    }
    kind = window ? 1 : area * 3 > (double)s.w * s.h ? 3 : 2;
    i = window || cl_drag_new(&s, &prev, &cl_drag_o);
    if (kind == 3 && !i) kind = 0;
    /* a copy */
    if (kind > 1) {
        long box = 0;
        if (!CGSNewRegionWithRect(&q, &box) && box) {
            CGSIntersectRegion(reg, box, &cl_drag_reg);
            CGSReleaseRegion(box);
        }
    }
    if (!cl_drag_win) cl_drag_held = CGRectNull;
    cl_drag_win = kind;
    pthread_mutex_unlock(&cl_draw_lock);
    /* empty; cl_drag_picture fills it */
    if (kind == 3) {
        struct cl_bits e = cl_drag_o;
        if ((e.b = calloc(e.w, e.h))) {
            i = cl_drag_draw(cid, wid, &e, &shown);
            free(e.b);
        }
    } else if (kind)
        i = cl_drag_draw(cid, wid, i && kind == 2 ? &cl_drag_o : &s, &shown);
    else {
        free(shown.b);
        shown.b = 0;
    }
    if (!window) {
        free(prev.b);
        prev = s;
        s.b = 0;
    }
    free(s.b);
    if (!i) cl_drag_win = 0;
    return i;
}

/* A game's window over all the displays (Nanosaur). Today's window server shows a window on one display only, and it
   took the wrong one: give the window just the display whose resolution the program has changed, or else the main one,
   and leave the others alone */
static long cl_one_display(long wid, long reg) /* the region to use instead, or 0 */
{
    CGDirectDisplayID all[16], t = CGMainDisplayID();
    CGDisplayCount nd = 0, k;
    CGRect q, z;
    int i, in = 0, e = -1;
    long out = 0;
    for (i = 0; i < 8; i++) {
        if (cl_cut[i].wid == wid) cl_cut[i].wid = 0;
        if (!cl_cut[i].wid && e < 0) e = i;
    }
    if (wid == cl_mbar_wid || wid == cl_drag_wid || CGSGetRegionBounds(reg, &q) ||
        CGGetActiveDisplayList(16, all, &nd) || nd < 2)
        return 0;
    for (k = 0; k < nd; k++)
        if (CGRectContainsRect(q, CGDisplayBounds(all[k]))) {
            in++;
            for (i = 0; i < 8; i++)
                if (cl_was[i].low && cl_was[i].disp == (long)all[k]) t = all[k];
        }
    z = CGRectIntersection(q, CGRectInset(CGDisplayBounds(t), -2, -2));
    if (in < 2 || CGSNewRegionWithRect(&z, &out)) return 0;
    if (e >= 0) {
        cl_cut[e].wid = wid;
        cl_cut[e].disp = (long)t;
    }
    fprintf(stderr, "[classic] window %lx covers %d displays: only %lx, %d,%d %dx%d\n", wid, in, (long)t,
        (int)z.origin.x, (int)z.origin.y, (int)z.size.width, (int)z.size.height);
    return out;
}

/* Changes a window's shape, with the exceptions for the menu bar, overlay windows, the drag window and windows on
   several displays, and fills the window from the framebuffer at once. */
static long cl_CGSSetWindowShape(long a, long b, float c, float d, long e, long f, long g, long h) {
    cl_flush_all = 6;
    if (b && b == cl_mbar_wid)
        cl_menu_hold(e);
    else if (cl_menuhold_log) {
        CGRect q = CGRectZero;
        if (e) CGSGetRegionBounds(e, &q);
        fprintf(stderr, "[menu] %.3f window %lx shape %d,%d %dx%d\n", cl_now(), b, (int)q.origin.x, (int)q.origin.y,
            (int)q.size.width, (int)q.size.height);
    }
    long r, one;
    struct cl_ovl *o = cl_leopard_gfx ? cl_ovl_find(b, 0) : 0;
    if (o && e) {
        /* remember the logical shape, give the window all the displays */
        /* pop-up menus can open on any display */
        long en = CGSRegionEnumerator(e);
        CGRect *rp;
        int k = 0;
        long full = 0;
        CGRect fr = cl_all_displays();
        pthread_mutex_lock(&cl_draw_lock);
        if (en) {
            while ((rp = CGSNextRect(en)) && k < 64) o->rects[k++] = *rp;
            CGSReleaseRegionEnumerator(en);
        }
        o->nrects = k;
        pthread_mutex_unlock(&cl_draw_lock);
        if (!o->active) { CGSSetWindowOpacity(a, b, 0); }
        if (CGSNewRegionWithRect(&fr, &full) == 0 && full) {
            r = CGSSetWindowShape(a, b, c, d, full, f, g, h);
            CGSReleaseRegion(full);
        } else
            r = CGSSetWindowShape(a, b, c, d, e, f, g, h);
        o->active = 1;
        if (r == 0) cl_own_flush(a, fr);
        if (cfg_get("CLASSIC_GFX_LOG")) {
            static int n;
            if (n++ < 40)
                fprintf(stderr, "[gfx] overlay %lx: logical shape %d rect(s), physical full screen = %ld\n", b, k, r);
        }
        return r;
    }
    if (b == cl_drag_wid && e && cl_drag_shape(a, b, e)) return 0;
    if (b == cl_drag_wid && e) { /* the rectangle around it: a hollow shape is white for a moment today */
        long box = 0;
        CGRect q;
        if (CGSGetRegionBounds(e, &q) || CGRectIsEmpty(q) || CGSNewRegionWithRect(&q, &box) || !box) box = 0;
        r = CGSSetWindowShape(a, b, c, d, box ? box : e, f, g, h);
        if (box) CGSReleaseRegion(box);
    } else if (e && cl_leopard_gfx && (one = cl_one_display(b, e))) {
        r = CGSSetWindowShape(a, b, c, d, one, f, g, h);
        CGSReleaseRegion(one);
    } else
        r = CGSSetWindowShape(
            a, b, c, d, e, f, g, h); /* (cid, wid, float x, float y, region): floats in f1/f2, region in r7 */
    /* TBE hides windows it keeps for reuse by giving them an empty shape; 10.5 keeps showing the old shape.
       Order such windows out, and back in when they get a real shape again. */
    if (r == 0 && cl_leopard_gfx && e && cfg_get("CLASSIC_EMPTY_SHAPE_HIDE") &&
        atoi(cfg_get("CLASSIC_EMPTY_SHAPE_HIDE"))) {
        CGRect rb = CGRectZero;
        int was;
        CGSGetRegionBounds(e, &rb);
        was = cl_hidden_remove(b);
        if (CGRectIsEmpty(rb)) {
            if (CGSWindowIsOrderedIn_(a, b)) {
                CGSOrderWindow(a, b, 0, 0, 0, 0, 0, 0);
                cl_hidden_add(b);
            } else if (was)
                cl_hidden_add(b);
        } else if (was) {
            CGSOrderWindow(a, b, 1, 0, 0, 0, 0, 0);
            if (CGSGetWindowBounds(a, b, &rb) == 0) cl_own_flush(a, rb);
        }
    }
    if (r == 0 && cl_leopard_gfx) {
        CGRect wr;
        if (CGSGetWindowBounds(a, b, &wr) == 0) cl_own_flush(a, wr);
    }
    if (cfg_get("CLASSIC_GFX_LOG")) {
        static int n;
        CGRect rb = CGRectZero;
        if (e) CGSGetRegionBounds(e, &rb);
        if (n++ < 60)
            fprintf(stderr, "[gfx] CGSSetWindowShape(%lx, %lx, region %d,%d %dx%d) = %ld\n", a, b, (int)rb.origin.x,
                (int)rb.origin.y, (int)rb.size.width, (int)rb.size.height, r);
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSSetWindowShape, CGSSetWindowShape)
/* ---- Visible regions. Mac OS 9 clips each window's drawing to the visible region TBE gets from the window server
   (CGSLockWindowVisibleRegion), notices changes through CGSWindowVisibleRegionSeed and redraws what
   CGSGetWindowDirtyRegion reports as newly exposed. With 10.5's compositing every window is "fully visible" and
   nothing is ever exposed, so Mac OS 9 windows drew over each other and never repainted after being uncovered.
   Compute them ourselves: a window's bounds minus the TBE windows in front of it (other applications' windows do
   not matter: each Classic window has its own backing now). ---- */
extern long CGSLockWindowVisibleRegion(long, long, long, long, long, long, long, long);
extern long CGSUnlockWindowVisibleRegion(long, long, long, long, long, long, long, long);
extern long CGSWindowVisibleRegionSeed(long, long, long, long, long, long, long, long);
extern long CGSGetWindowDirtyRegion(long, long, long, long, long, long, long, long);
extern long CGSClearWindowDirtyRegion(long, long, long, long, long, long, long, long);
extern long CGSNewEmptyRegion(long *out);
extern long CGSDiffRegion(long a, long b, long *out);
extern long CGSUnionRegion(long a, long b, long *out);
extern long CGSCopyRegion(long a, long *out);
extern int CGSRegionsEqual(long a, long b);
extern int CGSRegionIsEmpty(long a);

static int cl_fake_locks(void) {
    static int v = -1;
    if (v < 0) {
        const char *s = cfg_get("CLASSIC_FAKE_VISLOCK");
        v = s ? atoi(s) : cl_own_gfx();
    }
    return v;
}

struct cl_vis {
    long wid, vis, exposed;
    long seed;
};
static struct cl_vis cl_vis[CL_NWIN];
static pthread_mutex_t cl_vis_lock = PTHREAD_MUTEX_INITIALIZER;

static struct cl_vis *cl_vis_for(long wid) {
    int i, fr = -1;
    for (i = 0; i < CL_NWIN; i++) {
        if (cl_vis[i].wid == wid) return &cl_vis[i];
        if (fr < 0 && !cl_vis[i].wid) fr = i;
    }
    if (fr < 0) fr = 0;
    if (cl_vis[fr].vis) CGSReleaseRegion(cl_vis[fr].vis);
    if (cl_vis[fr].exposed) CGSReleaseRegion(cl_vis[fr].exposed);
    cl_vis[fr].wid = wid;
    CGSNewEmptyRegion(&cl_vis[fr].vis);
    CGSNewEmptyRegion(&cl_vis[fr].exposed);
    cl_vis[fr].seed = 1;
    return &cl_vis[fr];
}

/* a window is gone for good: what is kept about it goes too, or the tables fill up in a long session */
extern long CGSReleaseWindow(long cid, long wid);

/* A window is released: everything kept about it goes, too. */
static long cl_CGSReleaseWindow(long cid, long wid) {
    /* released under the lock: between the two, a flush made a new context for the window and drew into memory that was
     * gone */
    int i;
    long r;
    pthread_mutex_lock(&cl_draw_lock);
    for (i = 0; i < CL_NWIN; i++)
        if (cl_wctx[i].wid == wid) {
            if (cl_wctx[i].ctx) CGContextRelease(cl_wctx[i].ctx);
            cl_wctx[i].ctx = 0;
            cl_wctx[i].wid = 0;
        }
    r = CGSReleaseWindow(cid, wid);
    pthread_mutex_unlock(&cl_draw_lock);
    pthread_mutex_lock(&cl_vis_lock);
    for (i = 0; i < CL_NWIN; i++)
        if (cl_vis[i].wid == wid) {
            if (cl_vis[i].vis) CGSReleaseRegion(cl_vis[i].vis);
            if (cl_vis[i].exposed) CGSReleaseRegion(cl_vis[i].exposed);
            memset(&cl_vis[i], 0, sizeof cl_vis[i]);
        }
    pthread_mutex_unlock(&cl_vis_lock);
    for (i = 0; i < 8; i++)
        if (cl_cut[i].wid == wid) cl_cut[i].wid = 0;
    cl_hidden_remove(wid);
    for (i = 0; i < cl_nwowner; i++)
        if (cl_wowner[i].wid == wid) {
            cl_wowner[i] = cl_wowner[--cl_nwowner];
            break;
        }
    return r;
}
DYLD_INTERPOSE(cl_CGSReleaseWindow, CGSReleaseWindow)

static long cl_compute_vis(long cid, long wid) {
    long wids[CL_NWIN], n = 0, i, rg = 0;
    CGRect wr;
    if (CGSGetOnScreenWindowList(cid, cid, CL_NWIN, wids, &n) != 0 || CGSGetWindowBounds(cid, wid, &wr) != 0) {
        CGSNewEmptyRegion(&rg);
        return rg;
    }
    for (i = 0; i < n && wids[i] != wid; i++);
    /* not on screen */
    if (i == n) {
        CGSNewEmptyRegion(&rg);
        return rg;
    }
    CGSNewRegionWithRect(&wr, &rg);
    while (--i >= 0) { /* windows in front of it */
        CGRect fr;
        long fg = 0, out = 0;
        if (CGSGetWindowBounds(cid, wids[i], &fr) != 0 || CGRectIsEmpty(fr) || !CGRectIntersectsRect(fr, wr)) continue;
        if (CGSNewRegionWithRect(&fr, &fg) == 0 && CGSDiffRegion(rg, fg, &out) == 0) {
            CGSReleaseRegion(rg);
            rg = out;
        }
        if (fg) CGSReleaseRegion(fg);
    }
    return rg;
}

static struct cl_vis *cl_vis_update(long cid, long wid) {
    struct cl_vis *v = cl_vis_for(wid);
    long nv = cl_compute_vis(cid, wid);
    if (!CGSRegionsEqual(nv, v->vis)) {
        long gained = 0, ex = 0;
        if (CGSDiffRegion(nv, v->vis, &gained) == 0) {
            if (CGSUnionRegion(v->exposed, gained, &ex) == 0) {
                CGSReleaseRegion(v->exposed);
                v->exposed = ex;
            }
            CGSReleaseRegion(gained);
        }
        CGSReleaseRegion(v->vis);
        v->vis = nv;
        v->seed++;
    } else
        CGSReleaseRegion(nv);
    return v;
}

/* Returns a copy of the visible region we have worked out for the window, without locking the screen as 10.4 did. */
static long cl_CGSLockWindowVisibleRegion(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_fake_locks() && c) {
        static struct {
            long wid, rg;
        } held[CL_NWIN];

        static int nh;
        int i;
        long rg = 0;
        struct cl_vis *v;
        pthread_mutex_lock(&cl_vis_lock);
        v = cl_vis_update(a, b);
        CGSCopyRegion(v->vis, &rg);
        for (i = 0; i < nh && held[i].wid != b; i++);
        if (i == nh) {
            if (nh < CL_NWIN)
                nh++;
            else
                i = 0;
        }
        if (held[i].rg) CGSReleaseRegion(held[i].rg);
        /* released at the window's next lock */
        held[i].wid = b;
        held[i].rg = rg;
        pthread_mutex_unlock(&cl_vis_lock);
        *(long *)c = rg;
        return 0;
    }
    return CGSLockWindowVisibleRegion(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGSLockWindowVisibleRegion, CGSLockWindowVisibleRegion)

static long cl_CGSUnlockWindowVisibleRegion(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_fake_locks()) return 0;
    return CGSUnlockWindowVisibleRegion(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGSUnlockWindowVisibleRegion, CGSUnlockWindowVisibleRegion)

static long cl_CGSWindowVisibleRegionSeed(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_fake_locks() && c) {
        struct cl_vis *v;
        pthread_mutex_lock(&cl_vis_lock);
        v = cl_vis_update(a, b);
        *(long *)c = v->seed;
        pthread_mutex_unlock(&cl_vis_lock);
        return 0;
    }
    return CGSWindowVisibleRegionSeed(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGSWindowVisibleRegionSeed, CGSWindowVisibleRegionSeed)

static long cl_CGSGetWindowDirtyRegion(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_fake_locks() && c) {
        struct cl_vis *v;
        long rg = 0;
        pthread_mutex_lock(&cl_vis_lock);
        v = cl_vis_update(a, b);
        CGSCopyRegion(v->exposed, &rg);
        pthread_mutex_unlock(&cl_vis_lock);
        *(long *)c = rg;
        {
            static int n;
            if (cfg_get("CLASSIC_GFX_LOG") && !CGSRegionIsEmpty(rg) && n++ < 40) {
                CGRect r;
                CGSGetRegionBounds(rg, &r);
                fprintf(stderr, "[gfx] window %lx exposed %d,%d %dx%d\n", b, (int)r.origin.x, (int)r.origin.y,
                    (int)r.size.width, (int)r.size.height);
            }
        }
        return 0;
    }
    return CGSGetWindowDirtyRegion(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGSGetWindowDirtyRegion, CGSGetWindowDirtyRegion)

static long cl_CGSClearWindowDirtyRegion(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_fake_locks()) {
        struct cl_vis *v;
        pthread_mutex_lock(&cl_vis_lock);
        v = cl_vis_for(b);
        CGSReleaseRegion(v->exposed);
        CGSNewEmptyRegion(&v->exposed);
        pthread_mutex_unlock(&cl_vis_lock);
        return 0;
    }
    return CGSClearWindowDirtyRegion(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_CGSClearWindowDirtyRegion, CGSClearWindowDirtyRegion)
CL_LOGWRAP(CGSSetMouseFocusWindow, 10)
extern long CGSOrderWindow(long, long, long, long, long, long, long, long);

static long cl_CGSOrderWindow(long a, long b, long c, long d, long e, long f, long g, long h) {
    cl_flush_all = 6;
    long r;
    if (cl_hidden_remove(b) && c != 0) { /* TBE orders a window we hid: keep it hidden until it gets a shape */
        cl_hidden_add(b);
        return 0;
    }
    r = CGSOrderWindow(a, b, c, d, e, f, g, h);
    if (cl_menuhold_log) fprintf(stderr, "[menu] %.3f window %lx order %ld\n", cl_now(), b, c);
    if (cfg_get("CLASSIC_GFX_LOG")) {
        static int n;
        if (n++ < 3000) fprintf(stderr, "[gfx] CGSOrderWindow(%lx, %lx, %ld, %lx) = %ld\n", a, b, c, d, r);
    }
    if (r == 0 && c != 0 && cl_leopard_gfx) {
        CGRect wr;
        /* 10.4 kept an active application's windows above other applications' windows; 10.5 doesn't for TBE */
        if (cl_front_on_tbe == 1 && cl_tbe_is_front()) cl_raise_windows();
        if (CGSGetWindowBounds(a, b, &wr) == 0) cl_own_flush(a, wr); /* repaint on order-in */
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSOrderWindow, CGSOrderWindow)
extern long CGSSetWindowLevel(long, long, long, long, long, long, long, long);

/* The level tells what a window is: 999 the picture of a drag, 26 Mac OS 9's menu bar. Remembers those and sets
   their tags. */
static long cl_CGSSetWindowLevel(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CGSSetWindowLevel(a, b, c, d, e, f, g, h);
    /* the pointer goes through it; no shadow */
    if (r == 0 && c == 999 && cl_own_gfx()) {
        UInt32 tags[2] = {0x208, 0};
        cl_drag_wid = b;
        CGSSetWindowOpacity(a, b, 0);
        CGSSetWindowTags(a, b, (long)tags, 32, 0, 0, 0, 0);
    }
    if (r == 0 && c == 26) { /* Mac OS 9's menu bar window */
        const char *sv = cfg_get("CLASSIC_MBAR_SHADOW");
        cl_mbar_wid = b;
        /* 10.5 gives windows at this level a heavy drop shadow; 10.4's menu bar has none */
        if (cl_own_gfx() && !(sv && atoi(sv))) {
            /* no shadow; and it is on every space, as a menu bar should be */
            UInt32 tags[2] = {0x8 | 0x800, 0};
            long tr = CGSSetWindowTags(a, b, (long)tags, 32, 0, 0, 0, 0);
            if (cfg_get("CLASSIC_GFX_LOG")) fprintf(stderr, "[gfx] menu bar %lx: no shadow = %ld\n", b, tr);
        }
    }
    if (cfg_get("CLASSIC_GFX_LOG")) {
        static int n;
        if (n++ < 30) fprintf(stderr, "[gfx] CGSSetWindowLevel(%lx, %lx, %ld) = %ld\n", a, b, c, r);
    }
    if (r == 0 && cl_leopard_gfx) {
        /* not needed since the window tags fix */
        const char *v = cfg_get("CLASSIC_OVERLAY");
        int use = v ? atoi(v) : 0;
        pthread_mutex_lock(&cl_draw_lock);
        if (use && c >= 20 && c < 1000) {
            struct cl_ovl *o = cl_ovl_find(b, 1);
            if (o) o->level = (int)c;
        } else {
            struct cl_ovl *o = cl_ovl_find(b, 0);
            if (o) o->level = 0;
        }
        pthread_mutex_unlock(&cl_draw_lock);
    }
    return r;
}
DYLD_INTERPOSE(cl_CGSSetWindowLevel, CGSSetWindowLevel)
CL_LOGWRAP(CGSShowBackstopMenuBar, 10)
CL_LOGWRAP(CGSHideBackstopMenuBar, 10)
/* ---- Clipboard. TBE puts the Mac OS 9 scrap on the pasteboard as promised flavors and expects the pasteboard
   server to call its promise keeper when another application pastes. On 10.5 that callback never reaches TBE (its
   main thread runs Mac OS 9, not a run loop), so pastes time out and get nothing. Keep the clipboard's promises
   ourselves, a moment after TBE has made them; that also leaves the data there when Classic stops. ---- */
/* TBE aborts when Mac OS 9 takes an exception it can't handle (in catch_exception_raise_state_identity). Say what it
   was first: its registers r27, r26, r22 still hold the exception, its codes and the thread state. */
static void cl_abort_report(long exc, long *code, UInt32 *st) __attribute__((noinline));

/* Writes the registers, what they point to and the call chain to the log when Mac OS 9 crashes. st: a PowerPC
   thread state. */
static void cl_abort_report(long exc, long *code, UInt32 *st) {
    int i;
    UInt32 sp, buf[3];
    vm_size_t got;
    fprintf(stderr, "[abort] exception %ld code %lx %lx\n", exc, code[0], code[1]);
    fprintf(stderr, "[abort] pc %08lx msr %08lx cr %08lx lr %08lx ctr %08lx\n", (unsigned long)st[0],
        (unsigned long)st[1], (unsigned long)st[34], (unsigned long)st[36], (unsigned long)st[37]);
    for (i = 0; i < 32; i++)
        fprintf(
            stderr, "%s r%-2d %08lx%s", i % 8 ? "" : "[abort]", i, (unsigned long)st[2 + i], i % 8 == 7 ? "\n" : "");
    /* what they point to */
    for (i = 2; i < 32; i++) {
        UInt32 m[8];
        got = 0;
        if (st[2 + i] < 0x1000 || vm_read_overwrite(mach_task_self(), st[2 + i] & ~3, 32, (vm_address_t)m, &got) ||
            got != 32)
            continue;
        fprintf(stderr, "[abort] at r%-2d %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx\n", i, (unsigned long)m[0],
            (unsigned long)m[1], (unsigned long)m[2], (unsigned long)m[3], (unsigned long)m[4], (unsigned long)m[5],
            (unsigned long)m[6], (unsigned long)m[7]);
    }
    sp = st[3];
    for (i = 0; i < 24 && sp; i++) {
        got = 0;
        if (vm_read_overwrite(mach_task_self(), sp, 12, (vm_address_t)buf, &got) || got != 12) break;
        fprintf(stderr, "[abort] frame %08lx lr %08lx\n", (unsigned long)sp, (unsigned long)buf[2]);
        if (buf[0] <= sp) break;
        sp = buf[0];
    }
}

static void cl_abort(void) __attribute__((noreturn));

static void cl_abort(void) {
    long a, b, d, lr = (long)__builtin_return_address(0);
    asm volatile("mr %0,r27\n\tmr %1,r26\n\tmr %2,r22" : "=&r"(a), "=&r"(b), "=&r"(d));
    if (lr == 0x5e00ca80)
        cl_abort_report(a, (long *)b, (UInt32 *)d);
    else
        fprintf(stderr, "[abort] abort() called from %lx\n", lr);
    abort();
}
DYLD_INTERPOSE(cl_abort, abort)
/* ppcx's clipboard thread changes the clipboard under us: take turns (clip_guard in translator/src/clip.c). 1: a read
 * begins, 2: a call, 3: its end */
static PasteboardRef cl_drag_pb;
extern OSStatus CoreDragStartDragging(long, long, long, long, long, long, long, long);

static void cl_pb_turn(PasteboardRef pb, long op) {
    if (pb != cl_drag_pb) CoreDragStartDragging(0, op, 0, 0, 0, 0, 0, 0);
}

#define CL_PB_TURN(op, fn, args, call) \
    static OSStatus cl_##fn args {     \
        OSStatus r;                    \
        cl_pb_turn(pb, op);            \
        r = fn call;                   \
        cl_pb_turn(pb, 3);             \
        return r;                      \
    }                                  \
    DYLD_INTERPOSE(cl_##fn, fn)
CL_PB_TURN(2, PasteboardClear, (PasteboardRef pb), (pb))
CL_PB_TURN(2, PasteboardGetItemCount, (PasteboardRef pb, ItemCount *n), (pb, n))
CL_PB_TURN(2, PasteboardGetItemIdentifier, (PasteboardRef pb, CFIndex i, PasteboardItemID *id), (pb, i, id))

/* The Scrapbook and others refuse data that the system translated. A file dragged from this Mac's Finder comes as an
   address, of which the pasteboard makes the 'hfs ' (dyn.agk80u3xxea); Mac OS X 10.4's Finder put that on its drags
   itself */
static OSStatus cl_PasteboardGetItemFlavorFlags(
    PasteboardRef pb, PasteboardItemID id, CFStringRef f, PasteboardFlavorFlags *fl) {
    OSStatus r;
    cl_pb_turn(pb, 2);
    r = PasteboardGetItemFlavorFlags(pb, id, f, fl);
    cl_pb_turn(pb, 3);
    if (!r && fl && CFEqual(f, CFSTR("dyn.agk80u3xxea"))) *fl &= ~kPasteboardFlavorSystemTranslated;
    return r;
}
DYLD_INTERPOSE(cl_PasteboardGetItemFlavorFlags, PasteboardGetItemFlavorFlags)

static PasteboardSyncFlags cl_PasteboardSynchronize(PasteboardRef pb) {
    PasteboardSyncFlags r;
    cl_pb_turn(pb, 1);
    r = PasteboardSynchronize(pb);
    cl_pb_turn(pb, 3);
    return r;
}
DYLD_INTERPOSE(cl_PasteboardSynchronize, PasteboardSynchronize)
typedef OSStatus (*cl_keeper_fn)(PasteboardRef, PasteboardItemID, CFStringRef, void *);
static cl_keeper_fn cl_keeper;
static void *cl_keeper_ctx;

struct cl_promise {
    PasteboardRef pb;
    PasteboardItemID item;
    CFStringRef flavor;
};
static struct cl_promise cl_promises[64];
static int cl_npromises;
static pthread_mutex_t cl_promises_lock = PTHREAD_MUTEX_INITIALIZER;
/* 10.5's CoreFoundation answers "give me the promised data" from a message port on the main run loop
   (_CFPasteboardPromiseData adds it to CFRunLoopGetMain), which TBE never runs. For drags, put that port on TBE's drag
   thread, where 10.4 has it. It must be that thread: TBE's drag code waits for Mac OS 9's answers on one port, which
   it adds to the run loop of whichever thread waits first, and its tracking handlers wait there too.
   The clipboard's promises are kept from one permanent thread of our own. */
extern int nlist(const char *, struct nlist *);

static CFMessagePortRef *cl_pb_client_port(
    void) { /* CoreFoundation's private __CFPasteboardClientPort: its distance from an exported variable of the same
               segment comes from the symbol table of the file (the shared cache in memory leaves private symbols out)
             */
    struct nlist nl[3];
    char *ref = dlsym(RTLD_DEFAULT, "kCFPasteboardGeneral");
    memset(nl, 0, sizeof nl);
    nl[0].n_un.n_name = "___CFPasteboardClientPort";
    nl[1].n_un.n_name = "_kCFPasteboardGeneral";
    if (!ref || nlist("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", nl) || !nl[0].n_value ||
        !nl[1].n_value)
        return 0;
    return (CFMessagePortRef *)(ref + (nl[0].n_value - nl[1].n_value));
}

/* Has this thread's run loop answer the pasteboard's requests for promised data. */
static void cl_pb_attach_port(void) {
    static CFMessagePortRef *slot;
    static int looked;
    static CFMessagePortRef have;
    CFMessagePortRef port;
    CFRunLoopSourceRef src;
    if (!looked) {
        looked = 1;
        slot = cl_pb_client_port();
    }
    port = slot ? *slot : 0;
    if (!port || port == have) {
        static int told;
        if (!port && !told++) fprintf(stderr, "[pb] no pasteboard client port (symbol at %p)\n", slot);
        return;
    }
    if (CFGetTypeID(port) != CFMessagePortGetTypeID() || !(src = CFMessagePortCreateRunLoopSource(0, port, 0))) {
        fprintf(stderr, "[pb] can't serve the pasteboard client port\n");
        have = port;
        return;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopCommonModes);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), src, CFSTR("__kCFPasteboardPrivateMode"));
    CFRelease(src);
    have = port;
    fprintf(stderr, "[pb] serving the pasteboard client port\n");
}

static void cl_keep_clipboard(void) {
    int i, n;
    struct cl_promise todo[64];
    pthread_mutex_lock(&cl_promises_lock);
    n = cl_npromises;
    memcpy(todo, cl_promises, n * sizeof todo[0]);
    cl_npromises = 0;
    pthread_mutex_unlock(&cl_promises_lock);
    for (i = 0; i < n; i++) {
        OSStatus e = cl_keeper ? cl_keeper(todo[i].pb, todo[i].item, todo[i].flavor, cl_keeper_ctx) : -1;
        char t[128] = "";
        CFStringGetCString(todo[i].flavor, t, sizeof t, kCFStringEncodingUTF8);
        if (cfg_get("CLASSIC_CLIP_LOG")) fprintf(stderr, "[clip] kept promise %s: %ld\n", t, (long)e);
        CFRelease(todo[i].flavor);
    }
}

static pthread_mutex_t cl_pb_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cl_pb_c = PTHREAD_COND_INITIALIZER;
static double cl_clip_due;
/* TBE's clipboard keeper waits for Mac OS 9 by running the run loop with no timeout in a tight loop: rest a little */
static pthread_t cl_pb_self;
/* TBE's drag thread; how many run loops deep inside its own callbacks */
static pthread_t cl_drag_thr;
static int cl_drag_depth;

static SInt32 cl_CFRunLoopRunInMode(CFStringRef mode, CFTimeInterval t, Boolean one) {
    int in = cl_drag_thr && pthread_equal(pthread_self(), cl_drag_thr);
    SInt32 r;
    cl_drag_depth += in;
    r = CFRunLoopRunInMode(mode, t, one);
    cl_drag_depth -= in;
    if (t <= 0 && cl_pb_self && pthread_equal(pthread_self(), cl_pb_self)) usleep(3000);
    return r;
}
DYLD_INTERPOSE(cl_CFRunLoopRunInMode, CFRunLoopRunInMode)

static void *cl_pb_thread(void *arg) {
    cl_pb_self = pthread_self();
    for (;;) {
        pthread_mutex_lock(&cl_pb_m);
        while (!cl_clip_due) pthread_cond_wait(&cl_pb_c, &cl_pb_m);
        /* more flavors move it on */
        while (cl_clip_due > CFAbsoluteTimeGetCurrent()) {
            pthread_mutex_unlock(&cl_pb_m);
            usleep(50000);
            pthread_mutex_lock(&cl_pb_m);
        }
        cl_clip_due = 0;
        pthread_mutex_unlock(&cl_pb_m);
        cl_keep_clipboard();
    }
    return 0;
}

/* "Copying from Mac OS X to a Classic application failed.": all that TBE shows this way is about the clipboard. File >
   Hide Clipboard Alerts in the Classic subsystem turns it off ("!clipalerts 0"); the log always has it */
static SInt32 cl_CFUserNotificationDisplayNotice(CFTimeInterval t, CFOptionFlags f, CFURLRef i, CFURLRef snd,
    CFURLRef l, CFStringRef h, CFStringRef m, CFStringRef b) {
    char c[256] = "";
    if (h) CFStringGetCString(h, c, sizeof c, kCFStringEncodingUTF8);
    if (cl_clip_alerts < 0) cl_clip_alerts = !getenv("CLASSIC_NO_CLIP_ALERTS");
    fprintf(stderr, "[clip] %s%s\n", c, cl_clip_alerts ? "" : " (alert hidden)");
    return cl_clip_alerts ? CFUserNotificationDisplayNotice(t, f, i, snd, l, h, m, b) : 0;
}
DYLD_INTERPOSE(cl_CFUserNotificationDisplayNotice, CFUserNotificationDisplayNotice)

/* a promised flavor was put on the clipboard: keep it 0.2 s after the last one */
static void cl_clip_promised(void) {
    static int started;
    pthread_mutex_lock(&cl_pb_m);
    cl_clip_due = CFAbsoluteTimeGetCurrent() + 0.2;
    if (!started) {
        pthread_t th;
        started = 1;
        pthread_create(&th, 0, cl_pb_thread, 0);
        pthread_detach(th);
    }
    pthread_cond_signal(&cl_pb_c);
    pthread_mutex_unlock(&cl_pb_m);
}

#define TBE_DragKeeper ((void *)0x5e05bc90)

static int cl_drag_log(void) {
    static int v = -1;
    if (v < 0) {
        const char *c = cfg_get("CLASSIC_DRAG_LOG");
        v = c ? atoi(c) : 0;
    }
    return v;
}

static OSStatus cl_drag_keeper(PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, void *ctx) {
    OSStatus e;
    char t[128] = "";
    if (flavor) CFStringGetCString(flavor, t, sizeof t, kCFStringEncodingUTF8);
    if (cl_drag_log())
        fprintf(stderr, "[drag] %.3f keeper(item %lx, %s) called on thread %p\n", CFAbsoluteTimeGetCurrent(),
            (unsigned long)item, t, pthread_self());
    e = ((cl_keeper_fn)TBE_DragKeeper)(pb, item, flavor, ctx);
    if (cl_drag_log()) fprintf(stderr, "[drag] %.3f keeper(%s) = %ld\n", CFAbsoluteTimeGetCurrent(), t, (long)e);
    return e;
}

/* A drop on the 10.6 Finder: it asks to be told when the drag is over (message 11) and refuses every other drag,
   whoever's, until then. The Drag Manager files that wish under the connection that the drag belongs to, but looks for
   it under the process's default one. Classic has two connections, so the Finder waited until the next drag (which
   failed) had passed: every second clipping couldn't be made. Send it. */
static CFMessagePortRef cl_dm_port;
static CFDataRef cl_dm_data;

static SInt32 cl_CFMessagePortSendRequest(
    CFMessagePortRef p, SInt32 id, CFDataRef d, CFTimeInterval st, CFTimeInterval rt, CFStringRef m, CFDataRef *rd) {
    SInt32 r = CFMessagePortSendRequest(p, id, d, st, rt, m, rd);
    const unsigned char *q = d && CFDataGetLength(d) == 178 ? CFDataGetBytePtr(d) : 0;
    if (q && (id == 2 || id == 11)) {
        if (cl_dm_port) {
            CFRelease(cl_dm_port);
            CFRelease(cl_dm_data);
            cl_dm_port = 0;
            cl_dm_data = 0;
        }
        if (id == 2 && !r && !q[0x9e] && !q[0x9f] && !q[0xa0] && q[0xa1] == 1) {
            cl_dm_port = (CFMessagePortRef)CFRetain(p);
            cl_dm_data = CFDataCreateCopy(0, d);
        }
    }
    if (q && cl_drag_log() > 1) fprintf(stderr, "[drag] message %d (wish %d) = %d\n", (int)id, q[0xa1], (int)r);
    return r;
}

static void cl_drag_over(void) {
    SInt32 r;
    if (!cl_dm_port) return;
    r = CFMessagePortSendRequest(cl_dm_port, 11, cl_dm_data, 0.25, 0, 0, 0);
    if (cl_drag_log()) fprintf(stderr, "[drag] told the other application that the drag is over: %d\n", (int)r);
    CFRelease(cl_dm_port);
    CFRelease(cl_dm_data);
    cl_dm_port = 0;
    cl_dm_data = 0;
}

static void cl_drag_messages(void) {
    int i;
    if (!dlsym(RTLD_DEFAULT, "CoreDragRequestDragCompleteMessage")) return;
    for (i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "/HIServices.framework/"))
            classic_rebind_image(
                _dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), "_CFMessagePortSendRequest ");
}
DYLD_INTERPOSE(cl_CFMessagePortSendRequest, CFMessagePortSendRequest)

static long cl_CoreDragStartDragging(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r;
    if (cl_drag_log()) {
        extern int pthread_main_np(void);
        fprintf(stderr,
            "[drag] %.3f CoreDragStartDragging(%lx, actions %lx) on thread %p main %d, runloop %p, connection %x\n",
            CFAbsoluteTimeGetCurrent(), a, d, pthread_self(), pthread_main_np(), CFRunLoopGetCurrent(),
            _CGSDefaultConnection());
    }
    if (cl_is_105()) cl_pb_attach_port();
    r = CoreDragStartDragging(a, b, c, d, e, f, g, h);
    cl_drag_over();
    if (cl_drag_log()) fprintf(stderr, "[drag] %.3f CoreDragStartDragging = %ld\n", CFAbsoluteTimeGetCurrent(), r);
    return r;
}
DYLD_INTERPOSE(cl_CoreDragStartDragging, CoreDragStartDragging)
extern long CoreDragCreate(long, long, long, long, long, long, long, long),
    CoreDragDispose(long, long, long, long, long, long, long, long);

static long cl_CoreDragCreate(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CoreDragCreate(a, b, c, d, e, f, g, h);
    if (cl_drag_log())
        fprintf(stderr, "[drag] %.3f CoreDragCreate(%lx, %lx, %lx) = %ld: %lx\n", CFAbsoluteTimeGetCurrent(), a, b, c,
            r, a > 0x1000 ? *(long *)a : 0);
    return r;
}
DYLD_INTERPOSE(cl_CoreDragCreate, CoreDragCreate)

static long cl_CoreDragDispose(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = CoreDragDispose(a, b, c, d, e, f, g, h);
    if (cl_drag_log()) fprintf(stderr, "[drag] %.3f CoreDragDispose(%lx) = %ld\n", CFAbsoluteTimeGetCurrent(), a, r);
    return r;
}
DYLD_INTERPOSE(cl_CoreDragDispose, CoreDragDispose)
/* Drops on Classic windows. 10.4 files drag handlers under the connection given to CoreDragRegisterClient (TBE's own,
   which owns the Classic windows); 10.5 ignores that argument and files them under the process's default connection, so
   a drag over a Classic window finds no handlers. Use 10.5's ...OnConnection calls with TBE's connection. */
static long cl_drag_cid;
extern OSStatus CoreDragRegisterClient(long);

/* no drag: ppcx gives the drops that came in (dnd.c) */
static void cl_drop_timer(CFRunLoopTimerRef t, void *x) {
    if (!cl_drag_depth) CoreDragStartDragging(0, 0, 0, 0, 0, 0, 0, 0);
}

static long cl_CoreDragRegisterClient(long cid, long b, long c, long d, long e, long f, long g, long h) {
    cl_drag_cid = cid;
    cl_drag_messages();
    if (cl_drag_log()) {
        extern int pthread_main_np(void);
        fprintf(stderr, "[drag] CoreDragRegisterClient(%lx) on thread %p main %d, runloop %p main %p, connection %x\n",
            cid, pthread_self(), pthread_main_np(), CFRunLoopGetCurrent(), CFRunLoopGetMain(), _CGSDefaultConnection());
    }
    if (!cl_drag_thr) {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent(), 0.1, 0, 0, cl_drop_timer, 0);
        cl_drag_thr = pthread_self();
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
        CFRelease(t);
    }
    return CoreDragRegisterClient(cid);
}
DYLD_INTERPOSE(cl_CoreDragRegisterClient, CoreDragRegisterClient)
#define CL_DRAG_INSTALL(fn)                                                                        \
    extern long fn(long, long, long, long);                                                        \
    static long cl_##fn(long proc, long win, long ref, long out, long e, long f, long g, long h) { \
        static long (*on)(long, long, long, long, long);                                           \
        static int looked;                                                                         \
        long r;                                                                                    \
        if (!looked) {                                                                             \
            looked = 1;                                                                            \
            on = dlsym(RTLD_DEFAULT, #fn "OnConnection");                                          \
        }                                                                                          \
        r = on && cl_drag_cid ? on(cl_drag_cid, win, proc, ref, out) : fn(proc, win, ref, out);    \
        if (cl_drag_log()) fprintf(stderr, "[drag] " #fn "(window %lx) = %ld\n", win, r);          \
        return r;                                                                                  \
    }                                                                                              \
    DYLD_INTERPOSE(cl_##fn, fn)
CL_DRAG_INSTALL(CoreDragInstallTrackingHandler)
CL_DRAG_INSTALL(CoreDragInstallReceiveHandler)
#define CL_DRAG_REMOVE(fn)                                                                     \
    extern long fn(long, long);                                                                \
    static long cl_##fn(long proc, long win, long c, long d, long e, long f, long g, long h) { \
        static long (*on)(long, long, long);                                                   \
        static int looked;                                                                     \
        if (!looked) {                                                                         \
            looked = 1;                                                                        \
            on = dlsym(RTLD_DEFAULT, #fn "OnConnection");                                      \
        }                                                                                      \
        return on && cl_drag_cid ? on(cl_drag_cid, proc, win) : fn(proc, win);                 \
    }                                                                                          \
    DYLD_INTERPOSE(cl_##fn, fn)
CL_DRAG_REMOVE(CoreDragRemoveTrackingHandler)
CL_DRAG_REMOVE(CoreDragRemoveReceiveHandler)

static OSStatus cl_PasteboardSetPromiseKeeper(PasteboardRef pb, PasteboardPromiseKeeperProcPtr fn, void *ctx) {
    /* A drag has its own pasteboard and keeper. Those promises are kept when the drop asks for them; keeping them from
       the clipboard's thread asked Mac OS 9 for data in the middle of the drag, or of a drag already disposed of. */
    if ((void *)fn == TBE_DragKeeper) {
        cl_drag_pb = pb;
        return PasteboardSetPromiseKeeper(pb, (PasteboardPromiseKeeperProcPtr)cl_drag_keeper, ctx);
    }
    cl_keeper = (cl_keeper_fn)fn;
    cl_keeper_ctx = ctx;
    return PasteboardSetPromiseKeeper(pb, fn, ctx);
}
DYLD_INTERPOSE(cl_PasteboardSetPromiseKeeper, PasteboardSetPromiseKeeper)

/* 10.6's PowerPC pasteboard makes PNG and TIFF of a PICT with the bytes of each pixel in the wrong order (on a real Mac
   as well): colors are wrong, thin lines are transparent. Draw the PICT and put a PNG of our own beside it. */
static CFDataRef cl_pict_png(CFDataRef pict) {
    CGDataProviderRef pr = CGDataProviderCreateWithCFData(pict);
    QDPictRef q = pr ? QDPictCreateWithProvider(pr) : 0;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CFMutableDataRef out = 0;
    CGContextRef cx = 0;
    CGImageRef im;
    CGImageDestinationRef ds;
    CGRect r;
    size_t w, h;
    if (q) {
        r = QDPictGetBounds(q);
        w = (size_t)r.size.width;
        h = (size_t)r.size.height;
        if (w && h && w <= 8192 && h <= 8192)
            cx = CGBitmapContextCreate(0, w, h, 8, w * 4, cs, kCGImageAlphaPremultipliedFirst);
        if (cx) {
            CGContextSetRGBFillColor(cx, 1, 1, 1, 1);
            CGContextFillRect(cx, CGRectMake(0, 0, w, h));
            if (!QDPictDrawToCGContext(cx, CGRectMake(0, 0, w, h), q) && (im = CGBitmapContextCreateImage(cx))) {
                out = CFDataCreateMutable(0, 0);
                if ((ds = CGImageDestinationCreateWithData(out, CFSTR("public.png"), 1, 0))) {
                    CGImageDestinationAddImage(ds, im, 0);
                    if (!CGImageDestinationFinalize(ds)) {
                        CFRelease(out);
                        out = 0;
                    }
                    CFRelease(ds);
                }
                CGImageRelease(im);
            }
            CGContextRelease(cx);
        }
        QDPictRelease(q);
    }
    if (pr) CGDataProviderRelease(pr);
    CGColorSpaceRelease(cs);
    return out;
}

/* Puts a flavor on the pasteboard, and beside it what Mac programs of today read: PNG for a PICT, UTF-8 for Mac OS
   9 text. Remembers promises. */
static OSStatus cl_put_flavor(
    PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, CFDataRef data, PasteboardFlavorFlags flags) {
    if (pb == cl_drag_pb && flavor && cfg_get("CLASSIC_DRAG_SKIP")) {
        char t[128] = "";
        CFStringGetCString(flavor, t, sizeof t, kCFStringEncodingUTF8);
        if (strstr(cfg_get("CLASSIC_DRAG_SKIP"), t)) {
            fprintf(stderr, "[drag] skipped %s\n", t);
            return 0;
        }
    }
    if (pb == cl_drag_pb && cfg_get("CLASSIC_DRAG_FLAGS")) flags = strtoul(cfg_get("CLASSIC_DRAG_FLAGS"), 0, 0);
    CFMutableDataRef file = 0;
    OSStatus r;
    if (data && flavor && CFEqual(flavor, CFSTR("dyn.agk80u3xxea")) && CFDataGetLength(data) >= 12 &&
        (file = CFDataCreateMutableCopy(0, 0, data))) {
        /* 'hfs ': an HFSFlavor. Its file is on Mac OS 9's disk -1, and the pasteboard makes the file's address of it */
        bb_fix((short *)(CFDataGetMutableBytePtr(file) + 10), "dragged file");
    }
    r = PasteboardPutItemFlavor(pb, item, flavor, file ? file : data, flags);
    if (file) CFRelease(file);
    if (r == noErr && data && flavor && CFEqual(flavor, CFSTR("com.apple.pict"))) {
        CFDataRef png = cl_pict_png(data);
        if (png) {
            PasteboardPutItemFlavor(pb, item, CFSTR("public.png"), png, 0);
            CFRelease(png);
        }
    }
    /* Text of a Mac OS 9 that isn't in a Roman language: the pasteboard and dnd.c take it for Mac Roman, so put it
       there as UTF-8 too. ponytail: all of it in Mac OS 9's own encoding; an accented letter in a Roman font of a
       Japanese Mac OS 9 would need the 'styl' beside it */
    if (r == noErr && data && flavor && CFEqual(flavor, CFSTR("com.apple.traditional-mac-plain-text"))) {
        CFStringRef t;
        CFMutableStringRef m = 0;
        CFDataRef u;
        if (cl_nfolder_names < 0) {
            char p[1024];
            classic_sysfolder_path(p, sizeof p);
            cl_read_nfd(p);
        }
        if (cl_os9_enc != kTextEncodingMacRoman &&
            (t = CFStringCreateWithBytes(0, CFDataGetBytePtr(data), CFDataGetLength(data), cl_os9_enc, false))) {
            m = CFStringCreateMutableCopy(0, 0, t);
            CFRelease(t);
        }
        if (m) {
            CFStringFindAndReplace(m, CFSTR("\r"), CFSTR("\n"), CFRangeMake(0, CFStringGetLength(m)), 0);
            if ((u = CFStringCreateExternalRepresentation(0, m, kCFStringEncodingUTF8, '?'))) {
                PasteboardPutItemFlavor(pb, item, CFSTR("public.utf8-plain-text"), u, 0);
                CFRelease(u);
            }
            CFRelease(m);
        }
    }
    static int keep = -1;
    if (keep < 0) {
        const char *v = cfg_get("CLASSIC_KEEP_PROMISES");
        keep = v ? atoi(v) : cl_is_105();
    }
    if (pb == cl_drag_pb) {
        if (cl_drag_log()) {
            char t[128] = "";
            if (flavor) CFStringGetCString(flavor, t, sizeof t, kCFStringEncodingUTF8);
            fprintf(stderr, "[drag] flavor %s item %lx flags %lx: %ld bytes%s = %ld\n", t, (unsigned long)item,
                (unsigned long)flags, data ? (long)CFDataGetLength(data) : 0, data ? "" : " (promised)", (long)r);
        }
        return r;
    }
    if (r == noErr && !data && keep && flavor) {
        pthread_mutex_lock(&cl_promises_lock);
        if (cl_npromises < 64) {
            cl_promises[cl_npromises].pb = pb;
            cl_promises[cl_npromises].item = item;
            cl_promises[cl_npromises].flavor = CFRetain(flavor);
            cl_npromises++;
        }
        pthread_mutex_unlock(&cl_promises_lock);
        cl_clip_promised();
    }
    return r;
}

static OSStatus cl_PasteboardPutItemFlavor(
    PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, CFDataRef data, PasteboardFlavorFlags flags) {
    OSStatus r;
    cl_pb_turn(pb, 2);
    r = cl_put_flavor(pb, item, flavor, data, flags);
    cl_pb_turn(pb, 3);
    return r;
}
DYLD_INTERPOSE(cl_PasteboardPutItemFlavor, PasteboardPutItemFlavor)

/* Text from Mac OS X. The pasteboard makes the old 'TEXT' in the encoding of the user's own first language, and hands
   over plain UTF-16 when the text has a character that isn't in it. Mac OS 9 may be in another language: make it in Mac
   OS 9's encoding, with a ? for what isn't there. */
static OSStatus cl_flavor_data(PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, CFDataRef *out) {
    OSStatus r = PasteboardCopyItemFlavorData(pb, item, flavor, out);
    CFDataRef u = 0, d;
    CFMutableStringRef s;
    CFStringRef c;
    CFIndex n;
    int raw;
    if (cfg_get("CLASSIC_CLIP_LOG") || (r && r != badPasteboardFlavorErr)) {
        char t[128] = "";
        if (flavor) CFStringGetCString(flavor, t, sizeof t, kCFStringEncodingUTF8);
        fprintf(
            stderr, "[scrap] %s: %ld bytes = %ld\n", t, !r && out && *out ? (long)CFDataGetLength(*out) : 0, (long)r);
    }
    if (r || !out || !*out || !flavor || CFStringCompare(flavor, CFSTR("com.apple.traditional-mac-plain-text"), 0))
        return r;
    if (PasteboardCopyItemFlavorData(pb, item, CFSTR("public.utf16-plain-text"), &u) || !u) return r;
    if (cl_nfolder_names < 0) {
        char p[1024];
        classic_sysfolder_path(p, sizeof p);
        cl_read_nfd(p);
    }
    n = CFDataGetLength(u);
    raw = n && CFDataGetLength(*out) == n && !memcmp(CFDataGetBytePtr(u), CFDataGetBytePtr(*out), n);
    if ((raw || cl_os9_enc != kTextEncodingMacRoman) &&
        (c = CFStringCreateWithCharacters(0, (const UniChar *)CFDataGetBytePtr(u), n / 2))) {
        if ((s = CFStringCreateMutableCopy(0, 0, c))) {
            CFStringFindAndReplace(s, CFSTR("\r\n"), CFSTR("\r"), CFRangeMake(0, CFStringGetLength(s)), 0);
            CFStringFindAndReplace(s, CFSTR("\n"), CFSTR("\r"), CFRangeMake(0, CFStringGetLength(s)), 0);
            if ((d = CFStringCreateExternalRepresentation(0, s, cl_os9_enc, '?'))) {
                CFRelease(*out);
                *out = d;
            }
            CFRelease(s);
        }
        CFRelease(c);
    }
    CFRelease(u);
    return r;
}

static OSStatus cl_PasteboardCopyItemFlavorData(
    PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, CFDataRef *out) {
    OSStatus r;
    cl_pb_turn(pb, 2);
    r = cl_flavor_data(pb, item, flavor, out);
    cl_pb_turn(pb, 3);
    return r;
}
DYLD_INTERPOSE(cl_PasteboardCopyItemFlavorData, PasteboardCopyItemFlavorData)

/* A picture: Mac OS 9 gets it as a PICT, without the nine other formats the pasteboard would make of it (a large one
 * took all of the clipboard's memory) */
static OSStatus cl_flavors(PasteboardRef pb, PasteboardItemID item, CFArrayRef *out) {
    OSStatus r = PasteboardCopyItemFlavors(pb, item, out);
    CFMutableArrayRef m;
    CFIndex i;
    PasteboardFlavorFlags f;
    if (r || !out || !*out || pb == cl_drag_pb) return r;
    /* a file: its 'hfs ' is enough. The Scrapbook kept the address, */
    if (CFArrayContainsValue(*out, CFRangeMake(0, CFArrayGetCount(*out)), CFSTR("dyn.agk80u3xxea")) &&
        /* an item with nothing in it */
        (i = CFArrayGetFirstIndexOfValue(*out, CFRangeMake(0, CFArrayGetCount(*out)), CFSTR("public.file-url"))) >= 0 &&
        (m = CFArrayCreateMutableCopy(0, 0, *out))) {
        CFArrayRemoveValueAtIndex(m, i);
        CFRelease(*out);
        *out = m;
    }
    if (!CFArrayContainsValue(*out, CFRangeMake(0, CFArrayGetCount(*out)), CFSTR("com.apple.pict"))) return r;
    if (!(m = CFArrayCreateMutableCopy(0, 0, *out))) return r;
    for (i = CFArrayGetCount(m) - 1; i >= 0; i--) {
        CFStringRef k = (CFStringRef)CFArrayGetValueAtIndex(m, i);
        if (CFStringCompare(k, CFSTR("com.apple.pict"), 0) &&
            ((!PasteboardGetItemFlavorFlags(pb, item, k, &f) && (f & kPasteboardFlavorSystemTranslated)) ||
                UTTypeConformsTo(k, CFSTR("public.image"))))
            CFArrayRemoveValueAtIndex(m, i);
    }
    CFRelease(*out);
    *out = m;
    return r;
}

static OSStatus cl_PasteboardCopyItemFlavors(PasteboardRef pb, PasteboardItemID item, CFArrayRef *out) {
    OSStatus r;
    cl_pb_turn(pb, 2);
    r = cl_flavors(pb, item, out);
    cl_pb_turn(pb, 3);
    return r;
}
DYLD_INTERPOSE(cl_PasteboardCopyItemFlavors, PasteboardCopyItemFlavors)

/* ---- Safety net: never let Classic shut down, restart or log out the Mac OS X session. TBE forwards some Apple
   Events from Mac OS 9 to Mac OS X (Classic Support hands documents to the Finder, for one); drop the
   'aevt'/'shut','rest','rlgo','logo' ones on their way out. ---- */
static int cl_is_session_event(const AppleEvent *ae) {
    AEEventClass c = 0;
    AEEventID i = 0;
    DescType t;
    Size sz;
    if (!ae) return 0;
    if (AEGetAttributePtr(ae, keyEventClassAttr, typeType, &t, &c, sizeof c, &sz) ||
        AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t, &i, sizeof i, &sz))
        return 0;
    if (c != kCoreEventClass) return 0;
    if (i == 'shut' || i == 'rest' || i == 'rlgo' || i == 'logo' || i == 'rrst' || i == 'rsdn') {
        fprintf(stderr, "[classic] blocked Apple Event 'aevt'/'%.4s' from Classic to Mac OS X\n", (char *)&i);
        return 1;
    }
    return 0;
}

static void cl_ae_desc(const AppleEvent *ae, char *out, size_t n) {
    AEEventClass c = 0;
    AEEventID i = 0;
    DescType t;
    Size sz;
    AEAddressDesc tg;
    char a[80] = "";
    AEGetAttributePtr(ae, keyEventClassAttr, typeType, &t, &c, sizeof c, &sz);
    AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t, &i, sizeof i, &sz);
    if (!AEGetAttributeDesc(ae, keyAddressAttr, typeWildCard, &tg)) {
        UInt32 d[3] = {0, 0, 0};
        AEGetDescData(&tg, d, sizeof d);
        snprintf(a, sizeof a, "'%.4s' %lx %lx", (char *)&tg.descriptorType, (unsigned long)d[0], (unsigned long)d[1]);
        AEDisposeDesc(&tg);
    }
    snprintf(out, n, "'%.4s'/'%.4s' -> %s", (char *)&c, (char *)&i, a);
}

static int cl_ae_log(void) {
    static int v = -1;
    if (v < 0) {
        const char *c = cfg_get("CLASSIC_AE_LOG");
        v = c ? atoi(c) : 0;
    }
    return v;
}

/* The Mac OS 9 Finder asks every process it knows to quit when it quits, restarts or shuts down. In Classic it knows
   Mac OS X's processes too, and really did quit the Mac OS X Finder and System Preferences. Its quit events are for Mac
   OS 9 only. */
static int cl_finder_quits_host(const AppleEvent *ae) {
    DescType t, cls = 0, id = 0;
    Size sz;
    if (!cl_finder_ran) return 0; /* not "is it the current process": the events also leave while another one is */
    if (AEGetAttributePtr(ae, keyEventClassAttr, typeType, &t, &cls, sizeof cls, &sz) ||
        AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t, &id, sizeof id, &sz))
        return 0;
    if (cls != kCoreEventClass || !(id == kAEQuitApplication || id == kAEShutDown || id == 'rest' || id == 'rrst' ||
                                      id == 'rsdn' || id == 'logo' || id == 'rlgo'))
        return 0;
    { /* it waits for each of them to quit and gives up if one can't be asked: say that this one has */
        ProcessSerialNumber tp;
        if (AEGetAttributePtr(ae, keyAddressAttr, typeProcessSerialNumber, &t, &tp, sizeof tp, &sz) || tp.highLongOfPSN)
            return 0;
        if (cl_kid(tp.lowLongOfPSN)) return 0;
        fprintf(stderr, "[classic] kept a quit event of Mac OS 9 from Mac OS X's process %lx\n",
            (unsigned long)tp.lowLongOfPSN);
        cl_gone_add(cl_psn_to_host(tp.lowLongOfPSN));
        cl_synth(0x15, 8, tp.lowLongOfPSN);
        cl_poke();
    }
    return 1;
}

/* The answer to an event from a Mac OS 9 application comes to a port of its own (TBE leaves its PSN in the event:
   'tbsc'). On 10.4 aeCheckinApp made that port known to the system as the process's; later systems send the answer to
   TBE's own port, where TBE turns it away, and "tell application "Finder"" in Mac OS 9's Script Editor waits a minute
   for nothing. So say where to answer. */
static void cl_answer_to(AppleEvent *dup, AESendMode mode) {
    ProcessSerialNumber me;
    DescType t;
    Size sz;
    struct cl_child *k;
    mach_port_t port;
    if ((mode & 3) != kAEQueueReply ||
        AEGetAttributePtr(dup, 'tbsc', typeProcessSerialNumber, &t, &me, sizeof me, &sz) ||
        !(k = cl_kid(me.lowLongOfPSN)) || !(port = k->aeport))
        return;
    {
        OSStatus e = AEPutAttributePtr(dup, 'repp', typeMachPort, &port, sizeof port);
        if (cl_ae_log() || e) fprintf(stderr, "[ae] the answer goes to %s, port 0x%x: %ld\n", k->name, port, (long)e);
    }
}

/* Sends an Apple event of Mac OS 9 to where it belongs: to another Mac OS 9 program through its port, to a Mac OS X
   process with its real PSN. */
static OSStatus cl_AESendMessage(const AppleEvent *ae, AppleEvent *reply, AESendMode mode, long timeout) {
    OSStatus r;
    static int nerr;
    if (cl_is_session_event(ae)) return errAEEventNotHandled;
    if (cl_relay_answer(ae)) return noErr;
    if (cl_unwanted_answer(ae)) {
        static int nd;
        const char *dbg = cfg_get("CLASSIC_DEBUG_COMMANDS");
        if (nd++ < 3 || (dbg && *dbg == 0x31)) fprintf(stderr, "[ae] dropped the answer to our own event\n");
        return noErr;
    }
    { /* An Apple Event from one Mac OS 9 process to another (e.g. 'aevt'/'amis', the Apple menu asking the Finder -
         Classic Support - to open an item) is addressed by PSN. Our child PSNs are fake on 10.5, so the host can't
         deliver it (-600): send it to the child's Apple Event port instead, as TBE does on 10.4. */
        ProcessSerialNumber tp;
        DescType t;
        Size sz;
        struct cl_child *k;
        if (!AEGetAttributePtr(ae, keyAddressAttr, typeProcessSerialNumber, &t, &tp, sizeof tp, &sz) &&
            cl_is_fake(&tp) && (k = cl_kid(tp.lowLongOfPSN)) && k->aeport) {
            AppleEvent dup = {typeNull, 0};
            AEDesc target = {typeNull, 0};
            mach_port_t port = k->aeport;
            r = AEDuplicateDesc(ae, &dup);
            if (!r) r = AECreateDesc(typeMachPort, &port, sizeof port, &target);
            if (!r) r = AEPutAttributeDesc(&dup, keyAddressAttr, &target);
            if (!r) r = AESendMessage(&dup, reply, mode, timeout);
            if (cl_ae_log() || r) {
                char d[160];
                cl_ae_desc(ae, d, sizeof d);
                fprintf(stderr, "[ae] AESendMessage(%s, mode %lx) -> %s port 0x%x = %ld\n", d, (long)mode, k->name,
                    port, (long)r);
            }
            AEDisposeDesc(&dup);
            AEDisposeDesc(&target);
            return r;
        }
        if (cl_finder_quits_host(ae)) return noErr;
        if (!AEGetAttributePtr(ae, keyAddressAttr, typeProcessSerialNumber, &t, &tp, sizeof tp, &sz) &&
            !tp.highLongOfPSN && (cl_psn_to_host(tp.lowLongOfPSN) != tp.lowLongOfPSN || (mode & 3) == kAEQueueReply)) {
            /* to a Mac OS X process: its real PSN */
            AppleEvent dup = {typeNull, 0};
            tp.lowLongOfPSN = cl_psn_to_host(tp.lowLongOfPSN);
            r = AEDuplicateDesc(ae, &dup);
            if (!r) r = AEPutAttributePtr(&dup, keyAddressAttr, typeProcessSerialNumber, &tp, sizeof tp);
            if (!r) cl_answer_to(&dup, mode);
            if (!r) cl_name_jobs(&dup);
            if (!r) r = AESendMessage(&dup, reply, mode, timeout);
            if (cl_ae_log() || r) {
                char d[160];
                cl_ae_desc(ae, d, sizeof d);
                fprintf(stderr, "[ae] AESendMessage(%s, mode %lx) -> host psn %lx = %ld\n", d, (long)mode,
                    (unsigned long)tp.lowLongOfPSN, (long)r);
            }
            AEDisposeDesc(&dup);
            return r;
        }
    }
    r = AESendMessage(ae, reply, mode, timeout);
    if (cl_ae_log() || (r && nerr++ < 40)) {
        char d[160];
        cl_ae_desc(ae, d, sizeof d);
        fprintf(stderr, "[ae] AESendMessage(%s, mode %lx) = %ld\n", d, (long)mode, (long)r);
    }
    return r;
}
DYLD_INTERPOSE(cl_AESendMessage, AESendMessage)

/* Return IDs have 32 bits in Mac OS 9 and in TBE's list of what it waits for, but the Apple Event Manager of 10.5
   and 10.6 keeps only the low 16. TBE would not know the answer: give it the whole number from its list. */
static void cl_whole_return_id(const AppleEvent *ae, SInt32 *p) {
    OSType id = 0;
    DescType t2;
    Size z2;
    void **q;
    if (AEGetAttributePtr(ae, keyEventIDAttr, typeType, &t2, &id, sizeof id, &z2) || id != kAEAnswer) return;
    ((void (*)(long))0x5e0308fc)(*(long *)0x5e0a35a4);
    for (q = *(void ***)0x5e0a35e8; q; q = *q)
        if ((SInt16)((SInt32 *)q)[2] == (SInt16)*p) {
            *p = ((SInt32 *)q)[2];
            break;
        }
    ((void (*)(long))0x5e0308bc)(*(long *)0x5e0a35a4);
}

extern OSStatus aeDecodeMachMsg(mach_msg_header_t *, AppleEvent *, Boolean *);

static OSStatus cl_aeDecodeMachMsg(mach_msg_header_t *m, AppleEvent *ae, Boolean *isreply) {
    OSStatus r = aeDecodeMachMsg(m, ae, isreply);
    if (cl_ae_log()) {
        char d[160] = "";
        SInt32 id = 0;
        DescType t;
        Size z;
        if (!r) {
            cl_ae_desc(ae, d, sizeof d);
            AEGetAttributePtr(ae, keyReturnIDAttr, typeSInt32, &t, &id, sizeof id, &z);
        }
        fprintf(stderr, "[ae] arrived at port 0x%x: %s, return ID %lx, answer %d = %ld\n", m->msgh_local_port, d,
            (long)id, isreply ? *isreply : -1, (long)r);
    }
    return r;
}
DYLD_INTERPOSE(cl_aeDecodeMachMsg, aeDecodeMachMsg)

/* ---- Sound diagnostics (CLASSIC_AUDIO_LOG=1): log the host CoreAudio calls Mac OS 9's Sound Manager makes and,
   every ~2 s while the device runs, how many buffers it filled and their peak level. ---- */
static AudioDeviceIOProc cl_au_proc;
static void *cl_au_client;
static unsigned long cl_au_calls;
static float cl_au_peak;

/* 2: also the samples, as floats, into /tmp/classic-audio.raw */
static int cl_au_log(void) {
    static int v = -1;
    if (v < 0) {
        const char *c = cfg_get("CLASSIC_AUDIO_LOG");
        v = c ? atoi(c) : 0;
    }
    return v;
}

static OSStatus cl_au_wrap(AudioDeviceID dev, const AudioTimeStamp *now, const AudioBufferList *in,
    const AudioTimeStamp *it, AudioBufferList *out, const AudioTimeStamp *ot, void *cl) {
    OSStatus r = cl_au_proc(dev, now, in, it, out, ot, cl_au_client);
    UInt32 b, i;
    for (b = 0; out && b < out->mNumberBuffers; b++) {
        float *f = out->mBuffers[b].mData;
        UInt32 n = out->mBuffers[b].mDataByteSize / 4;
        for (i = 0; f && i < n; i += 4) {
            float a = f[i] < 0 ? -f[i] : f[i];
            if (a > cl_au_peak) cl_au_peak = a;
        }
        if (f && cl_au_log() == 2) {
            static FILE *raw;
            if (!raw) raw = fopen("/tmp/classic-audio.raw", "w");
            if (raw) {
                fwrite(f, 4, n, raw);
                fflush(raw);
            }
        }
    }
    if (++cl_au_calls % 200 == 0) {
        fprintf(stderr, "[classic] audio: %lu buffers, peak %.3f\n", cl_au_calls, cl_au_peak);
        cl_au_peak = 0;
    }
    return r;
}

static OSStatus cl_AudioDeviceAddIOProc(AudioDeviceID dev, AudioDeviceIOProc proc, void *client) {
    OSStatus r;
    if (!cl_au_log()) return AudioDeviceAddIOProc(dev, proc, client);
    cl_au_proc = proc;
    cl_au_client = client;
    r = AudioDeviceAddIOProc(dev, cl_au_wrap, client);
    fprintf(stderr, "[classic] AudioDeviceAddIOProc(dev %lu) = %ld\n", (unsigned long)dev, (long)r);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceAddIOProc, AudioDeviceAddIOProc)

static OSStatus cl_AudioDeviceRemoveIOProc(AudioDeviceID dev, AudioDeviceIOProc proc) {
    if (cl_au_log() && proc == cl_au_proc) proc = cl_au_wrap;
    return AudioDeviceRemoveIOProc(dev, proc);
}
DYLD_INTERPOSE(cl_AudioDeviceRemoveIOProc, AudioDeviceRemoveIOProc)

static OSStatus cl_AudioDeviceStart(AudioDeviceID dev, AudioDeviceIOProc proc) {
    OSStatus r;
    if (cl_au_log() && proc == cl_au_proc) proc = cl_au_wrap;
    r = AudioDeviceStart(dev, proc);
    cl_sounds = 1;
    cl_awake();
    if (cl_au_log()) fprintf(stderr, "[classic] AudioDeviceStart(dev %lu) = %ld\n", (unsigned long)dev, (long)r);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceStart, AudioDeviceStart)

static OSStatus cl_AudioDeviceStop(AudioDeviceID dev, AudioDeviceIOProc proc) {
    OSStatus r;
    if (cl_au_log() && proc == cl_au_proc) proc = cl_au_wrap;
    r = AudioDeviceStop(dev, proc);
    cl_sounds = 0;
    if (cl_au_log())
        fprintf(stderr, "[classic] AudioDeviceStop(dev %lu) = %ld after %lu buffers\n", (unsigned long)dev, (long)r,
            cl_au_calls);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceStop, AudioDeviceStop)

static OSStatus cl_AudioHardwareGetProperty(AudioHardwarePropertyID id, UInt32 *sz, void *data) {
    OSStatus r = AudioHardwareGetProperty(id, sz, data);
    if (cl_au_log())
        fprintf(stderr, "[classic] AudioHardwareGetProperty('%.4s', %lu) = %ld -> %lx\n", (char *)&id,
            sz ? (unsigned long)*sz : 0, (long)r, (data && sz && *sz >= 4) ? (unsigned long)*(UInt32 *)data : 0);
    return r;
}
DYLD_INTERPOSE(cl_AudioHardwareGetProperty, AudioHardwareGetProperty)

static OSStatus cl_AudioDeviceGetProperty(
    AudioDeviceID dev, UInt32 ch, Boolean isIn, AudioDevicePropertyID id, UInt32 *sz, void *data) {
    OSStatus r = AudioDeviceGetProperty(dev, ch, isIn, id, sz, data);
    /* measured, on a Mac that stays silent */
    if (cl_au_log() == 2 && !r && !isIn && data) {
        if (id == 'mute')
            *(UInt32 *)data = 0;
        else if (id == 'volm')
            *(float *)data = 0.5;
    }
    if (cl_au_log())
        fprintf(stderr, "[classic] AudioDeviceGetProperty(dev %lu ch %lu in %d '%.4s', %lu) = %ld -> %lx\n",
            (unsigned long)dev, (unsigned long)ch, isIn, (char *)&id, sz ? (unsigned long)*sz : 0, (long)r,
            (data && sz && *sz >= 4 && !r) ? (unsigned long)*(UInt32 *)data : 0);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceGetProperty, AudioDeviceGetProperty)

static OSStatus cl_AudioDeviceSetProperty(AudioDeviceID dev, const AudioTimeStamp *t, UInt32 ch, Boolean isIn,
    AudioDevicePropertyID id, UInt32 sz, const void *data) {
    OSStatus r = AudioDeviceSetProperty(dev, t, ch, isIn, id, sz, data);
    if (cl_au_log())
        fprintf(stderr, "[classic] AudioDeviceSetProperty(dev %lu '%.4s', %lu) = %ld\n", (unsigned long)dev,
            (char *)&id, (unsigned long)sz, (long)r);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceSetProperty, AudioDeviceSetProperty)

static OSStatus cl_AudioDeviceGetPropertyInfo(
    AudioDeviceID dev, UInt32 ch, Boolean isIn, AudioDevicePropertyID id, UInt32 *sz, Boolean *w) {
    OSStatus r = AudioDeviceGetPropertyInfo(dev, ch, isIn, id, sz, w);
    if (cl_au_log())
        fprintf(stderr, "[classic] AudioDeviceGetPropertyInfo(dev %lu '%.4s') = %ld size %lu\n", (unsigned long)dev,
            (char *)&id, (long)r, sz ? (unsigned long)*sz : 0);
    return r;
}
DYLD_INTERPOSE(cl_AudioDeviceGetPropertyInfo, AudioDeviceGetPropertyInfo)

static void cl_AlertSoundPlay(void) {
    if (cl_au_log()) fprintf(stderr, "[classic] AlertSoundPlay\n");
    AlertSoundPlay();
}
DYLD_INTERPOSE(cl_AlertSoundPlay, AlertSoundPlay)

/* ---- Classic networking diagnostics (CLASSIC_NET_LOG=1): the ndrv socket and SharedIP ioctls ---- */

static int cl_net_log(void) {
    static int v = -1;
    if (v < 0) {
        const char *c = cfg_get("CLASSIC_NET_LOG");
        v = c && atoi(c);
    }
    return v;
}

/* On Intel the raw socket is an end of the engine's socket pair (src/intel/net.c), and what Tiger's kernel extension
 * would do is done there. */

static int cl_net_fd(void) {
    static int v = -2;
    if (v == -2) {
        const char *e = dlsym(RTLD_DEFAULT, "classic_picture_diff") ? getenv("CLASSIC_NET_FD") : 0;
        v = e ? atoi(e) : -1;
    }
    return v;
}

static char cl_net_is[1024]; /* these descriptors are copies of it */
#define CL_NET(s) ((s) >= 0 && (s) < 1024 && cl_net_is[s])

/* Mac OS 9 has a port: tell the engine, which listens there. Ephemeral ones are for outgoing connections. */
static void cl_net_reserve(int proto, int on, int port) {
    unsigned char f[18] = {0};
    if (port <= 0 || port >= 49152) return;
    f[12] = 0x88;
    f[13] = 0xb5;
    f[14] = proto;
    f[15] = on;
    f[16] = port >> 8;
    f[17] = port;
    send(cl_net_fd(), f, sizeof f, 0);
}

static int cl_socket(int d, int t, int p) {
    int r;
    if (d == 27 && cl_net_fd() >= 0) {
        char b[2048];
        while (recv(cl_net_fd(), b, sizeof b, MSG_DONTWAIT) > 0);
        r = dup(cl_net_fd());
        if (r >= 0 && r < 1024) cl_net_is[r] = 1;
    } else
        r = socket(d, t, p);
    if (cl_net_log()) fprintf(stderr, "[net] socket(%d, %d, %d) = %d errno %d\n", d, t, p, r, r < 0 ? errno : 0);
    return r;
}
DYLD_INTERPOSE(cl_socket, socket)

static int cl_bind(int s, const struct sockaddr *a, socklen_t l) {
    int r = CL_NET(s) ? 0 : bind(s, a, l);
    if (cl_net_log()) {
        char b[40] = "";
        int i;
        for (i = 0; i < (int)l && i < 16; i++) sprintf(b + i * 2, "%02x", ((unsigned char *)a)[i]);
        fprintf(stderr, "[net] bind(%d, %s, %d) = %d errno %d\n", s, b, (int)l, r, r < 0 ? errno : 0);
    }
    return r;
}
DYLD_INTERPOSE(cl_bind, bind)

/* Open Transport reserves and releases ports with two options that newer systems don't know (0x10a1, 0x10a2): done
   here for the sockets of Mac OS 9. */
static int cl_setsockopt(int s, int lv, int nm, const void *v, socklen_t l) {
    int r = 0;
    if (cl_net_log()) {
        char b[80] = "";
        int i;
        for (i = 0; v && i < (int)l && i < 28; i++)
            sprintf(b + strlen(b), "%s%02x", i & 3 ? "" : " ", ((unsigned char *)v)[i]);
        fprintf(stderr, "[net] setsockopt(%d, %d, 0x%x,%s)\n", s, lv, nm, b);
    }
    if (!CL_NET(s))
        r = setsockopt(s, lv, nm, v, l);
    else if ((nm == 0x10a1 || nm == 0x10a2) && l >= 28) { /* reserve, release a port */
        UInt32 *w = (UInt32 *)v;
        static UInt16 next = 49152 + 700;
        int port = w[2] & 0xffff, proto = w[4];
        if (nm == 0x10a1) {
            if (!port) {
                port = next++;
                if (next < 49152 || next > 65000) next = 49852;
                w[2] = (w[2] & 0xffff0000) | port;
            }
            cl_net_reserve(proto, 1, port);
        } else
            cl_net_reserve(proto, 0, port);
    }
    if (cl_net_log()) fprintf(stderr, "[net]   = %d errno %d\n", r, r < 0 ? errno : 0);
    return r;
}
DYLD_INTERPOSE(cl_setsockopt, setsockopt)

static int cl_ioctl(int fd, unsigned long req, char *arg) {
    /* multicast addresses: everything comes anyway */
    int r = CL_NET(fd) && ((req >> 8) & 0xff) == 'i' ? 0 : ioctl(fd, req, arg);
    if (cl_net_log() && (r < 0 || ((req >> 8) & 0xff) != 't'))
        fprintf(stderr, "[net] ioctl(%d, %08lx) = %d errno %d\n", fd, req, r, r < 0 ? errno : 0);
    return r;
}
DYLD_INTERPOSE(cl_ioctl, ioctl)

static ssize_t cl_sendmsg(int s, const struct msghdr *m, int fl) {
    ssize_t r;
    struct msghdr c;
    size_t n = 0;
    int i;
    if (!CL_NET(s)) return sendmsg(s, m, fl);
    c = *m;
    c.msg_name = 0;
    c.msg_namelen = 0;
    c.msg_control = 0;
    c.msg_controllen = 0;
    for (i = 0; i < (int)m->msg_iovlen; i++) n += m->msg_iov[i].iov_len;
    /* the net loses packets, too */
    r = sendmsg(s, &c, MSG_DONTWAIT);
    return r < 0 ? (ssize_t)n : r;
}
DYLD_INTERPOSE(cl_sendmsg, sendmsg)

/* AppleTalk (CLASSIC_APPLETALK=1): Mac OS 9 may turn it on only where Mac OS X's own is on, which the dynamic store
   said until Mac OS X 10.6. The engine carries the frames (translator/src/bbatalk.h), whatever the interface is; "en0"
   is Mac OS 9's Ethernet. */

static CFPropertyListRef cl_SCDynamicStoreCopyValue(SCDynamicStoreRef st, CFStringRef key) {
    const char *e = dlsym(RTLD_DEFAULT, "classic_picture_diff") ? getenv("CLASSIC_APPLETALK") : 0;
    if (e && atoi(e) && key && CFStringHasPrefix(key, CFSTR("State:/Network/")) &&
        CFStringHasSuffix(key, CFSTR("/AppleTalk"))) {
        const void *k = CFSTR("PrimaryInterface"), *v = CFSTR("en0");
        int g = CFStringHasPrefix(key, CFSTR("State:/Network/Global/"));
        if (cl_net_log()) fprintf(stderr, "[net] AppleTalk of the %s: on\n", g ? "Mac" : "interface");
        return CFDictionaryCreate(
            0, &k, &v, g ? 1 : 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }
    return SCDynamicStoreCopyValue(st, key);
}
DYLD_INTERPOSE(cl_SCDynamicStoreCopyValue, SCDynamicStoreCopyValue)

static int cl_close(int s) {
    if (CL_NET(s)) cl_net_is[s] = 0;
    return close(s);
}
DYLD_INTERPOSE(cl_close, close)
extern OSStatus AESendWithMach(long, long, long, long, long, long, long, long);

/* PSNs in incoming events (the sender's), as TBE and Mac OS 9 know them */
static OSErr cl_AEGetAttributePtr(
    const AppleEvent *ae, AEKeyword k, DescType want, DescType *got, void *p, Size max, Size *sz) {
    DescType t = 0;
    OSErr e = AEGetAttributePtr(ae, k, want, &t, p, max, sz);
    if (got) *got = t;
    if (!e && k == keyReturnIDAttr && p && max >= 4) cl_whole_return_id(ae, p);
    if (!e && t == typeProcessSerialNumber && p && max >= 8) cl_psn_out((long)p);
    return e;
}
DYLD_INTERPOSE(cl_AEGetAttributePtr, AEGetAttributePtr)

static OSStatus cl_AESendWithMach(long a, long b, long c, long d, long e, long f, long g, long h) {
    if (cl_ae_log()) {
        char dd[160];
        cl_ae_desc((const AppleEvent *)a, dd, sizeof dd);
        fprintf(stderr, "[ae] AESendWithMach(%s)\n", dd);
    }
    if (cl_is_session_event((const AppleEvent *)a)) return errAEEventNotHandled;
    if (cl_finder_quits_host((const AppleEvent *)a)) return noErr;
    return AESendWithMach(a, b, c, d, e, f, g, h);
}
DYLD_INTERPOSE(cl_AESendWithMach, AESendWithMach)

static int cl_no_altivec(void) {
    static int off = -1;
    if (off < 0) {
        const char *v = cfg_get("CLASSIC_NO_ALTIVEC");
        off = v ? atoi(v) : 0;
        if (dlsym(RTLD_DEFAULT, "classic_picture_diff") && getenv("CLASSIC_G4") && atoi(getenv("CLASSIC_G4"))) off = 0;
    }
    return off;
}

/* Experiment / workaround: hide AltiVec from Mac OS 9 (CLASSIC_NO_ALTIVEC=1): TBE builds Mac OS 9's device tree
   from the host's; drop the cpu "altivec" property. */
static CFTypeRef cl_IORegistryEntryCreateCFProperty(
    io_registry_entry_t e, CFStringRef key, CFAllocatorRef al, IOOptionBits o) {
    int off = cl_no_altivec();
    if (cfg_get("CLASSIC_IOREG_LOG") && key) {
        char k[64] = "";
        CFStringGetCString(key, k, sizeof k, kCFStringEncodingUTF8);
        fprintf(stderr, "[ioreg] property %s\n", k);
    }
    if (off >= 2 && key && CFStringCompare(key, CFSTR("cpu-version"), 0) == kCFCompareEqualTo) {
        /* NO_ALTIVEC=2: also present the CPU as a 750 (G3), so Mac OS 9 cannot infer AltiVec from the PVR */
        UInt8 g3[4] = {0x00, 0x08, 0x83, 0x11};
        fprintf(stderr, "[classic] presenting cpu-version 0x00088311 (750) to Mac OS 9\n");
        return CFDataCreate(al, g3, 4);
    }
    if (off && key && CFStringCompare(key, CFSTR("altivec"), 0) == kCFCompareEqualTo) {
        fprintf(stderr, "[classic] hiding the cpu altivec property from Mac OS 9\n");
        return NULL;
    }
    return IORegistryEntryCreateCFProperty(e, key, al, o);
}
DYLD_INTERPOSE(cl_IORegistryEntryCreateCFProperty, IORegistryEntryCreateCFProperty)

static kern_return_t cl_IORegistryEntryCreateCFProperties(
    io_registry_entry_t e, CFMutableDictionaryRef *p, CFAllocatorRef al, IOOptionBits o) {
    kern_return_t r = IORegistryEntryCreateCFProperties(e, p, al, o);
    if (r == KERN_SUCCESS && p && *p && cl_no_altivec() && CFDictionaryContainsKey(*p, CFSTR("altivec"))) {
        CFDictionaryRemoveValue(*p, CFSTR("altivec"));
        fprintf(stderr, "[classic] removed altivec from a properties dictionary\n");
    }
    return r;
}
DYLD_INTERPOSE(cl_IORegistryEntryCreateCFProperties, IORegistryEntryCreateCFProperties)

static OSErr cl_Gestalt(OSType sel, SInt32 *resp) {
    OSErr r = Gestalt(sel, resp);
    if (r == noErr && resp && cl_no_altivec() && (sel == 'ppcf' || sel == 'cpuf')) {
        if (*resp & (1 << 4))
            fprintf(stderr, "[classic] Gestalt('%.4s') %lx: vector bit cleared\n", (char *)&sel, (long)*resp);
        *resp &= ~(1 << 4);
    }
    return r;
}
DYLD_INTERPOSE(cl_Gestalt, Gestalt)

static int cl_sysctl(int *name, u_int nl, void *old, size_t *oldl, void *nw, size_t nwl) {
    int r = sysctl(name, nl, old, oldl, nw, nwl);
    if (r == 0 && nl >= 2 && name[0] == CTL_HW && name[1] == HW_VECTORUNIT && old && cl_no_altivec()) {
        fprintf(stderr, "[classic] sysctl hw.vectorunit -> 0\n");
        *(int *)old = 0;
    }
    return r;
}
DYLD_INTERPOSE(cl_sysctl, sysctl)
/* ---- PIL table (0x5e082dc0..0x5e082e5c): host drawing helpers Mac OS 9's QuickDraw calls. CLASSIC_PIL_LOG=n
   counts every call and logs the first n calls of each entry; counts print every 3 s while non-zero. ---- */
#define PIL_BASE 0x5e082dc0UL
#define PIL_N 40
static bal_fn pil_orig[PIL_N];
static volatile int pil_cnt[PIL_N];
static int pil_lim;
#define PILT(i)                                                                                                       \
    static long pil_t##i(long a, long b, long c, long d, long e, long f, long g, long h) {                            \
        long r = pil_orig[i](a, b, c, d, e, f, g, h);                                                                 \
        if (++pil_cnt[i] <= pil_lim)                                                                                  \
            fprintf(stderr, "[pil] #%d (0x%lx)(%lx, %lx, %lx, %lx, %lx, %lx) = %lx\n", i, (unsigned long)pil_orig[i], \
                a, b, c, d, e, f, r);                                                                                 \
        return r;                                                                                                     \
    }
PILT(0)
PILT(1)
PILT(2)
PILT(3)
PILT(4)
PILT(5)
PILT(6)
PILT(7)
PILT(8)
PILT(9)
PILT(10)
PILT(11)
PILT(12)
PILT(13)
PILT(14)
PILT(15)
PILT(16)
PILT(17)
PILT(18)
PILT(19)
PILT(20)
PILT(21)
PILT(22)
PILT(23)
PILT(24)
PILT(25)
PILT(26)
PILT(27)
PILT(28)
PILT(29)
PILT(30)
PILT(31)
PILT(32)
PILT(33)
PILT(34)
PILT(35)
PILT(36)
PILT(37)
PILT(38)
PILT(39)
static void *pil_tramp[PIL_N] = {pil_t0, pil_t1, pil_t2, pil_t3, pil_t4, pil_t5, pil_t6, pil_t7, pil_t8, pil_t9,
    pil_t10, pil_t11, pil_t12, pil_t13, pil_t14, pil_t15, pil_t16, pil_t17, pil_t18, pil_t19, pil_t20, pil_t21, pil_t22,
    pil_t23, pil_t24, pil_t25, pil_t26, pil_t27, pil_t28, pil_t29, pil_t30, pil_t31, pil_t32, pil_t33, pil_t34, pil_t35,
    pil_t36, pil_t37, pil_t38, pil_t39};

static void *pil_stats_thread(void *x) {
    int last[PIL_N] = {0};
    for (;;) {
        int i, any = 0;
        char buf[1024];
        int o = 0;
        sleep(3);
        for (i = 0; i < PIL_N; i++)
            if (pil_cnt[i] != last[i]) {
                o += snprintf(buf + o, sizeof buf - o, " #%d:%d", i, pil_cnt[i] - last[i]);
                last[i] = pil_cnt[i];
                any = 1;
            }
        if (any) fprintf(stderr, "[pil sum]%s\n", buf);
    }
    return x;
}

/* PIL #28 (0x5e0604ac) opens the display's IOFramebuffer CFPlugIn; with it, Mac OS 9's QuickDraw sends fills
   (PIL #25, 0x5e060868) to the real framebuffer instead of drawing them into Classic's buffer. On 10.4 TBE never
   gets there; on 10.5 it does, and every fill (erase, theme backgrounds, title-bar stripes, highlight) is lost.
   Refuse the open (CLASSIC_NO_FB_ACCEL, default on 10.5) so Mac OS 9 draws fills in software. */
static long pil_no_fb_open(long a, long b, long c, long d, long e, long f, long g, long h) {
    static int n;
    if (n++ < 3)
        fprintf(stderr, "[classic] refused the IOFramebuffer plug-in for display %lx (fills stay in software)\n", a);
    return -1;
}

static int cl_is_105(void);

static void classic_fix_pil(void) {
    const char *v = cfg_get("CLASSIC_NO_FB_ACCEL");
    bal_fn *p = (bal_fn *)(PIL_BASE + 4 * 28);
    if (!(v ? atoi(v) : cl_own_gfx())) return;
    if ((unsigned long)*p != 0x5e0604acUL) {
        fprintf(stderr, "[classic] PIL #28 = 0x%lx, not patched\n", (unsigned long)*p);
        return;
    }
    *p = (bal_fn)pil_no_fb_open;
}

static void classic_trace_pil(void) {
    const char *v = cfg_get("CLASSIC_PIL_LOG");
    int i;
    pthread_t t;
    classic_fix_pil();
    if (!v) return;
    pil_lim = atoi(v);
    for (i = 0; i < PIL_N; i++) {
        bal_fn *p = (bal_fn *)(PIL_BASE + 4 * i);
        pil_orig[i] = *p;
        *p = (bal_fn)pil_tramp[i];
    }
    pthread_create(&t, 0, pil_stats_thread, 0);
    fprintf(stderr, "[classic] tracing the PIL table (%d entries)\n", PIL_N);
}

static bal_fn o_icseed, o_icstart;

static long h_icseed(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_icseed(a, b, c, d, e, f, g, h);
    {
        const char *v = cfg_get("CLASSIC_IC_SEED_ADD");
        if (r == 0 && b && v) *(long *)b += strtol(v, 0, 0);
    }
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICGetSeed(%lx) = %ld seed %ld\n", a, r, b ? *(long *)b : -1);
    {
        static int once;
        const char *w = cfg_get("CLASSIC_IC_WINDOW");
        if (w && !once++) bal_window = atoi(w);
    }
    return r;
}

static long h_icstart(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r;
    const char *v = cfg_get("CLASSIC_IC_FAIL");
    if (v && atoi(v)) {
        if (a) *(long *)a = 0;
        fprintf(stderr, "[ic] ICStart('%.4s') refused (%d)\n", (char *)&b, atoi(v));
        return -atoi(v);
    }
    r = o_icstart(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICStart('%.4s') = %ld inst %lx\n", (char *)&b, r, a ? *(long *)a : 0);
    return r;
}

/* every other BAL Internet Config call, logged with CLASSIC_IC_LOG */
static bal_fn o_ICStop;

static long h_ICStop(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICStop(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICStop(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetVersion;

static long h_ICGetVersion(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetVersion(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICGetVersion(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetConfigName;

static long h_ICGetConfigName(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetConfigName(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICGetConfigName(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetPerm;

static long h_ICGetPerm(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetPerm(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICGetPerm(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICBegin;

static long h_ICBegin(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICBegin(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICBegin(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetPref;

static long h_ICGetPref(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetPref(a, b, c, d, e, f, g, h);
    /* 10.5 answers icPrefDataErr for some preferences it doesn't have (e.g. "646F6777*WebUnderlineLinks"); 10.4 says
       "not found", and Mac OS 9 programs then use their default. The Internet control panel gave up with "error -668".
     */
    if (r == -668) {
        static int nw;
        if (nw++ < 10)
            fprintf(stderr, "[ic] preference '%.*s': -668 -> not found\n", b ? *(unsigned char *)b : 0,
                b ? (char *)b + 1 : "");
        r = -666;
    }
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICGetPref(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICCountPref;

static long h_ICCountPref(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICCountPref(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICCountPref(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetIndPref;

static long h_ICGetIndPref(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetIndPref(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICGetIndPref(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICEnd;

static long h_ICEnd(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICEnd(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG")) fprintf(stderr, "[ic] ICEnd(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICGetDefaultPref;

static long h_ICGetDefaultPref(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICGetDefaultPref(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICGetDefaultPref(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICMapFilename;

static long h_ICMapFilename(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICMapFilename(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICMapFilename(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICMapTypeCreator;

static long h_ICMapTypeCreator(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICMapTypeCreator(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICMapTypeCreator(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static bal_fn o_ICParseURL;

static long h_ICParseURL(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_ICParseURL(a, b, c, d, e, f, g, h);
    if (cfg_get("CLASSIC_IC_LOG"))
        fprintf(stderr, "[ic] ICParseURL(%lx, %lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, e, r);
    return r;
}

static void classic_hook_ic_all(void) {
    hook_slot(0x5e083328, 0x5e03bb08, h_ICStop, &o_ICStop, "BALICStop");
    hook_slot(0x5e08332c, 0x5e03bb0c, h_ICGetVersion, &o_ICGetVersion, "BALICGetVersion");
    hook_slot(0x5e083330, 0x5e03bb10, h_ICGetConfigName, &o_ICGetConfigName, "BALICGetConfigName");
    hook_slot(0x5e083338, 0x5e03bb1c, h_ICGetPerm, &o_ICGetPerm, "BALICGetPerm");
    hook_slot(0x5e08333c, 0x5e03bb20, h_ICBegin, &o_ICBegin, "BALICBegin");
    hook_slot(0x5e083340, 0x5e03bb28, h_ICGetPref, &o_ICGetPref, "BALICGetPref");
    hook_slot(0x5e083348, 0x5e03bb30, h_ICCountPref, &o_ICCountPref, "BALICCountPref");
    hook_slot(0x5e08334c, 0x5e03bb34, h_ICGetIndPref, &o_ICGetIndPref, "BALICGetIndPref");
    hook_slot(0x5e083354, 0x5e03bb3c, h_ICEnd, &o_ICEnd, "BALICEnd");
    hook_slot(0x5e083358, 0x5e03bb40, h_ICGetDefaultPref, &o_ICGetDefaultPref, "BALICGetDefaultPref");
    hook_slot(0x5e083370, 0x5e03bcb4, h_ICMapFilename, &o_ICMapFilename, "BALICMapFilename");
    hook_slot(0x5e083374, 0x5e03bcb8, h_ICMapTypeCreator, &o_ICMapTypeCreator, "BALICMapTypeCreator");
    hook_slot(0x5e083364, 0x5e03bba8, h_ICParseURL, &o_ICParseURL, "BALICParseURL");
}

/* Mac OS 9's mouse driver (BlueBoxMouse) reads the mouse through these; logged with CLASSIC_MOUSE_LOG=N */
static bal_fn o_mdget, o_mmove;

static int cl_mlog(void) {
    static int v = -1;
    if (v < 0) {
        const char *c = cfg_get("CLASSIC_MOUSE_LOG");
        v = c ? atoi(c) : 0;
    }
    return v;
}

static long h_mdget(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_mdget(a, b, c, d, e, f, g, h);
    static int n;
    if (cl_mlog() && n++ < cl_mlog()) {
        fprintf(stderr, "[mouse] BALMouseDataGet(%lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, r);
        if (a > 0x1000) dump_mem("mouse data a", a, 32);
        if (b > 0x1000) dump_mem("mouse data b", b, 32);
    }
    return r;
}

static long h_mmove(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r = o_mmove(a, b, c, d, e, f, g, h);
    static int n;
    if (cl_mlog() && n++ < cl_mlog()) fprintf(stderr, "[mouse] BALMouseMoveCheck(%lx, %lx, %lx) = %ld\n", a, b, c, r);
    return r;
}

/* how a job gets out: LaserWriter 8 opens it, as a TEXT file, with the printer's own little application in
 * ~/Library/Printers */
static void cl_printer_proxy(Collection c, PMPrinter pr) {
    CFURLRef (*make)(PMPrinter, long, long) =
        (CFURLRef (*)(PMPrinter, long, long))dlsym(RTLD_DEFAULT, "PJCPrinterProxyCreateURL");
    CFURLRef u, x = NULL;
    CFBundleRef b;
    FSRef r;
    AliasHandle a = NULL;
    static unsigned char d[0x410];
    long all = -1;
    char no = 0;
    CFStringRef t;
    const char *paper = getenv("CLASSIC_PAPER");
    /* Classic Paper, below */
    if (!pr)
        x = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)paper, strlen(paper), false);
    else if (!make || !(u = make(pr, 0, 1))) {
        fprintf(stderr, "[print] no application for this printer\n");
        return;
    } else {
        if ((b = CFBundleCreate(NULL, u))) {
            x = CFBundleCopyExecutableURL(b);
            CFRelease(b);
        }
        CFRelease(u);
    }
    if (!x) return;
    u = CFURLCopyAbsoluteURL(x);
    CFRelease(x);
    t = CFURLGetString(u);
    memset(d, 0, sizeof d);
    memcpy(d, "prxy\004TEXT", 9);
    CFStringGetPascalString(t, d + 0x304, 0x100, kCFStringEncodingUTF8);
    AddCollectionItem(c, 'pslv', 1, 4, &all);
    AddCollectionItem(c, 'bnok', 1, 1, &no);
    AddCollectionItem(c, 'jobt', 1, 1, &no);
    AddCollectionItem(c, 'CsDs', 1, sizeof d, d);
    if (CFURLGetFSRef(u, &r) && !FSNewAliasMinimal(&r, &a) && a) {
        HLock((Handle)a);
        AddCollectionItem(c, 'TGap', 1, GetHandleSize((Handle)a), *a);
        DisposeHandle((Handle)a);
    }
    CFRelease(u);
}

/* PrintCore (and we) put the printers into "Printing Prefs", "LaserWriter 8 Prefs". In another language those have
   other names, which are in PrintingLib and LaserWriter 8, and that LaserWriter 8 doesn't look into the English ones:
   give it the records, too. */
static int cl_res_name(FSRef *ext, const char *file, short id, char *out, size_t n) {
    char p[1024];
    FSRef r;
    SInt64 size;
    short f;
    UInt32 len = 0;
    unsigned char *b;
    CFStringRef c;
    int ok = 0;
    if (FSRefMakePath(ext, (UInt8 *)p, sizeof p)) return 0;
    strlcat(p, "/", sizeof p);
    strlcat(p, file, sizeof p);
    if (FSPathMakeRef((UInt8 *)p, &r, 0) || (f = cl_open_rsrc(&r, &size)) == -1) return 0;
    if ((b = cl_rsrc(f, size, 'STR ', id, &len))) {
        if (len > 1 && b[0] && b[0] < len && (c = CFStringCreateWithBytes(0, b + 1, b[0], cl_os9_enc, false))) {
            ok = CFStringGetFileSystemRepresentation(c, out, n) && !strchr(out, '/');
            CFRelease(c);
        }
        free(b);
    }
    FSCloseFork(f);
    return ok;
}

/* In a Mac OS 9 of another language the printing folder and LaserWriter 8's preferences have other names: copies
   the printers we have set up under the English names into those files. */
static void cl_own_print_prefs(void) {
    static const OSType PINF = 'pinf';
    char pref[1024], en[1200], own[1200], d[256], n[256], *leaf;
    FSRef x, a, b;
    short fa, fb, i, save = CurResFile();
    int done = 0;
    OSErr e = 0;
    HFSUniStr255 u, rf;
    CFStringRef c;
    if (vf_FSFindFolder((short)0x8006, kExtensionFolderType, 0, &x) ||
        !cl_res_name(&x, "PrintingLib", -8177, d, sizeof d) || !cl_res_name(&x, "LaserWriter 8", -8185, n, sizeof n))
        return;
    if ((!strcmp(d, "Printing Prefs") && !strcmp(n, "LaserWriter 8 Prefs")) ||
        vf_FSFindFolder((short)0x8006, kPreferencesFolderType, 0, &x) || FSRefMakePath(&x, (UInt8 *)pref, sizeof pref))
        return;
    snprintf(en, sizeof en, "%s/Printing Prefs/LaserWriter 8 Prefs", pref);
    if (FSPathMakeRef((UInt8 *)en, &a, 0)) return;
    snprintf(own, sizeof own, "%s/%s", pref, d);
    if (access(own, F_OK)) mkdir(own, 0775);
    leaf = own + strlen(own);
    snprintf(leaf, sizeof own - (leaf - own), "/%s", n);
    FSGetResourceForkName(&rf);
    if (FSPathMakeRef((UInt8 *)own, &b, 0)) {
        FSCatalogInfo ci;
        FSRef dir;
        memset(&ci, 0, sizeof ci);
        ((FileInfo *)ci.finderInfo)->fileType = 'pref';
        ((FileInfo *)ci.finderInfo)->fileCreator = 'vgrd';
        *leaf = 0;
        if (FSPathMakeRef((UInt8 *)own, &dir, 0) || !(c = CFStringCreateWithFileSystemRepresentation(0, n))) return;
        u.length = CFStringGetLength(c);
        CFStringGetCharacters(c, CFRangeMake(0, u.length), u.unicode);
        CFRelease(c);
        if ((e = FSCreateResourceFile(
                 &dir, u.length, u.unicode, kFSCatInfoFinderInfo, &ci, rf.length, rf.unicode, &b, 0))) {
            fprintf(stderr, "[print] LaserWriter 8's own preferences: %d\n", e);
            return;
        }
    }
    if ((fa = FSOpenResFile(&a, fsRdPerm)) == -1) return;
    if ((fb = FSOpenResFile(&b, fsRdWrPerm)) != -1) {
        /* the first is the version: without it LaserWriter 8 starts the file again */
        static const OSType kinds[] = {'PRVR', 'ppds', 'pinf'};
        int k;
        for (k = 0; k < 3; k++)
            for (UseResFile(fa), i = 1; i <= Count1Resources(kinds[k]); i++, UseResFile(fa)) {
                Handle h = Get1IndResource(kinds[k], i), o;
                short id;
                ResType t;
                Str255 name;
                if (!h) continue;
                GetResInfo(h, &id, &t, name);
                DetachResource(h);
                UseResFile(fb);
                if (k < 2) {
                    if (Count1Resources(t))
                        DisposeHandle(h);
                    else {
                        AddResource(h, t, id, name);
                        WriteResource(h);
                    }
                    continue;
                }
                if ((o = Get1NamedResource(PINF, name))) {
                    long z = GetHandleSize(h);
                    SetHandleSize(o, z);
                    if (!MemError()) {
                        memcpy(*o, *h, z);
                        ChangedResource(o);
                        WriteResource(o);
                        done++;
                    }
                    DisposeHandle(h);
                } else {
                    AddResource(h, PINF, Unique1ID(PINF), name);
                    WriteResource(h);
                    done++;
                }
            }
        e = ResError();
        CloseResFile(fb);
    } else
        e = ResError();
    CloseResFile(fa);
    UseResFile(save);
    fprintf(stderr, "[print] %d printer(s) in LaserWriter 8's preferences in Mac OS 9's language (%d)\n", done, e);
}

/* The chosen driver, in the System file. A new System Folder may have none until someone opens the Chooser: "Please use
 * the Chooser to select a printer". */
static void cl_choose_driver(void) {
    static const OSType ALIS = 'alis';
    short vref, file, save = CurResFile();
    long dir;
    FSSpec lw;
    FSRef sp;
    Handle h;
    AliasHandle al = NULL;
    OSErr e = 0;
    char sys[1024];
    classic_sysfolder_path(sys, sizeof sys);
    if (cl_nfolder_names < 0) cl_read_nfd(sys);
    if (vf_FindFolder((short)0x8006, kExtensionFolderType, 0, &vref, &dir) ||
        FSMakeFSSpec(vref, dir, (unsigned char *)"\015LaserWriter 8", &lw))
        return;
    if (!cl_system_file(sys, &sp) || (file = FSOpenResFile(&sp, fsRdWrPerm)) == -1) return;
    if (!Get1Resource('STR ', -8192) && (h = NewHandle(14))) {
        memcpy(*h, "\015LaserWriter 8", 14);
        AddResource(h, 'STR ', -8192, (unsigned char *)"\0");
        WriteResource(h);
        e = ResError();
        if (!e && !Get1Resource(ALIS, -8192) && !NewAlias(NULL, &lw, &al) && al) {
            AddResource((Handle)al, ALIS, -8192, (unsigned char *)"\0");
            WriteResource((Handle)al);
            e = ResError();
        }
        fprintf(stderr, "[print] LaserWriter 8 is the chosen printer driver now (%d)\n", e);
    }
    CloseResFile(file);
    UseResFile(save);
}

/* after a printer was added, on an Intel Mac */
__attribute__((visibility("default"))) void classic_choose_driver(void) {
    cl_choose_driver();
    cl_own_print_prefs();
}

/* PowerPC Macs: PrintCore adds it. Mac OS 9 has its System file open by then, so the driver was chosen as Classic
 * started. */
static long cl_CPLAddPrinterToClassic(long a, long b, long c, long d) {
    static long (*o)(long, long, long, long);
    long r;
    if (!o) o = (long (*)(long, long, long, long))dlsym(RTLD_DEFAULT, "CPLAddPrinterToClassic");
    r = o ? o(a, b, c, d) : -1;
    if (o && !r) cl_own_print_prefs();
    return r;
}
__attribute__((used)) static struct cl_rebind _rb_cpladd
    __attribute__((section("__DATA,__cl_rebind"))) = {"_CPLAddPrinterToClassic", (void *)&cl_CPLAddPrinterToClassic};

/* ---- the printers of Mac OS X in Mac OS 9's LaserWriter 8 ----
   For each printer, TBE calls CPLAddPrinterToClassic of PrintCore, which 10.6 no longer has. This does the same
   (after 10.5's): the printer becomes a record in "LaserWriter 8 Prefs" and the chosen one of LaserWriter 8. The record
   is a flattened collection with the CUPS queue, the PPD file and the "PAPA", LaserWriter 8's address of a printer:
   name, type and zone, here the special zone =Cst, whose jobs go to Mac OS X. rhost.dylib calls this. */
/* Classic Paper's PPD, where Mac OS 9 has those: the one in Behistun Subsystem for Classic.app is on a disk that it may
 * not see */
static void cl_paper_ppd(char *to, size_t n) {
    char from[1024], *q;
    FSRef r;
    int i, o;
    ssize_t got;
    char b[8192];
    snprintf(from, sizeof from, "%s", getenv("CLASSIC_PAPER"));
    if (!(q = strstr(from, "/MacOS/"))) return;
    snprintf(q, sizeof from - (q - from), "/Resources/Classic Paper.ppd");
    if (vf_FSFindFolder((short)0x8006, kExtensionFolderType, 0, &r) || FSRefMakePath(&r, (UInt8 *)to, n)) return;
    strlcat(to, "/Printer Descriptions", n);
    mkdir(to, 0775);
    strlcat(to, "/Classic Paper", n);
    if ((i = open(from, O_RDONLY)) < 0) return;
    if ((o = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0664)) >= 0) {
        while ((got = read(i, b, sizeof b)) > 0) {
            char *c = b;
            while ((c = memchr(c, '\n', b + got - c))) *c++ = '\r';
            write(o, b, got);
        }
        close(o);
        if (!FSPathMakeRef((UInt8 *)to, &r, NULL)) {
            FSCatalogInfo ci;
            memset(&ci, 0, sizeof ci);
            ((FileInfo *)ci.finderInfo)->fileType = 'TEXT';
            ((FileInfo *)ci.finderInfo)->fileCreator = 'vgrd';
            FSSetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci);
        }
    }
    close(i);
}

static void cl_pcat(unsigned char *d, const unsigned char *a, int max) {
    int n = a[0];
    if (d[0] + n > max) n = max - d[0];
    memcpy(d + 1 + d[0], a + 1, n);
    d[0] += n;
}

/* Sets up a printer of this Mac in Mac OS 9 for LaserWriter 8: its name, its queue as a "=Cst" address, and its
   description file. id: the printer, or NULL for "Classic Paper", which makes PDF files. 0 or an error. */
__attribute__((visibility("default"))) long classic_add_printer(CFStringRef id) {
    static const unsigned char tags[] = {'T', 'A', 'G', 'S', 0, 2, 0, 2, 'T', 'Y', 'P', 'E', 0, 4, '=', 'C', 's', 't'};
    static const OSType PINF = 'pinf', PAPA = 'PAPA';
    unsigned char papa[0x400], name[256] = "", key[256] = "\0";
    char queue[256], path[512];
    short vref, file = -1, save = CurResFile();
    long dir;
    OSErr e;
    FSRef ref;
    FSSpec sp;
    Collection c;
    Handle h;
    PMPrinter pr;
    int n;

    struct {
        short a;
        unsigned char one, x, two, y;
        FSSpec ppd;
    } __attribute__((packed)) ppd;

    char ppdbuf[0x4c];
    if (cl_nfolder_names < 0) {
        classic_sysfolder_path(path, sizeof path);
        cl_read_nfd(path);
    }
    if (!CFStringGetCString(id ? id : CFSTR("Classic_Paper"), queue, sizeof queue, kCFStringEncodingUTF8)) return -1;
    if (!(pr = id ? PMPrinterCreateFromPrinterID(id) : NULL) && id) return -1;
    /* 31 characters Mac OS 9 has */
    {
        CFStringRef nm = pr ? PMPrinterGetName(pr) : CFSTR("Classic Paper");
        CFMutableStringRef m = CFStringCreateMutableCopy(NULL, 0, nm ? nm : id);
        if (CFStringGetLength(m) > 31) CFStringDelete(m, CFRangeMake(31, CFStringGetLength(m) - 31));
        CFStringFindAndReplace(m, CFSTR(":"), CFSTR("-"), CFRangeMake(0, CFStringGetLength(m)), 0);
        {
            CFDataRef d = CFStringCreateExternalRepresentation(NULL, m, cl_os9_enc, '?');
            n = d ? CFDataGetLength(d) : 0;
            if (n > 31) n = 31;
            name[0] = n;
            if (d) {
                memcpy(name + 1, CFDataGetBytePtr(d), n);
                CFRelease(d);
            }
        }
        CFRelease(m);
    }
    if (!name[0]) return -1;
    memset(papa, 0, sizeof papa);
    memcpy(papa, name, name[0] + 1);
    n = name[0] + 1;
    memcpy(papa + n, "\013LaserWriter\004=Cst", 17);
    n += 17;
    memcpy(papa + 0x68, tags, sizeof tags);
    cl_pcat(key, name, 98);
    cl_pcat(key, (const unsigned char *)"\022:LaserWriter:=Cst", 98);
    key[0] = name[0] + 17;
    memset(ppdbuf, 0, sizeof ppdbuf);
    snprintf(path, sizeof path, "/private/etc/cups/ppd/%s.ppd", queue);
    if (!pr) cl_paper_ppd(path, sizeof path);
    if ((e = FSPathMakeRef((UInt8 *)path, &ref, NULL)) ||
        (e = FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, &sp, NULL))) {
        fprintf(stderr, "[print] %s has no PPD (%d)\n", queue, e);
        return e;
    }
    if (!pr) sp.vRefNum = -1; /* on Mac OS 9's own disk, which it calls that */
    memset(&ppd, 0, sizeof ppd);
    ppd.a = sp.vRefNum;
    ppd.one = ppd.two = 1;
    ppd.ppd = sp;
    memcpy(ppdbuf, &ppd, sizeof ppd < sizeof ppdbuf ? sizeof ppd : sizeof ppdbuf);
    if ((e = vf_FindFolder((short)0x8006, kPreferencesFolderType, 1, &vref, &dir))) {
        fprintf(stderr, "[print] Mac OS 9's Preferences: %d\n", e);
        return e;
    }
    {
        CInfoPBRec pb;
        Str255 nm = "\016Printing Prefs";
        long d2 = 0;
        memset(&pb, 0, sizeof pb);
        pb.dirInfo.ioNamePtr = nm;
        pb.dirInfo.ioVRefNum = vref;
        pb.dirInfo.ioDrDirID = dir;
        if ((e = PBGetCatInfoSync(&pb)) == noErr)
            d2 = pb.dirInfo.ioDrDirID;
        else
            e = DirCreate(vref, dir, (unsigned char *)"\016Printing Prefs", &d2);
        if (e) {
            fprintf(stderr, "[print] Printing Prefs: %d\n", e);
            return e;
        }
        dir = d2;
    }
    if ((e = FSMakeFSSpec(vref, dir, (unsigned char *)"\023LaserWriter 8 Prefs", &sp)) == fnfErr) {
        FSpCreateResFile(&sp, 'vgrd', 'pref', smSystemScript);
        e = ResError();
    }
    if (e || (file = FSpOpenResFile(&sp, fsRdWrPerm)) == -1) {
        e = e ? e : ResError();
        fprintf(stderr, "[print] LaserWriter 8 Prefs: %d\n", e);
        return e;
    }
    c = NewCollection();
    cl_printer_proxy(c, pr);
    if (pr) PMRelease(pr);
    AddCollectionItem(c, 'QNTG', 1, strlen(queue), queue);
    AddCollectionItem(c, 'ppd ', 1, sizeof ppdbuf, ppdbuf);
    AddCollectionItem(c, 'papa', 2, sizeof papa, papa);
    AddCollectionItem(c, 'papa', 1, n, papa);
    if (!(h = Get1NamedResource(PINF, key))) {
        h = NewHandle(0);
        AddResource(h, PINF, Unique1ID(PINF), key);
    }
    FlattenCollectionToHdl(c, h);
    ChangedResource(h);
    WriteResource(h);
    e = ResError();
    DisposeCollection(c);
    CloseResFile(file);
    /* the chosen printer: in LaserWriter 8 itself */
    if (!vf_FindFolder((short)0x8006, kExtensionFolderType, 0, &vref, &dir) &&
        !FSMakeFSSpec(vref, dir, (unsigned char *)"\015LaserWriter 8", &sp) &&
        (file = FSpOpenResFile(&sp, fsRdWrPerm)) != -1) {
        if ((h = Get1Resource(PAPA, -8192))) {
            long z = GetHandleSize(h);
            memset(*h, 0, z);
            memcpy(*h, papa, z < 0x400 ? z : 0x400);
            ChangedResource(h);
            WriteResource(h);
        }
        if ((h = Get1Resource('STR ', -4090)) && GetHandleSize(h) >= 5) {
            memcpy(*h, "\004=Cst", 5);
            ChangedResource(h);
            WriteResource(h);
        }
        CloseResFile(file);
    }
    UseResFile(save);
    fprintf(stderr, "[print] Mac OS 9 has the printer \"%.*s\" (%s): %d\n", name[0], name + 1, queue, e);
    return e;
}

/* Under Behistun (CLASSIC_PAPER: the program in Behistun Subsystem for Classic.app). Today's macOS takes no PostScript
   for most printers, and that is all LaserWriter 8 makes. So Mac OS 9 has one printer, Classic Paper, for which macOS
   needs none: its jobs go to "Classic -print", which makes a PDF and shows it in Preview, and there it can be printed
   on any printer of the Mac. In place of TBE's walk through the printers of Mac OS X: */
static long cl_add_paper(void) {
    long e = classic_add_printer(NULL);
    classic_choose_driver();
    return e;
}

/* LaserWriter 8 opens the job with "the printer's application" (cl_CPSPBLaunchApplication) */
int cl_paper_job(const char *app, unsigned long *b) {
    const char *paper = getenv("CLASSIC_PAPER");
    AppleEvent ae = {typeNull, 0};
    FSRef r;
    AEKeyword k;
    DescType t;
    Size n;
    AEDescList l = {typeNull, 0};
    char job[1024];
    OSStatus e;
    pid_t pid;
    if (!paper || !app || strcmp(app, paper) || (unsigned long)b < 0x1000 || !(b[0] & 2) || b[3] != 'aevt' ||
        AEUnflattenDesc((Ptr)b[1], &ae))
        return 0;
    if (!(e = AEGetParamDesc(&ae, keyDirectObject, typeAEList, &l)) &&
        !(e = AEGetNthPtr(&l, 1, typeFSRef, &k, &t, &r, sizeof r, &n)) &&
        !(e = FSRefMakePath(&r, (UInt8 *)job, sizeof job))) {
        /* (twice: nobody has to wait for it) */
        if (!(pid = fork())) {
            if (!fork()) execl(paper, paper, "-print", job, NULL);
            _exit(0);
        }
        if (pid > 0) waitpid(pid, NULL, 0);
    }
    fprintf(stderr, "[print] a job of Mac OS 9 for Classic Paper (%ld)\n", (long)e);
    AEDisposeDesc(&l);
    AEDisposeDesc(&ae);
    return 1;
}

/* ---- finished File Manager calls on their way back to Mac OS 9 ----
   TBE carries out Mac OS 9's File Manager calls in a thread of its own. That thread puts each finished asynchronous
   call in a list and raises an interrupt; Mac OS 9 takes one call out of the list for each interrupt and gives the
   list's element back in a second list. Neither list is locked: Mac OS 9 only turns its interrupts off, which was
   enough while one processor ran both. With two, both may change a list at the same moment; the finished call is lost,
   and Mac OS 9's File Manager waits for ever. So the elements come from a ring of our own (the list of free ones is
   ignored), and Mac OS 9's list never holds more than one: only we change it when it is empty, only Mac OS 9 when it is
   not. The rest waits here. */
/* TBE's element (12 bytes), and ours */
typedef struct cl_fse {
    struct cl_fse *volatile next;
    long result;
    void *pb;
    struct cl_fse *mine;
} cl_fse;

typedef struct {
    long interrupt, port;
    cl_fse *volatile done;
    cl_fse *volatile spare;
} cl_fsq;

static pthread_mutex_t cl_fs_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cl_fs_cv = PTHREAD_COND_INITIALIZER;
static cl_fse *cl_fs_first, *cl_fs_last;
static cl_fsq *cl_fs_q;
static volatile unsigned long cl_fs_count;

static unsigned long cl_files_ext(void) {
    return cl_fs_count;
}

#define CL_FS_SIGNAL(q) ((void (*)(long))0x5e0113e0)((q)->interrupt)

static cl_fse *cl_fs_element(cl_fsq *q) {
    /* one thread calls this */
    static cl_fse *ring;
    static int n;
    cl_fse *e;
    /* not static: the Classic subsystem's processor for Intel Macs sees a page's copy from before the first change */
    if (!ring) {
        ring = malloc(2048 * sizeof *ring);
        if (!ring) return NULL;
        memset(ring, 0, 2048 * sizeof *ring);
    }
    e = &ring[n++ & 2047];
    e->next = NULL;
    return e;
}

static void *cl_fs_feeder(void *a) {
    int waits = 0;
    pthread_mutex_lock(&cl_fs_mu);
    for (;;) {
        cl_fsq *q = cl_fs_q;
        cl_fse *e = cl_fs_first;
        if (!e) {
            pthread_cond_wait(&cl_fs_cv, &cl_fs_mu);
            waits = 0;
            continue;
        }
        if (!q->done) {
            if (!(cl_fs_first = e->mine)) cl_fs_last = NULL;
            __asm__ volatile("sync");
            q->done = e;
            waits = -1;
        }
        pthread_mutex_unlock(&cl_fs_mu);
        if (++waits % 100 == 0) CL_FS_SIGNAL(q);
        usleep(waits < 200 ? 50 : 1000);
        pthread_mutex_lock(&cl_fs_mu);
    }
    return a;
}

/* A file request of Mac OS 9 is done: puts it in the list Mac OS 9 takes them from, which holds one. If it is still
   full, cl_fs_feeder hands this one over later. */
static void cl_fs_finished(cl_fse *e, cl_fsq *q) /* the caller then raises the interrupt */
{
    static int started;
    pthread_mutex_lock(&cl_fs_mu);
    cl_fs_q = q;
    e->next = NULL;
    e->mine = NULL;
    if (!cl_fs_first && !q->done) {
        __asm__ volatile("sync");
        q->done = e;
        CL_FS_SIGNAL(q);
    } else {
        if (cl_fs_last)
            cl_fs_last->mine = e;
        else
            cl_fs_first = e;
        cl_fs_last = e;
        if (!started) {
            pthread_t t;
            started = 1;
            pthread_create(&t, NULL, cl_fs_feeder, NULL);
            pthread_detach(t);
        }
        pthread_cond_signal(&cl_fs_cv);
    }
    cl_fs_count++;
    pthread_mutex_unlock(&cl_fs_mu);
}

/* a function of TBE by one of ours */
static void cl_replace(unsigned long at, unsigned long w0, unsigned long w1, void *with, const char *name) {
    unsigned long *p = (unsigned long *)at, t = (unsigned long)with;
    if (p[0] != w0 || p[1] != w1) {
        fprintf(stderr, "[classic] %s: unexpected code, not replaced\n", name);
        return;
    }
    if (vm_protect(
            mach_task_self(), at & ~4095UL, 4096, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY)) {
        fprintf(stderr, "[classic] %s: can't be replaced\n", name);
        return;
    }
    /* lis r12; ori r12; mtctr r12; bctr */
    p[0] = 0x3d800000 | t >> 16;
    p[1] = 0x618c0000 | (t & 0xffff);
    p[2] = 0x7d8903a6;
    p[3] = 0x4e800420;
    sys_icache_invalidate(p, 16);
    vm_protect(mach_task_self(), at & ~4095UL, 4096, 0, VM_PROT_READ | VM_PROT_EXECUTE);
}

/* That thread gave Mac OS X's File Manager the parameter block of the Mac OS 9 program itself, and Mac OS X writes
   ioResult, "finished", when its part is done. Mac OS 9's File Manager still has its own part to do then, but a program
   that looks at ioResult (Mac OS 9's Finder does) goes on, and uses the memory of the block, or the block itself for
   the next call: its File Manager hangs or loops. With one processor nobody could look in between. So Mac OS X gets a
   copy, and only what it changed goes back, except ioResult, which Mac OS 9's File Manager sets. */
extern long cl_fs_do_tbe(void *pb, long b, long c);
/* the first instructions of TBE's function, and on to the rest */
asm(".text\n .align 2\n .globl _cl_fs_do_tbe\n_cl_fs_do_tbe:\n mflr r2\n stmw r29,-12(r1)\n stw r2,8(r1)\n"
    " lis r12,0x5e02\n ori r12,r12,0x1c64\n mtctr r12\n or. r2,r3,r3\n bctr\n");

static int cl_fs_name(const unsigned char *pb, unsigned char *n) {
    vm_address_t a = *(vm_address_t *)(pb + 18);
    vm_size_t g = 0;
    return a > 0x1000 && !vm_read_overwrite(mach_task_self(), a, 32, (vm_address_t)n, &g) && g == 32 && n[0] &&
           n[0] < 32;
}

static int cl_in_extensions(UInt32 dir) {
    static UInt32 ext;
    if (!ext) {
        FSRef r;
        FSCatalogInfo ci;
        ext = 1;
        if (!vf_FSFindFolder((short)0x8006, kExtensionFolderType, 0, &r) &&
            !FSGetCatalogInfo(&r, kFSCatInfoNodeID, &ci, 0, 0, 0))
            ext = ci.nodeID;
    }
    return dir == ext;
}

/* Has TBE carry out a file request on a copy of its parameter block, and writes only what changed back into Mac OS
   9's memory, except the result at 16, which TBE sets when it is done. */
static long cl_fs_do(unsigned char *pb, long b, long c) {
    unsigned char was[256], now[256] __attribute__((aligned(16)));
    vm_size_t n = 0;
    long r;
    int i;
    if (!pb || vm_read_overwrite(mach_task_self(), (vm_address_t)pb, sizeof was, (vm_address_t)was, &n) ||
        n != sizeof was)
        return cl_fs_do_tbe(pb, b, c);
    memcpy(now, was, sizeof now);
    r = cl_fs_do_tbe(now, b, c);
    /* what Desktop PrintMonitor is called in this language, for cl_no_desktop_printers: the old PrintMonitor has the
     * same type and creator, but no data fork */
    if (!r && *(OSType *)(now + 36) == 'prmt' && *(OSType *)(now + 32) == 'APPL' && *(UInt16 *)(now + 6) == 0x0209 &&
        (*(UInt16 *)(now + 54) || *(UInt16 *)(now + 56)) && cl_in_extensions(*(UInt32 *)(now + 100))) {
        unsigned char nm[32];
        if (cl_fs_name(now, nm)) memcpy(cl_dtp_name, nm, 32);
    }
    if (cfg_get("CLASSIC_FS_LOG")) {
        static int k;
        if (k++ < atoi(cfg_get("CLASSIC_FS_LOG"))) {
            fprintf(stderr, "[fsdo] %lx %lx %lx r=%lx", (unsigned long)pb, b, c, r);
            for (i = 0; i < 240; i += 2) fprintf(stderr, "%s%04x", i % 4 ? "" : " ", *(unsigned short *)(now + i));
            fputc('\n', stderr);
        }
    }
    for (i = 0; i < 256; i++)
        if (now[i] != was[i] && i != 16 && i != 17) ((volatile unsigned char *)pb)[i] = now[i];
    return r;
}

/* On a Mac with one processor a call is finished when Mac OS 9 goes on, unless the disk is slow: TBE's thread has a
   higher priority and runs at once. Mac OS 9's Finder needs that too: a thread of it looks whether its call is finished
   and goes to sleep if not, and a call that is finished between the two leaves it asleep. So Mac OS 9 waits here, for
   some milliseconds. */
static bal_fn o_fsd1;

static long h_fsd1(long a, long b, long c, long pb, long e, long f, long g, long h) {
    unsigned long n = cl_fs_count;
    volatile short *result = (volatile short *)(pb + 16);
    long r = o_fsd1(a, b, c, pb, e, f, g, h);
    uint64_t t0 = 0, t;
    static double ms;
    int k = 0;
    if (!ms) {
        mach_timebase_info_data_t i;
        mach_timebase_info(&i);
        ms = 1e6 * i.denom / i.numer;
    }
    while (pb && *result == 1 && cl_fs_count == n) {
        t = mach_absolute_time();
        if (!t0) t0 = t;
        if (t - t0 > 8 * ms) break;
        if (++k > 300)
            usleep(100);
        else
            swtch_pri(0);
    }
    return r;
}

/* TBE's timed wait. The one for a day is Classic's sleep (IntervalUntilSleep minutes without an application): the file
   /tmp/classic-<uid>.asleep is there meanwhile, for the preference pane and the menu. */
static long cl_sem_wait(long sem, long *t) {
    mach_timespec_t w;
    long r;
    int naps = t[0] >= 86400 && CL_ASLEEP;
    w.tv_sec = t[0];
    w.tv_nsec = t[1];
    if (naps) {
        int fd;
        cl_as_user();
        fd = open(cl_asleep_path(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        cl_as_root();
        if (fd >= 0) close(fd);
        fprintf(stderr, "[classic] Mac OS 9 sleeps\n");
    }
    if (sem == *(volatile long *)0x5e08db1c) { /* the thread of Mac OS 9's timers */
        static uint64_t due;
        static double ms;
        uint64_t n = mach_absolute_time();
        int lz = cl_lazy;
        if (!ms) {
            mach_timebase_info_data_t i;
            mach_timebase_info(&i);
            ms = 1e6 * i.denom / i.numer;
        }
        if (!lz)
            due = 0;
        else {
            double left;
            if (!due) due = n + lz * ms;
            left = due > n ? (due - n) / ms : 0;
            if (!w.tv_sec && w.tv_nsec < left * 1e6) w.tv_nsec = left * 1e6;
        }
        r = semaphore_timedwait(sem, w);
        if (r) due = 0;
        return r == 0x31 ? 0x3c : r;
    }
    if (!naps && sem == *(volatile long *)0x5e08db64) { /* Mac OS 9 has nothing to do */
        uint64_t n = mach_absolute_time();
        int lz = cl_lazy;
        if (lz && !w.tv_sec && w.tv_nsec < lz * 1000000) w.tv_nsec = lz * 1000000;
        r = semaphore_timedwait(sem, w);
        cl_idled += mach_absolute_time() - n;
        return r == 0x31 ? 0x3c : r;
    }
    r = semaphore_timedwait(sem, w);
    if (naps) {
        cl_as_user();
        unlink(cl_asleep_path());
        cl_as_root();
        fprintf(stderr, "[classic] Mac OS 9 wakes up\n");
    }
    return r == 0x31 ? 0x3c : r; /* KERN_OPERATION_TIMED_OUT: ETIMEDOUT */
}

static void cl_fs_queue_fix(void) {
    if (cl_low_on()) { /* the size of a colour's number, for fewer than 256 colours: that of a pixel, not 8 */
        unsigned long *p = (unsigned long *)0x5e04ce54;
        if (p[0] == 0x38e00008 && !vm_protect(mach_task_self(), (vm_address_t)p & ~4095UL, 4096, 0,
                                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY)) {
            p[0] = 0x7c671b78;
            sys_icache_invalidate(p, 4);
            vm_protect(mach_task_self(), (vm_address_t)p & ~4095UL, 4096, 0, VM_PROT_READ | VM_PROT_EXECUTE);
        }
    }
    cl_replace(0x5e03175c, 0x7c4802a6, 0x7c862378, cl_sem_wait, "sleep");
    if (cfg_get("CLASSIC_OLD_FS_QUEUE")) return;
    hook_slot(0x5e0820ac, 0x5e01fc48, h_fsd1, &o_fsd1, "BALFSDispatch");
    if (getenv("CLASSIC_PAPER")) cl_replace(0x5e03bdf8, 0x7c4802a6, 0xbf61ffec, cl_add_paper, "printers");
    cl_replace(0x5e021c54, 0x7c4802a6, 0xbfa1fff4, cl_fs_do, "File Manager calls");
    cl_replace(0x5e022184, 0x7c621b78, 0x8063000c, cl_fs_element, "File Manager queue element");
    cl_replace(0x5e0221b4, 0x38400000, 0x90430000, cl_fs_finished, "File Manager queue");
}

/* Puts our functions into TBE's table of calls Mac OS 9 makes (BAL): the pointer at the first address must still be
   the second one, and is kept for calling on. */
static void classic_hook_bal(void) {
    cl_fs_queue_fix();
    if (cfg_get("CLASSIC_MOUSE_LOG")) {
        hook_slot(0x5e0824e4, 0x5e0503c4, h_mdget, &o_mdget, "BALMouseDataGet");
        hook_slot(0x5e0824dc, 0x5e0504b0, h_mmove, &o_mmove, "BALMouseMoveCheck");
    }
    classic_hook_ic_all();
    classic_trace_pil();
    hook_slot(0x5e083334, 0x5e03bb18, h_icseed, &o_icseed, "BALICGetSeed");
    hook_slot(0x5e083324, 0x5e03bb04, h_icstart, &o_icstart, "BALICStart");
    if (cfg_get("CLASSIC_FS_LOG")) {
        o_fsd = *(bal_fn *)0x5e0820ac;
        *(bal_fn *)0x5e0820ac = h_fsd;
    }
    hook_slot(0x5e082c0c, 0x5e02df10, h_dcs, &o_dcs, "BALDebug_CString");
    hook_slot(0x5e082c10, 0x5e02df80, h_dhex, &o_dhex, "BALDebug_HexInt");
    hook_slot(0x5e082c14, 0x5e02dfec, h_ddec, &o_ddec, "BALDebug_DecInt");
    hook_slot(0x5e082c1c, 0x5e02e0fc, h_dnl, &o_dnl, "BALDebug_NewLine");
    hook_slot(0x5e082bfc, 0x5e02de4c, h_dstr, &o_dstr, "BALDebugStr");
    hook_slot(0x5e08211c, 0x5e01ca74, hk_GetStartupDiskFromPrefs, &orig_GetStartupDiskFromPrefs,
        "BALDiskGetStartupDiskFromPrefs");
    hook_slot(0x5e0828ac, 0x5e053980, hk_ShutDown, &orig_ShutDown, "BALShutDown");
    hook_slot(0x5e0828b0, 0x5e0538f0, hk_ReStart, &orig_ReStart, "BALReStart");
    hook_slot(0x5e0828b8, 0x5e0539d8, hk_EnablerVersionCheck, &orig_EnablerVersionCheck, "BALEnablerVersionCheck");
    hook_slot(0x5e0828bc, 0x5e053a1c, hk_ReportMiscError, &orig_ReportMiscError, "BALReportMiscError");
    hook_slot(0x5e082738, 0x5e04ceb8, hk_VDGetBase, &orig_VDGetBase, "BALVDStatusGetBaseAddr");
    hook_slot(0x5e082810, 0x5e04d558, hk_VIGetBase, &orig_VIGetBase, "BALVIStatusGetBaseAddr");
}

static int bal_log_limit = 3;
/* bal_window: log the next N BAL calls whatever the limit (set after ICGetSeed with CLASSIC_IC_WINDOW=N) */
#include "bal_trace.h"

static void classic_trace_bal(void) {
    int i, ok = 0;
    const char *l = cfg_get("CLASSIC_BAL_LOG");
    if (!l || atoi(l) <= 0) return;
    bal_log_limit = atoi(l) > 0 ? atoi(l) : 3;
    for (i = 0; i < BAL_N; i++) {
        bal_fn *p = (bal_fn *)bal_tab[i].slot;
        if (*p == (bal_fn)bal_tab[i].fn) {
            bal_orig[i] = *p;
            *p = (bal_fn)bal_tramp[i];
            ok++;
        }
        /* already hooked by classic_hook_bal: chain */
        else if (*p) {
            bal_orig[i] = *p;
            *p = (bal_fn)bal_tramp[i];
            ok++;
        }
    }
    fprintf(stderr, "[classic] BAL tracing on %d/%d slots, limit %d\n", ok, BAL_N, bal_log_limit);
}

/* Every CLASSIC_BAL_SUMMARY seconds, print the BAL slots called since the last summary. */
static void *bal_summary_thread(void *arg) {
    int secs = (int)(long)arg, i, last[BAL_N], t = 0;
    for (i = 0; i < BAL_N; i++) last[i] = 0;
    for (;;) {
        char line[4096];
        int n = 0;
        sleep(secs);
        t += secs;
        n += snprintf(line + n, sizeof line - n, "[sum t=%ds]", t);
        for (i = 0; i < BAL_N && n < (int)sizeof line - 80; i++)
            if (bal_count[i] != last[i]) {
                n += snprintf(line + n, sizeof line - n, " %s:%d", bal_tab[i].name + 3, bal_count[i] - last[i]);
                last[i] = bal_count[i];
            }
        fprintf(stderr, "%s\n", line);
    }
    return 0;
}

static void classic_start_summary(void) {
    pthread_t th;
    const char *s = cfg_get("CLASSIC_BAL_SUMMARY");
    if (s && atoi(s) > 0) pthread_create(&th, 0, bal_summary_thread, (void *)(long)atoi(s));
}

/* TBE must be an application that can come to the front (Classic windows, Classic's own menu bar), but 10.4 shows no
   Dock icon for it. LaunchServices' "UIElement" type is exactly that; if it can't be set, use the ordinary foreground
   type. */
static void cl_become_app(ProcessSerialNumber *psn) {
    const char *v = cfg_get("CLASSIC_UIELEMENT");
    long e = -1;
    void *h;
    if (!v || atoi(v)) {
        h = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
        const void *(*cur)(void) = h ? (const void *(*)(void))dlsym(h, "_LSGetCurrentApplicationASN") : 0;
        long (*set)(int, const void *, CFStringRef, CFTypeRef, CFDictionaryRef *) =
            h ? dlsym(h, "_LSSetApplicationInformationItem") : 0;
        const void *asn = cur ? cur() : 0;
        if (asn && set) e = set(-2, asn, CFSTR("ApplicationType"), CFSTR("UIElement"), 0);
        fprintf(stderr, "[classic] application type UIElement (asn %p) = %ld\n", asn, e);
    }
    if (e)
        fprintf(stderr, "[classic] TransformProcessType(UI element) = %d\n",
            (int)TransformProcessType(
                psn, 4 /* UI element: no Dock icon; each Mac OS 9 application has its own (ClassicDockProxy) */));
}

/* Runs before TBE's main: opens the log, registers with the system as an application, redirects the calls and
   starts the threads. */
__attribute__((constructor)) static void classic_tbeshim_init(void) {
    const char *lf = cfg_get("CLASSIC_LOG");
    if (lf && *lf) {
        int fd;
        struct stat sb;
        cl_as_user();
        fd = open(lf, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_NOFOLLOW, 0644);
        cl_as_root();
        if (fd >= 0) {
            if (!fstat(fd, &sb) && S_ISREG(sb.st_mode)) dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        setvbuf(stderr, NULL, _IOLBF, 0);
    }
    fprintf(stderr, "[classic] tbeshim loaded in pid %d (uid %d euid %d)\n", getpid(), getuid(), geteuid());
    const char *w = cfg_get("CLASSIC_WAIT");
    if (w) {
        fprintf(stderr, "[classic] pid %d waiting %ss\n", getpid(), w);
        sleep(atoi(w));
    }
    /* 10.4's clipboard server (pbs) works through its own memory, which clients write to: this process is its only
     * client, so it is the server too */
    if (cl_host_104()) {
        long (*setup)(void) = (long (*)(void))dlsym(RTLD_DEFAULT, "__CFPasteboardServerSetup");
        if (setup) setup();
    }
    ProcessSerialNumber psn = {0, 0};
    OSErr e = 1;
    {
        extern char ***_NSGetArgv(void);
        extern int *_NSGetArgc(void);
        int i, lsl = 0;
        for (i = 1; i < *_NSGetArgc(); i++)
            if (!strncmp((*_NSGetArgv())[i], "-psn_", 5)) lsl = 1;
        /* Only check in with LaunchServices ourselves when not launched by it (The Classic subsystem launcher / tests).
         */
        if (!lsl) {
            e = GetCurrentProcess(&psn);
            /* Make TBE a foreground application so Classic windows can be activated (Dock icon, menu bar). */
            if (!e && !cl_tiger() && (!cfg_get("CLASSIC_FOREGROUND") || atoi(cfg_get("CLASSIC_FOREGROUND"))))
                cl_become_app(&psn);
        } else
            fprintf(stderr, "[classic] launched by LaunchServices (%s)\n", (*_NSGetArgv())[1]);
    }
    if (!cl_rosetta() || getenv("CLASSIC_PAPER")) {
        cl_as_user();
        cl_choose_driver();
        cl_as_root();
    }
    classic_rebind();
    classic_hook_bal();
    classic_trace_bal();
    classic_start_summary();
    classic_start_launcher();
    classic_start_synth();
    fprintf(stderr, "[classic] GetCurrentProcess err=%d psn=%lu.%lu\n", e, (unsigned long)psn.highLongOfPSN,
        (unsigned long)psn.lowLongOfPSN);
}

/* ---- default printer ----
   TBE makes the default printer the chosen one in Mac OS 9; without one, applications say "use the Chooser to select a
   printer". 10.4 always has a default. 10.5's usual setting is "Last Printer Used", and then there may be none: take
   the printer used last (as the Print dialog does), or the first one of this Mac. */
static CFStringRef cl_fallback_printer(void) /* its ID (retained), or NULL if there is a real default printer */
{
    CFArrayRef l = NULL, used;
    CFStringRef first = NULL, pick = NULL;
    CFIndex i, j, n;
    int real = 0;
    if (PMServerCreatePrinterList(NULL, &l) || !l) return NULL;
    n = CFArrayGetCount(l);
    CFPreferencesAppSynchronize(CFSTR("org.cups.PrintingPrefs"));
    used = CFPreferencesCopyAppValue(CFSTR("LastUsedPrinters"), CFSTR("org.cups.PrintingPrefs"));
    if (used && CFGetTypeID(used) != CFArrayGetTypeID()) {
        CFRelease(used);
        used = NULL;
    }
    for (i = 0; i < n; i++) {
        PMPrinter p = (PMPrinter)CFArrayGetValueAtIndex(l, i);
        Boolean remote = 0, fax = 0;
        CFStringRef id = PMPrinterGetID(p);
        if (PMPrinterIsDefault(p)) real = 1;
        PMPrinterIsRemote(p, &remote);
        PMPrinterIsFax(p, &fax);
        if (!id || remote || fax) continue; /* TBE doesn't offer these to Mac OS 9 */
        if (!first) first = id;
        for (j = 0; used && !pick && j < CFArrayGetCount(used); j++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(used, j);
            CFTypeRef u;
            if (CFGetTypeID(d) == CFDictionaryGetTypeID() && (u = CFDictionaryGetValue(d, CFSTR("PrinterID"))) &&
                CFEqual(u, id))
                pick = id;
        }
    }
    if (!pick) pick = first;
    if (real) pick = NULL;
    if (pick) CFRetain(pick);
    if (used) CFRelease(used);
    CFRelease(l);
    return pick;
}

static Boolean cl_PMPrinterIsDefault(PMPrinter p) {
    Boolean d = PMPrinterIsDefault(p);
    CFStringRef f, id;
    if (!d && (f = cl_fallback_printer())) {
        id = PMPrinterGetID(p);
        d = id && CFEqual(id, f);
        CFRelease(f);
        if (d) fprintf(stderr, "[classic] no default printer; Mac OS 9 gets the last one used, or the first\n");
    }
    return d;
}
DYLD_INTERPOSE(cl_PMPrinterIsDefault, PMPrinterIsDefault)
