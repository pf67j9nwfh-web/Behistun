/* ls.c - a PowerPC app started from a PowerPC app.
   The guest's LaunchServices asks today's Launch Services, which cannot start a PowerPC program: Entourage
   started its Microsoft Database Daemon with LSOpenFromRefSpec, nothing came, and it said "Entourage cannot
   access your data". A PowerPC target is started here under Behistun's launcher (detached, in a session of
   its own), or found already running; anything else goes on to the guest's code.
   PPCX_NO_LSLAUNCH=1 turns it off. */
#include "ppcx.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <CoreServices/CoreServices.h>

extern char **environ;

/* This process's environment for a program it starts, without what says which app this process is (to be freed; the
   strings are environ's own). /usr/bin/open hands it on, and CoreFoundation believes CFProcessPath: Behistun Media,
   started by iPhoto, was a second iPhoto to macOS, and iPhoto said "iPhoto is already running". Nor PPCX_RENAMED /
   PPCX_SELF: a PowerPC app gets a wrapper of its own (Word's Database Daemon ran as plain ppcx, with no name of its
   own). */
char **env_without_identity(void) {
    static const char *const own[] = {
        "OAH_GUEST_EXE=", "CFProcessPath=", "PPCX_GUEST_CFPP=", "PPCX_RENAMED=", "PPCX_SELF="};
    char **env;
    size_t n = 0, k, o, j = 0;
    while (environ[n]) n++;
    env = calloc(n + 1, sizeof *env);
    for (k = 0; env && k < n && environ[k]; k++) {
        for (o = 0; o < sizeof own / sizeof *own && strncmp(environ[k], own[o], strlen(own[o])); o++);
        if (o == sizeof own / sizeof *own) env[j++] = environ[k];
    }
    return env;
}

int ls_on(void) {
    return !getenv("PPCX_NO_LSLAUNCH");
}

/* the guest FSRef's path (guest FSRefMakePath), 0 when there is none */
static int ref_path(cpu_t *c, ga_t ref, char *out, size_t max) {
    static u32 fmp;
    u32 m, buf;
    ga_t a[3];
    int r;
    if (!ref) return -1;
    if (!fmp) fmp = guest_sym("CarbonCore", "_FSRefMakePath");
    if (!fmp) return -1;
    m = guest_scratch_mark();
    buf = guest_scratch(1024);
    a[0] = ref;
    a[1] = buf;
    a[2] = 1024;
    r = (int)(guest_call(c, fmp, 3, a) & 0xffff);
    if (!r) {
        const char *s = (const char *)GPTR(buf);
        snprintf(out, max, "%s", s);
    }
    guest_scratch_release(m);
    return r || !out[0] ? -1 : 0;
}

/* a PowerPC program: PEF (CFM), a thin PowerPC Mach-O, or a fat one with no slice this Mac can run - an i386 one
   does not count (no Mac runs 32-bit Intel code now): iWeb 3, iLife and iWork '09 are ppc + i386, and this Mac's
   LSOpenApplication refused them (-10386, Share > Send to iWeb did nothing). x86_64 and arm64 do count. */
static int file_is_ppc(const char *p) {
    unsigned char h[4096];
    int fd = open(p, O_RDONLY);
    ssize_t n;
    u32 i, nf;
    if (fd < 0) return 0;
    n = read(fd, h, sizeof h);
    close(fd);
    if (n < 8) return 0;
    if (!memcmp(h, "Joy!peff", 8)) return 1;
    /* big-endian Mach-O */
    if (h[0] == 0xfe && h[1] == 0xed && h[2] == 0xfa && (h[3] == 0xce || h[3] == 0xcf)) return 1;
    if (h[0] == 0xca && h[1] == 0xfe && h[2] == 0xba && h[3] == 0xbe) {
        int ppc = 0, other = 0;
        nf = (u32)h[4] << 24 | (u32)h[5] << 16 | (u32)h[6] << 8 | h[7];
        for (i = 0; i < nf && 8 + 20 * (i + 1) <= (u32)n; i++) {
            const unsigned char *a = h + 8 + 20 * i;
            u32 ct = (u32)a[0] << 24 | (u32)a[1] << 16 | (u32)a[2] << 8 | a[3];
            /* (7: i386) */
            if (ct == 18 || ct == 0x01000012)
                ppc = 1;
            else if (ct != 7)
                other = 1;
        }
        return ppc && !other;
    }
    return 0;
}

/* an app bundle's (or a plain file's) PowerPC executable, 0 if it has none */
static int app_ppc_exe(const char *app, char *exe, size_t n) {
    struct stat st;
    char pl[1100];
    if (stat(app, &st)) return 0;
    if (!S_ISDIR(st.st_mode)) {
        snprintf(exe, n, "%s", app);
        return file_is_ppc(app);
    }
    snprintf(pl, sizeof pl, "%s/Contents/Info.plist", app);
    {
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)pl, (CFIndex)strlen(pl), false);
        CFDataRef d = 0;
        CFPropertyListRef p = 0;
        CFStringRef x = 0;
        char xn[256] = "";
        if (u) {
            CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
            CFRelease(u);
            if (rs && CFReadStreamOpen(rs)) {
                p = CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0);
                CFReadStreamClose(rs);
            }
            if (rs) CFRelease(rs);
        }
        (void)d;
        if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
            x = (CFStringRef)CFDictionaryGetValue((CFDictionaryRef)p, CFSTR("BehistunOriginalExecutable"));
            if (!x || CFGetTypeID(x) != CFStringGetTypeID())
                x = (CFStringRef)CFDictionaryGetValue((CFDictionaryRef)p, CFSTR("CFBundleExecutable"));
            if (x && CFGetTypeID(x) == CFStringGetTypeID()) CFStringGetCString(x, xn, sizeof xn, kCFStringEncodingUTF8);
        }
        if (p) CFRelease(p);
        if (!xn[0]) {
            const char *b = strrchr(app, '/');
            snprintf(xn, sizeof xn, "%s", b ? b + 1 : app);
            {
                char *e = strstr(xn, ".app");
                if (e) *e = 0;
            }
        }
        snprintf(exe, n, "%s/Contents/MacOS/%s", app, xn);
    }
    return file_is_ppc(exe);
}

/* A Behistun wrapper - ppcx's own little app for a PowerPC one (~/Library/Caches/ppcx/apps/X.app, made at its first
   launch, eac35f7) - as the PowerPC bundle it stands for, from the wrapper's BehistunGuestExecutable. This Mac's
   Launch Services knows the wrapper by the original's creator and name, so LSFindApplicationForInfo('i5AP') answered
   with it; it is no PowerPC program (arm64), so the launch went to this Mac and failed (-10665): SimCity 4 never
   started APlayer, its music player. 1 when app was rewritten. PPCX_NO_UNWRAP=1: not. */
int ls_unwrap(char *app, size_t n) {
    char pl[1200], ge[1200] = "";
    struct stat st;
    char *m;
    if (!app || getenv("PPCX_NO_UNWRAP") || stat(app, &st) || !S_ISDIR(st.st_mode)) return 0;
    snprintf(pl, sizeof pl, "%s/Contents/Info.plist", app);
    {
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)pl, (CFIndex)strlen(pl), false);
        CFPropertyListRef p = 0;
        if (u) {
            CFReadStreamRef rs = CFReadStreamCreateWithFile(0, u);
            CFRelease(u);
            if (rs && CFReadStreamOpen(rs)) {
                p = CFPropertyListCreateWithStream(0, rs, 0, 0, 0, 0);
                CFReadStreamClose(rs);
            }
            if (rs) CFRelease(rs);
        }
        if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
            CFStringRef x = (CFStringRef)CFDictionaryGetValue((CFDictionaryRef)p, CFSTR("BehistunGuestExecutable"));
            if (x && CFGetTypeID(x) == CFStringGetTypeID()) CFStringGetCString(x, ge, sizeof ge, kCFStringEncodingUTF8);
        }
        if (p) CFRelease(p);
    }
    if (!ge[0] || !(m = strstr(ge, ".app/Contents/MacOS/"))) return 0;
    m[4] = 0;
    if (stat(ge, &st) || !S_ISDIR(st.st_mode) || strlen(ge) >= n) return 0;
    TR(1, "[ls] wrapper %s -> %s\n", app, ge);
    if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] wrapper %s stands for %s\n", app, ge);
    snprintf(app, n, "%s", ge);
    return 1;
}

/* a process (of this user) that has exe as an argument: the app is running already. (A whole argument: a helper it
   left behind has the path in its environment, OAH_GUEST_EXE=..., and is not the app) */
static pid_t running(const char *exe) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, (int)getuid()}, n, i;
    size_t len = 0;
    struct kinfo_proc *kp;
    pid_t found = 0;
    if (sysctl(mib, 4, 0, &len, 0, 0) || !(kp = malloc(len + 4096))) return 0;
    len += 4096;
    if (sysctl(mib, 4, kp, &len, 0, 0)) {
        free(kp);
        return 0;
    }
    n = (int)(len / sizeof *kp);
    for (i = 0; i < n && !found; i++) {
        int m2[3] = {CTL_KERN, KERN_PROCARGS2, kp[i].kp_proc.p_pid};
        char buf[16384];
        size_t bl = sizeof buf, k, L = strlen(exe);
        if (kp[i].kp_proc.p_pid == getpid() || sysctl(m2, 3, buf, &bl, 0, 0) || bl < 8) continue;
        for (k = 4; k + L <= bl; k++)
            if (!buf[k - 1] && buf[k] == exe[0] && !memcmp(buf + k, exe, L) && (k + L == bl || buf[k + L] == 0)) {
                found = kp[i].kp_proc.p_pid;
                break;
            }
    }
    free(kp);
    return found;
}

/* Opens the PowerPC app at path app with the behistun command, in a session of its own; *out: the process. 0, or an
   errno. */
static int launch_app(const char *app, pid_t *out) {
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    char beh[1100], *argv[3];
    posix_spawnattr_t at;
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int r;
    snprintf(beh, sizeof beh, "%s/behistun", root);
    argv[0] = beh;
    argv[1] = (char *)app;
    argv[2] = 0;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    { /* its output: ~/Library/Logs/Behistun/<name>.log, as Behistun's launcher keeps an app's */
        static char lp[1200];
        const char *h = getenv("HOME"), *b = strrchr(app, '/');
        if (h) {
            {
                char ld[1100];
                snprintf(ld, sizeof ld, "%s/Library/Logs/Behistun", h);
                mkdir(ld, 0755);
            }
            snprintf(lp, sizeof lp, "%s/Library/Logs/Behistun/%s", h, b ? b + 1 : app);
            {
                char *e = strstr(lp + strlen(h), ".app");
                if (e && !e[4]) *e = 0;
            }
            strncat(lp, ".log", sizeof lp - strlen(lp) - 1);
            posix_spawn_file_actions_addopen(&fa, 1, lp, O_WRONLY | O_CREAT | O_APPEND, 0644);
            posix_spawn_file_actions_adddup2(&fa, 1, 2);
        }
    }
    {
        char **env = env_without_identity();
        r = posix_spawn(&pid, beh, &fa, &at, argv, env);
        free(env);
    }
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    TR(1, "[ls] %s started under the translator: pid %d (%d)\n", app, r ? -1 : (int)pid, r);
    fprintf(stderr, "[ls] PowerPC application started (pid %d): %s\n", r ? -1 : (int)pid, app);
    if (!r && out) *out = pid;
    /* First launch of Office 2004: Database Daemon triggers macOS's Documents TCC prompt and builds
       Main Identity/Database. Waiting here keeps Word/Excel/PowerPoint's ~10s startup timeout from
       expiring while the user clicks Allow ("An unexpected error occurred while trying to load the
       Microsoft Framework library"). On subsequent launches Database already exists -> 0 ms delay. */
    if (!r && pid > 0 && strstr(app, "Microsoft Database Daemon") && !getenv("PPCX_NO_DBWAIT")) {
        const char *h = getenv("HOME");
        char db[PATH_MAX];
        struct stat st;
        int k;
        if (h && *h) {
            snprintf(
                db, sizeof db, "%s/Documents/Microsoft User Data/Office 2004 Identities/Main Identity/Database", h);
            if (stat(db, &st) != 0 || st.st_size == 0) {
                for (k = 0; k < 240 && kill(pid, 0) == 0; k++) {
                    if (stat(db, &st) == 0 && st.st_size > 0) {
                        usleep(300000);
                        break;
                    }
                    usleep(250000);
                }
            }
        }
    }
    return r;
}

/* a path naming a PowerPC application (a bundle, or a PEF or Mach-O file): started under the translator, or
   found running (aen.c, for an open-documents event to the Finder). 1 if it was one of those. */
int ls_open_ppc_path(const char *path0) {
    char exe[1200], path[1200];
    pid_t pid = 0;
    if (!ls_on() || !path0) return 0;
    snprintf(path, sizeof path, "%s", path0);
    ls_unwrap(path, sizeof path);
    if (!app_ppc_exe(path, exe, sizeof exe)) return 0;
    if ((pid = running(exe))) {
        TR(1, "[ls] %s is running\n", path);
        return 1;
    }
    return !launch_app(path, &pid);
}

int ls_is_ppc_app(const char *path) {
    char exe[1200], p[1200];
    if (!path) return 0;
    snprintf(p, sizeof p, "%s", path);
    ls_unwrap(p, sizeof p);
    return app_ppc_exe(p, exe, sizeof exe);
}

/* an application that never comes to the foreground, by its Info.plist (NSBGOnly: the old name) */
static int app_background(const char *app) {
    const CFStringRef keys[3] = {CFSTR("LSBackgroundOnly"), CFSTR("NSBGOnly"), CFSTR("LSUIElement")};
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)app, (CFIndex)strlen(app), true);
    CFDictionaryRef d = u ? CFBundleCopyInfoDictionaryInDirectory(u) : 0;
    int k, r = 0;
    for (k = 0; d && k < 3; k++) {
        CFTypeRef v = CFDictionaryGetValue(d, keys[k]);
        if (!v) continue;
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) r |= CFBooleanGetValue(v);
        else if (CFGetTypeID(v) == CFStringGetTypeID())
            r |= CFStringGetIntValue(v) != 0 || !CFStringCompare(v, CFSTR("YES"), kCFCompareCaseInsensitive) ||
                 !CFStringCompare(v, CFSTR("true"), kCFCompareCaseInsensitive);
        else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            int n = 0;
            CFNumberGetValue(v, kCFNumberIntType, &n);
            r |= n != 0;
        }
    }
    if (d) CFRelease(d);
    if (u) CFRelease(u);
    return r;
}

/* the same, and when it was started here, waiting (up to secs) until it is a foreground app - when its translator
   takes Apple Events (aen_start at make_foreground). As on 10.6, where LSOpenApplication came back once the app had
   checked in and an event sent then waited in its queue: iWork's Send to iWeb sends its 'iWbc'/'bFi:' event right
   after the launch, and iWeb, still starting, never saw it. */

int ls_open_ppc_path_wait(const char *path0, double secs) {
    char exe[1200], path[1200];
    pid_t pid = 0;
    int k;
    if (!ls_on() || !path0) return 0;
    snprintf(path, sizeof path, "%s", path0);
    ls_unwrap(path, sizeof path);
    if (!app_ppc_exe(path, exe, sizeof exe)) return 0;
    if (running(exe)) return 1;
    if (launch_app(path, &pid) || !pid) return 0;
    {
        Class ra = objc_getClass("NSRunningApplication");
        SEL by = sel_registerName("runningApplicationWithProcessIdentifier:"),
            pol = sel_registerName("activationPolicy");
        const int bg = app_background(path);
        for (k = 0; ra && k < (int)(secs * 10); k++) {
            id a = ((id (*)(Class, SEL, pid_t))objc_msgSend)(ra, by, pid);
            if (a && (bg || ((long (*)(id, SEL))objc_msgSend)(a, pol) == 0 /* NSApplicationActivationPolicyRegular */)) {
                usleep(300000);
                break;
            }
            if (kill(pid, 0)) break;
            usleep(100000);
        }
        TR(1, "[ls] %s: foreground after %.1f s\n", path, k / 10.0);
    }
    return 1;
}

/* an asynchronous launch (kLSLaunchAsync) is answered with a kEventAppLaunchNotification Carbon event
   {kEventParamProcessID, kEventParamLaunchRefCon, kEventParamLaunchErr}: Word 2004 starts its Database
   Daemon so and waits for it (its Project Gallery took no clicks meanwhile). PPCX_NO_LSNOTIFY=1 turns it off. */
static void notify_launch(cpu_t *c, pid_t pid, ga_t refcon) {
    static u32 f_ce, f_sep, f_mq, f_post, f_rel;
    int (*gpp)(pid_t, u32 *);
    u32 psn[2] = {0, 0}, m, evp, buf;
    ga_t a[6], ev;
    int k;
    if (getenv("PPCX_NO_LSNOTIFY")) return;
    if (!f_ce) {
        f_ce = guest_sym("HIToolbox", "_CreateEvent");
        f_sep = guest_sym("HIToolbox", "_SetEventParameter");
        f_mq = guest_sym("HIToolbox", "_GetMainEventQueue");
        f_post = guest_sym("HIToolbox", "_PostEventToQueue");
        f_rel = guest_sym("HIToolbox", "_ReleaseEvent");
    }
    if (!f_ce || !f_sep || !f_mq || !f_post || !f_rel) return;
    {
        void *h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
        gpp = h ? (int (*)(pid_t, u32 *))dlsym(h, "GetProcessForPID") : 0;
        for (k = 0; gpp && k < 40 && gpp(pid, psn); k++) usleep(25000); /* (the new process checks in shortly) */
    }
    m = guest_scratch_mark();
    evp = guest_scratch(8);
    buf = guest_scratch(24);
    /* CreateEvent(alloc, class, kind, when (f1, shadowing r6-r7, in ppc64 r6), attrs, &ev) */
    ga_t a7[7] = {0, 0x6170706c, 4, 0, 0, 0, evp};
    if (WSZ == 8) a7[5] = evp;
    c->fpr[1] = 0;
    if (!(guest_call(c, f_ce, WSZ == 8 ? 6 : 7, a7) & 0xffff) && (ev = ldp(evp))) {
        st32(buf, psn[0]);
        st32(buf + 4, psn[1]);
        stp(buf + 8, refcon);
        st32(buf + 16, 0);
        a[0] = ev;
        a[1] = 'psn ';
        a[2] = 'psn ';
        a[3] = 8;
        a[4] = buf;
        guest_call(c, f_sep, 5, a);
        a[0] = ev;
        a[1] = 'lref';
        a[2] = 'magn';
        a[3] = WSZ;
        a[4] = buf + 8;
        guest_call(c, f_sep, 5, a);
        a[0] = ev;
        a[1] = 'err ';
        a[2] = 'osst';
        a[3] = 4;
        a[4] = buf + 16;
        guest_call(c, f_sep, 5, a);
        {
            ga_t q = guest_call(c, f_mq, 0, a);
            a[0] = q;
            a[1] = ev;
            a[2] = 1;
            guest_call(c, f_post, 3, a);
        }
        a[0] = ev;
        guest_call(c, f_rel, 1, a);
        TR(1, "[ls] launch notification: pid %d psn %u.%u refcon %08llx\n", (int)pid, psn[0], psn[1], (u64)refcon);
    }
    guest_scratch_release(m);
}

static void open_app(cpu_t *c, ga_t appref, u32 ndocs, int async, ga_t refcon) {
    char app[1024], exe[1200];
    pid_t pid = 0;
    if (!ls_on() || ndocs || ref_path(c, appref, app, sizeof app) || (ls_unwrap(app, sizeof app), 0) ||
        !app_ppc_exe(app, exe, sizeof exe))
        return;
    if ((pid = running(exe))) {
        TR(1, "[ls] %s is running\n", app);
        if (async) notify_launch(c, pid, refcon);
        hook_skip(0);
        return;
    }
    if (!launch_app(app, &pid)) {
        if (async) notify_launch(c, pid, refcon);
        hook_skip(0);
    }
}

/* LSOpenFromRefSpec(const LSLaunchFSRefSpec *spec, FSRef *outLaunchedRef): spec {appRef, numDocs, itemRefs,
   passThruParams, launchFlags, asyncRefCon} */
void ls_fix_openfromrefspec(cpu_t *c) {
    ga_t spec = ga_of(c->gpr[3]);
    if (!spec || !mem_mapped(spec, O64(24, 44))) return;
    TR(1, "[ls] LSOpenFromRefSpec flags %08x refcon %08llx\n", ld32(spec + 4 * WSZ), (u64)(ldp(spec + O64(20, 36))));
    open_app(c, ldp(spec), (u32)ldl(spec + WSZ),
        (ld32(spec + 4 * WSZ) & 0x00010001) != 0 /* kLSLaunchAsync, or kLSLaunchDefaults (async too) */,
        ldp(spec + O64(20, 36)));
}

/* LSOpenFSRef(const FSRef *inRef, FSRef *outLaunchedRef): an application itself */
void ls_fix_openfsref(cpu_t *c) {
    open_app(c, ga_of(c->gpr[3]), 0, 0, 0);
}

/* LaunchApplication(LaunchParamBlockRec *) of a PowerPC application: the guest Process Manager cannot start
   one (-10827); an installer that relaunches a copy of itself said "Setup cannot be launched" (liboah).
   A PowerPC-only target is started under the translator, or found running; its PSN goes into the block's
   launchProcessSN (offset 20; in 64-bit 24, and an FSRef for the FSSpec). The block's launchAppParameters are not
   handed on. */
void ls_fix_launchapp(cpu_t *c) {
    static u32 fmk;
    ga_t pb = ga_of(c->gpr[3]), spec;
    u32 m;
    ga_t ref, a[2];
    char app[1024], exe[1200];
    pid_t pid = 0;
    if (!ls_on() || !pb || !mem_mapped(pb, O64(28, 32)) || !(spec = ldp(pb + 16))) return;
    if (!fmk) fmk = guest_sym("CarbonCore", "_FSpMakeFSRef");
    if (WSZ == 4 && !fmk) return;
    m = guest_scratch_mark();
    ref = guest_scratch(80);
    a[0] = spec;
    a[1] = ref;
    if (!ref || (WSZ == 8 ? (ref = spec, 0) : (guest_call(c, fmk, 2, a) & 0xffff) != 0) ||
        ref_path(c, ref, app, sizeof app)) {
        guest_scratch_release(m);
        return;
    }
    guest_scratch_release(m);
    ls_unwrap(app, sizeof app);
    if (!app_ppc_exe(app, exe, sizeof exe)) return;
    if (!(pid = running(exe)) && launch_app(app, &pid)) return;
    {
        int (*gpp)(pid_t, u32 *);
        u32 psn[2] = {0, 0};
        int k;
        void *h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
        gpp = h ? (int (*)(pid_t, u32 *))dlsym(h, "GetProcessForPID") : 0;
        for (k = 0; gpp && k < 40 && gpp(pid, psn); k++) usleep(25000);
        st32(pb + O64(20, 24), psn[0]);
        st32(pb + O64(24, 28), psn[1]);
    }
    TR(1, "[ls] LaunchApplication: %s (pid %d)\n", app, (int)pid);
    /* launchAppParameters: {EventRecord (16), refCon, length, data} */
    {
        u32 ap = WSZ == 4 && mem_mapped(pb, 44) ? ld32(pb + 40) : 0;
        if (ap && mem_mapped(ap, 24) && getenv("PPCX_LSTRACE")) {
            u32 len = ld32(ap + 20), k;
            fprintf(stderr, "[ls] LaunchApplication parameters: what %u message %08x where %08x refcon %08x length %u:",
                (unsigned)(ld32(ap) >> 16), ld32(ap + 2), ld32(ap + 6), ld32(ap + 16), len);
            for (k = 0; k < len && k < 96 && mem_mapped(ap + 24 + k, 1); k++)
                fprintf(stderr, "%s%02x", k % 4 ? "" : " ", (*(u8 *)GPTR(ap + 24 + k)));
            fprintf(stderr, "\n");
        }
    }
    hook_skip(0);
}

/* AECreateDesc(DescType, const void *data, Size, AEDesc *): script text naming application "X11". Snow Leopard
   had /Applications/Utilities/X11.app; today the X server is XQuartz, and AppleScript asked "Where is X11?" for
   Wireshark's launcher (ScriptExec: tell application "X11" to activate, before it runs its script), then gave
   up. When XQuartz is installed and no X11.app is, such text names XQuartz instead. PPCX_NO_X11NAME=1: not. */
void ls_fix_aecreatedesc(cpu_t *c) {
    static int ok = -1;
    static ga_t gbuf, gcap;
    static u32 fmalloc;
    u32 ty = c->gpr[3];
    ga_t p = ga_of(c->gpr[4]), n = (ga_t)c->gpr[5];
    const char *s, *hit;
    char *t;
    size_t tl;
    if ((ty != 0x54455854 /* TEXT */ && ty != 0x75746638 /* utf8 */) || !p || n < 17 || n > 65536 || !mem_mapped(p, n))
        return;
    s = (const char *)GPTR(p);
    if (!(hit = memmem(s, n, "application \"X11\"", 17))) return;
    if (ok < 0) {
        struct stat st;
        ok = !getenv("PPCX_NO_X11NAME") && !stat("/Applications/Utilities/XQuartz.app", &st) &&
             stat("/Applications/Utilities/X11.app", &st) && stat("/Applications/X11.app", &st);
    }
    static char rep[600];
    static size_t rl;
    /* the HFS path of XQuartz ("Macintosh HD:Applications:Utilities:XQuartz.app"): the guest's
       AppleScript finds no application by name that is not running, but a path it opens */
    if (ok && !rl) {
        char vol[256] = "Macintosh HD";
        CFURLRef u = CFURLCreateWithFileSystemPath(0, CFSTR("/"), kCFURLPOSIXPathStyle, true);
        CFStringRef vn = 0;
        if (u && CFURLCopyResourcePropertyForKey(u, kCFURLVolumeNameKey, &vn, 0) && vn) {
            CFStringGetCString(vn, vol, sizeof vol, kCFStringEncodingMacRoman);
            CFRelease(vn);
        }
        if (u) CFRelease(u);
        rl = (size_t)snprintf(rep, sizeof rep, "application \"%s:Applications:Utilities:XQuartz.app\"", vol);
    }
    if (!ok || !(t = malloc(n + 64 + 16 * rl))) return;
    tl = 0;
    while (hit) { /* every occurrence */
        size_t pre = (size_t)(hit - s);
        memcpy(t + tl, s, pre);
        tl += pre;
        memcpy(t + tl, rep, rl);
        tl += rl;
        n -= (u32)(pre + 17);
        s = hit + 17;
        if (tl + n + rl > (size_t)c->gpr[5] + 64 + 15 * rl) break;
        hit = n >= 17 ? memmem(s, n, "application \"X11\"", 17) : 0;
    }
    memcpy(t + tl, s, n);
    tl += n;
    if (!fmalloc) fmalloc = guest_sym("libSystem.B.dylib", "_malloc");
    if (gcap < ga_of(tl) + 1) { /* (kept: AECreateDesc copies the data) */
        ga_t a[1];
        a[0] = ga_of(tl) + 64;
        if (!fmalloc || !(gbuf = guest_call(c, fmalloc, 1, a))) {
            gcap = 0;
            free(t);
            return;
        }
        gcap = ga_of(tl) + 64;
    }
    mem_copyout(gbuf, t, tl);
    TR(1, "[ls] script text: application \"X11\" -> %s\n", rep);
    c->gpr[4] = gbuf;
    c->gpr[5] = ga_of(tl);
    free(t);
}

/* LSOpenApplication(const LSApplicationParameters *{version, flags, FSRef *application, ...}, PSN *out): AppleScript
   makes sure a "tell application" target runs this way (kLSLaunchDontSwitch). The guest's Launch Services said
   kLSNoExecutableErr (-10827) for every app of this Mac (no PowerPC code in it) and for PowerPC apps alike, and
   tell application "Finder" / "System Events" failed with -1753. A PowerPC target is started under the
   translator (or found running); any other app outside Behistun's root is opened by this Mac's Launch Services
   with the guest's flags (a running app is not brought forward unless asked). The PSN goes to *out.
   PPCX_NO_LSOPENAPP=1: as before. tests/ppc/aeq. */

int ls_openapp_on(void) {
    return ls_on() && !getenv("PPCX_NO_LSOPENAPP");
}

static int gpp_psn(pid_t pid, ProcessSerialNumber *psn) { /* (GetProcessForPID, as above) */
    static int (*gpp)(pid_t, ProcessSerialNumber *);
    void *h;
    if (!gpp && (h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices",
                     RTLD_LAZY | RTLD_GLOBAL)))
        *(void **)&gpp = dlsym(h, "GetProcessForPID");
    return gpp && !gpp(pid, psn);
}

/* Before LSOpenApplication(params, psn): a PowerPC app is opened through Behistun and its PSN given back; anything
   else is opened by this Mac. */
void ls_fix_openapplication(cpu_t *c) {
    ga_t p = ga_of(c->gpr[3]), outpsn = ga_of(c->gpr[4]), ref;
    char app[1024], exe[1200];
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    u32 psn[2] = {0, 0};
    pid_t pid = 0;
    if (!p || !mem_mapped(p, O64(12, 20)) || !(ref = ldp(p + O64(8, 12))) || ref_path(c, ref, app, sizeof app)) return;
    if (!strncmp(app, root, strlen(root))) return; /* (10.6's own: the guest's answer) */
    ls_unwrap(app, sizeof app);
    if (app_ppc_exe(app, exe, sizeof exe)) {
        int (*gpp)(pid_t, u32 *);
        int k;
        void *h;
        if (!(pid = running(exe)) && launch_app(app, &pid)) return;
        h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
        gpp = h ? (int (*)(pid_t, u32 *))dlsym(h, "GetProcessForPID") : 0;
        for (k = 0; gpp && k < 40 && gpp(pid, psn); k++) usleep(25000);
        TR(1, "[ls] LSOpenApplication: %s, PowerPC (pid %d)\n", app, (int)pid);
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        FSRef hr;
        LSApplicationParameters ap;
        ProcessSerialNumber hpsn = {0, 0};
        OSStatus e;
        /* (running already: its PSN, no open - this Mac's LSOpenApplication sent a running Finder a reopen event,
           and every tell application "Finder" opened a Finder window) */
        {
            CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)app, (CFIndex)strlen(app), true);
            CFBundleRef b = u ? CFBundleCreate(NULL, u) : NULL;
            CFURLRef xu = b ? CFBundleCopyExecutableURL(b) : NULL;
            char xp[1200];
            if (xu && CFURLGetFileSystemRepresentation(xu, true, (UInt8 *)xp, sizeof xp) && (pid = running(xp)) &&
                gpp_psn(pid, &hpsn)) {
                if (xu) CFRelease(xu);
                if (b) CFRelease(b);
                if (u) CFRelease(u);
                TR(1, "[ls] LSOpenApplication: %s running (pid %d)\n", app, (int)pid);
                psn[0] = hpsn.highLongOfPSN;
                psn[1] = hpsn.lowLongOfPSN;
                if (outpsn && mem_mapped(outpsn, 8)) {
                    st32(outpsn, psn[0]);
                    st32(outpsn + 4, psn[1]);
                }
                hook_skip(0);
                return;
            }
            if (xu) CFRelease(xu);
            if (b) CFRelease(b);
            if (u) CFRelease(u);
        }
        if (FSPathMakeRef((const UInt8 *)app, &hr, NULL)) return;
        memset(&ap, 0, sizeof ap);
        ap.version = 0;
        ap.flags = (LSLaunchFlags)ld32(p + WSZ);
        ap.application = &hr;
        e = LSOpenApplication(&ap, &hpsn);
#pragma clang diagnostic pop
        TR(1, "[ls] LSOpenApplication: %s on this Mac (flags %#x) -> %d\n", app, ld32(p + WSZ), (int)e);
        if (e) {
            hook_skip((u32)e);
            return;
        }
        psn[0] = hpsn.highLongOfPSN;
        psn[1] = hpsn.lowLongOfPSN;
    }
    if (outpsn && mem_mapped(outpsn, 8)) {
        st32(outpsn, psn[0]);
        st32(outpsn + 4, psn[1]);
    }
    hook_skip(0);
}
