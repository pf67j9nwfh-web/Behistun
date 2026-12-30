/* libppcexec.dylib - lets native programs started from PowerPC apps run PowerPC programs.
   On Snow Leopard the kernel handed any PowerPC executable to Rosetta, so an installer's shell
   script could call a PowerPC helper tool (Adobe CS2's HFSTest). today's kernel refuses
   ("Bad CPU type in executable"). Behistun runs such scripts with a copy of bash that loads this
   library; its execve / posix_spawn of a PowerPC-only file start ROOT/behistun instead.
   ROOT: $OAH_BEHISTUN_ROOT, else $PPCX_ROOT (the running program's subsystem), else the folder above this
   library (ROOT/native/libppcexec.dylib). */
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libkern/OSByteOrder.h>

/* 1 when this Mac's kernel runs no 32-bit code (macOS 10.15+, Darwin 19+): then a PowerPC program
   whose only Intel part is i386 (xACT's shntool, shorten: i386 + ppc) must go to Behistun too
   ("Bad CPU type in executable" under Behistun 2) */
#include <sys/utsname.h>

static int no_i386(void) {
    static int v = -1;
    if (v < 0) {
        struct utsname u;
        v = !uname(&u) && atoi(u.release) >= 19;
    }
    return v;
}

static int is_ppc_only(const char *path) {
    unsigned char h[4096];
    int fd = open(path, O_RDONLY), n, ppc = 0, x86 = 0;
    unsigned int k, nf;
    if (fd < 0) return 0;
    n = (int)read(fd, h, sizeof h);
    close(fd);
    if (n < 8) return 0;
    /* (ppc, ppc64) */
    if (h[0] == 0xfe && h[1] == 0xed && h[2] == 0xfa && (h[3] | 1) == 0xcf)
        return (OSReadBigInt32(h, 4) & ~0x01000000u) == 18;
    if (h[0] == 0xca && h[1] == 0xfe && h[2] == 0xba && h[3] == 0xbe) {
        nf = OSReadBigInt32(h, 4);
        for (k = 0; k < nf && 8 + 20 * k + 20 <= (unsigned)n; k++) {
            unsigned int ct = OSReadBigInt32(h, 8 + 20 * k);
            if (ct == 18 || ct == 0x01000012) ppc = 1;
            if (ct == 0x01000007 || (ct == 7 && !no_i386())) x86 = 1;
        }
        return ppc && !x86;
    }
    return 0;
}

/* The behistun script that PowerPC programs are to be started with: OAH_BEHISTUN_ROOT's, that of the subsystem the
   program runs in, or the one beside this library. */
static const char *script_path(void) {
    static char s[1200];
    if (!s[0]) {
        const char *r = getenv("OAH_BEHISTUN_ROOT"), *g = getenv("PPCX_ROOT");
        char gb[1200];
        /* started by a program of the Leopard subsystem: that one's version and programs, not Snow Leopard's */
        if (!r && g && *g) {
            snprintf(gb, sizeof gb, "%s/behistun", g);
            if (!access(gb, X_OK)) r = g;
        }
        if (r)
            snprintf(s, sizeof s, "%s/behistun", r);
        else {
            Dl_info di;
            char *sl;
            if (!dladdr((void *)is_ppc_only, &di) || !di.dli_fname) return 0;
            snprintf(s, sizeof s, "%s", di.dli_fname);
            /* ROOT/native */
            if (!(sl = strrchr(s, '/'))) return 0;
            *sl = 0;
            /* ROOT */
            if (!(sl = strrchr(s, '/'))) return 0;
            *sl = 0;
            strlcat(s, "/behistun", sizeof s);
        }
    }
    return s;
}

static char **redirect(const char *path, char *const argv[]) {
    int n = 0, i;
    char **nv;
    while (argv && argv[n]) n++;
    if (!(nv = calloc(n + 3, sizeof *nv))) return 0;
    nv[0] = (char *)script_path();
    nv[1] = (char *)path;
    for (i = 1; i < n; i++) nv[i + 1] = argv[i];
    return nv;
}

/* Children that would lose this library: /bin/sh and /bin/bash are SIP-protected (dyld drops
   DYLD_INSERT_LIBRARIES), so a script's sub-shell or a "#!/bin/sh" helper script ran PowerPC tools
   unaided. Run those with ROOT/native/bash instead. sudo (setuid, same problem) in a process that
   is already root - package scripts under installd: "sudo MakeAnAlias ..." - runs its command
   directly. Returns a new argv and sets *np to the program to run, or 0 to leave the call alone. */
static const char *native_bash(void) {
    static char b[1200];
    const char *s = script_path(), *sl;
    if (!b[0] && s && (sl = strrchr(s, '/'))) snprintf(b, sizeof b, "%.*s/native/bash", (int)(sl - s), s);
    return b[0] ? b : 0;
}

/* Some of macOS's own programs, and shell scripts, have to run differently when a PowerPC program starts them.
   Returns the new arguments (to free) and the program in *np, or 0 to start it as it is. */
static char **sh_redirect(const char *path, char *const argv[], const char **np) {
    int n = 0, i, k;
    char **nv;
    char h[256];
    const char *nb = native_bash();
    while (argv && argv[n]) n++;
    if (!nb || access(nb, X_OK)) return 0;
    if (!strcmp(path, "/bin/sh") || !strcmp(path, "/bin/bash")) {
        if (!(nv = calloc(n + 2, sizeof *nv))) return 0;
        for (i = 0; i < n; i++) nv[i] = argv[i];
        if (!n) nv[0] = (char *)(strcmp(path, "/bin/sh") ? "bash" : "sh");
        *np = nb;
        return nv;
    }
    if (!strcmp(path, "/usr/bin/sw_vers") && !getenv("OAH_NO_SWVERS")) {
        /* the system version the PowerPC program's script sees is the PowerPC root's (10.6.8), as
           its Gestalt and SystemVersion.plist are: Wireshark's launcher script cut the minor number
           out of "27.2.1", took it for Panther and went looking for X11 the 10.3 way */
        static char cmd[1600];
        const char *s = script_path(), *sl = s ? strrchr(s, '/') : 0;
        if (!sl) return 0;
        snprintf(cmd, sizeof cmd,
            "f='%.*s/System/Library/CoreServices/SystemVersion.plist'; g() { /usr/libexec/PlistBuddy -c \"Print $1\" \"$f\"; }; "
            "case \"$1\" in -productName) g ProductName;; -productVersion) g ProductVersion;; -buildVersion) g ProductBuildVersion;; "
            "*) printf 'ProductName:\\t%%s\\nProductVersion:\\t%%s\\nBuildVersion:\\t%%s\\n' \"$(g ProductName)\" \"$(g ProductVersion)\" \"$(g ProductBuildVersion)\";; esac",
            (int)(sl - s), s);
        if (!(nv = calloc(n + 5, sizeof *nv))) return 0;
        nv[0] = "bash";
        nv[1] = "-c";
        nv[2] = cmd;
        nv[3] = "sw_vers";
        for (i = 1; i < n; i++) nv[i + 3] = argv[i];
        *np = nb;
        return nv;
    }
    if (!strcmp(path, "/usr/sbin/installer") && !getenv("OAH_IN_PKGSHIM") && !getenv("OAH_NO_PKGSHIM")) {
        /* a package script installing a nested package (InDesign CS2's LocalizedContent.pkg):
           that package's scripts need PowerPC tools too - go through ROOT/native/installer-shim */
        static char shim[1200];
        const char *sl = strrchr(nb, '/');
        snprintf(shim, sizeof shim, "%.*s/installer-shim", (int)(sl - nb), nb);
        if (access(shim, R_OK)) return 0;
        if (!(nv = calloc(n + 3, sizeof *nv))) return 0;
        nv[0] = "bash";
        nv[1] = shim;
        for (i = 1; i < n; i++) nv[i + 1] = argv[i];
        *np = nb;
        return nv;
    }
    if (geteuid() == 0 && !strcmp(path, "/usr/bin/sudo")) {
        for (k = 1; k < n && argv[k][0] == '-'; k++) /* options; -u/-g/-C/-p/-U/-h take a value */
            if (argv[k][1] && argv[k][2] == 0 && strchr("ugCpUh", argv[k][1]) && k + 1 < n) k++;
        if (k < n && argv[k][0] == '/' && is_ppc_only(argv[k])) {
            if (!(nv = calloc(n + 3, sizeof *nv))) return 0;
            nv[0] = (char *)script_path();
            nv[1] = argv[k];
            i = 2;
            for (k++; k < n; k++) nv[i++] = argv[k];
            *np = nv[0];
            return nv;
        }
        return 0;
    }
    {
        int fd = open(path, O_RDONLY), m, L;
        char *e;
        if (fd < 0) return 0;
        m = (int)read(fd, h, sizeof h - 1);
        close(fd);
        if (m < 4 || h[0] != '#' || h[1] != '!') return 0;
        h[m] = 0;
        if ((e = strchr(h, '\n'))) *e = 0;
        for (e = h + 2; *e == ' ' || *e == '\t'; e++);
        if (!strncmp(e, "/bin/sh", 7))
            L = 7;
        else if (!strncmp(e, "/bin/bash", 9))
            L = 9;
        else
            return 0;
        if (e[L] && e[L] != ' ' && e[L] != '\t' && e[L] != '\r') return 0;
        if (!(nv = calloc(n + 3, sizeof *nv))) return 0;
        nv[0] = (char *)(L == 9 ? "bash" : "sh");
        nv[1] = (char *)path;
        for (i = 1; i < n; i++) nv[i + 1] = argv[i];
        *np = nb;
        return nv;
    }
}

/* The PowerPC program started here is a program of its own: drop the identity of the app whose
   script started it (OAH_GUEST_EXE, CFProcessPath), as ppcx does for a direct PowerPC exec. The
   behistun script sets them for the new program. With the parent's OAH_GUEST_EXE, Wireshark's
   dumpcap passed for its app's main executable and wrote Behistun diagnostics into the stderr
   pipe Wireshark parses ("Unknown message from dumpcap"). */
/* Also: the behistun script runs under SIP-protected /bin/bash, which drops DYLD_* - the library
   paths a script set for its PowerPC program (Wireshark: DYLD_LIBRARY_PATH=Resources/lib, else
   "Library not loaded: /usr/local/lib/libwiretap.0.dylib"). Pass them as OAH_CALLER_DYLD_*, which
   the script hands to the guest dyld. (The strings are leaked: the process execs or spawns next.) */
static char **own_env(char *const envp[]) {
    static const char *keep[] = {
        "DYLD_LIBRARY_PATH=", "DYLD_FRAMEWORK_PATH=", "DYLD_FALLBACK_LIBRARY_PATH=", "DYLD_FALLBACK_FRAMEWORK_PATH="};
    int n = 0, i, j, k;
    char **ne;
    while (envp && envp[n]) n++;
    if (!(ne = calloc(2 * n + 1, sizeof *ne))) return 0;
    for (i = 0, j = 0; i < n; i++) {
        if (!strncmp(envp[i], "OAH_GUEST_EXE=", 14) || !strncmp(envp[i], "CFProcessPath=", 14)) continue;
        if (!strncmp(envp[i], "OAH_CALLER_DYLD_", 16)) continue; /* replaced below when set */
        ne[j++] = envp[i];
        for (k = 0; k < 4; k++)
            if (!strncmp(envp[i], keep[k], strlen(keep[k]))) {
                size_t L = strlen(envp[i]) + 12;
                char *c = malloc(L);
                if (c) {
                    snprintf(c, L, "OAH_CALLER_%s", envp[i]);
                    ne[j++] = c;
                }
            }
    }
    return ne;
}

/* A path this Mac does not have but Behistun's 10.6 root does, for a PowerPC program there: Adobe Illustrator
   CS2's postflight runs "/System/Library/Frameworks/Carbon.framework/Versions/Current/Support/LaunchCFMApp
   <SVG installer>" ("No such file or directory", "error 127: installing SVG"). The root's copy runs through
   Behistun. Returns the root path (static), or 0. OAH_NO_ROOTEXEC=1: not. */
static const char *root_dir(void) {
    static char r[1200];
    const char *sp, *sl;
    if (!r[0] && (sp = script_path()) && (sl = strrchr(sp, '/'))) snprintf(r, sizeof r, "%.*s", (int)(sl - sp), sp);
    return r[0] ? r : 0;
}

/* Apple's Xcode 3 in the subsystem (ROOT/Developer, import_xcode.sh): its scripts, configure and make name /Developer,
   /usr/include and /usr/bin/gcc-4.0. A path that only the root has is the root's, and the tools Xcode put into
   ROOT/usr/bin (gcc, make, ld, m4...) come before this Mac's of that name, which start today's Xcode. 0: as it is. */
static const char *dev_path(const char *path, char *rp, size_t n) {
    static int on = -1;
    const char *root;
    if (!path || path[0] != '/') return 0;
    if (!(root = root_dir())) return 0;
    if (on < 0) {
        snprintf(rp, n, "%s/Developer/usr/bin", root);
        on = !faccessat(AT_FDCWD, rp, F_OK, 0);
    }
    if (!on || (strncmp(path, "/usr/bin/", 9) && !faccessat(AT_FDCWD, path, F_OK, 0))) return 0;
    snprintf(rp, n, "%s%s", root, path);
    return faccessat(AT_FDCWD, rp, F_OK, 0) ? 0 : rp;
}

static int has_ppc(const char *path) {
    unsigned char h[4096];
    int fd = open(path, O_RDONLY), n;
    unsigned int k, nf;
    if (fd < 0) return 0;
    n = (int)read(fd, h, sizeof h);
    close(fd);
    if (n < 8 || OSReadBigInt32(h, 0) != 0xcafebabe) return is_ppc_only(path);
    nf = OSReadBigInt32(h, 4);
    for (k = 0; k < nf && 8 + 20 * k + 20 <= (unsigned)n; k++)
        if ((OSReadBigInt32(h, 8 + 20 * k) & ~0x01000000u) == 18) return 1;
    return 0;
}

/* the arguments of one of this Mac's programs, those that only the root has as the root's (not for rm and mv) */
static char **dev_args(const char *path, char *const argv[]) {
    const char *b = path ? strrchr(path, '/') : 0;
    char rp[1400], **nv = 0;
    int n = 0, i;
    b = b ? b + 1 : path;
    if (!b || !argv || !strcmp(b, "rm") || !strcmp(b, "rmdir") || !strcmp(b, "mv")) return (char **)argv;
    while (argv[n]) n++;
    for (i = 1; i < n; i++)
        if (dev_path(argv[i], rp, sizeof rp)) {
            if (!strncmp(argv[i], "/usr/bin/", 9)) continue;
            if (!nv) {
                if (!(nv = calloc(n + 1, sizeof *nv))) return (char **)argv;
                memcpy(nv, argv, n * sizeof *nv);
            }
            nv[i] = strdup(rp);
        }
    return nv ? nv : (char **)argv;
}

static const char *root_copy(const char *path) {
    static char rp[1400];
    char root[1200];
    const char *sp = script_path(), *sl;
    if (!getenv("OAH_NO_ROOTEXEC") && dev_path(path, rp, sizeof rp)) return rp;
    if (!path || path[0] != '/' || !sp || getenv("OAH_NO_ROOTEXEC") || !access(path, F_OK)) return 0;
    if (strncmp(path, "/System/", 8) && strncmp(path, "/usr/", 5) && strncmp(path, "/Library/", 9)) return 0;
    if (!(sl = strrchr(sp, '/'))) return 0;
    snprintf(root, sizeof root, "%.*s", (int)(sl - sp), sp);
    snprintf(rp, sizeof rp, "%s%s", root, path);
    return is_ppc_only(rp) ? rp : 0;
}

/* A script whose interpreter the root has too ("#!/usr/bin/ruby", "#!/usr/bin/env python"): the root's, as on the
   system the script was made for. Xcode 3's copystrings is Ruby 1.8 and today's Ruby misreads its files; today's Mac
   has no /usr/bin/python at all. Returns the interpreter (allocated), and its arguments in *nvp; or 0. */
static const char *script_interp(const char *path, char *const argv[], char ***nvp) {
    char h[512], rp[1400], *q, *e, *a, *z;
    const char *root = root_dir();
    int fd, m, n = 0, i, k = 0;
    char **nv;
    struct stat st;
    if (!path || !root || getenv("OAH_NO_ROOTEXEC") || access(path, X_OK) || (fd = open(path, O_RDONLY)) < 0) return 0;
    m = (int)read(fd, h, sizeof h - 1);
    close(fd);
    if (m < 4 || h[0] != '#' || h[1] != '!') return 0;
    h[m] = 0;
    if (!(e = strchr(h, '\n'))) return 0;
    *e = 0;
    for (z = e; z > h + 2 && (z[-1] == ' ' || z[-1] == '\t' || z[-1] == '\r');) *--z = 0;
    for (q = h + 2; *q == ' ' || *q == '\t'; q++);
    for (a = q; *a && *a != ' ' && *a != '\t'; a++);
    if (*a) {
        *a++ = 0;
        while (*a == ' ' || *a == '\t') a++;
    }
    if (!strcmp(q, "/usr/bin/env")) {
        if (!*a || strpbrk(a, " \t=/") || *a == '-') return 0;
        snprintf(rp, sizeof rp, "%s/usr/bin/%s", root, a);
        a = "";
    } else if (!strncmp(q, "/usr/bin/", 9))
        snprintf(rp, sizeof rp, "%s%s", root, q);
    else
        return 0;
    if (stat(rp, &st) || !(st.st_mode & 0111) || !has_ppc(rp)) return 0;
    while (argv && argv[n]) n++;
    if (!(nv = calloc(n + 4, sizeof *nv))) return 0;
    nv[k++] = strdup(rp);
    if (*a) nv[k++] = strdup(a);
    nv[k++] = (char *)path;
    for (i = 1; i < n; i++) nv[k++] = argv[i];
    *nvp = nv;
    return nv[0];
}

static int my_execve(const char *path, char *const argv[], char *const envp[]) {
    const char *rc = root_copy(path), *in;
    char **sv;
    if (rc) path = rc;
    if ((in = script_interp(path, argv, &sv))) {
        path = rc = in;
        argv = sv;
    }
    if (path && script_path() && (rc ? has_ppc(path) : is_ppc_only(path))) {
        char **nv = redirect(path, argv), **ne = own_env(envp);
        if (nv) {
            execve(nv[0], nv, ne ? ne : envp);
            free(nv);
        }
        free(ne);
    } else if (path && script_path()) {
        const char *np = 0;
        char **nv = sh_redirect(path, argv, &np);
        if (nv) {
            execve(np, nv, envp);
            free(nv);
        }
    }
    return execve(path, dev_args(path, argv), envp);
}

/* Stands in for posix_spawn: PowerPC programs, and scripts for a PowerPC interpreter, are started with the behistun
   script. */
static int my_posix_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *fa,
    const posix_spawnattr_t *at, char *const argv[], char *const envp[]) {
    const char *rc = root_copy(path), *in;
    char **sv;
    if (rc) path = rc;
    if ((in = script_interp(path, argv, &sv))) {
        path = rc = in;
        argv = sv;
    }
    if (path && script_path() && (rc ? has_ppc(path) : is_ppc_only(path))) {
        char **nv = redirect(path, argv), **ne = own_env(envp);
        int r;
        if (nv) {
            r = posix_spawn(pid, nv[0], fa, at, nv, ne ? ne : envp);
            free(nv);
            free(ne);
            return r;
        }
        free(ne);
    } else if (path && script_path()) {
        const char *np = 0;
        char **nv = sh_redirect(path, argv, &np);
        int r;
        if (nv) {
            r = posix_spawn(pid, np, fa, at, nv, envp);
            free(nv);
            return r;
        }
    }
    return posix_spawn(pid, path, fa, at, dev_args(path, argv), envp);
}

/* what the shell itself looks at (test -d /Developer/SDKs, cd, *, <, the commands on PATH) */
static int my_stat(const char *p, struct stat *s) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    return stat(r ? r : p, s);
}

static int my_lstat(const char *p, struct stat *s) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    return lstat(r ? r : p, s);
}

static int my_access(const char *p, int m) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    return access(r ? r : p, m);
}

static int my_chdir(const char *p) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    return chdir(r ? r : p);
}

static DIR *my_opendir(const char *p) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    return opendir(r ? r : p);
}

static int my_open(const char *p, int f, ...) {
    char b[1400];
    const char *r = dev_path(p, b, sizeof b);
    int m = 0;
    if (f & O_CREAT) {
        va_list ap;
        va_start(ap, f);
        m = va_arg(ap, int);
        va_end(ap);
    }
    return open(r ? r : p, f, m);
}

typedef struct {
    const void *replacement, *replacee;
} interpose_t;

__attribute__((used)) static const interpose_t interposers[] __attribute__((section("__DATA,__interpose"))) = {
    {(const void *)my_execve, (const void *)execve},
    {(const void *)my_posix_spawn, (const void *)posix_spawn},
    {(const void *)my_stat, (const void *)stat},
    {(const void *)my_lstat, (const void *)lstat},
    {(const void *)my_access, (const void *)access},
    {(const void *)my_chdir, (const void *)chdir},
    {(const void *)my_opendir, (const void *)opendir},
    {(const void *)my_open, (const void *)open},
};
