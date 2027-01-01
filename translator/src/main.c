/* main.c - ppcx: run a 32-bit PowerPC Mac OS X program on this Mac, natively (arm64).

   usage: ppcx [--root DIR] [-t[t[t]]] PROGRAM [ARG...]
     --root DIR  the PowerPC system (the Snow Leopard export; default $PPCX_ROOT, else /Library/Behistun)
     -t          trace system calls and Mach traps (-tt more, -ttt every instruction)
   The program's own PowerPC dyld (from the root) loads its libraries, as on Snow Leopard. */
#include <limits.h>
#include <fcntl.h>
#include "ppcx.h"
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <unistd.h>
char g_exe_path[1024]; /* the guest program (realpath) */

extern char **environ;

/* A search path's folders inside the root, by the guest's own names: dyld names an image it found there by the
   folder searched, and the launch script's were the root's host paths (/Library/Behistun/System/...): the guest
   saw its frameworks under two names. A bundle loaded by its /System path (Foundation's XQuery.framework, for
   every XPath and XQuery) was then found under the other, taken as not loaded, and NSXMLDocument's
   nodesForXPath gave no nodes - from the launch script only, never from ppcx run directly. ppcx maps
   /System and /usr to the root's copies anyway. Folders outside the root's System and usr (gtb/) stay as they
   are. PPCX_ROOT_SEARCHPATHS=1: as given. */
static char *guest_search(char *d) {
    static const char *const vars[] = {"DYLD_LIBRARY_PATH=", "DYLD_FRAMEWORK_PATH=", "DYLD_FALLBACK_LIBRARY_PATH=",
        "DYLD_FALLBACK_FRAMEWORK_PATH=", 0};
    const char *root = getenv("PPCX_ROOT"), *v, *p;
    char *o, *w;
    size_t rl, l;
    int i;
    if (getenv("PPCX_ROOT_SEARCHPATHS") || !root || !(rl = strlen(root)) || rl > 512) return d;
    for (i = 0; vars[i] && strncmp(d, vars[i], strlen(vars[i])); i++) {}
    if (!vars[i] || !(o = malloc(strlen(d) + 1))) return d;
    l = strlen(vars[i]);
    memcpy(o, d, l);
    w = o + l;
    for (v = d + l; *v; v = *p ? p + 1 : p) {
        size_t n;
        p = strchr(v, ':');
        if (!p) p = v + strlen(v);
        n = (size_t)(p - v);
        if (n > rl && !strncmp(v, root, rl) && (!strncmp(v + rl, "/System/", 8) || !strncmp(v + rl, "/usr/", 5))) {
            v += rl;
            n -= rl;
        }
        if (w > o + l) *w++ = ':';
        memcpy(w, v, n);
        w += n;
    }
    *w = 0;
    free(d);
    return o;
}

/* the guest's environment: XYLD_x (as Behistun's launch script sets them for the translator) become
   its DYLD_x; this process's own DYLD_ settings are not the guest's */
static char **guest_env(void) {
    int n = 0, k = 0;
    char **e, **out;
    for (e = environ; *e; e++) n++;
    out = calloc((size_t)n + 1, sizeof *out);
    for (e = environ; *e; e++) {
        if (!strncmp(*e, "DYLD_", 5)) continue;
        /* (a script's, native: gdb listed it as the program's) */
        if ((!strncmp(*e, "XYLD_INSERT_LIBRARIES=", 22) || !strncmp(*e, "GDB_DYLD_INSERT_LIBRARIES=", 26)) &&
            strstr(*e, "/libppcexec.dylib") && !strchr(*e, ':'))
            continue;
        if (!strncmp(*e, "XYLD_", 5)) {
            size_t l = strlen(*e) + 1;
            char *d = malloc(l);
            memcpy(d, *e, l);
            d[0] = 'D';
            out[k++] = guest_search(d);
            continue;
        }
        /* (the guest's own: reexec_as_guest) */
        if (!strncmp(*e, "CFProcessPath=", 14) && getenv("PPCX_GUEST_CFPP")) {
            const char *g = getenv("PPCX_GUEST_CFPP");
            size_t l = strlen(g) + 15;
            char *d = malloc(l);
            snprintf(d, l, "CFProcessPath=%s", g);
            out[k++] = d;
            continue;
        }
        if (!strncmp(*e, "PPCX_GUEST_CFPP=", 16)) continue;
        out[k++] = *e;
    }
    out[k] = 0;
    return out;
}

/* An app in a bundle is run again from a wrapper bundle named after it (appkit.c: appkit_wrapper), so Launch
   Services, the Dock and Activity Monitor know it by the guest's name and icon, not as the Unix executable
   "ppcx". PPCX_NO_RENAME=1 keeps ppcx as it is. */
int appkit_wrapper(const char *self, char *out, size_t n);

/* Runs this program again as the app's own wrapper (appkit_wrapper), so that this Mac sees the app's name and icon
   and not "ppcx". Returns when there is none to run. */
static void reexec_as_guest(char **argv) {
    char self[2048], tmp[2048], wx[2048];
    uint32_t sz = sizeof self;
    /* (a CFM app runs under LaunchCFMApp: its bundle is OAH_GUEST_EXE's. It was left out, and Launch Services knew
       it as the PowerPC bundle - its Dock tile, recent or kept, had the crossed-out icon after it quit, and a
       click said "PowerPC applications are no longer supported". PPCX_NO_CFMWRAP=1: as before.) */
    const char *ge = getenv("OAH_GUEST_EXE"),
               *gp = strstr(g_exe_path, "/LaunchCFMApp") && ge && *ge && !getenv("PPCX_NO_CFMWRAP") ? ge : g_exe_path;
    int appkit_cfm_file(void);
    if (getenv("PPCX_NO_RENAME") || getenv("PPCX_RENAMED") ||
        (!strstr(gp, ".app/Contents/MacOS/") && !(gp != g_exe_path && appkit_cfm_file())))
        return;
    /* (not as root: Behistun Setup's install script runs Snow Leopard's Python, an app in a bundle, as root with the
       user's HOME - root then owned ~/Library/Caches/ppcx, and the user's own apps got no wrapper: the Dock had
       their PowerPC bundles, crossed out) */
    if (!geteuid()) return;
    if (_NSGetExecutablePath(tmp, &sz) || !realpath(tmp, self)) return;
    if (strstr(self, "/Library/Caches/ppcx/apps/")) return;
    if (!appkit_wrapper(self, wx, sizeof wx)) return;
    setenv("PPCX_RENAMED", "1", 1);
    /* CFProcessPath (the original executable, as Behistun sets it for an app opened as a bundle) is the guest's;
       this process's own CoreFoundation took it too and checked in with Launch Services as the original bundle,
       whose path the Dock keeps for the app's tile after it quits - an unpatched app's tile was the crossed-out
       PowerPC bundle ("PowerPC applications are no longer supported"). The native side gets the wrapper's
       executable; the guest keeps the original (guest_env). PPCX_NO_WRAPPATH=1: as before. */
    if (getenv("CFProcessPath") && *getenv("CFProcessPath") && !getenv("PPCX_NO_WRAPPATH")) {
        setenv("PPCX_GUEST_CFPP", getenv("CFProcessPath"), 1);
        setenv("CFProcessPath", wx, 1);
    }
    argv[0] = wx;
    execv(wx, argv); /* (on failure: on as ppcx) */
}

void appkit_wrapper_launch(const char *self);

/* Library search paths (DYLD_x) that reached this process are a PowerPC program's: it ran a shell command, and
   proc.c's shell_rewrite has the shell start ppcx itself. macOS's dyld used them for ppcx as well. With XQuartz
   installed /usr/X11/lib is among them, its libGLESv2 was taken for ANGLE's, and every OpenGL program started that way
   crashed. They go to the guest (XYLD_x, as for a program started directly), and ppcx runs again without them. */
static void hand_over_search_paths(char **argv) {
    static const char *const vars[] = {"DYLD_LIBRARY_PATH", "DYLD_FRAMEWORK_PATH", "DYLD_FALLBACK_LIBRARY_PATH",
        "DYLD_FALLBACK_FRAMEWORK_PATH", 0};
    char self[2048], x[40];
    uint32_t sz = sizeof self;
    int i, any = 0;
    for (i = 0; vars[i]; i++) {
        const char *v = getenv(vars[i]);
        if (!v) continue;
        snprintf(x, sizeof x, "X%s", vars[i] + 1);
        setenv(x, v, 1);
        unsetenv(vars[i]);
        any = 1;
    }
    if (any && !_NSGetExecutablePath(self, &sz)) execv(self, argv); /* (on failure: on as it is) */
}

/* ppcx [options] PROGRAM [ARGUMENTS]: sets up memory, commpage, stack and the bridges, loads the program and dyld,
   and runs it. */
int main(int argc, char **argv) {
    const char *root;
    hand_over_search_paths(argv);
    root = getenv("PPCX_ROOT");
    /* (a wrapper opened by itself) */
    if ((argc == 1 || (argc == 2 && !strncmp(argv[1], "-psn_", 5))) && !getenv("PPCX_RENAMED")) {
        char t[2048], r[2048];
        uint32_t sz = sizeof t;
        if (!_NSGetExecutablePath(t, &sz) && realpath(t, r) && strstr(r, "/Library/Caches/ppcx/apps/"))
            appkit_wrapper_launch(r);
    }
    { /* proc.c runs PowerPC children with this binary. One inherited stays for an app's wrapper only (it has the app's
         name): through a shell, a 32-bit program got the 64-bit translator of the program that started the shell */
        char t[2048], r[2048], *b;
        uint32_t sz = sizeof t;
        if (!_NSGetExecutablePath(t, &sz) && realpath(t, r) &&
            (!getenv("PPCX_SELF") || ((b = strrchr(r, '/')) && !strcmp(b, WSZ == 8 ? "/ppcx64" : "/ppcx"))))
            setenv("PPCX_SELF", r, 1);
    }
    /* Printing: 10.6's libcups, with no client.conf, talks to cupsd at localhost:631, where today's cupsd does not
       listen (only on its socket): PMServerCreatePrinterList failed with IPP service unavailable (1282) and gave
       NULL instead of the printers - an app counting them crashed, and a real printer was never listed. The guest
       uses the socket (CUPS_SERVER, which libcups 1.4 takes as a socket path). PPCX_NO_CUPSSOCK=1: as before.
       tests/ppc/prtq. */
    if (!getenv("CUPS_SERVER") && !getenv("PPCX_NO_CUPSSOCK") && !access("/private/var/run/cupsd", F_OK))
        setenv("CUPS_SERVER", "/private/var/run/cupsd", 0);
    /* A wrong mach_port_deallocate or vm_deallocate is an error to the guest, as it was on 10.4 to 10.6. Under macOS's
       enhanced security it ends the process instead (EXC_GUARD): off for this process, the port guards alone if the
       kernel keeps the memory ones. tests/replyport.sh */
    {
        task_exc_guard_behavior_t g = 0;
        if (!task_get_exc_guard_behavior(mach_task_self(), &g) && g &&
            task_set_exc_guard_behavior(mach_task_self(), TASK_EXC_GUARD_NONE))
            task_set_exc_guard_behavior(mach_task_self(), g & ~TASK_EXC_GUARD_MP_ALL);
    }
    char path[2048], dpath[2048], exe[2048];
    image_t img, dy;
    cpu_t *c;
    int a = 1;
    if (!root) { /* the subsystem this ppcx belongs to: the folder it is in */
        static char own[2048];
        char *b, dy[2100];
        snprintf(own, sizeof own, "%s", getenv("PPCX_SELF") ? getenv("PPCX_SELF") : "");
        if ((b = strrchr(own, '/'))) *b = 0;
        snprintf(dy, sizeof dy, "%s/usr/lib/dyld", own);
        if (own[0] == '/' && strcmp(own, "/Library/Behistun") && !access(dy, F_OK)) {
            root = own;
            setenv("PPCX_ROOT", root, 1);
        } else
            root = "/Library/Behistun";
    }
    sys_init(root); /* (the service's name depends on the system in the root) */
    /* (the pboard agent: OAH_NAMEBROKER=1) */
    {
        void nb_server_start(void);
        nb_server_start();
    }
    { /* Behistun's launcher log, inherited by the app from the wrapper's launcher: Office 2004 found descriptor 3
         taken and said "cannot load the Microsoft Office shared libraries" (liboah keeps its own logs off it) */
        int fd;
        char fp[PATH_MAX];
        for (fd = 3; fd < 10; fd++)
            if (fcntl(fd, F_GETPATH, fp) != -1 && strstr(fp, "/Library/Logs/Behistun/") && strstr(fp, "rlaunch"))
                close(fd);
    }
    /* PPCX_STDERR=path: ppcx's and the app's stderr appended to that file (an app Launch Services starts has
       none to read; with launchctl setenv for such an app) */
    /* (a test's E2E_APPENV for an app Launch Services opened) */
    {
        void e2e_appenv(void);
        e2e_appenv();
    }
    if (getenv("PPCX_STDERR") && *getenv("PPCX_STDERR")) {
        FILE *f = freopen(getenv("PPCX_STDERR"), "a", stderr);
        if (f) setvbuf(stderr, 0, _IONBF, 0);
    }
    /* One of Behistun's launchd agents (OAH_AGENT): its output into this user's ~/Library/Logs/Behistun/<label>.log.
       The plists named fixed files in /tmp, which the first user to log in then owned: for every other user of the
       Mac launchd could not open them and did not start the agents (EX_CONFIG) - their PowerPC apps hung at start,
       waiting for the pasteboard, font and Launch Services servers. */
    else if (getenv("OAH_AGENT") && *getenv("OAH_AGENT") && !isatty(2) && getenv("HOME") &&
             !strchr(getenv("OAH_AGENT"), '/')) {
        char lp[PATH_MAX];
        FILE *f;
        snprintf(lp, sizeof lp, "%s/Library/Logs", getenv("HOME"));
        mkdir(lp, 0755);
        snprintf(lp, sizeof lp, "%s/Library/Logs/Behistun", getenv("HOME"));
        mkdir(lp, 0755);
        snprintf(lp, sizeof lp, "%s/Library/Logs/Behistun/%s.log", getenv("HOME"), getenv("OAH_AGENT"));
        if ((f = freopen(lp, "a", stderr))) {
            setvbuf(stderr, 0, _IONBF, 0);
            dup2(fileno(stderr), 1);
        }
    }
    /* what earlier versions did to macOS's font database (fontcache.c) */
    if (getenv("OAH_AGENT") && !strcmp(getenv("OAH_AGENT"), "com.behistun.ppc.fontd")) {
        int fontcache_repair(const char *);
        char d[PATH_MAX];
        size_t n = confstr(_CS_DARWIN_USER_CACHE_DIR, d, sizeof d);
        if (n > 1 && n < sizeof d - 32 && fontcache_repair(strcat(d, "com.apple.FontRegistry")) == 1)
            fprintf(stderr,
                "[fonts] removed Snow Leopard's file from macOS's font database folder; macOS makes its own again\n");
    }
    if (getenv("PPCX_FP") && !strcmp(getenv("PPCX_FP"), "g4")) g_fp_g4 = 1;
    if (getenv("PPCX_TRACE")) g_trace = atoi(getenv("PPCX_TRACE"));
    while (a < argc && argv[a][0] == '-') {
        /* (its children too) */
        if (!strcmp(argv[a], "--root") && a + 1 < argc) {
            root = argv[a + 1];
            setenv("PPCX_ROOT", root, 1);
            a += 2;
        } else if (argv[a][1] == 't') {
            g_trace = (int)strlen(argv[a]) - 1;
            a++;
        } else
            break;
    }
    if (a >= argc) {
        fprintf(stderr, "usage: ppcx [--root DIR] [-t] PROGRAM [ARG...]\n");
        return 64;
    }
    if (!realpath(argv[a], exe)) snprintf(exe, sizeof exe, "%s", argv[a]);
    snprintf(g_exe_path, sizeof g_exe_path, "%s", exe);
    /* Drop a stale OAH_GUEST_EXE inherited from a parent PowerPC process when it names a different binary (except
     * LaunchCFMApp). */
    {
        const char *ge = getenv("OAH_GUEST_EXE");
        struct stat s1, s2;
        if (ge && *ge && !strstr(g_exe_path, "/LaunchCFMApp") &&
            (stat(ge, &s1) != 0 || stat(g_exe_path, &s2) != 0 || s1.st_dev != s2.st_dev || s1.st_ino != s2.st_ino)) {
            unsetenv("OAH_GUEST_EXE");
            unsetenv("CFProcessPath");
            unsetenv("PPCX_GUEST_CFPP");
        }
    }
    reexec_as_guest(argv);
    /* (started by a debugger: dbg.h) */
    {
        void dbg_early(void);
        dbg_early();
    }
    mem_init();
    extern char g_root[];
    sys_init(root);
    /* fonts installed since on this Mac (fontcache.c); g_root: the 10.6 or the 10.5 root. PPCX_NO_FONTSYNC=1: not */
    if (g_root[0] && getenv("OAH_AGENT") && !getenv("PPCX_NO_FONTSYNC") &&
        (!strcmp(getenv("OAH_AGENT"), "com.behistun.ppc.fontd") ||
            !strcmp(getenv("OAH_AGENT"), "com.behistun.leopard.ats"))) {
        int fonts_from_mac(const char *, const char *, int), nf;
        char d[PATH_MAX];
        snprintf(d, sizeof d, "%s/Library/Fonts", g_root);
        if (!access(d, W_OK) && (nf = fonts_from_mac("/Library/Fonts", d, 3)))
            fprintf(stderr, "[fonts] %d fonts of this Mac's /Library/Fonts copied for PowerPC programs\n", nf);
    }
    commpage_init();
    guest_init();
    if (!realpath(argv[a], exe)) snprintf(exe, sizeof exe, "%s", argv[a]);
    snprintf(g_exe_path, sizeof g_exe_path, "%s", exe);
    snprintf(path, sizeof path, "%s", exe);
    /* (bridge.c: what the other ppcx processes see of this one) */
    {
        extern void proc_register(void);
        proc_register();
    }
    /* (fontwatch.c: a hung or stale font server is restarted) */
    {
        void fontwatch_start(int, char **);
        fontwatch_start(argc - a, argv + a);
    }
    if (load_macho(path, &img, 0)) return 66;
    { /* PPCX_POKE=addr=word[,addr=word...] (hex): words written into the main program once it is loaded (debugging:
         a branch taken or a value fixed, to make an intermittent case happen every time) */
        const char *pk = getenv("PPCX_POKE");
        while (pk && *pk) {
            char *e;
            u32 ad = (u32)strtoul(pk, &e, 16), v;
            if (*e != '=') break;
            v = (u32)strtoul(e + 1, &e, 16);
            if (mem_mapped(ad, 4)) {
                st32(ad, v);
                fprintf(stderr, "ppcx: [poke] %08x = %08x\n", ad, v);
            }
            pk = *e == ',' ? e + 1 : "";
        }
    }
    char **genv = guest_env();
    c = calloc(1, sizeof *c);
    c->fpscr = 0;
    /* G4: NJ, as Mac OS X starts a thread; SL Rosetta: NJ off (and SAT reads as set) */
    c->vscr = g_fp_g4 ? 0x00010000 : 0x00000001;
    if (img.dylinker[0]) {
        if (load_macho(sys_path(img.dylinker, dpath, sizeof dpath), &dy, 1)) return 66;
        c->pc = dy.entry;
        c->gpr[1] = setup_stack(argc - a, argv + a, genv, exe, img.mh);
        TR(1, "[load] dyld %s at %08x, entry %08x\n", dpath, dy.mh, dy.entry);
    } else {
        /* (a static program starts at its own entry; the stack starts at argc) */
        c->gpr[1] = setup_stack(argc - a, argv + a, genv, exe, img.mh) + WSZ;
        c->pc = img.entry;
    }
    /* (does not return) */
    if (g_blue) {
        void appkit_below_notch(void);
        appkit_below_notch();
        bb_main(c);
    }
    c->thread_port = mach_thread_port();
    mach_note_cpu(c);
    {
        void prof_start(void);
        prof_start();
    }
    {
        void dbg_start(cpu_t *);
        dbg_start(c);
    }
    cpu_run(c);
    TR(1, "[exit] %d after %llu instructions\n", c->exit_code, (unsigned long long)c->ninsn);
    fflush(stdout);
    return c->exit_code;
}
