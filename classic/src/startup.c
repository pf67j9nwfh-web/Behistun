/* startup.dylib: loaded into Tiger's own Classic Startup, the program with the window in which Mac OS 9 starts up. It
   talks to TruBlueEnvironment through two Mach ports ("Classic_Helper", "BlueBoxMarker") and a file with the picture;
   that still works. What is gone since 10.5 are some calls of the Process Manager's lower half (CPS). The Classic
   subsystem starts TruBlueEnvironment itself. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <syslog.h>
#include <servers/bootstrap.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#define LOG(...) fprintf(stderr, "[startup] " __VA_ARGS__)
#include "sysfolder.h"

static int signal_tbe(int sig) /* its process number, from the shim's file; and send it a signal */
{
    char p[64];
    FILE *f;
    int pid = 0;
    snprintf(p, sizeof p, "/tmp/classic-%d.pid", (int)getuid());
    if ((f = fopen(p, "r"))) {
        fscanf(f, "%d", &pid);
        fclose(f);
    }
    return pid > 1 && !kill(pid, sig) ? pid : 0;
}

static long s_running(long session) {
    if (session) *(Boolean *)session = false;
    return procNotFound;
}

static long s_launch(const char *path, long len, long c, long d, long e, ProcessSerialNumber *psn) {
    int i;
    mach_port_t port;
    for (i = 0; i < 1200; i++, usleep(50000))
        if (!bootstrap_look_up(bootstrap_port, "BlueBoxMarker", &port)) {
            i = signal_tbe(0);
            fprintf(stderr, "[startup] TruBlueEnvironment is there, %d\n", i);
            if (psn && (!i || GetProcessForPID(i, psn))) {
                psn->highLongOfPSN = 0;
                psn->lowLongOfPSN = 0x3ffff;
            }
            return 0;
        }
    return -1712;
}

/* Stop. While Mac OS 9 starts up, TBE doesn't always listen to the first one */
static long s_kill(ProcessSerialNumber *psn) {
    int i, pid = signal_tbe(SIGTERM);
    fprintf(stderr, "[startup] stop %d\n", pid);
    for (i = 0; i < 20 && signal_tbe(0); i++) usleep(100000);
    signal_tbe(SIGKILL);
    return pid ? 0 : procNotFound;
}

/* clicks and keys in the window: to TBE's shim (cl_event_record) */
static long s_record(long psn, const unsigned char *rec) {
    char line[8 + 2 * 0xac + 2] = "!event ", fifo[64];
    int i, n = 7, fd;
    long r = -600;
    if (!rec) return paramErr;
    for (i = 0; i < 0xac; i++) n += sprintf(line + n, "%02x", rec[i]);
    line[n++] = '\n';
    snprintf(fifo, sizeof fifo, "/tmp/classic-%d.fifo", (int)getuid());
    if ((fd = open(fifo, O_WRONLY | O_NONBLOCK)) >= 0) {
        if (write(fd, line, n) == n) r = 0;
        close(fd);
    }
    return r;
}

static long s_event(long psn, const unsigned char *v) /* type, x, y, ?, flags, ?, data */
{
    unsigned char rec[0xac];
    if (!v) return paramErr;
    memset(rec, 0, sizeof rec);
    memcpy(rec + 8, v, 4);
    memcpy(rec + 0xc, v + 4, 8);
    memcpy(rec + 0x14, v + 4, 8);
    memcpy(rec + 0x24, v + 0x10, 4);
    memcpy(rec + 0x6c, v + 0x18, 0x10);
    return s_record(psn, rec);
}

static void s_vsyslog(int pri, const char *fmt, va_list ap) /* its errors, too */
{
    va_list b;
    va_copy(b, ap);
    fprintf(stderr, "[Classic Startup] ");
    vfprintf(stderr, fmt, b);
    va_end(b);
    fputc('\n', stderr);
    vsyslog(pri, fmt, ap);
}

static const struct {
    const char *name;
    void *f;
} calls[] = {{"_vsyslog", s_vsyslog}, {"_CPSIsClassicRunningInAnySession", s_running},
    {"_CPSLaunchApplication", s_launch}, {"_CPSPostKillRequest", s_kill}, {"_CPSPostEventRecordTo", s_record},
    {"_CPSPostEventTo", s_event}};

/* Put them into the program's import pointers (interposing needs the original to exist) */
__attribute__((constructor)) static void init(void) {
    uint32_t im = 0;
    const struct mach_header *mh;
    intptr_t slide;
    system_folder();
    /* 10.4 counts inserted libraries first */
    while (im + 1 < _dyld_image_count() && _dyld_get_image_header(im)->filetype != MH_EXECUTE) im++;
    mh = _dyld_get_image_header(im);
    slide = _dyld_get_image_vmaddr_slide(im);
    const struct load_command *lc = (const struct load_command *)(mh + 1);
    const struct symtab_command *st = 0;
    const struct dysymtab_command *dy = 0;
    const struct segment_command *le = 0, *seg[16];
    int ns = 0, i, done = 0;
    uint32_t j, k, r;
    for (j = 0; j < mh->ncmds; j++, lc = (const struct load_command *)((const char *)lc + lc->cmdsize)) {
        if (lc->cmd == LC_SYMTAB)
            st = (const void *)lc;
        else if (lc->cmd == LC_DYSYMTAB)
            dy = (const void *)lc;
        else if (lc->cmd == LC_SEGMENT) {
            const struct segment_command *s = (const void *)lc;
            if (!strcmp(s->segname, "__LINKEDIT"))
                le = s;
            else if (ns < 16)
                seg[ns++] = s;
        }
    }
    if (!st || !dy || !le) return;
    {
        const char *base = (const char *)(le->vmaddr + slide - le->fileoff), *strs = base + st->stroff;
        const struct nlist *syms = (const void *)(base + st->symoff);
        const uint32_t *ind = (const void *)(base + dy->indirectsymoff);
        for (i = 0; i < ns; i++) {
            const struct section *sec = (const struct section *)(seg[i] + 1);
            for (j = 0; j < seg[i]->nsects; j++, sec++) {
                void **p = (void **)(sec->addr + slide);
                uint32_t t = sec->flags & SECTION_TYPE;
                if (t == S_LAZY_SYMBOL_POINTERS || t == S_NON_LAZY_SYMBOL_POINTERS)
                    for (k = 0; k < sec->size / 4; k++) {
                        uint32_t si = ind[sec->reserved1 + k];
                        if (!(si & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)))
                            for (r = 0; r < sizeof calls / sizeof *calls; r++)
                                if (!strcmp(strs + syms[si].n_un.n_strx, calls[r].name)) {
                                    p[k] = calls[r].f;
                                    done++;
                                }
                    }
            }
        }
    }
    fprintf(stderr, "[startup] %d calls replaced\n", done);
    unsetenv("DYLD_INSERT_LIBRARIES");
    /* with the screen of Mac OS 9, until the user closes that part */
    {
        CFStringRef k = CFSTR("ExpandStatusWindow"), app = CFSTR("com.apple.Classic");
        if (!CFPreferencesCopyValue(k, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost)) {
            CFPreferencesSetValue(k, kCFBooleanTrue, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
            CFPreferencesSynchronize(app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
        }
    }
}
