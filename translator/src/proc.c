/* proc.c - processes: fork, vfork, execve, posix_spawn, wait4 (as Rosetta did them for a translated
   process: a PowerPC program started by the guest runs under ppcx too, a native one natively).

   fork: the host process forks; the child has only the forking thread, so the translator's own locks
   are taken around the fork (each module's *_fork) and the child gets a new task port, thread port and
   thread list. vfork is a fork. execve / posix_spawn: the program (a guest path: the PowerPC root's
   copy when there is one) is looked at: a PowerPC Mach-O (thin, or fat with a ppc slice) or a CFM
   program (under LaunchCFMApp) runs as "ppcx program args..." with the guest's environment (its
   DYLD_ variables as XYLD_, which ppcx hands back to the guest); anything else is run as it is.
   posix_spawn is a fork, its file actions and attributes applied in the child, and an exec; a pipe
   brings an exec failure back. PPCX_PROCLOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <mach-o/dyld.h>

static int proclog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_PROCLOG") ? 1 : 0;
    return v;
}

const char *sys_path(const char *g, char *buf, size_t size);
const char *sys_root_arg(const char *a, char *buf, size_t size);
void mach_fork(int ph, cpu_t *c);
void mem_fork(int ph);
void jit_fork(int ph);
void guest_fork(int ph);
void thr_fork(int ph);

/* a forked child that has not exec'd: no host CF / AppKit (cgs.c) */
int g_in_child;

static pid_t do_fork(cpu_t *c) {
    pid_t p;
    fflush(stdout);
    fflush(stderr);
    thr_fork(0);
    guest_fork(0);
    jit_fork(0);
    mem_fork(0);
    mach_fork(0, c);
    p = fork();
    if (p) {
        mach_fork(1, c);
        mem_fork(1);
        jit_fork(1);
        guest_fork(1);
        thr_fork(1);
        return p;
    }
    mach_fork(2, c);
    mem_fork(2);
    jit_fork(2);
    guest_fork(2);
    thr_fork(2);
    g_in_child = 1;
    return 0;
}

/* fork / vfork: 10.6's convention: r3 = the other's pid, r4 = 1 in the child, 0 in the parent */
int proc_fork(cpu_t *c) {
    pid_t p = do_fork(c);
    if (p < 0) return errno;
    if (proclog() && p) { /* (the parent: a child's stderr is often a pipe) */
        const char *guest_where(u32 a, char *buf, int n);

        char w[160];
        ga_t sp = ga_of(c->gpr[1]);
        int f;
        fprintf(stderr, "[proc] fork -> %d (pid %d) lr %s\n", p, getpid(), guest_where(c->lr, w, sizeof w));
        for (f = 0; f < 12 && sp && sp < 0xfffff000u && mem_mapped(sp, 12); f++) {
            ga_t nsp = ldp(sp);
            u32 lr = nsp && mem_mapped(nsp + 2 * WSZ, WSZ) ? ldp(nsp + 2 * WSZ) : 0;
            if (!lr) break;
            fprintf(stderr, "[proc]     %s\n", guest_where(lr, w, sizeof w));
            sp = nsp;
        }
    }
    if (p == 0) {
        c->gpr[3] = (u32)getppid();
        c->gpr[4] = 1;
    } else {
        c->gpr[3] = (u32)p;
        c->gpr[4] = 0;
    }
    return 0;
}

/* ---- exec ---- */
static const char *self_path(void);

/* the translator for 32-bit (ppcx) or 64-bit (ppcx64) PowerPC code: this one or the other, 0 if it is not there. The
   Leopard subsystem's root has both; Snow Leopard's has no 64-bit PowerPC code and only ppcx. (Or side by side: a
   build.) */
static const char *sib_path(int want64) {
    static char p[2][2048];
    static int st[2];
    const char *r = getenv("PPCX_ROOT"), *nm = want64 ? "ppcx64" : "ppcx";
    char *b;
    if (want64 == (WSZ == 8)) return self_path();
    if (!st[want64]) {
        if (r) snprintf(p[want64], sizeof p[0], "%s/%s", r, nm);
        if (!r || access(p[want64], X_OK)) {
            snprintf(p[want64], sizeof p[0], "%s", self_path());
            b = strrchr(p[want64], '/');
            b = b ? b + 1 : p[want64];
            snprintf(b, sizeof p[0] - (size_t)(b - p[want64]), "%s", nm);
        }
        st[want64] = access(p[want64], X_OK) ? 2 : 1;
    }
    return st[want64] == 1 ? p[want64] : 0;
}

/* a program of Snow Leopard's subsystem starts one with 64-bit code only: that needs the Leopard subsystem, if it is
   installed. ROOT/behistun starts it there */
static const char *leo_path(void) {
    static char p[2048];
    static int st;
    const char *r = getenv("PPCX_ROOT");
    if (!st) {
        if (r) snprintf(p, sizeof p, "%s/Leopard/ppcx64", r);
        st = r && !access(p, X_OK) ? 1 : 2;
        if (st == 1) {
            snprintf(p, sizeof p, "%s/behistun", r);
            if (access(p, X_OK)) st = 2;
        }
    }
    return st == 1 ? p : 0;
}

static int g_binpref; /* posix_spawn's preferred kind (arch -ppc, -ppc64): 1, 2; 0 none */

/* a PowerPC program? 1: 32-bit code, 2: 64-bit code that ppcx64 is here for, 3: both */
static int is_ppc(const char *hp, int *cfm) {
    unsigned char b[4096];
    int fd = open(hp, O_RDONLY), n, r = 0;
    u32 m, k, nf;
    *cfm = 0;
    if (fd < 0) return 0;
    n = (int)read(fd, b, sizeof b);
    close(fd);
    if (n < 8) return 0;
    if (!memcmp(b, "Joy!peff", 8)) {
        *cfm = 1;
        return 1;
    }
    m = (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
    /* CPU_TYPE_POWERPC */
    if (m == 0xfeedface) return ((u32)b[4] << 24 | (u32)b[5] << 16 | (u32)b[6] << 8 | b[7]) == 18;
    /* CPU_TYPE_POWERPC64 */
    if (m == 0xfeedfacf)
        return ((u32)b[4] << 24 | (u32)b[5] << 16 | (u32)b[6] << 8 | b[7]) == 0x01000012 && (sib_path(1) || leo_path())
                   ? 2
                   : 0;
    if (m == 0xcafebabe) {
        nf = (u32)b[4] << 24 | (u32)b[5] << 16 | (u32)b[6] << 8 | b[7];
        for (k = 0; k < nf && k < 32 && 8 + 20 * k + 4 <= (u32)n; k++) {
            const unsigned char *q = b + 8 + 20 * k;
            u32 ct = (u32)q[0] << 24 | (u32)q[1] << 16 | (u32)q[2] << 8 | q[3];
            if (ct == 18)
                r |= 1;
            else if (ct == 0x01000012 && sib_path(1))
                r |= 2;
        }
    }
    return r;
}

static const char *self_path(void) {
    static char p[2048];
    if (!p[0]) {
        const char *e = getenv("PPCX_SELF");
        char t[2048];
        uint32_t sz = sizeof t;
        if (e && *e)
            snprintf(p, sizeof p, "%s", e);
        else if (!_NSGetExecutablePath(t, &sz)) {
            if (!realpath(t, p)) snprintf(p, sizeof p, "%s", t);
        }
    }
    return p;
}

/* ---- a native shell's PowerPC commands ----
   A guest's `sh -c "..."` (do shell script, system(), popen, NSTask) runs the host's shell, and the host kernel
   cannot exec a PowerPC tool for it (xACT's bundled shntool: "Bad CPU type in executable"; Rosetta did that in
   the kernel). The shells are SIP-protected (no DYLD_INSERT_LIBRARIES), so the command itself is changed: a
   word in command position naming a PowerPC executable without an arm64 slice gets this ppcx in front of it.
   PPCX_NO_SHFIX turns it off. */
static int has_arm64(const char *hp) {
    unsigned char b[4096];
    int fd = open(hp, O_RDONLY), n;
    u32 m, k, nf;
    if (fd < 0) return 0;
    n = (int)read(fd, b, sizeof b);
    close(fd);
    if (n < 8) return 0;
    m = (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
    if (m == 0xcffaedfe) return b[4] == 0x0c && b[7] == 0x01; /* thin 64-bit little-endian: CPU_TYPE_ARM64 */
    if (m == 0xcafebabe) {
        nf = (u32)b[4] << 24 | (u32)b[5] << 16 | (u32)b[6] << 8 | b[7];
        for (k = 0; k < nf && k < 32 && 8 + 20 * k + 4 <= (u32)n; k++) {
            const unsigned char *q = b + 8 + 20 * k;
            if (((u32)q[0] << 24 | (u32)q[1] << 16 | (u32)q[2] << 8 | q[3]) == 0x0100000cu) return 1;
        }
    }
    return 0;
}

static int is_ppc(const char *hp, int *cfm);
static const char *self_path(void);

static int exe_file(const char *w, char *hp, size_t size) {
    struct stat st;
    sys_path(w, hp, size);
    return !stat(hp, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0111);
}

/* the translator for a program (is_ppc's kind): 64-bit code where there is some */
static const char *g_program_ppcx;

static void shell_xlator(int kind, int cfm) {
    g_program_ppcx = sib_path(!cfm && (kind & 2) != 0);
    if (!g_program_ppcx && kind == 2) g_program_ppcx = leo_path();
    if (!g_program_ppcx) g_program_ppcx = self_path();
}

/* the command word w: 1 = a PowerPC path as written, 2 = found on path as out (a PowerPC tool), 0 = neither */
static int needs_ppcx(const char *w, const char *path, char *out, size_t size) {
    char hp[2048], t[2048];
    int cfm, kind;
    const char *d, *e;
    if (strchr(w, '/')) {
        if (!exe_file(w, hp, sizeof hp) || !(kind = is_ppc(hp, &cfm)) || has_arm64(hp)) return 0;
        shell_xlator(kind, cfm);
        return 1;
    }
    for (d = path; d && *d; d = *e ? e + 1 : e) { /* (as the shell looks: the first executable wins) */
        e = strchr(d, ':');
        if (!e) e = d + strlen(d);
        snprintf(t, sizeof t, "%.*s%s%s", (int)(e - d), e > d ? d : ".", "/", w);
        if (e == d) snprintf(t, sizeof t, "./%s", w);
        if (exe_file(t, hp, sizeof hp)) {
            if (!(kind = is_ppc(hp, &cfm)) || has_arm64(hp)) return 0;
            shell_xlator(kind, cfm);
            snprintf(out, size, "%s", t);
            return 2;
        }
    }
    return 0;
}

static void path_assign(char *cur, size_t size, const char *v) { /* PATH=v, with $PATH / ${PATH} in v */
    char t[8192];
    size_t n = 0;
    const char *p = v;
    while (*p && n < sizeof t - 1) {
        size_t l = !strncmp(p, "${PATH}", 7) ? 7 : !strncmp(p, "$PATH", 5) ? 5 : 0;
        if (l) {
            n += (size_t)snprintf(t + n, sizeof t - n, "%s", cur);
            if (n >= sizeof t) n = sizeof t - 1;
            p += l;
        } else
            t[n++] = *p++;
    }
    t[n] = 0;
    snprintf(cur, size, "%s", t);
}

static void sq_quoted(char **o, size_t *n, size_t *cap, const char *s);

static void sq_append(char **o, size_t *n, size_t *cap, const char *s, size_t len) {
    if (*n + len + 1 > *cap) {
        *cap = (*n + len + 1) * 2;
        *o = realloc(*o, *cap);
    }
    memcpy(*o + *n, s, len);
    *n += len;
    (*o)[*n] = 0;
}

static void sq_quoted(char **o, size_t *n, size_t *cap, const char *s) { /* 's' for the shell */
    const char *q;
    sq_append(o, n, cap, "'", 1);
    for (q = s; *q; q++) {
        if (*q == '\'')
            sq_append(o, n, cap, "'\\''", 4);
        else
            sq_append(o, n, cap, q, 1);
    }
    sq_append(o, n, cap, "'", 1);
}

char *shell_rewrite(const char *s, const char *path0) { /* a new command, or 0 when nothing changes */
    static const char *kw[] = {"then", "do", "else", "elif", "if", "while", "until", "exec", "time", "!", "{", "nohup",
        "command", "export", "readonly", "local", 0};
    char *o = 0, val[2048], found[2048], cur[8192];
    size_t n = 0, cap = 0, vn;
    int cmd = 1, changed = 0, k, r;
    const char *p = s;
    snprintf(cur, sizeof cur, "%s", path0 ? path0 : "/usr/bin:/bin:/usr/sbin:/sbin");
    sq_append(&o, &n, &cap, "", 0);
    while (*p) {
        if (cmd) {
            const char *b;
            while (*p == ' ' || *p == '\t') sq_append(&o, &n, &cap, p++, 1);
            if (!*p) break;
            if (strchr(";&|()\n`<>", *p)) {
                if (*p != '<' && *p != '>') {
                    sq_append(&o, &n, &cap, p++, 1);
                    continue;
                }
                cmd = 0;
                continue;
            }
            b = p;
            vn = 0;
            while (*p && !strchr(" \t\n;&|()`<>", *p)) {
                if (*p == '\'') {
                    p++;
                    while (*p && *p != '\'') {
                        if (vn < sizeof val - 1) val[vn++] = *p;
                        p++;
                    }
                    if (*p) p++;
                } else if (*p == '"') {
                    p++;
                    while (*p && *p != '"') {
                        if (*p == '\\' && p[1]) p++;
                        if (vn < sizeof val - 1) val[vn++] = *p;
                        p++;
                    }
                    if (*p) p++;
                } else if (*p == '\\' && p[1]) {
                    p++;
                    if (vn < sizeof val - 1) val[vn++] = *p;
                    p++;
                } else {
                    if (vn < sizeof val - 1) val[vn++] = *p;
                    p++;
                }
            }
            val[vn] = 0;
            for (k = 0; kw[k] && strcmp(kw[k], val); k++);
            if (kw[k] || (strchr(val, '=') && val[0] != '/' && val[0] != '=')) {
                if (!strncmp(val, "PATH=", 5)) path_assign(cur, sizeof cur, val + 5);
                sq_append(&o, &n, &cap, b, (size_t)(p - b));
                continue;
            }
            r = needs_ppcx(val, cur, found, sizeof found);
            if (r) {
                sq_quoted(&o, &n, &cap, g_program_ppcx);
                sq_append(&o, &n, &cap, " ", 1);
                changed = 1;
            }
            if (r == 2)
                sq_quoted(&o, &n, &cap, found);
            else
                sq_append(&o, &n, &cap, b, (size_t)(p - b));
            cmd = 0;
            continue;
        }
        if (*p == '\'') {
            const char *b = p++;
            while (*p && *p != '\'') p++;
            if (*p) p++;
            sq_append(&o, &n, &cap, b, (size_t)(p - b));
            continue;
        }
        if (*p == '\\' && p[1]) {
            sq_append(&o, &n, &cap, p, 2);
            p += 2;
            continue;
        }
        if (*p == '$' && p[1] == '(') {
            sq_append(&o, &n, &cap, p, 2);
            p += 2;
            cmd = 1;
            continue;
        }
        if (strchr(";&|(\n`", *p)) cmd = 1;
        sq_append(&o, &n, &cap, p++, 1);
    }
    if (!changed) {
        free(o);
        return 0;
    }
    return o;
}

static void shell_fix(const char *hp, char **av, char **ev) {
    const char *b = strrchr(hp, '/'), *path = 0;
    int k;
    for (k = 0; ev && ev[k]; k++)
        if (!strncmp(ev[k], "PATH=", 5)) path = ev[k] + 5;
    b = b ? b + 1 : hp;
    if (getenv("PPCX_NO_SHFIX") || (strcmp(b, "sh") && strcmp(b, "bash") && strcmp(b, "zsh") && strcmp(b, "dash") &&
                                       strcmp(b, "ksh") && strcmp(b, "csh") && strcmp(b, "tcsh")))
        return;
    for (k = 1; av[k]; k++) {
        char *r;
        if (av[k][0] != '-' || !strchr(av[k], 'c') || av[k][1] == '-') continue;
        if (!av[k + 1]) return;
        r = shell_rewrite(av[k + 1], path);
        if (proclog()) { /* (to a file: a child's stderr is often the command's pipe) */
            FILE *f = fopen("/tmp/ppcx-shell.log", "a");
            if (f) {
                fprintf(f, "[%d] %s -c %s\n%s%s\n", getpid(), hp, av[k + 1], r ? "  -> " : "  (unchanged)", r ? r : "");
                fclose(f);
            }
        }
        if (r) av[k + 1] = r;
        return;
    }
}

/* a guest NULL-terminated string vector, room for extra in front */
static char **guest_string_vector(ga_t a, int max, int extra) {
    int n = 0, k;
    char **v;
    while (a && n < max && mem_mapped(a + WSZ * (u32)n, WSZ) && ldp(a + WSZ * (u32)n)) n++;
    v = calloc((size_t)(n + extra + 2), sizeof *v);
    for (k = 0; k < n; k++) v[extra + k] = (char *)GPTR(ldp(a + WSZ * (u32)k));
    return v;
}

/* a Mach-O with Intel code only (thin i386 / x86_64, or fat with no slice but those) */
static int intel_only(const char *p) {
    unsigned char h[4096];
    int fd = open(p, O_RDONLY), x86 = 0, other = 0;
    ssize_t n;
    u32 i, nf, magic;
    if (fd < 0) return 0;
    n = read(fd, h, sizeof h);
    close(fd);
    if (n < 8) return 0;
    magic = (u32)h[0] << 24 | (u32)h[1] << 16 | (u32)h[2] << 8 | h[3];
    if (magic == 0xcafebabe) {
        nf = (u32)h[4] << 24 | (u32)h[5] << 16 | (u32)h[6] << 8 | h[7];
        for (i = 0; i < nf && 8 + 20 * (i + 1) <= (u32)n; i++) {
            u32 ct = (u32)h[8 + 20 * i] << 24 | (u32)h[9 + 20 * i] << 16 | (u32)h[10 + 20 * i] << 8 | h[11 + 20 * i];
            if ((ct & 0xffffff) == 7)
                x86++;
            else
                other++;
        }
        return x86 && !other;
    }
    if (magic == 0xcefaedfe || magic == 0xcffaedfe) {
        u32 ct = (u32)h[4] | (u32)h[5] << 8 | (u32)h[6] << 16 | (u32)h[7] << 24;
        return (ct & 0xffffff) == 7;
    }
    return 0;
}

/* the exec itself (does not return on success); errno on failure */
extern int g_dbg;

/* execve for the guest: a PowerPC program runs with ppcx again, a script with its interpreter, and one of this Mac
   as it is, each with the environment it is to have. */
static int exec_guest(const char *gpath, ga_t gargv, ga_t genvp) {
    char hp[2048], **av, **ev, **ev2;
    int cfm = 0, n, k, m, ppc;
    sys_path(gpath, hp, sizeof hp);
    ev = guest_string_vector(genvp, 4096, 0);
    for (n = 0; ev[n]; n++);
    ev2 = calloc((size_t)n + 3, sizeof *ev2);
    for (k = m = 0; k < n; k++) {
        /* (a child gets its own identity) */
        if (!strncmp(ev[k], "PPCX_RENAMED=", 13) || !strncmp(ev[k], "OAH_GUEST_EXE=", 14) ||
            !strncmp(ev[k], "CFProcessPath=", 14) || !strncmp(ev[k], "PPCX_GUEST_CFPP=", 16))
            continue;
        ev2[m++] = ev[k];
    }
    ppc = is_ppc(hp, &cfm);
    /* (a program being debugged: dbg.h) */
    {
        const char *dbg_exec_env(cpu_t *, int), *e = dbg_exec_env(cpu_current(), !ppc);
        if (e) ev2[m++] = strdup(e);
    }
    if (ppc) {
        int j;
        /* the guest's: XYLD_ for ppcx */
        for (j = 0; j < m; j++)
            if (!strncmp(ev2[j], "DYLD_", 5)) {
                char *d = strdup(ev2[j]);
                d[0] = 'X';
                ev2[j] = d;
            }
        /* the translator's own settings (XYLD_ search paths, OAH_GTB, PPCX_ROOT...) go to a PowerPC
           child even when the guest gives it an environment without them: Word 2004 starts its
           FontCacheTool with an empty one, which then found no window server bridge (OAH_GTB) and
           looked up a window server session forever ("Optimizing font menu performance...") */
        {
            extern char **environ;
            char **e;
            int nn = 0;
            for (e = environ; *e; e++) nn++;
            ev2 = realloc(ev2, (size_t)(m + nn + 2) * sizeof *ev2);
            for (e = environ; *e; e++) {
                const char *eq = strchr(*e, '=');
                size_t kl = eq ? (size_t)(eq - *e) + 1 : 0;
                int have = 0;
                if (!kl || (strncmp(*e, "XYLD_", 5) && strncmp(*e, "OAH_", 4) && strncmp(*e, "PPCX_", 5))) continue;
                if (!strncmp(*e, "PPCX_RENAMED=", 13) || !strncmp(*e, "OAH_GUEST_EXE=", 14)) continue;
                for (j = 0; j < m && !have; j++) have = !strncmp(ev2[j], *e, kl);
                if (!have) ev2[m++] = *e;
            }
            ev2[m] = NULL;
        }
        av = guest_string_vector(gargv, 65536, cfm ? 3 : 2);
        /* (a program with both kinds of code runs as 64-bit, as a G5 ran it, unless its starter wants the other) */
        {
            int w64 = cfm ? 0 : ppc == 3 ? g_binpref != 1 : ppc == 2;
            const char *t = sib_path(w64);
            if (!t && ppc == 2 && !cfm && (t = leo_path())) { /* (not this translator's or subsystem's settings) */
                for (j = k = 0; j < m; j++)
                    if (strncmp(ev2[j], "PPCX_SELF=", 10) && strncmp(ev2[j], "PPCX_ROOT=", 10) &&
                        strncmp(ev2[j], "XYLD_", 5))
                        ev2[k++] = ev2[j];
                ev2[m = k] = NULL;
            }
            av[0] = (char *)(t ? t : self_path());
            for (j = 0; j < m; j++)
                if (!strncmp(ev2[j], "PPCX_SELF=", 10)) {
                    char *d = malloc(strlen(av[0]) + 11);
                    sprintf(d, "PPCX_SELF=%s", av[0]);
                    ev2[j] = d;
                }
        }
        if (cfm) { /* CFM: under LaunchCFMApp, as Rosetta did */
            static char lc[2048];
            sys_path("/System/Library/Frameworks/Carbon.framework/Versions/A/Support/LaunchCFMApp", lc, sizeof lc);
            av[1] = lc;
            av[2] = hp;
        } else
            av[1] = hp;
        if (av[cfm ? 3 : 2]) { /* (the guest's argv[0] gives way to the path) */
            for (k = cfm ? 3 : 2; av[k]; k++) av[k] = av[k + 1];
        }
        if (proclog()) fprintf(stderr, "[proc] exec %s under ppcx%s\n", hp, cfm ? " (CFM)" : "");
        execve(av[0], av, ev2);
        return errno;
    }
    av = guest_string_vector(gargv, 65536, 0);
    shell_fix(hp, av, ev2);
    /* /usr/sbin/installer started by a PowerPC program (Adobe CS2's installer runs "installer -pkg X -target V"
       for each package) goes to Behistun's installer shim, as libppcexec sends a script's: today's installer
       refuses every bundle package ("incompatible with this version of macOS") and Adobe's installer then
       reported each one installed. PPCX_NO_INSTALLERSHIM=1: the system's installer. */
    if (!strcmp(hp, "/usr/sbin/installer") && !getenv("PPCX_NO_INSTALLERSHIM") && !getenv("OAH_IN_PKGSHIM")) {
        const char *r = getenv("PPCX_ROOT");
        char d[2048], sh[2300], bs[2300];
        struct stat st;
        if (r && *r)
            snprintf(d, sizeof d, "%s", r);
        else {
            snprintf(d, sizeof d, "%s", self_path());
            char *sl = strrchr(d, '/');
            if (sl) *sl = 0;
        }
        snprintf(sh, sizeof sh, "%s/native/installer-shim", d);
        snprintf(bs, sizeof bs, "%s/native/bash", d);
        if (!stat(sh, &st) && !stat(bs, &st) && (st.st_mode & 0111)) {
            int na = 0, j;
            char **nav;
            for (na = 0; av[na]; na++);
            nav = calloc((size_t)na + 3, sizeof *nav);
            nav[0] = bs;
            nav[1] = sh;
            for (j = 1; j < na; j++) nav[j + 1] = av[j];
            if (proclog()) fprintf(stderr, "[proc] exec %s through %s\n", hp, sh);
            execve(bs, nav, ev2);
        }
    }
    { /* A shell or a shell script the guest runs gets ROOT/native/bash with libppcexec.dylib, as Behistun's
         launcher gives a script handed to it: macOS's /bin/sh is SIP-protected and loads no library, so the
         script saw today's sw_vers (Wireshark's launcher took "27.2.1" for Panther, went looking for the 10.3
         X11 and asked "Where is X11?") and could not start the PowerPC tools it calls. libppcexec answers
         sw_vers from the PowerPC root (10.6.8) and sends a PowerPC exec to Behistun. PPCX_NO_SCRIPTRUN=1: not. */
        static char nb[2048], lib[2048];
        static int ok = -1;
        char line[512] = "";
        const char *b = strrchr(hp, '/');
        if (ok < 0) {
            const char *r = getenv("PPCX_ROOT");
            char d[2048];
            struct stat st;
            if (r && *r)
                snprintf(d, sizeof d, "%s", r);
            else {
                snprintf(d, sizeof d, "%s", self_path());
                char *sl = strrchr(d, '/');
                if (sl) *sl = 0;
            }
            snprintf(nb, sizeof nb, "%s/native/bash", d);
            snprintf(lib, sizeof lib, "%s/native/libppcexec.dylib", d);
            ok = !getenv("PPCX_NO_SCRIPTRUN") && !stat(nb, &st) && (st.st_mode & 0111) && !stat(lib, &st);
        }
        b = b ? b + 1 : hp;
        if (ok) {
            /* (gdb starts a program with $SHELL: "exec PROGRAM ARGS" means the same in all) */
            int shell = !strcmp(hp, "/bin/sh") || !strcmp(hp, "/bin/bash") ||
                        (g_dbg && !strncmp(hp, "/bin/", 5) && strlen(b) > 2 && !strcmp(b + strlen(b) - 2, "sh")),
                /* script 2: another interpreter that the root has (Ruby, Python): libppcexec finds it */
                script = 0, na = 0, j;
            char *iarg = 0;
            if (!shell) {
                int fd = open(hp, O_RDONLY);
                if (fd >= 0) {
                    ssize_t r = read(fd, line, sizeof line - 1);
                    close(fd);
                    line[r > 0 ? r : 0] = 0;
                }
                if (line[0] == '#' && line[1] == '!') {
                    char *q = line + 2, *e;
                    while (*q == ' ' || *q == '\t') q++;
                    e = q;
                    while (*e && *e != ' ' && *e != '\t' && *e != '\n' && *e != '\r') e++;
                    if ((e - q == 7 && !strncmp(q, "/bin/sh", 7)) || (e - q == 9 && !strncmp(q, "/bin/bash", 9))) {
                        script = 1;
                        /* one argument after the interpreter, as the kernel passes it */
                        if (*e == ' ' || *e == '\t') {
                            char *a = e;
                            while (*a == ' ' || *a == '\t') a++;
                            char *z = a;
                            while (*z && *z != '\n' && *z != '\r') z++;
                            while (z > a && (z[-1] == ' ' || z[-1] == '\t')) z--;
                            if (z > a) {
                                *z = 0;
                                iarg = a;
                            }
                        }
                        *e = 0;
                    } else if (!strncmp(q, "/usr/bin/", 9)) {
                        char t[2300], ch = *e;
                        struct stat st;
                        *e = 0;
                        if (!strcmp(q, "/usr/bin/env") && ch == ' ') {
                            q = e + 1;
                            e = q;
                            while (*e && !strchr(" \t\r\n", *e)) e++;
                            *e = 0;
                            q -= 9;
                            memcpy(q, "/usr/bin/", 9);
                        }
                        snprintf(t, sizeof t, "%.*s%s", (int)(strlen(nb) - strlen("/native/bash")), nb, q);
                        if (!stat(t, &st) && (st.st_mode & 0111) && is_ppc(t, &j)) script = 2;
                    }
                }
            }
            if (shell || script) {
                char **nav, **nev;
                int ne;
                for (na = 0; av[na]; na++);
                nav = calloc((size_t)na + 5, sizeof *nav);
                if (shell) {
                    for (j = 0; j < na; j++) nav[j] = av[j];
                } else if (script == 2) {
                    nav[0] = "sh";
                    nav[1] = "-c";
                    nav[2] = "exec \"$0\" \"$@\"";
                    nav[3] = hp;
                    for (j = 1; j < na; j++) nav[j + 3] = av[j];
                } else {
                    int k2 = 0;
                    char *ip = line + 2;
                    while (*ip == ' ' || *ip == '\t') ip++;
                    nav[k2++] = ip; /* argv[0]: /bin/sh keeps bash in its sh mode */
                    if (iarg) nav[k2++] = iarg;
                    nav[k2++] = hp;
                    for (j = 1; j < na; j++) nav[k2++] = av[j];
                }
                for (ne = 0; ev2[ne]; ne++);
                nev = calloc((size_t)ne + 2, sizeof *nev);
                {
                    int have = 0;
                    for (j = 0; j < ne; j++) {
                        if (!strncmp(ev2[j], "DYLD_INSERT_LIBRARIES=", 22)) {
                            if (strstr(ev2[j], lib))
                                nev[j] = ev2[j];
                            else {
                                size_t L = strlen(ev2[j]) + strlen(lib) + 2;
                                char *d2 = malloc(L);
                                snprintf(d2, L, "DYLD_INSERT_LIBRARIES=%s:%s", lib, ev2[j] + 22);
                                nev[j] = d2;
                            }
                            have = 1;
                        } else
                            nev[j] = ev2[j];
                    }
                    if (!have) {
                        size_t L = strlen(lib) + 24;
                        char *d2 = malloc(L);
                        snprintf(d2, L, "DYLD_INSERT_LIBRARIES=%s", lib);
                        nev[ne++] = d2;
                    }
                    nev[ne] = NULL;
                }
                if (proclog()) fprintf(stderr, "[proc] exec %s with %s and libppcexec\n", hp, nb);
                execve(nb, nav, nev);
                /* (failed: the system's shell as before) */
            }
        }
    }
    /* Not PowerPC, and the root's (10.6's own) copy: 10.6 shipped some helpers Intel-only (AddressBook's
       AddressBookSync, for one). Run natively, today's Mac started that 10.6 Intel code under Rosetta, against
       this Mac's frameworks and data (and said it "will not open in macOS 28"). A program in the root that is not
       PowerPC runs as this Mac's own copy of the same path when there is one, and otherwise not at all
       (EBADARCH). Only the 10.6 tree (System, usr, Library); Behistun's own tools in the root are left alone.
       PPCX_ROOT_NATIVE=1: the root's copy, as before. */
    {
        const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
        size_t rl = strlen(root);
        if (rl > 1 && !strncmp(hp, root, rl) &&
            (!strncmp(hp + rl, "/System/", 8) || !strncmp(hp + rl, "/usr/", 5) || !strncmp(hp + rl, "/Library/", 9)) &&
            intel_only(hp) && !getenv("PPCX_ROOT_NATIVE")) {
            if (proclog()) fprintf(stderr, "[proc] %s is 10.6's, not PowerPC: this Mac's %s instead\n", hp, gpath);
            if (strcmp(hp, gpath) && !access(gpath, X_OK)) execve(gpath, av, ev2);
            return EBADARCH;
        }
    }
    if (proclog()) fprintf(stderr, "[proc] exec %s natively\n", hp);
    /* (never to take the root's own files away) */
    {
        const char *b = strrchr(gpath, '/');
        char t[2048];
        b = b ? b + 1 : gpath;
        if (strcmp(b, "rm") && strcmp(b, "rmdir") && strcmp(b, "mv"))
            for (k = 1; av[0] && av[k]; k++)
                if (sys_root_arg(av[k], t, sizeof t)) av[k] = strdup(t);
    }
    execve(hp, av, ev2);
    /* the root's copy cannot run here: this Mac's */
    if (errno == EBADARCH || errno == ENOEXEC) {
        if (strcmp(hp, gpath)) execve(gpath, av, ev2);
    }
    return errno;
}

int proc_execve(cpu_t *c, ga_t path, ga_t argv, ga_t envp) {
    (void)c;
    return exec_guest((const char *)GPTR(path), argv, envp);
}

/* posix_spawn(pid_t *, path, struct _posix_spawn_args_desc *, argv, envp): the descriptor (32-bit): attr_size,
   attrp, file_actions_size, file_actions, port_actions_size, port_actions. attrp: psa_flags (short), sigdefault,
   sigmask, pgroup, binprefs[4]. file_actions: alloc, count, then actions of 1040 bytes: type (0 open, 1 close,
   2 dup2), fd, oflag (dup2: the new fd), mode (u16), path[1024]. */
int proc_spawn(cpu_t *c, ga_t pidp, ga_t path, ga_t ad, ga_t argv, ga_t envp) {
    int pfd[2], err = 0;
    pid_t p;
    ga_t attr = 0, fa = 0;
    /* (sizes and pointers in turn) */
    if (ad && mem_mapped(ad, 6 * WSZ)) {
        attr = ldp(ad + WSZ);
        fa = ldp(ad + 3 * WSZ);
    }
    if (attr && mem_mapped(attr, 16) && (ld16(attr) & 0x40)) {
        /* POSIX_SPAWN_SETEXEC: this process becomes the program (10.6's NSTask spawns so from a temporary
           process, and took a return as a failure: "Task create ... failed: 22" - xACT's encoders) */
        if (proclog()) fprintf(stderr, "[proc] posix_spawn SETEXEC %s\n", (const char *)GPTR(path));
        p = 0;
        pfd[0] = pfd[1] = -1;
    } else {
        if (pipe(pfd)) return errno;
        /* the child's end is moved out of the way of the low descriptors that the file actions below give the program
         */
        {
            int high = fcntl(pfd[1], F_DUPFD_CLOEXEC, 64);
            if (high >= 0) {
                close(pfd[1]);
                pfd[1] = high;
            } else
                fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
        }
        p = do_fork(c);
    }
    if (p < 0) {
        err = errno;
        close(pfd[0]);
        close(pfd[1]);
        return err;
    }
    if (p == 0) {
        u16 fl = attr && mem_mapped(attr, 16) ? ld16(attr) : 0;
        if (pfd[0] >= 0) close(pfd[0]);
        if (fl & 0x8) {
            sigset_t s;
            u32 m = ld32(attr + 8);
            int k;
            sigemptyset(&s);
            for (k = 1; k < 32; k++)
                if (m & (1u << (k - 1))) sigaddset(&s, k);
            sigprocmask(SIG_SETMASK, &s, 0);
        } else {
            sigset_t s;
            sigemptyset(&s);
            sigprocmask(SIG_SETMASK, &s, 0);
        }
        if (fl & 0x4) {
            u32 m = ld32(attr + 4);
            int k;
            for (k = 1; k < 32; k++)
                if (m & (1u << (k - 1))) signal(k, SIG_DFL);
        }
        if (fl & 0x2) setpgid(0, (pid_t)ld32(attr + 12));
        if (fl & 0x1) {
            setgid(getgid());
            setuid(getuid());
        }
        if (fa && mem_mapped(fa, 8)) {
            u32 n = ld32(fa + 4), k;
            for (k = 0; k < n && k < 256; k++) {
                ga_t a = fa + 8 + 1040 * k;
                u32 ty = ld32(a);
                int fd = (int)ld32(a + 4), r = 0;
                if (ty == 0) { /* open */
                    char hp[2048];
                    int o = (int)ld32(a + 8), h, nf;
                    nf = (o & 3) | ((o & 0x8) ? O_APPEND : 0) | ((o & 0x200) ? O_CREAT : 0) |
                         ((o & 0x400) ? O_TRUNC : 0) | ((o & 0x800) ? O_EXCL : 0);
                    sys_path((const char *)GPTR(a + 12), hp, sizeof hp);
                    h = open(hp, nf, ld16(a + 10) ? ld16(a + 10) : 0644);
                    if (h < 0)
                        r = -1;
                    else if (h != fd) {
                        r = dup2(h, fd);
                        close(h);
                    }
                } else if (ty == 1)
                    r = close(fd);
                else if (ty == 2)
                    r = dup2(fd, (int)ld32(a + 8));
                if (r < 0) {
                    err = errno;
                    if (pfd[1] < 0) return err;
                    write(pfd[1], &err, sizeof err);
                    _exit(127);
                }
            }
        }
        if (attr && mem_mapped(attr, 20)) g_binpref = ld32(attr + 16) == 18 ? 1 : ld32(attr + 16) == 0x01000012 ? 2 : 0;
        if (fl & 0x80) kill(getpid(), SIGSTOP); /* POSIX_SPAWN_START_SUSPENDED */
        err = exec_guest((const char *)GPTR(path), argv, envp);
        if (pfd[1] < 0) return err; /* (SETEXEC: the exec failed) */
        write(pfd[1], &err, sizeof err);
        _exit(127);
    }
    close(pfd[1]);
    /* (a signal that interrupts the read, such as another child's SIGCHLD, must not turn a failed exec into a success)
     */
    {
        ssize_t got;
        do got = read(pfd[0], &err, sizeof err);
        while (got < 0 && errno == EINTR);
        if (got != (ssize_t)sizeof err) err = 0;
    }
    close(pfd[0]);
    if (err) {
        pid_t r;
        do r = waitpid(p, 0, 0);
        while (r < 0 && errno == EINTR);
        return err;
    }
    if (pidp && mem_mapped(pidp, 4)) st32(pidp, (u32)p);
    if (proclog()) fprintf(stderr, "[proc] posix_spawn %s -> %d\n", (const char *)GPTR(path), p);
    return 0;
}

/* wait4(pid, int *status, options, struct rusage *): rusage (32-bit): two timevals, 14 longs */
s64 proc_wait4(u32 pid, ga_t statp, u32 opt, ga_t rup) {
    int st = 0;
    struct rusage ru;
    pid_t r;
    memset(&ru, 0, sizeof ru);
    r = wait4((pid_t)(s32)pid, &st, (int)opt, rup ? &ru : 0);
    if (r < 0) return -1;
    if (statp && mem_mapped(statp, 4)) st32(statp, (u32)st);
    {
        void put_rusage(ga_t, const struct rusage *);
        if (rup && mem_mapped(rup, 18 * WSZ)) put_rusage(rup, &ru);
    }
    return r;
}
