/* fontwatch.c - the translated font server's health, checked as an app starts.

   Every PowerPC app's ATS calls go to Behistun's guest fontd (com.behistun.ppc.fontd) and its fontworker.
   Two ways they went bad and stayed bad until restarted by hand:
   - fontd hung in a send to fontworker after a client crashed in the middle of a font request: every new
     app's main thread then waited on fontd at start-up and showed no window;
   - fontd kept running for days (Version Cue's always-running PowerPC servers keep it from quitting
     when its last app does) and under an older ppcx, and served Photoshop CS2 a broken CJK family
     ("Could not complete your request because of a program error" at launch).
   An app in a bundle (not one of the agents) now starts a thread that, 2 s in:
   - restarts both agents when fontd started before the installed ppcx was written (an update while
     it ran), unless other PowerPC apps are running: their fonts would go invalid (Word 2004 then drew
     its alerts with no text);
   - sends each agent's Mach service a message with an id no MIG routine has; a running server answers at
     once with MIG_BAD_ID. No answer in 4 s, twice, from an agent that has run for more than 20 s (not one
     still starting): both are restarted (launchctl kickstart -k), and the app's pending request fails over
     to the new fontd as it does when fontd quits.
   PPCX_NO_FONTWATCH=1: off. PPCX_FONTWATCH_LOG=1: report what was checked. */
#include "ppcx.h"
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/sysctl.h>
#include <libproc.h>
#include <pthread.h>
#include <unistd.h>

extern char g_exe_path[];
extern char **environ;
static int fw_log;

static const struct {
    const char *label, *service;
} fw_agents[] =
    {
        {"com.behistun.ppc.fontd", "com.behistun.ppc.FontServer"},
        {"com.behistun.ppc.fontworker", "com.behistun.ppc.FontWorker"},
},
  fw_leopard[] = {{"com.behistun.leopard.ats", "com.behistun.leopard.FontObjectsServer"}};

#define FW_N (guest_leopard() ? 1u : 2u)
#define FW(k) (guest_leopard() ? fw_leopard : fw_agents)[k]

/* the running agent's pid (launchctl print gui/<uid>/<label>), 0 if none */
static pid_t fw_pid(const char *label) {
    char tgt[160], buf[8192];
    int pfd[2];
    pid_t p, r = 0;
    size_t n = 0;
    ssize_t k;
    snprintf(tgt, sizeof tgt, "gui/%u/%s", (unsigned)getuid(), label);
    if (pipe(pfd)) return 0;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    char *av[] = {"launchctl", "print", tgt, 0};
    int ok = !posix_spawn(&p, "/bin/launchctl", &fa, 0, av, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pfd[1]);
    while (ok && n < sizeof buf - 1 && (k = read(pfd[0], buf + n, sizeof buf - 1 - n)) > 0) n += (size_t)k;
    close(pfd[0]);
    if (ok) waitpid(p, 0, 0);
    buf[n] = 0;
    char *s = strstr(buf, "\n\tpid = ");
    if (s) r = (pid_t)atoi(s + 8);
    return r;
}

static long fw_started(pid_t pid) { /* the process's start (seconds), 0 if unknown */
    struct proc_bsdinfo bi;
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != sizeof bi) return 0;
    return (long)bi.pbi_start_tvsec;
}

/* 1: answered, 0: no answer in ms, -1: no such service */
static int fw_ping(const char *service, int ms) {
    mach_port_t sp = MACH_PORT_NULL, rp = MACH_PORT_NULL;
    int res;
    if (bootstrap_look_up(bootstrap_port, service, &sp) != KERN_SUCCESS) return -1;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rp)) {
        mach_port_deallocate(mach_task_self(), sp);
        return -1;
    }

    struct {
        mach_msg_header_t h;
    } m;

    memset(&m, 0, sizeof m);
    m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    m.h.msgh_size = sizeof m;
    m.h.msgh_remote_port = sp;
    m.h.msgh_local_port = rp;
    m.h.msgh_id = 0x7a7a7a;
    kern_return_t kr = mach_msg(
        &m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, (mach_msg_timeout_t)ms, MACH_PORT_NULL);
    if (kr)
        res = kr == MACH_SEND_TIMED_OUT ? 0 : -1;
    else {
        struct {
            mach_msg_header_t h;
            char pad[512];
        } r;

        kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT | MACH_RCV_LARGE, 0, sizeof r, rp, (mach_msg_timeout_t)ms,
            MACH_PORT_NULL);
        res = kr == MACH_RCV_TIMED_OUT ? 0 : 1;
        if (kr == MACH_MSG_SUCCESS) mach_msg_destroy(&r.h);
    }
    mach_port_mod_refs(mach_task_self(), rp, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), sp);
    return res;
}

static void fw_restart(const char *why) {
    fprintf(stderr, "[fonts] restarting the font server: %s\n", why);
    for (unsigned k = 0; k < FW_N; k++) {
        char tgt[160];
        pid_t p;
        snprintf(tgt, sizeof tgt, "gui/%u/%s", (unsigned)getuid(), FW(k).label);
        char *av[] = {"launchctl", "kickstart", "-k", tgt, 0};
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        if (!posix_spawn(&p, "/bin/launchctl", &fa, 0, av, environ)) waitpid(p, 0, 0);
        posix_spawn_file_actions_destroy(&fa);
    }
}

/* other PowerPC apps running now (ppcx processes running an app bundle or LaunchCFMApp, not this one): a restarted
   fontd invalidates the fonts they hold (ATSFontGetFileReference -3182 for every font Word 2004 had: its alerts
   and documents drew no text) */
static int fw_other_apps(void) {
    int n = proc_listallpids(0, 0), k, found = 0;
    pid_t *pids;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (n <= 0 || !(pids = calloc((size_t)n + 64, sizeof *pids))) return 0;
    n = proc_listallpids(pids, (int)(((size_t)n + 64) * sizeof *pids));
    for (k = 0; k < n; k++) {
        int mib[3] = {CTL_KERN, KERN_PROCARGS2, pids[k]};
        size_t sz = 4096;
        char args[4096];
        if (pids[k] == getpid() || proc_pidpath(pids[k], path, sizeof path) <= 0) continue;
        if (!strstr(path, "/ppcx")) continue;
        if (sysctl(mib, 3, args, &sz, 0, 0) || sz < 8) continue;
        args[sz - 1] = 0;
        /* (the arguments as one string) */
        {
            size_t i;
            for (i = sizeof(int); i < sz - 1; i++)
                if (!args[i]) args[i] = ' ';
            if (strstr(args + sizeof(int), ".app/Contents/MacOS/") || strstr(args + sizeof(int), "LaunchCFMApp")) {
                if (fw_log) fprintf(stderr, "[fonts] PowerPC app running: pid %d\n", (int)pids[k]);
                found++;
            }
        }
    }
    free(pids);
    return found;
}

/* The check (above). */
static void *fw_thread(void *a) {
    (void)a;
    sleep(2);
    /* (the agents run the installed ppcx, whatever this app runs) */
    struct stat st;
    long ppcx_m = 0;
    if (stat("/Library/Behistun/ppcx", &st) == 0) ppcx_m = (long)st.st_mtime;
    pid_t fd = fw_pid(FW(0).label);
    long fds = fd ? fw_started(fd) : 0;
    if (fw_log)
        fprintf(stderr, "[fonts] fontd pid %d, up %ld s, ppcx written %ld s ago\n", (int)fd,
            fds ? (long)time(0) - fds : -1, ppcx_m ? (long)time(0) - ppcx_m : -1);
    if (fds && ppcx_m && fds < ppcx_m - 1) {
        int others = fw_other_apps();
        if (!others) {
            fw_restart("it runs an older ppcx");
            return 0;
        }
        fprintf(stderr, "[fonts] the font server runs an older ppcx; left running: %d other PowerPC app(s) use it\n",
            others);
    }
    for (unsigned k = 0; k < FW_N; k++) {
        pid_t p = fw_pid(FW(k).label);
        if (!p) continue; /* not running (launchd starts it at the first request) */
        long s = fw_started(p);
        if (!s || time(0) - s < 20) continue; /* still starting */
        int r = fw_ping(FW(k).service, 4000);
        if (fw_log)
            fprintf(stderr, "[fonts] %s: %s\n", FW(k).service, r > 0 ? "answers" : r ? "no service" : "no answer");
        if (r) continue;
        if (fw_pid(FW(k).label) != p) continue; /* ended meanwhile */
        r = fw_ping(FW(k).service, 4000);
        if (r) continue;
        char why[200];
        snprintf(why, sizeof why, "%s (pid %d) does not answer", FW(k).label, (int)p);
        fw_restart(why);
        return 0;
    }
    return 0;
}

void fontwatch_start(int argc, char **argv) { /* (argv: the guest's; a CFM app's bundle is LaunchCFMApp's argument) */
    pthread_t t;
    int app = strstr(g_exe_path, ".app/Contents/MacOS/") != 0;
    for (int i = 0; i < argc && !app; i++) app = strstr(argv[i], ".app/Contents/MacOS/") != 0;
    if (getenv("PPCX_NO_FONTWATCH") || getenv("OAH_AGENT") || !app) return;
    fw_log = getenv("PPCX_FONTWATCH_LOG") ? 1 : 0;
    if (!pthread_create(&t, 0, fw_thread, 0)) pthread_detach(t);
}
