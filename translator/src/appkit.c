/* The host's AppKit, borrowed for the menu bar and activation.
   On macOS 26+ the system menu bar shows the front app's titles only as AppKit lays them out,
   and the window server makes an app front (click, Dock, Cmd-Tab) only when it has a regular
   NSApplication. So ppcx keeps one that is never run: a regular activation policy and a main
   menu with one item per guest title, each with an empty submenu. The guest's own event loop
   still gets the clicks. AppKit's activation handling and bar updates run on the main run loop,
   which gets a pass every 30 ms at most (cgs_mainrl_drain). PPCX_NOAPPKIT=1 turns it off. */
#include <errno.h>
#include <copyfile.h>
#include <fts.h>
#include <sys/xattr.h>
#include <dirent.h>
#include "ppcx.h"
#include <mach-o/dyld.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <CoreText/CoreText.h>
#include <CoreGraphics/CoreGraphics.h>

volatile int g_appkit_on; /* the NSApplication exists: it needs the run loop */
static id g_mbmenu;
static CFArrayRef g_last;
int nm_on(void);
void nm_bar_attach(id, int);
void nm_tracking(int);

/* The selector with this name (S, C and MSG are written in every line that calls AppKit, so they are short). */
static SEL S(const char *n) {
    return sel_registerName(n);
}

/* The class with this name. */
static id C(const char *n) {
    return (id)objc_getClass(n);
}

#define MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)

/* the pointer, in global top-left coordinates (NSEvent's cached location: no window server round trip) */
int appkit_mouse_location(double *x, double *y) {
    CGPoint p;
    CGRect b;
    if (!g_appkit_on) return -1;
    p = MSG(CGPoint)(C("NSEvent"), S("mouseLocation"));
    b = CGDisplayBounds(CGMainDisplayID());
    if (p.x != p.x || p.y != p.y) return -1;
    *x = p.x;
    *y = b.size.height - p.y;
    return 0;
}

/* whether this process is the active app (NSRunningApplication: safe off the main thread)
   (in an autorelease pool of its own: it runs on guest threads, which have none, and each call left an
   NSRunningApplication with its lock, strings and arrays behind - an idle Pages grew by about 100 objects a
   second, ~30 MB an hour. PPCX_NO_ACTIVEPOOL=1: as before.) */
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

int appkit_is_active(void) {
    static int nopool = -1;
    void *pool;
    id cur;
    int r;
    if (nopool < 0) nopool = getenv("PPCX_NO_ACTIVEPOOL") != 0;
    pool = nopool ? 0 : objc_autoreleasePoolPush();
    cur = MSG(id)(C("NSRunningApplication"), S("currentApplication"));
    r = cur && MSG(BOOL)(cur, S("isActive"));
    if (pool) objc_autoreleasePoolPop(pool);
    return r;
}

/* input came through AppKit's queue in the last half second: the main thread looks again after 8 ms. With 30 ms, and
   the 50 ms slices of a waiting receive (mach.c), a window dragged by its title bar trailed the pointer in steps. */
static uint64_t g_input_t;

int appkit_input_hot(void) {
    return g_input_t && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - g_input_t < 500000000ull;
}

int appkit_due(int take) { /* AppKit's turn on the main run loop: every 30 ms at most */
    static uint64_t last;
    static mach_timebase_info_data_t tb;
    uint64_t now;
    if (!g_appkit_on) return 0;
    if (!tb.denom) mach_timebase_info(&tb);
    now = mach_absolute_time() * tb.numer / tb.denom;
    if (now - last < (appkit_input_hot() ? 7000000ull : 30000000ull)) return 0;
    if (take) last = now;
    return 1;
}

/* the guest bundle's Info.plist (g_exe_path is .../X.app/Contents/MacOS/X); 0 if not a bundle. *contents gets
   .../X.app/Contents */
static CFDictionaryRef guest_info(char *contents, size_t n);

/* (uti.c) */
CFDictionaryRef appkit_guest_info(char *contents, size_t n) {
    return guest_info(contents, n);
}

/* prefer: an ID, or 0x7fffffff */
static int rsrc_get(const char *file, u32 type, int prefer, void **data, size_t *len) {
    char rp[1300];
    int fd;
    struct stat st;
    unsigned char *d = 0;
    int ok = 0;
    snprintf(rp, sizeof rp, "%s/..namedfork/rsrc", file);
    if ((fd = open(rp, O_RDONLY)) < 0) return 0;
    if (fstat(fd, &st) || st.st_size < 32 || st.st_size > 64 * 1024 * 1024 || !(d = malloc((size_t)st.st_size)) ||
        read(fd, d, (size_t)st.st_size) != st.st_size)
        goto out;
#define B32(p) ((u32)(p)[0] << 24 | (u32)(p)[1] << 16 | (u32)(p)[2] << 8 | (p)[3])
#define B16(p) ((u32)(p)[0] << 8 | (p)[1])
    /* (64 bits: a damaged fork's offsets do not wrap) */
    {
        u64 doff = B32(d), moff = B32(d + 4), size = (u64)st.st_size, tlo;
        u32 nt, i, j;
        if (moff + 30 > size) goto out;
        tlo = moff + B16(d + moff + 24);
        if (tlo + 2 > size) goto out;
        nt = B16(d + tlo) + 1;
        for (i = 0; i < nt && tlo + 2 + 8 * i + 8 <= size; i++) {
            unsigned char *t = d + tlo + 2 + 8 * i;
            u64 ro = tlo + B16(t + 6);
            u32 cnt = B16(t + 4) + 1, best = 0;
            int bid = 0x7fffffff, have = 0;
            if (B32(t) != type) continue;
            for (j = 0; j < cnt && ro + 12 * j + 12 <= size; j++) {
                unsigned char *r = d + ro + 12 * j;
                int id = (int16_t)B16(r);
                u32 off = B32(r + 4) & 0xffffff;
                if (id == prefer || (!have || (bid != prefer && id < bid))) {
                    best = off;
                    bid = id;
                    have = 1;
                    if (id == prefer) break;
                }
            }
            if (have && doff + best + 4 <= size) {
                u32 l = B32(d + doff + best);
                if (doff + best + 4 + l <= size && (*data = malloc(l ? l : 1))) {
                    memcpy(*data, d + doff + best + 4, l);
                    *len = l;
                    ok = 1;
                }
            }
            break;
        }
    }
#undef B32
#undef B16
out:
    free(d);
    close(fd);
    return ok;
}

static const char *cfm_file(void) { /* the guest's single-file CFM program, or 0 */
    const char *ge = getenv("OAH_GUEST_EXE");
    if (getenv("PPCX_NO_CFMFILEWRAP") || !ge || !*ge || !strstr(g_exe_path, "/LaunchCFMApp") ||
        strstr(ge, ".app/Contents/"))
        return 0;
    return ge;
}

/* A single-file CFM application (Office 2004's Word, Excel, PowerPoint, Entourage: one PEF file with a resource fork,
   no bundle) had no wrapper: Launch Services knew the process by /Library/Behistun/ppcx, so this Mac's AppleScript
   found no dictionary for it ("insert text" was a syntax error) and privacy prompts could not name it. Its 'plst' 0
   resource is the Info.plist such an app had; with it the app gets a wrapper like a bundle's, its icon from the
   'icns' resource (-16455, the file's custom icon, else the lowest ID) and its resource file (the 'aete') linked in.
   PPCX_NO_CFMFILEWRAP=1: as before. */
static CFDictionaryRef cfm_info(char *contents, size_t n) {
    const char *f = cfm_file(), *bn, *h = getenv("HOME");
    void *pl = 0;
    size_t len = 0;
    CFDataRef x;
    CFMutableDictionaryRef m = 0;
    CFPropertyListRef p;
    if (!f || !h || !rsrc_get(f, 'plst', 0, &pl, &len)) return 0;
    x = CFDataCreate(0, pl, (CFIndex)len);
    free(pl);
    p = x ? CFPropertyListCreateWithData(0, x, kCFPropertyListImmutable, 0, 0) : 0;
    if (x) CFRelease(x);
    if (!p) return 0;
    if (CFGetTypeID(p) == CFDictionaryGetTypeID()) m = CFDictionaryCreateMutableCopy(0, 0, p);
    CFRelease(p);
    if (!m) return 0;
    bn = strrchr(f, '/');
    bn = bn ? bn + 1 : f;
    {
        CFStringRef nm = CFStringCreateWithCString(0, bn, kCFStringEncodingUTF8);
        if (nm) {
            if (!CFDictionaryGetValue(m, CFSTR("CFBundleName"))) CFDictionarySetValue(m, CFSTR("CFBundleName"), nm);
            CFRelease(nm);
        }
    }
    CFDictionarySetValue(m, CFSTR("CFBundleIconFile"), CFSTR("AppIcon"));
    CFDictionarySetValue(m, CFSTR("BehistunCFMFile"), kCFBooleanTrue);
    { /* a faceless helper ('SIZE' -1 with onlyBackground, as Office's Database Daemon): background only, as 10.6's
         Launch Services took it - with a wrapper of its own it would otherwise get a Dock tile */
        void *sz = 0;
        size_t sl = 0;
        if (rsrc_get(f, 'SIZE', -1, &sz, &sl) && sl >= 2 &&
            (((unsigned char *)sz)[0] << 8 | ((unsigned char *)sz)[1]) & 0x0400 &&
            !CFDictionaryGetValue(m, CFSTR("LSBackgroundOnly")) && !CFDictionaryGetValue(m, CFSTR("LSUIElement")))
            CFDictionarySetValue(m, CFSTR("LSBackgroundOnly"), kCFBooleanTrue);
        free(sz);
    }
    /* (the wrapper's own Contents: its icon and resource file are there) */
    if (contents) {
        char nm[256], *q;
        CFStringRef v = CFDictionaryGetValue(m, CFSTR("CFBundleName"));
        if (!v || CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, nm, sizeof nm, kCFStringEncodingUTF8))
            snprintf(nm, sizeof nm, "%s", bn);
        for (q = nm; *q; q++)
            if (*q == '/') *q = '-';
        snprintf(contents, n, "%s/Library/Caches/ppcx/apps/%s.app/Contents", h, nm);
    }
    return m;
}

static int is_cfm_info(CFDictionaryRef d) {
    return d && CFDictionaryGetValue(d, CFSTR("BehistunCFMFile")) != 0;
}

/* (main.c) */
int appkit_cfm_file(void) {
    CFDictionaryRef d = cfm_info(0, 0);
    if (d) CFRelease(d);
    return d != 0;
}

/* The Info.plist of the bundle the program is in (the caller releases it) and, in contents, the path of its
   Contents folder. 0 for a program outside a bundle. */
static CFDictionaryRef guest_info(char *contents, size_t n) {
    char b[1100], *p, ip[1200];
    CFURLRef u;
    CFDictionaryRef info = 0;
    const char *e = getenv("OAH_GUEST_EXE");
    snprintf(b, sizeof b, "%s", e && *e ? e : g_exe_path);
    if (!(p = strrstr(b, ".app/Contents/MacOS/"))) return 0;
    p[strlen(".app/Contents")] = 0;
    if (contents) snprintf(contents, n, "%s", b);
    /* Info-macos.plist: early Carbon bundles' name for it (AppleWorks 6 has no Info.plist; its Dock tile was
       then Launch Services' "can't be opened" icon of the bundle, not AppleWorks.icns) */
    for (int k = 0; k < 2 && !info; k++) {
        snprintf(ip, sizeof ip, "%s/%s", b, k ? "Info-macos.plist" : "Info.plist");
        if ((u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)ip, (CFIndex)strlen(ip), false))) {
            CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
            if (rs && CFReadStreamOpen(rs)) {
                info = (CFDictionaryRef)CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0);
                CFReadStreamClose(rs);
            }
            if (rs) CFRelease(rs);
            CFRelease(u);
        }
        if (info && CFGetTypeID(info) != CFDictionaryGetTypeID()) {
            CFRelease(info);
            info = 0;
        }
    }
    return info;
}

/* A program with LSFileQuarantineEnabled (Entourage 2008, browsers) has every file it makes marked as downloaded, and
   so has a program it starts: the wrapper made for that one was too, and macOS said of it "Microsoft Sync is damaged
   and can't be opened". The wrapper is Behistun's own. Only its own files and folders: not what its links lead to (the
   app's files), nor what the program saves. */
static void wrapper_unquarantine(const char *dir) {
    char *const v[] = {(char *)dir, 0};
    FTS *t = fts_open(v, FTS_PHYSICAL | FTS_NOCHDIR, 0);
    FTSENT *e;
    while (t && (e = fts_read(t)))
        if (e->fts_info == FTS_D || e->fts_info == FTS_F)
            removexattr(e->fts_accpath, "com.apple.quarantine", XATTR_NOFOLLOW);
    if (t) fts_close(t);
}

/* A wrapper bundle the guest app runs in: ~/Library/Caches/ppcx/apps/NAME.app, its executable a hard link to
   ppcx (remade when ppcx changes), its Info.plist the guest's with our own identifier and without document,
   URL and type declarations (so Launch Services never makes it a handler of the guest's files), its icon a
   link to the guest's. Launch Services then knows the process as an application bundle: the Dock shows its
   name and icon, and a click on its tile (hidden or in the back) brings the running app forward. Returns the
   executable to run, 0 if none could be made. */
int appkit_guest_name(char *out, size_t n);

static CFDictionaryRef guest_info_any(char *contents, size_t n) {
    CFDictionaryRef d = guest_info(contents, n);
    return d ? d : cfm_info(contents, n);
}

/* Makes, or finds again, the small native app that stands for the guest's in this Mac's eyes:
   ~/Library/Caches/ppcx/apps/NAME.app with the guest's name, icon, identifier and document types, whose executable
   is a copy of ppcx (self). out: the path of that executable. 0 when there is no bundle to make one for, or it
   can't be written. */
int appkit_wrapper(const char *self, char *out, size_t n) {
    char contents[1100], name[256], d[1600], f[1800];
    CFDictionaryRef gi = guest_info_any(contents, sizeof contents);
    CFMutableDictionaryRef w;
    CFStringRef v, id2;
    struct stat a, b;
    const char *h = getenv("HOME");
    int ok = 0;
    if (!gi || !h || !appkit_guest_name(name, sizeof name) || stat(self, &a)) {
        if (gi) CFRelease(gi);
        return 0;
    }
    /* (a home without them) */
    snprintf(d, sizeof d, "%s/Library", h);
    mkdir(d, 0700);
    snprintf(d, sizeof d, "%s/Library/Caches", h);
    mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/Library/Caches/ppcx", h);
    mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/Library/Caches/ppcx/apps", h);
    mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/Library/Caches/ppcx/apps/%s.app", h, name);
    mkdir(d, 0755);
    snprintf(f, sizeof f, "%s/Contents", d);
    mkdir(f, 0755);
    snprintf(f, sizeof f, "%s/Contents/MacOS", d);
    mkdir(f, 0755);
    snprintf(f, sizeof f, "%s/Contents/Resources", d);
    mkdir(f, 0755);
    w = CFDictionaryCreateMutableCopy(0, 0, gi);
    /* (the scripting keys stay, with the scripting files linked below: dropped, this Mac's AppleScript had no
       terminology for the app - "tell application "Pages" to get body text of front document" was a syntax
       error; kept, it reads the dictionary from the files or asks the running app ('ascr'/'gdte').
       PPCX_NO_WRAPSCRIPT=1: dropped as before.) */
    {
        static const char *drop[] = {"CFBundleURLTypes", "UTExportedTypeDeclarations", "UTImportedTypeDeclarations",
            "NSServices", "SUFeedURL", "NSAppleScriptEnabled", "OSAScriptingDefinition", 0};
        int k, n = getenv("PPCX_NO_WRAPSCRIPT") ? 7 : 5;
        for (k = 0; k < n && drop[k]; k++) {
            CFStringRef s = CFStringCreateWithCString(0, drop[k], kCFStringEncodingUTF8);
            CFDictionaryRemoveValue(w, s);
            CFRelease(s);
        }
    }
    /* Keep CFBundleDocumentTypes with LSHandlerRank=None so macOS Dock accepts dragged files onto the running
       app icon without Launch Services making the cache wrapper the default handler for those file types. */
    {
        CFTypeRef dt = CFDictionaryGetValue(gi, CFSTR("CFBundleDocumentTypes"));
        CFMutableArrayRef out_dt = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        if (dt && CFGetTypeID(dt) == CFArrayGetTypeID() && CFArrayGetCount((CFArrayRef)dt) > 0) {
            CFIndex di, dn = CFArrayGetCount((CFArrayRef)dt);
            for (di = 0; di < dn; di++) {
                CFTypeRef item = CFArrayGetValueAtIndex((CFArrayRef)dt, di);
                if (item && CFGetTypeID(item) == CFDictionaryGetTypeID()) {
                    CFMutableDictionaryRef md = CFDictionaryCreateMutableCopy(0, 0, (CFDictionaryRef)item);
                    if (md) {
                        CFDictionarySetValue(md, CFSTR("LSHandlerRank"), CFSTR("None"));
                        CFArrayAppendValue(out_dt, md);
                        CFRelease(md);
                    }
                }
            }
        }
        /* Always append a low-rank catch-all (public.data) so Classic CFM apps without CFBundleDocumentTypes
           (like AppleWorks) and any file type the app can import can be dropped onto its Dock icon. */
        {
            CFMutableDictionaryRef any =
                CFDictionaryCreateMutable(0, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFStringRef uti = CFSTR("public.data");
            CFArrayRef utis = CFArrayCreate(0, (const void **)&uti, 1, &kCFTypeArrayCallBacks);
            if (any && utis) {
                CFDictionarySetValue(any, CFSTR("CFBundleTypeRole"), CFSTR("Viewer"));
                CFDictionarySetValue(any, CFSTR("LSHandlerRank"), CFSTR("None"));
                CFDictionarySetValue(any, CFSTR("LSItemContentTypes"), utis);
                CFArrayAppendValue(out_dt, any);
            }
            if (utis) CFRelease(utis);
            if (any) CFRelease(any);
        }
        if (out_dt) {
            CFDictionarySetValue(w, CFSTR("CFBundleDocumentTypes"), out_dt);
            CFRelease(out_dt);
        }
    }
    v = CFDictionaryGetValue(gi, CFSTR("CFBundleIdentifier"));
    id2 = CFStringCreateWithFormat(
        0, 0, CFSTR("org.behistun.ppcx.%@"), v && CFGetTypeID(v) == CFStringGetTypeID() ? v : CFSTR("app"));
    CFDictionarySetValue(w, CFSTR("CFBundleIdentifier"), id2);
    CFRelease(id2);
    {
        CFStringRef nm = CFStringCreateWithCString(0, name, kCFStringEncodingUTF8);
        CFDictionarySetValue(w, CFSTR("CFBundleExecutable"), nm);
        if (!CFDictionaryGetValue(w, CFSTR("CFBundleName"))) CFDictionarySetValue(w, CFSTR("CFBundleName"), nm);
        CFRelease(nm);
    }
    CFDictionaryRemoveValue(w, CFSTR("LSArchitecturePriority"));
    CFDictionaryRemoveValue(w, CFSTR("LSRequiresNativeExecution"));
    /* the old name of LSBackgroundOnly, which 10.6 still knew: Office 2008's Database Daemon got a Dock tile */
    if ((v = CFDictionaryGetValue(w, CFSTR("NSBGOnly"))) && !CFDictionaryGetValue(w, CFSTR("LSBackgroundOnly")))
        CFDictionarySetValue(w, CFSTR("LSBackgroundOnly"), v);
    /* (sr.c: this Mac's speech recognition and microphone ask the user with these texts; without them a request is
       refused - an older app's own keys are kept) */
    if (!CFDictionaryGetValue(w, CFSTR("NSSpeechRecognitionUsageDescription")))
        CFDictionarySetValue(w, CFSTR("NSSpeechRecognitionUsageDescription"),
            CFSTR("This PowerPC application uses speech recognition (Speech Recognition Manager)."));
    if (!CFDictionaryGetValue(w, CFSTR("NSMicrophoneUsageDescription")))
        CFDictionarySetValue(w, CFSTR("NSMicrophoneUsageDescription"),
            CFSTR("This PowerPC application records sound or listens for spoken commands."));
    /* (macOS ends an app that opens the camera without it) */
    if (!CFDictionaryGetValue(w, CFSTR("NSCameraUsageDescription")))
        CFDictionarySetValue(
            w, CFSTR("NSCameraUsageDescription"), CFSTR("This PowerPC application uses the camera for video capture."));
    /* Automation: an Apple event to another app of this Mac (Share > Send via Mail, AppleScript's tell, Office's Send
       To) is refused with -1743 and no question asked for an app without this key ("Refusing TCCAccessRequestIndirect
       for service kTCCServiceAppleEvents ... without NSAppleEventsUsageDescription key", tccd) */
    if (!CFDictionaryGetValue(w, CFSTR("NSAppleEventsUsageDescription")))
        CFDictionarySetValue(w, CFSTR("NSAppleEventsUsageDescription"),
            CFSTR(
                "This PowerPC application works with other applications through Apple events (AppleScript, Send via Mail and the like), as on Snow Leopard."));
    /* Local network privacy: an app that does not say why it looks on the local network, and for which Bonjour
       services, is refused when this Mac asks about it. The services 10.6's network browser and its panels look
       for, with any the app names itself (dnsproxy in nbroker.c is what makes Bonjour work for PowerPC apps).
       PPCX_NO_LOCALNET=1: not added. */
    if (!getenv("PPCX_NO_LOCALNET")) {
        static const char *bs[] = {"_afpovertcp._tcp", "_smb._tcp", "_nfs._tcp", "_webdav._tcp", "_webdavs._tcp",
            "_ftp._tcp", "_ftps._tcp", "_rfb._tcp", "_adisk._tcp", "_odisk._tcp", "_device-info._tcp", "_file._tcp",
            "_http._tcp", "_https._tcp", "_ipp._tcp", "_printer._tcp", "_pdl-datastream._tcp", 0};
        CFTypeRef old = CFDictionaryGetValue(w, CFSTR("NSBonjourServices"));
        CFMutableArrayRef a;
        int k;
        a = old && CFGetTypeID(old) == CFArrayGetTypeID() ? CFArrayCreateMutableCopy(0, 0, old)
                                                          : CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        for (k = 0; a && bs[k]; k++) {
            CFStringRef t = CFStringCreateWithCString(0, bs[k], kCFStringEncodingUTF8);
            if (t && !CFArrayContainsValue(a, CFRangeMake(0, CFArrayGetCount(a)), t)) CFArrayAppendValue(a, t);
            if (t) CFRelease(t);
        }
        if (a) {
            CFDictionarySetValue(w, CFSTR("NSBonjourServices"), a);
            CFRelease(a);
        }
        if (!CFDictionaryGetValue(w, CFSTR("NSLocalNetworkUsageDescription")))
            CFDictionarySetValue(w, CFSTR("NSLocalNetworkUsageDescription"),
                CFSTR("This allows the PowerPC application to find file servers and other computers on your network."));
    }
    { /* the guest program, for a launch of the wrapper itself (appkit_wrapper_launch: its Dock tile kept as a
         recent app or in the Dock, clicked after the app quit) */
        const char *ge = getenv("OAH_GUEST_EXE");
        CFStringRef gs = CFStringCreateWithCString(0, ge && *ge ? ge : g_exe_path, kCFStringEncodingUTF8);
        if (gs) {
            CFDictionarySetValue(w, CFSTR("BehistunGuestExecutable"), gs);
            CFRelease(gs);
        }
    }
    { /* version keys as strings: SimCity 4's CFBundleVersion is the number 1517, and today's OpenGL sends it
         -length from a dispatch block (an uncaught NSException killed the game at its first GL context) */
        static const char *vk[] = {"CFBundleVersion", "CFBundleShortVersionString", 0};
        int k;
        for (k = 0; vk[k]; k++) {
            CFStringRef key = CFStringCreateWithCString(0, vk[k], kCFStringEncodingUTF8);
            CFTypeRef val = CFDictionaryGetValue(w, key);
            if (val && CFGetTypeID(val) != CFStringGetTypeID()) {
                CFStringRef sv = 0;
                if (CFGetTypeID(val) == CFNumberGetTypeID()) {
                    long long x = 0;
                    CFNumberGetValue((CFNumberRef)val, kCFNumberLongLongType, &x);
                    sv = CFStringCreateWithFormat(0, 0, CFSTR("%lld"), x);
                }
                if (sv) {
                    CFDictionarySetValue(w, key, sv);
                    CFRelease(sv);
                } else
                    CFDictionaryRemoveValue(w, key);
            }
            CFRelease(key);
        }
    }
    {
        CFDataRef x = CFPropertyListCreateData(0, w, kCFPropertyListXMLFormat_v1_0, 0, 0);
        if (x) {
            int fd;
            snprintf(f, sizeof f, "%s/Contents/Info.plist.new", d);
            if ((fd = open(f, O_CREAT | O_TRUNC | O_WRONLY, 0644)) >= 0) {
                char g[1800];
                ssize_t r = write(fd, CFDataGetBytePtr(x), (size_t)CFDataGetLength(x));
                close(fd);
                snprintf(g, sizeof g, "%s/Contents/Info.plist", d);
                if (r == CFDataGetLength(x)) rename(f, g);
            }
            CFRelease(x);
        }
    }
    if (is_cfm_info(gi)) { /* (a single-file CFM app: icon and resource file from its fork) */
        void *ic = 0;
        size_t il = 0;
        const char *cf = cfm_file();
        int fd;
        snprintf(f, sizeof f, "%s/Contents/Resources/AppIcon.icns", d);
        if (cf && access(f, F_OK) && (rsrc_get(cf, 'icns', -16455, &ic, &il))) {
            char t[1900];
            snprintf(t, sizeof t, "%s.new", f);
            if ((fd = open(t, O_CREAT | O_TRUNC | O_WRONLY, 0644)) >= 0) {
                ssize_t r = write(fd, ic, il);
                close(fd);
                if (r == (ssize_t)il)
                    rename(t, f);
                else
                    unlink(t);
            }
            free(ic);
        }
        if (cf && !getenv("PPCX_NO_WRAPSCRIPT")) {
            char rf[1300];
            snprintf(f, sizeof f, "%s/Contents/Resources/%s.rsrc", d, name);
            snprintf(rf, sizeof rf, "%s/..namedfork/rsrc", cf);
            unlink(f);
            symlink(rf, f);
        }
    } else {
        CFStringRef icon = CFDictionaryGetValue(gi, CFSTR("CFBundleIconFile"));
        char ic[256], src[1600];
        if (icon && CFGetTypeID(icon) == CFStringGetTypeID() &&
            CFStringGetCString(icon, ic, sizeof ic, kCFStringEncodingUTF8)) {
            snprintf(src, sizeof src, "%s/Resources/%s%s", contents, ic, strchr(ic, '.') ? "" : ".icns");
            snprintf(f, sizeof f, "%s/Contents/Resources/%s%s", d, ic, strchr(ic, '.') ? "" : ".icns");
            unlink(f);
            symlink(src, f);
        }
    }
    /* the scripting files: sdef, Cocoa suites, the resource file with the 'aete' */
    if (!getenv("PPCX_NO_WRAPSCRIPT") && !is_cfm_info(gi)) {
        char rs[1200], src[1600], dst[1900];
        DIR *dir;
        struct dirent *e;
        snprintf(rs, sizeof rs, "%s/Resources", contents);
        if ((dir = opendir(rs))) {
            while ((e = readdir(dir))) {
                size_t l = strlen(e->d_name);
                int want = (l > 5 && !strcmp(e->d_name + l - 5, ".sdef")) ||
                           (l > 12 && !strcmp(e->d_name + l - 12, ".scriptSuite")) ||
                           (l > 18 && !strcmp(e->d_name + l - 18, ".scriptTerminology")) ||
                           (l > 5 && !strcmp(e->d_name + l - 5, ".rsrc"));
                if (!want) continue;
                snprintf(src, sizeof src, "%s/%s", rs, e->d_name);
                snprintf(dst, sizeof dst, "%s/Contents/Resources/%s", d, e->d_name);
                unlink(dst);
                symlink(src, dst);
            }
            closedir(dir);
        }
    }
    CFRelease(w);
    CFRelease(gi);
    snprintf(f, sizeof f, "%s/Contents/MacOS/%s", d, name);
    /* (a clone of ppcx - a copy sharing its blocks - not a hard link: of a file with several names, the kernel gives
       a process's path (proc_pidpath, what privacy prompts and Activity Monitor ask) by whichever name was looked
       up last, so the Documents prompt for AppleWorks asked for "Adobe Help Center", later for "Pages". Remade
       when ppcx changes (size or modification time). PPCX_WRAPLINK=1: a hard link as before.) */
    if (getenv("PPCX_WRAPLINK")) {
        if (stat(f, &b) || a.st_ino != b.st_ino || a.st_dev != b.st_dev) {
            unlink(f);
            ok = !link(self, f);
        } else
            ok = 1;
    } else if (stat(f, &b) || b.st_ino == a.st_ino || b.st_size != a.st_size ||
               b.st_mtimespec.tv_sec != a.st_mtimespec.tv_sec || b.st_mtimespec.tv_nsec != a.st_mtimespec.tv_nsec) {
        char t[1900];
        snprintf(t, sizeof t, "%s.new%d", f, (int)getpid());
        unlink(t);
        ok = !copyfile(self, t, 0, COPYFILE_CLONE) && !rename(t, f);
        /* (the old one, if any, still runs) */
        if (!ok) {
            unlink(t);
            if (stat(f, &b))
                ok = !link(self, f);
            else
                ok = 1;
        }
    } else
        ok = 1;
    if (ok) snprintf(out, n, "%s", f);
    wrapper_unquarantine(d);
    /* registered now, before the app runs from it: a wrapper made at this launch was not yet known to Launch
       Services, which took the process for the PowerPC bundle - the Dock showed the "can't be opened" icon and
       a click on it said "PowerPC applications are no longer supported" (every unpatched app's first launch
       on a new Mac; later launches found the wrapper registered). PPCX_NO_WRAPREG=1: not registered. */
    if (ok && !getenv("PPCX_NO_WRAPREG")) {
        OSStatus (*reg)(CFURLRef, Boolean);
        CFURLRef u;
        *(void **)&reg = dlsym(RTLD_DEFAULT, "LSRegisterURL");
        if (reg && (u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)d, (CFIndex)strlen(d), true))) {
            OSStatus e = reg(u, true);
            CFRelease(u);
            TR(1, "[appkit] wrapper %s registered: %d\n", d, (int)e);
        }
    }
    return ok;
}

/* The wrapper started by Launch Services without a program (a Dock tile of the app - recent, or kept in the Dock
   - clicked after it quit): start the guest program it was made for with Behistun, its output in
   ~/Library/Logs/Behistun/<name>.log as Behistun Launcher's Open does. Returns only if it cannot. */
void appkit_wrapper_launch(const char *self) {
    char ip[2100], ge[2048], root[1100], beh[1200], lg[1200], *p;
    const char *h = getenv("HOME");
    CFURLRef u;
    CFDictionaryRef info = 0;
    CFStringRef v;
    snprintf(ip, sizeof ip, "%s", self);
    if (!(p = strstr(ip, ".app/Contents/MacOS/"))) return;
    snprintf(p + 4, sizeof ip - (size_t)(p + 4 - ip), "/Contents/Info.plist");
    if ((u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)ip, (CFIndex)strlen(ip), false))) {
        CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
        if (rs && CFReadStreamOpen(rs)) {
            info = (CFDictionaryRef)CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0);
            CFReadStreamClose(rs);
        }
        if (rs) CFRelease(rs);
        CFRelease(u);
    }
    if (!info || CFGetTypeID(info) != CFDictionaryGetTypeID() ||
        !(v = CFDictionaryGetValue(info, CFSTR("BehistunGuestExecutable"))) || CFGetTypeID(v) != CFStringGetTypeID() ||
        !CFStringGetCString(v, ge, sizeof ge, kCFStringEncodingUTF8) || access(ge, R_OK)) {
        fprintf(stderr, "ppcx: %s was started without a program, and its wrapper names none that exists\n", self);
        if (info) CFRelease(info);
        return;
    }
    CFRelease(info);
    snprintf(root, sizeof root, "%s",
        getenv("PPCX_ROOT") && *getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun");
    snprintf(beh, sizeof beh, "%s/behistun", root);
    unsetenv("PPCX_RENAMED");
    unsetenv("PPCX_SELF");
    unsetenv("OAH_GUEST_EXE");
    unsetenv("CFProcessPath");
    if (h) {
        char nm[300];
        const char *b = strrchr(ge, '/');
        int fd;
        snprintf(nm, sizeof nm, "%s", b ? b + 1 : ge);
        snprintf(lg, sizeof lg, "%s/Library/Logs/Behistun", h);
        mkdir(lg, 0755);
        snprintf(lg, sizeof lg, "%s/Library/Logs/Behistun/%s.log", h, nm);
        if ((fd = open(lg, O_WRONLY | O_CREAT | O_APPEND, 0644)) >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
    }
    fprintf(stderr, "[ppcx] %s started from its Dock tile: %s %s\n", self, beh, ge);
    execl(beh, beh, ge, (char *)0);
    fprintf(stderr, "ppcx: could not start %s: %s\n", beh, strerror(errno));
}

/* the guest app's name for the Dock: its bundle's CFBundleName, else the executable's; 0 if not in a bundle */
int appkit_guest_name(char *out, size_t n) {
    CFDictionaryRef gi = guest_info_any(0, 0);
    CFStringRef v;
    int ok = 0;
    if (!gi) return 0;
    v = CFDictionaryGetValue(gi, CFSTR("CFBundleName"));
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) ok = CFStringGetCString(v, out, (CFIndex)n, kCFStringEncodingUTF8);
    CFRelease(gi);
    if (!ok) {
        const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path, *bn = strrchr(p, '/');
        snprintf(out, n, "%s", bn ? bn + 1 : p);
        ok = 1;
    }
    {
        char *q;
        for (q = out; *q; q++)
            if (*q == '/') *q = '-';
    }
    return ok && out[0];
}

static int appkit_load(void) {
    static int ak;
    if (!ak) {
        ak = !getenv("PPCX_NOAPPKIT") &&
                     dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL) &&
                     C("NSApplication")
                 ? 1
                 : -1;
        /* no window restoration: after a crash AppKit would ask about "reopening windows" and hold the guest up until
         * the answer */
        if (ak > 0) {
            const void *k = CFSTR("ApplePersistenceIgnoreState"), *v = kCFBooleanTrue;
            CFDictionaryRef d =
                CFDictionaryCreate(0, &k, &v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            MSG(void, id)(MSG(id)(C("NSUserDefaults"), S("standardUserDefaults")), S("registerDefaults:"), (id)d);
            CFRelease(d);
        }
    }
    return ak > 0;
}

/* make this process front again: AppKit came after the launch's SetFrontProcess and keeps itself
   inactive, so the window server kept the previous app's bar */
static void refront(void) {
    /* (several Spaces) */
    {
        int cgs_blue_front(void);
        if (g_blue && !cgs_blue_front()) return;
    }

    typedef struct {
        u32 hi, lo;
    } psn_t;

    static int (*gcp)(psn_t *), (*sfpo)(const psn_t *, u32), (*sfp)(const psn_t *);
    psn_t me = {0, 0};
    if (!gcp) {
        *(void **)&gcp = dlsym(RTLD_DEFAULT, "GetCurrentProcess");
        *(void **)&sfpo = dlsym(RTLD_DEFAULT, "SetFrontProcessWithOptions");
        *(void **)&sfp = dlsym(RTLD_DEFAULT, "SetFrontProcess");
    }
    if (gcp && !gcp(&me)) {
        if (sfpo && !getenv("PPCX_NO_FRONTWINONLY"))
            sfpo(&me, 1 /* kSetFrontProcessFrontWindowOnly */);
        else if (sfp)
            sfp(&me);
    }
}

void appkit_refront(void) {
    refront();
}

/* A title clicked in the native bar: AppKit opens that item's (empty) submenu. Its delegate closes
   it at once and leaves the title's index for the event pump (appkit_menubar_poll), which hands the
   guest a click on that title in its own bar, so the guest's menu opens and is tracked as on 10.6.
   While AppKit tracks a menu (on the main thread, reading the connection's events) the pump leaves
   the events alone. */
/* g_mb_sys: AppKit tracks the system's menu */
static volatile int g_mb_req = -1, g_mb_tracking, g_mb_closed = 1, g_mb_sys;
static int g_mb_ntitles;
/* the native bar's title spans (points), measured as AppKit lays them out */
static double g_mb_title_left[64], g_mb_title_right[64];
static double g_mb_text_left[64], g_mb_text_right[64]; /* ... and where each title's text starts and ends */
static CGRect g_mb_disp;
static float g_mb_disp_bh;
static double ak_screen0_h(void);

/* display full frame and visible frame (in CG top-left coordinates) at CG point (x, y) */
int appkit_display_at(double x, double y, CGRect *full_out, CGRect *vis_out) {
    CGRect full = CGDisplayBounds(CGMainDisplayID()), vis;
    int got = 0;
    if (pthread_main_np() && appkit_load()) {
        id scrs = MSG(id)(C("NSScreen"), S("screens"));
        unsigned long n = scrs ? MSG(unsigned long)(scrs, S("count")) : 0, k;
        double sh = ak_screen0_h();
        for (k = 0; k < n; k++) {
            id scr = MSG(id, unsigned long)(scrs, S("objectAtIndex:"), k);
            CGRect sf = MSG(CGRect)(scr, S("frame"));
            CGRect cf = CGRectMake(sf.origin.x, sh - sf.origin.y - sf.size.height, sf.size.width, sf.size.height);
            if (x >= cf.origin.x && x < cf.origin.x + cf.size.width && y >= cf.origin.y &&
                y < cf.origin.y + cf.size.height) {
                CGRect sv = MSG(CGRect)(scr, S("visibleFrame"));
                full = cf;
                vis = CGRectMake(sv.origin.x, sh - sv.origin.y - sv.size.height, sv.size.width, sv.size.height);
                got = 1;
                break;
            }
        }
        if (!got && n > 0) {
            id scr = MSG(id, unsigned long)(scrs, S("objectAtIndex:"), 0);
            CGRect sf = MSG(CGRect)(scr, S("frame")), sv = MSG(CGRect)(scr, S("visibleFrame"));
            full = CGRectMake(sf.origin.x, sh - sf.origin.y - sf.size.height, sf.size.width, sf.size.height);
            vis = CGRectMake(sv.origin.x, sh - sv.origin.y - sv.size.height, sv.size.width, sv.size.height);
            got = 1;
        }
    }
    if (!got) {
        CGDirectDisplayID d = CGMainDisplayID();
        uint32_t cnt = 0;
        if (!CGGetDisplaysWithPoint(CGPointMake(x, y), 1, &d, &cnt) && cnt > 0) full = CGDisplayBounds(d);
        {
            extern int appkit_menubar_height(void);
            int bh = appkit_menubar_height();
            if (bh <= 0) bh = 25;
            vis = CGRectMake(full.origin.x, full.origin.y + bh, full.size.width, full.size.height - bh);
        }
    }
    if (full_out) *full_out = full;
    if (vis_out) *vis_out = vis;
    return 1;
}

static void mb_note_pointer_disp(void) {
    CGEventRef e = CGEventCreate(0);
    CGPoint pt = e ? CGEventGetLocation(e) : CGPointZero;
    CGRect full, vis;
    if (e) CFRelease(e);
    appkit_display_at(pt.x, pt.y, &full, &vis);
    g_mb_disp = full;
    g_mb_disp_bh = (float)(vis.origin.y - full.origin.y);
    if (g_mb_disp_bh < 18.f) {
        extern int appkit_menubar_height(void);
        int bh = appkit_menubar_height();
        g_mb_disp_bh = bh > 0 ? (float)bh : 25.f;
    }
}

void appkit_menubar_display(CGRect *disp_out, float *bh_out) {
    if (g_mb_disp.size.width <= 0) {
        CGRect full, vis;
        appkit_display_at(0, 0, &full, &vis);
        g_mb_disp = full;
        g_mb_disp_bh = (float)(vis.origin.y - full.origin.y);
        if (g_mb_disp_bh < 18.f) {
            extern int appkit_menubar_height(void);
            int bh = appkit_menubar_height();
            g_mb_disp_bh = bh > 0 ? (float)bh : 25.f;
        }
    }
    if (disp_out) *disp_out = g_mb_disp;
    if (bh_out) *bh_out = g_mb_disp_bh;
}

static double mb_screen_origin_x_for_ak(double ax, double ay) {
    id scrs = MSG(id)(C("NSScreen"), S("screens"));
    unsigned long n = scrs ? MSG(unsigned long)(scrs, S("count")) : 0, k;
    for (k = 0; k < n; k++) {
        CGRect sf = MSG(CGRect)(MSG(id, unsigned long)(scrs, S("objectAtIndex:"), k), S("frame"));
        if (ax >= sf.origin.x && ax < sf.origin.x + sf.size.width && ay >= sf.origin.y &&
            ay <= sf.origin.y + sf.size.height)
            return sf.origin.x;
    }
    return 0;
}

/* the titles' real places once the bar has laid them out (NSMenuItem's accessibility frame, from the menu bar
   agent): the measured layout above is an estimate (AppleWorks' Edit 12 points off). Main thread, about once a
   second (appkit_sitem_refresh) and when the titles change. PPCX_MB_ESTIMATE=1: the estimate only. */
static void mb_real_frames(void) {
    int i;
    if (!g_mbmenu || getenv("PPCX_MB_ESTIMATE")) return;
    for (i = 0; i < g_mb_ntitles && i < 64; i++) {
        id it = MSG(id, long)(g_mbmenu, S("itemAtIndex:"), i);
        CGRect af = it ? MSG(CGRect)(it, S("accessibilityFrame")) : CGRectZero;
        double w = g_mb_text_right[i] - g_mb_text_left[i], pad, sx, lx;
        if (af.size.width <= 4 || af.size.height <= 4 || w <= 0) continue;
        sx = mb_screen_origin_x_for_ak(af.origin.x, af.origin.y);
        lx = af.origin.x - sx;
        /* (an estimate wider than the item - Photoshop's bold app name: 54-198 in an item 91 wide - reached over the
           next title, and the pointer on the left of "File" counted as on the app's menu: the item, less a margin) */
        if (af.size.width < w + 4) w = af.size.width > 16 ? af.size.width - 12 : af.size.width;
        pad = (af.size.width - w) / 2;
        if (getenv("PPCX_MB_LOG") && (g_mb_text_left[i] < lx + pad - 0.5 || g_mb_text_left[i] > lx + pad + 0.5))
            fprintf(stderr, "[menubar] title %d at %.0f (estimate %.0f)\n", i, lx + pad, g_mb_text_left[i]);
        g_mb_text_left[i] = lx + pad;
        g_mb_text_right[i] = g_mb_text_left[i] + w;
        g_mb_title_left[i] = lx;
        g_mb_title_right[i] = lx + af.size.width;
    }
}

/* native title i's text span in the bar (points); 0 if there is none */
int appkit_menubar_span(int i, double *x0, double *x1) {
    if (i < 0 || i >= g_mb_ntitles || i >= 64 || g_mb_text_right[i] <= g_mb_text_left[i]) return 0;
    *x0 = g_mb_text_left[i];
    *x1 = g_mb_text_right[i];
    return 1;
}

static void mb_cancel(void *menu) {
    MSG(void)((id)menu, S("cancelTrackingWithoutAnimation"));
    MSG(void)((id)menu, S("cancelTracking"));
}

static void mb_recancel(void *menu) {
    id app;
    if (g_mb_closed) return;
    mb_cancel(menu);
    app = MSG(id)(C("NSApplication"), S("sharedApplication"));
    if (MSG(id)(app, S("mainMenu"))) mb_cancel((void *)MSG(id)(app, S("mainMenu")));
}

static void mb_cancel_rel(void *m) {
    mb_cancel(m);
    if (m) MSG(void)((id)m, S("release"));
}

static void mb_recancel_rel(void *m) {
    mb_recancel(m);
    if (m) MSG(void)((id)m, S("release"));
}

/* NSMenu's delegate call menuWillOpen: of the native menu bar: notes which title was clicked, for
   appkit_menubar_poll, and closes AppKit's own empty menu. */
static void mb_will_open(id self, SEL _c, id menu) {
    long i;
    (void)self;
    (void)_c;
    if (!g_mbmenu) return;
    mb_note_pointer_disp();
    for (i = 0; i < g_mb_ntitles; i++) {
        id it = MSG(id, long)(g_mbmenu, S("itemAtIndex:"), i);
        if (it && MSG(id)(it, S("submenu")) == menu) {
            g_mb_req = (int)i;
            break;
        }
    }
    g_mb_tracking = 1;
    g_mb_closed = 0;
    if (menu) {
        MSG(id)(menu, S("retain"));
        MSG(id)(menu, S("retain"));
        MSG(id)(menu, S("retain"));
    }
    dispatch_async_f(dispatch_get_main_queue(), menu, mb_cancel_rel); /* cancelling right here does nothing */
    dispatch_after_f(
        dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC), dispatch_get_main_queue(), menu, mb_recancel_rel);
    dispatch_after_f(
        dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), menu, mb_recancel_rel);
    if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] title %d opened: to the guest\n", g_mb_req);
}

static void mb_did_close(id self, SEL _c, id menu) {
    (void)self;
    (void)_c;
    (void)menu;
    g_mb_tracking = 0;
    g_mb_closed = 1;
}

/* macOS 27 opens a bar title through the menu bar agent (+[NSMenu _triggerActionForItemID:...]): AppKit's
   tracking runs its own event loop inside our run loop pass, and menuWillOpen: does not come. The
   title being opened is the main menu's highlighted item (or the notification's menu): it goes to the
   guest, and AppKit's tracking is ended from the main queue (it runs that queue in its loop). */
static void mb_begin_cancel(void *note) {
    id menu = note ? MSG(id)((id)note, S("object")) : 0, hi = g_mbmenu ? MSG(id)(g_mbmenu, S("highlightedItem")) : 0;
    long i, idx = -1;
    if (g_mbmenu)
        for (i = 0; i < g_mb_ntitles && idx < 0; i++) {
            id it = MSG(id, long)(g_mbmenu, S("itemAtIndex:"), i), sub = it ? MSG(id)(it, S("submenu")) : 0;
            if (it && (it == hi || (menu && sub == menu))) idx = i;
        }
    if (getenv("PPCX_MB_LOG"))
        fprintf(stderr, "[menubar] AppKit tracking: title %ld (menu %p, highlighted %p): to the guest, cancelled\n",
            idx, (void *)menu, (void *)hi);
    mb_note_pointer_disp();
    double px = -1;
    if (idx < 0) { /* the title under the pointer (display-local X) */
        CGEventRef e = CGEventCreate(0);
        CGPoint pt = e ? CGEventGetLocation(e) : CGPointMake(-1, -1);
        double x = e ? (pt.x - g_mb_disp.origin.x) : -1;
        if (e) CFRelease(e);
        px = x;
        for (i = 0; i < g_mb_ntitles && i < 64; i++)
            if (x >= g_mb_title_left[i] && x < g_mb_title_right[i]) {
                idx = i;
                break;
            }
        if (getenv("PPCX_MB_LOG"))
            fprintf(stderr, "[menubar] pointer at local x %.0f (disp %.0f): title %ld\n", x, g_mb_disp.origin.x, idx);
    }
    /* (left of the app's name) */
    if (idx < 0 && px >= 0 && g_mb_ntitles > 0 && px < g_mb_title_left[0] && !getenv("PPCX_MB_NOSYSMENU")) {
        /* not one of the app's titles: the system's own menu (the Apple menu, which macOS adds to every app's bar
           and the guest's bar does not have in its place): AppKit opens and tracks it as for any app. It was
           cancelled like the guest's titles, and clicking the Apple menu did nothing. PPCX_MB_NOSYSMENU=1: as before.
         */
        g_mb_sys = 1;
        if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] the system's menu (Apple menu): left to AppKit\n");
        if (note) MSG(void)((id)note, S("release"));
        return;
    }
    if (idx >= 0 && g_mb_closed) g_mb_req = (int)idx;
    if (menu) mb_cancel(menu);
    if (g_mbmenu) mb_cancel(g_mbmenu);
    if (note) MSG(void)((id)note, S("release"));
}

static void mb_begin(id self, SEL _c, id note) {
    (void)self;
    (void)_c;
    if (nm_on()) {
        g_mb_tracking = 1;
        g_mb_sys = 1;
        nm_tracking(1);
        return;
    }
    g_mb_tracking = 1;
    if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] AppKit tracking begins\n");
    if (!getenv("PPCX_MB_NOBEGINCANCEL")) {
        if (note) MSG(id)(note, S("retain"));
        dispatch_async_f(dispatch_get_main_queue(), note, mb_begin_cancel);
    }
}

static void mb_end(id self, SEL _c, id note) {
    (void)self;
    (void)_c;
    (void)note;
    if (nm_on()) {
        nm_tracking(0);
        g_mb_closed = 1;
    }
    g_mb_tracking = 0;
    g_mb_sys = 0;
    if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] AppKit tracking ends\n");
}

/* a title whose menu native items cannot show, or of an app that is busy (nmenu.c): AppKit's tracking ends and the
 * guest gets the click */
void appkit_nm_to_guest(int i) {
    id m = g_mbmenu && i < g_mb_ntitles ? MSG(id)(MSG(id, long)(g_mbmenu, S("itemAtIndex:"), i), S("submenu")) : 0;
    mb_note_pointer_disp();
    g_mb_req = i;
    g_mb_closed = 0;
    if (m) {
        MSG(id)(m, S("retain"));
        MSG(id)(m, S("retain"));
        dispatch_async_f(dispatch_get_main_queue(), m, mb_cancel_rel);
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC), dispatch_get_main_queue(), m, mb_recancel_rel);
    }
    if (g_mbmenu) {
        MSG(id)(g_mbmenu, S("retain"));
        dispatch_async_f(dispatch_get_main_queue(), g_mbmenu, mb_cancel_rel);
    }
}

static id mb_delegate(void) {
    static id d;
    if (!d) {
        Class c = objc_allocateClassPair((Class)C("NSObject"), "PPCXMenuBarDelegate", 0);
        if (!c)
            c = (Class)C("PPCXMenuBarDelegate");
        else {
            class_addMethod(c, S("menuWillOpen:"), (IMP)mb_will_open, "v@:@");
            class_addMethod(c, S("menuDidClose:"), (IMP)mb_did_close, "v@:@");
            class_addMethod(c, S("ppcxBegin:"), (IMP)mb_begin, "v@:@");
            class_addMethod(c, S("ppcxEnd:"), (IMP)mb_end, "v@:@");
            objc_registerClassPair(c);
        }
        d = MSG(id)(MSG(id)((id)c, S("alloc")), S("init"));
        {
            id nc = MSG(id)(C("NSNotificationCenter"), S("defaultCenter"));
            MSG(void, id, SEL, id, id)(nc, S("addObserver:selector:name:object:"), d, S("ppcxBegin:"),
                (id)CFSTR("NSMenuDidBeginTrackingNotification"), (id)0);
            MSG(void, id, SEL, id, id)(nc, S("addObserver:selector:name:object:"), d, S("ppcxEnd:"),
                (id)CFSTR("NSMenuDidEndTrackingNotification"), (id)0);
        }
    }
    return d;
}

/* -2: AppKit is tracking a menu; -1: nothing; else the title opened (an index into the last titles).
   The flag can stay set with no menu tracked (no end notification): cleared once the main run loop
   has been out of a tracking mode for two polls. */
int appkit_menubar_poll(void) {
    int r;
    { /* every title goes to the guest and AppKit's tracking is cancelled at once: a flag still set after
         1.5 s is stale (Illustrator CS2 in its own menu's tracking, the main run loop in a mode of its
         own: the pump stayed paused and the menu took no click). PPCX_MB_NOSTALE=1: no limit. */
        static int was;
        static double since;
        double now = CFAbsoluteTimeGetCurrent();
        if (!was) since = now;
        was = g_mb_tracking;
        /* (the Apple menu stays open as long as the user likes) */
        if (g_mb_tracking && now - since > (nm_on() ? 1e9 : g_mb_sys ? 120.0 : 1.5) && !getenv("PPCX_MB_NOSTALE")) {
            g_mb_tracking = 0;
            g_mb_sys = 0;
            was = 0;
            if (getenv("PPCX_MB_LOG"))
                fprintf(stderr, "[menubar] tracking flag stale after %.1f s: pump resumed\n", now - since);
        }
    }
    if (g_mb_tracking) {
        static int idle;
        CFStringRef m = CFRunLoopCopyCurrentMode(CFRunLoopGetMain());
        int tr = m && !CFEqual(m, kCFRunLoopDefaultMode);
        if (m) CFRelease(m);
        if (tr)
            idle = 0;
        else if (++idle >= 2) {
            idle = 0;
            g_mb_tracking = 0;
        }
        if (g_mb_tracking) {
            static int n;
            if (getenv("PPCX_MB_LOG") && (n++ % 100) == 0) fprintf(stderr, "[menubar] tracking: pump paused\n");
            return -2;
        }
    }
    r = g_mb_req;
    g_mb_req = -1;
    return r;
}

/* the activation policy changed at run time (TransformProcessType from the guest, guest.c): regular (a Dock icon)
   or accessory (none) */
static void setpol_main(void *v) {
    extern void cgs_set_ui_element(int);
    id app;
    cgs_set_ui_element(v != 0);
    if (!appkit_load() || !(app = MSG(id)(C("NSApplication"), S("sharedApplication")))) return;
    MSG(BOOL, long)(app, S("setActivationPolicy:"), v ? 1 : 0);
    if (!v) refront();
}

void appkit_set_ui_element(int on) {
    extern volatile int g_mainrl_pending;
    if (pthread_main_np())
        setpol_main(on ? (void *)1 : 0);
    else {
        dispatch_async_f(dispatch_get_main_queue(), on ? (void *)1 : 0, setpol_main);
        g_mainrl_pending = 1;
    }
}

/* ---- the open title's highlight in the native bar (macOS 26+ draws it as a glass capsule behind the title while a
   menu of its own is open). AppKit's tracking is cancelled as soon as a title is clicked (the guest tracks its own
   menu), which took the highlight away: it is set again on the item for as long as the guest's menu is open.
   PPCX_MB_HLMODE=glass (default): our own capsule (hl_overlay); agent: the menu bar agent's (_agent_setHighlighted:);
   menu: -[NSMenu highlightItem:]; none: no highlight. ---- */
static int g_hl_cur = -1, g_hl_want = -1;
/* the capsule drawn by us: the bar agent's own highlight (_agent_setHighlighted:, -[NSMenu highlightItem:]) left the
   title marked open, and the bar then kept a second click on it (which closes the menu on 10.6) to itself. A
   click-through window just below the bar (transparent on macOS 26, so it shows behind the title) holds a glass
   view (NSGlassEffectView), or a translucent rounded fill before macOS 26. */
static id g_hlwin, g_hlview;

static CGRect hl_noconstrain(id self, SEL _c, CGRect r, id scr) {
    (void)self;
    (void)_c;
    (void)scr;
    return r;
}

static Class hl_panel_class(void) { /* AppKit moves a window below the bar's level out from under the bar */
    static Class c;
    if (!c) {
        c = objc_allocateClassPair((Class)C("NSPanel"), "PPCXCapsulePanel", 0);
        if (c) {
            class_addMethod(c, S("constrainFrameRect:toScreen:"), (IMP)hl_noconstrain,
                "{CGRect={CGPoint=dd}{CGSize=dd}}@:{CGRect={CGPoint=dd}{CGSize=dd}}@");
            objc_registerClassPair(c);
        } else
            c = (Class)C("PPCXCapsulePanel");
    }
    return c;
}

/* Marks title i of the native menu bar as open with a small translucent panel behind it, as AppKit would for a menu
   of its own; i < 0 takes the mark away. */
static void hl_overlay(int i) {
    double x0, x1, bh, h, y;
    id scrs, scr;
    CGRect sf, r;
    extern int appkit_menubar_height(void);
    if (i < 0 || !appkit_menubar_span(i, &x0, &x1) || !(scrs = MSG(id)(C("NSScreen"), S("screens"))) ||
        !MSG(unsigned long)(scrs, S("count"))) {
        if (g_hlwin) MSG(void, id)(g_hlwin, S("orderOut:"), (id)0);
        return;
    }
    scr = MSG(id, unsigned long)(scrs, S("objectAtIndex:"), 0);
    if (g_mb_disp.size.width > 0) {
        unsigned long n = MSG(unsigned long)(scrs, S("count")), k;
        double sh = ak_screen0_h();
        for (k = 0; k < n; k++) {
            id s2 = MSG(id, unsigned long)(scrs, S("objectAtIndex:"), k);
            CGRect f2 = MSG(CGRect)(s2, S("frame"));
            double cy = sh - f2.origin.y - f2.size.height;
            if (fabs(f2.origin.x - g_mb_disp.origin.x) < 2 && fabs(cy - g_mb_disp.origin.y) < 2) {
                scr = s2;
                break;
            }
        }
    }
    sf = MSG(CGRect)(scr, S("frame"));
    bh = g_mb_disp_bh > 18 ? g_mb_disp_bh : appkit_menubar_height();
    if (bh < 20) bh = 24;
    h = bh >= 28 ? 24 : bh - 4;
    y = sf.origin.y + sf.size.height - (bh - h) / 2 - h;
    r = CGRectMake(sf.origin.x + x0 - 10, y, (x1 - x0) + 20, h);
    { /* the item's own frame from the bar, when it has one: the capsule is that wide */
        id it = g_mbmenu ? MSG(id, long)(g_mbmenu, S("itemAtIndex:"), i) : 0;
        CGRect af = it ? MSG(CGRect)(it, S("accessibilityFrame")) : CGRectZero;
        if (af.size.width > 4 && af.size.height > 4) {
            double sx = mb_screen_origin_x_for_ak(af.origin.x, af.origin.y);
            r = CGRectMake(sf.origin.x + (af.origin.x - sx), y, af.size.width, h);
        }
        if (getenv("PPCX_MB_LOG"))
            fprintf(stderr, "[menubar] capsule %d: estimate %.0f-%.0f, item frame %.0f,%.0f %.0fx%.0f\n", i, x0, x1,
                af.origin.x, af.origin.y, af.size.width, af.size.height);
    }
    /* When "Show menu bar background" (SLSMenuBarUseBlurredAppearance) or Reduce Transparency is enabled,
       WindowServer draws an opaque/blurred backdrop at kCGMainMenuWindowLevel (24), which hides a level-23
       capsule behind it and can cause NSGlassEffectView artifacts below the bar. Place a crisp translucent
       capsule at level 25 (kCGMainMenuWindowLevel + 1) above the bar in that case. */
    int opaque_bar =
        CFPreferencesGetAppBooleanValue(CFSTR("SLSMenuBarUseBlurredAppearance"), kCFPreferencesAnyApplication, NULL) ||
        CFPreferencesGetAppBooleanValue(CFSTR("reduceTransparency"), CFSTR("com.apple.universalaccess"), NULL);
    if (!g_hlwin) {
        Class gc = (Class)C("NSGlassEffectView");
        g_hlwin = MSG(id, CGRect, unsigned long, unsigned long, BOOL)(MSG(id)((id)hl_panel_class(), S("alloc")),
            S("initWithContentRect:styleMask:backing:defer:"), r, (1UL << 7) /* non-activating */, 2, NO);
        if (!g_hlwin) return;
        MSG(void, BOOL)(g_hlwin, S("setOpaque:"), NO);
        MSG(void, id)(g_hlwin, S("setBackgroundColor:"), MSG(id)(C("NSColor"), S("clearColor")));
        MSG(void, BOOL)(g_hlwin, S("setIgnoresMouseEvents:"), YES);
        MSG(void, BOOL)(g_hlwin, S("setHasShadow:"), NO);
        MSG(void, BOOL)(g_hlwin, S("setReleasedWhenClosed:"), NO);
        MSG(void, long)(g_hlwin, S("setLevel:"), opaque_bar ? 25 : 23);
        /* all spaces, stationary, not in cycle */
        MSG(void, unsigned long)(g_hlwin, S("setCollectionBehavior:"), 1 | 16 | 64);
        if (!opaque_bar && gc && !getenv("PPCX_MB_NOGLASS")) {
            g_hlview =
                MSG(id, CGRect)(MSG(id)((id)gc, S("alloc")), S("initWithFrame:"), CGRectMake(0, 0, r.size.width, h));
            /* the clear style: the bar's own capsule is a faint one (the regular style is milky) */
            if (g_hlview && class_respondsToSelector(object_getClass(g_hlview), S("setStyle:")))
                MSG(void, long)(
                    g_hlview, S("setStyle:"), getenv("PPCX_MB_GLASSSTYLE") ? atol(getenv("PPCX_MB_GLASSSTYLE")) : 1);
        } else {
            g_hlview = MSG(id, CGRect)(
                MSG(id)(C("NSView"), S("alloc")), S("initWithFrame:"), CGRectMake(0, 0, r.size.width, h));
            MSG(void, BOOL)(g_hlview, S("setWantsLayer:"), YES);
            {
                CGColorRef c = CGColorCreateGenericGray(1, 0.24);
                MSG(void, CGColorRef)(MSG(id)(g_hlview, S("layer")), S("setBackgroundColor:"), c);
                CGColorRelease(c);
            }
        }
        MSG(void, id)(g_hlwin, S("setContentView:"), g_hlview);
    }
    MSG(void, CGRect, BOOL)(g_hlwin, S("setFrame:display:"), r, YES);
    if (class_respondsToSelector(object_getClass(g_hlview), S("setCornerRadius:")))
        MSG(void, double)(g_hlview, S("setCornerRadius:"), h / 2);
    else if (MSG(id)(g_hlview, S("layer")))
        MSG(void, double)(MSG(id)(g_hlview, S("layer")), S("setCornerRadius:"), h / 2);
    MSG(void)(g_hlwin, S("orderFrontRegardless"));
}

/* On the main thread: brings the mark on the menu bar to the title wanted last (g_hl_want), in the way
   PPCX_MB_HLMODE names (glass, menu, none). */
static void hl_main(void *unused) {
    const char *m = getenv("PPCX_MB_HLMODE");
    int want = g_hl_want;
    (void)unused;
    if (!g_mbmenu || want == g_hl_cur || (m && !strcmp(m, "none"))) {
        g_hl_cur = want;
        return;
    }
    if (!m || !strcmp(m, "glass"))
        hl_overlay(want);
    else if (!strcmp(m, "menu")) {
        id it = want >= 0 && want < g_mb_ntitles ? MSG(id, long)(g_mbmenu, S("itemAtIndex:"), want) : 0;
        if (class_respondsToSelector(object_getClass(g_mbmenu), S("highlightItem:")))
            MSG(void, id)(g_mbmenu, S("highlightItem:"), it);
    } else {
        SEL hs = S("_agent_setHighlighted:");
        if (g_hl_cur >= 0 && g_hl_cur < g_mb_ntitles) {
            id it = MSG(id, long)(g_mbmenu, S("itemAtIndex:"), g_hl_cur);
            if (it && class_respondsToSelector(object_getClass(it), hs)) MSG(void, BOOL)(it, hs, NO);
        }
        if (want >= 0 && want < g_mb_ntitles) {
            id it = MSG(id, long)(g_mbmenu, S("itemAtIndex:"), want);
            if (it && class_respondsToSelector(object_getClass(it), hs)) MSG(void, BOOL)(it, hs, YES);
        }
    }
    if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] highlight %d -> %d\n", g_hl_cur, want);
    g_hl_cur = want;
}

/* title i highlighted (-1: none); any thread */
void appkit_menubar_highlight(int i) {
    extern volatile int g_mainrl_pending;
    if (!g_appkit_on || i == g_hl_want) return;
    g_hl_want = i;
    if (pthread_main_np())
        hl_main(0);
    else {
        dispatch_async_f(dispatch_get_main_queue(), 0, hl_main);
        g_mainrl_pending = 1;
    }
}

/* ---- status items: a guest status item window (NSStatusBar of 10.6, CGSRegisterWindowWithSystemStatusBar) is shown
   as a native NSStatusItem of its width, with the guest window's pixels as its image (a template image when they
   are dark on clear, so the bar tints them like its own). 10.6's window server laid status items out itself; today
   nothing places the guest's window (it stayed at x -67, off screen). Clicks on the native item are handed to the
   guest's window (cgs_win.h). Main thread. ---- */
#define NSI 24

static struct {
    unsigned wid;
    id item;
    double len;
    long hostwin;
    CGRect frame;
    int hl;
    id hll;
} g_si[NSI];

static void sihl_set(int k, int on);
static void si_later(void *);
static int g_si_timer;

static int si_find(unsigned wid) {
    int i;
    for (i = 0; i < NSI; i++)
        if (g_si[i].item && g_si[i].wid == wid) return i;
    return -1;
}

static void si_frame(int k) { /* the item's window frame, top-left global coordinates */
    id b = MSG(id)(g_si[k].item, S("button")), w = b ? MSG(id)(b, S("window")) : 0;
    CGRect r;
    CGRect sb = CGDisplayBounds(CGMainDisplayID());
    if (!w) return;
    r = MSG(CGRect)(w, S("frame"));
    g_si[k].frame = CGRectMake(r.origin.x, sb.size.height - (r.origin.y + r.size.height), r.size.width, r.size.height);
    g_si[k].hostwin = MSG(long)(w, S("windowNumber"));
}

/* The guest's menu extra in window wid as a native status item: made at the first call, then given its width and
   picture (tmpl: a template image, colored by the menu bar). The item's index, or -1. */
int appkit_sitem_set(unsigned wid, double width, CGImageRef img, int tmpl) {
    int k;
    id bar, b;
    if (!pthread_main_np() || !appkit_load() || width <= 0) return -1;
    bar = MSG(id)(C("NSStatusBar"), S("systemStatusBar"));
    if ((k = si_find(wid)) < 0) {
        for (k = 0; k < NSI && g_si[k].item; k++);
        if (k == NSI) return -1;
        g_si[k].item = MSG(id, double)(bar, S("statusItemWithLength:"), width);
        if (!g_si[k].item) return -1;
        MSG(id)(g_si[k].item, S("retain"));
        g_si[k].wid = wid;
        g_si[k].len = width;
        if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[sitem] window %u: a native status item, %.0f wide\n", wid, width);
    }
    if (g_si[k].len != width || !g_si[k].frame.size.height) { /* (the bar lays it out a moment later) */
        if (g_si[k].len != width) {
            MSG(void, double)(g_si[k].item, S("setLength:"), width);
            g_si[k].len = width;
        }
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), 0, si_later);
        if (!g_si_timer) {
            g_si_timer = 1;
            dispatch_after_f(
                dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), &g_si_timer, si_later);
        }
    }
    b = MSG(id)(g_si[k].item, S("button"));
    if (b && img) {
        id im = MSG(id, CGImageRef, CGSize)(MSG(id)(C("NSImage"), S("alloc")), S("initWithCGImage:size:"), img,
            CGSizeMake(width, (double)CGImageGetHeight(img) * width / (double)CGImageGetWidth(img)));
        if (im) {
            MSG(void, BOOL)(im, S("setTemplate:"), tmpl ? YES : NO);
            MSG(void, id)(b, S("setImage:"), im);
            MSG(void, long)(b, S("setImagePosition:"), 1); /* NSImageOnly */
            MSG(void)(im, S("release"));
        }
    }
    si_frame(k);
    if (getenv("PPCX_MB_LOG"))
        fprintf(stderr, "[sitem] window %u: native window %ld at %.0f,%.0f %.0fx%.0f\n", wid, g_si[k].hostwin,
            g_si[k].frame.origin.x, g_si[k].frame.origin.y, g_si[k].frame.size.width, g_si[k].frame.size.height);
    return 0;
}

void appkit_sitem_remove(unsigned wid) {
    int k = si_find(wid);
    if (k < 0 || !pthread_main_np()) return;
    MSG(void, id)(MSG(id)(C("NSStatusBar"), S("systemStatusBar")), S("removeStatusItem:"), g_si[k].item);
    if (g_si[k].hll) MSG(void)(g_si[k].hll, S("release"));
    MSG(void)(g_si[k].item, S("release"));
    memset(&g_si[k], 0, sizeof g_si[k]);
    if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[sitem] window %u: native status item removed\n", wid);
}

/* the guest window of the native status item whose window is hostwin (any thread; the frames are kept fresh by
   appkit_sitem_set), 0 if none */
unsigned appkit_sitem_hit(long hostwin, CGRect *frame) {
    int k;
    for (k = 0; k < NSI; k++)
        if (g_si[k].item && g_si[k].hostwin == hostwin && hostwin) {
            if (frame) *frame = g_si[k].frame;
            return g_si[k].wid;
        }
    return 0;
}

/* the guest window of the native status item at a point (top-left global; any thread): today's status item windows
   are hosted by the menu bar, and their window numbers mean nothing here (4294967296), so clicks are matched by
   place, which only this process's own items can receive in the bar */
unsigned appkit_sitem_at(double x, double y, CGRect *frame) {
    int k;
    for (k = 0; k < NSI; k++)
        if (g_si[k].item) {
            CGRect f = g_si[k].frame;
            if (f.size.width > 0 && x >= f.origin.x && x < f.origin.x + f.size.width && y >= 0 &&
                y < f.origin.y + f.size.height) {
                if (frame) *frame = f;
                return g_si[k].wid;
            }
        }
    return 0;
}

/* the items' frames again (main thread, about once a second: they move as other apps' items come and go) */
void appkit_sitem_refresh(int now_) {
    extern void cgs_sitem_place(void);
    static double last;
    double now = CFAbsoluteTimeGetCurrent();
    int k;
    if ((!now_ && now - last < 1.0) || !pthread_main_np()) return;
    last = now;
    mb_real_frames();
    for (k = 0; k < NSI; k++)
        if (g_si[k].item) {
            si_frame(k);
            if (g_si[k].hl) sihl_set(k, 1);
        }
    cgs_sitem_place();
}

/* p: again every 3 s, for a program that does nothing meanwhile, while it has items */
static void si_later(void *p) {
    int k;
    appkit_sitem_refresh(1);
    if (!p) return;
    for (k = 0; k < NSI && !g_si[k].item; k++);
    if (k == NSI)
        g_si_timer = 0;
    else
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), p, si_later);
}

/* the native item's frame for a guest window (any thread), 0 if it has none */
int appkit_sitem_frame(unsigned wid, CGRect *frame) {
    int k = si_find(wid);
    if (k < 0) return 0;
    *frame = g_si[k].frame;
    return 1;
}

/* Shows status item k pressed or not: the button's highlight and the capsule behind its picture. */
static void sihl_set(int k, int on) {
    id b = k >= 0 && g_si[k].item ? MSG(id)(g_si[k].item, S("button")) : 0, ly;
    if (!b) return;
    if (class_respondsToSelector(object_getClass(b), S("highlight:")))
        MSG(void, BOOL)(b, S("highlight:"), on ? YES : NO);
    /* macOS 26 shows an open menu's item with a capsule behind it; a status item only gets it for a menu AppKit
       itself opened, so the capsule is drawn here: a rounded layer behind the button's picture, dark on a light
       bar and light on a dark one (PPCX_SITEM_NOCAPSULE: none) */
    if (getenv("PPCX_SITEM_NOCAPSULE")) return;
    if (!g_si[k].hll && on) {
        MSG(void, BOOL)(b, S("setWantsLayer:"), YES);
        if (!(ly = MSG(id)(b, S("layer")))) return;
        g_si[k].hll = MSG(id)(C("CALayer"), S("layer"));
        MSG(id)(g_si[k].hll, S("retain"));
        MSG(void, id, unsigned)(ly, S("insertSublayer:atIndex:"), g_si[k].hll, 0);
    }
    if (!g_si[k].hll) return;
    /* the native capsule's height in a 30-point bar */
    {
        CGRect r = MSG(CGRect)(b, S("bounds"));
        double h = 24;
        id ap = MSG(id)(b, S("effectiveAppearance")), nm;
        int dark;
        {
            id ns[2] = {MSG(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSAppearanceNameAqua"),
                MSG(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSAppearanceNameDarkAqua")},
               d2 = ns[1];
            id arr = MSG(id, const id *, unsigned long)(C("NSArray"), S("arrayWithObjects:count:"), ns, 2);
            nm = ap ? MSG(id, id)(ap, S("bestMatchFromAppearancesWithNames:"), arr) : 0;
            dark = nm && MSG(BOOL, id)(nm, S("isEqualToString:"), d2);
        }
        {
            CGColorRef c = CGColorCreateGenericGray(dark ? 1.0 : 0.0, on ? (dark ? 0.22 : 0.12) : 0);
            MSG(void, CGRect)(g_si[k].hll, S("setFrame:"),
                CGRectMake(r.origin.x, r.origin.y + (r.size.height - h) / 2, r.size.width, h));
            MSG(void, double)(g_si[k].hll, S("setCornerRadius:"), h / 2);
            MSG(void, CGColorRef)(g_si[k].hll, S("setBackgroundColor:"), c);
            CGColorRelease(c);
        }
    }
}

/* the button's own tracking of the click ends (mouse up) after the guest's menu opened and takes the pressed look
   (today's capsule) away again: it is set again a moment later, and each refresh while the menu is open */
static void sihl_again(void *p) {
    int k = si_find((unsigned)(uintptr_t)p);
    if (k >= 0 && g_si[k].hl) sihl_set(k, 1);
}

/* On the main thread: status item of a window (p: the window's number, bit 31 for on) pressed or not. */
static void sihl_main(void *p) {
    unsigned wid = (unsigned)(uintptr_t)p & 0x7fffffff;
    int on = ((uintptr_t)p >> 31) & 1, k = si_find(wid);
    if (k < 0) return;
    g_si[k].hl = on;
    sihl_set(k, on);
    if (on) {
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC), dispatch_get_main_queue(),
            (void *)(uintptr_t)wid, sihl_again);
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(),
            (void *)(uintptr_t)wid, sihl_again);
    }
}

/* the native item drawn pressed while the guest's menu for it is open (any thread) */
void appkit_sitem_highlight(unsigned wid, int on) {
    extern volatile int g_mainrl_pending;
    void *p = (void *)(uintptr_t)((wid & 0x7fffffff) | ((uintptr_t)(on ? 1 : 0) << 31));
    if (pthread_main_np())
        sihl_main(p);
    else {
        dispatch_async_f(dispatch_get_main_queue(), p, sihl_main);
        g_mainrl_pending = 1;
    }
}

/* ---- titles drawn as icons (AppleWorks 6's Scripts menu, SetMenuTitleIcon): the guest's drawing of the title,
   from its own bar, as the native item's image (a template image when dark on clear). Set before
   appkit_menubar_set; any thread before the main thread's call. ---- */
static CGImageRef g_mbicon[64];
static double g_mbiconw[64];
static int g_mbicon_gen, g_mbicon_used = -1;

void appkit_menubar_icons(CGImageRef *imgs, const double *widths, const int *tmpl, int n) {
    int i, changed = 0;
    for (i = 0; i < 64; i++) {
        CGImageRef im = i < n ? imgs[i] : 0;
        if (!im && !g_mbicon[i]) continue;
        if (im && g_mbicon[i] && CGImageGetWidth(im) == CGImageGetWidth(g_mbicon[i]) &&
            (g_mbiconw[i] < 0 ? -g_mbiconw[i] : g_mbiconw[i]) == widths[i]) {
            CFDataRef a = CGDataProviderCopyData(CGImageGetDataProvider(im)),
                      b = CGDataProviderCopyData(CGImageGetDataProvider(g_mbicon[i]));
            int same = a && b && CFEqual(a, b);
            if (a) CFRelease(a);
            if (b) CFRelease(b);
            if (same) continue;
        }
        if (g_mbicon[i]) CGImageRelease(g_mbicon[i]);
        g_mbicon[i] = im ? CGImageRetain(im) : 0;
        g_mbiconw[i] = im ? widths[i] : 0;
        if (im && tmpl) g_mbiconw[i] = tmpl[i] ? -widths[i] : widths[i]; /* (negative: a template image) */
        changed = 1;
    }
    if (changed) {
        g_mbicon_gen++;
        if (getenv("PPCX_MB_LOG")) fprintf(stderr, "[menubar] icon titles changed (%d)\n", g_mbicon_gen);
    }
}

/* the icon's own rows (any alpha): cropped at the guest bar's full height, the ink sat where 10.6's 22-point bar
   put it and came out low in today's taller bar, which centres the image. Returns a new reference. */
static CGImageRef mb_trim_rows(CGImageRef im) {
    size_t w = CGImageGetWidth(im), h = CGImageGetHeight(im), bpr = CGImageGetBytesPerRow(im), x, y;
    long top = -1, bot = -1, left = (long)w, right = -1;
    CFDataRef d;
    const UInt8 *p;
    if (CGImageGetBitsPerPixel(im) != 32 || !(d = CGDataProviderCopyData(CGImageGetDataProvider(im))))
        return CGImageRetain(im);
    p = CFDataGetBytePtr(d);
    for (y = 0; y < h && (size_t)CFDataGetLength(d) >= (y + 1) * bpr; y++)
        for (x = 0; x < w; x++)
            if (p[y * bpr + 4 * x] > 8) {
                if (top < 0) top = (long)y;
                bot = (long)y;
                if ((long)x < left) left = (long)x;
                if ((long)x > right) right = (long)x;
            }
    CFRelease(d);
    if (top < 0 || right < left || (top == 0 && bot == (long)h - 1 && left == 0 && right == (long)w - 1))
        return CGImageRetain(im);
    if (getenv("PPCX_MB_LOG"))
        fprintf(stderr, "[menubar] icon trim %zux%zu -> x=%ld..%ld y=%ld..%ld\n", w, h, left, right, top, bot);
    {
        CGImageRef c = CGImageCreateWithImageInRect(im, CGRectMake(left, top, right - left + 1, bot - top + 1));
        return c ? c : CGImageRetain(im);
    }
}

/* titles: the app's name, then its menus' titles left to right (main thread). Returns how many
   were set, or <0. flags 1: make the app front again (an activation). */
int appkit_menubar_set(CFArrayRef titles, u32 flags) {
    id app, menu;
    CFIndex i, n;
    if (!pthread_main_np()) return -2;
    if (!appkit_load()) return -1;
    if (!titles || CFGetTypeID(titles) != CFArrayGetTypeID() || (n = CFArrayGetCount(titles)) < 1) return -3;
    app = MSG(id)(C("NSApplication"), S("sharedApplication"));
    if (g_last && g_mbmenu && CFEqual(g_last, titles) && g_mbicon_used == g_mbicon_gen) {
        if (flags & 1) refront();
        return (int)n;
    }
    g_mbicon_used = g_mbicon_gen;
    if (g_last) CFRelease(g_last);
    g_last = CFArrayCreateCopy(0, titles);
    { /* the application menu shows the process name */
        CFStringRef nm = (CFStringRef)CFArrayGetValueAtIndex(titles, 0);
        id pi = MSG(id)(C("NSProcessInfo"), S("processInfo"));
        if (nm && CFGetTypeID(nm) == CFStringGetTypeID() && CFStringGetLength(nm))
            MSG(void, id)(pi, S("setProcessName:"), (id)nm);
    }
    menu = MSG(id, id)(MSG(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), (id)CFSTR("MainMenu"));
    for (i = 0; i < n; i++) {
        CFStringRef t = (CFStringRef)CFArrayGetValueAtIndex(titles, i);
        id it, sub;
        if (!t || CFGetTypeID(t) != CFStringGetTypeID()) t = CFSTR("");
        it = MSG(id, id, SEL, id)(MSG(id)(C("NSMenuItem"), S("alloc")), S("initWithTitle:action:keyEquivalent:"), (id)t,
            (SEL)0, (id)CFSTR(""));
        sub = MSG(id, id)(MSG(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), (id)t);
        MSG(id, id, SEL, id)(sub, S("addItemWithTitle:action:keyEquivalent:"), (id)CFSTR(" "), (SEL)0, (id)CFSTR(""));
        MSG(void, id)(sub, S("setDelegate:"), mb_delegate());
        if (nm_on()) nm_bar_attach(sub, (int)i);
        MSG(void, id)(it, S("setSubmenu:"), sub);
        if (i < 64 && g_mbicon[i] && !getenv("PPCX_MB_NOICONS")) { /* a title drawn as an icon */
            double wpt = g_mbiconw[i] < 0 ? -g_mbiconw[i] : g_mbiconw[i];
            size_t ow = CGImageGetWidth(g_mbicon[i]);
            CGImageRef ci = mb_trim_rows(g_mbicon[i]);
            double tw = ow ? wpt * (double)CGImageGetWidth(ci) / (double)ow : wpt;
            double th = CGImageGetWidth(ci) ? (double)CGImageGetHeight(ci) * tw / (double)CGImageGetWidth(ci) : 0;
            id im = MSG(id, CGImageRef, CGSize)(
                MSG(id)(C("NSImage"), S("alloc")), S("initWithCGImage:size:"), ci, CGSizeMake(tw, th));
            CGImageRelease(ci);
            if (im) {
                MSG(void, BOOL)(im, S("setTemplate:"), g_mbiconw[i] < 0);
                MSG(void, id)(it, S("setImage:"), im);
                MSG(void, id)(it, S("setTitle:"), (id)CFSTR(""));
                MSG(void)(im, S("release"));
            }
        }
        MSG(void, id)(menu, S("addItem:"), it);
        MSG(void)(sub, S("release"));
        MSG(void)(it, S("release"));
    }
    { /* regular; an agent app (LSUIElement) accessory: no Dock icon, its menus while it is active */
        extern int cgs_ui_element(void);
        long pol = cgs_ui_element() ? 1 : 0;
        if (MSG(long)(app, S("activationPolicy")) != pol) MSG(BOOL, long)(app, S("setActivationPolicy:"), pol);
    }
    if (!g_appkit_on && getenv("PPCX_MB_FINISH")) { /* (it also takes the connection's events from the pump: off) */
        /* without -finishLaunching the bar kept the titles it had first (a never-run NSApplication
           does not see its main menu change). It also installs AppKit's core Apple Event handlers:
           removed, so that open/quit events stay the guest's (a Dock Quit would end ppcx natively). */
        OSErr (*rm)(u32, u32, void *, Boolean), (*get)(u32, u32, void **, void **, Boolean);
        static const u32 ev[] = {'oapp', 'rapp', 'odoc', 'pdoc', 'quit', 'GURL', 'ascr', 0};
        int k;
        MSG(void)(app, S("finishLaunching"));
        *(void **)&rm = dlsym(RTLD_DEFAULT, "AERemoveEventHandler");
        *(void **)&get = dlsym(RTLD_DEFAULT, "AEGetEventHandler");
        for (k = 0; rm && get && ev[k]; k++) {
            u32 cl = ev[k] == 'GURL'   ? 'GURL'
                     : ev[k] == 'ascr' ? 'ascr'
                                       : 'aevt',
                id = ev[k] == 'ascr' ? 'gdut' : ev[k];
            void *h = 0, *rc = 0;
            if (!get(cl, id, &h, &rc, false) && h) rm(cl, id, h, false);
        }
    }
    /* the bar lays itself out again */
    if (g_mbmenu && !getenv("PPCX_MB_NONIL")) MSG(void, id)(app, S("setMainMenu:"), (id)0);
    MSG(void, id)(app, S("setMainMenu:"), menu);
    /* a never-launched NSApplication does not tell the menu bar agent its main menu changed: push it */
    if (class_respondsToSelector(object_getClass(menu), S("_agent_pushMenuBarItems")) && !getenv("PPCX_MB_NOPUSH"))
        MSG(void)(menu, S("_agent_pushMenuBarItems"));
    if (g_mbmenu) MSG(void)(g_mbmenu, S("release"));
    g_mbmenu = menu;
    g_mb_ntitles = (int)n;
    { /* the layout, for the title under a click: the app's name in bold from x 54, titles 20 points apart. PPCX_MB_X0 /
         PPCX_MB_GAP adjust it. */
        id f = MSG(id, double)(C("NSFont"), S("menuBarFontOfSize:"), 0.0);
        id fb = f ? MSG(id, id, unsigned long)(
                        MSG(id)(C("NSFontManager"), S("sharedFontManager")), S("convertFont:toHaveTrait:"), f, 2)
                  : 0;
        const char *e0 = getenv("PPCX_MB_X0"), *eg = getenv("PPCX_MB_GAP");
        double x = e0 ? atof(e0) : 54, gap = eg ? atof(eg) : 20;
        for (i = 0; i < n && i < 64; i++) {
            CFStringRef t = (CFStringRef)CFArrayGetValueAtIndex(titles, i);
            double w = 0;
            if (i < 64 && g_mbicon[i] && !getenv("PPCX_MB_NOICONS"))
                w = g_mbiconw[i] < 0 ? -g_mbiconw[i] : g_mbiconw[i];
            else if (t && CFGetTypeID(t) == CFStringGetTypeID() && (i ? f : (fb ? fb : f))) {
                const void *k[1] = {kCTFontAttributeName}, *v[1] = {i ? f : (fb ? fb : f)};
                CFDictionaryRef at =
                    CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                CFAttributedStringRef as = CFAttributedStringCreate(0, t, at);
                CTLineRef line = as ? CTLineCreateWithAttributedString(as) : 0;
                w = line ? CTLineGetTypographicBounds(line, 0, 0, 0) : 0;
                if (line) CFRelease(line);
                if (as) CFRelease(as);
                CFRelease(at);
            }
            g_mb_title_left[i] = x - gap / 2;
            g_mb_title_right[i] = x + w + gap / 2;
            g_mb_text_left[i] = x;
            g_mb_text_right[i] = x + w;
            x += w + gap;
        }
    }
    if (!g_appkit_on) {
        /* what -[NSApplication finishLaunching] does for the bar (the launch belongs to the guest) */
        id pres = C("NSMenuBarPresentationInstance");
        if (pres && class_respondsToSelector(object_getClass(pres), S("_setSystemUIMode:withOptions:")) &&
            !getenv("PPCX_MB_NOUIMODE"))
            MSG(void, long, unsigned long)(pres, S("_setSystemUIMode:withOptions:"), 0, 0);
        g_appkit_on = 1;
        refront();
    } else {
        /* new titles: AppKit lays out the bar again only when the app (re)activates (never run, it does
           not see its own menu change). PPCX_MB_NOREFRONT=1: not. Only while active: a bar changed in the
           background (AppleWorks' with its Open dialog up, republished again and again) made the app front
           and took every click on another app's window back. Its bar is laid out when it is activated. */
        if ((flags & 1) || (!getenv("PPCX_MB_NOREFRONT") && MSG(BOOL)(app, S("isActive")))) refront();
    }
    if (getenv("PPCX_MB_LOG")) {
        id mm = MSG(id)(app, S("mainMenu"));
        fprintf(stderr,
            "[menubar] %ld titles set, NSApp active %d running %d, main menu %p (%ld items), presentation class %p\n",
            (long)n, (int)MSG(BOOL)(app, S("isActive")), (int)MSG(BOOL)(app, S("isRunning")), (void *)mm,
            mm ? MSG(long)(mm, S("numberOfItems")) : -1L, (void *)C("NSMenuBarPresentationInstance"));
    }
    return (int)n;
}

/* the Dock tile: the guest bundle's icon (Info.plist CFBundleIconFile in Contents/Resources), not ppcx's
   generic executable icon. g_exe_path is .../X.app/Contents/MacOS/X. */
static void dock_icon(void) {
    char b[1100];
    CFDictionaryRef info = guest_info_any(b, sizeof b);
    CFStringRef icon = 0;
    char ic[256] = "";
    if (info) icon = CFDictionaryGetValue(info, CFSTR("CFBundleIconFile"));
    if (icon && CFGetTypeID(icon) == CFStringGetTypeID())
        CFStringGetCString(icon, ic, sizeof ic, kCFStringEncodingUTF8);
    if (info) CFRelease(info);
    if (!ic[0]) return;
    {
        char path[1600];
        id img, app;
        CFStringRef ps;
        snprintf(path, sizeof path, "%s/Resources/%s%s", b, ic, strchr(ic, '.') ? "" : ".icns");
        ps = CFStringCreateWithCString(0, path, kCFStringEncodingUTF8);
        img = MSG(id)(C("NSImage"), S("alloc"));
        img = MSG(id, id)(img, S("initWithContentsOfFile:"), (id)ps);
        CFRelease(ps);
        app = MSG(id)(C("NSApplication"), S("sharedApplication"));
        if (img && app) MSG(void, id)(app, S("setApplicationIconImage:"), img);
        TR(1, "[appkit] Dock icon %s: %s\n", path, img ? "set" : "not loaded");
    }
}

/* Launch Services' record of this process gets the guest bundle's identity:
   identifier, name, signature, bundle path and executable. Without it LS took the process for a bare Unix
   executable: a click on its Dock tile while it was hidden revealed ppcx's file in the Finder instead of
   bringing the app back, and opening the app's bundle again could not find the running one. */
static void ls_identity(void) {
    char contents[1100];
    CFDictionaryRef gi = guest_info_any(contents, sizeof contents);
    CFTypeRef (*mk)(CFAllocatorRef, pid_t);
    int (*set)(int, CFTypeRef, CFStringRef, CFTypeRef, void *);
    CFTypeRef asn;
    static const char *keys[][2] = {{"CFBundleIdentifier", "CFBundleIdentifier"}, {"CFBundleName", "CFBundleName"},
        {"CFBundleName", "LSDisplayName"}, {"CFBundleSignature", "CFBundleSignature"}};
    int k;
    *(void **)&mk = dlsym(RTLD_DEFAULT, "_LSASNCreateWithPid");
    *(void **)&set = dlsym(RTLD_DEFAULT, "_LSSetApplicationInformationItem");
    { /* In our wrapper bundle Launch Services knows the process by the wrapper (main.c: reexec_as_guest gives
         this side the wrapper's CFProcessPath), whose identifier is org.behistun.ppcx.<the guest's>: the
         identifier, name and signature are the guest's again (Apple Events and scripts address the app by
         them); the bundle path stays the wrapper's (the Dock's tile after the app quits). */
        char me[2048];
        uint32_t sz = sizeof me;
        if (!_NSGetExecutablePath(me, &sz) && strstr(me, "/Library/Caches/ppcx/apps/")) {
            CFTypeRef asn;
            if (gi && mk && set && !getenv("PPCX_NO_WRAPPATH") && (asn = mk(0, getpid()))) {
                for (k = 0; k < 4; k++) {
                    CFStringRef sk = CFStringCreateWithCString(0, keys[k][0], kCFStringEncodingUTF8),
                                dk = CFStringCreateWithCString(0, keys[k][1], kCFStringEncodingUTF8);
                    CFTypeRef v = CFDictionaryGetValue(gi, sk);
                    if (!v && k == 2) v = CFDictionaryGetValue(gi, CFSTR("CFBundleExecutable"));
                    if (v) {
                        int r = set(-2, asn, dk, v, 0);
                        TR(1, "[appkit] Launch Services %s of the wrapper: the guest's (%d)\n", keys[k][1], r);
                    }
                    CFRelease(sk);
                    CFRelease(dk);
                }
                CFRelease(asn);
            }
            if (gi) CFRelease(gi);
            return;
        }
    }
    if (!gi || !mk || !set || getenv("PPCX_NO_LSIDENT") || !(asn = mk(0, getpid()))) {
        if (gi) CFRelease(gi);
        return;
    }
    for (k = 0; k < 4; k++) {
        CFStringRef sk = CFStringCreateWithCString(0, keys[k][0], kCFStringEncodingUTF8),
                    dk = CFStringCreateWithCString(0, keys[k][1], kCFStringEncodingUTF8);
        CFTypeRef v = CFDictionaryGetValue(gi, sk);
        if (!v && k == 2) v = CFDictionaryGetValue(gi, CFSTR("CFBundleExecutable"));
        if (v) set(-2, asn, dk, v, 0);
        CFRelease(sk);
        CFRelease(dk);
    }
    if (!is_cfm_info(gi)) { /* (a CFM file's wrapper path is not its bundle: none) */
        char bp[1100], *e;
        const char *ge = getenv("OAH_GUEST_EXE");
        CFStringRef b, x;
        /* .../X.app */
        snprintf(bp, sizeof bp, "%s", contents);
        if ((e = strrstr(bp, ".app/Contents"))) e[4] = 0;
        b = CFStringCreateWithCString(0, bp, kCFStringEncodingUTF8);
        x = CFStringCreateWithCString(0, ge && *ge ? ge : g_exe_path, kCFStringEncodingUTF8);
        if (b) {
            set(-2, asn, CFSTR("LSBundlePath"), b, 0);
            CFRelease(b);
        }
        if (x) {
            set(-2, asn, CFSTR("CFBundleExecutablePath"), x, 0);
            CFRelease(x);
        }
        TR(1, "[appkit] Launch Services identity: %s\n", bp);
    }
    CFRelease(asn);
    CFRelease(gi);
}

/* Hide / show from outside (the Dock menu's Hide, another app's Hide Others, Show All) reach the native
   NSApplication: its notifications hide or show the guest's windows (cgs.c), and Launch Services' hidden
   flag is polled as a backstop. */
void cgs_app_hide(int hide);

static void hide_note(CFNotificationCenterRef c, void *o, CFNotificationName n, const void *obj, CFDictionaryRef u) {
    (void)c;
    (void)o;
    (void)obj;
    (void)u;
    TR(1, "[appkit] %s\n",
        CFStringGetCStringPtr(n, kCFStringEncodingUTF8) ? CFStringGetCStringPtr(n, kCFStringEncodingUTF8) : "(note)");
    cgs_app_hide(CFEqual(n, CFSTR("NSApplicationWillHideNotification")) ? 1 : 0);
}

static void *ls_hidden_thread(void *arg) {
    CFTypeRef (*getasn)(void);
    CFTypeRef (*copyitem)(int, CFTypeRef, CFStringRef);
    CFStringRef *hk;
    int last = -1;
    (void)arg;
    *(void **)&getasn = dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
    *(void **)&copyitem = dlsym(RTLD_DEFAULT, "_LSCopyApplicationInformationItem");
    hk = (CFStringRef *)dlsym(RTLD_DEFAULT, "_kLSApplicationIsHiddenKey");
    if (!getasn || !copyitem || !hk || !*hk) return 0;
    extern int cgs_check_minimized(void);
    for (;;) {
        CFTypeRef asn, v;
        int h, any_min;
        any_min = cgs_check_minimized();
        usleep(any_min ? 150000 : 500000);
        if (!(asn = getasn())) continue;
        v = copyitem(-2, asn, *hk);
        h = v == (CFTypeRef)kCFBooleanTrue;
        if (v) CFRelease(v);
        if (last >= 0 && h != last) cgs_app_hide(h); /* (cgs_app_hide ignores a state it is already in) */
        last = h;
    }
    return 0;
}

/* ---- the Dock menu: built when the Dock asks (applicationDockMenu: of our NSApplication's delegate)
   from the guest's windows (cgs_dock_windows) and the guest's own Dock menu items, fetched by the
   event pump (cgs_win.h dock_poll); a choice is left for the pump, which runs guest code. ---- */
static CFArrayRef g_dk_items; /* [title, flags (1 enabled, 2 separator)] */
static volatile ga_t g_dk_wid;
static volatile int g_dk_item = -1, g_dk_asked;

void appkit_dock_items(CFArrayRef items) {
    if (g_dk_items) CFRelease(g_dk_items);
    g_dk_items = items ? CFArrayCreateCopy(0, items) : 0;
}

int appkit_dock_take(ga_t *wid, int *item, int *asked) {
    int r = 0;
    if (g_dk_wid) {
        *wid = g_dk_wid;
        g_dk_wid = 0;
        r = 1;
    }
    if (g_dk_item >= 0) {
        *item = g_dk_item;
        g_dk_item = -1;
        r = 1;
    }
    *asked = g_dk_asked;
    g_dk_asked = 0;
    return r;
}

void cgs_dock_windows(CFMutableArrayRef out);
void cgs_ev_wake(void);

static void dock_chose(id self, SEL _c, id item) {
    long tag = MSG(long)(item, S("tag"));
    (void)self;
    (void)_c;
    if (tag > 0)
        g_dk_wid = ga_of(tag);
    else
        g_dk_item = (int)(-tag - 1);
    refront();
    cgs_ev_wake();
}

/* The Dock's menu for the app (applicationDockMenu:): its windows with a check mark at the front one, as Mac OS X
   put them there. */
static id dock_menu(id self, SEL _c, id sender) {
    CFMutableArrayRef ws = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    id m = MSG(id, id)(MSG(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), (id)CFSTR("Dock"));
    CFIndex i, nw;
    (void)_c;
    (void)sender;
    MSG(void, BOOL)(m, S("setAutoenablesItems:"), NO);
    cgs_dock_windows(ws);
    nw = CFArrayGetCount(ws);
    for (i = 0; i < nw; i++) {
        CFArrayRef e = CFArrayGetValueAtIndex(ws, i);
        int wid = 0;
        id it;
        CFNumberGetValue(CFArrayGetValueAtIndex(e, 1), kCFNumberSInt32Type, &wid);
        it = MSG(id, id, SEL, id)(m, S("addItemWithTitle:action:keyEquivalent:"), (id)CFArrayGetValueAtIndex(e, 0),
            S("ppcxDock:"), (id)CFSTR(""));
        MSG(void, id)(it, S("setTarget:"), self);
        MSG(void, long)(it, S("setTag:"), wid);
    }
    CFRelease(ws);
    if (g_dk_items && CFArrayGetCount(g_dk_items)) {
        if (nw) MSG(void, id)(m, S("addItem:"), MSG(id)(C("NSMenuItem"), S("separatorItem")));
        for (i = 0; i < CFArrayGetCount(g_dk_items); i++) {
            CFArrayRef e = CFArrayGetValueAtIndex(g_dk_items, i);
            int fl = 0;
            id it;
            CFNumberGetValue(CFArrayGetValueAtIndex(e, 1), kCFNumberIntType, &fl);
            if (fl & 8) continue; /* hidden item */
            if (fl & 2) {
                MSG(void, id)(m, S("addItem:"), MSG(id)(C("NSMenuItem"), S("separatorItem")));
                continue;
            }
            it = MSG(id, id, SEL, id)(m, S("addItemWithTitle:action:keyEquivalent:"), (id)CFArrayGetValueAtIndex(e, 0),
                S("ppcxDock:"), (id)CFSTR(""));
            MSG(void, id)(it, S("setTarget:"), self);
            MSG(void, long)(it, S("setTag:"), -(long)i - 1);
            MSG(void, BOOL)(it, S("setEnabled:"), (fl & 1) ? YES : NO);
            if (fl & 4) MSG(void, long)(it, S("setState:"), 1);
        }
    }
    TR(1, "[appkit] Dock menu asked: %ld windows, %ld items\n", (long)nw,
        g_dk_items ? (long)CFArrayGetCount(g_dk_items) : 0L);
    g_dk_asked = 1; /* (the guest's items are fetched again for next time) */
    cgs_ev_wake();
    return MSG(id)(m, S("autorelease"));
}

static unsigned long dock_should_terminate(id self, SEL _c, id sender) {
    extern void aen_send_quit(void);
    (void)self;
    (void)_c;
    (void)sender;
    if (getenv("PPCX_AETRACE") || getenv("PPCX_EVTRACE"))
        fprintf(stderr, "[appkit] applicationShouldTerminate: -> forwarding aevt/quit\n");
    aen_send_quit();
    return 0; /* NSTerminateCancel: let the guest app quit cleanly (saving docs, etc.) */
}

/* application:openFiles: - files dropped on the Dock tile, or opened with the app from the Finder, go to the guest
   as an open event. */
static void dock_open_files(id self, SEL _c, id app, id files) {
    extern void aen_open_paths(const char *);
    CFIndex i, n;
    CFMutableStringRef joined;
    (void)self;
    (void)_c;
    if (files && CFGetTypeID((CFTypeRef)files) == CFArrayGetTypeID() && (n = CFArrayGetCount((CFArrayRef)files)) > 0) {
        joined = CFStringCreateMutable(0, 0);
        for (i = 0; i < n; i++) {
            CFTypeRef it = CFArrayGetValueAtIndex((CFArrayRef)files, i);
            if (it && CFGetTypeID(it) == CFStringGetTypeID()) {
                if (CFStringGetLength(joined)) CFStringAppend(joined, CFSTR("\n"));
                CFStringAppend(joined, (CFStringRef)it);
            }
        }
        if (joined && CFStringGetLength(joined)) {
            CFIndex cap = CFStringGetMaximumSizeForEncoding(CFStringGetLength(joined), kCFStringEncodingUTF8) + 1;
            char *buf = malloc((size_t)cap);
            if (buf && CFStringGetCString(joined, buf, cap, kCFStringEncodingUTF8)) {
                if (getenv("PPCX_AETRACE") || getenv("PPCX_EVTRACE"))
                    fprintf(stderr, "[appkit] application:openFiles: -> odoc: %s\n", buf);
                aen_open_paths(buf);
            }
            free(buf);
        }
        if (joined) CFRelease(joined);
    }
    if (app) MSG(void, unsigned long)(app, S("replyToOpenOrPrint:"), 0); /* NSApplicationDelegateReplySuccess */
}

static BOOL dock_open_file(id self, SEL _c, id app, id file) {
    extern void aen_open_paths(const char *);
    (void)self;
    (void)_c;
    (void)app;
    if (file && CFGetTypeID((CFTypeRef)file) == CFStringGetTypeID()) {
        CFIndex cap =
            CFStringGetMaximumSizeForEncoding(CFStringGetLength((CFStringRef)file), kCFStringEncodingUTF8) + 1;
        char *buf = malloc((size_t)cap);
        if (buf && CFStringGetCString((CFStringRef)file, buf, cap, kCFStringEncodingUTF8)) {
            if (getenv("PPCX_AETRACE") || getenv("PPCX_EVTRACE"))
                fprintf(stderr, "[appkit] application:openFile: -> odoc: %s\n", buf);
            aen_open_paths(buf);
            free(buf);
            return YES;
        }
        free(buf);
    }
    return NO;
}

static void dock_open_urls(id self, SEL _c, id app, id urls) {
    CFIndex i, n;
    CFMutableArrayRef paths;
    (void)_c;
    if (!urls || CFGetTypeID((CFTypeRef)urls) != CFArrayGetTypeID() || !(n = CFArrayGetCount((CFArrayRef)urls))) return;
    paths = CFArrayCreateMutable(0, n, &kCFTypeArrayCallBacks);
    for (i = 0; i < n; i++) {
        id u = (id)CFArrayGetValueAtIndex((CFArrayRef)urls, i);
        id p = u ? MSG(id)(u, S("path")) : 0;
        if (p) CFArrayAppendValue(paths, (CFTypeRef)p);
    }
    dock_open_files(self, 0, app, (id)paths);
    CFRelease(paths);
}

static void app_did_active(id self, SEL _c, id note) {
    extern void cgs_blue_mb_set(int);
    (void)self;
    (void)_c;
    (void)note;
    if (g_blue) cgs_blue_mb_set(1);
}

static void app_did_resign(id self, SEL _c, id note) {
    extern void cgs_blue_mb_set(int);
    (void)self;
    (void)_c;
    (void)note;
    if (g_blue) cgs_blue_mb_set(0);
}

static void app_screen_changed(id self, SEL _c, id note) {
    void appkit_notch_refresh(void);
    (void)self;
    (void)_c;
    (void)note;
    if (g_blue) appkit_notch_refresh();
}

static void dock_menu_init(void) {
    Class c = objc_allocateClassPair((Class)C("NSObject"), "PPCXAppDelegate", 0);
    id app = MSG(id)(C("NSApplication"), S("sharedApplication")), d;
    if (!c) return;
    class_addMethod(c, S("applicationDockMenu:"), (IMP)dock_menu, "@@:@");
    class_addMethod(c, S("applicationDidBecomeActive:"), (IMP)app_did_active, "v@:@");
    class_addMethod(c, S("applicationDidResignActive:"), (IMP)app_did_resign, "v@:@");
    class_addMethod(c, S("applicationDidChangeScreenParameters:"), (IMP)app_screen_changed, "v@:@");
    class_addMethod(c, S("applicationShouldTerminate:"), (IMP)dock_should_terminate, "Q@:@");
    class_addMethod(c, S("application:openFiles:"), (IMP)dock_open_files, "v@:@@");
    class_addMethod(c, S("application:openFile:"), (IMP)dock_open_file, "c@:@@");
    class_addMethod(c, S("application:openURLs:"), (IMP)dock_open_urls, "v@:@@");
    class_addMethod(c, S("ppcxDock:"), (IMP)dock_chose, "v@:@");
    objc_registerClassPair(c);
    d = MSG(id)(MSG(id)((id)c, S("alloc")), S("init"));
    MSG(void, id)(app, S("setDelegate:"), d);
}

/* At start-up (main thread): the app's name alone until the guest's titles are known. */
void appkit_start(const char *name) {
    CFStringRef s;
    CFArrayRef a;
    if (!pthread_main_np() || g_appkit_on) return;
    s = CFStringCreateWithCString(0, name && *name ? name : "ppcx", kCFStringEncodingUTF8);
    if (!s) return;
    { /* the bar's application menu shows Launch Services' name for the process: the guest's, not "ppcx" */
        CFTypeRef (*cur)(void);
        int (*set)(int, CFTypeRef, CFStringRef, CFTypeRef, void *);
        *(void **)&cur = dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
        *(void **)&set = dlsym(RTLD_DEFAULT, "_LSSetApplicationInformationItem");
        if (cur && set) {
            CFTypeRef asn = cur();
            if (asn) {
                set(-2, asn, CFSTR("LSDisplayName"), s, 0);
                set(-2, asn, CFSTR("CFBundleName"), s, 0);
            }
        }
    }
    a = CFArrayCreate(0, (const void **)&s, 1, &kCFTypeArrayCallBacks);
    CFRelease(s);
    if (a) {
        appkit_menubar_set(a, 0);
        CFRelease(a);
    }
    if (!getenv("PPCX_NO_DOCKICON")) dock_icon();
    if (!getenv("PPCX_NO_DOCKMENU")) dock_menu_init();
    ls_identity();
    if (!getenv("PPCX_NO_APPHIDE")) {
        pthread_t th;
        CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), 0, hide_note,
            CFSTR("NSApplicationWillHideNotification"), 0, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), 0, hide_note,
            CFSTR("NSApplicationDidUnhideNotification"), 0, CFNotificationSuspensionBehaviorDeliverImmediately);
        if (!pthread_create(&th, 0, ls_hidden_thread, 0)) pthread_detach(th);
    }
}

/* The height of this Mac's menu bar (points): 10.6 used 22; macOS 26+ draws 30, more on a display
   with a camera housing. 0 when AppKit cannot say. PPCX_MBARH=n sets it. */
typedef struct {
    double top, left, bottom, right;
} insets_t;

/* The height of this Mac's menu bar in points (more than Mac OS X's 22 on a display with a camera housing), asked
   once. 0 when AppKit can't say; PPCX_MBARH sets it. */
int appkit_menubar_height(void) {
    static int h = -1;
    id arr, scr, app, mm;
    CGRect f, v;
    double h1 = 0, h2 = 0, h3 = 0, m;
    if (h >= 0) return h;
    if (getenv("PPCX_MBARH")) return h = atoi(getenv("PPCX_MBARH"));
    if (!appkit_load() || !pthread_main_np()) return 0;
    arr = MSG(id)(C("NSScreen"), S("screens"));
    if (!arr || !CFArrayGetCount((CFArrayRef)arr)) return 0;
    scr = (id)CFArrayGetValueAtIndex((CFArrayRef)arr, 0); /* the first screen has the menu bar */
    f = MSG(CGRect)(scr, S("frame"));
    v = MSG(CGRect)(scr, S("visibleFrame"));
    h1 = (f.origin.y + f.size.height) - (v.origin.y + v.size.height);
    if (class_respondsToSelector(object_getClass(scr), S("safeAreaInsets")))
        h2 = MSG(insets_t)(scr, S("safeAreaInsets")).top;
    app = MSG(id)(C("NSApplication"), S("sharedApplication"));
    mm = app ? MSG(id)(app, S("mainMenu")) : 0;
    if (mm && class_respondsToSelector(object_getClass(mm), S("menuBarHeight")))
        h3 = MSG(double)(mm, S("menuBarHeight"));
    m = h1 > h2 ? h1 : h2;
    if (h3 > m) m = h3;
    if (m < 0 || m > 200) m = 0;
    h = (int)(m + 0.999);
    if (getenv("PPCX_MB_LOG"))
        fprintf(stderr, "[menubar] height: screen %.1f, safe area %.1f, menu %.1f -> %d\n", h1, h2, h3, h);
    return h;
}

/* Classic draws its own menu bar at the very top of the main display: on a MacBook with a camera housing, behind it.
   macOS has every resolution of such a display a second time, ending below the housing (1512 x 982 and 1512 x 945): use
   that one until Classic ends. PPCX_NOTCH=n: a housing n points high (for tests), 0: leave the display alone. ponytail:
   looked at once, when Classic starts; a MacBook display that becomes the main one later keeps its resolution. */
extern volatile int g_mainrl_pending;
int g_notch_top;
static id g_notch_win;
static int g_notch_shown;
static Class ppcx_win_class(void);

/* On the main thread, for Classic on a display with a camera housing: Mac OS 9's screen starts below the housing,
   and a black window covers the strip above. vp: show it or not. */
static void notch_bar_main(void *vp) {
    int show = (int)(intptr_t)vp;
    double cur_top = 0;
    CGRect sb = CGRectZero, fr;
    id arr, scr = nil;
    if (!g_blue || !appkit_load()) return;
    int prev = g_notch_top;
    if (getenv("PPCX_NOTCH")) {
        cur_top = atoi(getenv("PPCX_NOTCH"));
        sb = CGDisplayBounds(CGMainDisplayID());
    } else if (CGDisplayIsBuiltin(CGMainDisplayID()) && (arr = MSG(id)(C("NSScreen"), S("screens"))) &&
               CFArrayGetCount((CFArrayRef)arr)) {
        scr = (id)CFArrayGetValueAtIndex((CFArrayRef)arr, 0);
        sb = MSG(CGRect)(scr, S("frame"));
        if (class_respondsToSelector(object_getClass(scr), S("safeAreaInsets")))
            cur_top = MSG(insets_t)(scr, S("safeAreaInsets")).top;
    }
    if (cur_top < 0) cur_top = 0;
    g_notch_top = cur_top > 0 ? (int)(cur_top + 0.5) : 0;
    if (g_notch_top != prev) {
        extern void cgs_blue_reframe_all(void);
        cgs_blue_reframe_all();
    }
    if (!show || cur_top <= 0) {
        if (g_notch_win) MSG(void, id)(g_notch_win, S("orderOut:"), nil);
        return;
    }
    fr = CGRectMake(sb.origin.x, sb.origin.y + sb.size.height - cur_top, sb.size.width, cur_top);
    if (!g_notch_win) {
        id nw = MSG(id, CGRect, unsigned long, unsigned long, BOOL)(
            MSG(id)((id)ppcx_win_class(), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), fr, 0, 2, NO);
        if (nw) {
            MSG(void, BOOL)(nw, S("setOpaque:"), YES);
            MSG(void, id)(nw, S("setBackgroundColor:"), MSG(id)(C("NSColor"), S("blackColor")));
            MSG(void, BOOL)(nw, S("setHasShadow:"), NO);
            MSG(void, long)(nw, S("setLevel:"), 25);
            MSG(void, unsigned long)(nw, S("setCollectionBehavior:"), 1 | 8 | 16 | 64);
            MSG(void, BOOL)(nw, S("setReleasedWhenClosed:"), NO);
            g_notch_win = nw;
        }
    }
    if (!g_notch_win) return;
    MSG(void, id)(g_notch_win, S("orderOut:"), nil);
    MSG(void, CGRect, BOOL)(g_notch_win, S("setFrame:display:"), fr, YES);
    MSG(void)(g_notch_win, S("orderFrontRegardless"));
}

void appkit_notch_bar(int show) {
    if (!g_blue) return;
    show = show ? 1 : 0;
    if (!show && !g_notch_shown) return;
    g_notch_shown = show;
    if (pthread_main_np())
        notch_bar_main((void *)(intptr_t)show);
    else {
        dispatch_async_f(dispatch_get_main_queue(), (void *)(intptr_t)show, notch_bar_main);
        g_mainrl_pending = 1;
    }
}

static void notch_bar_refresh_cb(void *vp) {
    (void)vp;
    notch_bar_main((void *)(intptr_t)g_notch_shown);
}

static void notch_wake_main(void *vp) {
    (void)vp;
    dispatch_async_f(dispatch_get_main_queue(), 0, notch_bar_refresh_cb);
    g_mainrl_pending = 1;
}

static void notch_disp_cb(CGDirectDisplayID d, CGDisplayChangeSummaryFlags f, void *u) {
    (void)d;
    (void)u;
    if (!(f & kCGDisplayBeginConfigurationFlag) && g_blue) {
        notch_wake_main(0);
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 350000000LL), dispatch_get_global_queue(0, 0), 0, notch_wake_main);
    }
}

void appkit_notch_refresh(void) {
    static int reg;
    if (!g_blue) return;
    if (!reg) {
        reg = 1;
        CGDisplayRegisterReconfigurationCallback(notch_disp_cb, 0);
    }
    /* Defer to the next main-queue turn, plus a 350ms global-queue wakeup that sets g_mainrl_pending
       so TruBlueEnvironment drains the main queue even after WindowServer finishes re-laying out windows. */
    notch_wake_main(0);
    dispatch_after_f(
        dispatch_time(DISPATCH_TIME_NOW, 350000000LL), dispatch_get_global_queue(0, 0), 0, notch_wake_main);
}

void appkit_notch_check(void) {
    static int (*gb)(u32, u32, CGRect *);
    extern u32 cgs_native_cid(void);
    CGRect b;
    long wn;
    if (!g_blue || !g_notch_shown || !g_notch_win || g_notch_top <= 0) return;
    if (!gb) *(void **)&gb = dlsym(RTLD_DEFAULT, "CGSGetWindowBounds");
    wn = MSG(long)(g_notch_win, S("windowNumber"));
    if (gb && wn > 0 && gb(cgs_native_cid(), (u32)wn, &b) == 0 && fabs(b.origin.y) > 1.0) notch_bar_main((void *)1);
}

void appkit_below_notch(void) {
    CGDirectDisplayID d = CGMainDisplayID();
    double top = 0;
    id arr, scr;
    if (getenv("PPCX_NOTCH"))
        top = atoi(getenv("PPCX_NOTCH"));
    else if (CGDisplayIsBuiltin(d) && dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_LAZY) &&
             (arr = MSG(id)(C("NSScreen"), S("screens"))) && CFArrayGetCount((CFArrayRef)arr)) {
        scr = (id)CFArrayGetValueAtIndex((CFArrayRef)arr, 0);
        if (class_respondsToSelector(object_getClass(scr), S("safeAreaInsets")))
            top = MSG(insets_t)(scr, S("safeAreaInsets")).top;
    }
    g_notch_top = top > 0 ? (int)(top + 0.5) : 0;
    if (g_notch_top > 0) {
        fprintf(stderr, "[notch] camera housing of %d points: overlay mode (display mode unchanged)\n", g_notch_top);
    }
}

/* HideMenuBar / ShowMenuBar from the guest (Kid Pix at launch): the guest's bar is not on screen
   (AppKit's is), so hide and show this Mac's bar and Dock with the host's own calls, on the main
   thread, as Rosetta's did (rhost: the host's HideMenuBar). PPCX_NO_HOSTHIDEMB=1: the bar stays. */
extern volatile int g_mainrl_pending;

static void hostmb_main(void *p) {
    static void (*hm)(void), (*sm)(void);
    if (!hm) {
        void *h = dlopen("/System/Library/Frameworks/Carbon.framework/Carbon", RTLD_LAZY | RTLD_GLOBAL);
        if (h) {
            *(void **)&hm = dlsym(h, "HideMenuBar");
            *(void **)&sm = dlsym(h, "ShowMenuBar");
        }
    }
    if (p && hm)
        hm();
    else if (!p && sm)
        sm();
    if (getenv("PPCX_MB_LOG"))
        fprintf(stderr, "[menubar] host %s (%p)\n", p ? "HideMenuBar" : "ShowMenuBar", p ? (void *)hm : (void *)sm);
}

void appkit_host_menubar(int hide) {
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_HOSTHIDEMB") || getenv("PPCX_NOAPPKIT") ? 1 : 0;
    if (off) return;
    if (pthread_main_np())
        hostmb_main(hide ? (void *)1 : 0);
    else {
        dispatch_async_f(dispatch_get_main_queue(), hide ? (void *)1 : 0, hostmb_main);
        g_mainrl_pending = 1;
    }
}

static void uimode_main(void *p) {
    unsigned long po = (unsigned long)(uintptr_t)p;
    id app = appkit_load() ? MSG(id)(C("NSApplication"), S("sharedApplication")) : 0;
    if (app) MSG(void, unsigned long)(app, S("setPresentationOptions:"), po);
}

void appkit_set_ui_mode(u32 mode, u32 opts) {
    /* Carbon SetSystemUIMode -> NSApplicationPresentationOptions:
       1=AutoHideDock, 2=HideDock, 4=AutoHideMenuBar, 8=HideMenuBar */
    unsigned long po = 0;
    int autoshow = (opts & 1u) != 0; /* kUIOptionAutoShowMenuBar */
    if (getenv("PPCX_NO_HOSTHIDEMB") || getenv("PPCX_NOAPPKIT")) return;
    if (g_blue) { /* Classic: NSApp doesn't know that it is in front, and keeps the options for later */
        int (*f)(u32, u32) = (int (*)(u32, u32))dlsym(RTLD_DEFAULT, "SetSystemUIMode");
        int e = f ? f(mode, opts) : -1;
        fprintf(stderr, "ppcx: [cgs] SetSystemUIMode(%u, %u) = %d\n", mode, opts, e);
        return;
    }
    if (mode == 1)
        po = 1; /* kUIModeContentSuppressed */
    else if (mode == 2)
        po = 2; /* kUIModeContentHidden */
    else if (mode == 3)
        po = autoshow ? (1 | 4) : (2 | 8); /* kUIModeAllHidden */
    else if (mode == 4)
        po = 1 | 4; /* kUIModeAllSuppressed */
    if (pthread_main_np())
        uimode_main((void *)(uintptr_t)po);
    else {
        dispatch_async_f(dispatch_get_main_queue(), (void *)(uintptr_t)po, uimode_main);
        g_mainrl_pending = 1;
    }
}

/* Events AppKit took for itself: its connection source stays on the main run loop's default mode
   after a menu tracking of its own (a second title opened in the native bar), and each pass of
   cgs_mainrl_drain then read the window server's events into NSApp's queue, which nobody empties:
   the guest got no more clicks (TextWrangler's second menu stayed open). Mouse, key and scroll
   events in that queue go to the guest's (put); AppKit's own (activation, system-defined) go to
   NSApp's sendEvent:. Main thread, outside AppKit's tracking. PPCX_NO_APPKIT_EVTAKE=1: not. */
int appkit_take_events(void (*put)(CGEventRef)) {
    static int off = -1;
    static id until;
    id app, ev, mode = (id)CFSTR("kCFRunLoopDefaultMode");
    void *pool;
    int n = 0;
    extern void *objc_autoreleasePoolPush(void);
    extern void objc_autoreleasePoolPop(void *);
    if (off < 0) off = getenv("PPCX_NO_APPKIT_EVTAKE") ? 1 : 0;
    if (off || !g_appkit_on || g_mb_tracking || !pthread_main_np()) return 0;
    if (!(app = MSG(id)(C("NSApplication"), S("sharedApplication")))) return 0;
    if (!until) until = MSG(id)(MSG(id)(C("NSDate"), S("distantPast")), S("retain"));
    pool = objc_autoreleasePoolPush();
    /* (the input context follows the app's activity, looked at every 250 ms at most: appkit_is_active asks Launch
       Services over XPC, and at every pass of the event pump that was ~4% of Word's main thread while idle) */
    {
        void textin_activate(int);
        int textin_on(void);
        static uint64_t last;
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (textin_on() && now - last >= 250000000ull) {
            last = now;
            textin_activate(appkit_is_active());
        }
    }
    while (n < 256 && (ev = MSG(id, unsigned long long, id, id, BOOL)(
                           app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0ull, until, mode, 1))) {
        long ty = MSG(long)(ev, S("type"));
        CGEventRef cg;
        n++;
        int tk;
        /* (textin.c: taken by an input method) */
        {
            int textin_key(id, long);
            if ((tk = textin_key(ev, ty)) == 1) continue;
        }
        if (((ty >= 1 && ty <= 12) || ty == 22 || ty == 25 || ty == 26 || ty == 27) &&
            (cg = MSG(CGEventRef)(ev, S("CGEvent")))) {
            if (tk == 2) {
                CFStringRef cs = (CFStringRef)MSG(id)(ev, S("characters"));
                if (cs) {
                    CFIndex cl = CFStringGetLength(cs);
                    if (cl > 0) {
                        UniChar ub[32];
                        if (cl > 32) cl = 32;
                        CFStringGetCharacters(cs, CFRangeMake(0, cl), ub);
                        CGEventKeyboardSetUnicodeString(cg, (UniCharCount)cl, ub);
                    }
                }
                CGEventSetIntegerValueField(cg, kCGEventSourceUserData, 0x7458544eLL); /* (text: textin_cgkey) */
            }
            CFRetain(cg);
            put(cg);
            g_input_t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            if (getenv("PPCX_EVTRACE")) fprintf(stderr, "[ev] taken from AppKit's queue: type %ld\n", ty);
        } else {
            if (getenv("PPCX_EVTRACE"))
                fprintf(stderr, "[ev] AppKit event type %ld (subtype %d) sent on\n", ty,
                    ty == 14 ? (int)MSG(short)(ev, S("subtype")) : -1);
            MSG(void, id)(app, S("sendEvent:"), ev);
        }
    }
    objc_autoreleasePoolPop(pool);
    return n;
}

/* Cursors made from pixels (QuickDraw's SetCursor, color cursors) and named ones: an NSCursor, set on the main
   thread. argb: big-endian premultiplied ARGB rows, copied here. */
typedef struct {
    CGImageRef img;
    double hx, hy;
    const char *sel;
} curs_t;

static void cursor_main(void *p) {
    curs_t *k = p;
    id cur = 0;
    if (!appkit_load()) goto out;
    if (k->img) {
        id im = MSG(id, CGImageRef, CGSize)(MSG(id)(C("NSImage"), S("alloc")), S("initWithCGImage:size:"), k->img,
            CGSizeMake(CGImageGetWidth(k->img), CGImageGetHeight(k->img)));
        if (im) {
            cur = MSG(id, id, CGPoint)(
                MSG(id)(C("NSCursor"), S("alloc")), S("initWithImage:hotSpot:"), im, CGPointMake(k->hx, k->hy));
            MSG(void)(im, S("release"));
        }
        if (cur) {
            static id last;
            MSG(void)(cur, S("set"));
            if (last) MSG(void)(last, S("release"));
            last = cur;
        }
    } else if (k->sel) {
        cur = MSG(id)(C("NSCursor"), S(k->sel));
        if (cur) MSG(void)(cur, S("set"));
    }
out:
    if (k->img) CGImageRelease(k->img);
    free(k);
}

extern volatile int g_mainrl_pending;

static void cursor_go(curs_t *k) {
    if (pthread_main_np())
        cursor_main(k);
    else {
        dispatch_async_f(dispatch_get_main_queue(), k, cursor_main);
        g_mainrl_pending = 1;
    }
}

void appkit_set_cursor_argb(const unsigned char *argb, int w, int h, int rowbytes, double hx, double hy) {
    curs_t *k;
    CGColorSpaceRef cs;
    CFDataRef d;
    CGDataProviderRef dp;
    if (w <= 0 || h <= 0 || w > 512 || h > 512 || rowbytes < w * 4 || !(k = calloc(1, sizeof *k))) return;
    d = CFDataCreate(0, argb, (CFIndex)rowbytes * h);
    dp = CGDataProviderCreateWithCFData(d);
    CFRelease(d);
    cs = CGColorSpaceCreateDeviceRGB();
    k->img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)rowbytes, cs,
        kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedFirst, dp, 0, 0, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(dp);
    k->hx = hx;
    k->hy = hy;
    if (!k->img) {
        free(k);
        return;
    }
    cursor_go(k);
}

void appkit_set_cursor_named(const char *sel) {
    curs_t *k = calloc(1, sizeof *k);
    if (!k) return;
    k->sel = sel;
    cursor_go(k);
}

/* ---- AppKit NSWindow backing for guest windows (Mission Control & window snapping; PPCX_NSWIN=1) ----
   A raw CGSNewWindow belongs to no space and is ignored by Mission Control (tests/goldengate/mcprobe.m).
   A borderless NSWindow with a layer-backed contentView participates in Mission Control and accepts
   off-main-thread CALayer.contents updates while returning a normal CGS window number. */
int appkit_nswin_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("PPCX_NSWIN");
        v = !(e && atoi(e) == 0) && !getenv("PPCX_NO_NSWIN") && !getenv("PPCX_NOAPPKIT") &&
            !getenv("OAH_WINDOW_SPACE_LEVEL");
    }
    return v;
}

static double ak_screen0_h(void) {
    return (double)CGDisplayBounds(CGMainDisplayID()).size.height;
}

static CGRect ppcx_constrain(id self, SEL _c, CGRect r, id scr) {
    (void)self;
    (void)_c;
    (void)scr;
    return r;
}

static BOOL ppcx_yes(id self, SEL _c) {
    (void)self;
    (void)_c;
    return YES;
}

static void ppcx_nothing(id self, SEL _c) {
    (void)self;
    (void)_c;
}

static id ppcx_nil(id self, SEL _c) {
    (void)self;
    (void)_c;
    return 0;
}

static Class ppcx_win_class(void) {
    static Class cls;
    if (!cls) {
        cls = objc_allocateClassPair((Class)C("NSWindow"), "PPCXWindow", 0);
        if (cls) {
            class_addMethod(cls, S("constrainFrameRect:toScreen:"), (IMP)ppcx_constrain,
                "{CGRect={CGPoint=dd}{CGSize=dd}}@:{CGRect={CGPoint=dd}{CGSize=dd}}@");
            class_addMethod(cls, S("canBecomeKeyWindow"), (IMP)ppcx_yes, "B@:");
            class_addMethod(cls, S("canBecomeMainWindow"), (IMP)ppcx_yes, "B@:");
            /* drags belong to dnd.c. AppKit's own handlers (for each window, and one for spring-loading) ran as well,
             * on dnd.c's thread, and that ended the process */
            Method sl =
                class_getClassMethod((Class)C("_NSWindowSpringLoadingController"), S("_sharedSpringLoadingController"));
            if (sl) method_setImplementation(sl, (IMP)ppcx_nil);
            class_addMethod(cls, S("_registerDragTypes:"), (IMP)ppcx_nothing, "v@:@");
            class_addMethod(cls, S("_registerDragTypesLater"), (IMP)ppcx_nothing, "v@:");
            class_addMethod(cls, S("_registerDragTypesIfNeeded"), (IMP)ppcx_nothing, "v@:");
            objc_registerClassPair(cls);
        } else
            cls = (Class)C("NSWindow");
    }
    return cls;
}

typedef struct {
    float x, y, w, h;
    ga_t wid;
    void *nw, *ly;
    int rc;
} ak_new_t;

/* Classic's process is called that for macOS too (Mission Control, Activity Monitor), not "ppcx" */
static void blue_name(void) {
    static int done;
    CFTypeRef (*cur)(void);
    int (*set)(int, CFTypeRef, CFStringRef, CFTypeRef, void *);
    CFTypeRef asn;
    if (done++) return;
    *(void **)&cur = dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
    *(void **)&set = dlsym(RTLD_DEFAULT, "_LSSetApplicationInformationItem");
    if (cur && set && (asn = cur())) {
        set(-2, asn, CFSTR("LSDisplayName"), CFSTR("Classic"), 0);
        set(-2, asn, CFSTR("CFBundleName"), CFSTR("Classic"), 0);
    }
}

/* On the main thread: a borderless NSWindow (class PPCXWin) that shows one guest window, for appkit_win_new. */
static void ak_new_main(void *vp) {
    ak_new_t *a = vp;
    id nw, cv, ly;
    double sh;
    CGRect fr;
    long wn;
    a->rc = -1;
    if (!appkit_load()) return;
    if (a->w < 1) a->w = 1;
    if (a->h < 1) a->h = 1;
    sh = ak_screen0_h();
    fr = CGRectMake(a->x, sh - (double)(a->y + (g_blue ? g_notch_top : 0)) - (double)a->h, a->w, a->h);
    nw = MSG(id, CGRect, unsigned long, unsigned long, BOOL)(
        MSG(id)((id)ppcx_win_class(), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), fr, 0, 2, NO);
    if (!nw) return;
    MSG(void, BOOL)(nw, S("setOpaque:"), NO);
    MSG(void, id)(nw, S("setBackgroundColor:"), MSG(id)(C("NSColor"), S("clearColor")));
    MSG(void, BOOL)(nw, S("setHasShadow:"), g_blue ? NO : YES);
    if (g_blue) blue_name();
    /* NSWindowCollectionBehaviorManaged: participate in Mission Control & Show Desktop even as Accessory app */
    if (g_blue) MSG(void, unsigned long)(nw, S("setCollectionBehavior:"), 4);
    if (!getenv("PPCX_DARK_SHADOW")) {
        id aq = MSG(id, id)(C("NSAppearance"), S("appearanceNamed:"),
            MSG(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSAppearanceNameAqua"));
        if (aq) MSG(void, id)(nw, S("setAppearance:"), aq);
    }
    MSG(void, BOOL)(nw, S("setReleasedWhenClosed:"), NO);
    cv = MSG(id)(nw, S("contentView"));
    if (cv) MSG(void, BOOL)(cv, S("setWantsLayer:"), YES);
    ly = cv ? MSG(id)(cv, S("layer")) : 0;
    wn = MSG(long)(nw, S("windowNumber"));
    if (wn <= 0 || !ly) {
        MSG(void)(nw, S("release"));
        return;
    }
    a->wid = ga_of(wn);
    a->nw = nw;
    a->ly = ly;
    a->rc = 0;
}

int appkit_new_window(float x, float y, float w, float h, ga_t *wid_out, void **win_out, void **layer_out) {
    ak_new_t a = {x, y, w, h, 0, 0, 0, -1};
    if (!appkit_nswin_on()) return -1;
    if (pthread_main_np())
        ak_new_main(&a);
    else if (g_blue)
        dispatch_sync_f(dispatch_get_main_queue(), &a, ak_new_main);
    else
        return -1;
    if (a.rc) return -1;
    *wid_out = a.wid;
    *win_out = a.nw;
    *layer_out = a.ly;
    return 0;
}

/* the window that shows screen memory (cgs_win.h): over everything, its picture as large as fits, black beside it;
 * clear without one */
void appkit_win_fbsetup(void *nw, void *layer, int lvl) {
    MSG(void, id)((id)layer, S("setContentsGravity:"), (id)CFSTR("resizeAspect"));
    MSG(void, BOOL)((id)nw, S("setHasShadow:"), NO);
    MSG(void, BOOL)((id)nw, S("setIgnoresMouseEvents:"), YES);
    MSG(void, long)((id)nw, S("setLevel:"), (long)lvl);
    MSG(void, unsigned long)((id)nw, S("setCollectionBehavior:"), 1 | 16 | 64);
    MSG(void)((id)nw, S("orderFrontRegardless"));
    MSG(void)(C("CATransaction"), S("flush")); /* (the program may not come back to its run loop) */
}

void appkit_win_fbput(void *layer, CGImageRef img) { /* 0: none */
    id cat = C("CATransaction");
    static CGColorRef k;
    if (!k) k = CGColorCreateGenericGray(0, 1);
    MSG(void)(cat, S("begin"));
    MSG(void, BOOL)(cat, S("setDisableActions:"), YES);
    MSG(void, CGColorRef)((id)layer, S("setBackgroundColor:"), img ? k : (CGColorRef)0);
    MSG(void, id)((id)layer, S("setContents:"), (id)img);
    MSG(void)(cat, S("commit"));
    MSG(void)(cat, S("flush"));
}

void appkit_win_blit(void *layer, CGImageRef img) {
    id cat = C("CATransaction");
    if (!layer || !img || !cat) return;
    MSG(void)(cat, S("begin"));
    MSG(void, BOOL)(cat, S("setDisableActions:"), YES);
    MSG(void, id)((id)layer, S("setContents:"), (id)img);
    MSG(void)(cat, S("commit"));
    MSG(void)(cat, S("flush"));
}

void appkit_win_blit_surf(void *layer, void *surf) {
    id cat = C("CATransaction");
    if (!layer || !surf || !cat) return;
    MSG(void)(cat, S("begin"));
    MSG(void, BOOL)(cat, S("setDisableActions:"), YES);
    MSG(void, id)((id)layer, S("setContents:"), (id)surf);
    MSG(void)(cat, S("commit"));
    MSG(void)(cat, S("flush"));
}

typedef struct {
    void *nw;
    CGRect fr;
} ak_fr_t;

static void ak_setframe_main(void *p) {
    ak_fr_t *a = p;
    if (a->nw) MSG(void, CGRect, BOOL)((id)a->nw, S("setFrame:display:"), a->fr, NO);
    free(a);
}

void appkit_win_setframe(void *nw, float x, float y, float w, float h) {
    double sh;
    CGRect fr;
    if (!nw) return;
    sh = ak_screen0_h();
    fr = CGRectMake(x, sh - (double)(y + (g_blue ? g_notch_top : 0)) - (double)h, w < 1 ? 1 : w, h < 1 ? 1 : h);
    if (pthread_main_np())
        MSG(void, CGRect, BOOL)((id)nw, S("setFrame:display:"), fr, NO);
    else {
        ak_fr_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->fr = fr;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_setframe_main);
            g_mainrl_pending = 1;
        }
    }
}

typedef struct {
    void *nw;
    long mode, rel;
} ak_ord_t;

static void ak_order_apply(id nw, long mode, long rel) {
    if (!nw) return;
    if (mode > 0 && rel == 0 && MSG(long)(nw, S("level")) >= 100)
        MSG(void)(nw, S("orderFrontRegardless"));
    else
        MSG(void, long, long)(nw, S("orderWindow:relativeTo:"), mode, rel);
}

static int g_orders_pending; /* orders on their way to the main thread */

static void ak_order_main(void *p) {
    ak_ord_t *a = p;
    ak_order_apply((id)a->nw, a->mode, a->rel);
    __sync_sub_and_fetch(&g_orders_pending, 1);
    free(a);
}

/* wait until they are done (at most 0.1 s: the main thread may be busy), so the window server's list is up to date */
void appkit_win_order_wait(void) {
    int i;
    if (!pthread_main_np())
        for (i = 0; i < 100 && g_orders_pending > 0; i++) usleep(1000);
}

void appkit_win_order(void *nw, int mode, u32 rel) {
    if (!nw) return;
    if (pthread_main_np())
        ak_order_apply((id)nw, (long)mode, (long)rel);
    else {
        ak_ord_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->mode = mode;
            a->rel = rel;
            __sync_add_and_fetch(&g_orders_pending, 1);
            dispatch_async_f(dispatch_get_main_queue(), a, ak_order_main);
            g_mainrl_pending = 1;
        }
    }
}

typedef struct {
    void *p, *k;
    long how;
} ak_child_t;

static void ak_child_main(void *v) { /* p 0: out of its parent */
    ak_child_t *a = v;
    id cur = MSG(id)((id)a->k, S("parentWindow"));
    if (cur && cur != (id)a->p) MSG(void, id)(cur, S("removeChildWindow:"), (id)a->k);
    if (a->p && cur != (id)a->p) MSG(void, id, long)((id)a->p, S("addChildWindow:ordered:"), (id)a->k, a->how);
    if (getenv("PPCX_CGSTRACE"))
        fprintf(stderr, "[cgs] child window %ld of %ld: parent now %ld\n", MSG(long)((id)a->k, S("windowNumber")),
            a->p ? MSG(long)((id)a->p, S("windowNumber")) : 0,
            (id)MSG(id)((id)a->k, S("parentWindow"))
                ? MSG(long)(MSG(id)((id)a->k, S("parentWindow")), S("windowNumber"))
                : 0);
    free(a);
}

void appkit_win_child(void *p, void *k, int how) {
    ak_child_t *a = malloc(sizeof *a);
    if (!a) return;
    a->p = p;
    a->k = k;
    a->how = how;
    if (pthread_main_np())
        ak_child_main(a);
    else {
        dispatch_async_f(dispatch_get_main_queue(), a, ak_child_main);
        g_mainrl_pending = 1;
    }
}

typedef struct {
    void *nw;
    long lvl;
} ak_lvl_t;

static void ak_level_apply(id nw, long lvl) {
    if (!nw) return;
    MSG(void, long)(nw, S("setLevel:"), lvl);
    /* Popup menus (level 101) and overlays must join all Spaces so menus opened on a secondary
       display appear when "Displays have separate Spaces" is enabled. */
    if (lvl >= 100)
        MSG(void, unsigned long)(nw, S("setCollectionBehavior:"), 1 | 16 | 64);
    else if (g_blue)
        MSG(void, unsigned long)(nw, S("setCollectionBehavior:"), lvl > 0 ? (1 | 8 | 64) : 4);
}

static void ak_level_main(void *p) {
    ak_lvl_t *a = p;
    ak_level_apply((id)a->nw, a->lvl);
    free(a);
}

void appkit_win_setlevel(void *nw, int lvl) {
    if (!nw) return;
    if (pthread_main_np())
        ak_level_apply((id)nw, (long)lvl);
    else {
        ak_lvl_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->lvl = lvl;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_level_main);
            g_mainrl_pending = 1;
        }
    }
}

typedef struct {
    void *nw;
    double alpha;
} ak_alp_t;

static void ak_alpha_main(void *p) {
    ak_alp_t *a = p;
    if (a->nw) MSG(void, double)((id)a->nw, S("setAlphaValue:"), a->alpha);
    free(a);
}

void appkit_win_setalpha(void *nw, float alpha) {
    if (!nw) return;
    if (pthread_main_np())
        MSG(void, double)((id)nw, S("setAlphaValue:"), (double)alpha);
    else {
        ak_alp_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->alpha = alpha;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_alpha_main);
            g_mainrl_pending = 1;
        }
    }
}

typedef struct {
    void *nw;
    CFStringRef s;
} ak_tit_t;

static void ak_title_main(void *p) {
    ak_tit_t *a = p;
    if (a->nw && a->s) MSG(void, id)((id)a->nw, S("setTitle:"), (id)a->s);
    if (a->s) CFRelease(a->s);
    free(a);
}

void appkit_win_settitle(void *nw, CFStringRef s) {
    if (!nw || !s) return;
    if (pthread_main_np())
        MSG(void, id)((id)nw, S("setTitle:"), (id)s);
    else {
        ak_tit_t *a = malloc(sizeof *a);
        if (a) {
            CFRetain(s);
            a->nw = nw;
            a->s = s;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_title_main);
            g_mainrl_pending = 1;
        }
    }
}

typedef struct {
    void *nw;
    int on;
} ak_shd_t;

static void ak_shd_main(void *p) {
    ak_shd_t *a = p;
    if (a->nw) MSG(void, BOOL)((id)a->nw, S("setHasShadow:"), a->on ? YES : NO);
    free(a);
}

void appkit_win_setshadow(void *nw, int on) {
    if (!nw) return;
    if (pthread_main_np())
        MSG(void, BOOL)((id)nw, S("setHasShadow:"), on ? YES : NO);
    else {
        ak_shd_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->on = on;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_shd_main);
            g_mainrl_pending = 1;
        }
    }
}

static void ak_ign_main(void *p) {
    ak_shd_t *a = p;
    if (a->nw) {
        MSG(void, BOOL)((id)a->nw, S("setIgnoresMouseEvents:"), a->on ? YES : NO);
        if (a->on) MSG(void, unsigned long)((id)a->nw, S("setCollectionBehavior:"), 1 | 16 | 64);
    }
    free(a);
}

void appkit_win_setignoresmouse(void *nw, int on) {
    if (!nw) return;
    if (pthread_main_np()) {
        MSG(void, BOOL)((id)nw, S("setIgnoresMouseEvents:"), on ? YES : NO);
        if (on) MSG(void, unsigned long)((id)nw, S("setCollectionBehavior:"), 1 | 16 | 64);
    } else {
        ak_shd_t *a = malloc(sizeof *a);
        if (a) {
            a->nw = nw;
            a->on = on;
            dispatch_async_f(dispatch_get_main_queue(), a, ak_ign_main);
            g_mainrl_pending = 1;
        }
    }
}

int appkit_win_on_active_space(void *nw) {
    if (!nw || !pthread_main_np()) return 1;
    return MSG(BOOL)((id)nw, S("isOnActiveSpace")) ? 1 : 0;
}

/* ---- drag-to-edge window snap preview + AX apply ---- */
static id g_snap_win;

typedef struct {
    CGRect r;
    u32 below_wid;
} ak_sp_t;

/* On the main thread: the frame that shows where a dragged window will go when it is let go at the screen's edge
   (window tiling); an empty rectangle takes it away. */
static void ak_snap_preview_main(void *p) {
    ak_sp_t *sp = (ak_sp_t *)p;
    if (!sp || sp->r.size.width < 10 || sp->r.size.height < 10) {
        if (g_snap_win) MSG(void, id)(g_snap_win, S("orderOut:"), (id)0);
        free(sp);
        return;
    }
    double sh = ak_screen0_h();
    CGRect fr = CGRectInset(
        CGRectMake(sp->r.origin.x, sh - sp->r.origin.y - sp->r.size.height, sp->r.size.width, sp->r.size.height), 6.0,
        6.0);
    if (!g_snap_win) {
        id v, ly;
        g_snap_win = MSG(id, CGRect, unsigned long, unsigned long, BOOL)(MSG(id)((id)hl_panel_class(), S("alloc")),
            S("initWithContentRect:styleMask:backing:defer:"), fr, (1UL << 7), 2, NO);
        if (!g_snap_win) {
            free(sp);
            return;
        }
        MSG(void, BOOL)(g_snap_win, S("setOpaque:"), NO);
        MSG(void, id)(g_snap_win, S("setBackgroundColor:"), MSG(id)(C("NSColor"), S("clearColor")));
        MSG(void, BOOL)(g_snap_win, S("setIgnoresMouseEvents:"), YES);
        MSG(void, BOOL)(g_snap_win, S("setHasShadow:"), NO);
        MSG(void, BOOL)(g_snap_win, S("setReleasedWhenClosed:"), NO);
        MSG(void, long)(g_snap_win, S("setLevel:"), 0);
        MSG(void, unsigned long)(g_snap_win, S("setCollectionBehavior:"), 1 | 16 | 64);
        v = MSG(id, CGRect)(
            MSG(id)(C("NSView"), S("alloc")), S("initWithFrame:"), CGRectMake(0, 0, fr.size.width, fr.size.height));
        MSG(void, BOOL)(v, S("setWantsLayer:"), YES);
        ly = MSG(id)(v, S("layer"));
        if (ly) {
            CGColorRef bg = CGColorCreateGenericRGB(1.0, 1.0, 1.0, 0.06),
                       bd = CGColorCreateGenericRGB(1.0, 1.0, 1.0, 0.72);
            MSG(void, CGColorRef)(ly, S("setBackgroundColor:"), bg);
            MSG(void, CGColorRef)(ly, S("setBorderColor:"), bd);
            MSG(void, double)(ly, S("setBorderWidth:"), 2.0);
            MSG(void, double)(ly, S("setCornerRadius:"), 12.0);
            CGColorRelease(bg);
            CGColorRelease(bd);
        }
        MSG(void, id)(g_snap_win, S("setContentView:"), v);
    }
    MSG(void, CGRect, BOOL)(g_snap_win, S("setFrame:display:"), fr, YES);
    if (sp->below_wid)
        MSG(void, long, long)(g_snap_win, S("orderWindow:relativeTo:"), -1 /* NSWindowBelow */, (long)sp->below_wid);
    else
        MSG(void)(g_snap_win, S("orderFrontRegardless"));
    free(sp);
}

void appkit_snap_preview(CGRect r, int show, u32 below_wid) {
    extern volatile int g_mainrl_pending;
    if (!g_appkit_on) return;
    ak_sp_t *sp = malloc(sizeof *sp);
    if (!sp) return;
    sp->r = show ? r : CGRectZero;
    sp->below_wid = below_wid;
    if (pthread_main_np())
        ak_snap_preview_main(sp);
    else {
        dispatch_async_f(dispatch_get_main_queue(), sp, ak_snap_preview_main);
        g_mainrl_pending = 1;
    }
}

typedef struct {
    double ox, oy, ow, oh, tx, ty, tw, th;
    u32 wid;
    int delay_ms, nudge;
} ak_snap_t;

static void ak_post_mouse(CGEventType t, CGPoint pt, u32 wid) {
    extern void cgs_post_own(CGEventRef);
    CGEventRef e = CGEventCreateMouseEvent(0, t, pt, kCGMouseButtonLeft);
    if (!e) return;
    CGEventSetIntegerValueField(e, (CGEventField)51, (int64_t)wid);
    CGEventSetIntegerValueField(e, (CGEventField)91, (int64_t)wid);
    cgs_post_own(e);
}

static void ak_grow_nudge(u32 wid, double x, double y, double w, double h, double dx, double dy) {
    extern void cgs_synth_mouse(int, unsigned, float, float);
    CGPoint g = CGPointMake(x + w - 6.0, y + h - 6.0), g1 = CGPointMake(g.x + dx, g.y + dy);
    cgs_synth_mouse(1, 1, (float)g.x, (float)g.y);
    ak_post_mouse(kCGEventLeftMouseDown, g, wid);
    usleep(50000);
    cgs_synth_mouse(1, 1, (float)g1.x, (float)g1.y);
    ak_post_mouse(kCGEventLeftMouseDragged, g1, wid);
    usleep(40000);
    cgs_synth_mouse(1, 0, (float)g1.x, (float)g1.y);
    ak_post_mouse(kCGEventLeftMouseUp, g1, wid);
    usleep(40000);
    cgs_synth_mouse(0, 0, 0, 0);
}

/* Tiles a guest window: finds it by its old place and size through the accessibility calls and gives it the new
   ones, so that the guest itself resizes it and lays out its contents. s: old and new frame, delay. */
static void *ak_snap_thread(void *arg) {
    ak_snap_t *s = (ak_snap_t *)arg;
    if (s->delay_ms > 0) usleep((useconds_t)s->delay_ms * 1000);
    typedef const void *AXRef;
    static AXRef (*mk_app)(pid_t);
    static int (*copy_attr)(AXRef, CFStringRef, CFTypeRef *);
    static int (*is_set)(AXRef, CFStringRef, Boolean *);
    static int (*set_attr)(AXRef, CFStringRef, CFTypeRef);
    static AXRef (*mk_val)(int, const void *);
    static Boolean (*get_val)(AXRef, int, void *);
    if (!mk_app) {
        *(void **)&mk_app = dlsym(RTLD_DEFAULT, "AXUIElementCreateApplication");
        *(void **)&copy_attr = dlsym(RTLD_DEFAULT, "AXUIElementCopyAttributeValue");
        *(void **)&is_set = dlsym(RTLD_DEFAULT, "AXUIElementIsAttributeSettable");
        *(void **)&set_attr = dlsym(RTLD_DEFAULT, "AXUIElementSetAttributeValue");
        *(void **)&mk_val = dlsym(RTLD_DEFAULT, "AXValueCreate");
        *(void **)&get_val = dlsym(RTLD_DEFAULT, "AXValueGetValue");
    }
    if (mk_app && copy_attr && is_set && set_attr && mk_val && get_val) {
        AXRef app = mk_app(getpid());
        CFTypeRef wins = 0;
        if (app && !copy_attr(app, CFSTR("AXWindows"), &wins) && wins && CFGetTypeID(wins) == CFArrayGetTypeID()) {
            CFIndex i, n = CFArrayGetCount((CFArrayRef)wins);
            AXRef best = 0;
            double bestd = 1e9;
            for (i = 0; i < n; i++) {
                AXRef w = CFArrayGetValueAtIndex((CFArrayRef)wins, i);
                CFTypeRef pv = 0, sv = 0;
                CGPoint wp = CGPointZero;
                CGSize ws = CGSizeZero;
                if (!copy_attr(w, CFSTR("AXPosition"), &pv) && pv) {
                    get_val(pv, 1 /* CGPoint */, &wp);
                    CFRelease(pv);
                }
                if (!copy_attr(w, CFSTR("AXSize"), &sv) && sv) {
                    get_val(sv, 2 /* CGSize */, &ws);
                    CFRelease(sv);
                }
                double d =
                    fabs(ws.width - s->ow) + fabs(ws.height - s->oh) + 0.01 * (fabs(wp.x - s->ox) + fabs(wp.y - s->oy));
                if (d < bestd) {
                    bestd = d;
                    best = w;
                }
            }
            if (best && bestd < 160.0) {
                Boolean can_sz = 0;
                if (!is_set(best, CFSTR("AXSize"), &can_sz) && can_sz) {
                    CGPoint tp = CGPointMake(s->tx, s->ty);
                    CGSize ts = s->nudge ? CGSizeMake(s->tw - 1.0, s->th - 1.0) : CGSizeMake(s->tw, s->th);
                    AXRef pv = mk_val(1, &tp), sv = mk_val(2, &ts);
                    if (pv) {
                        set_attr(best, CFSTR("AXPosition"), pv);
                        CFRelease(pv);
                    }
                    if (sv) {
                        set_attr(best, CFSTR("AXSize"), sv);
                        CFRelease(sv);
                    }
                    pv = mk_val(1, &tp);
                    if (pv) {
                        set_attr(best, CFSTR("AXPosition"), pv);
                        CFRelease(pv);
                    }
                    if (s->nudge) {
                        /* Carbon WaitNextEvent apps (e.g. IE 5.2) resize their CGS window on AXSize
                           but only re-layout subviews when GrowWindow returns a non-zero delta:
                           size 1px short first, then grow-box drag +1,+1 to the exact target. */
                        CFTypeRef pv2 = 0, sv2 = 0;
                        CGPoint ap = tp;
                        CGSize asz = ts;
                        usleep(70000);
                        if (!copy_attr(best, CFSTR("AXPosition"), &pv2) && pv2) {
                            get_val(pv2, 1, &ap);
                            CFRelease(pv2);
                        }
                        if (!copy_attr(best, CFSTR("AXSize"), &sv2) && sv2) {
                            get_val(sv2, 2, &asz);
                            CFRelease(sv2);
                        }
                        if (asz.width >= 200 && asz.height >= 150) {
                            ak_grow_nudge(s->wid, ap.x, ap.y, asz.width, asz.height, 1.0, 1.0);
                            usleep(30000);
                            sv2 = 0;
                            if (!copy_attr(best, CFSTR("AXSize"), &sv2) && sv2) {
                                get_val(sv2, 2, &asz);
                                CFRelease(sv2);
                            }
                            if (fabs(asz.width - s->tw) >= 0.5 || fabs(asz.height - s->th) >= 0.5) {
                                CGSize exact = CGSizeMake(s->tw, s->th);
                                AXRef esv = mk_val(2, &exact);
                                if (esv) {
                                    set_attr(best, CFSTR("AXSize"), esv);
                                    CFRelease(esv);
                                }
                            }
                        }
                    }
                }
            }
        }
        if (wins) CFRelease(wins);
        if (app) CFRelease(app);
    }
    free(s);
    return 0;
}

void appkit_snap_apply(u32 wid, double ox, double oy, double ow, double oh, CGRect target, int delay_ms, int nudge) {
    pthread_t th;
    ak_snap_t *s = malloc(sizeof *s);
    if (!s) return;
    s->wid = wid;
    s->ox = ox;
    s->oy = oy;
    s->ow = ow;
    s->oh = oh;
    s->tx = target.origin.x;
    s->ty = target.origin.y;
    s->tw = target.size.width;
    s->th = target.size.height;
    s->delay_ms = delay_ms;
    s->nudge = nudge;
    if (!pthread_create(&th, 0, ak_snap_thread, s))
        pthread_detach(th);
    else
        free(s);
}

static void ak_rel_main(void *nw) {
    if (nw) {
        MSG(void, id)((id)nw, S("orderOut:"), 0);
        MSG(void)((id)nw, S("release"));
    }
}

void appkit_win_release(void *nw) {
    if (!nw) return;
    if (pthread_main_np())
        ak_rel_main(nw);
    else {
        dispatch_async_f(dispatch_get_main_queue(), nw, ak_rel_main);
        g_mainrl_pending = 1;
    }
}

/* a named NSCursor's image and hot spot (the window server is then given it as a registered cursor, cgs_win.h) */
CGImageRef appkit_cursor_image(const char *sel, double *hx, double *hy) {
    id cur, im;
    CGImageRef r = 0;
    CGPoint hs;
    CGRect rc;
    if (!appkit_load() || !(cur = MSG(id)(C("NSCursor"), S(sel)))) return 0;
    im = MSG(id)(cur, S("image"));
    hs = MSG(CGPoint)(cur, S("hotSpot"));
    if (!im) return 0;
    rc = CGRectMake(0, 0, MSG(CGSize)(im, S("size")).width, MSG(CGSize)(im, S("size")).height);
    r = MSG(CGImageRef, CGRect *, id, id)(im, S("CGImageForProposedRect:context:hints:"), &rc, (id)0, (id)0);
    if (r) CGImageRetain(r);
    *hx = hs.x;
    *hy = hs.y;
    return r;
}

/* ---- AVFoundation live webcam capture pump (used by SequenceGrabber in svc.c) ---- */
static pthread_mutex_t g_sg_mu = PTHREAD_MUTEX_INITIALIZER;
static id g_sg_sess, g_sg_del;
static u8 *g_sg_buf;
static size_t g_sg_cap, g_sg_len;
static int g_sg_width, g_sg_height, g_sg_seq;

/* The camera's delegate call for each frame: copies the picture into g_sg_buf, from where the sequence grabber's
   calls (svc.c, svc_sg_*) take it. */
static void sg_did_output(id self, SEL _c, id out, void *sbuf, id conn) {
    typedef void *(*get_img_fn)(void *);
    typedef int (*lock_fn)(void *, uint64_t);
    typedef void *(*base_fn)(void *);
    typedef size_t (*dim_fn)(void *);
    static get_img_fn f_img;
    static lock_fn f_lock, f_unlock;
    static base_fn f_base;
    static dim_fn f_w, f_h, f_rb;
    void *pb;
    size_t w, h, rb, need;
    (void)self;
    (void)_c;
    (void)out;
    (void)conn;
    if (!f_img) {
        *(void **)&f_img = dlsym(RTLD_DEFAULT, "CMSampleBufferGetImageBuffer");
        *(void **)&f_lock = dlsym(RTLD_DEFAULT, "CVPixelBufferLockBaseAddress");
        *(void **)&f_unlock = dlsym(RTLD_DEFAULT, "CVPixelBufferUnlockBaseAddress");
        *(void **)&f_base = dlsym(RTLD_DEFAULT, "CVPixelBufferGetBaseAddress");
        *(void **)&f_w = dlsym(RTLD_DEFAULT, "CVPixelBufferGetWidth");
        *(void **)&f_h = dlsym(RTLD_DEFAULT, "CVPixelBufferGetHeight");
        *(void **)&f_rb = dlsym(RTLD_DEFAULT, "CVPixelBufferGetBytesPerRow");
    }
    if (!f_img || !f_lock || !f_base || !(pb = f_img(sbuf))) return;
    if (f_lock(pb, 1)) return;
    w = f_w(pb);
    h = f_h(pb);
    rb = f_rb(pb);
    need = rb * h;
    if (need > 0 && need <= (32u << 20)) {
        void *src = f_base(pb);
        pthread_mutex_lock(&g_sg_mu);
        if (need > g_sg_cap) {
            u8 *nb = realloc(g_sg_buf, need);
            if (nb) {
                g_sg_buf = nb;
                g_sg_cap = need;
            }
        }
        if (g_sg_buf && need <= g_sg_cap && src) {
            memcpy(g_sg_buf, src, need);
            g_sg_len = need;
            g_sg_width = (int)w;
            g_sg_height = (int)h;
            g_sg_seq++;
        }
        pthread_mutex_unlock(&g_sg_mu);
    }
    f_unlock(pb, 1);
}

/* Starts the default camera through AVFoundation, for old QuickTime capture programs. 0 when it runs. */
int appkit_sg_start(void) {
    static void *avf;
    if (!avf) avf = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY);
    if (!avf) return -1;
    if (g_sg_sess) return 0;
    {
        id dev = MSG(id, id)((id)C("AVCaptureDevice"), S("defaultDeviceWithMediaType:"), (id)CFSTR("vide"));
        id err = 0, inp, out, sess;
        Class dc;
        if (!dev) return -1;
        inp = MSG(id, id, id *)((id)C("AVCaptureDeviceInput"), S("deviceInputWithDevice:error:"), dev, &err);
        if (!inp) return -1;
        sess = MSG(id)(MSG(id)((id)C("AVCaptureSession"), S("alloc")), S("init"));
        out = MSG(id)(MSG(id)((id)C("AVCaptureVideoDataOutput"), S("alloc")), S("init"));
        if (!sess || !out) return -1;
        /* '2vuy': one plane, as svc_sg_IDLE hands a frame on (a camera's own format may have two) */
        {
            int f = 0x32767579;
            CFNumberRef n = CFNumberCreate(0, kCFNumberIntType, &f);
            const void *k[1] = {CFSTR("PixelFormatType")}, *v[1] = {n};
            CFDictionaryRef set =
                CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            MSG(void, id)(out, S("setVideoSettings:"), (id)set);
            CFRelease(set);
            CFRelease(n);
        }
        dc = objc_getClass("PPCXSGDelegate");
        if (!dc) {
            dc = objc_allocateClassPair((Class)C("NSObject"), "PPCXSGDelegate", 0);
            if (dc) {
                class_addMethod(
                    dc, S("captureOutput:didOutputSampleBuffer:fromConnection:"), (IMP)sg_did_output, "v@:@@^v@");
                objc_registerClassPair(dc);
            }
        }
        g_sg_del = dc ? MSG(id)(MSG(id)((id)dc, S("alloc")), S("init")) : 0;
        if (g_sg_del) {
            dispatch_queue_t q = dispatch_queue_create("behistun.sg", DISPATCH_QUEUE_SERIAL);
            MSG(void, id, void *)(out, S("setSampleBufferDelegate:queue:"), g_sg_del, (void *)q);
            dispatch_release(q); /* (the output keeps it) */
        }
        if (MSG(BOOL, id)(sess, S("canAddInput:"), inp)) MSG(void, id)(sess, S("addInput:"), inp);
        if (MSG(BOOL, id)(sess, S("canAddOutput:"), out)) MSG(void, id)(sess, S("addOutput:"), out);
        MSG(void)(out, S("release")); /* (the session keeps it) */
        MSG(void)(sess, S("startRunning"));
        g_sg_sess = sess;
        return 0;
    }
}

void appkit_sg_stop(void) {
    if (g_sg_sess) {
        MSG(void)(g_sg_sess, S("stopRunning"));
        MSG(void)(g_sg_sess, S("release"));
        g_sg_sess = 0;
        MSG(void)(g_sg_del, S("release"));
        g_sg_del = 0;
    }
}

int appkit_sg_poll_frame(u8 **out_buf, size_t *out_len, int *out_seq) {
    int seq;
    pthread_mutex_lock(&g_sg_mu);
    seq = g_sg_seq;
    if (g_sg_buf && g_sg_len > 0 && seq != *out_seq) {
        *out_seq = seq;
        *out_len = g_sg_len;
        *out_buf = malloc(g_sg_len);
        if (*out_buf) memcpy(*out_buf, g_sg_buf, g_sg_len);
        pthread_mutex_unlock(&g_sg_mu);
        return *out_buf != 0;
    }
    pthread_mutex_unlock(&g_sg_mu);
    return 0;
}
