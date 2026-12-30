/* Makes Tiger's Classic preference pane work with Behistun Subsystem for Classic. Behistun's Preference Pane Host loads
   this library before the pane (src/prefpanes/main.m); it rebinds only the pane's own imports, so Apple's pane stays
   unchanged. From the Classic subsystem's UI shim and pane library for Mac OS X 10.5 and 10.6. Log:
   /tmp/classic_ui.log, with CLASSIC_UI_LOG=1. */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <signal.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

static FILE *ui_log;

static int cfg_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("CLASSIC_UI_LOG") != 0;
    return v;
}

static void ui_logf(const char *fmt, ...) {
    va_list ap;
    if (!cfg_log()) return;
    if (!ui_log) {
        ui_log = fopen("/tmp/classic_ui.log", "a");
        if (!ui_log) return;
        setvbuf(ui_log, 0, _IOLBF, 0);
    }
    va_start(ap, fmt);
    fprintf(ui_log, "[%d] ", getpid());
    vfprintf(ui_log, fmt, ap);
    va_end(ap);
}

static void *ui_real(const char *name) {
    static void *h;
    void *p;
    if (!h)
        h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
    p = h ? dlsym(h, name) : 0;
    if (!p) {
        void *c = dlopen("/System/Library/Frameworks/Carbon.framework/Carbon", RTLD_LAZY);
        p = c ? dlsym(c, name) : 0;
    }
    return p;
}

typedef long (*fn8)(long, long, long, long, long, long, long, long);

struct ui_proc {
    UInt32 low, parent;
    OSType type, creator;
    UInt32 attrs;
};

static int ui_fake_procs(struct ui_proc *out, int max);
static int ui_fake_index(const ProcessSerialNumber *p, struct ui_proc *fp, int nf);
static int ui_is_tbe_psn(const ProcessSerialNumber *p);

static pid_t ui_pid(const char *what) /* the pid in one of Classic's files, if that process is still there */
{
    char p[64];
    FILE *f;
    int pid = 0;
    snprintf(p, sizeof p, "/tmp/classic-%d.%s", (int)getuid(), what);
    if (!(f = fopen(p, "r"))) return 0;
    if (fscanf(f, "%d", &pid) != 1 || pid <= 1 || kill(pid, 0)) pid = 0;
    fclose(f);
    return pid;
}

/* (its process is called ppcx here) */
static pid_t ui_tbe_pid(void) {
    return ui_pid("ready");
}

/* Behistun Subsystem for Classic.app is the bundle this library is in */
static int ui_classic_app(char app[1024]) {
    Dl_info di;
    char *q;
    if (!dladdr((void *)ui_classic_app, &di) || !di.dli_fname) return 0;
    strlcpy(app, di.dli_fname, 1024);
    if (!(q = strstr(app, "/Contents/Resources/"))) return 0;
    *q = 0;
    return !strchr(app, '\'');
}

static OSStatus ui_open_classic(void) {
    char sh[2600], app[1024];
    int i;
    if (ui_pid("listening")) return noErr;
    if (!ui_classic_app(app)) return fnfErr;
    snprintf(sh, sizeof sh, "/usr/bin/open -g '%s' --args -quiet", app);
    i = system(sh);
    ui_logf("%s = %d\n", sh, i);
    if (i) return fnfErr;
    /* (its first start after an installation takes longer) */
    for (i = 0; i < 600 && !ui_pid("listening"); i++) usleep(50000);
    return ui_pid("listening") ? noErr : fnfErr;
}

static OSStatus ui_tell_classic(const char *what) {
    char app[1024], sh[1200];
    int r;
    if (ui_open_classic() || !ui_classic_app(app)) return fnfErr; /* The Classic subsystem does the work */
    /* (a PowerPC program's own notifications stay among PowerPC programs) */
    snprintf(sh, sizeof sh, "'%s/Contents/MacOS/Classic' -tell %s", app, what);
    r = system(sh);
    ui_logf("told %s = %d\n", what, r);
    return r ? fnfErr : noErr;
}

static long u_CPSIsClassicRunningInAnySession(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r;
    /* as on 10.4: not running in another session */
    r = procNotFound;
    if (a) *(Boolean *)a = false;
    ui_logf("CPSIsClassicRunningInAnySession(%lx, %lx, %lx) = %ld -> %d\n", a, b, c, r, a ? *(Boolean *)a : -1);
    return r;
}

static long u_CPSStartClassicServices(long a, long b, long c, long d, long e, long f, long g, long h) {
    long r;
    r = ui_tell_classic("io.github.behistun.classic.start");
    ui_logf("CPSStartClassicServices(%lx, %lx, %lx, %lx) = %ld\n", a, b, c, d, r);
    return r;
}

static void ui_dump(const char *what, long p, int n) {
    int i;
    if (!p || !cfg_log()) return;
    ui_logf("  %s:", what);
    for (i = 0; i < n; i++) fprintf(ui_log, " %08lx", ((unsigned long *)p)[i]);
    fprintf(ui_log, "\n");
}

static long u_CPSPostKillRequest(long a, long b, long c, long d, long e, long f, long g, long h) {
    static fn8 rp;
    long r;
    struct ui_proc fp[64];
    int nf;
    if (!rp) rp = (fn8)ui_real("CPSPostKillRequest");
    if ((ui_is_tbe_psn((ProcessSerialNumber *)a) ||
            ((nf = ui_fake_procs(fp, 64)) && ui_fake_index((ProcessSerialNumber *)a, fp, nf) == 0))) {
        ui_tell_classic("io.github.behistun.classic.forcequit");
        r = 0;
    } else
        r = rp ? rp(a, b, c, d, e, f, g, h) : -1;
    ui_logf("CPSPostKillRequest(%lx, %lx, %lx) = %ld\n", a, b, c, r);
    ui_dump("psn", a, 2);
    return r;
}

/* ---- Classic's processes, as the pane and the menu extra expect to find them ----
   Real CPS processes are listed first; then Classic Support ('FNDR'/'bbox', the Finder stand-in) and each Mac OS 9
   application, with the fake PSNs the TBE shim gave them (from /tmp/classic-<uid>.ready and .apps).
   TruBlueEnvironment's own entry is reported as 'APPL'/'bbox' like on 10.4. Info layout (from 10.4):
   [0..1] parent PSN, [2] pid, [3] ?, [4] ?, [5] attributes, [6] type, [7] creator, [8] ?. */
static int ui_fake_procs(struct ui_proc *out, int max) {
    char p[64], line[1024];
    FILE *f;
    int n = 0;
    unsigned long fndr = 0, pid = 0;
    snprintf(p, sizeof p, "/tmp/classic-%d.ready", (int)getuid());
    if (!(f = fopen(p, "r"))) return 0;
    if (fscanf(f, "%lu %lx", &pid, &fndr) < 2) fndr = 0;
    fclose(f);
    if (!fndr || !ui_tbe_pid()) return 0;
    out[n].low = (UInt32)fndr;
    out[n].parent = 1;
    out[n].type = 'FNDR';
    out[n].creator = 'bbox';
    out[n].attrs = 0x400;
    n++;
    snprintf(p, sizeof p, "/tmp/classic-%d.apps", (int)getuid());
    if ((f = fopen(p, "r"))) {
        while (n < max && fgets(line, sizeof line, f)) {
            unsigned long low;
            char cr[8] = "";
            if (sscanf(line, "%lx\t%4c", &low, cr) == 2) {
                out[n].low = (UInt32)low;
                out[n].parent = (UInt32)fndr;
                out[n].type = 'APPL';
                memcpy(&out[n].creator, cr, 4);
                out[n].attrs = 0;
                n++;
            }
        }
        fclose(f);
    }
    return n;
}

static int ui_fake_index(const ProcessSerialNumber *p, struct ui_proc *fp, int nf) {
    int i;
    if (!p || p->highLongOfPSN) return -1;
    for (i = 0; i < nf; i++)
        if (fp[i].low == p->lowLongOfPSN) return i;
    return -1;
}

static int ui_is_tbe_psn(const ProcessSerialNumber *p) {
    pid_t pid = 0, t = ui_tbe_pid();
    return t && p && GetProcessPID(p, &pid) == 0 && pid == t;
}

// The list of processes, with Mac OS 9 and its applications (ui_fake_procs) after the real ones.
static long u_CPSGetNextProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    static fn8 rp;
    long r;
    ProcessSerialNumber *p = (ProcessSerialNumber *)a;
    struct ui_proc fp[64];
    int nf, i;
    if (!rp) rp = (fn8)ui_real("CPSGetNextProcess");
    if (!p) {
        r = rp(a, b, c, d, e, f, g, h);
        goto out;
    }
    nf = ui_fake_procs(fp, 64);
    i = ui_fake_index(p, fp, nf);
    if (i >= 0) { /* inside our list: the next fake one, or the end */
        if (i + 1 < nf) {
            p->highLongOfPSN = 0;
            p->lowLongOfPSN = fp[i + 1].low;
            r = 0;
        } else
            r = procNotFound;
        goto out;
    }
    r = rp(a, b, c, d, e, f, g, h);
    /* after the real ones */
    if (r != 0 && nf) {
        p->highLongOfPSN = 0;
        p->lowLongOfPSN = fp[0].low;
        r = 0;
    }
    /* Tiger's own list needs its process server, which isn't here; the pane then would not follow Classic's state */
    if (r == 1003) r = procNotFound;
out:
    if (cfg_log())
        ui_logf(
            "CPSGetNextProcess = %ld -> %lx.%lx\n", r, p ? (long)p->highLongOfPSN : -1, p ? (long)p->lowLongOfPSN : -1);
    return r;
}

// What the pane asks about a process: Mac OS 9 and its applications answer with TruBlueEnvironment's entry, but
// their own type, creator and parent.
static long u_CPSGetProcessInfo(long a, long b, long c, long d, long e, long f, long g, long h) {
    static fn8 rp;
    long r;
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    UInt32 *info = (UInt32 *)b;
    struct ui_proc fp[64];
    int nf, i;
    if (!rp) rp = (fn8)ui_real("CPSGetProcessInfo");
    if ((nf = ui_fake_procs(fp, 64)) && (i = ui_fake_index(p, fp, nf)) >= 0) {
        /* fill everything (info and the other outputs, e.g. name objects) from TBE's real entry, then patch */
        ProcessSerialNumber tp;
        pid_t tpid = ui_tbe_pid();
        if (tpid && GetProcessForPID(tpid, &tp) == 0) rp((long)&tp, b, c, d, e, f, g, h);
        if (info) {
            info[1] = fp[i].parent;
            info[2] = (UInt32)ui_tbe_pid();
            info[4] = fp[i].type == 'FNDR' ? 0 : 0;
            info[5] = fp[i].attrs;
            info[6] = fp[i].type;
            info[7] = fp[i].creator;
            info[8] = 0xffffffff;
        }
        r = 0;
    } else {
        r = rp(a, b, c, d, e, f, g, h);
        if (r == 0 && info && ui_is_tbe_psn(p)) {
            info[2] = (UInt32)ui_tbe_pid();
            info[6] = 'APPL';
            info[7] = 'bbox';
            info[8] = 0xffffffff;
        }
    }
    if (cfg_log()) {
        ui_logf("CPSGetProcessInfo(%lx.%lx, e %lx) = %ld\n", p ? (long)p->highLongOfPSN : -1,
            p ? (long)p->lowLongOfPSN : -1, e, r);
        if (r == 0) {
            ui_dump("info", b, 10);
            if (e) ui_dump("e", e, 8);
        }
    }
    return r;
}

static void ui_ae_info(const AppleEvent *ev, char *out, size_t n) {
    OSType cls = 0, eid = 0;
    DescType t;
    Size sz;
    AEAddressDesc tgt;
    char addr[64] = "";
    AEGetAttributePtr(ev, keyEventClassAttr, typeType, &t, &cls, sizeof cls, &sz);
    AEGetAttributePtr(ev, keyEventIDAttr, typeType, &t, &eid, sizeof eid, &sz);
    if (AEGetAttributeDesc(ev, keyAddressAttr, typeWildCard, &tgt) == 0) {
        long d[4] = {0};
        Size s = AEGetDescDataSize(&tgt);
        AEGetDescData(&tgt, d, sizeof d);
        snprintf(addr, sizeof addr, "'%.4s' %ld: %lx %lx", (char *)&tgt.descriptorType, (long)s, d[0], d[1]);
        AEDisposeDesc(&tgt);
    }
    snprintf(out, n, "'%.4s'/'%.4s' to %s", (char *)&cls, (char *)&eid, addr);
}

/* Ask TBE (through its FIFO) to send this event to Mac OS 9's Classic Support and hand back the reply. */
static OSStatus ui_ae_relay(const AppleEvent *ev, AppleEvent *reply) {
    char req[128], rep[128], cmd[300];
    Size fl = AESizeOfFlattenedDesc(ev);
    char *buf;
    FILE *f;
    int fd, i;
    OSStatus err = connectionInvalid;
    static int seq;
    snprintf(req, sizeof req, "/tmp/classic-%d.aereq%d.%d", (int)getuid(), (int)getpid(), seq);
    snprintf(rep, sizeof rep, "/tmp/classic-%d.aerep%d.%d", (int)getuid(), (int)getpid(), seq++);
    unlink(rep);
    if (!(buf = malloc(fl)) || AEFlattenDesc(ev, buf, fl, &fl) || !(f = fopen(req, "wb"))) {
        free(buf);
        return err;
    }
    fwrite(buf, 1, fl, f);
    fclose(f);
    free(buf);
    snprintf(cmd, sizeof cmd, "!aerelay %s\t%s\n", req, rep);
    {
        char fifo[128];
        snprintf(fifo, sizeof fifo, "/tmp/classic-%d.fifo", (int)getuid());
        if ((fd = open(fifo, O_WRONLY | O_NONBLOCK)) >= 0) {
            write(fd, cmd, strlen(cmd));
            close(fd);
        } else {
            unlink(req);
            return err;
        }
    }
    for (i = 0; i < 70 && access(rep, F_OK); i++) usleep(100000); /* up to 7 s */
    if ((f = fopen(rep, "rb"))) {
        long len;
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        rewind(f);
        if (len > 0 && (buf = malloc(len)) && fread(buf, 1, len, f) == (size_t)len) {
            AEDesc d;
            if (!AEUnflattenDesc(buf, &d)) {
                if (reply)
                    *reply = d;
                else
                    AEDisposeDesc(&d);
                err = noErr;
            }
        }
        if (len > 0) free(buf);
        fclose(f);
    }
    unlink(req);
    unlink(rep);
    return err;
}

// Apple events for Mac OS 9: stop and restart go to the Classic application, others to TruBlueEnvironment
// (ui_ae_relay).
static long u_AESendMessage(long a, long b, long c, long d, long e, long f, long g, long h) {
    static fn8 p;
    long r;
    char info[160];
    if (!p) p = (fn8)ui_real("AESendMessage");
    ui_ae_info((const AppleEvent *)a, info, sizeof info);
    {
        const AppleEvent *ev = (const AppleEvent *)a;
        OSType cls = 0, eid = 0;
        DescType t;
        Size sz;
        ProcessSerialNumber tp = {0, 0};
        struct ui_proc fp[64];
        int nf = ui_fake_procs(fp, 64);
        AEGetAttributePtr(ev, keyEventClassAttr, typeType, &t, &cls, sizeof cls, &sz);
        AEGetAttributePtr(ev, keyEventIDAttr, typeType, &t, &eid, sizeof eid, &sz);
        if (AEGetAttributePtr(ev, keyAddressAttr, typeProcessSerialNumber, &t, &tp, sizeof tp, &sz) == 0 && nf &&
            tp.highLongOfPSN == 0 && tp.lowLongOfPSN == fp[0].low) {
            long rr = 0;
            if (eid == 'shut' || eid == 'quit')
                ui_tell_classic("io.github.behistun.classic.stop");
            else if (eid == 'rest')
                ui_tell_classic("io.github.behistun.classic.restart");
            else
                rr = ui_ae_relay(ev, (AppleEvent *)b); /* e.g. 'bevt'/'rpri', 'rver' (Memory/Versions tab) */
            ui_logf("AESendMessage(%s) handled by the Classic subsystem = %ld\n", info, rr);
            if (b && rr) AEInitializeDescInline((AEDesc *)b);
            return rr;
        }
    }
    r = p ? p(a, b, c, d, e, f, g, h) : -1;
    ui_logf("AESendMessage(%s, mode %lx, timeout %ld) = %ld\n", info, c, d, r);
    return r;
}

/* the Process Manager view of the same processes (the pane's Stop looks for Classic Support with these) */
static long u_GetNextProcess(long a, long b, long c, long d, long e, long f, long g, long h) {
    ProcessSerialNumber *p = (ProcessSerialNumber *)a;
    struct ui_proc fp[64];
    int nf, i;
    long r;
    if (!p) return GetNextProcess(p);
    nf = ui_fake_procs(fp, 64);
    if ((i = ui_fake_index(p, fp, nf)) >= 0) {
        if (i + 1 < nf) {
            p->highLongOfPSN = 0;
            p->lowLongOfPSN = fp[i + 1].low;
            return 0;
        }
        p->highLongOfPSN = 0;
        p->lowLongOfPSN = 0;
        return procNotFound;
    }
    r = GetNextProcess(p);
    if (r != 0 && nf) {
        p->highLongOfPSN = 0;
        p->lowLongOfPSN = fp[0].low;
        r = 0;
    }
    return r;
}

// As u_CPSGetProcessInfo, for the Process Manager; an application's name comes from the list the shim writes to
// /tmp/classic-UID.apps.
static long u_GetProcessInformation(long a, long b, long c, long d, long e, long f, long g, long h) {
    const ProcessSerialNumber *p = (const ProcessSerialNumber *)a;
    ProcessInfoRec *ir = (ProcessInfoRec *)b;
    struct ui_proc fp[64];
    int nf, i;
    OSErr r;
    if (ir && (nf = ui_fake_procs(fp, 64)) && (i = ui_fake_index(p, fp, nf)) >= 0) {
        ProcessSerialNumber tp;
        pid_t tpid = ui_tbe_pid();
        StringPtr name = ir->processName;
        char line[1024], path[64];
        FILE *fh;
        const char *nm = "Classic Support";
        if (!tpid || GetProcessForPID(tpid, &tp)) return procNotFound;
        r = GetProcessInformation(&tp, ir);
        ir->processNumber = *p;
        ir->processType = fp[i].type;
        ir->processSignature = fp[i].creator;
        if (i > 0) { /* an application: its name from the .apps file */
            snprintf(path, sizeof path, "/tmp/classic-%d.apps", (int)getuid());
            if ((fh = fopen(path, "r"))) {
                while (fgets(line, sizeof line, fh)) {
                    unsigned long low;
                    char *t;
                    if (sscanf(line, "%lx", &low) == 1 && low == p->lowLongOfPSN && (t = strchr(line, '\t')) &&
                        (t = strchr(t + 1, '\t'))) {
                        static char n2[256];
                        char *e2;
                        strlcpy(n2, t + 1, sizeof n2);
                        if ((e2 = strchr(n2, '\t'))) *e2 = 0;
                        if ((e2 = strchr(n2, '\n'))) *e2 = 0;
                        nm = n2;
                    }
                }
                fclose(fh);
            }
        }
        if (name) {
            size_t l = strlen(nm);
            if (l > 63) l = 63;
            name[0] = (unsigned char)l;
            memcpy(name + 1, nm, l);
        }
        if (cfg_log())
            ui_logf("GetProcessInformation(fake %lx) = %d '%.4s'/'%.4s' %s\n", (long)p->lowLongOfPSN, r,
                (char *)&ir->processType, (char *)&ir->processSignature, nm);
        return r;
    }
    return GetProcessInformation(p, ir);
}

/* the state and pid of TruBlueEnvironment, by name in ps */
static long u_popen(long a, long b, long c, long d, long e, long f, long g, long h) {
    char s[100];
    if (!a || !strstr((char *)a, "TruBlueEnviron")) return (long)popen((char *)a, (char *)b);
    ui_logf("popen(\"%s\")\n", (char *)a);
    snprintf(s, sizeof s, "/bin/ps -o stat=,pid= -p %d", (int)ui_tbe_pid());
    return (long)popen(s, (char *)b);
}

/* "Start Classic when you login" and "Hide Classic while starting": the pane keeps them as a login item of loginwindow,
   in a form that macOS no longer reads. Kept beside Classic's own settings instead, and a launch agent opens the
   Classic subsystem at login. */
static CFStringRef ui_app(CFStringRef app) {
    return app && CFEqual(app, CFSTR("loginwindow")) ? CFSTR("com.apple.Classic") : app;
}

// "Start Classic when you log in": writes or removes a launch agent that opens the Classic application.
static void ui_login_item(CFPropertyListRef v) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char app[1024];
    NSEnumerator *e;
    NSDictionary *d, *it = nil;
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/LaunchAgents"],
             *f = [dir stringByAppendingPathComponent:@"io.github.behistun.classic.plist"];
    if (v && CFGetTypeID(v) == CFArrayGetTypeID())
        for (e = [(NSArray *)v objectEnumerator]; (d = [e nextObject]);)
            if ([d isKindOfClass:[NSDictionary class]] && [[d objectForKey:@"Path"] isKindOfClass:[NSString class]] &&
                [[d objectForKey:@"Path"] rangeOfString:@"Classic Startup"].length)
                it = d;
    if (!it)
        unlink([f fileSystemRepresentation]);
    else if (ui_classic_app(app)) {
        NSMutableArray *a = [NSMutableArray
            arrayWithObjects:@"/usr/bin/open", @"-g", [NSString stringWithUTF8String:app], @"--args", @"-atlogin", nil];
        if ([[it objectForKey:@"Hide"] boolValue]) [a addObject:@"-hide"];
        [[NSFileManager defaultManager] createDirectoryAtPath:dir
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:NULL];
        [[NSDictionary dictionaryWithObjectsAndKeys:@"io.github.behistun.classic", @"Label", a, @"ProgramArguments",
            [NSNumber numberWithBool:YES], @"RunAtLoad", nil] writeToFile:f atomically:YES];
    }
    ui_logf("login item: %s\n", it ? [[it description] UTF8String] : "none");
    [pool release];
}

static long u_CFPreferencesCopyValue(long a, long b, long c, long d, long e, long f, long g, long h) {
    return (long)CFPreferencesCopyValue((CFStringRef)a, ui_app((CFStringRef)b), (CFStringRef)c, (CFStringRef)d);
}

static long u_CFPreferencesSetValue(long a, long b, long c, long d, long e, long f, long g, long h) {
    CFPreferencesSetValue((CFStringRef)a, (CFPropertyListRef)b, ui_app((CFStringRef)c), (CFStringRef)d, (CFStringRef)e);
    if (ui_app((CFStringRef)c) != (CFStringRef)c) ui_login_item((CFPropertyListRef)b);
    return 0;
}

static long u_CFPreferencesSynchronize(long a, long b, long c, long d, long e, long f, long g, long h) {
    return CFPreferencesSynchronize(ui_app((CFStringRef)a), (CFStringRef)b, (CFStringRef)c);
}

/* "Show Classic status in menu bar": 10.4's menu bar loaded Apple's Classic.menu; the icon is the Classic subsystem's
   own here, which has it for as long as it is open */
static long u_CoreMenuExtraGetMenuExtra(long id, long out, long c, long d, long e, long f, long g, long h) {
    if (out) *(long *)out = ui_pid("menu");
    return noErr;
}

static long ui_menu(int on) {
    int i;
    OSStatus r = ui_tell_classic(on ? "io.github.behistun.classic.menu.on" : "io.github.behistun.classic.menu.off");
    for (i = 0; !r && i < 60 && !ui_pid("menu") == on; i++) usleep(50000);
    return r;
}

static long u_CoreMenuExtraAddMenuExtra(long a, long b, long c, long d, long e, long f, long g, long h) {
    return ui_menu(1);
}

static long u_CoreMenuExtraRemoveMenuExtra(long a, long b, long c, long d, long e, long f, long g, long h) {
    return ui_menu(0);
}

struct ui_rebind {
    const char *name;
    void *repl;
};
static struct ui_rebind ui_rb[] = {
    {"_CPSIsClassicRunningInAnySession", u_CPSIsClassicRunningInAnySession},
    {"_CPSStartClassicServices", u_CPSStartClassicServices},
    {"_CPSPostKillRequest", u_CPSPostKillRequest},
    {"_CPSGetNextProcess", u_CPSGetNextProcess},
    {"_CPSGetProcessInfo", u_CPSGetProcessInfo},
    {"_AESendMessage", u_AESendMessage},
    {"_GetNextProcess", u_GetNextProcess},
    {"_GetProcessInformation", u_GetProcessInformation},
    {"_popen", u_popen},
    {"_CoreMenuExtraGetMenuExtra", u_CoreMenuExtraGetMenuExtra},
    {"_CoreMenuExtraAddMenuExtra", u_CoreMenuExtraAddMenuExtra},
    {"_CoreMenuExtraRemoveMenuExtra", u_CoreMenuExtraRemoveMenuExtra},
    {"_CFPreferencesCopyValue", u_CFPreferencesCopyValue},
    {"_CFPreferencesSetValue", u_CFPreferencesSetValue},
    {"_CFPreferencesSynchronize", u_CFPreferencesSynchronize},
};

// Makes a loaded library's imports of the functions in ui_rb point to ours.
static void ui_rebind_image(const struct mach_header *mh, intptr_t slide) {
    const struct load_command *lc = (const struct load_command *)(mh + 1);
    const struct symtab_command *st = 0;
    const struct dysymtab_command *dy = 0;
    const struct segment_command *linkedit = 0, *segs[16];
    int nseg = 0, s;
    uint32_t i, j, done = 0;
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
    if (!st || !dy || !linkedit) return;
    {
        const char *base = (const char *)(linkedit->vmaddr + slide - linkedit->fileoff);
        const struct nlist *syms = (const struct nlist *)(base + st->symoff);
        const char *strs = base + st->stroff;
        const uint32_t *ind = (const uint32_t *)(base + dy->indirectsymoff);
        for (s = 0; s < nseg; s++) {
            const struct section *sec = (const struct section *)(segs[s] + 1);
            for (j = 0; j < segs[s]->nsects; j++, sec++) {
                uint32_t type = sec->flags & SECTION_TYPE, k, n, r;
                void **ptrs;
                if (type != S_LAZY_SYMBOL_POINTERS && type != S_NON_LAZY_SYMBOL_POINTERS) continue;
                ptrs = (void **)(sec->addr + slide);
                n = sec->size / sizeof(void *);
                for (k = 0; k < n; k++) {
                    uint32_t si = ind[sec->reserved1 + k];
                    const char *nm;
                    if (si & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)) continue;
                    nm = strs + syms[si].n_un.n_strx;
                    for (r = 0; r < sizeof ui_rb / sizeof *ui_rb; r++)
                        if (!strcmp(nm, ui_rb[r].name)) {
                            ptrs[k] = ui_rb[r].repl;
                            done++;
                        }
                }
            }
        }
    }
    ui_logf("rebound %u imports\n", done);
}

/* ---- "Use the Mac OS 9 Finder" in the Advanced tab ----
   Apple's own setting, never documented: UseRealFinder in com.apple.Classic (current user, current host). The Classic
   subsystem reads it when Classic starts; a running Classic is told at once. The pane's controls are found by their
   action (redirectFolderAction: is "Use Mac OS 9 preferences from your home folder"), so nothing depends on positions.
 */
#define APP CFSTR("com.apple.Classic")
#define KEY CFSTR("UseRealFinder")

@interface ClassicPaneHelper : NSObject {
    NSButton *box;
}
@end
@implementation ClassicPaneHelper

static BOOL RealFinder(void) {
    CFPropertyListRef v;
    BOOL on;
    CFPreferencesSynchronize(APP, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    v = CFPreferencesCopyValue(KEY, APP, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    on = !v || ((CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue(v)) ||
                   (CFGetTypeID(v) == CFNumberGetTypeID() && [(NSNumber *)v boolValue]));
    if (v) CFRelease(v);
    return on;
}

static NSButton *Find(NSView *v, SEL action) {
    NSEnumerator *e;
    NSView *s;
    NSButton *b;
    if ([v isKindOfClass:[NSButton class]] && [(NSButton *)v action] == action) return (NSButton *)v;
    if ([v isKindOfClass:[NSTabView class]]) {
        NSTabViewItem *t;
        for (e = [[(NSTabView *)v tabViewItems] objectEnumerator]; (t = [e nextObject]);)
            if ((b = Find([t view], action))) return b;
        return nil;
    }
    for (e = [[v subviews] objectEnumerator]; (s = [e nextObject]);)
        if ((b = Find(s, action))) return b;
    return nil;
}

// Every so often: tells the pane when Mac OS 9 has started, and adds "Use the Mac OS 9 Finder" to its window, or
// brings it up to date.
- (void)look:(NSTimer *)t {
    static pid_t was = -1;
    pid_t now = ui_tbe_pid();
    /* the Classic subsystem posts this among this Mac's own programs, whose notifications don't get here (its end the
     * pane notices itself) */
    if (now && !was)
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"AppleClassicRunning"
                                                                       object:@"com.apple.Classic"
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
    was = now;
    NSEnumerator *e = [[NSApp windows] objectEnumerator];
    NSWindow *w;
    NSButton *ref = nil, *mb;
    NSRect r, f;
    NSView *in;
    while (!ref && (w = [e nextObject])) {
        ref = Find([w contentView], NSSelectorFromString(@"redirectFolderAction:"));
        /* (the File menu of the Classic subsystem can change it too) */
        if ((mb = Find([w contentView], NSSelectorFromString(@"showDockling:"))))
            [mb setState:ui_pid("menu") ? NSOnState : NSOffState];
    }
    if (!ref) return;
    in = [ref superview];
    /* also in the background: the Classic subsystem can turn it on */
    if (box && [box superview] == in) {
        [box setState:RealFinder() ? NSOnState : NSOffState];
        return;
    }
    [box release];
    box = [[NSButton alloc] initWithFrame:NSZeroRect];
    [box setButtonType:NSSwitchButton];
    [box setTitle:@"Use the Mac OS 9 Finder"];
    [box setFont:[ref font]];
    [[box cell] setControlSize:[[ref cell] controlSize]];
    [box setToolTip:@"Runs the Finder of your Mac OS 9 System Folder in Classic, with its windows and menus."];
    [box setTarget:self];
    [box setAction:@selector(toggle:)];
    [box sizeToFit];
    [ref sizeToFit];
    r = [ref frame];
    f = [box frame];
    f.origin.x = NSMaxX(r) + 18;
    f.origin.y = r.origin.y + (r.size.height - f.size.height) / 2;
    if (NSMaxX(f) > NSMaxX([in bounds]) - 8) f.origin.x = NSMaxX([in bounds]) - 8 - f.size.width;
    [box setFrame:f];
    [box setAutoresizingMask:[ref autoresizingMask]];
    [box setState:RealFinder() ? NSOnState : NSOffState];
    [in addSubview:box];
}

- (void)toggle:(id)sender {
    BOOL on = [box state] == NSOnState;
    int uid = getuid();
    CFPreferencesSetValue(KEY, on ? kCFBooleanTrue : NULL, APP, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSynchronize(APP, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    if ([[NSFileManager defaultManager] fileExistsAtPath:[NSString stringWithFormat:@"/tmp/classic-%d.ready", uid]]) {
        char p[64];
        int fd;
        snprintf(p, sizeof p, "/tmp/classic-%d.fifo", uid);
        if ((fd = open(p, O_WRONLY | O_NONBLOCK)) >= 0) {
            const char *m = on ? "!finder on\n" : "!finder off\n";
            write(fd, m, strlen(m));
            close(fd);
        }
    }
}

@end

static void classic_pane_start(void) {
    static ClassicPaneHelper *h;
    NSTimer *t;
    if (h) return;
    h = [[ClassicPaneHelper alloc] init];
    t = [NSTimer timerWithTimeInterval:0.5 target:h selector:@selector(look:) userInfo:nil repeats:YES];
    [[NSRunLoop currentRunLoop] addTimer:t forMode:NSDefaultRunLoopMode];
    [t setFireDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
}

static void ui_add_image(const struct mach_header *mh, intptr_t slide) {
    Dl_info di;
    if (!dladdr(mh, &di) || !di.dli_fname || !strstr(di.dli_fname, "Classic.prefPane/")) return;
    ui_logf("image %s\n", di.dli_fname);
    ui_rebind_image(mh, slide);
    classic_pane_start();
}

__attribute__((constructor)) static void ui_init(void) {
    _dyld_register_func_for_add_image(ui_add_image);
}
