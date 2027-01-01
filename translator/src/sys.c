/* sys.c - the BSD system calls of a 32-bit PowerPC Darwin process, made on this Mac.

   Calling convention ("sc", xnu ppc): r0 = number, arguments in r3..r10 (a 64-bit argument takes
   two registers, high word first, no padding); the result in r3 (r3:r4 for 64-bit results). On
   success the kernel returns to the instruction after the one following "sc" (that one is the
   branch to cerror); on failure to it, with the errno in r3. Mach traps (negative numbers) return
   to the next instruction with a kern_return_t in r3: mach.c.

   Structures are converted between the guest's big-endian 32-bit layouts and this Mac's. File
   descriptors are the host's own. Paths of the PowerPC system (/System, /usr/lib, ...) come from
   the root folder (sys_path). */
#include <pthread.h>
#define _DARWIN_UNLIMITED_SELECT 1 /* (select with more than FD_SETSIZE descriptors) */
#include <semaphore.h>
#include "ppcx.h"
#include <ifaddrs.h>
#include <net/if.h>
#include <mach/vm_inherit.h>
#include <sys/syscall.h>
#include <sys/shm.h>
#include <poll.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <signal.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <copyfile.h>
#include <sys/mman.h>
#include <sys/sem.h>
#include <sys/msg.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/file.h>
#include <sys/sysctl.h>
#include <sys/ioctl.h>
#include <ctype.h>
#include <sys/uio.h>
#include <sys/attr.h>
#include <sys/socket.h>
#include <dirent.h>
#include <limits.h>
#include <sys/event.h>
#include <sys/mount.h>
#include <sys/fsgetpath.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <libproc.h>
#include <sys/proc_info.h>
#include <pwd.h>
/* cgs_win.h: a window store the kernel writes into is no longer tracked */
void cgs_store_untrack(ga_t a, ga_t len);

char g_root[1024];
static u64 g_nofile_soft; /* a guest's open-file limit below ppcx's own (setrlimit) */
int g_trace;

void sys_init(const char *root) {
    snprintf(g_root, sizeof g_root, "%s", root ? root : "");
}

/* a host path as the guest sees it (F_GETPATH, realpath): without the root and ".prebridge" */
static void guest_path(char *p) {
    size_t rl = strlen(g_root), l;
    if (rl && !strncmp(p, g_root, rl) && p[rl] == '/') memmove(p, p + rl, strlen(p + rl) + 1);
    l = strlen(p);
    if (l > 10 && !strcmp(p + l - 10, ".prebridge")) p[l - 10] = 0;
}

/* "/" is this Mac's root for the apps (below); Behistun's agents keep the root's copy: the guest fontd,
   given this Mac's root, found no fonts in the system and local domains ("No fonts found for domain 0x8") */
/* Behistun's coreservicesd agent sees itself as root, as coreservicesd was: its system universe is then not
   the one of the user it serves (both were uid 501's, and FileIDTreeServerInitCallbacks locked the same
   universe twice: every client waited for ever). The host still checks the user's own rights. */
static int csd_root(void) {
    static int on = -1;
    if (on < 0) {
        const char *a = getenv("OAH_AGENT");
        on = a && svc_is_agent("coreservicesd") && !getenv("PPCX_NO_CSD_ROOT");
    }
    return on;
}

/* "/" is this Mac's root for apps and for the coreservicesd agent, not for fontd (whose fonts are the root's).
   The agent holds the session's File Manager universe: with its "/" the root's copy, both volumes were
   /Library/Behistun there, a volume's name found none (FSMakeFSSpec "Macintosh HD:" -43 in every app) and
   the open panels' Go to Folder went nowhere. */
static int root_is_host(void) {
    static int on = -1;
    if (on < 0) {
        const char *a = getenv("OAH_AGENT");
        on = !getenv("PPCX_ROOTDIR_ROOT") && (!a || svc_is_agent("coreservicesd"));
    }
    return on;
}

int sys_root_is_host(void) {
    return root_is_host();
}

/* PPCX_PREBRIDGE_DYLD=1 (ROOT/rpython): a library's ".prebridge" copy stands for it only for dyld (the
   syscall made from dyld's own code), not for a program reading the file. install.sh's patch step under
   this Python wrote libSystem.B.dylib.prebridge and then read libSystem.B.dylib as that new, empty file. */
static __thread int t_sys_dyld = 1;

static int prebridge_for_caller(void) {
    static int on = -1;
    if (on < 0) on = getenv("PPCX_PREBRIDGE_DYLD") ? 1 : 0;
    return !on || t_sys_dyld;
}

/* A name new to /System is made in the root's copy (sys_path0): this Mac's system volume is sealed. So is a new
   font in /Library/Fonts: PowerPC programs' font server reads the root's copy, and a suitcase an installer put in
   this Mac's folder was never seen (iWork's Palatino, Bank Gothic... on the VM). PPCX_NO_FONTSNEW=1: this Mac's
   folder for those, as before. */
/* Apple's Xcode 3 in the root (ROOT/Developer, import_xcode.sh). This Mac cannot have a /Developer. */
static int root_dev(void) {
    static int on = -1;
    char p[PATH_MAX];
    if (on < 0) {
        snprintf(p, sizeof p, "%s/Developer/usr/bin", g_root);
        on = g_root[0] && !access(p, F_OK);
    }
    return on;
}

/* An argument for one of this Mac's programs (make's cp, sed, install) that names a file only the root has
   (/Developer/..., /usr/include/...): the root's file, or 0. */
const char *sys_root_arg(const char *a, char *buf, size_t size) {
    if (!a || a[0] != '/' || !root_dev() || !access(a, F_OK)) return 0;
    snprintf(buf, size, "%s%s", g_root, a);
    return access(buf, F_OK) ? 0 : buf;
}

/* The subsystem's libraries have PowerPC code only, so Xcode's linker cannot make Intel programs with them as a
   Leopard Mac's did without an SDK: ld reads the libraries of the 10.5 SDK (all kinds of code) in their place. */
extern char g_exe_path[];

/* Xcode 3 in the 32-bit subsystem: its command line tools see Mac OS X 10.5, which they were made for. With 10.6's
   version number gcc set a deployment target that the 10.5 headers refuse, and gdb looked for no program to stop. */
static int dev_tool105(void) {
    static int on = -1;
    size_t n = strlen(g_root);
    if (on < 0)
        on = root_dev() && !guest_leopard() && !strncmp(g_exe_path, g_root, n) &&
             (!strncmp(g_exe_path + n, "/Developer/usr/", 15) || !strncmp(g_exe_path + n, "/usr/", 5));
    return on;
}

/* The headers in Snow Leopard's frameworks need its own /usr/include; with Xcode 3 there, those of the 10.5 SDK are
 * read. */
static const char *sdk105_header(const char *g, char *buf, size_t size) {
    struct stat st;
    if (strncmp(g, "/System/Library/", 16) || !strstr(g, ".framework/") || !strstr(g, "Headers") || !root_dev() ||
        guest_leopard())
        return 0;
    snprintf(buf, size, "%s/Developer/SDKs/MacOSX10.5.sdk%s", g_root, g);
    return stat(buf, &st) ? 0 : buf;
}

static const char *ld_sdk(const char *g, char *buf, size_t size) {
    static int on = -1;
    struct stat st;
    if (on < 0) {
        const char *b = strrchr(g_exe_path, '/');
        b = b ? b + 1 : g_exe_path;
        on = root_dev() && (!strcmp(b, "ld") || !strcmp(b, "ld64") || !strcmp(b, "ld_classic"));
    }
    if (!on || t_sys_dyld || (strncmp(g, "/usr/lib/", 9) && strncmp(g, "/System/Library/", 16))) return 0;
    snprintf(buf, size, "%s/Developer/SDKs/MacOSX10.5.sdk%s", g_root, g);
    if (!stat(buf, &st)) return buf;
    /* (once private, public in 10.5, where the old path is a link that the SDK does not have: DiskArbitration) */
    if (strncmp(g, "/System/Library/PrivateFrameworks/", 34)) return 0;
    snprintf(buf, size, "%s/Developer/SDKs/MacOSX10.5.sdk/System/Library/Frameworks/%s", g_root, g + 34);
    return stat(buf, &st) ? 0 : buf;
}

/* Leopard's quarantine policy ("mb"; 64-bit fields for 32-bit programs too). A label is "q/" and the attribute's text.
   get path, fd, mount point: { path or fd, &length, buffer }; set: { path or fd, length, label }. Unimplemented, the
   File Manager's FSReplaceObject failed with ioErr (-36) for every file with an extended attribute, so a document such
   as Xcode's own source files could not be saved. */
static int mac_mb(u32 op, ga_t a) {
    char p[PATH_MAX], b[1024];
    const char *q = "com.apple.quarantine", *h = 0;
    int fd = -1;
    ssize_t n;
    u32 lp, bp;
    u64 len;
    if (op == 0x56) return 0; /* a built-in sandbox profile: no sandbox here */
    /* this process, a volume: not quarantined */
    if (op == 0x54 || op == 0x58) {
        errno = ENOATTR;
        return -1;
    }
    if (op == 0x57 || op == 0x59) return 0;
    if (op < 0x50 || op > 0x53) {
        errno = ENOSYS;
        return -1;
    }
    if (!mem_mapped(a, 24)) {
        errno = EFAULT;
        return -1;
    }
    if (op & 2)
        fd = (int)ld32(a + 4);
    else {
        if (!mem_mapped(ld32(a + 4), 1)) {
            errno = EFAULT;
            return -1;
        }
        h = sys_path((const char *)GPTR(ld32(a + 4)), p, sizeof p);
    }
    lp = ld32(a + 12);
    bp = ld32(a + 20);
    if (op & 1) {
        len = lp;
        if (len < 3 || len > sizeof b || !mem_mapped(bp, (ga_t)len)) {
            errno = EINVAL;
            return -1;
        }
        memcpy(b, GPTR(bp), len);
        b[len - 1] = 0;
        if (memcmp(b, "q/", 2)) {
            errno = EINVAL;
            return -1;
        }
        n = (ssize_t)strlen(b + 2);
        if (!n) {
            if ((h ? removexattr(h, q, 0) : fremovexattr(fd, q, 0)) < 0 && errno != ENOATTR) return -1;
            return 0;
        }
        return h ? setxattr(h, q, b + 2, (size_t)n, 0, 0) : fsetxattr(fd, q, b + 2, (size_t)n, 0, 0);
    }
    if (!mem_mapped(lp, 8)) {
        errno = EFAULT;
        return -1;
    }
    len = ld64(lp);
    memcpy(b, "q/", 2);
    n = h ? getxattr(h, q, b + 2, sizeof b - 3, 0, 0) : fgetxattr(fd, q, b + 2, sizeof b - 3, 0, 0);
    if (n < 0) return -1;
    while (n && !b[n + 1]) n--; /* (a NUL at the end) */
    b[n + 2] = 0;
    if ((u64)n + 3 > len || !mem_mapped(bp, ga_of(n) + 3)) {
        errno = ERANGE;
        return -1;
    }
    memcpy(GPTR(bp), b, (size_t)n + 3);
    st64(lp, (u64)n + 3);
    return 0;
}

static int sys_new_in_root(const char *g) {
    static int off = -1, foff = -1;
    if (off < 0) {
        off = getenv("PPCX_NO_SYSNEW") ? 1 : 0;
        foff = getenv("PPCX_NO_FONTSNEW") ? 1 : 0;
    }
    return !off && (!strncmp(g, "/System/", 8) || (!strncmp(g, "/Developer/", 11) && root_dev()) ||
                       (!foff && !strncmp(g, "/Library/Fonts/", 15) && g[15] && !strchr(g + 15, '/')));
}

static const char *sys_path0(const char *g, char *buf, size_t size);

/* unlink and rename take the guest's path as this Mac's (they must not reach the root's own files), except for a
   name that sys_new_in_root puts in the root's copy: there, the copy's file (exist: unlink, a rename's source),
   or for a rename's target that this Mac does not have, the copy's folder - a font an installer wrote under a
   temporary name and renamed went back out to this Mac's /Library/Fonts.
   The same for a folder in /Library/Application Support that only the copy has (CS2's installer left Adobe's there):
   the guest sees it, so making, renaming and deleting in it must work. CS4's Setup could not (17 steps failed), and
   then left Illustrator and Fireworks without their license entry. Also for a new folder or file. */
static const char *nr_path(const char *g, char *buf, size_t size, int exist) {
    struct stat st;
    const char *sl;
    int sys = sys_new_in_root(g);
    if (g_root[0] && !strncmp(g, "/.vol/", 6)) {
        /* The same name by its folder's id, as the File Manager makes folders: in a folder that stands for both
           (sys_path0), a name the root's copy lacks is this Mac's here too. CS2's installer made Adobe's folder in
           the 32-bit root, and the 64-bit subsystem did not find CS2's registration and support files. */
        size_t rl = strlen(g_root);
        char t[PATH_MAX];
        const char *p = sys_path0(g, t, sizeof t);
        if (!strncmp(p, "/.vol/", 6) || (!strncmp(p, g_root, rl) && p[rl] == '/')) return g;
        snprintf(buf, size, "%s", p);
        return buf;
    }
    if (!g_root[0] || g[0] != '/' || (!sys && strncmp(g, "/Library/Application Support/", 29)) || !lstat(g, &st))
        return g;
    snprintf(buf, size, "%s%s", g_root, g);
    if (exist) return lstat(buf, &st) ? g : buf;
    if (!(sl = strrchr(buf, '/')) || sl == buf) return g;
    {
        char par[PATH_MAX];
        snprintf(par, sizeof par, "%.*s", (int)(sl - buf), buf);
        if (!sys && !lstat(par + strlen(g_root), &st)) return g; /* (this Mac has the folder) */
        return !stat(par, &st) && S_ISDIR(st.st_mode) ? buf : g;
    }
}

/* A file of /Library/Application Support that is in both (an earlier Behistun let CS2's installer write in the root's
   copy): reading finds the root's, but unlink and rename took this Mac's, and the root's old one came to light. CS4's
   Setup moved a color profile aside and then could not write the new one ("Command ARKCopyFileCommand failed"). After
   unlink, a rename's source and its target (h: the path that was used), the root's goes too. */
static void drop_shadow(const char *g, const char *h) {
    struct stat st;
    char b[PATH_MAX];
    if (h != g || !g_root[0] || strncmp(g, "/Library/Application Support/", 29)) return;
    snprintf(b, sizeof b, "%s%s", g_root, g);
    if (!lstat(b, &st) && !S_ISDIR(st.st_mode)) unlink(b);
}

/* The PowerPC system's own files come from the root (the Snow Leopard export); everything else is
   this Mac's. A path is taken from the root when it exists there. */
static const char *sys_path0(const char *g, char *buf, size_t size) {
    struct stat st;
    if (!strcmp(g, "/var/db/mds/messages/se_SecurityMessages") ||
        !strcmp(g, "/private/var/db/mds/messages/se_SecurityMessages")) {
        /* securityd's notification segment (10.6): gone from today's macOS, and Security's keychain set-up throws
           without it (Keynote crashed opening a theme). An empty one of our own: no notifications. */
        const char *h = getenv("HOME");
        int fd;
        snprintf(buf, size, "%s/Library/Caches/ppcx", h ? h : "/tmp");
        mkdir(buf, 0755);
        snprintf(buf, size, "%s/Library/Caches/ppcx/se_SecurityMessages", h ? h : "/tmp");
        if (stat(buf, &st) && (fd = open(buf, O_CREAT | O_WRONLY, 0644)) >= 0) {
            char z[64] = {0};
            write(fd, z, sizeof z);
            close(fd);
        }
        return buf;
    }
    if (g_root[0] && !strncmp(g, "/.vol/", 6) && !getenv("PPCX_NO_VOLMERGE")) {
        /* /.vol/<dev>/<dir id>/<name>: a directory of the root that this Mac also has (/Library/Application
           Support: the root's has iWork '09) stands for both. A name the root's copy lacks is this Mac's: Carbon
           (an FSRef made from the parent's id) found no Adobe folder in the root's Application Support, made
           one there - and from then on every Adobe CS2 app, under Rosetta too, saw an empty Adobe folder
           ("missing required system fonts", "user name or serial number missing"). */
        const char *s = strchr(g + 6, '/'), *rest = s ? strchr(s + 1, '/') : 0;
        if (rest && rest[1]) {
            char dir[PATH_MAX], hp[PATH_MAX];
            int fd;
            size_t rl = strlen(g_root);
            snprintf(dir, sizeof dir, "%.*s", (int)(rest - g), g);
            if ((fd = open(dir, O_RDONLY | O_DIRECTORY)) >= 0) {
                int ok = fcntl(fd, F_GETPATH, hp) == 0;
                close(fd);
                if (ok && !strcmp(hp, "/") && root_is_host()) {
                    /* a name in "/" (this Mac's root, below) by the root's id: the guest's path for it, so the
                       root's copy still comes first (FSFindFolder's Fonts folder from the volume's root
                       FSRef was this Mac's /System/Library/Fonts: the guest fontd served no fonts) */
                    char gp[PATH_MAX];
                    snprintf(gp, sizeof gp, "%s", rest);
                    return sys_path(gp, buf, size);
                }
                if (ok && !strncmp(hp, g_root, rl) && hp[rl] == '/') {
                    char gp[PATH_MAX];
                    struct stat st;
                    snprintf(gp, sizeof gp, "%s%s", hp + rl, rest); /* the guest's path for it */
                    snprintf(buf, size, "%s%s", hp, rest);
                    if (lstat(buf, &st) && !stat(hp + rl, &st) && S_ISDIR(st.st_mode) &&
                        !(sys_new_in_root(gp) &&
                            lstat(gp, &st))) { /* not in the root's copy, and this Mac has the folder: its */
                        snprintf(buf, size, "%s", gp);
                        TR(1, "[sys] %s -> %s (this Mac's side of a merged folder)\n", g, buf);
                    }
                    return buf;
                }
            }
        }
    }
    if (g[0] == '/' && (!g[1] || (g[1] == '.' && !g[2])) && root_is_host()) {
        /* "/" itself is this Mac's root (its entries and its IDs: 2, parent 1), not the root's copy: the
           File Manager's FSRef for "/" was the folder /Library/Behistun, which has no Users, and
           DesktopServices found no node for the home folder (every open and save panel crashed) */
        snprintf(buf, size, "/");
        return buf;
    }
    if (g_root[0] &&
        (!strcmp(g, "/Applications") || !strcmp(g, "/Applications/") || !strcmp(g, "/Applications/Utilities")) &&
        root_is_host() && !getenv("PPCX_ROOT_APPS")) {
        /* the Applications folder is this Mac's (the root's copy has only Utilities/Java): an open panel showed
           Utilities alone there (under Rosetta, all the apps). Deeper paths still look in the root first
           (/Applications/Utilities/Java/... is the root's). PPCX_ROOT_APPS=1: the root's. */
        snprintf(buf, size, "%s", g);
        return buf;
    }
    if (ld_sdk(g, buf, size) || sdk105_header(g, buf, size)) return buf;
    if (g_root[0] && g[0] == '/') {
        /* Rosetta's install marks ~2,000 functions of the PowerPC libraries as bridges for its shim
           (twi 31,r0,ID): the copy from before the marks (LIB.prebridge) is Apple's code. (Also for a
           path already inside the root: Behistun's launch script names the guest frameworks that way.) */
        char real[PATH_MAX];
        size_t rl = strlen(g_root);
        if (!strncmp(g, g_root, rl) && g[rl] == '/')
            snprintf(buf, size, "%s", g);
        else
            snprintf(buf, size, "%s%s", g_root, g);
        if (!lstat(buf, &st)) {
            /* (through symbolic links: libgcc_s.1.dylib is libSystem, and must be the same file) */
            if (S_ISLNK(st.st_mode) && realpath(buf, real)) snprintf(buf, size, "%s", real);
            if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
                size_t l = strlen(buf);
                if (l + 11 < size && prebridge_for_caller()) {
                    strcpy(buf + l, ".prebridge");
                    if (!stat(buf, &st)) return buf;
                    buf[l] = 0;
                }
            }
            return buf;
        }
        if (sys_new_in_root(g)) {
            /* A new name in /System: this Mac's system volume is sealed (read-only even for root), so a
               file or folder made there goes into the root's copy of the folder when it has one.
               AppleWorks 6's Installer VISE puts "Equation Editor Fonts" in FindFolder's system Fonts
               folder, /System/Library/Fonts: "Error creating file. 1008:5,-5000 Access denied error",
               then "You do not have enough access privileges", and nothing was installed.
               PPCX_NO_SYSNEW=1: this Mac's path, as before. */
            const char *sl = strrchr(buf, '/');
            if (lstat(g, &st) && sl && sl > buf) {
                char par[PATH_MAX];
                snprintf(par, sizeof par, "%.*s", (int)(sl - buf), buf);
                if (!stat(par, &st) && S_ISDIR(st.st_mode)) {
                    TR(1, "[sys] %s -> %s (new in the root copy)\n", g, buf);
                    return buf;
                }
            }
        }
        /* BridgeSupport descriptions the root lacks are not taken from this Mac: today's are another format, and
           RubyCocoa stopped at this Mac's /System/Library/BridgeSupport/libSystem.bridgesupport ("expected attribute
           `type' for element `struct'"; tests/ppc/rbq). Missing, the bridges go on without them.
           PPCX_HOST_BRIDGESUPPORT=1: this Mac's, as before. */
        if (strstr(g, "/BridgeSupport/") && !strncmp(g, "/System/", 8) && !getenv("PPCX_HOST_BRIDGESUPPORT")) {
            TR(1, "[sys] %s -> %s (BridgeSupport: the root's only)\n", g, buf);
            return buf;
        }
    }
    snprintf(buf, size, "%s", g);
    return buf;
}

/* A File Manager short name: a long name cut to 31 characters with "#" and the file ID in hex, from an FSSpec
   ("MBS REALbasic Cocoa#F6499.dylib"). HFS+ found such a name by its ID; here it is the file of that ID on
   the parent's volume, when it is in that same folder and its name begins the same way (Mactracker's
   REALbasic plugins: none loaded, and it quit at launch). A '?' stands for any characters (below).
   PPCX_NO_MANGLED=1 disables. */
static const char *mangled(const char *h, char *buf, size_t size) {
    const char *sl = strrchr(h, '/'), *hash, *p;
    char par[PATH_MAX], pp[PATH_MAX], fp[PATH_MAX], vp[64];
    unsigned long id = 0;
    int n = 0, fd;
    struct stat ps, st;
    if (!sl || !(hash = strrchr(sl, '#')) || hash - sl - 1 < 1 || strlen(sl + 1) > 31 || getenv("PPCX_NO_MANGLED"))
        return 0;
    for (p = hash + 1; *p && *p != '.'; p++, n++) {
        if (!isxdigit((unsigned char)*p) || n >= 8) return 0;
        id = id * 16 + (unsigned long)(isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10));
    }
    if (!n || !lstat(h, &st)) return 0;
    snprintf(par, sizeof par, "%.*s", (int)(sl - h), h);
    if (!par[0]) strcpy(par, "/");
    if (stat(par, &ps)) {
        TR(2, "[sys] short name %s: folder %s: %s\n", h, par, strerror(errno));
        return 0;
    }
    snprintf(vp, sizeof vp, "/.vol/%d/%lu", (int)ps.st_dev, id);
    if ((fd = open(vp, O_RDONLY | O_NONBLOCK)) < 0) {
        TR(1, "[sys] short name %s: no file %s (%s)\n", h, vp, strerror(errno));
        return 0;
    }
    n = fcntl(fd, F_GETPATH, fp);
    close(fd);
    if (n) return 0;
    /* The folder: by its path, or - where it cannot be opened - by the file's parent ID. macOS keeps processes out
       of $TMPDIR/TemporaryItems ("Operation not permitted"), where the File Manager's safe save puts the new file
       under a long name: TextWrangler's Save failed with fnfErr (-43) (ioErr before) on a Mac without Full Disk
       Access for the app. */
    if ((fd = open(par, O_RDONLY | O_NONBLOCK)) >= 0) {
        n = fcntl(fd, F_GETPATH, pp);
        close(fd);
    } else {
        struct attrlist al;

        struct {
            u_int32_t len;
            u_int64_t parent;
        } __attribute__((packed)) ab;

        const char *s2 = strrchr(fp, '/');
        memset(&al, 0, sizeof al);
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_PARENTID;
        if (!s2 || getattrlist(vp, &al, &ab, sizeof ab, 0) || ab.parent != (u_int64_t)ps.st_ino) {
            TR(1, "[sys] short name %s: folder %s not open (%s), and not the file's parent\n", h, par, strerror(errno));
            return 0;
        }
        snprintf(pp, sizeof pp, "%.*s", (int)(s2 - fp), fp);
        n = 0;
    }
    {
        const char *fs = strrchr(fp, '/');
        size_t pre = (size_t)(hash - sl - 1);
        /* a character the short name could not hold in MacRoman is a '?' there (华文黑体.ttf -> "???#4D254.ttf",
           Photoshop CS2's font list: "a program error" at launch): the name is compared up to the first '?', and
           then the extension must be the same */
        const char *q = memchr(sl + 1, '?', pre);
        if (q) {
            const char *e1 = strrchr(hash, '.'), *e2 = fs ? strrchr(fs + 1, '.') : 0;
            pre = (size_t)(q - sl - 1);
            if (!e1 != !e2 || (e1 && strcasecmp(e1, e2))) return 0;
        }
        if (n || !fs || (size_t)(fs - fp) != strlen(pp) || strncmp(fp, pp, strlen(pp)) ||
            strncmp(fs + 1, sl + 1, pre)) {
            TR(1, "[sys] short name %s: file %s is not in %s\n", h, fp, pp);
            return 0;
        }
    }
    snprintf(buf, size, "%s", fp);
    TR(1, "[sys] short name %s -> %s\n", h, buf);
    return buf;
}

/* /tmp, /var and /etc: this Mac's are links on the sealed system volume, whose file IDs are not the Data
   volume's - and every file here has the Data volume's device. The File Manager took /tmp's own ID for a
   file of the Data volume (/.vol/<data>/<id>: a terminfo file of Homebrew's) and the open panels' Go to
   Folder of /tmp/... went nowhere. They are their /private folders here. PPCX_NO_PRIVLINKS: as is. */
static const char *priv_path(const char *g, char *t, size_t n) {
    static const char *const ln[] = {"/tmp", "/var", "/etc"};
    int k;
    if (!root_is_host() || getenv("PPCX_NO_PRIVLINKS")) return g;
    /* (the links themselves only: below them the kernel resolves to the Data volume's own objects, and
       rewriting every /var/... path made Mactracker's launch hang about one time in two) */
    for (k = 0; k < 3; k++) {
        size_t l = strlen(ln[k]);
        if (!strncmp(g, ln[k], l) && (!g[l] || (g[l] == '/' && !g[l + 1]))) {
            snprintf(t, n, "/private%s", ln[k]);
            return t;
        }
    }
    return g;
}

/* Address Book: 10.6's AddressBook.framework keeps its database in ~/Library/Application Support/AddressBook and
   its settings in ~/Library/Preferences/com.apple.AddressBook.plist. Both are today's Contacts data, which macOS
   keeps from other processes ("Operation not permitted"): [ABAddressBook sharedAddressBook] was nil ("Can't
   ABACQUIRE_FILE_LOCK"), and even a person made in memory had no vCard. Contacts' store is also a newer Core Data
   model than 10.6's, which must not be opened (let alone migrated) by it. PowerPC apps get an address book of
   their own instead: those paths are ~/Library/Application Support/Behistun/AddressBook here (the settings file
   inside it, with the temporary siblings CFPreferences writes and renames). tests/ppc/abq.
   PPCX_NO_ABREDIRECT=1: the real paths, as before. */
/* The same for Calendar Store: 10.6's CalendarStore (and iCal-era apps through it) opened and wrote
   ~/Library/Calendars ("Calendar Cache", made with two default calendars where there was none: calq on GG),
   the folder today's Calendar keeps (or kept, before a migration) the user's data in, and SyncServices' data.
   PowerPC apps get their own: Behistun/Calendars, Behistun/SyncServices. PPCX_NO_ABREDIRECT=1 turns all of
   these off. */
/* Sealed root volume (/): macOS 10.15+ mounts / read-only (EROFS), whereas Mac OS X 10.4-10.6 allowed
   apps and installers to write top-level files there (e.g. Vue 5 Esprit's installer writes
   /.uninstallinfos.log and calls fprintf(NULL, ...) on EROFS). Redirect top-level /<name> writes that
   hit EROFS (and subsequent lookups/unlinks of those redirected files) into ~/Library/Application
   Support/Behistun/root/<name>. PPCX_NO_ROOTREDIRECT=1 disables. */
static const char *ro_root_dir(char *d, size_t n) {
    const char *h = getenv("HOME");
    if (!h || !*h || h[0] != '/' || getenv("PPCX_NO_ROOTREDIRECT")) return 0;
    snprintf(d, n, "%s/Library/Application Support/Behistun/root", h);
    return d;
}

static int vol_resolve(const char *hp, char *rp, size_t n);

static void mkdir_p(const char *path) {
    char b[PATH_MAX], *q;
    snprintf(b, sizeof b, "%s", path);
    for (q = b + 1; *q; q++)
        if (*q == '/') {
            *q = 0;
            mkdir(b, 0755);
            *q = '/';
        }
    mkdir(b, 0755);
}

static int lib_overlay_path(const char *hp, char *t, size_t n) {
    char d[PATH_MAX], rp[PATH_MAX];
    const char *p = hp;
    if (!hp || !ro_root_dir(d, sizeof d)) return 0;
    if (!strncmp(hp, "/.vol/", 6) && vol_resolve(hp, rp, sizeof rp)) p = rp;
    if (!strncmp(p, "/System/Volumes/Data/", 21)) p += 20;
    if (strncmp(p, "/Library/Application Support/", 29) && strncmp(p, "/Library/Preferences/", 21)) return 0;
    snprintf(t, n, "%s%s", d, p);
    return 1;
}

static const char *ro_root_lookup(const char *g, char *t, size_t n) {
    char d[PATH_MAX];
    struct stat st;
    if (!g || g[0] != '/' || !g[1]) return g;
    if (!strchr(g + 1, '/')) {
        if (!ro_root_dir(d, sizeof d)) return g;
        snprintf(t, n, "%s/%s", d, g + 1);
        if (lstat(t, &st) == 0 && lstat(g, &st) != 0) return t;
        return g;
    }
    if (lib_overlay_path(g, t, n) && lstat(t, &st) == 0 && lstat(g, &st) != 0) return t;
    return g;
}

/* The Address Book, calendars and Sync Services files of the PowerPC programs are Behistun's own: such a path
   becomes that in its folder, any other stays. */
static const char *ab_path(const char *g, char *t, size_t n) {
    static int on = -1;
    static char home[PATH_MAX];
    static size_t hl;

    static const struct {
        const char *from, *to;
        int file;
    } map[] = {{"/Library/Application Support/AddressBook", "AddressBook", 0},
        {"/Library/Preferences/com.apple.AddressBook.plist", "AddressBook/com.apple.AddressBook.plist", 1},
        {"/Library/Calendars", "Calendars", 0}, {"/Library/Application Support/SyncServices", "SyncServices", 0},
        {0, 0, 0}};

    const char *rest;
    int k;
    /* The system's list of CSSM's modules, which 10.5's and 10.6's securityd made (install.sh: mds_list), is the
       subsystem's own. Always: this Mac can have a folder of that name too, and root must not change that one. */
    if (g_root[0]) {
        const char *q = !strncmp(g, "/private/", 9) ? g + 8 : g;
        int l = !strncmp(q, "/var/db/mds", 11) ? 11 : !strncmp(q, "/var/tmp/mds", 12) ? 12 : 0;
        if (l && (!q[l] || (!strncmp(q + l, "/system", 7) && (!q[l + 7] || q[l + 7] == '/')))) {
            snprintf(t, n, "%s/private%s", g_root, q);
            return t;
        }
    }
    /* CSSM's list of modules for this user, in the cache folder: not the file that this Mac's own Security uses */
    if (!strncmp(g, "/var/folders/", 13) && (rest = strstr(g, "/mds")) && (!rest[4] || rest[4] == '/')) {
        const char *q = rest;
        while (q > g && q[-1] == '/') q--;
        if (q - g > 15 && !strncmp(q - 2, "/C/", 3)) {
            snprintf(t, n, "%.*s/mds.behistun%s", (int)(q - g), g, rest + 4);
            return t;
        }
    }
    /* (com.apple.iApps.plist: media.c) */
    {
        const char *m = media_path(g, t, n);
        if (m != g) return m;
    }
    {
        const char *m = ro_root_lookup(g, t, n);
        if (m != g) return m;
    }
    if (on < 0) {
        const char *h = getenv("HOME");
        on = h && *h && h[0] == '/' && !getenv("PPCX_NO_ABREDIRECT");
        if (on) {
            snprintf(home, sizeof home, "%s", h);
            hl = strlen(home);
        }
    }
    if (!on || strncmp(g, home, hl) || g[hl] != '/') return g;
    rest = g + hl;
    for (k = 0; map[k].from; k++) {
        size_t fl = strlen(map[k].from);
        char e;
        if (strncmp(rest, map[k].from, fl)) continue;
        e = rest[fl];
        /* (a settings file: also its temporary siblings) */
        if (e && e != '/' && !(map[k].file && e == '.')) continue;
        snprintf(t, n, "%s/Library/Application Support/Behistun/%s%s", home, map[k].to, rest + fl);
        {
            char d[PATH_MAX];
            snprintf(d, sizeof d, "%s/Library/Application Support/Behistun", home);
            mkdir(d, 0755);
            if (map[k].file) {
                strlcat(d, "/", sizeof d);
                strlcat(d, map[k].to, sizeof d);
                *strrchr(d, '/') = 0;
                mkdir(d, 0755);
            }
        }
        TR(2, "[sys] %s -> %s (PowerPC apps' own copy)\n", g, t);
        return t;
    }
    return g;
}

/* A /.vol/<dev>/<folder id>/name path whose folder is the root's copy of a system folder and whose name is not in
   that copy: the guest sees /System/Library/CoreServices as the root's folder merged with this Mac's, and the File
   Manager names a child by the folder's ID - Finder.app or System Events.app (only on this Mac) were not found
   there (FSPathMakeRef ok, then getattrlist ENOENT). AppleScript read no terminology for "tell application
   "Finder"" (OSACopyScriptingDefinition -192) and failed with -1753. Such a name is looked for in this Mac's folder
   of the same path, or on the sealed system volume (below). PPCX_NO_VOLMERGE=1: as before. */

/* (the ID on the sealed system volume, then the rest of the path there) */
static const char *vol_sys(
    const char *g, unsigned long long ino, int k, struct statfs *mt, int cnt, char *out, size_t n) {
    fsid_t sfs;
    int i, sf = 0;
    char dp[PATH_MAX];
    struct stat st;
    for (i = 0; i < cnt; i++)
        if (!strcmp(mt[i].f_mntonname, "/")) {
            sfs = mt[i].f_fsid;
            sf = 1;
            break;
        }
    if (!sf || ino > 0xffffffffull || fsgetpath(dp, sizeof dp, &sfs, ino | 0x0FFFFFFF00000000ull) < 0) return 0;
    snprintf(out, n, "%s%s", dp, g + 6 + k);
    if (lstat(out, &st)) return 0;
    TR(1, "[sys] %s: a system volume folder, %s\n", g, out);
    return out;
}

/* IDs the guest was given for folders and files of the sealed system volume (by getattrlist: attr.c), as 32
   bits. The same small number can name something else on the Data volume, which the plain /.vol path finds
   first: on the macOS 27.2 VM, /System/Library/CoreServices's 201244 was a man page there, and FSRefMakePath
   for Finder.app walked up to /Library/Developer/.../Labeled_AttributeMetaclass5.34.3pm/Finder.app - "tell
   application "Finder"" found no dictionary and "startup disk" did not compile (-1753). Such IDs go to the
   system volume first. */
static u32 g_sysids[4096];
static pthread_mutex_t g_sysid_mx = PTHREAD_MUTEX_INITIALIZER;

static int sysid_has(u32 id) {
    u32 h = (id * 2654435761u) >> 20, i;
    for (i = 0; i < 4096; i++) {
        u32 v = __atomic_load_n(&g_sysids[(h + i) & 4095], __ATOMIC_RELAXED);
        if (!v) return 0;
        if (v == id) return 1;
    }
    return 0;
}

static void sysid_add(u32 id) {
    u32 h = (id * 2654435761u) >> 20, i;
    if (id <= 2 || sysid_has(id)) return;
    pthread_mutex_lock(&g_sysid_mx);
    for (i = 0; i < 4096; i++) {
        u32 *v = &g_sysids[(h + i) & 4095];
        if (*v == id) break;
        if (!*v) {
            __atomic_store_n(v, id, __ATOMIC_RELAXED);
            break;
        }
    }
    pthread_mutex_unlock(&g_sysid_mx);
}

void sys_note_sysids(const char *hpath, unsigned opts) {
    /* (their 64-bit IDs say so: 0x0FFFFFFF00000000 plus the number; the fsid is the Data volume's) */
    static int off = -1;
    struct attrlist q;

    struct {
        u32 len;
        u64 fid, pid;
    } __attribute__((packed)) ids;

    if (off < 0) off = getenv("PPCX_NO_VOLMERGE") != NULL;
    if (off || !hpath ||
        (strncmp(hpath, "/System/", 8) && strncmp(hpath, "/usr/", 5) && strncmp(hpath, "/bin/", 5) &&
            strncmp(hpath, "/sbin/", 6)))
        return;
    if (!strncmp(hpath, "/System/Volumes/", 16)) return;
    memset(&q, 0, sizeof q);
    q.bitmapcount = ATTR_BIT_MAP_COUNT;
    q.commonattr = ATTR_CMN_FILEID | ATTR_CMN_PARENTID;
    if (getattrlist(hpath, &q, &ids, sizeof ids, opts & FSOPT_NOFOLLOW)) return;
    if ((ids.fid >> 32) == 0x0FFFFFFFu) sysid_add((u32)ids.fid);
    if ((ids.pid >> 32) == 0x0FFFFFFFu) sysid_add((u32)ids.pid);
}

/* fsgetpath(2) given such an ID with the Data volume's fsid (CarbonCore's FSRefMakePath, from an FSRef the guest
   got for /System/Library/CoreServices/Finder.app): the same number on the Data volume is some other file - on
   the macOS 27.2 VM Finder.app's 212346 was a /private/var/db/uuidtext file, so "tell application "Finder""
   read no dictionary ("class of startup disk" gave "constant", "folder ... of startup disk" -1753), and
   whether it failed depended on what the Data volume held under that number (tests/ppc/aeq passed, then not).
   An ID the guest was given for the system volume goes there first. PPCX_NO_VOLMERGE=1: as before. */
static u32 data_vol_dev(void) {
    static u32 d;
    static int init;
    if (!init) {
        struct stat st;
        if (!stat("/System/Volumes/Data", &st) || !stat("/Library", &st)) d = (u32)st.st_dev;
        init = 1;
    }
    return d;
}

static int sysid_prefill(void);

static ssize_t fsgetpath_sysid(char *b, size_t n, fsid_t *fs, u64 id) {
    struct statfs *mt;
    int cnt, i;
    ssize_t r;
    if ((u32)fs->val[0] == data_vol_dev() && id > 2 && id <= 0xffffffffull && !sysid_has((u32)id)) sysid_prefill();
    if ((u32)fs->val[0] == data_vol_dev() && id > 2 && id <= 0xffffffffull && sysid_has((u32)id) &&
        !getenv("PPCX_NO_VOLMERGE")) {
        cnt = getmntinfo(&mt, MNT_NOWAIT);
        for (i = 0; i < cnt; i++)
            if (!strcmp(mt[i].f_mntonname, "/")) {
                if (mt[i].f_fsid.val[0] == fs->val[0]) break;
                if ((r = fsgetpath(b, n, &mt[i].f_fsid, id | 0x0FFFFFFF00000000ull)) >= 0) {
                    TR(1, "[sys] fsgetpath: %llu is a system volume ID, %s\n", (unsigned long long)id, b);
                    return r;
                }
                break;
            }
    }
    return fsgetpath(b, n, fs, id);
}

/* IDs of the system volume's apps and folders a program may name by ID without having looked them up itself (an
   FSRef or alias kept by another process - OSA's terminology of "Finder" - or Launch Services): the folders below
   are listed once, on the first ID that is not known, and their entries noted. PPCX_NO_SYSIDFILL=1: not. */

static int sysid_prefill(void) {
    static int done;
    static const char *dirs[] = {"/System/Library/CoreServices", "/System/Applications",
        "/System/Applications/Utilities", "/System/Library/CoreServices/Applications", "/System/Library", 0};
    int i;
    char p[PATH_MAX];
    if (done || getenv("PPCX_NO_SYSIDFILL")) return 0;
    done = 1;
    for (i = 0; dirs[i]; i++) {
        DIR *d = opendir(dirs[i]);
        struct dirent *e;
        if (!d) continue;
        sys_note_sysids(dirs[i], 0);
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            snprintf(p, sizeof p, "%s/%s", dirs[i], e->d_name);
            sys_note_sysids(p, 0);
        }
        closedir(d);
    }
    TR(1, "[sys] system volume IDs of %s and the other app folders noted\n", dirs[0]);
    return 1;
}

/* A path /.vol/DEVICE/ID/... whose folder is in the root while the file is only in this Mac's folder of that name:
   the latter's path in out. 0: nothing to change. */
static const char *vol_merge(const char *g, char *out, size_t n) {
    unsigned long long dev, ino;
    int k = 0, cnt, i, found = 0, en;
    struct statfs *mt;
    fsid_t fs;
    char dp[PATH_MAX];
    struct stat st;
    const char *root = g_root, *r;
    size_t rl = strlen(root);
    if (!rl || strncmp(g, "/.vol/", 6) || getenv("PPCX_NO_VOLMERGE")) return 0;
    if (sscanf(g + 6, "%llu/%llu%n", &dev, &ino, &k) != 2 || (g[6 + k] && g[6 + k] != '/')) return 0;
    if ((u32)dev == data_vol_dev() && ino <= 0xffffffffull && ino > 2 && !sysid_has((u32)ino)) sysid_prefill();
    if ((u32)dev == data_vol_dev() && ino <= 0xffffffffull && sysid_has((u32)ino)) {
        cnt = getmntinfo(&mt, MNT_NOWAIT);
        if ((r = vol_sys(g, ino, k, mt, cnt, out, n))) return r;
    }
    if (!lstat(g, &st)) return 0;
    en = errno;
    if (en != ENOENT && en != ENOTDIR) return 0;
    cnt = getmntinfo(&mt, MNT_NOWAIT);
    for (i = 0; i < cnt; i++)
        if ((unsigned long long)(unsigned)mt[i].f_fsid.val[0] == dev) {
            fs = mt[i].f_fsid;
            found = 1;
            break;
        }
    if (!found) return 0;
    /* Not an ID of the Data volume: a folder of the sealed system volume (/System/Library/CoreServices),
       whose IDs are 0x0FFFFFFF00000000 plus a small number - the guest's 32-bit folder ID kept only the small
       number, and the File Manager put it on the startup (Data) volume's /.vol path. Finder.app and System
       Events.app were not found by "tell application". The same small number can also be a Data volume file
       (ENOTDIR: so on the 27.2 VM, Finder's terminology was not found and "startup disk" did not compile) or
       an unrelated Data folder without that name: the system volume is tried then too. */
    if (fsgetpath(dp, sizeof dp, &fs, ino) < 0 || en == ENOTDIR) return vol_sys(g, ino, k, mt, cnt, out, n);
    if (!g[6 + k] || !g[7 + k]) return 0; /* (the root's folder itself: as it is) */
    if (!strncmp(dp, "/System/Volumes/Data/", 21)) memmove(dp, dp + 20, strlen(dp + 20) + 1);
    if (strncmp(dp, root, rl) || dp[rl] != '/') return vol_sys(g, ino, k, mt, cnt, out, n);
    snprintf(out, n, "%s%s", dp + rl, g + 6 + k);
    if (lstat(out, &st)) return (r = vol_sys(g, ino, k, mt, cnt, out, n)) ? r : 0;
    TR(1, "[sys] %s: not in the root's %s, this Mac's %s\n", g, dp, out);
    return out;
}

/* The host path for guest path g: a file of the PowerPC system from the root, one that belongs to this Mac or the
   user as it is, and the special cases (media libraries, preferences, /.vol, resource forks). buf: room for it; the
   result may also be g. */
const char *sys_path(const char *g, char *buf, size_t size) {
    char pv[PATH_MAX], av[PATH_MAX], vm[PATH_MAX];
    const char *r, *m;
    char t[PATH_MAX];
    /* A fork goes with its file: the root's file without a resource fork is not this Mac's of that name (Leopard's
       Ping.aiff: QuickTime read this Mac's fork, "The resource map is incorrect", no sound). The fork of a file macOS
       keeps compressed is its packed data: none. */
    if ((m = strstr(g, "/..namedfork/")) && m != g && (size_t)(m - g) < sizeof pv) {
        struct stat st;
        size_t l;
        snprintf(pv, sizeof pv, "%.*s", (int)(m - g), g);
        r = sys_path(pv, t, sizeof t);
        l = strlen(r);
        if (l + strlen(m) + 5 < size) {
            memmove(buf, r, l + 1);
            snprintf(buf + l, size - l, "%s",
                !stat(buf, &st) && (st.st_flags & UF_COMPRESSED) && !strcmp(m, "/..namedfork/rsrc") ? ".no-fork" : m);
            return buf;
        }
    }
    if ((m = vol_merge(g, vm, sizeof vm))) g = m;
    g = ab_path(g, av, sizeof av);
    g = priv_path(g, pv, sizeof pv);
    r = sys_path0(g, buf, size);
    if (strchr(r, '#')) {
        snprintf(t, sizeof t, "%s", r);
        if ((m = mangled(t, buf, size))) return m;
        /* (a /.vol/<dev>/<dir id>/name path came back under the root, where its folder is not: as given too) */
        if (!strncmp(g, "/.vol/", 6) && strcmp(g, t)) {
            char t2[PATH_MAX];
            snprintf(t2, sizeof t2, "%s", g);
            if ((m = mangled(t2, buf, size))) return m;
            snprintf(buf, size, "%s", t);
            return buf;
        }
    }
    return r;
}

/* sys_path for calls that do not follow a final symbolic link (lstat, readlink, getattrlist with
   FSOPT_NOFOLLOW): a link stays a link (realpath walks with them: CFM's XLib containers got EINVAL) */
static const char *sys_lpath(const char *g, char *buf, size_t size) {
    size_t rl = strlen(g_root);
    struct stat st;
    char pv[PATH_MAX];
    g = priv_path(g, pv, sizeof pv);
    if (g_root[0] && g[0] == '/') {
        if (!strncmp(g, g_root, rl) && g[rl] == '/')
            snprintf(buf, size, "%s", g);
        else
            snprintf(buf, size, "%s%s", g_root, g);
        if (!lstat(buf, &st) && S_ISLNK(st.st_mode)) return buf;
    }
    return sys_path(g, buf, size);
}

#define A(n) (c->gpr[3 + (n)])
#define GSTR(n) ((const char *)GPTR(A(n)))

/* 64-bit arguments (offsets): a register pair in 32-bit programs, one register in 64-bit ones, whose later arguments
   then come one register earlier (AS(n): argument n, counted as in the 32-bit call, after one such) */
#define A64(n) (WSZ == 8 ? (u64)A(n) : (u64)A(n) << 32 | (u32)A((n) + 1))
#define AS(n) A((n) - (WSZ == 8))

static void sys_return(cpu_t *c, s64 v) { /* host-style result: -1 with errno, or a value */
    if (v < 0) {
        c->gpr[3] = (u32)errno;
        c->pc += 4;
        TR(1, "[sys]   -> errno %d\n", errno);
    } else {
        c->gpr[3] = (reg_t)v;
        c->pc += 8;
    }
}

static void ret_err(cpu_t *c, int e) {
    c->gpr[3] = (u32)e;
    c->pc += 4;
}

static void ret_ok(cpu_t *c, ga_t v) {
    c->gpr[3] = v;
    c->pc += 8;
}

static void ret64(cpu_t *c, s64 v) {
    if (v < 0) {
        c->gpr[3] = (u32)errno;
        c->pc += 4;
    } else {
        if (WSZ == 8)
            c->gpr[3] = (reg_t)v;
        else {
            c->gpr[3] = ga_of(((u64)v >> 32));
            c->gpr[4] = ga_of(v);
        }
        c->pc += 8;
    }
}

/* struct timeval and timespec: 8 bytes, or 16 in 64-bit programs (tv_usec stays 32 bits wide there) */
#define TVSZ (2 * WSZ)

static void put_tv(ga_t a, s64 sec, s32 usec) {
    stl(a, (reg_t)sec);
    st32(a + WSZ, (u32)usec);
    if (WSZ == 8) st32(a + 12, 0);
}

static void get_tv(ga_t a, struct timeval *t) {
    t->tv_sec = (sreg_t)ldl(a);
    t->tv_usec = (s32)ld32(a + WSZ);
}

/* A file's dates in whole seconds, as Mac OS Extended keeps them (attr.c too): this Mac's APFS has nanoseconds, which
   stat gave as they are and the File Manager rounded, so Xcode 3 took its own saved file for one that another program
   had changed. */
static void put_ts(ga_t a, const struct timespec *t) {
    stl(a, (reg_t)t->tv_sec);
    stl(a + WSZ, 0);
}

/* struct rusage: two timevals and 14 longs */
void put_rusage(ga_t a, const struct rusage *ru) {
    u32 k;
    const long *l = &ru->ru_maxrss;
    put_tv(a, ru->ru_utime.tv_sec, ru->ru_utime.tv_usec);
    put_tv(a + TVSZ, ru->ru_stime.tv_sec, ru->ru_stime.tv_usec);
    for (k = 0; k < 14; k++) stl(a + 2 * TVSZ + WSZ * k, (reg_t)(WSZ == 4 && l[k] > 0x7fffffffL ? 0x7fffffffL : l[k]));
}

/* ---- struct stat (old, 96 bytes) and stat64 (108 bytes), big-endian, power alignment ---- */
static void put_stat(ga_t a, const struct stat *s) {
    memset(GPTR(a), 0, WSZ == 8 ? 120 : 96);
    st32(a + 0, (u32)s->st_dev);
    st32(a + 4, (u32)s->st_ino);
    st16(a + 8, s->st_mode);
    st16(a + 10, s->st_nlink);
    st32(a + 12, s->st_uid);
    st32(a + 16, s->st_gid);
    st32(a + 20, (u32)s->st_rdev);
    put_ts(a + 24, &s->st_atimespec);
    put_ts(a + 24 + TVSZ, &s->st_mtimespec);
    put_ts(a + 24 + 2 * TVSZ, &s->st_ctimespec);
    a += 3 * (TVSZ - 8);
    st64(a + 48, (u64)s->st_size);
    st64(a + 56, (u64)s->st_blocks);
    st32(a + 64, (u32)s->st_blksize);
    st32(a + 68, s->st_flags);
    st32(a + 72, s->st_gen);
}

static void put_stat64(ga_t a, const struct stat *s) {
    memset(GPTR(a), 0, WSZ == 8 ? 144 : 108);
    st32(a + 0, (u32)s->st_dev);
    st16(a + 4, s->st_mode);
    st16(a + 6, s->st_nlink);
    st64(a + 8, s->st_ino);
    st32(a + 16, s->st_uid);
    st32(a + 20, s->st_gid);
    st32(a + 24, (u32)s->st_rdev);
    if (WSZ == 8) a += 4; /* (the times on 8 bytes) */
    put_ts(a + 28, &s->st_atimespec);
    put_ts(a + 28 + TVSZ, &s->st_mtimespec);
    put_ts(a + 28 + 2 * TVSZ, &s->st_ctimespec);
    put_ts(a + 28 + 3 * TVSZ, &s->st_birthtimespec);
    a += 4 * (TVSZ - 8);
    st64(a + 60, (u64)s->st_size);
    st64(a + 68, (u64)s->st_blocks);
    st32(a + 76, (u32)s->st_blksize);
    st32(a + 80, s->st_flags);
    st32(a + 84, s->st_gen);
}

/* ---- sysctl ---- */
static int sysctl_str(cpu_t *c, ga_t oldp, ga_t oldlenp, const char *s) {
    u32 n = (u32)strlen(s) + 1;
    if (oldp) {
        u32 cap = (u32)ldl(oldlenp);
        if (cap < n) {
            errno = ENOMEM;
            return -1;
        }
        mem_copyout(oldp, s, n);
    }
    if (oldlenp) stl(oldlenp, n);
    (void)c;
    return 0;
}

/* processors the guest is told of (hw.ncpu, hw.activecpu, the commpage, host_info): this Mac's, as Rosetta did
   (MP-aware codecs and filters size their pools by it); PPCX_NCPU=n that many (PPCX_NCPU=1: one, the default
   before). (Photoshop CS2's empty copy with several was its New dialog sizing from the clipboard; Internet
   Explorer's hang was font auto-activation waiting on a Spotlight query - guest.c md_fix_execute.) */
int guest_ncpu(void) {
    static int n;
    if (!n) {
        const char *e = getenv("PPCX_NCPU");
        long h = sysconf(_SC_NPROCESSORS_ONLN);
        n = h > 0 ? (int)h : 1;
        if (e && !strcmp(e, "host"))
            n = h > 0 ? (int)h : 1;
        else if (e && atoi(e) > 0)
            n = atoi(e);
        if (n > 32) n = 32;
    }
    return n;
}

static int sysctl_int(ga_t oldp, ga_t oldlenp, u32 v) {
    if (oldp) {
        if ((u32)ldl(oldlenp) < 4) {
            errno = ENOMEM;
            return -1;
        }
        st32(oldp, v);
    }
    if (oldlenp) stl(oldlenp, 4);
    return 0;
}

/* the memory a program is told of (hw.memsize, host_info's max_mem): 2 GB for a 32-bit program, as ever; for a 64-bit
   one this Mac's, up to the 32 GB that the largest Mac of Leopard's time took */
u64 guest_memsize(void) {
    static u64 m;
    size_t l = sizeof m;
    if (WSZ == 4) return 2ull << 30;
    if (!m && (sysctlbyname("hw.memsize", &m, &l, 0, 0) || !m)) m = 2ull << 30;
    return m > 32ull << 30 ? 32ull << 30 : m;
}

static int sysctl_quad(ga_t oldp, ga_t oldlenp, u64 v) {
    if (oldp) {
        if ((u32)ldl(oldlenp) < 8) {
            errno = ENOMEM;
            return -1;
        }
        st64(oldp, v);
    }
    if (oldlenp) stl(oldlenp, 8);
    return 0;
}

/* a value 10.6 gives by name as a 64-bit quad (hw.cachelinesize, hw.l1dcachesize, hw.pagesize...): 8 bytes when the
   caller's buffer holds them (a 64-bit read of the 32-bit answer got it in the high word), else 4 */
static int sysctl_qint(ga_t oldp, ga_t oldlenp, u32 v) {
    return oldp && oldlenp && (u32)ldl(oldlenp) >= 8 ? sysctl_quad(oldp, oldlenp, v) : sysctl_int(oldp, oldlenp, v);
}

/* names the guest asks for by string (sysctlbyname: {0, 3} name2oid) get private numbers */
static const struct {
    const char *name;
    int mib[3];
    int n;
} g_named[] = {
    {"kern.osversion", {1, 65}, 2},
    {"kern.osrelease", {1, 2}, 2},
    {"kern.ostype", {1, 1}, 2},
    {"hw.optional.altivec", {6, 1000}, 2},
    {"hw.optional.64bitops", {6, 1001}, 2},
    {"hw.cpu64bit_capable", {6, 1017}, 2},
    {"hw.cpufrequency", {6, 1015}, 2},
    {"hw.cpufrequency_max", {6, 1015}, 2},
    {"hw.cpufrequency_min", {6, 1015}, 2},
    {"hw.busfrequency_max", {6, 1016}, 2},
    {"hw.ncpu", {6, 3}, 2},
    {"hw.memsize", {6, 24}, 2},
    {"hw.cputype", {6, 1002}, 2},
    {"hw.cpusubtype", {6, 1003}, 2},
    {"hw.pagesize", {6, 1012}, 2},
    {"hw.activecpu", {6, 25}, 2},
    {"hw.physicalcpu", {6, 1004}, 2},
    {"hw.logicalcpu", {6, 1005}, 2},
    {"hw.physicalcpu_max", {6, 1010}, 2},
    {"hw.logicalcpu_max", {6, 1011}, 2},
    {"kern.hostname", {1, 10}, 2},
    {"sysctl.proc_native", {0, 1006}, 2},
    {"sysctl.proc_translated", {0, 1007}, 2},
    {"hw.cachelinesize", {6, 1008}, 2},
    {"hw.l1dcachesize", {6, 1009}, 2},
    {"hw.l1icachesize", {6, 1013}, 2},
    {"hw.l2cachesize", {6, 1014}, 2},
    {"hw.vectorunit", {6, 13}, 2},
    {"hw.machine", {6, 1}, 2},
    {"hw.model", {6, 2}, 2},
    {"hw.byteorder", {6, 4}, 2},
    {"hw.physmem", {6, 5}, 2},
    {"hw.busfrequency", {6, 1016}, 2},
    {"hw.l2settings", {6, 19}, 2},
    {"hw.epoch", {6, 10}, 2},
    {"hw.tbfrequency", {6, 23}, 2},
    {"kern.version", {1, 4}, 2},
    {"kern.argmax", {1, 8}, 2},
};

/* net.route (CTL_NET, PF_ROUTE, 0, af, NET_RT_DUMP / FLAGS / IFLIST, arg): the routing table and the interface
   list as routing-socket messages. Open Transport lists the interfaces this way and gave up without them
   (Internet Explorer: every URL failed). The host's messages have the PowerPC layout already (32-bit fields,
   if_data's timeval32, sockaddrs on 4-byte boundaries): only the byte order changes, field by field per
   message type, and in the sockaddrs the host-order fields (sockaddr_dl's index, sin6_scope_id). */

static void sw16(u8 *p) {
    u8 t = p[0];
    p[0] = p[1];
    p[1] = t;
}

static void sw32(u8 *p) {
    u8 t = p[0];
    p[0] = p[3];
    p[3] = t;
    t = p[1];
    p[1] = p[2];
    p[2] = t;
}

/* Swaps the routing messages in b (from sysctl or a routing socket) for the guest. */
static void route_swap(u8 *b, size_t len) {
    size_t o = 0;
    while (o + 4 <= len) {
        u8 *m = b + o;
        u16 ml = *(u16 *)m;
        u8 ty = m[3];
        size_t h, k;
        int addrs;
        if (ml < 4 || o + ml > len) break;
        switch (ty) {
        case RTM_IFINFO:
            h = sizeof(struct if_msghdr);
            addrs = ((struct if_msghdr *)m)->ifm_addrs;
            sw32(m + 4);
            sw32(m + 8);
            sw16(m + 12);
            for (k = 24; k + 4 <= h && k + 4 <= ml; k += 4) sw32(m + k);
            break;
        case RTM_NEWADDR:
        case RTM_DELADDR:
            h = sizeof(struct ifa_msghdr);
            addrs = ((struct ifa_msghdr *)m)->ifam_addrs;
            sw32(m + 4);
            sw32(m + 8);
            sw16(m + 12);
            sw32(m + 16);
            break;
        case RTM_NEWMADDR:
        case RTM_DELMADDR:
            h = sizeof(struct ifma_msghdr);
            addrs = ((struct ifma_msghdr *)m)->ifmam_addrs;
            sw32(m + 4);
            sw32(m + 8);
            sw16(m + 12);
            break;
        case RTM_IFINFO2:
        case RTM_NEWMADDR2:
            h = ml;
            addrs = 0;
            sw32(m + 4);
            sw32(m + 8);
            sw16(m + 12);
            break;
        default:
            h = sizeof(struct rt_msghdr);
            addrs = ((struct rt_msghdr *)m)->rtm_addrs;
            sw16(m + 4);
            for (k = 8; k + 4 <= h && k + 4 <= ml; k += 4) sw32(m + k);
            break;
        }
        for (k = h; addrs && k < ml; addrs &= addrs - 1) { /* the sockaddrs, one per bit of the mask */
            u8 *sa = m + k, sl = sa[0];
            if (sa[1] == AF_LINK && sl >= 4) sw16(sa + 2);
            if (sa[1] == AF_INET6 && sl >= 28) sw32(sa + 24);
            k += sl ? 1 + ((sl - 1u) | 3u) : 4;
        }
        sw16(m);
        o += ml;
    }
}

/* the other way (guest -> host): a request written to a routing socket (SCNetworkReachability's RTM_GET: 10.6 asks
   the kernel for the route to an address; written big-endian it was refused, and reachability failed for every
   address, 127.0.0.1 too). Only route messages are written; the swaps are route_swap's, the lengths read first. */
static void route_unswap(u8 *b, size_t len) {
    size_t o = 0;
    while (o + 16 <= len) {
        u8 *m = b + o;
        u16 ml = (u16)(m[0] << 8 | m[1]);
        size_t h = sizeof(struct rt_msghdr), k;
        int addrs = (int)((u32)m[12] << 24 | (u32)m[13] << 16 | (u32)m[14] << 8 | m[15]);
        if (ml < 16 || o + ml > len) break;
        sw16(m + 4);
        for (k = 8; k + 4 <= h && k + 4 <= ml; k += 4) sw32(m + k);
        for (k = h; addrs && k < ml; addrs &= addrs - 1) {
            u8 *sa = m + k, sl = sa[0];
            if (sa[1] == AF_LINK && sl >= 4) sw16(sa + 2);
            if (sa[1] == AF_INET6 && sl >= 28) sw32(sa + 24);
            k += sl ? 1 + ((sl - 1u) | 3u) : 4;
        }
        sw16(m);
        o += ml;
    }
}

#define RTSOCK_MAX 4096
static volatile u8 g_rtsock[RTSOCK_MAX]; /* the guest's routing sockets (PF_ROUTE) */

static int is_rtsock(int fd) {
    return fd >= 0 && fd < RTSOCK_MAX && g_rtsock[fd] && !getenv("PPCX_NO_RTSOCK");
}

static ssize_t rtsock_write(int fd, ga_t g, u32 n) {
    u8 *b = malloc(n ? n : 1);
    ssize_t r;
    if (!b) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(b, GPTR(g), n);
    route_unswap(b, n);
    r = write(fd, b, n);
    free(b);
    return r;
}

static ssize_t rtsock_read(int fd, ga_t g, u32 n) {
    ssize_t r = read(fd, GPTR(g), n);
    if (r > 0) route_swap(GPTR(g), (size_t)r);
    return r;
}

/* Interfaces 10.6 never had - VPN and system tunnels (utun, ipsec), Apple Wireless Direct Link (awdl, llw) - are
   left out of the interface list (getifaddrs): each has an IPv6 link-local address whose reverse lookup waits 5 s
   for mDNSResponder, and [NSHost currentHost] took 40 s on a Mac with four utun interfaces (tests/ppc/fndq, 2.7 s
   on Snow Leopard). PPCX_ALL_INTERFACES=1: all of them. */
static int if_hidden(unsigned idx) {
    static const char *const pre[] = {"utun", "ipsec", "awdl", "llw"};
    char nm[IF_NAMESIZE + 1];
    unsigned k;
    if (!idx || !if_indextoname(idx, nm)) return 0;
    for (k = 0; k < sizeof pre / sizeof *pre; k++)
        if (!strncmp(nm, pre[k], strlen(pre[k]))) return 1;
    return 0;
}

static size_t route_hide(u8 *b, size_t len) { /* (host byte order) the messages of hidden interfaces taken out */
    size_t o = 0;
    if (getenv("PPCX_ALL_INTERFACES")) return len;
    while (o + 16 <= len) {
        u8 *m = b + o;
        u16 ml = *(u16 *)m, idx = 0;
        u8 ty = m[3];
        if (ml < 4 || o + ml > len) break;
        if (ty == RTM_IFINFO || ty == RTM_IFINFO2 || ty == RTM_NEWADDR || ty == RTM_DELADDR || ty == RTM_NEWMADDR ||
            ty == RTM_NEWMADDR2 || ty == RTM_DELMADDR)
            idx = *(u16 *)(m + 12);
        if (idx && if_hidden(idx)) {
            memmove(m, m + ml, len - o - ml);
            len -= ml;
            continue;
        }
        o += ml;
    }
    return len;
}

/* The sysctl for the interface list and the routes, swapped and without the interfaces that 10.6 doesn't know. */
static int sysctl_route(cpu_t *c, int *mib, u32 namelen, ga_t oldp, ga_t oldlenp) {
    size_t len = 0;
    u8 *b;
    int r;
    (void)c;
    if (sysctl(mib, namelen, 0, &len, 0, 0)) return -1;
    if (!oldp) {
        if (oldlenp) stl(oldlenp, (ga_t)len + 512);
        return 0;
    }
    if (!oldlenp) {
        errno = EFAULT;
        return -1;
    }
    len = (u32)ldl(oldlenp);
    if (!(b = malloc(len ? len : 1))) {
        errno = ENOMEM;
        return -1;
    }
    r = sysctl(mib, namelen, b, &len, 0, 0);
    if (!r) {
        if (namelen >= 5 && (mib[4] == NET_RT_IFLIST || mib[4] == NET_RT_IFLIST2)) len = route_hide(b, len);
        route_swap(b, len);
        mem_copyout(oldp, b, len);
        stl(oldlenp, (ga_t)len);
    }
    free(b);
    return r;
}

#define KP_SIZE (WSZ == 8 ? 648u : 492u)

/* kern.proc.*: the processes, as 10.6's 32-bit struct kinfo_proc (492 bytes; offsets from its compiler). Addresses in
 * the kernel stay 0. */
static int sysctl_proc(int *mib, u32 namelen, ga_t oldp, ga_t oldlenp) {
    size_t len = 0, i, n;
    struct kinfo_proc *k;
    u32 cap;
    ga_t o;
    int j;
    if (!oldlenp) {
        errno = EFAULT;
        return -1;
    }
    if (sysctl(mib, namelen, 0, &len, 0, 0)) return -1;
    len += 16 * sizeof *k;
    if (!(k = malloc(len))) {
        errno = ENOMEM;
        return -1;
    }
    if (sysctl(mib, namelen, k, &len, 0, 0)) {
        free(k);
        return -1;
    }
    n = len / sizeof *k;
    /* (room for some more, as the kernel says) */
    if (!oldp) {
        stl(oldlenp, (u32)(n + 5) * KP_SIZE);
        free(k);
        return 0;
    }
    cap = (u32)ldl(oldlenp) / KP_SIZE;
    for (i = 0; i < n && i < cap; i++) {
        struct extern_proc *p = &k[i].kp_proc;
        struct eproc *e = &k[i].kp_eproc;
        char login[12] = "", comm[17] = "";
        o = oldp + (u32)i * KP_SIZE;
        memset((u8 *)GPTR(o), 0, KP_SIZE);
#ifdef PPCX64
        /* (10.5's 64-bit one, 648 bytes: extern_proc 296, then eproc) */
        put_tv(o, p->p_starttime.tv_sec, p->p_starttime.tv_usec);
        st32(o + 32, (u32)p->p_flag);
        st8(o + 36, (u8)p->p_stat);
        st32(o + 40, (u32)p->p_pid);
        st32(o + 44, (u32)p->p_oppid);
        st8(o + 240, p->p_priority);
        st8(o + 241, p->p_usrpri);
        st8(o + 242, (u8)p->p_nice);
        memcpy(comm, p->p_comm, 16);
        mem_copyout(o + 243, comm, 17);
        st16(o + 280, p->p_xstat);
        st16(o + 282, p->p_acflag);
        st32(o + 392, e->e_pcred.p_ruid);
        st32(o + 396, e->e_pcred.p_svuid);
        st32(o + 400, e->e_pcred.p_rgid);
        st32(o + 404, e->e_pcred.p_svgid);
        st32(o + 416, (u32)e->e_ucred.cr_ref);
        st32(o + 420, e->e_ucred.cr_uid);
        st16(o + 424, (u16)e->e_ucred.cr_ngroups);
        for (j = 0; j < 16; j++) st32(o + 428 + 4 * (u32)j, e->e_ucred.cr_groups[j]);
        st32(o + 560, (u32)e->e_ppid);
        st32(o + 564, (u32)e->e_pgid);
        st16(o + 568, (u16)e->e_jobc);
        st32(o + 572, (u32)e->e_tdev);
        st32(o + 576, (u32)e->e_tpgid);
        st32(o + 612, (u32)e->e_flag);
        memcpy(login, e->e_login, sizeof login);
        mem_copyout(o + 616, login, sizeof login);
#else
        st32(o, (u32)p->p_starttime.tv_sec);
        st32(o + 4, (u32)p->p_starttime.tv_usec);
        st32(o + 16, (u32)p->p_flag & ~(u32)P_LP64);
        st8(o + 20, (u8)p->p_stat);
        st32(o + 24, (u32)p->p_pid);
        st32(o + 28, (u32)p->p_oppid);
        st8(o + 160, p->p_priority);
        st8(o + 161, p->p_usrpri);
        st8(o + 162, (u8)p->p_nice);
        memcpy(comm, p->p_comm, 16);
        mem_copyout(o + 163, comm, 17);
        st16(o + 188, p->p_xstat);
        st16(o + 190, p->p_acflag);
        st32(o + 280, e->e_pcred.p_ruid);
        st32(o + 284, e->e_pcred.p_svuid);
        st32(o + 288, e->e_pcred.p_rgid);
        st32(o + 292, e->e_pcred.p_svgid);
        st32(o + 300, (u32)e->e_ucred.cr_ref);
        st32(o + 304, e->e_ucred.cr_uid);
        st16(o + 308, (u16)e->e_ucred.cr_ngroups);
        for (j = 0; j < 16; j++) st32(o + 312 + 4 * (u32)j, e->e_ucred.cr_groups[j]);
        st32(o + 416, (u32)e->e_ppid);
        st32(o + 420, (u32)e->e_pgid);
        st16(o + 424, (u16)e->e_jobc);
        st32(o + 428, (u32)e->e_tdev);
        st32(o + 432, (u32)e->e_tpgid);
        st32(o + 460, (u32)e->e_flag);
        memcpy(login, e->e_login, sizeof login);
        mem_copyout(o + 464, login, sizeof login);
#endif
    }
    /* (a buffer that is too small: as many as fit and no error, as on 10.6) */
    stl(oldlenp, (u32)i * KP_SIZE);
    free(k);
    return 0;
}

const char *guest_kversion(void) {
    return guest_leopard()
               ? "Darwin Kernel Version 9.8.0: Wed Jul 15 16:57:01 PDT 2009; root:xnu-1228.15.4~1/RELEASE_PPC"
               : "Darwin Kernel Version 10.8.0: Tue Jun  7 16:33:36 PDT 2011; root:xnu-1504.15.3~1/RELEASE_I386";
}

/* __sysctl: the values that describe the machine as a PowerPC Mac with 10.6, the rest from this Mac. */
static int do_sysctl(cpu_t *c) {
    ga_t namep = ga_of(A(0));
    u32 namelen = A(1);
    ga_t oldp = ga_of(A(2)), oldlenp = ga_of(A(3));
    u32 k;
    int mib[8] = {0};
    if (namelen < 1 || namelen > 8) {
        errno = EINVAL;
        return -1;
    }
    for (k = 0; k < namelen; k++) mib[k] = (int)ld32(namep + 4 * k);
    if (mib[0] == 0 && namelen == 2 && mib[1] == 3) { /* name2oid */
        const char *nm = (const char *)GPTR(A(4));
        for (k = 0; k < sizeof g_named / sizeof *g_named; k++)
            if (!strcmp(nm, g_named[k].name)) {
                u32 j;
                for (j = 0; j < (u32)g_named[k].n; j++) st32(oldp + 4 * j, (u32)g_named[k].mib[j]);
                stl(oldlenp, 4u * (u32)g_named[k].n);
                return 0;
            }
        TR(1, "[sys] sysctlbyname(%s): unknown\n", nm);
        errno = ENOENT;
        return -1;
    }
    TR(1, "[sys] sysctl %d.%d%s\n", mib[0], namelen > 1 ? mib[1] : -1, namelen > 2 ? " ..." : "");
    if (mib[0] == 1) switch (mib[1]) { /* CTL_KERN */
        case 1: return sysctl_str(c, oldp, oldlenp, "Darwin");
        case 2: return sysctl_str(c, oldp, oldlenp, guest_leopard() || dev_tool105() ? "9.8.0" : "10.8.0");
        case 3: return sysctl_int(oldp, oldlenp, 199506);
        case 4: return sysctl_str(c, oldp, oldlenp, guest_kversion());
        case 8: return sysctl_int(oldp, oldlenp, 262144); /* argmax */
        case 10: {
            char h[256] = "";
            gethostname(h, sizeof h);
            return sysctl_str(c, oldp, oldlenp, h);
        }
        case 65: return sysctl_str(c, oldp, oldlenp, guest_leopard() ? "9L31a" : "10K549");
        case KERN_PROC: return sysctl_proc(mib, namelen, oldp, oldlenp);
        case 59: return sysctl_quad(oldp, oldlenp, WSZ == 8 ? 0xc0000000u : 0); /* kern.usrstack64 */
        case 35: return sysctl_int(oldp, oldlenp, 0xc0000000u); /* kern.usrstack (32-bit): the top of the main stack */
        case 18: return sysctl_int(oldp, oldlenp, 16); /* kern.ngroups */
        case 66:
            return sysctl_int(oldp, oldlenp, 0); /* kern.safeboot */
        /* kern.clockrate: struct clockinfo (hz, tick, tickadj, stathz, profhz) */
        case 12: {
            static const u32 ci[5] = {100, 10000, 0, 100, 100};
            u32 k;
            if (oldp) {
                if (!oldlenp || (u32)ldl(oldlenp) < 20) {
                    errno = ENOMEM;
                    return -1;
                }
                for (k = 0; k < 5; k++) st32(oldp + 4 * k, ci[k]);
            }
            if (oldlenp) stl(oldlenp, 20);
            return 0;
        }
        /* {1, 44, pid}: KERN_CLASSIC on 10.4, KERN_TRANSLATE on 10.6 -
           "not in Classic, not under Rosetta" (a PowerPC Mac). macOS
           no longer has it, and Java 1.5.0_19 stops on the error. */
        case 44: return sysctl_int(oldp, oldlenp, 0);
        /* maxproc, maxfiles, maxfilesperproc */
        case 5:
        case 6:
        case 7:
        case 29: {
            int v = 0;
            size_t l = sizeof v;
            int hm[2] = {1, mib[1]};
            if (sysctl(hm, 2, &v, &l, 0, 0)) return -1;
            return sysctl_int(oldp, oldlenp, (u32)v);
        }
        case 21: { /* kern.boottime: a 32-bit timeval */
            struct timeval tv;
            size_t l = sizeof tv;
            int hm[2] = {1, 21};
            if (sysctl(hm, 2, &tv, &l, 0, 0)) return -1;
            if (oldp) {
                if (!oldlenp || (u32)ldl(oldlenp) < TVSZ) {
                    errno = ENOMEM;
                    return -1;
                }
                put_tv(oldp, tv.tv_sec, tv.tv_usec);
            }
            if (oldlenp) stl(oldlenp, TVSZ);
            return 0;
        }
        }
    /* vm.loadavg: three fixed-point loads and the scale (32-bit) */
    if (mib[0] == 2 && namelen >= 2 && mib[1] == 2) {
        struct loadavg la;
        size_t l = sizeof la;
        int hm[2] = {2, 2}, k;
        if (sysctl(hm, 2, &la, &l, 0, 0)) return -1;
        if (oldp) {
            if (!oldlenp || (u32)ldl(oldlenp) < 8 + 2 * WSZ) {
                errno = ENOMEM;
                return -1;
            }
            for (k = 0; k < 3; k++) st32(oldp + 4 * (u32)k, (u32)la.ldavg[k]);
            stl(oldp + 8 + WSZ, (reg_t)la.fscale);
        }
        if (oldlenp) stl(oldlenp, 8 + 2 * WSZ);
        return 0;
    }
    if (mib[0] == 6) switch (mib[1]) { /* CTL_HW */
        case 1: return sysctl_str(c, oldp, oldlenp, "Power Macintosh");
        case 2: return sysctl_str(c, oldp, oldlenp, WSZ == 8 ? "PowerMac11,2" /* a Power Mac G5 */ : "PowerMac3,6");
        case 3:
        case 25:
        case 1004:
        case 1005:
        case 1010:
        case 1011: return sysctl_int(oldp, oldlenp, (u32)guest_ncpu());
        case 4: return sysctl_int(oldp, oldlenp, 4321);
        case 5:
        case 6: return sysctl_int(oldp, oldlenp, 0x7ffff000u);
        case 7: return sysctl_int(oldp, oldlenp, 4096);
        case 13:
            return sysctl_int(oldp, oldlenp, getenv("PPCX_NO_ALTIVEC") ? 0 : 1); /* hw.vectorunit */
        /* frequencies: 64-bit when the caller's buffer holds 8 bytes (hw.cpufrequency_max is a quad: Zoo Tycoon 2
           read half of it and said "requires a PowerPC processor running at 500 MHz or faster") */
        case 1016: return sysctl_qint(oldp, oldlenp, 133000000); /* by name: quads when the buffer holds them */
        case 1015: return sysctl_qint(oldp, oldlenp, 2000000000);
        /* HW_BUS_FREQ, HW_CPU_FREQ by number: ints, as on 10.6 */
        case 14: return sysctl_int(oldp, oldlenp, 133000000);
        case 15: return sysctl_int(oldp, oldlenp, 2000000000);
        case 10: return sysctl_int(oldp, oldlenp, 0); /* HW_EPOCH */
        case 19: return sysctl_int(oldp, oldlenp, 0x80000000u); /* HW_L2SETTINGS: the L2 enabled (a G4's L2CR) */
        case 23: return sysctl_int(oldp, oldlenp, 1000000000); /* hw.tbfrequency: our timebase is ns */
        case 24: return sysctl_quad(oldp, oldlenp, guest_memsize());
        case 1000: return sysctl_int(oldp, oldlenp, getenv("PPCX_NO_ALTIVEC") ? 0 : 1); /* hw.optional.altivec: a G4 */
        case 1001:
        case 1017: return sysctl_int(oldp, oldlenp, WSZ == 8);
        case 1002: return sysctl_int(oldp, oldlenp, 18);
        case 1003:
            return sysctl_int(oldp, oldlenp, WSZ == 8 ? 100 : 10); /* CPU_SUBTYPE_POWERPC_970, 7400 */
        /* the caches of a G4 (7400): by name (quads) and by number (HW_CACHELINE 16, HW_L1ICACHESIZE 17,
           HW_L1DCACHESIZE 18, HW_L2CACHESIZE 20: ints). QuickTime's H.264 encoder aligns its buffers to
           HW_CACHELINE; unanswered, it aligned to 0 and stored at 0xfffffffc (Keynote's QuickTime export: SIGBUS). */
        case 16: return sysctl_int(oldp, oldlenp, WSZ == 8 ? 128 : 32);
        case 17:
        case 18: return sysctl_int(oldp, oldlenp, 32768);
        case 20: return sysctl_int(oldp, oldlenp, 1048576);
        case 1008: return sysctl_qint(oldp, oldlenp, WSZ == 8 ? 128 : 32);
        case 1009:
        case 1013: return sysctl_qint(oldp, oldlenp, 32768);
        case 1014: return sysctl_qint(oldp, oldlenp, 1048576);
        case 1012: return sysctl_qint(oldp, oldlenp, 4096); /* hw.pagesize by name */
        }
    /* CTL_NET.PF_ROUTE */
    if (mib[0] == 4 && namelen >= 2 && mib[1] == 17) return sysctl_route(c, mib, namelen, oldp, oldlenp);
    if (mib[0] == 0) switch (mib[1]) {
        case 1006: return sysctl_int(oldp, oldlenp, 1); /* this is a native PowerPC process */
        case 1007: return sysctl_int(oldp, oldlenp, 0);
        }
    errno = ENOENT;
    return -1;
}

/* ---- termios (32-bit tcflag_t, 44 bytes; longs in 64-bit programs, 72) ---- */
#define TERMIOS_SP (WSZ == 8 ? 56 : 36)

static void put_termios(ga_t a, const struct termios *t) {
    int k;
    stl(a, ga_of(t->c_iflag));
    stl(a + WSZ, ga_of(t->c_oflag));
    stl(a + 2 * WSZ, ga_of(t->c_cflag));
    stl(a + 3 * WSZ, ga_of(t->c_lflag));
    for (k = 0; k < 20; k++) st8(a + 4 * WSZ + k, t->c_cc[k]);
    stl(a + TERMIOS_SP, ga_of(t->c_ispeed));
    stl(a + TERMIOS_SP + WSZ, ga_of(t->c_ospeed));
}

static void get_termios(ga_t a, struct termios *t) {
    int k;
    tcgetattr(0, t);
    t->c_iflag = ldl(a);
    t->c_oflag = ldl(a + WSZ);
    t->c_cflag = ldl(a + 2 * WSZ);
    t->c_lflag = ldl(a + 3 * WSZ);
    for (k = 0; k < 20; k++) t->c_cc[k] = ld8(a + 4 * WSZ + k);
    t->c_ispeed = ldl(a + TERMIOS_SP);
    t->c_ospeed = ldl(a + TERMIOS_SP + WSZ);
}

/* POSIX AIO (10.6: 314 aio_return, 315 aio_suspend, 316 aio_cancel, 317 aio_error, 318 aio_read, 319 aio_write,
   320 lio_listio), done at once: the 32-bit aiocb is fildes +0, offset +4 (8), buf +12, nbytes +16, reqprio
   +20, sigevent +24 (20), lio_opcode +44. REALbasic reads its data file so (Mactracker quit at launch when
   aio_read was missing). */
/* (a slot is free again once aio_return took its result: the table once only grew, and from the 257th
   request on the oldest entry was dropped - a read not yet collected then had no status, aio_error said
   EINVAL, its completion was never run, and Mactracker's launch waited for ever in QuickTime's reader) */
#define NAIO 1024

static struct {
    ga_t cb;
    s32 ret;
    int err;
} g_aio_ops[NAIO];

static int g_naio_ops;
static pthread_mutex_t g_aio_mu = PTHREAD_MUTEX_INITIALIZER;

static int aio_slot(ga_t cb, int make) {
    int i, fr = -1;
    for (i = 0; i < g_naio_ops; i++) {
        if (g_aio_ops[i].cb == cb) return i;
        if (!g_aio_ops[i].cb && fr < 0) fr = i;
    }
    if (!make) return -1;
    if (fr < 0 && g_naio_ops < NAIO) fr = g_naio_ops++;
    if (fr < 0) fr = 0; /* (1024 uncollected: the oldest slot goes) */
    g_aio_ops[fr].cb = cb;
    return fr;
}

static int aio_start(ga_t cb, int wr) {
    int fd = (int)ld32(cb), k;
    u64 off = ld64(cb + WSZ);
    ga_t buf = ldp(cb + 8 + WSZ),
         n = (ga_t)ldl(cb + 8 + 2 * WSZ); /* (64-bit: offset 8, buf 16, nbytes 24, opcode 72) */
    ssize_t r;
    if (!mem_mapped(buf, n)) {
        errno = EINVAL;
        return -1;
    }
    r = wr ? pwrite(fd, GPTR(buf), n, (off_t)off) : pread(fd, GPTR(buf), n, (off_t)off);
    pthread_mutex_lock(&g_aio_mu);
    k = aio_slot(cb, 1);
    g_aio_ops[k].ret = (s32)r;
    g_aio_ops[k].err = r < 0 ? errno : 0;
    pthread_mutex_unlock(&g_aio_mu);
    TR(1, "[aio] %s fd %d off %llu n %llu -> %zd\n", wr ? "write" : "read", fd, (unsigned long long)off, (u64)n, r);
    return 0;
}

/* /dev/fsevents: only root may open it here, and 10.6's coreservicesd (its file-ID tree, which the open
   panel's browser and the shared file lists hang on) waited for ever for the watcher it could not start.
   The guest gets a stand-in: the device is /dev/null, and FSEVENTS_CLONE hands back a pipe that brings no
   events yet (nothing changes under the guest's caches). PPCX_NO_FAKE_FSEVENTS=1 disables. */
static u8 g_fsev[4096]; /* fds that are the stand-in device or its clones */

static int fsev_fake(int fd) {
    return fd >= 0 && fd < 4096 && g_fsev[fd];
}

/* 10.4 gave every file a resource fork, an empty one too; today's has none until it is created (10.6's File Manager
   asks for that, 10.4's reported the file missing: SimpleText could save nothing). Read only: an empty file's, for
   10.5 and 10.6 too, whose File Manager lists that fork: Adobe CS4's Setup copies a file fork by fork, gave its copy of
   the product data up at the error, and rejected every serial number (tests/ppc/nofork.c). */
static int empty_rsrc(const char *path, int flags) {
    static const char sfx[] = "/..namedfork/rsrc";
    size_t n = strlen(path), k = sizeof sfx - 1;
    char f[PATH_MAX];
    struct stat st;
    int r;
    if (n <= k || n >= sizeof f || strcmp(path + n - k, sfx)) {
        errno = ENOENT;
        return -1;
    }
    snprintf(f, sizeof f, "%.*s", (int)(n - k), path);
    if (stat(f, &st)) return -1;
    if (!S_ISREG(st.st_mode)) {
        errno = ENOENT;
        return -1;
    }
    /* Not in another app's program file: Classic asks for every running app's, for its icon, reads it when it can't write,
       and macOS announced that it "was prevented from modifying apps" */
    if ((flags & O_ACCMODE) != O_RDONLY && (st.st_mode & 0111) && (r = open(f, O_RDONLY | O_CLOEXEC)) >= 0) {
        if (fcntl(r, F_GETPATH, f)) f[0] = 0; /* (it was named by /.vol and its folder's number) */
        close(r);
        if (strstr(f, ".app/Contents/MacOS/")) {
            errno = EPERM;
            return -1;
        }
    }
    if ((flags & O_ACCMODE) != O_RDONLY) return open(path, flags | O_CREAT, 0666);
    snprintf(f, sizeof f, "%s/ppcx-rsrc.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if ((r = mkstemp(f)) >= 0) unlink(f);
    return r;
}

static int fsev_open(void) {
    int fd = open("/dev/null", O_RDONLY);
    if (fd >= 0 && fd < 4096) g_fsev[fd] = 1;
    return fd;
}

static int fsev_ioctl(int fd, u32 cmd, ga_t arg) {
    /* FSEVENTS_CLONE(event_list, num_events, depth, int *fd) */
    if (cmd == (WSZ == 8 ? 0x80187301u : 0x80107301u)) {
        int pp[2];
        static int keep[64], nk;
        if (pipe(pp)) return -1;
        if (pp[0] < 4096) g_fsev[pp[0]] = 2;
        /* (the write end stays open: reads wait) */
        if (nk < 64)
            keep[nk++] = pp[1];
        else
            close(pp[1]);
        if (ldp(arg + (WSZ == 8 ? 16 : 12))) st32(ldp(arg + (WSZ == 8 ? 16 : 12)), (u32)pp[0]);
        TR(1, "[sys] fsevents clone -> fd %d (no events)\n", pp[0]);
        return 0;
    }
    return 0; /* WANT_COMPACT_EVENTS, WANT_EXTENDED_INFO, DEVICE_FILTER ... */
}

/* ioctl: arguments translated for the calls known here; -1 with ENOTTY for others. */
static int do_ioctl(cpu_t *c) {
    int fd = (int)A(0);
    u32 cmd = A(1);
    ga_t arg = ga_of(A(2));
    struct termios t;
    if (fsev_fake(fd)) return fsev_ioctl(fd, cmd, arg);
    switch (cmd) {
    /* TIOCGETA */
    case WSZ == 8 ? 0x40487413u:
        0x402c7413u : if (tcgetattr(fd, &t)) return -1;
        put_termios(arg, &t);
        return 0;
    /* TIOCSETA(W)(F) */
    case WSZ == 8               ? 0x80487414u:
    0x802c7414u : case WSZ == 8 ? 0x80487415u:
    0x802c7415u : case WSZ == 8 ? 0x80487416u:
        0x802c7416u : get_termios(arg, &t);
        return tcsetattr(fd, (int)(cmd & 0xff) - 0x14, &t);
    /* TIOCGWINSZ */
    case 0x40087468u: {
        struct winsize w;
        if (ioctl(fd, TIOCGWINSZ, &w)) return -1;
        st16(arg, w.ws_row);
        st16(arg + 2, w.ws_col);
        st16(arg + 4, w.ws_xpixel);
        st16(arg + 6, w.ws_ypixel);
        return 0;
    }
    /* FIONREAD */
    case 0x4004667fu: {
        int n = 0;
        if (ioctl(fd, FIONREAD, &n)) return -1;
        st32(arg, (u32)n);
        return 0;
    }
    case 0x20006601u: return ioctl(fd, FIOCLEX);
    case 0x8004667eu: {
        int v = (int)ld32(arg);
        return ioctl(fd, FIONBIO, &v);
    }
    /* terminals: openpty / posix_openpt's grantpt, unlockpt and ptsname (TIOCPTYGRANT / UNLK / GNAME) were not
       converted, so no PowerPC program could make a pseudo-terminal (a terminal emulator, expect-style tools,
       anything running a shell under a pty); with them the controlling terminal, process groups, window size,
       queues, line discipline, modem lines and breaks. The numbers are this Mac's; ints are swapped.
       PPCX_NO_TTYIOCTL=1: as before. */
    case 0x20007454u:
    case 0x20007452u:
    case 0x20007461u:
    case 0x20007471u:
    case 0x2000740du:
    case 0x2000740eu:
    case 0x2000745eu:
    case 0x2000747bu:
    case 0x2000747au:
    case 0x20007479u:
    case 0x20007478u:
    case 0x20006602u:
        /* PTYGRANT PTYUNLK SCTTY NOTTY EXCL NXCL DRAIN SBRK CBRK SDTR CDTR FIONCLEX: no argument */
        if (getenv("PPCX_NO_TTYIOCTL")) break;
        return ioctl(fd, cmd);
    case 0x40807453u: { /* TIOCPTYGNAME: char[128] */
        char n[128];
        if (getenv("PPCX_NO_TTYIOCTL")) break;
        if (!mem_mapped(arg, 128)) {
            errno = EFAULT;
            return -1;
        }
        if (ioctl(fd, cmd, n)) return -1;
        memcpy(GPTR(arg), n, 128);
        return 0;
    }
    case 0x4004667au:
    case 0x40047477u:
    case 0x40047473u:
    case 0x4004746au:
    case 0x4004741au: {
        /* FIODTYPE TIOCGPGRP TIOCOUTQ TIOCMGET TIOCGETD: int out */
        int v = 0;
        if (getenv("PPCX_NO_TTYIOCTL")) break;
        if (!mem_mapped(arg, 4)) {
            errno = EFAULT;
            return -1;
        }
        if (ioctl(fd, cmd, &v)) return -1;
        st32(arg, (u32)v);
        return 0;
    }
    case 0x80047476u:
    case 0x80047410u:
    case 0x8004746du:
    case 0x8004746cu:
    case 0x8004746bu:
    case 0x8004741bu:
    case 0x80047470u:
    case 0x8004667du: {
        /* TIOCSPGRP TIOCFLUSH TIOCMSET TIOCMBIS TIOCMBIC TIOCSETD TIOCPKT FIOASYNC: int in */
        int v;
        if (getenv("PPCX_NO_TTYIOCTL")) break;
        if (!mem_mapped(arg, 4)) {
            errno = EFAULT;
            return -1;
        }
        v = (int)ld32(arg);
        return ioctl(fd, cmd, &v);
    }
    /* TIOCSWINSZ */
    case 0x80087467u: {
        struct winsize w;
        if (getenv("PPCX_NO_TTYIOCTL")) break;
        if (!mem_mapped(arg, 8)) {
            errno = EFAULT;
            return -1;
        }
        w.ws_row = ld16(arg);
        w.ws_col = ld16(arg + 2);
        w.ws_xpixel = ld16(arg + 4);
        w.ws_ypixel = ld16(arg + 6);
        return ioctl(fd, TIOCSWINSZ, &w);
    }
    /* DTRACEHIOC_ADDDOF / REMOVE on /dev/dtracehelper: no guest probes
       (dyld's "ioctl to register dtrace DOF section failed" went into
       the output of shell commands run with 2>&1) */
    case 0x80086804u:
    case 0x80086803u: return 0;
    }
    /* network interfaces (struct ifreq: the name, then a 16-byte union; the same 32 bytes on both sides): the
       get requests, the numbers swapped (flags 16-bit; metric, MTU, physical type 32-bit), addresses as they are.
       They went unconverted (ENOTTY), and 10.6's SCNetworkReachability, which asks for the flags of the interface
       a route leads to, found no address reachable - 127.0.0.1 neither. PPCX_NO_IFIOCTL=1: as before. */
    if ((cmd & 0xffff0000u) == 0xc0200000u && ((cmd >> 8) & 0xff) == 'i' && !getenv("PPCX_NO_IFIOCTL")) {
        u32 nr = cmd & 0xff;
        u8 ifr[32];
        int r;
        if (nr == 17 || nr == 23 || nr == 33 || nr == 34 || nr == 35 || nr == 37 || nr == 51 || nr == 53) {
            if (!mem_mapped(arg, 32)) {
                errno = EFAULT;
                return -1;
            }
            memcpy(ifr, GPTR(arg), 32);
            if ((r = ioctl(fd, cmd, ifr))) return r;
            if (nr == 17)
                sw16(ifr + 16);
            else if (nr == 23 || nr == 51 || nr == 53)
                sw32(ifr + 16);
            memcpy(GPTR(arg), ifr, 32);
            return 0;
        }
    }
    /* SIOCGIFCONF: { int len; char *buf } (32-bit) */
    if (cmd == (WSZ == 8 ? 0xc00c6924u : 0xc0086924u) && !getenv("PPCX_NO_IFIOCTL")) {
        struct ifconf ic;
        int r;
        if (!mem_mapped(arg, 8) || !mem_mapped(ldp(arg + 4), ld32(arg) ? ld32(arg) : 1)) {
            errno = EFAULT;
            return -1;
        }
        ic.ifc_len = (int)ld32(arg);
        ic.ifc_buf = (caddr_t)GPTR(ldp(arg + 4));
        if ((r = ioctl(fd, SIOCGIFCONF, &ic))) return r;
        st32(arg, (u32)ic.ifc_len);
        return 0;
    }
    TR(1, "[sys] ioctl(%d, %08x): not converted\n", fd, cmd);
    errno = ENOTTY;
    return -1;
}

/* ---- mmap ---- */
/* the file mappings, to name code addresses in diagnostics */
static struct {
    ga_t addr, len;
    u32 off;
    char name[96];
} g_maps[512];

static int g_nmaps;

/* the symbol table of the 32-bit Mach-O image at file offset base (values relative to its __TEXT) */
typedef struct {
    u8 *st;
    char *strs;
    u32 n, strsize, text;
} symtab_t;

#define NLSZ (WSZ == 8 ? 16 : 12) /* struct nlist, nlist_64 (the value's low word at 12) */

static int symtab_load(symtab_t *t, int fd, u32 base) {
    enum { MH = WSZ == 8 ? 32 : 28 };

    u8 h[32], lc[64];
    u32 ncmds, p, k, symoff = 0, stroff = 0;
    memset(t, 0, sizeof *t);
    if (pread(fd, h, MH, base) != MH || __builtin_bswap32(*(u32 *)h) != (WSZ == 8 ? 0xfeedfacfu : 0xfeedfaceu))
        return -1;
    ncmds = __builtin_bswap32(*(u32 *)(h + 16));
    for (p = base + MH, k = 0; k < ncmds; k++) {
        u32 cmd, size;
        if (pread(fd, lc, 64, p) < 32) return -1;
        cmd = __builtin_bswap32(*(u32 *)lc);
        size = __builtin_bswap32(*(u32 *)(lc + 4));
        if (cmd == (WSZ == 8 ? 0x19 : 1) && !strncmp((char *)lc + 8, "__TEXT", 16))
            t->text = __builtin_bswap32(*(u32 *)(lc + (WSZ == 8 ? 28 : 24)));
        if (cmd == 2) {
            symoff = __builtin_bswap32(*(u32 *)(lc + 8));
            t->n = __builtin_bswap32(*(u32 *)(lc + 12));
            stroff = __builtin_bswap32(*(u32 *)(lc + 16));
            t->strsize = __builtin_bswap32(*(u32 *)(lc + 20));
        }
        p += size;
    }
    if (!t->n || !(t->st = malloc(NLSZ * (size_t)t->n)) || !(t->strs = malloc(t->strsize + 1))) return -1;
    if (pread(fd, t->st, NLSZ * (size_t)t->n, base + symoff) != (ssize_t)(NLSZ * (size_t)t->n) ||
        pread(fd, t->strs, t->strsize, base + stroff) != (ssize_t)t->strsize)
        return -1;
    t->strs[t->strsize] = 0;
    return 0;
}

static u32 symtab_find(void *ctx, const char *want) {
    symtab_t *t = ctx;
    u32 k;
    for (k = 0; k < t->n; k++) {
        u8 *e = t->st + NLSZ * k;
        u32 sx = __builtin_bswap32(*(u32 *)e);
        if ((e[4] & 0xe0) || (e[4] & 0x0e) != 0x0e || sx >= t->strsize) continue;
        if (!strcmp(t->strs + sx, want)) return __builtin_bswap32(*(u32 *)(e + (WSZ == 8 ? 12 : 8))) - t->text;
    }
    return 0;
}

static void symtab_free(symtab_t *t) {
    free(t->st);
    free(t->strs);
}

u32 sys_macho_sym(int fd, u32 off, const char *sym) {
    symtab_t t;
    u32 v = 0;
    if (!symtab_load(&t, fd, off)) v = symtab_find(&t, sym);
    symtab_free(&t);
    return v;
}

/* 10.5's 64-bit CFNetwork reads a connection's port and kind back into a long as kCFNumberIntType (4 bytes, the long's
   high half) and then takes the low half, whatever the stack held: a CFReadStream for HTTP went to port 0. The two
   loads take the half that was written. */
static void cfnet_fix(ga_t base, u32 off) {
    u32 k;
    if (off)
        for (k = 0; k < 0x100; k += 4) {
            ga_t a = base + off + k;
            u32 w = ld32(a);
            if (w == 0xe8010076u || w == 0x80010074u) st32(a, w - 4);
        }
}

/* libSystem's restFP (the out-of-line epilogue that reloads f14-f31 before returning: a function ends
   with "b restFP+4*(n-14)") has stfd where lfd belongs in the 10.6 PowerPC slice - it stores the registers
   again instead of reloading them - so every libSystem function that saved non-volatile FPRs returned with
   its own values in them. A caller's f30/f31 came back changed: dispatch_source_set_timer
   (_dispatch_convert_nano2mach keeps a long double in f30/f31) zeroed the output size Keynote held there
   across -[NSWindow makeKeyAndOrderFront:] (NSUIHeartBeat -> NSOperationQueue -> dispatch_after_f), and
   QuickTime export rendered black frames from a 0x0 slide rect. The routine is rewritten in place
   (stfd fN,-0x90+8(N-14)(r1) -> lfd), checked word for word first. PPCX_NO_RESTFPFIX=1: left as it is. */
static void restfp_fix(ga_t base, u32 off) {
    ga_t a = base + off;
    u32 k, w;
    if (!off || getenv("PPCX_NO_RESTFPFIX")) return;
    for (k = 0; k < 18; k++) {
        w = ld32(a + 4 * k);
        if ((w >> 26) != 54 || ((w >> 21) & 31) != 14 + k || ((w >> 16) & 31) != 1 || (w & 0xffff) != 0xff70 + 8 * k)
            return;
    }
    if (ld32(a + 72) != 0x80010008u || ld32(a + 76) != 0x7c0803a6u || ld32(a + 80) != 0x4e800020u) return;
    for (k = 0; k < 18; k++) st32(a + 4 * k, (ld32(a + 4 * k) & 0x03ffffffu) | (50u << 26));
    TR(1, "[restfp] libSystem restFP at %08llx: stfd -> lfd\n", (u64)a);
}

/* A library was mapped at addr (its file fd, the slice at off): hooks, bridges and GL are put into it, and it is
   noted for the diagnostics. */
static void note_map(ga_t addr, ga_t len, u32 off, int fd) {
    char pb[1024];
    const char *n;
    if (fcntl(fd, F_GETPATH, pb) < 0) return;
    n = strrchr(pb, '/');
    n = n ? n + 1 : pb;
    guest_note_image(pb, addr, off);
    media_note_image(n);
    if (!strcmp(n, "libobjc.A.dylib") || !strncmp(n, "libSystem.B.dylib", 17) || !strcmp(n, "libmathCommon.A.dylib") ||
        bridge_wants(n) || (WSZ == 8 && !strcmp(n, "CFNetwork")) || hook_wants(n) || gl_wants(n) ||
        !strncmp(n, "CoreGraphics", 12)) {
        symtab_t t;
        if (!symtab_load(&t, fd, off)) {
            hle_patch(n, addr, symtab_find, &t);
            bridge_patch(n, addr, symtab_find, &t);
            if (WSZ == 8 && !strcmp(n, "CFNetwork"))
                cfnet_fix(
                    addr, symtab_find(&t,
                              "__ZN18NetConnectionCache16getValuesFromKeyEPK14__CFDictionaryPPK10__CFStringPiPjPS2_"));
            if (WSZ == 8) { /* PORTING: the _objc_msgSend / restFP work (for the code generator) to come */
                hook_patch(n, addr, symtab_find, &t);
                cgs_patch(n, addr, symtab_find, &t);
                gl_patch(n, addr, symtab_find, &t);
            } else {
                if (!strcmp(n, "libobjc.A.dylib")) {
                    u32 v = symtab_find(&t, "_objc_msgSend");
                    if (v) rtp_set_msgsend(addr + v);
                }
                hook_patch(n, addr, symtab_find, &t);
                if (!strncmp(n, "libSystem.B.dylib", 17)) restfp_fix(addr, symtab_find(&t, "restFP"));
                cgs_patch(n, addr, symtab_find, &t);
                gl_patch(n, addr, symtab_find, &t);
            }
        }
        symtab_free(&t);
    }
    /* (only the names in diagnostics end here: the patches above are for every image) */
    if (g_nmaps >= (int)(sizeof g_maps / sizeof *g_maps)) return;
    g_maps[g_nmaps].addr = addr;
    g_maps[g_nmaps].len = len;
    g_maps[g_nmaps].off = off;
    snprintf(g_maps[g_nmaps].name, sizeof g_maps[0].name, "%s", n);
    g_nmaps++;
}

#define IN_DYLD(a) (WSZ == 8 ? (a) >= DYLD64_LO && (a) < DYLD64_HI : (a) >= 0x8fe00000u && (a) < 0x8fe80000u)

const char *sys_where(u32 a, char *buf, size_t size) {
    int k;
    for (k = g_nmaps - 1; k >= 0; k--)
        if (a >= g_maps[k].addr && a - g_maps[k].addr < g_maps[k].len) {
            /* (an executable mapping is __TEXT: the offset is the image-relative address) */
            snprintf(buf, size, "%s+0x%llx", g_maps[k].name, (u64)(a - g_maps[k].addr));
            return buf;
        }
    snprintf(buf, size, "%s", IN_DYLD(a) ? "dyld" : "?");
    return buf;
}

/* ---- BSD sockets. Socket addresses are byte strings of the same layout on both sides (their numbers are in
   network order already); option values, lengths, message headers, iovecs and control headers are 32-bit
   big-endian words here. ---- */
#define GP(n) (A(n) ? GPTR(A(n)) : (void *)0)

static void *sock_opt_in(int level, int name, ga_t g, u32 len, u8 *buf) { /* an option value into host order */
    u32 k;
    if (!g) return 0;
    if (len > 256) return GPTR(g);
    /* 32-bit timeval -> host */
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO) && len == TVSZ) {
        struct timeval *t = (struct timeval *)(void *)buf;
        get_tv(g, t);
        return buf;
    }
    /* ints, linger */
    if (len % 4 == 0) {
        for (k = 0; k < len; k += 4) {
            u32 v = ld32(g + k);
            memcpy(buf + k, &v, 4);
        }
        return buf;
    }
    memcpy(buf, GPTR(g), len);
    return buf;
}

/* returns the guest length */
static int sock_opt_out(int level, int name, ga_t g, const u8 *buf, socklen_t hl, u32 glen) {
    u32 k;
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO) && hl == sizeof(struct timeval) &&
        glen >= TVSZ) {
        const struct timeval *t = (const void *)buf;
        put_tv(g, t->tv_sec, t->tv_usec);
        return TVSZ;
    }
    if (hl > glen) hl = glen;
    if (hl % 4 == 0) {
        for (k = 0; k < hl; k += 4) {
            u32 v;
            memcpy(&v, buf + k, 4);
            st32(g + k, v);
        }
    } else
        memcpy(GPTR(g), buf, hl);
    return (int)hl;
}

/* PPCX_NETWORK (App Settings > Network > Network access): what the app reaches.
     all    everything (default)
     local  this Mac and the devices on its own networks (what its interfaces' netmasks cover, link-local addresses,
            multicast and broadcast): not the Internet, nor what is behind a router or a VPN
     mac    this Mac only (PPCX_NO_NETWORK=1 is its older name)
     none   nothing, programs on this Mac neither
   connect, sendto and sendmsg to any other address fail (ENETUNREACH); with mac and none, so does the connection to
   mDNSResponder (ECONNREFUSED: no DNS lookups go out either). With mac, a bind to the any-address is made a bind to
   loopback (an app's own server - Version Cue's - still works on this Mac, unreachable from others), one to another
   address of this Mac fails (EADDRNOTAVAIL), as every bind does with none. A connection that comes in from where the
   app may not go is closed (accept). Local (Unix) sockets are left alone. The guest's sockaddr bytes are the host's
   (BSD: length and family bytes, then network-order fields). */
/* (a misspelled one blocks) */
int net_level_of(const char *v) {
    return !v || !*v || !strcmp(v, "all") ? 0 : !strcmp(v, "local") ? 1 : !strcmp(v, "mac") ? 2 : 3;
}

int net_level(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("PPCX_NETWORK"), *o = getenv("PPCX_NO_NETWORK");
        static const char *nm[] = {"", "this Mac and its local networks", "this Mac", "nothing"};
        int l = e && *e ? net_level_of(e) : o && *o && strcmp(o, "0") ? 2 : 0;
        if (l) fprintf(stderr, "ppcx: [net] network access is limited to %s for this app (PPCX_NETWORK)\n", nm[l]);
        on = l;
    }
    return on;
}

/* an address by this Mac's interfaces: 0 its own, 1 elsewhere, 4 on one of its local networks */
int net_where(int fam, const u8 *a) {
    static struct ifaddrs *ifs;
    static time_t at;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    struct ifaddrs *i;
    int r = 1, n = fam == AF_INET ? 4 : 16, k;
    if (fam == AF_INET ? (a[0] >> 4) == 14 || (a[0] == 169 && a[1] == 254) || (a[0] & a[1] & a[2] & a[3]) == 255
                       : a[0] == 0xff || (a[0] == 0xfe && (a[1] & 0xc0) == 0x80))
        r = 4;
    pthread_mutex_lock(&mu);
    /* (Wi-Fi changes) */
    if (!ifs || time(0) - at > 5) {
        if (ifs) freeifaddrs(ifs);
        if (getifaddrs(&ifs)) ifs = 0;
        at = time(0);
    }
    for (i = ifs; i; i = i->ifa_next) {
        const u8 *x, *m;
        if (!i->ifa_addr || i->ifa_addr->sa_family != fam) continue;
        x = (const u8 *)i->ifa_addr + (fam == AF_INET ? 4 : 8);
        if (!memcmp(x, a, (size_t)n)) {
            r = 0;
            break;
        }
        /* (its scope in bytes 2 and 3) */
        if (fam == AF_INET6 && x[0] == 0xfe && (x[1] & 0xc0) == 0x80 && !memcmp(x, a, 2) && !memcmp(x + 4, a + 4, 12)) {
            r = 0;
            break;
        }
        if (!i->ifa_netmask || (i->ifa_flags & (IFF_POINTOPOINT | IFF_LOOPBACK))) continue;
        m = (const u8 *)i->ifa_netmask + (fam == AF_INET ? 4 : 8);
        for (k = 0; k < n && !((x[k] ^ a[k]) & m[k]); k++);
        if (k == n && m[0]) r = 4;
    }
    pthread_mutex_unlock(&mu);
    return r;
}

/* 0: this Mac (loopback, its own address), 1: elsewhere, 2: mDNSResponder, 3: the any-address, 4: a local network, 5: a
 * local socket */
static int sa_where(const u8 *p, u32 len) {
    if (!p || len < 2) return 5;
    if (p[1] == AF_UNIX) {
        const char *path = (const char *)p + 2;
        size_t n = len > 2 ? len - 2 : 0;
        if (strnlen(path, n) == n) return 5;
        return strstr(path, "/var/run/mDNSResponder") ? 2 : 5;
    }
    if (p[1] == AF_INET && len >= 8) {
        if (p[4] == 127) return 0;
        if (!p[4] && !p[5] && !p[6] && !p[7]) return 3;
        return net_where(AF_INET, p + 4);
    }
    if (p[1] == AF_INET6 && len >= 24) {
        static const u8 z[16], lo[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        const u8 *a = p + 8;
        if (!memcmp(a, lo, 16)) return 0;
        if (!memcmp(a, z, 16)) return 3;
        /* (v4-mapped) */
        if (!memcmp(a, z, 10) && a[10] == 0xff && a[11] == 0xff)
            return a[12] == 127 ? 0 : (!a[12] && !a[13] && !a[14] && !a[15]) ? 3 : net_where(AF_INET, a + 12);
        return net_where(AF_INET6, a);
    }
    return 5;
}

/* (of the ones that are this Mac's) */
static int sa_loop(const u8 *p) {
    return p[1] == AF_INET ? p[4] == 127 : p[8 + 15] == 1 || p[8 + 12] == 127;
}

static int nonet_out(const void *sa, u32 len, const char *what) { /* 1: refused (errno set) */
    int w, l = net_level();
    if (!l || !sa) return 0;
    w = sa_where((const u8 *)sa, len);
    if (w == 5 || (w == 2 && l == 1)) return 0;
    if (w == 2) {
        TR(1, "[net] %s to mDNSResponder refused\n", what);
        errno = ECONNREFUSED;
        return 1;
    }
    /* (connect to the any-address reaches this Mac) */
    if (l < 3 && (w == 0 || (w == 4 && l == 1) || (w == 3 && !strcmp(what, "connect")))) return 0;
    TR(1, "[net] %s refused (PPCX_NETWORK)\n", what);
    errno = ENETUNREACH;
    return 1;
}

#define IOV_BASE(v, k) ldp((v) + 2 * WSZ * (u32)(k))
#define IOV_LEN(v, k) ((u32)ldl((v) + 2 * WSZ * (u32)(k) + WSZ))

/* control messages of 64-bit programs: header and data on 8-byte places (data at 16, this Mac's at 12); the lengths out
 */
static u32 cmsg64_in(ga_t g, u32 gl, u8 *h) {
    u32 a = 0, o = 0, k, len;
    for (; a + 16 <= gl && (len = ld32(g + a)) >= 16 && a + len <= gl; a += (len + 7) & ~7u) {
        /* Leopard's own libraries (Bonjour's shared connections, launchd's) put the data at 12, without the padding: a
           descriptor there, or no room for any after it */
        u32 v = len >= 16 ? ld32(g + a + 12) : 0, pad = 4;
        if (ld32(g + a + 8) == SCM_RIGHTS && (len < 20 || (v && v != ld32(g + a + 16) && fcntl((int)v, F_GETFD) >= 0)))
            pad = 0;
        u32 w[3] = {len - pad, ld32(g + a + 4), ld32(g + a + 8)};
        memcpy(h + o, w, 12);
        for (k = 12 + pad; k + 4 <= len; k += 4) {
            v = ld32(g + a + k);
            memcpy(h + o + k - pad, &v, 4);
        }
        o += (len - pad + 3) & ~3u;
    }
    return o;
}

static u32 cmsg64_out(ga_t g, u32 gl, const u8 *h, u32 hl) {
    u32 a = 0, o = 0, k;
    u32 w[3];
    for (; o + 12 <= hl && (memcpy(w, h + o, 12), w[0] >= 12) && o + w[0] <= hl && a + w[0] + 4 <= gl;
        o += (w[0] + 3) & ~3u) {
        st32(g + a, w[0] + 4);
        st32(g + a + 4, w[1]);
        st32(g + a + 8, w[2]);
        st32(g + a + 12, 0);
        /* (where Leopard's own libraries look) */
        if (w[2] == SCM_RIGHTS && w[0] >= 16) {
            u32 v;
            memcpy(&v, h + o + 12, 4);
            st32(g + a + 12, v);
        }
        for (k = 12; k + 4 <= w[0]; k += 4) {
            u32 v;
            memcpy(&v, h + o + k, 4);
            st32(g + a + k + 4, v);
        }
        a += (w[0] + 4 + 7) & ~7u;
    }
    return a < gl ? a : gl;
}

/* struct msghdr (28 bytes: name, namelen, iov, iovlen, control, controllen, flags) */
static s64 sock_msg(cpu_t *c, int send) {
    int s = (int)A(0), fl = (int)A(2), n, k;
    ga_t g = ga_of(A(1)), giov, gctl;
    u32 gctll;
    struct msghdr m;
    struct iovec *iov;
    u8 *ctl = 0;
    s64 r;
    memset(&m, 0, sizeof m);
    m.msg_name = ldp(g) ? GPTR(ldp(g)) : 0;
    m.msg_namelen = ld32(g + WSZ);
    if (send && m.msg_name && nonet_out(m.msg_name, m.msg_namelen, "sendmsg")) return -1;
    giov = ldp(g + 2 * WSZ);
    n = (int)ld32(g + 3 * WSZ);
    gctl = ldp(g + 4 * WSZ);
    gctll = ld32(g + 5 * WSZ);
    if (n < 0 || n > 1024) {
        errno = EINVAL;
        return -1;
    }
    iov = calloc((size_t)n + 1, sizeof *iov);
    for (k = 0; k < n; k++) {
        ga_t b = IOV_BASE(giov, k);
        iov[k].iov_base = b ? GPTR(b) : 0;
        iov[k].iov_len = IOV_LEN(giov, k);
    }
    m.msg_iov = iov;
    m.msg_iovlen = n;
    /* control: cmsghdr (len, level, type) and SCM_RIGHTS descriptors are words */
    if (gctl && gctll) {
        ctl = calloc(1, gctll + 64);
        m.msg_control = ctl;
        m.msg_controllen = gctll;
        if (send && WSZ == 8)
            m.msg_controllen = cmsg64_in(gctl, gctll, ctl);
        else if (send) {
            u32 k2;
            for (k2 = 0; k2 + 4 <= gctll; k2 += 4) {
                u32 v = ld32(gctl + k2);
                memcpy(ctl + k2, &v, 4);
            }
        }
    }
    r = send ? sendmsg(s, &m, fl) : recvmsg(s, &m, fl);
    if (!send && r >= 0) {
        if (ldp(g)) st32(g + WSZ, m.msg_namelen);
        if (gctl && WSZ == 8)
            st32(g + 5 * WSZ, cmsg64_out(gctl, gctll, ctl, (u32)m.msg_controllen));
        else if (gctl) {
            u32 k2, l = (u32)m.msg_controllen < gctll ? (u32)m.msg_controllen : gctll;
            for (k2 = 0; k2 + 4 <= l; k2 += 4) {
                u32 v;
                memcpy(&v, ctl + k2, 4);
                st32(gctl + k2, v);
            }
            st32(g + 5 * WSZ, l);
        }
        st32(g + 5 * WSZ + 4, (u32)m.msg_flags);
    }
    free(iov);
    free(ctl);
    return r;
}

/* OAH_NET_DENY=a.b.c.d/n,...: connect() to those IPv4 networks fails at once with
   ENETUNREACH (an app that retries a dead service in a loop: iWeb and configuration.apple.com, which the
   launch script sets) */
static int net_denied(ga_t sa, u32 len) {
    static int n = -1;
    static u32 net[16], mask[16];
    const u8 *p;
    u32 ip;
    int i;
    if (n < 0) {
        const char *e = getenv("OAH_NET_DENY");
        n = 0;
        while (e && *e && n < 16) {
            unsigned a, b, cc, d, bits = 32;
            int k = 0;
            if (sscanf(e, "%u.%u.%u.%u%n", &a, &b, &cc, &d, &k) >= 4) {
                const char *q = e + k;
                if (*q == '/') bits = (unsigned)atoi(q + 1);
                mask[n] = bits >= 32 ? 0xffffffffu : bits ? ~0u << (32 - bits) : 0;
                net[n] = ((a << 24) | (b << 16) | (cc << 8) | d) & mask[n];
                n++;
            }
            e = strchr(e, ',');
            if (e) e++;
        }
    }
    if (!n || len < 8 || !sa || !mem_mapped(sa, 8)) return 0;
    p = (const u8 *)GPTR(sa);
    if (p[1] != 2) return 0; /* AF_INET */
    ip = ((u32)p[4] << 24) | ((u32)p[5] << 16) | ((u32)p[6] << 8) | p[7];
    for (i = 0; i < n; i++)
        if ((ip & mask[i]) == net[i]) {
            TR(1, "[sys] connect to %u.%u.%u.%u denied (OAH_NET_DENY)\n", p[4], p[5], p[6], p[7]);
            return 1;
        }
    return 0;
}

/* Office 2004's ShMem objects (ShMemIntCrit<asid>, ShMemExtCrit<asid>, PT_ShMemRef<asid>) outlive its
   processes: after an Office app was killed the next one found stale state and said "cannot load the
   Microsoft Office shared libraries" (liboah). On the first such open, when no other Office 2004 process
   of this user runs, they are removed. */

static void office_stale(const char *g) {
    static int done;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, (int)getuid()}, n, i, found = 0;
    size_t len = 0;
    struct kinfo_proc *kp;
    const char *pre = getenv("PPCX_SHM_PREFIX");
    char nm[64];
    const char *sfx;
    if (done || (strncmp(g, "ShMemIntCrit", 12) && strncmp(g, "ShMemExtCrit", 12) && strncmp(g, "PT_ShMemRef", 11)))
        return;
    done = 1;
    sfx = !strncmp(g, "PT_ShMemRef", 11) ? g + 11 : g + 12;
    if (sysctl(mib, 4, 0, &len, 0, 0) || !(kp = malloc(len + 4096))) return;
    len += 4096;
    if (sysctl(mib, 4, kp, &len, 0, 0)) {
        free(kp);
        return;
    }
    n = (int)(len / sizeof *kp);
    for (i = 0; i < n && !found; i++) {
        int m2[3] = {CTL_KERN, KERN_PROCARGS2, kp[i].kp_proc.p_pid};
        char buf[8192];
        size_t bl = sizeof buf, k;
        if (kp[i].kp_proc.p_pid == getpid() || sysctl(m2, 3, buf, &bl, 0, 0) || bl < 8) continue;
        buf[bl < sizeof buf ? bl : sizeof buf - 1] = 0;
        /* (a translated process: not a shell or launcher naming the app) */
        if (!strstr(buf + 4, "ppcx") && !strstr(buf + 4, "translate")) continue;
        for (k = 4; k + 22 < bl; k++)
            if (buf[k] == '/' && !memcmp(buf + k, "/Microsoft Office 2004/", 23)) {
                found = 1;
                break;
            }
    }
    free(kp);
    if (found) return;
    snprintf(nm, sizeof nm, "%sShMemIntCrit%s", pre ? pre : "pX", sfx);
    nm[30] = 0;
    sem_unlink(nm);
    snprintf(nm, sizeof nm, "%sShMemExtCrit%s", pre ? pre : "pX", sfx);
    nm[30] = 0;
    sem_unlink(nm);
    snprintf(nm, sizeof nm, "%sPT_ShMemRef%s", pre ? pre : "pX", sfx);
    nm[31] = 0;
    shm_unlink(nm);
    TR(1, "[sys] Office 2004 ShMem objects (%s) cleared: no other Office process\n", sfx);
}

#define LSHUT_MAX 4096
/* sockets the guest listens on (1) and shut down (2, shutdown 134) */
static volatile u8 g_lshut[LSHUT_MAX];

/* The BSD socket calls (n: the system call): addresses, options and messages translated. */
static s64 do_socket(cpu_t *c, int n) {
    u8 ob[256];
    socklen_t sl;
    s64 r;
    switch (n) {
    case 97:
        r = socket((int)A(0), (int)A(1), (int)A(2));
        if (r >= 0 && r < RTSOCK_MAX) g_rtsock[r] = (int)A(0) == PF_ROUTE;
        return r;
    case 98:
    case 409:
        if (net_denied(ga_of(A(1)), A(2))) {
            errno = ENETUNREACH;
            return -1;
        }
        if (A(1) && mem_mapped(A(1), A(2) ? A(2) : 1) && nonet_out(GP(1), A(2), "connect")) return -1;
        return connect((int)A(0), GP(1), (socklen_t)A(2));
    case 104:
        if (net_level() > 1 && A(1) && A(2) <= sizeof ob && mem_mapped(A(1), A(2))) {
            int w = sa_where((const u8 *)GP(1), A(2));
            if (w == 1 || w == 4 || (w != 5 && net_level() == 3) || (!w && !sa_loop((const u8 *)GP(1)))) {
                TR(1, "[net] bind to an outside address refused\n");
                errno = EADDRNOTAVAIL;
                return -1;
            }
            if (w == 3) { /* the any-address: loopback only */
                memcpy(ob, GP(1), A(2));
                if (ob[1] == AF_INET) {
                    ob[4] = 127;
                    ob[7] = 1;
                } else if (ob[1] == AF_INET6) {
                    if (ob[18] == 0xff) {
                        ob[20] = 127;
                        ob[23] = 1;
                    } else
                        ob[23] = 1;
                }
                TR(1, "[net] bind to the any-address made loopback\n");
                return bind((int)A(0), (const struct sockaddr *)ob, (socklen_t)A(2));
            }
        }
        return bind((int)A(0), GP(1), (socklen_t)A(2));
    case 106:
        r = listen((int)A(0), (int)A(1));
        if (!r && (int)A(0) >= 0 && (int)A(0) < LSHUT_MAX) g_lshut[A(0)] = 1; /* listening (1), shut down (2) */
        return r;
    case 30:
    case 404:
    case 31:
    case 32: { /* accept, getpeername, getsockname (s, addr, socklen_t *) */
        sl = A(2) ? (socklen_t)ld32(A(2)) : 0;
        if ((n == 30 || n == 404) && (int)A(0) >= 0 && (int)A(0) < LSHUT_MAX && g_lshut[A(0)] == 2) {
            errno = ECONNABORTED;
            return -1;
        }
        r = n == 31   ? getpeername((int)A(0), GP(1), &sl)
            : n == 32 ? getsockname((int)A(0), GP(1), &sl)
                      : accept((int)A(0), GP(1), A(2) ? &sl : 0);
        if (r >= 0 && (n == 30 || n == 404) && net_level()) {
            struct sockaddr_storage pa;
            socklen_t pl = sizeof pa;
            int w = getpeername((int)r, (struct sockaddr *)&pa, &pl) ? 5 : sa_where((const u8 *)&pa, pl),
                l = net_level();
            if (w == 1 || (w == 4 && l > 1) || (w != 5 && l == 3)) {
                TR(1, "[net] an incoming connection closed (PPCX_NETWORK)\n");
                close((int)r);
                errno = ECONNABORTED;
                return -1;
            }
        }
        if (r >= 0 && A(2)) st32(A(2), (u32)sl);
        return r;
    }
    case 133:
    case 413:
        if (A(4) && mem_mapped(A(4), A(5) ? A(5) : 1) && nonet_out(GP(4), A(5), "sendto")) return -1;
        return sendto((int)A(0), GP(1), A(2), (int)A(3), GP(4), (socklen_t)A(5));
    case 29:
    case 403: {
        sl = A(5) ? (socklen_t)ld32(A(5)) : 0;
        cgs_store_untrack(ga_of(A(1)), ga_of(A(2)));
        r = recvfrom((int)A(0), GP(1), A(2), (int)A(3), GP(4), A(5) ? &sl : 0);
        if (r >= 0 && A(5)) st32(A(5), (u32)sl);
        return r;
    }
    case 28:
    case 402: return sock_msg(c, 1);
    case 27:
    case 401: return sock_msg(c, 0);
    case 105: { /* setsockopt(s, level, name, val, len) */
        u8 b[256];
        void *v = sock_opt_in((int)A(1), (int)A(2), ga_of(A(3)), A(4), b);
        socklen_t l = (int)A(1) == SOL_SOCKET && ((int)A(2) == SO_RCVTIMEO || (int)A(2) == SO_SNDTIMEO) && A(4) == TVSZ
                          ? (socklen_t)sizeof(struct timeval)
                          : (socklen_t)A(4);
        return setsockopt((int)A(0), (int)A(1), (int)A(2), v, l);
    }
    case 118: { /* getsockopt(s, level, name, val, socklen_t *len) */
        u32 gl = A(4) ? ld32(A(4)) : 0;
        sl = sizeof ob;
        memset(ob, 0, sizeof ob);
        r = getsockopt((int)A(0), (int)A(1), (int)A(2), ob, &sl);
        if (r >= 0 && A(3) && A(4)) st32(A(4), (u32)sock_opt_out((int)A(1), (int)A(2), ga_of(A(3)), ob, sl, gl));
        return r;
    }
    /* shutdown: on a listening socket the old kernel ended it - a select
       on it saw it readable, accept failed (MySQL's shutdown wakes its accept
       loop so); today's answers ENOTCONN and the select waits on */
    case 134: {
        int fd = (int)A(0);
        r = shutdown(fd, (int)A(1));
        if (getenv("PPCX_SIGTRACE"))
            fprintf(stderr, "[sig] shutdown %d -> %lld errno %d\n", fd, (long long)r, r < 0 ? errno : 0);
        /* (getsockopt SO_ACCEPTCONN: unsupported) */
        if (r < 0 && errno == ENOTCONN && fd >= 0 && fd < LSHUT_MAX && g_lshut[fd]) {
            g_lshut[fd] = 2;
            return 0;
        }
        return r;
    }
    case 135: {
        int sv[2];
        r = socketpair((int)A(0), (int)A(1), (int)A(2), sv);
        if (!r) {
            st32(A(3), (u32)sv[0]);
            st32(A(3) + 4, (u32)sv[1]);
        }
        return r;
    }
    }
    errno = ENOSYS;
    return -1;
}

/* watchevent / modwatch / waitevent (231, 233, 232): Open Transport's socket notifier, which OT's event thread
   waits in (Internet Explorer: every URL failed with "The attempt to load ... failed", watchevent being
   ENOSYS). The host kernel no longer has them: emulated with poll on the watched sockets and pipes, with
   xnu 10.4/10.5's semantics (bsd/kern/sys_generic.c): struct eventreq { er_type, er_handle, er_data, er_rcnt, er_wcnt,
   er_ecnt, er_eventbits }, ints; a watch is one-shot (waitevent clears its mask), modwatch re-arms it or, with EV_RM,
   removes it; waitevent with a zero timeval polls and returns 1 when nothing is pending, as on a timeout. */
enum {
    EV_RE = 1,
    EV_WR = 2,
    EV_EX = 4,
    EV_RM = 8,
    EV_RCONN = 0x800,
    EV_WCONN = 0x2000,
    EV_OOB = 0x4000,
    EV_FIN = 0x8000,
    EV_RESET = 0x10000
};

static struct evw {
    int fd, mask, conn, sock, nopri;
    u32 data;
} evw[256];

static int evw_n, evw_rr, evw_pipe[2] = {-1, -1};
static pthread_mutex_t evw_mu = PTHREAD_MUTEX_INITIALIZER;

static void evw_wake(void) {
    if (evw_pipe[1] >= 0) {
        char b = 0;
        (void)!write(evw_pipe[1], &b, 1);
    }
}

static struct evw *evw_find(int fd) {
    int k;
    for (k = 0; k < evw_n; k++)
        if (evw[k].fd == fd) return &evw[k];
    return 0;
}

static void evw_drop(struct evw *e) {
    *e = evw[--evw_n];
}

static void evw_close(int fd) { /* a closed descriptor's watch goes with it, as in the kernel */
    struct evw *e;
    if (!evw_n) return;
    pthread_mutex_lock(&evw_mu);
    if ((e = evw_find(fd))) {
        evw_drop(e);
        evw_wake();
    }
    pthread_mutex_unlock(&evw_mu);
}

/* What of the events watched for on e has happened (rv: poll's answer): EV_ bits, with the bytes to read (*rc) and
   to write (*wc). */
static int evw_bits(struct evw *e, short rv, u32 *rc, u32 *wc) {
    int bits = 0, n = 0, lis = 0;
    socklen_t l = sizeof lis;
    char b;
    ssize_t r;
    struct sockaddr_storage sa;
    socklen_t sl = sizeof sa;
    if (!e->sock) { /* a pipe (OT's own wake-up pipe): bytes or end of file */
        if ((e->mask & EV_RE) && (rv & (POLLIN | POLLHUP))) {
            if (!ioctl(e->fd, FIONREAD, &n) && n > 0) *rc = (u32)n;
            bits |= EV_RE | (n > 0 ? 0 : EV_FIN);
        }
        if ((e->mask & EV_WR) && (rv & (POLLOUT | POLLHUP | POLLERR))) {
            bits |= EV_WR | (rv & POLLOUT ? 0 : EV_RESET);
            *wc = PIPE_BUF;
        }
        return bits;
    }
    if ((e->mask & EV_RE) && (rv & (POLLIN | POLLHUP | POLLERR))) {
        if (!getsockopt(e->fd, SOL_SOCKET, SO_ACCEPTCONN, &lis, &l) && lis) {
            bits |= EV_RE | EV_RCONN;
            *rc = 1;
        } else if (!ioctl(e->fd, FIONREAD, &n) && n > 0) {
            bits |= EV_RE;
            *rc = (u32)n;
        } else if ((r = recv(e->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT)) == 0)
            bits |= EV_RE | EV_FIN;
        else if (r > 0) {
            bits |= EV_RE;
            *rc = 1;
        } else if (errno != EAGAIN && errno != EINTR)
            bits |= EV_RE | EV_RESET; /* the error stays for the read */
    }
    /* (POLLPRI only with urgent data there: today's poll also reports it, now and then, for a connection whose
       peer has closed (no urgent data), and OT gave the endpoint T_EXDATA before T_ORDREL - tests/ppc/otq. Such a
       watch stops asking for POLLPRI until it is armed again, so the wait does not spin on it.
       PPCX_NO_OOBCHECK=1: POLLPRI alone, as before.) */
    if ((e->mask & EV_EX) && (rv & POLLPRI)) {
        if (getenv("PPCX_NO_OOBCHECK") || sockatmark(e->fd) == 1 ||
            recv(e->fd, &b, 1, MSG_OOB | MSG_PEEK | MSG_DONTWAIT) > 0)
            bits |= EV_EX | EV_OOB;
        else
            e->nopri = 1;
    }
    if ((e->mask & EV_WR) && (rv & (POLLOUT | POLLHUP | POLLERR))) {
        if (!(rv & POLLOUT) || ((rv & POLLERR) && !e->conn)) { /* a connect that failed */
            if (recv(e->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT) < 0 && errno != EAGAIN)
                bits |= EV_WR | EV_RESET | (e->mask & EV_RE ? EV_RE : 0);
        } else {
            int sz = 0, nw = 0;
            socklen_t ll = sizeof sz;
            if (!e->conn && !getpeername(e->fd, (struct sockaddr *)&sa, &sl)) {
                e->conn = 1;
                bits |= EV_WCONN;
            }
            bits |= EV_WR;
            getsockopt(e->fd, SOL_SOCKET, SO_SNDBUF, &sz, &ll);
            ll = sizeof nw;
            getsockopt(e->fd, SOL_SOCKET, SO_NWRITE, &nw, &ll);
            *wc = sz > nw ? (u32)(sz - nw) : 0;
        }
    }
    return bits;
}

/* watchevent, waitevent, modwatch and delete (num: the system call), which Open Transport uses and today's kernel
   no longer has: answered with poll. */
static s64 do_evwatch(cpu_t *c, int num) {
    ga_t rq = ga_of(A(0));
    int fd = (int)ld32(rq + 4), mask = (int)A(1) & 0xf;
    struct evw *e;
    struct stat st;
    if (evw_pipe[0] < 0) {
        pthread_mutex_lock(&evw_mu);
        if (evw_pipe[0] < 0 && !pipe(evw_pipe)) {
            fcntl(evw_pipe[0], F_SETFL, O_NONBLOCK);
            fcntl(evw_pipe[1], F_SETFL, O_NONBLOCK);
            fcntl(evw_pipe[0], F_SETFD, FD_CLOEXEC);
            fcntl(evw_pipe[1], F_SETFD, FD_CLOEXEC);
        }
        pthread_mutex_unlock(&evw_mu);
    }
    if (num == 231 || num == 233) {
        TR(1, "[sys] %s(fd %d, mask %x)\n", num == 231 ? "watchevent" : "modwatch", fd, (u32)A(1));
        pthread_mutex_lock(&evw_mu);
        e = evw_find(fd);
        if (num == 231) {
            if (ld32(rq) != 1 /* EV_FD */ || fstat(fd, &st) || !(S_ISSOCK(st.st_mode) || S_ISFIFO(st.st_mode))) {
                pthread_mutex_unlock(&evw_mu);
                errno = EINVAL;
                return -1;
            }
            if (!e) {
                struct sockaddr_storage sa;
                socklen_t sl = sizeof sa;
                if (evw_n == (int)(sizeof evw / sizeof *evw)) {
                    pthread_mutex_unlock(&evw_mu);
                    errno = ENOMEM;
                    return -1;
                }
                e = &evw[evw_n++];
                e->fd = fd;
                e->sock = S_ISSOCK(st.st_mode);
                e->conn = e->sock && !getpeername(fd, (struct sockaddr *)&sa, &sl);
            }
            e->data = ld32(rq + 8);
            e->mask = mask;
            e->nopri = 0;
        } else if (!e) {
            pthread_mutex_unlock(&evw_mu);
            errno = EINVAL;
            return -1;
        } else if (A(1) == EV_RM)
            evw_drop(e);
        else {
            e->mask = mask;
            e->nopri = 0;
        }
        pthread_mutex_unlock(&evw_mu);
        evw_wake();
        return 0;
    }
    { /* 232 waitevent(u_req, struct timeval *tv) */
        ga_t tv = ga_of(A(1));
        s64 until = -1;
        struct timeval now;
        if (tv) {
            gettimeofday(&now, 0);
            until =
                (s64)now.tv_sec * 1000 + now.tv_usec / 1000 + (s64)(sreg_t)ldl(tv) * 1000 + (s32)ld32(tv + WSZ) / 1000;
        }
        for (;;) {
            struct pollfd pf[257];
            int idx[257], n = 1, k, r, tmo, seen = 0;
            char d[64];
            pf[0].fd = evw_pipe[0];
            pf[0].events = POLLIN;
            pthread_mutex_lock(&evw_mu);
            for (k = 0; k < evw_n; k++) {
                int i = (evw_rr + k) % evw_n;
                if (!evw[i].mask) continue;
                pf[n].fd = evw[i].fd;
                pf[n].events = (short)((evw[i].mask & EV_RE ? POLLIN : 0) | (evw[i].mask & EV_WR ? POLLOUT : 0) |
                                       (evw[i].mask & EV_EX && !evw[i].nopri ? POLLPRI : 0));
                idx[n++] = evw[i].fd;
            }
            pthread_mutex_unlock(&evw_mu);
            if (until < 0)
                tmo = -1;
            else {
                gettimeofday(&now, 0);
                s64 t = until - ((s64)now.tv_sec * 1000 + now.tv_usec / 1000);
                tmo = t < 0 ? 0 : t > 0x7fffffff ? 0x7fffffff : (int)t;
            }
            r = poll(pf, (nfds_t)n, tmo);
            if (r < 0) return -1;
            while (read(evw_pipe[0], d, sizeof d) > 0);
            pthread_mutex_lock(&evw_mu);
            for (k = 1; k < n; k++) {
                u32 rc = 0, wc = 0;
                int bits;
                if (!pf[k].revents) continue;
                seen = 1;
                if (!(e = evw_find(idx[k])) || !e->mask) continue;
                if (pf[k].revents & POLLNVAL) {
                    evw_drop(e);
                    continue;
                }
                if (!(bits = evw_bits(e, pf[k].revents, &rc, &wc))) continue;
                st32(A(0), 1);
                st32(A(0) + 4, (u32)e->fd);
                st32(A(0) + 8, e->data);
                st32(A(0) + 12, rc);
                st32(A(0) + 16, wc);
                st32(A(0) + 20, 0);
                st32(A(0) + 24, (u32)bits);
                TR(1, "[sys] waitevent -> fd %d bits %x rcnt %u wcnt %u\n", e->fd, bits, rc, wc);
                e->mask = 0;
                evw_rr = (int)(e - evw) + 1;
                pthread_mutex_unlock(&evw_mu);
                return 0;
            }
            pthread_mutex_unlock(&evw_mu);
            if (tmo == 0 && r >= 0 && until >= 0) {
                gettimeofday(&now, 0);
                if ((s64)now.tv_sec * 1000 + now.tv_usec / 1000 >= until) return 1;
            }
            if (seen) usleep(10000); /* ready, but nothing to report yet */
        }
    }
}

void sig_kick(u32 port, int s);
u32 sig_take_kick(u32 port);
u32 sig_pending_for(u32 port);
int sig_direct(u32 port, int s);

/* select's read set: listening sockets shut down (above) are ready */
static int lshut_ready(int nfds, u32 *rs) {
    int fd, n = 0;
    if (!rs) return 0;
    for (fd = 0; fd < nfds && fd < LSHUT_MAX; fd++)
        if (g_lshut[fd] == 2 && (rs[fd / 32] & (1u << (fd % 32)))) n++;
    if (!n) return 0;
    for (fd = 0; fd < nfds; fd++)
        if (!(fd < LSHUT_MAX && g_lshut[fd] == 2)) rs[fd / 32] &= ~(1u << (fd % 32));
    return n;
}

/* kauth_filesec (ACLs) between the guest (big-endian) and this Mac: magic, owner and group GUIDs, entry count,
   flags, then entries of a GUID, flags and rights. GUIDs are bytes; the words are swapped. 0 and 1 are
   KAUTH_FILESEC_NONE and KAUTH_FILESEC_DELETE. */
#define XSEC_MAXACE 128
#define KAUTH_UID_NONE_ 0xffffff9bu /* (owner and group unchanged: -1 would be a chown, EPERM) */

static int xsec_size(u32 n) {
    return 44 + 24 * (int)(n == 0xffffffffu ? 0 : n);
}

/* The guest's kauth_filesec at g as this Mac's (malloc; the caller frees it). *bad: not readable or too large. */
static void *xsec_g2h(ga_t g, int *bad) {
    u32 n, k;
    u8 *h;
    int sz;
    *bad = 0;
    if (g <= 1) return (void *)(uintptr_t)g;
    if (!mem_mapped(g, 44)) {
        *bad = 1;
        return 0;
    }
    n = ld32(g + 36);
    if (n != 0xffffffffu && n > XSEC_MAXACE) {
        *bad = 1;
        return 0;
    }
    sz = xsec_size(n);
    if (!mem_mapped(g, (u32)sz) || !(h = malloc((size_t)sz))) {
        *bad = 1;
        return 0;
    }
    memcpy(h, GPTR(g), (size_t)sz);
    *(u32 *)h = ld32(g);
    *(u32 *)(h + 36) = n;
    *(u32 *)(h + 40) = ld32(g + 40);
    for (k = 0; n != 0xffffffffu && k < n; k++) {
        *(u32 *)(h + 44 + 24 * k + 16) = ld32(g + 44 + 24 * k + 16);
        *(u32 *)(h + 44 + 24 * k + 20) = ld32(g + 44 + 24 * k + 20);
    }
    return h;
}

static void xsec_h2g(ga_t g, const u8 *h, int sz) {
    u32 n = *(const u32 *)(h + 36), k;
    mem_copyout(g, h, (u32)sz);
    st32(g, *(const u32 *)h);
    st32(g + 36, n);
    st32(g + 40, *(const u32 *)(h + 40));
    for (k = 0; n != 0xffffffffu && k < n && 44 + 24 * (int)k + 24 <= sz; k++) {
        st32(g + 44 + 24 * k + 16, *(const u32 *)(h + 44 + 24 * k + 16));
        st32(g + 44 + 24 * k + 20, *(const u32 *)(h + 44 + 24 * k + 20));
    }
}

/* select(nfds, read, write, except, timeval *): fd_sets are arrays of big-endian 32-bit words (bit n%32 of
   word n/32) here as there, so each word is swapped; the timeval is two 32-bit words. (Unimplemented, it
   failed at once, and CFSocket's manager thread spun on it: Keynote hung opening a theme.) */
static s64 do_select(cpu_t *c) {
    int nfds = (int)A(0), k, nw, r;
    ga_t ga[3] = {ga_of(A(1)), ga_of(A(2)), ga_of(A(3))}, tv = ga_of(A(4));
    u32 *hs[3] = {0, 0, 0};
    struct timeval t, *tp = 0;
    if (nfds < 0 || nfds > 65536) {
        errno = EINVAL;
        return -1;
    }
    nw = (nfds + 31) / 32;
    if (nw < (int)(sizeof(fd_set) / 4)) nw = (int)(sizeof(fd_set) / 4);
    for (k = 0; k < 3; k++)
        if (ga[k]) {
            int i;
            hs[k] = calloc((size_t)nw, 4);
            for (i = 0; i < (nfds + 31) / 32; i++) hs[k][i] = ld32(ga[k] + 4 * (u32)i);
        }
    if (tv) {
        get_tv(tv, &t);
        tp = &t;
    }
    /* waited in slices of 200 ms: a guest signal the thread lets through ends the wait with EINTR, as the
       kernel's would (MySQL's shutdown wakes its accept loop with pthread_kill and waited forever), and a
       descriptor closed meanwhile is seen (EBADF). PPCX_SELECT_WHOLE=1: one host select. */
    if (!getenv("PPCX_SELECT_WHOLE") && (!tp || t.tv_sec > 0 || t.tv_usec > 200000)) {
        u32 *sv[3] = {0, 0, 0};
        double left = tp ? t.tv_sec + t.tv_usec / 1e6 : -1;
        for (k = 0; k < 3; k++)
            if (hs[k]) {
                sv[k] = malloc((size_t)nw * 4);
                memcpy(sv[k], hs[k], (size_t)nw * 4);
            }
        for (;;) {
            struct timeval s;
            double sl = left < 0 || left > 0.2 ? 0.2 : left;
            s.tv_sec = (long)sl;
            s.tv_usec = (int)((sl - (long)sl) * 1e6);
            for (k = 0; k < 3; k++)
                if (hs[k]) memcpy(hs[k], sv[k], (size_t)nw * 4);
            if ((r = lshut_ready(nfds, hs[0])) > 0) {
                for (k = 1; k < 3; k++)
                    if (hs[k]) memset(hs[k], 0, (size_t)nw * 4);
                break;
            }
            r = select(nfds, (fd_set *)hs[0], (fd_set *)hs[1], (fd_set *)hs[2], &s);
            if (r != 0) break;
            if (left >= 0 && (left -= sl) <= 0) break;
            if ((sig_pending_for(c->thread_port) & ~sig_get_mask()) || sig_take_kick(c->thread_port)) {
                r = -1;
                errno = EINTR;
                break;
            }
        }
        for (k = 0; k < 3; k++) free(sv[k]);
        if (r == 0)
            for (k = 0; k < 3; k++)
                if (hs[k]) memset(hs[k], 0, (size_t)nw * 4);
    } else
        r = select(nfds, (fd_set *)hs[0], (fd_set *)hs[1], (fd_set *)hs[2], tp);
    for (k = 0; k < 3; k++)
        if (hs[k]) {
            int i;
            if (r >= 0)
                for (i = 0; i < (nfds + 31) / 32; i++) st32(ga[k] + 4 * (u32)i, hs[k][i]);
            free(hs[k]);
        }
    return r;
}

/* mmap: anonymous memory, files (with note_map for libraries) and shared mappings, in guest pages of 4 KB. The
   address, or -1. */
static s64 do_mmap(cpu_t *c) {
    ga_t addr = ga_of(A(0)), len = (ga_t)A(1), got;
    u32 prot = A(2), flags = A(3);
    int fd = (int)A(4);
    s64 off = (s64)A64(5);
    if (WSZ == 8) {
        if ((u64)A(1) >> SPAN_BITS) {
            errno = ENOMEM;
            return -1;
        }
        /* (a hint where nothing of ours can be) */
        if (bad_addr(A(0))) {
            if (flags & MAP_FIXED) {
                errno = ENOMEM;
                return -1;
            }
            addr = 0;
        }
    }
    (void)prot;
    if (!len) {
        /* 10.6's kernel answered an empty file mapping with success and address 0 (no error): CoolType maps
           a font's data fork, empty for a resource-fork font (InDesign CS2's AdobeSanMM), and on EINVAL went
           on with a bad font object (a crash at the first character typed). PPCX_MMAP0_EINVAL=1: EINVAL. */
        if (!(flags & MAP_ANON) && fd >= 0 && !getenv("PPCX_MMAP0_EINVAL")) {
            TR(1, "[sys] mmap of 0 bytes -> 0\n");
            return 0;
        }
        errno = EINVAL;
        return -1;
    }
    if (!(flags & MAP_ANON) && fd >= 0 && (flags & MAP_SHARED)) {
        /* a shared mapping that pread cannot copy (POSIX shared memory): mapped for real, host-page aligned */
        char b;
        struct stat st;
        if (fstat(fd, &st) == 0 && !S_ISREG(st.st_mode) && !S_ISCHR(st.st_mode) && pread(fd, &b, 1, 0) < 0) {
            got = mem_map_fd(addr, len, (int)prot, fd, off, (flags & MAP_FIXED) != 0);
            TR(1, "[sys] mmap(%08llx, %llx, %x, %x, %d shared memory, %llx) -> %08llx\n", (u64)addr, (u64)len, prot,
                flags, fd, (long long)off, (u64)got);
            if (!got) {
                errno = ENOMEM;
                return -1;
            }
            return got;
        }
        /* a shared mapping of a regular file: mapped for real when it can be (host-page-aligned offset, the file
           long enough), so that writes by other processes are seen (ATS's font database generation: fontd
           updates its shared annex file; a copy kept the client re-fetching the whole database on every font
           lookup). Also past the file's end, as the kernel allows: fontd maps its annex files before it
           writes them, and a copy lost every write (the clients read zero glyph advances: text drawn as
           one heap of letters). PPCX_NO_SHAREDFILE=1 copies, as before. */
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && !(off & (s64)(getpagesize() - 1)) &&
            !getenv("PPCX_NO_SHAREDFILE") && (!(flags & MAP_FIXED) || !(addr & (u32)(getpagesize() - 1)))) {
            if ((got = mem_map_fd(addr, len, (int)prot, fd, off, (flags & MAP_FIXED) != 0))) {
                if (g_trace) {
                    char pb[1024] = "";
                    fcntl(fd, F_GETPATH, pb);
                    TR(1, "[sys] mmap(%08llx, %llx, %x, %x, %d %s shared, %llx) -> %08llx\n", (u64)addr, (u64)len, prot,
                        flags, fd, pb, (long long)off, (u64)got);
                }
                return got;
            }
        }
    }
    /* shared anonymous memory (MAP_SHARED|MAP_ANON): a private allocation was copied into a forked child, so a
       parent and child (a server's workers, a fork-based helper) never saw each other's writes. Mapped shared
       for real, host-page aligned. tests/ppc/ipcq. PPCX_NO_SHAREDANON=1: private, as before. */
    if ((flags & MAP_ANON) && (flags & MAP_SHARED) && !getenv("PPCX_NO_SHAREDANON") &&
        (!(flags & MAP_FIXED) || !(addr & (u32)(getpagesize() - 1)))) {
        if ((got = mem_map_fd(addr, len, (int)prot | PROT_READ, -1, 0, (flags & MAP_FIXED) != 0))) {
            TR(1, "[sys] mmap(%08llx, %llx, %x, %x, shared anonymous) -> %08llx\n", (u64)addr, (u64)len, prot, flags,
                (u64)got);
            return got;
        }
    }
    /* a mapping made read-only or inaccessible (a guard region, a read-only file) gets that protection (mem.c),
       and, not placed by the program, whole host pages of its own, so that no read-write neighbour shares them
       (sigq2: an 8 KB read-only mapping) */
    {
        int ro = !(prot & (PROT_WRITE | PROT_EXEC)) && !getenv("PPCX_NO_MPROTECT");
        /* (ppcx64) a big private mapping of a file: the host's own, read as it is touched, not copied at once */
        if (WSZ == 8 && !(flags & (MAP_ANON | MAP_SHARED)) && !(prot & PROT_EXEC) && fd >= 0 && len >= 64u << 20 &&
            !(off & (s64)(getpagesize() - 1)) && (!(flags & MAP_FIXED) || !(addr & (u32)(getpagesize() - 1)))) {
            struct stat st;
            if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
                (got = mem_map_fd(addr, len, (int)prot | MEM_MAP_PRIVATE, fd, off, (flags & MAP_FIXED) != 0)))
                return (s64)got;
        }
        got = mem_alloc(addr, len,
            (flags & MAP_FIXED)              ? 1
            : (prot & PROT_EXEC) && WSZ == 8 ? MEM_LOW
            : ro                             ? MEM_ANYWHERE_HPAGE
                                             : 0);
        if (!got) {
            errno = ENOMEM;
            return -1;
        }
        if (!(flags & MAP_ANON) && fd >= 0) {
            /* (pread takes at most 2 GB) */
            ssize_t n;
            size_t done = 0;
            while ((n = pread(fd, (u8 *)GPTR(got) + done, len - done < 1u << 30 ? len - done : 1u << 30,
                        off + (s64)done)) > 0 &&
                   (done += (size_t)n) < len);
            if (n < 0) {
                int e = errno;
                mem_free(got, len);
                errno = e;
                return -1;
            }
            if (prot & 4) note_map(ga_of(got), (ga_t)len, (u32)off, fd);
            if ((flags & MAP_SHARED) && (prot & PROT_WRITE))
                TR(1, "[sys] mmap: shared writable file mapping copied (writes are not written back)\n");
        }
        if (ro) mem_protect(got, len, (int)prot);
        /* (at a place it asked for) */
        if (WSZ == 8 && (prot & PROT_EXEC) && ga_of(got) >> 32) mem_code_high(ga_of(got), len);
    }
    if (g_trace) {
        char pb[1024] = "";
        if (fd >= 0 && !(flags & MAP_ANON)) fcntl(fd, F_GETPATH, pb);
        TR(1, "[sys] mmap(%08llx, %llx, %x, %x, %d %s, %llx) -> %08llx\n", (u64)addr, (u64)len, prot, flags, fd, pb,
            (long long)off, (u64)got);
    }
    return got;
}

/* kevent (32-bit struct kevent, 20 bytes) and kevent64 (48 bytes), big-endian. Mach port filters
   cannot reach a guest port: they are refused (EINVAL in the event's data, EV_ERROR) */
static s64 do_kevent(cpu_t *c, int is64) {
    int kq = (int)A(0), nch = (int)A(2), nev = (int)A(4), k, n;
    ga_t ch = ga_of(A(1)), ev = ga_of(A(3)), tsp = is64 ? ga_of(A(6)) : ga_of(A(5));
    u32 sz = is64 ? 48 : WSZ == 8 ? 32 : 20;
    struct kevent64_s *hc, *he;
    struct timespec ts, *tp = 0;
    if (nch < 0 || nev < 0 || nch > 4096 || nev > 4096) {
        errno = EINVAL;
        return -1;
    }
    hc = calloc((size_t)nch + 1, sizeof *hc);
    he = calloc((size_t)nev + 1, sizeof *he);
    for (k = 0; k < nch; k++) {
        ga_t a = ch + sz * (u32)k;
        if (is64) {
            hc[k].ident = ld64(a);
            hc[k].filter = (int16_t)ld16(a + 8);
            hc[k].flags = ld16(a + 10);
            hc[k].fflags = ld32(a + 12);
            hc[k].data = (s64)ld64(a + 16);
            hc[k].udata = ld64(a + 24);
        } else {
            hc[k].ident = ldl(a);
            a += WSZ;
            hc[k].filter = (int16_t)ld16(a);
            hc[k].flags = ld16(a + 2);
            hc[k].fflags = ld32(a + 4);
            hc[k].data = (sreg_t)ldl(a + 8);
            hc[k].udata = ldl(a + 8 + WSZ);
        }
        /* (no MACH_RCV_MSG: a received message would need converting) */
        if (hc[k].filter == EVFILT_MACHPORT) hc[k].fflags &= ~0x00000004u;
        /* flags 10.6 did not have: 0x100 is EV_UDATA_SPECIFIC today, and 10.6's libdispatch sets it in its
           manager wake-up (an EVFILT_USER trigger), which then matched no knote (ENOENT): the manager never
           woke, no dispatch source was registered, and a daemon serving its Mach ports through dispatch
           (fontworker, fontd) never received a message */
        hc[k].flags &= 0xf0ffu;
        TR(1, "[kevent] change: ident %#llx filter %d flags %#x fflags %#x data %lld\n",
            (unsigned long long)hc[k].ident, hc[k].filter, hc[k].flags, hc[k].fflags, (long long)hc[k].data);
    }
    if (tsp) {
        ts.tv_sec = (sreg_t)ldl(tsp);
        ts.tv_nsec = (sreg_t)ldl(tsp + WSZ);
        tp = &ts;
    }
    { /* Mach port filters: pass the others; report the refused ones as errors */
        int m = 0, bad = 0;
        struct kevent64_s *pc = calloc((size_t)nch + 1, sizeof *pc);
        for (k = 0; k < nch; k++) pc[m++] = hc[k];
        if (bad) tp = &ts, ts.tv_sec = 0, ts.tv_nsec = 0;
        n = kevent64(kq, pc, m, he + bad, nev - bad, 0, tp);
        if (g_trace) {
            int q;
            for (q = 0; q < n; q++)
                TR(1, "[kevent] event: ident %#llx filter %d flags %#x fflags %#x data %lld\n",
                    (unsigned long long)he[bad + q].ident, he[bad + q].filter, he[bad + q].flags, he[bad + q].fflags,
                    (long long)he[bad + q].data);
        }
        free(pc);
        if (n >= 0)
            n += bad;
        else if (bad)
            n = bad;
    }
    for (k = 0; k < n; k++) {
        ga_t a = ev + sz * (u32)k;
        if (is64) {
            st64(a, he[k].ident);
            st16(a + 8, (u16)he[k].filter);
            st16(a + 10, he[k].flags);
            st32(a + 12, he[k].fflags);
            st64(a + 16, (u64)he[k].data);
            st64(a + 24, he[k].udata);
            st64(a + 32, he[k].ext[0]);
            st64(a + 40, he[k].ext[1]);
        } else {
            stl(a, (reg_t)he[k].ident);
            a += WSZ;
            st16(a, (u16)he[k].filter);
            st16(a + 2, he[k].flags);
            st32(a + 4, he[k].fflags);
            stl(a + 8, (reg_t)he[k].data);
            stl(a + 8 + WSZ, (reg_t)he[k].udata);
        }
    }
    free(hc);
    free(he);
    return n;
}

/* "/" is the sealed read-only system volume, but what is written goes to the Data volume behind it: the
   startup disk is writable as 10.6 understood it. CarbonCore took it for a locked
   volume: FSpExchangeFiles gave wPrErr (-44) and Word could not save its Normal template at quit. The guest's
   own system files (the root's /System) stay on a read-only volume, as fontd expects. PPCX_ROOT_LOCKED=1: as is. */
static void fix_rdonly(struct statfs *f, const char *hpath) {
    size_t rl = strlen(g_root);
    if (getenv("PPCX_ROOT_LOCKED")) return;
    if ((f->f_flags & MNT_RDONLY) && !strcmp(f->f_mntonname, "/") && !access("/System/Volumes/Data", F_OK))
        f->f_flags &= ~(u32)MNT_RDONLY;
    if (hpath && rl && !strncmp(hpath, g_root, rl) && !strncmp(hpath + rl, "/System/", 8)) f->f_flags |= MNT_RDONLY;
}

/* statfs/fstatfs of a file on the startup disk name the Data volume (/System/Volumes/Data), which is mounted
   nobrowse; CarbonCore made that its bDoNotDisplay, and the open panels' sidebar (LSSharedFileList's
   volumes) left the startup disk out - Go to Folder then went nowhere. (The File Manager's volume list by index
   is bridge.c's, from the browsable mounts of this Mac: no separate "Data" volume there.) */
static void fix_browse(struct statfs *f) {
    if (!getenv("PPCX_ROOT_LOCKED") && (f->f_flags & MNT_DONTBROWSE) && !strcmp(f->f_mntonname, "/System/Volumes/Data"))
        f->f_flags &= ~(u32)MNT_DONTBROWSE;
}

/* The startup disk as one volume, as 10.6 saw it: every file's st_dev is the Data volume's, so CarbonCore
   took the Data mount ("Data", at /System/Volumes/Data) for the startup disk, while the volume list
   (bridge.c) calls it "Macintosh HD" at "/": a volume's name found nothing ("Macintosh HD:" nsvErr, Go to
   Folder in the open panels went nowhere). The Data mount is "/" here and "/" has its fsid; getfsstat
   gives one of them. PPCX_NO_ROOTMERGE: as is. */
static int g_datafsid_ok;
static fsid_t g_datafsid;

static int root_merge_on(void) {
    static int on = -1;
    if (on < 0) {
        struct statfs d;
        on = !getenv("PPCX_NO_ROOTMERGE") && !statfs("/System/Volumes/Data", &d) &&
             !strcmp(d.f_mntonname, "/System/Volumes/Data");
        if (on) {
            g_datafsid = d.f_fsid;
            g_datafsid_ok = 1;
        }
    }
    return on;
}

/* /home -> /System/Volumes/Data/home becomes a self-loop once root_merge merges /System/Volumes/Data into /,
   causing Tiger CarbonCore's FSResolveAliasFile to recurse until stack overflow when switching to Macintosh HD. */
static int is_data_self_link(const char *hp) {
    char t[PATH_MAX];
    ssize_t n;
    if (!hp || hp[0] != '/' || !root_merge_on()) return 0;
    n = readlink(hp, t, sizeof t - 1);
    if (n <= 20) return 0;
    t[n] = 0;
    return !strncmp(t, "/System/Volumes/Data/", 21) && !strcmp(t + 20, hp);
}

static void root_merge(struct statfs *f) {
    if (!root_merge_on()) return;
    if (!strcmp(f->f_mntonname, "/System/Volumes/Data")) {
        snprintf(f->f_mntonname, sizeof f->f_mntonname, "/");
        f->f_flags &= ~(u32)MNT_DONTBROWSE;
    } else if (!strcmp(f->f_mntonname, "/") && g_datafsid_ok) {
        f->f_fsid = g_datafsid;
        f->f_flags &= ~(u32)MNT_RDONLY;
    }
}

/* macOS's own hidden volumes ("VM", "Preboot", ...) are left out of getfsstat. 10.4's programs listed them as disks;
   Adobe CS4's Setup asks every mounted volume for its name, FSGetVolumeInfo (bridge.c) has none for these, and it
   gave up its list of drives and stayed at "Preparing to Install...". PPCX_OWNMOUNTS=1: listed (10.4: never). */
static int macos_own_mount(const struct statfs *f) {
    return (f->f_flags & MNT_DONTBROWSE) && !strncmp(f->f_mntonname, "/System/", 8) &&
           (guest_tiger() || !getenv("PPCX_OWNMOUNTS"));
}

/* APFS (the startup disk) as HFS+, the only kind of startup disk 10.6 knew: Adobe CS2's installer offers only
   volumes whose type is "hfs" (its Install plugin's isVolumeTargetable), so the startup disk was not offered - only
   another HFS+ disk was ("Macintosh HD 2"), and its component list then drew nothing. liboah did the same
   (oah_statfs_apfs). PPCX_NO_APFS_HFS=1: as is. */
static const char *fstype_10_6(const struct statfs *f, u32 *type) {
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_APFS_HFS") ? 1 : 0;
    *type = f->f_type;
    /* (17: hfs's type number) */
    if (!off && !strcmp(f->f_fstypename, "apfs")) {
        *type = 17;
        return "hfs";
    }
    /* 10.4 didn't know exFAT: its disks were missing in Mac OS 9 */
    if (!off && guest_tiger() && !strcmp(f->f_fstypename, "exfat")) return "msdos";
    return f->f_fstypename;
}

/* struct statfs64 (the 64-bit-inode statfs, 2168 bytes), big-endian; paths are guest paths */
static void put_statfs64(ga_t a, const struct statfs *f) {
    memset(GPTR(a), 0, 2168);
    st32(a, f->f_bsize);
    st32(a + 4, (u32)f->f_iosize);
    st64(a + 8, f->f_blocks);
    st64(a + 16, f->f_bfree);
    st64(a + 24, f->f_bavail);
    st64(a + 32, f->f_files);
    st64(a + 40, f->f_ffree);
    st32(a + 48, (u32)f->f_fsid.val[0]);
    st32(a + 52, (u32)f->f_fsid.val[1]);
    {
        u32 ty;
        const char *tn = fstype_10_6(f, &ty);
        char nb[16] = {0};
        strncpy(nb, tn, 15);
        st32(a + 56, f->f_owner);
        st32(a + 60, ty);
        st32(a + 64, f->f_flags);
        st32(a + 68, f->f_fssubtype);
        memcpy(GPTR(a + 72), nb, 16);
    }
    memcpy(GPTR(a + 88), f->f_mntonname, 1024);
    memcpy(GPTR(a + 1112), f->f_mntfromname, 1024);
}

/* the old struct statfs (157 statfs, 158 fstatfs: 272 bytes, 32-bit counts, 15- and 90-byte names), which
   10.6 still served to 32-bit code built before 10.5: SimCity 4 looks at its disc's volume with fstatfs.
   Block counts too big for 32 bits are given in larger blocks, as the kernel did. */
#define STATFS_SIZE (WSZ == 8 ? 336u : 272u)

/* Writes f as the guest's old struct statfs at a. */
static void put_statfs32(ga_t a, const struct statfs *f) {
    u64 bs = f->f_bsize, bl = f->f_blocks, bf = f->f_bfree, ba = f->f_bavail;
    while (bl > 0x7fffffffull && bs < 0x40000000ull) {
        bs <<= 1;
        bl >>= 1;
        bf >>= 1;
        ba >>= 1;
    }
    memset(GPTR(a), 0, STATFS_SIZE);
#ifdef PPCX64
    /* (longs of 64 bits: 336 bytes) */
    {
        u32 ty;
        const char *tn = fstype_10_6(f, &ty);
        char nb[15] = {0};
        strncpy(nb, tn, 14);
        st64(a + 8, f->f_bsize);
        st64(a + 16, (u64)f->f_iosize);
        st64(a + 24, f->f_blocks);
        st64(a + 32, f->f_bfree);
        st64(a + 40, f->f_bavail);
        st64(a + 48, f->f_files);
        st64(a + 56, f->f_ffree);
        st32(a + 64, (u32)f->f_fsid.val[0]);
        st32(a + 68, (u32)f->f_fsid.val[1]);
        st32(a + 72, f->f_owner);
        st16(a + 78, (u16)ty);
        st64(a + 80, f->f_flags);
        memcpy(GPTR(a + 104), nb, 14);
        memcpy(GPTR(a + 119), f->f_mntonname, 89);
        memcpy(GPTR(a + 209), f->f_mntfromname, 89);
    }
    return;
#endif
    st32(a + 4, (u32)bs);
    st32(a + 8, (u32)f->f_iosize);
    st32(a + 12, (u32)bl);
    st32(a + 16, (u32)bf);
    st32(a + 20, (u32)ba);
    st32(a + 24, (u32)(f->f_files > 0x7fffffffull ? 0x7fffffffull : f->f_files));
    st32(a + 28, (u32)(f->f_ffree > 0x7fffffffull ? 0x7fffffffull : f->f_ffree));
    st32(a + 32, (u32)f->f_fsid.val[0]);
    st32(a + 36, (u32)f->f_fsid.val[1]);
    st32(a + 40, f->f_owner);
    {
        u32 ty;
        const char *tn = fstype_10_6(f, &ty);
        char nb[15] = {0};
        strncpy(nb, tn, 14);
        st16(a + 46, (u16)ty);
        st32(a + 48, f->f_flags);
        memcpy(GPTR(a + 60), nb, 14);
    }
    memcpy(GPTR(a + 75), f->f_mntonname, 89);
    memcpy(GPTR(a + 165), f->f_mntfromname, 89);
}

static int do_getdirentries64(cpu_t *c, s64 *res) {
    /* the host's own getdirentries64: its struct dirent (ino64) is the guest's, in the other byte order:
       d_ino u64, d_seekoff u64, d_reclen u16, d_namlen u16, d_type u8, name */
    int fd = (int)A(0);
    ga_t buf = ga_of(A(1));
    u32 size = A(2);
    ga_t posp = ga_of(A(3));
    u32 off = 0;
    s64 base = 0;
    long n;
    u8 *tmp;
    {
        extern int attr_getdirentries64_sorted(int, ga_t, u32, ga_t, s64 *);
        int r = attr_getdirentries64_sorted(fd, buf, size, posp, res);
        if (r <= 0) return r;
    }
    tmp = malloc(size ? size : 1);
    if (!tmp) {
        errno = ENOMEM;
        return -1;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    n = syscall(344, fd, tmp, (size_t)size, &base);
#pragma clang diagnostic pop
    if (n < 0) {
        free(tmp);
        return -1;
    }
    while (off + 21 <= (u32)n) {
        u8 *e = tmp + off;
        u16 rl, nl;
        u64 ino, so;
        memcpy(&ino, e, 8);
        memcpy(&so, e + 8, 8);
        memcpy(&rl, e + 16, 2);
        memcpy(&nl, e + 18, 2);
        if (!rl || off + rl > (u32)n) break;
        mem_copyout(buf + off, e, rl);
        st64(buf + off, ino);
        st64(buf + off + 8, so);
        st16(buf + off + 16, rl);
        st16(buf + off + 18, nl);
        off += rl;
    }
    free(tmp);
    if (posp) st64(posp, (u64)base);
    *res = n;
    return 0;
}

/* getdirentries (196): the old struct dirent (u32 d_ino, u16 d_reclen, u8 d_type, u8 d_namlen, the name and
   its NUL, the record a multiple of 4), as 32-bit code built before 10.5 reads directories (SimCity 4).
   Entries come from getdirentries64 above (HFS+ order); the old records are smaller, so all of them fit. */
static int do_getdirentries32(cpu_t *c, s64 *res) {
    int fd = (int)A(0);
    ga_t buf = ga_of(A(1));
    u32 size = A(2);
    ga_t basep = ga_of(A(3));
    u32 off = 0, k = 0, n;
    extern int attr_getdirentries64_sorted(int, ga_t, u32, ga_t, s64 *);
    u32 m = guest_scratch_mark(), tmp, pos;
    s64 r = 0, base = 0;
    u8 *h = 0;
    int how;
    if (size > 65536) size = 65536; /* (what the scratch memory has room for; the program asks again) */
    pos = guest_scratch(8);
    tmp = guest_scratch(size ? size : 4);
    if (!pos || !tmp) {
        guest_scratch_release(m);
        errno = ENOMEM;
        return -1;
    }
    how = attr_getdirentries64_sorted(fd, tmp, size, pos, &r);
    if (how < 0) {
        guest_scratch_release(m);
        return -1;
    }
    if (!how)
        base = (s64)ld64(pos);
    else { /* not sorted here: the host's own order */
        if (!(h = malloc(size ? size : 1))) {
            guest_scratch_release(m);
            errno = ENOMEM;
            return -1;
        }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        r = syscall(344, fd, h, (size_t)size, &base);
#pragma clang diagnostic pop
        if (r < 0) {
            int e = errno;
            free(h);
            guest_scratch_release(m);
            errno = e;
            return -1;
        }
    }
    n = (u32)r;
    while (k + 21 <= n) {
        u64 ino;
        u16 rl, nl;
        u8 ty;
        const u8 *nm;
        if (h) {
            memcpy(&ino, h + k, 8);
            memcpy(&rl, h + k + 16, 2);
            memcpy(&nl, h + k + 18, 2);
            ty = h[k + 20];
            nm = h + k + 21;
        } else {
            ino = ((u64)ld32(tmp + k) << 32) | ld32(tmp + k + 4);
            rl = (u16)(ld32(tmp + k + 16) >> 16);
            nl = (u16)ld32(tmp + k + 16);
            ty = ld8(tmp + k + 20);
            nm = (const u8 *)GPTR(tmp + k + 21);
        }
        if (!rl) break;
        {
            u32 orl = (8u + nl + 1u + 3u) & ~3u;
            if (nl > 255 || off + orl > size) break;
            memset(GPTR(buf + off), 0, orl);
            st32(buf + off, (u32)ino);
            st16(buf + off + 4, (u16)orl);
            st8(buf + off + 6, ty);
            st8(buf + off + 7, (u8)nl);
            memmove(GPTR(buf + off + 8), nm, nl);
            off += orl;
        }
        k += rl;
    }
    if (basep) stl(basep, (reg_t)base); /* (where this part began: seekdir goes back there) */
    free(h);
    guest_scratch_release(m);
    *res = off;
    return 0;
}

void gm_idle(void);
static void sys_call_x(cpu_t *c);
/* PPCX_SYSERR=1: each failed BSD call (number, errno, the first arguments, the caller) to stderr */

/* ---- system calls found missing by comparing the switch below with 10.6's syscall.h (tests/ppc/sysq2) ---- */
extern char g_exe_path[];

/* proc_info (libproc: proc_pidpath, proc_name, proc_listpids, proc_pidinfo): unimplemented, so libproc
   answered nothing. The calls programs use: the process list, a process's BSD and task information, and its
   path. The structures have fixed-width fields on both sides (numbers swapped). This process is shown as the
   guest program (its path and name), not as ppcx. */
static int proc_self_name(char *n, size_t sz) {
    const char *b = strrchr(g_exe_path, '/');
    if (!g_exe_path[0]) return 0;
    snprintf(n, sz, "%s", b ? b + 1 : g_exe_path);
    return 1;
}

/* proc_info: lists of processes, and what is known of one, swapped for the guest. */
static s64 do_proc_info(cpu_t *c) {
    int call = (int)A(0), pid = (int)A(1);
    u32 flavor = A(2);
    ga_t buf = AS(5);
    int size = (int)AS(6);
    u64 arg = A64(3);
    if (size < 0 || (buf && size && !mem_mapped(buf, (u32)size))) {
        errno = EFAULT;
        return -1;
    }
    if (call == 1) { /* LISTPIDS(type, typeinfo, buffer, size) */
        int n, k, *v = size > 0 ? malloc((size_t)size) : NULL;
        n = proc_listpids((uint32_t)pid, flavor, v, buf ? size : 0);
        if (n > 0 && buf && v)
            for (k = 0; k < n / 4; k++) st32(buf + 4 * (u32)k, (u32)v[k]);
        free(v);
        return n;
    }
    /* (fd, kernel message buffer, control: not offered) */
    if (call != 2) {
        errno = ENOTSUP;
        return -1;
    }
    (void)arg;
    if (flavor == PROC_PIDPATHINFO) {
        char path[PROC_PIDPATHINFO_MAXSIZE];
        int r;
        if (pid == getpid() && g_exe_path[0]) {
            snprintf(path, sizeof path, "%s", g_exe_path);
            r = (int)strlen(path);
        } else if ((r = proc_pidpath(pid, path, sizeof path)) <= 0)
            return -1;
        if (!buf || size <= 0) {
            errno = ENOMEM;
            return -1;
        }
        snprintf((char *)GPTR(buf), (size_t)size, "%s", path);
        return 0;
    }
    if (flavor == PROC_PIDTBSDINFO) {
        struct proc_bsdinfo b;
        int r, k;
        u32 *w = (u32 *)&b;
        int leo = guest_leopard(), gsz = !leo ? (int)sizeof b : WSZ == 8 ? 144 : 128;
        if (size < gsz) {
            errno = ENOMEM;
            return -1;
        }
        if ((r = proc_pidinfo(pid, PROC_PIDTBSDINFO, arg, &b, sizeof b)) <= 0) return r ? r : -1;
        if (pid == getpid()) {
            proc_self_name(b.pbi_comm, sizeof b.pbi_comm);
            proc_self_name(b.pbi_name, sizeof b.pbi_name);
        }
        if (leo) { /* 10.5: no rfu_1, comm[17], name[33], and struct timeval start before nice */
            ga_t t = buf + (WSZ == 8 ? 120 : 116);
            memset(GPTR(buf), 0, (size_t)gsz);
            for (k = 0; k < 11; k++) st32(buf + 4 * (u32)k, w[k]);
            memcpy(GPTR(buf + 44), b.pbi_comm, sizeof b.pbi_comm);
            memcpy(GPTR(buf + 61), b.pbi_name, sizeof b.pbi_name);
            for (k = 0; k < 5; k++) st32(buf + 96 + 4 * (u32)k, ((u32 *)&b.pbi_nfiles)[k]);
            stl(t, (reg_t)b.pbi_start_tvsec);
            st32(t + WSZ, (u32)b.pbi_start_tvusec);
            st32(t + 2 * WSZ, (u32)b.pbi_nice);
            return gsz;
        }
        memcpy(GPTR(buf), &b, sizeof b);
        for (k = 0; k < 12; k++) st32(buf + 4 * (u32)k, w[k]); /* flags .. rfu_1 */
        /* nfiles .. nice (after comm[16], name[32]) */
        for (k = 0; k < 6; k++) st32(buf + 96 + 4 * (u32)k, ((u32 *)&b.pbi_nfiles)[k]);
        /* (136 bytes in all) */
        st64(buf + 120, b.pbi_start_tvsec);
        st64(buf + 128, b.pbi_start_tvusec);
        return (s64)sizeof b;
    }
    if (flavor == PROC_PIDTASKINFO) {
        struct proc_taskinfo t;
        int r, k;
        if (size < (int)sizeof t) {
            errno = ENOMEM;
            return -1;
        }
        if ((r = proc_pidinfo(pid, PROC_PIDTASKINFO, arg, &t, sizeof t)) <= 0) return r ? r : -1;
        for (k = 0; k < 6; k++) st64(buf + 8 * (u32)k, ((u64 *)&t)[k]);
        for (k = 0; k < 12; k++) st32(buf + 48 + 4 * (u32)k, ((u32 *)&t.pti_policy)[k]);
        return (s64)sizeof t;
    }
    errno = ENOTSUP;
    return -1;
}

/* sendfile(fd, s, offset, off_t *len, struct sf_hdtr *hdtr, flags): unimplemented (servers: Apache,
   lighttpd). The headers and trailers are 32-bit iovec arrays. */
static s64 do_sendfile(cpu_t *c) {
    int fd = (int)A(0), sk = (int)A(1), r, k;
    off_t off = (off_t)A64(2), len = 0;
    ga_t lp = AS(4), hp = AS(5);
    struct sf_hdtr h, *hh = NULL;
    struct iovec hv[16], tv[16];
    if (lp && mem_mapped(lp, 8)) len = (off_t)((u64)ld32(lp) << 32 | ld32(lp + 4));
    if (hp && mem_mapped(hp, 4 * WSZ)) {
        ga_t hb = ldp(hp);
        u32 hc = ld32(hp + WSZ);
        ga_t tb = ldp(hp + 2 * WSZ);
        u32 tc = ld32(hp + 3 * WSZ);
        if (hc > 16 || tc > 16) {
            errno = EINVAL;
            return -1;
        }
        for (k = 0; k < (int)hc; k++) {
            ga_t b = IOV_BASE(hb, k), l = IOV_LEN(hb, k);
            if (!mem_mapped(b, l ? l : 1)) {
                errno = EFAULT;
                return -1;
            }
            hv[k].iov_base = GPTR(b);
            hv[k].iov_len = l;
        }
        for (k = 0; k < (int)tc; k++) {
            ga_t b = IOV_BASE(tb, k), l = IOV_LEN(tb, k);
            if (!mem_mapped(b, l ? l : 1)) {
                errno = EFAULT;
                return -1;
            }
            tv[k].iov_base = GPTR(b);
            tv[k].iov_len = l;
        }
        h.headers = hc ? hv : NULL;
        h.hdr_cnt = (int)hc;
        h.trailers = tc ? tv : NULL;
        h.trl_cnt = (int)tc;
        hh = &h;
    }
    r = sendfile(fd, sk, off, lp ? &len : NULL, hh, (int)AS(6));
    if (lp && mem_mapped(lp, 8)) {
        st32(lp, (u32)((u64)len >> 32));
        st32(lp + 4, (u32)len);
    }
    return r;
}

/* waitid(idtype, id, siginfo_t *, options): unimplemented. The 32-bit siginfo: signo errno code pid uid status,
   then the address, value and band words. (10.6's own kernel left si_code 0 and si_pid wrong here; this gives
   the values POSIX describes.) */
static s64 do_waitid(cpu_t *c) {
    siginfo_t si;
    int r;
    ga_t g = ga_of(A(2));
    memset(&si, 0, sizeof si);
    r = waitid((idtype_t)A(0), (id_t)A(1), &si, (int)A(3));
    if (r == 0 && g && mem_mapped(g, WSZ == 8 ? 104 : 64)) {
        memset(GPTR(g), 0, WSZ == 8 ? 104 : 64);
        st32(g, (u32)si.si_signo);
        st32(g + 4, (u32)si.si_errno);
        st32(g + 8, (u32)si.si_code);
        st32(g + 12, (u32)si.si_pid);
        st32(g + 16, (u32)si.si_uid);
        st32(g + 20, (u32)si.si_status);
    }
    return r;
}

/* a BSD call that the kernel answered EFAULT while host pages are closed for guard pages beside open guest pages
   (mem.c): those host pages are opened and the call is made again (the kernel cannot reach them; 10.6's could) */
static void sys_call_x(cpu_t *c);

static void sys_call_g(cpu_t *c) {
    int mem_guard_any(void), mem_guard_open_all(void);
    u32 pc0 = c->pc;
    reg_t g[8];
    int k;
    if (!mem_guard_any()) {
        sys_call_x(c);
        return;
    }
    for (k = 0; k < 8; k++) g[k] = c->gpr[3 + k];
    {
        ga_t g0 = ga_of(c->gpr[0]);
        sys_call_x(c);
        if ((s32)g0 >= 0 && c->pc == pc0 + 4 && c->gpr[3] == EFAULT && mem_guard_open_all()) {
            for (k = 0; k < 8; k++) c->gpr[3 + k] = g[k];
            c->gpr[0] = g0;
            c->pc = pc0;
            TR(1, "[sys] %d: EFAULT with guard host pages closed; opened, again\n", (int)(s32)g0);
            sys_call_x(c);
        }
    }
}

static void sys_call_g2(cpu_t *c) {
    c->insc++;
    sys_call_g(c);
    c->insc--;
}

/* A system call of the guest (sc): with PPCX_SYSERR=1 each one that fails is logged with who called. */
void sys_call(cpu_t *c) {
    static int on = -1;
    u32 pc0;
    ga_t a0, a1;
    u32 a2, lr;
    s32 num;
    if (on < 0) on = getenv("PPCX_SYSERR") ? 1 : 0;
    if (!on) {
        sys_call_g2(c);
        return;
    }
    pc0 = c->pc;
    num = (s32)c->gpr[0];
    a0 = ga_of(c->gpr[3]);
    a1 = ga_of(c->gpr[4]);
    a2 = c->gpr[5];
    lr = c->lr;
    sys_call_g2(c);
    if (num >= 0 && c->pc == pc0 + 4 && num != 0x7ff1 && num != 0x7ff2) {
        /* (a path: other bytes as \xHH) */
        char p[400] = "";
        if (num == 0 ? 0 : (a0 >= 0x1000 && mem_mapped(a0, 1))) {
            int k, o = 0;
            for (k = 0; k < 160 && o < 390 && mem_mapped(a0 + k, 1) && ld8(a0 + k); k++) {
                u8 b = ld8(a0 + k);
                if (b >= 32 && b < 127)
                    p[o++] = (char)b;
                else
                    o += snprintf(p + o, sizeof p - o, "\\x%02x", b);
            }
            p[o] = 0;
            if (k == 160) snprintf(p + o, sizeof p - o, "...");
        }
        if ((num == 98 || num == 104) && a1 && mem_mapped(a1, 16)) { /* connect, bind: the address */
            int k;
            for (k = 0; k < 16 && k * 3 < 90; k++) snprintf(p + k * 3, 4, "%02x ", ld8(a1 + (u32)k));
        }
        {
            char w[96];
            const char *guest_where(u32, char *, int);
            fprintf(stderr, "[syserr] %d -> errno %llu (%08llx %08llx %08x) lr %08x %s %s\n", num, (u64)c->gpr[3],
                (u64)a0, (u64)a1, a2, lr, guest_where(lr, w, sizeof w), p);
        }
    }
}

/* a file's data and resource fork and its other attributes over another file's, which keeps its name and file ID */
static int copy_contents(const char *from, const char *to) {
    removexattr(to, "com.apple.ResourceFork", XATTR_NOFOLLOW);
    return copyfile(from, to, NULL, COPYFILE_DATA | COPYFILE_XATTR);
}

/* A descriptor was closed or replaced: what was noted about it (routing socket, listening socket, stand-in for
   /dev/fsevents, watchevent, directory being read) must not hold for the next file with that number. */
#define FD_KINDS 4096
_Static_assert(RTSOCK_MAX == FD_KINDS && LSHUT_MAX == FD_KINDS && sizeof g_fsev == FD_KINDS,
    "one size for the tables by descriptor");

static void forget_fd(int fd) {
    extern void attr_dir_closed(int);
    if (fd >= 0 && fd < FD_KINDS) g_rtsock[fd] = g_lshut[fd] = g_fsev[fd] = 0;
    evw_close(fd);
    attr_dir_closed(fd);
}

/* The system calls by number (r0): arguments translated, this Mac's call made, the results and the error put back
   as the PowerPC's kernel does (the next instruction is left out when all went well). Negative numbers are Mach
   traps. */
static void sys_call_x(cpu_t *c) {
    s32 num = (s32)c->gpr[0];
    char p1[2048], p2[2048], p3[2048], p4[2048];
    struct stat st;
    t_sys_dyld = IN_DYLD(c->pc);
    if (num < 0) {
        /* about to block (a receive, a semaphore wait, a sleep): a GL context current here is let go when other
           threads use GL (Vue 5 Esprit's view threads waited 500 ms per bind on the idle main thread) */
        if (((num == -31 || num == -32) && (A(1) & 2 /* MACH_RCV_MSG */)) || (num <= -36 && num >= -39) ||
            num == -90 /* mach_wait_until: usleep */ || num == -59 || num == -61 /* swtch_pri, thread_switch */)
            gm_idle();
        c->gpr[3] = (u32)mach_trap(c, -num);
        c->pc += 4;
        return;
    }
    /* thread_fast_set_cthread_self */
    if (num == 0x7ff1) {
        c->cthread = A(0);
        c->pc += 4;
        return;
    }
    if (num == 0x7ff2) {
        c->gpr[3] = c->cthread;
        c->pc += 4;
        return;
    }
    if (bb_syscall(c, (u32)num)) return;
    if (num == 0) { /* syscall(n, ...): shift */
        int k;
        num = (s32)A(0);
        for (k = 0; k < 7; k++) A(k) = A(k + 1);
    }
    /* the _nocancel forms (10.6 numbers) of calls handled below */
    switch (num) {
    /* sem_wait_nocancel */
    case 420: num = 271; break;
    /* aio_suspend_nocancel */
    case 421: num = 315; break;
    case 400: num = 7; break;
    case 405: num = 65; break;
    case 408: num = 95; break;
    case 411: num = 120; break;
    case 412: num = 121; break;
    case 417: num = 230; break;
    case 423: num = 334; break;
    }
    TR(1, "[sys] %d(%08llx, %08llx, %08llx, %08llx)\n", num, (u64)A(0), (u64)A(1), (u64)A(2), (u64)A(3));
    /* select, poll, sem_wait, psynch waits, __semwait_signal, kevent/64, workq, select_nc */
    switch (num) {
    case 93:
    case 230:
    case 271:
    case 301:
    case 305:
    case 334:
    case 363:
    case 368:
    case 369:
    case 407: gm_idle();
    }
    errno = 0;
    switch (num) {
    case 1: /* exit: the whole process, from any thread */
        TR(1, "[exit] %d after %llu instructions\n", (int)A(0), (unsigned long long)c->ninsn);
        if (getenv("PPCX_EXITBT")) { /* who quit: the guest's frames */
            const char *guest_where(u32 a, char *buf, int n);
            char w[128];
            ga_t sp = ga_of(c->gpr[1]);
            int f;
            fprintf(stderr, "[exit] %d, lr %s\n", (int)A(0), guest_where(c->lr, w, sizeof w));
            for (f = 0; f < 24 && sp && mem_mapped(sp, 12); f++) {
                ga_t nsp = ldp(sp);
                u32 lr = nsp && mem_mapped(nsp + 2 * WSZ, WSZ) ? ldp(nsp + 2 * WSZ) : 0;
                if (!lr) break;
                fprintf(stderr, "[exit]     %s\n", guest_where(lr, w, sizeof w));
                sp = nsp;
                /* =2: the code before each return address */
                if (atoi(getenv("PPCX_EXITBT")) > 1 && mem_mapped(lr - 160, 168)) {
                    u32 k;
                    fprintf(stderr, "[exitcode] %08x:", lr - 160);
                    for (k = 0; k < 42; k++) fprintf(stderr, " %08x", ld32(lr - 160 + 4 * k));
                    fprintf(stderr, "\n");
                }
            }
        }
        fflush(stdout);
        exit((int)A(0));
    case 2:
    case 66: { /* fork, vfork (proc.c) */
        int proc_fork(cpu_t *);
        int e = proc_fork(c);
        if (e)
            ret_err(c, e);
        else
            c->pc += 8;
        return;
    }
    /* execve: returns only on failure */
    case 59: {
        int proc_execve(cpu_t *, ga_t, ga_t, ga_t);
        ret_err(c, proc_execve(c, ga_of(A(0)), ga_of(A(1)), ga_of(A(2))));
        return;
    }
    /* posix_spawn(pid *, path, args desc, argv, envp) */
    case 244: {
        int proc_spawn(cpu_t *, ga_t, ga_t, ga_t, ga_t, ga_t);
        int e = proc_spawn(c, ga_of(A(0)), ga_of(A(1)), ga_of(A(2)), ga_of(A(3)), ga_of(A(4)));
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    /* wait4 */
    case 7: {
        s64 proc_wait4(u32, ga_t, u32, ga_t);
        sys_return(c, proc_wait4(A(0), ga_of(A(1)), A(2), ga_of(A(3))));
        return;
    }
    /* bsdthread_create(func, arg, stack, pthread, flags) */
    case 360: {
        ga_t pt = thr_create(c, ga_of(A(0)), A(1), ga_of(A(2)), ga_of(A(3)), ga_of(A(4)));
        if (!pt)
            ret_err(c, errno);
        else
            ret_ok(c, pt);
        return;
    }
    case 361:
        thr_terminate(c, ga_of(A(0)), ga_of(A(1)), A(2), A(3)); /* bsdthread_terminate */
    /* __semwait_signal */
    case 334: {
        int e = sys_semwait_signal(c);
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    /* __pthread_kill(thread port, sig): pending for the process (the
       first thread that takes it, or a sigwait: MySQL's shutdown woke its
       signal thread this way and waited forever) */
    case 328: {
        void sig_raise(int);
        extern int g_dbg;
        int sig_self(u32, int);
        /* (raise in a debugged program) */
        if (g_dbg && A(0) == c->thread_port && A(1) > 0 && A(1) < 32) {
            sig_self(A(0), (int)A(1));
            ret_ok(c, 0);
            return;
        }
        if (A(1) > 0 && A(1) < 32) {
            sig_kick(A(0), (int)A(1));
            if (!sig_direct(A(0), (int)A(1))) sig_raise((int)A(1));
            if (getenv("PPCX_SIGTRACE"))
                fprintf(
                    stderr, "[sig] pthread_kill port %llx sig %llu (self %x)\n", (u64)A(0), (u64)A(1), c->thread_port);
        }
        ret_ok(c, 0);
        return;
    }
    /* __disable_threadsignal */
    case 331: ret_ok(c, 0); return;
    case 3:
    case 396:
        if (is_rtsock((int)A(0))) {
            sys_return(c, rtsock_read((int)A(0), ga_of(A(1)), A(2)));
            return;
        }
        cgs_store_untrack(ga_of(A(1)), (ga_t)A(2));
        sys_return(c, read((int)A(0), GPTR(A(1)), A(2)));
        return;
    case 4:
    case 397:
        if (is_rtsock((int)A(0))) {
            sys_return(c, rtsock_write((int)A(0), ga_of(A(1)), A(2)));
            return;
        }
        sys_return(c, write((int)A(0), GPTR(A(1)), A(2)));
        return;
    case 5:
    case 398: {
        int r;
        {
            int seed_skip(const char *);
            char sp[PATH_MAX];
            if (seed_skip(sys_path(GSTR(0), sp, sizeof sp))) {
                TR(1, "[sys] open %s: a privacy-protected folder, skipped by the seeding scan\n", sp);
                errno = EPERM;
                sys_return(c, -1);
                return;
            }
        }
        if (!strcmp(GSTR(0), "/dev/fsevents") && !getenv("PPCX_NO_FAKE_FSEVENTS")) {
            r = fsev_open();
            TR(1, "[sys] open /dev/fsevents -> %d (stand-in)\n", r);
            sys_return(c, r);
            return;
        }
        {
            const char *hp = sys_path(GSTR(0), p1, sizeof p1);
            media_fetch(hp);
            /* CarbonCore locks the "._" file (O_EXLOCK) that holds a resource fork on FAT, exFAT or a network disk.
               Today's macOS reads the attributes in there itself, under the same lock, whenever the file is opened for
               writing or listed: the program waited for itself for ever, in the kernel, and so did ls. ponytail: no
               lock on it at all; two programs writing one resource fork there are not kept apart */
            {
                const char *bn = strrchr(hp, '/');
                if (!strncmp(bn ? bn + 1 : hp, "._", 2)) A(1) &= ~(u32)(O_EXLOCK | O_SHLOCK);
            }
            r = open(hp, (int)A(1), (int)A(2));
            if (r < 0 && errno == ENOENT && (A(1) & O_CREAT))
                r = open(nr_path(hp, p3, sizeof p3, 0), (int)A(1), (int)A(2));
            if (r < 0 && errno == ENOENT && (guest_tiger() || ((int)A(1) & O_ACCMODE) == O_RDONLY))
                r = empty_rsrc(hp, (int)A(1));
            if (r < 0 && errno == EROFS && hp[0] == '/' && hp[1] && !strchr(hp + 1, '/')) {
                char d[PATH_MAX], rp[PATH_MAX], bd[PATH_MAX];
                if (ro_root_dir(d, sizeof d)) {
                    snprintf(bd, sizeof bd, "%s/Library/Application Support/Behistun", getenv("HOME"));
                    mkdir(bd, 0755);
                    mkdir(d, 0755);
                    snprintf(rp, sizeof rp, "%s/%s", d, hp + 1);
                    r = open(rp, (int)A(1), (int)A(2));
                    if (r >= 0) TR(1, "[sys] open %s -> %s (read-only root redirect, fd %d)\n", hp, rp, r);
                }
            } else if (r < 0 && (errno == EACCES || errno == EPERM || errno == EROFS) &&
                       ((int)A(1) & (O_WRONLY | O_RDWR | O_CREAT))) {
                char rp[PATH_MAX], dir[PATH_MAX];
                char *sl;
                int e = errno;
                struct stat st;
                /* (New files only. A file that is there but may not be written: refused, as on a Mac of the time. Adobe
                   CS4 then opens its license database read-only; it was given a new, empty one of the user's own, and
                   the apps asked again for the serial number their installer had stored.) */
                int there = !lstat(hp, &st);
                errno = e; /* (lstat's ENOENT made a new file on a read-only disc "not found": tests/ppc/roq.c) */
                if (!there && lib_overlay_path(hp, rp, sizeof rp)) {
                    snprintf(dir, sizeof dir, "%s", rp);
                    if ((sl = strrchr(dir, '/'))) {
                        *sl = 0;
                        mkdir_p(dir);
                    }
                    r = open(rp, (int)A(1), (int)A(2));
                    if (r >= 0) TR(1, "[sys] open %s -> %s (/Library overlay redirect, fd %d)\n", hp, rp, r);
                }
            }
        } /* (media_fetch: media.c) */
        TR(1, "[sys] open %s -> %d\n", p1, r);
        sys_return(c, r);
        return;
    }
    case 6:
    case 399:
        forget_fd((int)A(0));
        sys_return(c, close((int)A(0)));
        return;
    /* watchevent, waitevent, modwatch */
    case 231:
    case 232:
    case 233: sys_return(c, do_evwatch(c, (int)num)); return;
#define GP0(n) (A(n) ? GPTR(A(n)) : (void *)0)
    case 234: sys_return(c, getxattr(sys_path(GSTR(0), p1, sizeof p1), GSTR(1), GP0(2), A(3), A(4), (int)A(5))); return;
    case 235: sys_return(c, fgetxattr((int)A(0), GSTR(1), GP0(2), A(3), A(4), (int)A(5))); return;
    case 236: sys_return(c, setxattr(sys_path(GSTR(0), p1, sizeof p1), GSTR(1), GP0(2), A(3), A(4), (int)A(5))); return;
    case 237: sys_return(c, fsetxattr((int)A(0), GSTR(1), GP0(2), A(3), A(4), (int)A(5))); return;
    case 238: sys_return(c, removexattr(sys_path(GSTR(0), p1, sizeof p1), GSTR(1), (int)A(2))); return;
    case 239: sys_return(c, fremovexattr((int)A(0), GSTR(1), (int)A(2))); return;
    case 240: sys_return(c, listxattr(sys_path(GSTR(0), p1, sizeof p1), GP0(1), A(2), (int)A(3))); return;
    case 241: sys_return(c, flistxattr((int)A(0), GP0(1), A(2), (int)A(3))); return;
    case 268:
    case 269:
    case 270:
    case 271:
    case 272:
    case 273: { /* POSIX named semaphores */
        /* sem_open(name, oflag, mode, value) -> a handle (an index here), sem_close / wait / trywait / post(handle),
           sem_unlink(name). Office 2004's shared state (ShMem.bundle: ShMemIntCrit<asid>, ShMemExtCrit<asid>) uses
           them: without them Excel said "cannot load the Microsoft Office shared libraries". The name gets the
           shared memory's prefix. */
        static sem_t *sems[256];
        static pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
        char nm[64];
        const char *pre = getenv("PPCX_SHM_PREFIX");
        u32 h;
        int k;
        sem_t *sp;
        if (num == 268 || num == 270) {
            snprintf(nm, sizeof nm, "%s%s", pre ? pre : "pX", GSTR(0));
            if (strlen(nm) > 30) nm[30] = 0; /* (PSEMNAMLEN 31) */
            office_stale(GSTR(0));
            if (num == 270) {
                sys_return(c, sem_unlink(nm));
                return;
            }
            sp = (A(1) & O_CREAT) ? sem_open(nm, (int)A(1), (mode_t)A(2), (unsigned)A(3)) : sem_open(nm, (int)A(1));
            if (sp == SEM_FAILED) {
                sys_return(c, -1);
                return;
            }
            pthread_mutex_lock(&smu);
            for (k = 0; k < 256 && sems[k]; k++);
            if (k < 256) sems[k] = sp;
            pthread_mutex_unlock(&smu);
            if (k == 256) {
                sem_close(sp);
                errno = ENFILE;
                sys_return(c, -1);
                return;
            }
            TR(1, "[sys] sem_open \"%s\" %#llx -> handle %d\n", nm, (u64)A(1), k + 1);
            sys_return(c, k + 1);
            return;
        }
        h = A(0);
        if (!h || h > 256 || !(sp = sems[h - 1])) {
            errno = EINVAL;
            sys_return(c, -1);
            return;
        }
        switch (num) {
        case 269:
            pthread_mutex_lock(&smu);
            sems[h - 1] = 0;
            pthread_mutex_unlock(&smu);
            sys_return(c, sem_close(sp));
            return;
        case 271: sys_return(c, sem_wait(sp)); return;
        case 272: sys_return(c, sem_trywait(sp)); return;
        default: sys_return(c, sem_post(sp)); return;
        }
    }
    case 254:
    case 255:
    case 256: { /* semctl, semget, semop */
        /* SysV semaphores and message queues (below): the host's own, so other processes share them. They had no
           case (ENOSYS): tests/ppc/posixq "semget failed". The guest's structures are converted (sembuf, the
           u16 arrays of GETALL/SETALL, semid_ds and msqid_ds for IPC_STAT/IPC_SET, the msgbuf's 32-bit mtype).
           PPCX_NO_SYSVIPC=1: ENOSYS, as before. */
        if (getenv("PPCX_NO_SYSVIPC")) {
            ret_err(c, ENOSYS);
            return;
        }
        if (num == 255) {
            sys_return(c, semget((key_t)A(0), (int)A(1), (int)A(2)));
            return;
        }
        if (num == 256) {
            u32 n = A(2), k;
            struct sembuf *ops;
            if (n > 1024 || (n && !mem_mapped(A(1), 6 * n))) {
                ret_err(c, n > 1024 ? E2BIG : EFAULT);
                return;
            }
            ops = calloc(n ? n : 1, sizeof *ops);
            for (k = 0; k < n; k++) {
                ops[k].sem_num = ld16(A(1) + 6 * k);
                ops[k].sem_op = (short)ld16(A(1) + 6 * k + 2);
                ops[k].sem_flg = (short)ld16(A(1) + 6 * k + 4);
            }
            sys_return(c, semop((int)A(0), ops, (size_t)n));
            free(ops);
            return;
        }
        {
            int id = (int)A(0), sn = (int)A(1), cmd = (int)A(2);
            ga_t arg = ga_of(A(3));
            union semun su;
            int r;
            switch (cmd) {
            case GETVAL:
            case GETPID:
            case GETNCNT:
            case GETZCNT:
            case IPC_RMID:
                su.val = 0;
                sys_return(c, semctl(id, sn, cmd, su));
                return;
            case SETVAL:
                su.val = (int)arg;
                /* (Leopard on a G5 takes the low 16 bits, whatever they are: a union
                   whose int was set has a pointer's rest there, ERANGE on macOS, and the waiter hung: tests/ppc/sysvq)
                 */
                if (WSZ == 8) {
                    su.val = (int)(A(3) & 0xffff);
                    if (su.val > 32767) su.val = 32767;
                }
                sys_return(c, semctl(id, sn, cmd, su));
                return;
            case GETALL:
            case SETALL: {
                struct semid_ds ds;
                u32 k;
                unsigned short *v;
                union semun q;
                q.buf = &ds;
                if (semctl(id, 0, IPC_STAT, q) < 0) {
                    sys_return(c, -1);
                    return;
                }
                if (!mem_mapped(arg, 2u * ds.sem_nsems)) {
                    ret_err(c, EFAULT);
                    return;
                }
                v = calloc(ds.sem_nsems ? ds.sem_nsems : 1, sizeof *v);
                su.array = v;
                if (cmd == SETALL)
                    for (k = 0; k < ds.sem_nsems; k++) v[k] = ld16(arg + 2 * k);
                r = semctl(id, 0, cmd, su);
                if (cmd == GETALL && r >= 0)
                    for (k = 0; k < ds.sem_nsems; k++) st16(arg + 2 * k, v[k]);
                free(v);
                sys_return(c, r);
                return;
            }
            /* 10.6's 32-bit semid_ds: ipc_perm {uid, gid, cuid, cgid, mode u16, seq u16, key} (24), sem_base, sem_nsems
             * u16 (+28), otime (+32), ctime (+40) */
            case IPC_STAT:
            case IPC_SET: {
                struct semid_ds ds;
                union semun q;
                q.buf = &ds;
                if (!mem_mapped(arg, WSZ == 8 ? 72 : 64)) {
                    ret_err(c, EFAULT);
                    return;
                }
                if (semctl(id, 0, IPC_STAT, q) < 0) {
                    sys_return(c, -1);
                    return;
                }
                if (cmd == IPC_SET) {
                    ds.sem_perm.uid = ld32(arg);
                    ds.sem_perm.gid = ld32(arg + 4);
                    ds.sem_perm.mode = ld16(arg + 16);
                    sys_return(c, semctl(id, 0, IPC_SET, q));
                    return;
                }
                memset(GPTR(arg), 0, WSZ == 8 ? 72 : 64);
                st32(arg, ds.sem_perm.uid);
                st32(arg + 4, ds.sem_perm.gid);
                st32(arg + 8, ds.sem_perm.cuid);
                st32(arg + 12, ds.sem_perm.cgid);
                st16(arg + 16, ds.sem_perm.mode);
                st16(arg + 18, ds.sem_perm._seq);
                st32(arg + 20, (u32)ds.sem_perm._key);
                st16(arg + 28, ds.sem_nsems);
                stl(arg + 32, (reg_t)ds.sem_otime);
                stl(arg + (WSZ == 8 ? 44 : 40), (reg_t)ds.sem_ctime);
                ret_ok(c, 0);
                return;
            }
            }
        }
        ret_err(c, EINVAL);
        return;
    }
    case 258:
    case 259:
    case 260:
    case 261: { /* msgctl, msgget, msgsnd, msgrcv */
        if (getenv("PPCX_NO_SYSVIPC")) {
            ret_err(c, ENOSYS);
            return;
        }
        if (num == 259) {
            sys_return(c, msgget((key_t)A(0), (int)A(1)));
            return;
        }
        if (num == 260 || num == 261) { /* msgbuf: {long mtype (32 bits here), mtext[]} */
            ga_t gb = ga_of(A(1)), sz = (ga_t)A(2);
            char *hb;
            ssize_t r;
            if (sz > 0x100000 || !mem_mapped(gb, WSZ + sz)) {
                ret_err(c, sz > 0x100000 ? EINVAL : EFAULT);
                return;
            }
            if (!(hb = malloc(sizeof(long) + sz + 1))) {
                ret_err(c, ENOMEM);
                return;
            }
            if (num == 260) {
                *(long *)hb = (long)(sreg_t)ldl(gb);
                memcpy(hb + sizeof(long), GPTR(gb + WSZ), sz);
                sys_return(c, msgsnd((int)A(0), hb, sz, (int)A(3)));
            } else {
                r = msgrcv((int)A(0), hb, sz, (long)(sreg_t)A(3), (int)A(4));
                if (r >= 0) {
                    stl(gb, (reg_t) * (long *)hb);
                    memcpy(GPTR(gb + WSZ), hb + sizeof(long), (size_t)r);
                }
                sys_return(c, r);
            }
            free(hb);
            return;
        }
        {
            int id = (int)A(0), cmd = (int)A(1);
            ga_t g = ga_of(A(2));
            struct msqid_ds ds;
            if (cmd == IPC_RMID) {
                sys_return(c, msgctl(id, IPC_RMID, 0));
                return;
            }
            if (cmd != IPC_STAT && cmd != IPC_SET) {
                ret_err(c, EINVAL);
                return;
            }
            /* 10.6's 32-bit msqid_ds: ipc_perm (24), msg_first, msg_last, msg_cbytes, msg_qnum, msg_qbytes, lspid,
             * lrpid, stime, pad, rtime, pad, ctime... */
            if (!mem_mapped(g, WSZ == 8 ? 116 : 96)) {
                ret_err(c, EFAULT);
                return;
            }
            if (msgctl(id, IPC_STAT, &ds) < 0) {
                sys_return(c, -1);
                return;
            }
            if (cmd == IPC_SET) {
                ds.msg_perm.uid = ld32(g);
                ds.msg_perm.gid = ld32(g + 4);
                ds.msg_perm.mode = ld16(g + 16);
                ds.msg_qbytes = ldl(g + (WSZ == 8 ? 48 : 40));
                sys_return(c, msgctl(id, IPC_SET, &ds));
                return;
            }
            memset(GPTR(g), 0, WSZ == 8 ? 116 : 96);
            st32(g, ds.msg_perm.uid);
            st32(g + 4, ds.msg_perm.gid);
            st32(g + 8, ds.msg_perm.cuid);
            st32(g + 12, ds.msg_perm.cgid);
            st16(g + 16, ds.msg_perm.mode);
            st16(g + 18, ds.msg_perm._seq);
            st32(g + 20, (u32)ds.msg_perm._key);
            if (WSZ == 8) {
                stl(g + 32, (reg_t)ds.msg_cbytes);
                stl(g + 40, (reg_t)ds.msg_qnum);
                stl(g + 48, (reg_t)ds.msg_qbytes);
                st32(g + 56, (u32)ds.msg_lspid);
                st32(g + 60, (u32)ds.msg_lrpid);
                stl(g + 64, (reg_t)ds.msg_stime);
                stl(g + 76, (reg_t)ds.msg_rtime);
                stl(g + 88, (reg_t)ds.msg_ctime);
                ret_ok(c, 0);
                return;
            }
            st32(g + 32, (u32)ds.msg_cbytes);
            st32(g + 36, (u32)ds.msg_qnum);
            st32(g + 40, (u32)ds.msg_qbytes);
            st32(g + 44, (u32)ds.msg_lspid);
            st32(g + 48, (u32)ds.msg_lrpid);
            st32(g + 52, (u32)ds.msg_stime);
            st32(g + 60, (u32)ds.msg_rtime);
            st32(g + 68, (u32)ds.msg_ctime);
            ret_ok(c, 0);
            return;
        }
    }
    /* msync(addr, len, flags): the host pages under it */
    case 65: {
        u64 h = (u64)(uintptr_t)GPTR(A(0)), e = h + A(1), hp = (u64)getpagesize();
        h &= ~(hp - 1);
        e = (e + hp - 1) & ~(hp - 1);
        if (!A(1)) {
            ret_ok(c, 0);
            return;
        }
        sys_return(c, msync((void *)(uintptr_t)h, (size_t)(e - h), (int)A(2)));
        return;
    }
    case 265:
    case 262:
    case 264:
    case 263: { /* shmget, shmat, shmdt, shmctl */
        /* SysV shared memory: the host's own segments, so another process (the X server: MIT-SHM images and
           pixmaps of GTK Wireshark; it ended with BadPixmap when shmget failed) attaches the same memory. A
           segment is attached in the guest's space (mem_map_shm). shmid_ds is converted for IPC_STAT / IPC_SET.
           PPCX_NO_SYSVSHM=1: ENOSYS, as before. */
        if (getenv("PPCX_NO_SYSVSHM")) {
            ret_err(c, ENOSYS);
            return;
        }
        if (num == 265) {
            int id = shmget((key_t)A(0), (size_t)A(1), (int)A(2));
            TR(1, "[sys] shmget(%#llx, %llu, %#o) -> %d\n", (u64)A(0), (u64)A(1), (int)A(2), id);
            sys_return(c, id);
            return;
        }
        if (num == 262) {
            struct shmid_ds ds;
            ga_t ga;
            /* (an address of the guest's choosing: not done) */
            if (A(1)) {
                ret_err(c, EINVAL);
                return;
            }
            if (shmctl((int)A(0), IPC_STAT, &ds)) {
                sys_return(c, -1);
                return;
            }
            ga = mem_map_shm((int)A(0), (ga_t)ds.shm_segsz, (A(2) & SHM_RDONLY) != 0);
            TR(1, "[sys] shmat(%d) %zu bytes -> %08llx\n", (int)A(0), (size_t)ds.shm_segsz, (u64)ga);
            if (!ga) {
                ret_err(c, ENOMEM);
                return;
            }
            ret_ok(c, ga);
            return;
        }
        if (num == 264) {
            sys_return(c, mem_unmap_shm(ga_of(A(0))));
            return;
        }
        {
            int cmd = (int)A(1);
            struct shmid_ds ds;
            ga_t b = ga_of(A(2));
            /* the guest's struct (10.6, 32-bit, pack(4)): ipc_perm uid gid cuid cgid (4 each) mode seq (2 each) key
               (4); segsz lpid cpid (4 each), nattch (2, +2), atime dtime ctime (4 each), internal (4): 56 bytes */
            if (cmd == IPC_RMID) {
                sys_return(c, shmctl((int)A(0), IPC_RMID, 0));
                return;
            }
            if ((cmd != IPC_STAT && cmd != IPC_SET) || !b || !mem_mapped(b, WSZ == 8 ? 80 : 56)) {
                ret_err(c, EINVAL);
                return;
            }
            if (shmctl((int)A(0), IPC_STAT, &ds)) {
                sys_return(c, -1);
                return;
            }
            if (cmd == IPC_SET) {
                ds.shm_perm.uid = ld32(b);
                ds.shm_perm.gid = ld32(b + 4);
                ds.shm_perm.mode = ld16(b + 16);
                sys_return(c, shmctl((int)A(0), IPC_SET, &ds));
                return;
            }
            st32(b, ds.shm_perm.uid);
            st32(b + 4, ds.shm_perm.gid);
            st32(b + 8, ds.shm_perm.cuid);
            st32(b + 12, ds.shm_perm.cgid);
            st16(b + 16, ds.shm_perm.mode);
            st16(b + 18, ds.shm_perm._seq);
            st32(b + 20, (u32)ds.shm_perm._key);
            if (WSZ == 8) {
                stl(b + 24, (reg_t)ds.shm_segsz);
                st32(b + 32, (u32)ds.shm_lpid);
                st32(b + 36, (u32)ds.shm_cpid);
                st16(b + 40, ds.shm_nattch);
                stl(b + 48, (reg_t)ds.shm_atime);
                stl(b + 56, (reg_t)ds.shm_dtime);
                stl(b + 64, (reg_t)ds.shm_ctime);
                stl(b + 72, 0);
                ret_ok(c, 0);
                return;
            }
            st32(b + 24, (u32)ds.shm_segsz);
            st32(b + 28, (u32)ds.shm_lpid);
            st32(b + 32, (u32)ds.shm_cpid);
            st16(b + 36, ds.shm_nattch);
            st16(b + 38, 0);
            st32(b + 40, (u32)ds.shm_atime);
            st32(b + 44, (u32)ds.shm_dtime);
            st32(b + 48, (u32)ds.shm_ctime);
            st32(b + 52, 0);
            ret_ok(c, 0);
            return;
        }
    }
    case 266:
    case 267: { /* shm_open(name, oflag, mode), shm_unlink(name) */
        /* POSIX shared memory between PowerPC processes (pboard's and its clients' CFPBS segments, ColorSync's
           profile cache): a name of their own ("pX" + the name, PPCX_SHM_PREFIX), so that they meet only each
           other - today's processes keep segments of the same names with layouts of their own (CFPasteboardCreate
           trapped, ColorSync spun on a lock word of -1). PPCX_NO_SHM=1 refuses them (ENOSYS), as before. */
        char nm[64];
        const char *pre = getenv("PPCX_SHM_PREFIX");
        int fd;
        if (getenv("PPCX_NO_SHM")) {
            ret_err(c, ENOSYS);
            return;
        }
        /* (the pasteboard's segments, CFPBS:<uid>:, are shared by pboard and its clients: unprefixed, as the
           first engine named them. 10.4's have a layout of their own; 10.5's pboard is another server, so its own
           segment) */
        snprintf(nm, sizeof nm, "%s%s",
            !strncmp(GSTR(0), "CFPBS:", 6) && !guest_tiger() && !getenv("PPCX_SHM_PREFIX") ? guest_leopard() ? "L" : ""
            : pre                                                                          ? pre
                                                                                           : "pX",
            GSTR(0));
        if (strlen(nm) > 31) nm[31] = 0; /* (PSHMNAMLEN) */
        if (num == 267) {
            sys_return(c, shm_unlink(nm));
            return;
        }
        office_stale(GSTR(0));
        fd = shm_open(nm, (int)A(1), (mode_t)A(2));
        TR(1, "[sys] shm_open \"%s\" %#llx -> %d\n", nm, (u64)A(1), fd);
        sys_return(c, fd);
        return;
    }
    /* ptrace (dbg.h) */
    case 26: {
        int dbg_ptrace(cpu_t *, int, int, u32);
        int e = dbg_ptrace(c, (int)A(0), (int)A(1), (u32)A(3));
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    case 10: {
        const char *g = ab_path(GSTR(0), p1, sizeof p1), *h = nr_path(g, p3, sizeof p3, 1);
        int r = unlink(h), e = errno;
        if (!r) drop_shadow(g, h);
        errno = e;
        sys_return(c, r);
        return;
    }
    case 12: sys_return(c, chdir(sys_path(GSTR(0), p1, sizeof p1))); return;
    case 13: sys_return(c, fchdir((int)A(0))); return;
    case 310: sys_return(c, getsid((pid_t)A(0))); return;
    /* searchfs */
    /* getsid: was unimplemented */
    case 225: {
        extern int attr_searchfs(cpu_t *, const char *);
        sys_return(
            c, getenv("PPCX_NO_SEARCHFS") ? (errno = ENOTSUP, -1) : attr_searchfs(c, sys_path(GSTR(0), p1, sizeof p1)));
        return;
    }
    /* waitid(_nocancel) */
    case 173:
    case 416: sys_return(c, do_waitid(c)); return;
    case 324: sys_return(c, mlockall((int)A(0))); return;
    case 325: sys_return(c, munlockall()); return;
    /* proc_info (libproc) */
    case 336: {
        s64 r = do_proc_info(c);
        sys_return(c, r < 0 ? -1 : r);
        return;
    }
    /* sendfile */
    case 337: sys_return(c, do_sendfile(c)); return;
    /* the thread's own working */
    case 348: sys_return(c, (int)syscall(SYS___pthread_chdir, sys_path(GSTR(0), p1, sizeof p1))); return;
    /* directory (pthread_chdir_np) */
    case 349: sys_return(c, (int)syscall(SYS___pthread_fchdir, (int)A(0))); return;
    /* aio_fsync(op, aiocb): done at once, like aio_read */
    case 313: {
        ga_t cb = ga_of(A(1));
        int r, k;
        if (!cb || !mem_mapped(cb, 4)) {
            errno = EINVAL;
            sys_return(c, -1);
            return;
        }
        r = (A(0) & O_DSYNC) == O_DSYNC && (A(0) & O_SYNC) != O_SYNC ? fcntl((int)ld32(cb), F_FULLFSYNC)
                                                                     : fsync((int)ld32(cb));
        pthread_mutex_lock(&g_aio_mu);
        k = aio_slot(cb, 1);
        if (k >= 0) {
            g_aio_ops[k].ret = r;
            g_aio_ops[k].err = r < 0 ? errno : 0;
        }
        pthread_mutex_unlock(&g_aio_mu);
        /* fchdir: was unimplemented (fts, find, rm -r and
           NSDirectoryEnumerator-style walkers that return to a directory by descriptor) */
        ret_ok(c, 0);
        return;
    }
    case 20: ret_ok(c, (u32)getpid()); return;
    case 24: ret_ok(c, csd_root() ? 0 : getuid()); return;
    case 25: ret_ok(c, csd_root() ? 0 : geteuid()); return;
    case 33: sys_return(c, access(sys_path(GSTR(0), p1, sizeof p1), (int)A(1))); return;
    case 39: ret_ok(c, (u32)getppid()); return;
    case 41: sys_return(c, dup((int)A(0))); return;
    case 43: ret_ok(c, getegid()); return;
    case 47: ret_ok(c, getgid()); return;
    /* credentials (a daemon dropping to its own user: Version Cue's MySQL, "setgid: Function not implemented") */
    case 23: sys_return(c, setuid(A(0))); return;
    case 181: sys_return(c, setgid(A(0))); return;
    case 182: sys_return(c, setegid(A(0))); return;
    case 183: sys_return(c, seteuid(A(0))); return;
    case 126: sys_return(c, setreuid(A(0), A(1))); return;
    case 127: sys_return(c, setregid(A(0), A(1))); return;
    case 80: { /* setgroups(n, list) */
        u32 n = A(0), k;
        gid_t g[64];
        if (n > 64 || (n && !mem_mapped(A(1), 4 * n))) {
            errno = EINVAL;
            sys_return(c, -1);
            return;
        }
        for (k = 0; k < n; k++) g[k] = ld32(A(1) + 4 * k);
        sys_return(c, setgroups((int)n, g));
        return;
    }
    case 318:
    case 319:
        if (aio_start(ga_of(A(0)), num == 319)) {
            sys_return(c, -1);
            return;
        }
        ret_ok(c, 0);
        return;
    case 317:
    case 314: { /* aio_error / aio_return */
        int k;
        pthread_mutex_lock(&g_aio_mu);
        k = aio_slot(ga_of(A(0)), 0);
        if (k < 0) {
            pthread_mutex_unlock(&g_aio_mu);
            errno = EINVAL;
            sys_return(c, -1);
            return;
        }
        if (num == 317) {
            int e = g_aio_ops[k].err;
            pthread_mutex_unlock(&g_aio_mu);
            ret_ok(c, (u32)e);
            return;
        }
        {
            s32 r = g_aio_ops[k].ret;
            int e = g_aio_ops[k].err;
            g_aio_ops[k].cb = 0;
            pthread_mutex_unlock(&g_aio_mu);
            if (r < 0) {
                errno = e;
                sys_return(c, -1);
            } else
                ret_ok(c, (u32)r);
        }
        return;
    }
    /* aio_suspend: all done already */
    case 315: ret_ok(c, 0); return;
    /* aio_cancel: AIO_ALLDONE */
    case 316: ret_ok(c, 2); return;
    case 320: { /* lio_listio(mode, list, nent, sigevent) */
        u32 i;
        ga_t lst = ga_of(A(1));
        u32 ne = A(2);
        for (i = 0; i < ne && i < 4096; i++) {
            ga_t cb = ldp(lst + WSZ * i);
            u32 op = cb ? ld32(cb + (WSZ == 8 ? 72 : 44)) : 0;
            if (op == 1 || op == 2) aio_start(cb, op == 2);
        }
        ret_ok(c, 0);
        return;
    }
    case 49: { /* getlogin(buf, len) (coreservicesd) */
        const char *n = getlogin();
        u32 l = n ? (u32)strlen(n) + 1 : 0;
        if (!n) {
            sys_return(c, -1);
            return;
        }
        if (l > A(1)) {
            errno = ERANGE;
            sys_return(c, -1);
            return;
        }
        mem_copyout(A(0), n, l);
        ret_ok(c, 0);
        return;
    }
    /* __sigaction (sig.c) */
    case 46: {
        int e = sig_action(A(0), ga_of(A(1)), ga_of(A(2)));
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    /* sigprocmask, __pthread_sigmask */
    case 48:
    case 329: {
        int e = sig_procmask(A(0), ga_of(A(1)), ga_of(A(2)));
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    /* sigaltstack */
    case 53: {
        int e = sig_altstack(ga_of(A(0)), ga_of(A(1)));
        if (e)
            ret_err(c, e);
        else
            ret_ok(c, 0);
        return;
    }
    /* setitimer(which, new, old) / getitimer(which, cur): 32-bit itimervals */
    case 83:
    case 86: {
        struct itimerval n, o;
        memset(&o, 0, sizeof o);
        int r;
        if (num == 83) {
            if (A(1)) {
                get_tv(ga_of(A(1)), &n.it_interval);
                get_tv(ga_of(A(1)) + TVSZ, &n.it_value);
            } else
                memset(&n, 0, sizeof n);
            r = setitimer((int)A(0), &n, &o);
        } else
            r = getitimer((int)A(0), &o);
        {
            ga_t out = num == 83 ? ga_of(A(2)) : ga_of(A(1));
            if (!r && out) {
                put_tv(out, o.it_interval.tv_sec, o.it_interval.tv_usec);
                put_tv(out + TVSZ, o.it_value.tv_sec, o.it_value.tv_usec);
            }
        }
        sys_return(c, r);
        return;
    }
    /* sigpending */
    case 52:
        if (A(0)) st32(A(0), sig_pending_for(c->thread_port) & sig_get_mask());
        ret_ok(c, 0);
        return;
    /* sigreturn: the pc is the restored one */
    case 184:
        if (sig_return(c, ga_of(A(0)), A(1))) ret_err(c, EINVAL);
        return;
    /* sigsuspend(_nocancel)(mask): wait for a signal the mask lets through */
    case 111:
    case 410: {
        u32 old = sig_get_mask();
        sig_set_mask(A(0));
        while (!(sig_pending_for(c->thread_port) & ~sig_get_mask())) usleep(2000);
        ret_err(c, EINTR);
        /* delivered now, with the suspend mask; sigreturn brings back the old one */
        {
            u32 pc0 = c->pc;
            sig_check(c);
            if (c->pc != pc0 && c->gpr[7])
                st32(c->gpr[7] + 4, old);
            else
                sig_set_mask(old);
        }
        return;
    }
    /* __sigwait(_nocancel)(const sigset_t *set, int *sig) */
    case 330:
    case 422: {
        /* MySQL's signal thread: "not implemented", in a tight loop (100% CPU) */
        int sig_wait(u32 set, u32 port);
        int s;
        if (!A(0) || !mem_mapped(A(0), 4)) {
            ret_err(c, EINVAL);
            return;
        }
        s = sig_wait(ld32(A(0)), c->thread_port);
        if (s <= 0) {
            ret_err(c, EINVAL);
            return;
        }
        if (A(1) && mem_mapped(A(1), 4)) st32(A(1), (u32)s);
        ret_ok(c, 0);
        return;
    }
    case 54: sys_return(c, do_ioctl(c)); return;
    case 58: {
        /* /etc/localtime points into /var/db/timezone/zoneinfo/ today; 10.6's CFTimeZoneCopySystem takes the
           zone's name from a link into /usr/share/zoneinfo/ only and fell back to GMT: every Cocoa and Carbon
           date was in UTC (TextWrangler's print header 6 hours off). The link is given in 10.6's form
           (/usr/share/zoneinfo is that folder here too). PPCX_NO_TZLINK=1: as it is. */
        const char *gp = GSTR(0);
        if ((!strcmp(gp, "/etc/localtime") || !strcmp(gp, "/private/etc/localtime")) && !getenv("PPCX_NO_TZLINK")) {
            char t[1024], o[1100];
            ssize_t n = readlink(gp, t, sizeof t - 1);
            const char *pre = "/var/db/timezone/zoneinfo/";
            if (n > 0) {
                t[n] = 0;
                if (!strncmp(t, pre, strlen(pre)))
                    snprintf(o, sizeof o, "/usr/share/zoneinfo/%s", t + strlen(pre));
                else
                    snprintf(o, sizeof o, "%s", t);
                n = (ssize_t)strlen(o);
                if ((u32)n > A(2)) n = (ssize_t)A(2);
                memcpy(GPTR(A(1)), o, (size_t)n);
                sys_return(c, n);
                return;
            }
        }
        {
            const char *lp = sys_lpath(gp, p1, sizeof p1);
            if (is_data_self_link(lp)) {
                ret_err(c, EINVAL);
                return;
            }
            sys_return(c, readlink(lp, (char *)GPTR(A(1)), A(2)));
            return;
        }
    }
    case 60: ret_ok(c, (u32)umask((mode_t)A(0))); return;
    /* munmap */
    case 73:
        if (!bad_addr(A(0))) mem_free(ga_of(A(0)), A(1));
        ret_ok(c, 0);
        return;
    case 74: { /* mprotect (mem.c: enforced for data pages) */
        if (bad_addr(A(0)) || mem_protect(ga_of(A(0)), A(1), (int)A(2))) {
            ret_err(c, ENOMEM);
            return;
        }
        ret_ok(c, 0);
        return;
    }
    /* madvise */
    case 75: ret_ok(c, 0); return;
    /* dup2: what is known of the old descriptor holds for the new one */
    case 90: {
        int from = (int)A(0), to = (int)A(1), r = dup2(from, to);
        if (r >= 0 && from != to) {
            forget_fd(to);
            if (from < FD_KINDS && to < FD_KINDS) {
                g_rtsock[to] = g_rtsock[from];
                g_lshut[to] = g_lshut[from];
                g_fsev[to] = g_fsev[from];
            }
        }
        sys_return(c, r);
        return;
    }
    case 92:
    case 406: { /* fcntl */
        int cmd = (int)A(1);
        if (cmd == F_GETFD || cmd == F_SETFD || cmd == F_GETFL || cmd == F_SETFL || cmd == F_DUPFD ||
            cmd == 67 /* F_DUPFD_CLOEXEC */)
            sys_return(c, fcntl((int)A(0), cmd, (int)A(2)));
        else if (cmd == F_GETPATH) {
            char b[MAXPATHLEN];
            if (fcntl((int)A(0), F_GETPATH, b) < 0)
                sys_return(c, -1);
            else {
                guest_path(b);
                mem_copyout(A(2), b, strlen(b) + 1);
                ret_ok(c, 0);
            }
        }
        /* record locks (SQLite): struct flock, big-endian:
           l_start (8), l_len (8), l_pid, l_type (2), l_whence (2) */
        else if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW) {
            struct flock fl;
            ga_t a = ga_of(A(2));
            int r;
            memset(&fl, 0, sizeof fl);
            fl.l_start = (off_t)ld64(a);
            fl.l_len = (off_t)ld64(a + 8);
            fl.l_pid = (pid_t)ld32(a + 16);
            fl.l_type = (short)ld16(a + 20);
            fl.l_whence = (short)ld16(a + 22);
            r = fcntl((int)A(0), cmd, &fl);
            if (r >= 0 && cmd == F_GETLK) {
                st64(a, (u64)fl.l_start);
                st64(a + 8, (u64)fl.l_len);
                st32(a + 16, (u32)fl.l_pid);
                st16(a + 20, (u16)fl.l_type);
                st16(a + 22, (u16)fl.l_whence);
            }
            sys_return(c, r);
        } else if (cmd == F_FULLFSYNC)
            sys_return(c, fcntl((int)A(0), F_FULLFSYNC));
        /* fstore_t, big-endian: flags, posmode, offset (8), length (8),
           bytesalloc (8). FSAllocateFork: Vue 5 Esprit's file copies failed (-50) */
        else if (cmd == 42 /* F_PREALLOCATE */) {
            fstore_t fs;
            ga_t a = ga_of(A(2));
            int r;
            memset(&fs, 0, sizeof fs);
            fs.fst_flags = ld32(a);
            fs.fst_posmode = (int)ld32(a + 4);
            fs.fst_offset = (off_t)ld64(a + 8);
            fs.fst_length = (off_t)ld64(a + 16);
            r = fcntl((int)A(0), F_PREALLOCATE, &fs);
            /* (APFS: contiguous space may not be given; that is only a wish) */
            if (r < 0 && (fs.fst_flags & F_ALLOCATECONTIG)) {
                fs.fst_flags &= ~(u32)F_ALLOCATECONTIG;
                r = fcntl((int)A(0), F_PREALLOCATE, &fs);
            }
            st64(a + 24, (u64)fs.fst_bytesalloc);
            sys_return(c, r);
        }
        /* F_READBOOTSTRAP, F_WRITEBOOTSTRAP of an HFS disk's first 1024 bytes (offset (8), length, buffer), gone
           from today's kernel. Apple's Mac OS 9 installers in Classic write the boot blocks last, and removed
           everything again as that failed (-20). No Mac that runs this starts from them: kept for reading back only.
           ponytail: of one disk, until this program ends */
        else if (cmd == 46 || cmd == 47) {
            static u8 bb[1024];
            static dev_t dev;
            struct stat st;
            ga_t a = ga_of(A(2)), n = (ga_t)ldl(a + 8), p = ldp(a + 8 + WSZ);
            u64 o = ld64(a);
            if (fstat((int)A(0), &st)) {
                sys_return(c, -1);
                return;
            }
            if (o > sizeof bb || n > sizeof bb - ga_of(o) || !mem_mapped(p, n)) {
                ret_err(c, EINVAL);
                return;
            }
            if (st.st_dev != dev) {
                dev = st.st_dev;
                memset(bb, 0, sizeof bb);
            }
            if (cmd == 47)
                memcpy(bb + o, GPTR(p), n);
            else
                mem_copyout(p, bb + o, n);
            ret_ok(c, 0);
        } else if (cmd == F_NOCACHE || cmd == F_RDAHEAD || cmd == 44 /* F_ADDFILESIGS */ || cmd == 59 || cmd == 61)
            ret_ok(c, 0);
        else {
            TR(1, "[sys] fcntl cmd %d\n", cmd);
            ret_err(c, EINVAL);
        }
        return;
    }
    case 116: {
        struct timeval tv;
        gettimeofday(&tv, 0);
        if (A(0)) put_tv(ga_of(A(0)), tv.tv_sec, tv.tv_usec);
        /* (10.5's stub stores the two registers itself) */
        if (guest_leopard()) {
            c->gpr[4] = (u32)tv.tv_usec;
            sys_return(c, tv.tv_sec);
            return;
        }
        ret_ok(c, 0);
        return;
    }
    /* poll(fds, n, timeout): struct pollfd is ints, big-endian */
    case 230: {
        ga_t fa = ga_of(A(0));
        u32 n = A(1), k;
        struct pollfd *pf;
        int r;
        if (n > 4096) {
            ret_err(c, EINVAL);
            return;
        }
        pf = calloc(n + 1, sizeof *pf);
        for (k = 0; k < n; k++) {
            pf[k].fd = (int)ld32(fa + 8 * k);
            pf[k].events = (short)ld16(fa + 8 * k + 4);
        }
        r = poll(pf, n, (int)A(2));
        if (r >= 0)
            for (k = 0; k < n; k++) st16(fa + 8 * k + 6, (u16)pf[k].revents);
        free(pf);
        sys_return(c, r);
        return;
    }
    case 121:
    case 120: { /* writev, readv: the host's, in one call */
        /* writev was a write per buffer: on a non-blocking socket one could come back short or with EAGAIN after
           an earlier one went out, and the caller (Xlib) then sent part of its stream twice or skipped some of it
           - GTK Wireshark's X server answered BadLength and the program quit. readv was a read per buffer, wrong
           for a datagram socket. PPCX_OLD_RWV=1: as before. */
        ga_t iov = ga_of(A(1));
        u32 n = A(2), k;
        struct iovec v[1024];
        if (getenv("PPCX_OLD_RWV")) {
            s64 tot = 0;
            if (num == 121) {
                for (k = 0; k < n; k++) {
                    ssize_t w = write((int)A(0), GPTR(IOV_BASE(iov, k)), IOV_LEN(iov, k));
                    if (w < 0) {
                        sys_return(c, -1);
                        return;
                    }
                    tot += w;
                }
                sys_return(c, tot);
                return;
            }
            for (k = 0; k < n; k++) {
                u32 l = IOV_LEN(iov, k);
                ssize_t r = read((int)A(0), GPTR(IOV_BASE(iov, k)), l);
                if (r < 0) {
                    if (!tot) {
                        sys_return(c, -1);
                        return;
                    }
                    break;
                }
                tot += r;
                if ((u32)r < l) break;
            }
            sys_return(c, tot);
            return;
        }
        if (n > 1024) {
            ret_err(c, EINVAL);
            return;
        }
        for (k = 0; k < n; k++) {
            v[k].iov_base = GPTR(IOV_BASE(iov, k));
            v[k].iov_len = IOV_LEN(iov, k);
            if (num == 120) cgs_store_untrack(IOV_BASE(iov, k), IOV_LEN(iov, k));
        }
        sys_return(c, num == 121 ? writev((int)A(0), v, (int)n) : readv((int)A(0), v, (int)n));
        return;
    }
    case 154:
    case 415: sys_return(c, pwrite((int)A(0), GPTR(A(1)), A(2), (off_t)A64(3))); return;
    case 137: sys_return(c, rmdir(sys_path(GSTR(0), p1, sizeof p1))); return;
    /* delete (Carbon semantics) */
    case 226: sys_return(c, unlink(sys_path(GSTR(0), p1, sizeof p1))); return;
    case 191: sys_return(c, pathconf(sys_path(GSTR(0), p1, sizeof p1), (int)A(1))); return;
    case 192: sys_return(c, fpathconf((int)A(0), (int)A(1))); return;
    case 79: { /* getgroups(n, list) */
        /* (this Mac's user can be in more than 64) */
        gid_t g[1024];
        int n = getgroups(1024, g), k;
        if (n < 0) {
            sys_return(c, -1);
            return;
        }
        /* (more groups than the caller has room for - 10.6 had at most 16, this Mac's user is in more: Python's
           os.getgroups() failed with EINVAL): the first ones, as many as fit */
        if (A(0)) {
            if ((int)A(0) < n) n = (int)A(0);
            for (k = 0; k < n; k++) st32(A(1) + 4 * (u32)k, g[k]);
        }
        ret_ok(c, (u32)n);
        return;
    }
    /* audit_session_self */
    case 428: ret_ok(c, 0); return;
    case 427: { /* fsgetpath(buf, size, fsid *, u64 objid) */
        fsid_t fs;
        char b[MAXPATHLEN];
        ssize_t n;
        fs.val[0] = (s32)ld32(A(2));
        fs.val[1] = (s32)ld32(A(2) + 4);
        n = fsgetpath_sysid(b, sizeof b, &fs, A64(3));
        TR(1, "[sys] fsgetpath(fsid %08x:%08x, objid %llx) -> %zd %s\n", fs.val[0], fs.val[1],
            (unsigned long long)(A64(3)), n, n < 0 ? strerror(errno) : b);
        if (n < 0) {
            sys_return(c, -1);
            return;
        }
        guest_path(b);
        n = (ssize_t)strlen(b) + 1;
        if ((u32)n > A(1)) {
            ret_err(c, ENOSPC);
            return;
        }
        mem_copyout(A(0), b, (size_t)n);
        ret_ok(c, ga_of(n));
        return;
    }
    case 153:
    case 414:
        cgs_store_untrack(ga_of(A(1)), (ga_t)A(2));
        sys_return(c, pread((int)A(0), GPTR(A(1)), A(2), (off_t)A64(3)));
        return;
    case 169: /* csops(pid, op, addr, size) */
        /* The guest program is not code signed in any way 10.6 could check (the host process is ppcx's), so it
           is answered as an unsigned process: CS_OPS_STATUS gives flags 0 (not CS_VALID), CDHASH has none
           (EBADEXEC), PIDOFFSET the slice's offset, as 10.6 answered an unsigned program (measured there). ENOSYS
           before: SecCodeCopySelf failed with 100078 (UNIX ENOSYS) where 10.6 gave a code object whose check says
           errSecCSUnsigned (misc3q). Other processes' status: ESRCH unless it is ours. PPCX_NO_CSOPS=1: ENOSYS. */
        TR(1, "[sys] csops(pid %d, op %llu, size %llu)\n", (int)A(0), (u64)A(1), (u64)A(3));
        if (getenv("PPCX_NO_CSOPS")) {
            ret_err(c, ENOSYS);
            return;
        }
        if (A(0) && (pid_t)A(0) != getpid()) {
            ret_err(c, ESRCH);
            return;
        }
        /* CS_OPS_STATUS */
        if (A(1) == 0) {
            if (!A(2) || A(3) < 4) {
                ret_err(c, EINVAL);
                return;
            }
            st32(A(2), 0);
            ret_ok(c, 0);
            return;
        }
        /* MARKINVALID / MARKHARD / MARKKILL: nothing to mark */
        if (A(1) == 1 || A(1) == 2 || A(1) == 3) {
            ret_ok(c, 0);
            return;
        }
        if (A(1) == 6 && A(2) && A(3) >= 8) { /* CS_OPS_PIDOFFSET: the main executable's slice */
            u32 off = 0, h[2], a[5], k;
            int fd = open(g_exe_path, O_RDONLY);
            if (fd >= 0 && pread(fd, h, 8, 0) == 8 && __builtin_bswap32(h[0]) == 0xcafebabeu) /* fat: the ppc slice */
                for (k = 0; k < __builtin_bswap32(h[1]) && k < 32; k++)
                    if (pread(fd, a, 20, 8 + 20 * k) == 20 &&
                        __builtin_bswap32(a[0]) == (WSZ == 8 ? 0x01000012u : 18u)) {
                        off = __builtin_bswap32(a[2]);
                        break;
                    }
            if (fd >= 0) close(fd);
            TR(1, "[sys] csops PIDOFFSET: %s at %u\n", g_exe_path, off);
            st32(A(2), 0);
            st32(A(2) + 4, off);
            ret_ok(c, 0);
            return;
        }
        /* CS_OPS_PIDPATH (10.6: EPERM) */
        if (A(1) == 4) {
            ret_err(c, EPERM);
            return;
        }
        /* CS_OPS_CDHASH of an unsigned program */
        if (A(1) == 5) {
            ret_err(c, EBADEXEC);
            return;
        }
        ret_err(c, EINVAL);
        return;
    case 188:
    case 190: {
        const char *hp = media_fetch_p((num == 188 ? sys_path : sys_lpath)(GSTR(0), p1, sizeof p1));
        if (((num == 188 || is_data_self_link(hp)) ? stat : lstat)(hp, &st))
            sys_return(c, -1);
        else {
            put_stat(ga_of(A(1)), &st);
            ret_ok(c, 0);
        }
        return;
    }
    case 189:
        if (fstat((int)A(0), &st))
            sys_return(c, -1);
        else {
            put_stat(ga_of(A(1)), &st);
            ret_ok(c, 0);
        }
        return;
    /* The *_extended calls (10.6's, with a kauth filesec for ACLs): copyfile(3) begins with stat64_extended /
       lstat64_extended, which had no case (ENOSYS) - NSFileManager's copyItemAtPath and every copyfile failed
       ("Function not implemented", tests/ppc/cocoaq). Done as the plain calls; no ACL is reported (the filesec
       size is 0) and one passed in is not applied. PPCX_NO_EXTSTAT=1: ENOSYS, as before. */
    /* (l/f)stat_extended, (l/f)stat64_extended (path|fd, stat, xsec, size_t *xsec_size) */
    case 279:
    case 280:
    case 281:
    case 341:
    case 342:
    case 343: {
        int is64 = num >= 341, k = (int)num - (is64 ? 341 : 279);
        if (getenv("PPCX_NO_EXTSTAT")) {
            ret_err(c, ENOSYS);
            return;
        }
        /* the ACL too (this Mac's stat64_extended), as 10.6 gave it */
        if (!getenv("PPCX_NO_ACL") && A(2) && A(3) && mem_mapped(A(3), WSZ)) {
            static u8 hx[44 + 24 * XSEC_MAXACE * 2];
            static pthread_mutex_t xmu = PTHREAD_MUTEX_INITIALIZER;
            size_t hsz = sizeof hx;
            int r;
            ga_t gsz = ga_of(ldl(A(3)));
            pthread_mutex_lock(&xmu);
            if (k == 2)
                r = syscall(343, (int)A(0), &st, hx, &hsz);
            else
                r = syscall(k == 0 ? 341 : 342, (k == 0 ? sys_path : sys_lpath)(GSTR(0), p1, sizeof p1), &st, hx, &hsz);
            if (r) {
                pthread_mutex_unlock(&xmu);
                sys_return(c, -1);
                return;
            }
            if (hsz >= 44 && (int)hsz <= (int)sizeof hx && gsz >= ga_of(hsz) && mem_mapped(A(2), ga_of(hsz)))
                xsec_h2g(ga_of(A(2)), hx, (int)hsz);
            pthread_mutex_unlock(&xmu);
            stl(A(3), ga_of(hsz));
            TR(1, "[sys] stat_extended -> filesec %zu bytes\n", hsz);
            if (is64)
                put_stat64(ga_of(A(1)), &st);
            else
                put_stat(ga_of(A(1)), &st);
            ret_ok(c, 0);
            return;
        }
        if (k == 2 ? fstat((int)A(0), &st)
                   : (k == 0 ? stat : lstat)((k == 0 ? sys_path : sys_lpath)(GSTR(0), p1, sizeof p1), &st)) {
            sys_return(c, -1);
            return;
        }
        if (is64)
            put_stat64(ga_of(A(1)), &st);
        else
            put_stat(ga_of(A(1)), &st);
        if (A(3) && mem_mapped(A(3), WSZ)) stl(A(3), 0);
        ret_ok(c, 0);
        return;
    }
    /* chmod_extended / fchmod_extended(path|fd, uid, gid, mode, xsec) */
    case 282:
    case 283: {
        int r = 0;
        int mode = (int)A(3);
        if (getenv("PPCX_NO_EXTSTAT")) {
            ret_err(c, ENOSYS);
            return;
        }
        if (num == 282) sys_path(GSTR(0), p1, sizeof p1); /* (for the chown and the ACL even when the mode stays) */
        if (mode != -1)
            r = num == 282 ? chmod(sys_path(GSTR(0), p1, sizeof p1), (mode_t)(mode & 07777))
                           : fchmod((int)A(0), (mode_t)(mode & 07777));
        { /* (KAUTH_UID_NONE / KAUTH_GID_NONE, -101, leave the owner as it is - acl_set_file passes them; a chown to
             them failed, and with it every ACL change) */
            u32 ou = (u32)A(1), og = (u32)A(2);
            if (ou == 0xffffff9bu) ou = ~0u;
            if (og == 0xffffff9bu) og = ~0u;
            if (!r && ((int)ou != -1 || (int)og != -1))
                r = num == 282 ? chown(p1, (uid_t)ou, (gid_t)og) : fchown((int)A(0), (uid_t)ou, (gid_t)og);
        }
        /* the ACL (acl_set_file, chmodx_np, copyfile): this Mac's chmod_extended
           with the filesec swapped - it was dropped, and acl_set_file failed */
        if (!r && A(4) && !getenv("PPCX_NO_ACL")) {
            int bad;
            void *x = xsec_g2h(ga_of(A(4)), &bad);
            if (bad) {
                ret_err(c, EINVAL);
                return;
            }
            if (num == 282)
                r = syscall(282, p1, KAUTH_UID_NONE_, KAUTH_UID_NONE_, -1, x);
            else
                r = syscall(283, (int)A(0), KAUTH_UID_NONE_, KAUTH_UID_NONE_, -1, x);
            TR(1, "[sys] chmod_extended filesec -> %d (errno %d)\n", r, r ? errno : 0);
            if ((uintptr_t)x > 1) free(x);
        }
        sys_return(c, r);
        return;
    }
    /* open_extended(path, flags, uid, gid, mode, xsec) */
    case 277: {
        int r;
        if (getenv("PPCX_NO_EXTSTAT")) {
            ret_err(c, ENOSYS);
            return;
        }
        r = open(sys_path(GSTR(0), p1, sizeof p1), (int)A(1), (int)(A(4) & 07777));
        TR(1, "[sys] open_extended %s -> %d\n", p1, r);
        sys_return(c, r);
        return;
    }
    /* umask_extended(newmask, xsec) */
    case 278: ret_ok(c, (u32)umask((mode_t)A(0))); return;
    /* mkfifo_extended(path, uid, gid, mode, xsec) */
    case 291: sys_return(c, mkfifo(ab_path(GSTR(0), p1, sizeof p1), (mode_t)(A(3) & 07777))); return;
    /* mkdir_extended(path, uid, gid, mode, xsec) */
    case 292: sys_return(c, mkdir(ab_path(GSTR(0), p1, sizeof p1), (mode_t)(A(3) & 07777))); return;
    case 338:
    case 340: {
        const char *hp = media_fetch_p((num == 338 ? sys_path : sys_lpath)(GSTR(0), p1, sizeof p1));
        if (((num == 338 || is_data_self_link(hp)) ? stat : lstat)(hp, &st)) {
            int e_ = errno;
            TR(1, "[sys] stat64 %s -> errno %d\n", p1, e_);
            errno = e_;
            sys_return(c, -1);
        } else {
            put_stat64(ga_of(A(1)), &st);
            ret_ok(c, 0);
        }
        return;
    }
    case 339:
        if (fstat((int)A(0), &st))
            sys_return(c, -1);
        else {
            put_stat64(ga_of(A(1)), &st);
            ret_ok(c, 0);
        }
        return;
    case 194: {
        struct rlimit rl;
        if (getrlimit((int)A(0), &rl)) {
            sys_return(c, -1);
            return;
        }
        if (rl.rlim_cur > 0x7fffffffffffffffull) rl.rlim_cur = 0x7fffffffffffffffull;
        if (((int)A(0) & 0xfff) == RLIMIT_NOFILE && g_nofile_soft) rl.rlim_cur = g_nofile_soft;
        st64(A(1), rl.rlim_cur);
        st64(A(1) + 8, rl.rlim_max);
        ret_ok(c, 0);
        return;
    }
    /* setrlimit: open files, core size, CPU time, file size and processes are this Mac's (they were
       accepted and ignored: a tool raising its descriptor limit still got EMFILE at 256). A lower
       open-file limit than ppcx has is only remembered (its own descriptors must not run out); the
       address-space, data, stack and memory limits stay accepted and ignored (they would limit
       ppcx's 4 GB guest mapping). PPCX_NO_SETRLIMIT=1: all accepted and ignored. */
    case 195: {
        /* (10.6 libc adds _RLIMIT_POSIX_FLAG, 0x1000) */
        int res = (int)A(0) & 0xfff;
        struct rlimit rl, cur;
        u64 sc, mx;
        if (!mem_mapped(A(1), 16)) {
            ret_err(c, EFAULT);
            return;
        }
        sc = (u64)ld32(A(1)) << 32 | ld32(A(1) + 4);
        mx = (u64)ld32(A(1) + 8) << 32 | ld32(A(1) + 12);
        if (sc > mx) {
            ret_err(c, EINVAL);
            return;
        }
        if (getenv("PPCX_NO_SETRLIMIT") || (res != RLIMIT_NOFILE && res != RLIMIT_CORE && res != RLIMIT_CPU &&
                                               res != RLIMIT_FSIZE && res != RLIMIT_NPROC)) {
            ret_ok(c, 0);
            return;
        }
        if (getrlimit(res, &cur)) {
            sys_return(c, -1);
            return;
        }
        if (res == RLIMIT_NOFILE) {
            if (sc < cur.rlim_cur) {
                g_nofile_soft = sc;
                ret_ok(c, 0);
                return;
            }
            /* (never below ppcx's hard limit) */
            g_nofile_soft = 0;
            rl.rlim_max = mx < cur.rlim_max ? cur.rlim_max : mx;
            if (sc > OPEN_MAX) sc = OPEN_MAX;
        } else
            rl.rlim_max = mx;
        rl.rlim_cur = sc;
        sys_return(c, setrlimit(res, &rl));
        return;
    }
    case 197: {
        s64 r = do_mmap(c);
        sys_return(c, r < 0 ? -1 : (s64)canon((u64)r));
        return;
    }
    case 93:
    case 407: sys_return(c, do_select(c)); return;
    case 97:
    case 98:
    case 409:
    case 104:
    case 106:
    case 30:
    case 404:
    case 31:
    case 32:
    case 133:
    case 413:
    case 29:
    case 403:
    /* BSD sockets */
    /* select, select_nocancel */
    case 28:
    case 402:
    case 27:
    case 401:
    case 105:
    case 118:
    case 134:
    case 135: sys_return(c, do_socket(c, (int)num)); return;
    case 199: { /* (a directory's sorted listing starts again when the guest seeks it back to its start) */
        off_t o = (off_t)A64(1);
        extern void attr_dir_seek(int, off_t, int);
        attr_dir_seek((int)A(0), o, (int)AS(3));
        ret64(c, lseek((int)A(0), o, (int)AS(3)));
        return;
    }
    case 202: sys_return(c, do_sysctl(c)); return;
    /* shared_region_check_np: none */
    case 294: ret_err(c, EINVAL); return;
    case 327: ret_ok(c, (u32)issetugid()); return;
    case 157: {
        struct statfs f;
        if (statfs(sys_path(GSTR(0), p1, sizeof p1), &f)) {
            sys_return(c, -1);
            return;
        }
        fix_rdonly(&f, p1);
        fix_browse(&f);
        root_merge(&f);
        put_statfs32(ga_of(A(1)), &f);
        ret_ok(c, 0);
        return;
    }
    case 158: {
        struct statfs f;
        if (fstatfs((int)A(0), &f)) {
            sys_return(c, -1);
            return;
        }
        if (fcntl((int)A(0), F_GETPATH, p1)) p1[0] = 0;
        fix_rdonly(&f, p1);
        fix_browse(&f);
        root_merge(&f);
        put_statfs32(ga_of(A(1)), &f);
        ret_ok(c, 0);
        return;
    }
    case 345: {
        struct statfs f;
        if (statfs(sys_path(GSTR(0), p1, sizeof p1), &f)) {
            sys_return(c, -1);
            return;
        }
        fix_rdonly(&f, p1);
        fix_browse(&f);
        root_merge(&f);
        put_statfs64(ga_of(A(1)), &f);
        ret_ok(c, 0);
        return;
    }
    case 346: {
        struct statfs f;
        if (fstatfs((int)A(0), &f)) {
            sys_return(c, -1);
            return;
        }
        if (fcntl((int)A(0), F_GETPATH, p1)) p1[0] = 0;
        fix_rdonly(&f, p1);
        fix_browse(&f);
        root_merge(&f);
        put_statfs64(ga_of(A(1)), &f);
        ret_ok(c, 0);
        return;
    }
    case 15: sys_return(c, chmod(sys_path(GSTR(0), p1, sizeof p1), (mode_t)A(1))); return;
    /* calls that had no case and failed with ENOSYS (Snow Leopard's Python under ppcx: os.link, os.symlink, os.fchmod,
       os.mkfifo, os.getpgid, os.killpg, os.nice ...) */
    case 9: sys_return(c, link(sys_path(GSTR(0), p1, sizeof p1), sys_path(GSTR(1), p2, sizeof p2))); return;
    /* (the link's text as given) */
    case 57: sys_return(c, symlink(GSTR(0), sys_lpath(GSTR(1), p1, sizeof p1))); return;
    case 364: sys_return(c, lchown(sys_lpath(GSTR(0), p1, sizeof p1), (uid_t)A(1), (gid_t)A(2))); return;
    case 123: sys_return(c, fchown((int)A(0), (uid_t)A(1), (gid_t)A(2))); return;
    case 124: sys_return(c, fchmod((int)A(0), (mode_t)A(1))); return;
    case 132: sys_return(c, mkfifo(sys_path(GSTR(0), p1, sizeof p1), (mode_t)A(1))); return;
    case 81: ret_ok(c, (u32)getpgrp()); return;
    case 89: ret_ok(c, (u32)getdtablesize()); return;
    case 82: sys_return(c, setpgid((pid_t)A(0), (pid_t)A(1))); return;
    case 151: {
        pid_t g = getpgid((pid_t)A(0));
        if (g < 0) {
            sys_return(c, -1);
            return;
        }
        ret_ok(c, (u32)g);
        return;
    }
    case 147: {
        pid_t g = setsid();
        if (g < 0) {
            sys_return(c, -1);
            return;
        }
        ret_ok(c, (u32)g);
        return;
    }
    case 100: {
        int pr;
        errno = 0;
        pr = getpriority((int)A(0), (id_t)A(1));
        if (pr == -1 && errno) {
            sys_return(c, -1);
            return;
        }
        ret_ok(c, (u32)pr);
        return;
    }
    case 96: sys_return(c, setpriority((int)A(0), (id_t)A(1), (int)A(2))); return;
    case 131: sys_return(c, flock((int)A(0), (int)A(1))); return;
    case 36:
        sync();
        ret_ok(c, 0);
        return;
    case 200: sys_return(c, truncate(sys_path(GSTR(0), p1, sizeof p1), (off_t)A64(1))); return;
    /* fdatasync */
    case 187: sys_return(c, fsync((int)A(0))); return;
    case 203: sys_return(c, mlock(GPTR(A(0)), (size_t)A(1))); return;
    case 204: sys_return(c, munlock(GPTR(A(0)), (size_t)A(1))); return;
    case 61: sys_return(c, chroot(sys_path(GSTR(0), p1, sizeof p1))); return;
    /* chflags */
    case 34: sys_return(c, chflags(sys_path(GSTR(0), p1, sizeof p1), (unsigned)A(1))); return;
    /* fchflags */
    case 35: sys_return(c, fchflags((int)A(0), (unsigned)A(1))); return;
    /* utimes(path, tv[2]) / futimes(fd, tv[2]): 32-bit timevals, or 0 for now
       (Python's os.utime, shutil.copystat: "Function not implemented") */
    case 138:
    case 139: {
        struct timeval tv[2];
        int k;
        for (k = 0; k < 2 && A(1); k++) get_tv(ga_of(A(1)) + TVSZ * (u32)k, &tv[k]);
        if (num == 138)
            sys_return(c, utimes(sys_path(GSTR(0), p1, sizeof p1), A(1) ? tv : 0));
        else
            sys_return(c, futimes((int)A(0), A(1) ? tv : 0));
        return;
    }
    case 16: sys_return(c, chown(sys_path(GSTR(0), p1, sizeof p1), (uid_t)A(1), (gid_t)A(2))); return;
    case 142: {
        uuid_t u;
        struct timespec ts = {0, 0};
        if (gethostuuid(u, &ts)) {
            sys_return(c, -1);
            return;
        }
        mem_copyout(A(0), u, 16);
        ret_ok(c, 0);
        return;
    }
    case 220: /* getattrlist */
        if (A(4) & 1 /* FSOPT_NOFOLLOW */) {
            const char *hp = sys_lpath(GSTR(0), p1, sizeof p1);
            if (is_data_self_link(hp)) c->gpr[7] &= ~1u;
            sys_return(c, attr_get(c, hp, -1));
            return;
        }
        sys_return(c, attr_get(c, sys_path(GSTR(0), p1, sizeof p1), -1));
        return;
    /* setattrlist */
    case 221: sys_return(c, attr_set(c, sys_path(GSTR(0), p1, sizeof p1), -1)); return;
    /* exchangedata(path1, path2, options) */
    case 223: {
        /* APFS has no exchangedata: Snow Leopard's FSpExchangeFiles / FSExchangeObjects failed, and Word could not
           save ("Word Work File D_2: a naming or permissions error"). The contents (data and resource forks)
           change places in place, as liboah does: each file keeps its name and file ID (Word then deletes its
           work file by ID, so a rename swap would delete the document). */
        char p2[PATH_MAX], t[PATH_MAX + 32];
        int r, e, lost = 0;
        sys_path(GSTR(0), p1, sizeof p1);
        sys_path(GSTR(1), p2, sizeof p2);
        snprintf(t, sizeof t, "%s.ppcx-xchg", p2);
        unlink(t);
        /* (a copy that fails half way - a full disk - is undone, and where that fails too, the copy of the first
           file stays beside the second: it may be the only one of the user's document) */
        if (!(r = copy_contents(p1, t))) {
            if ((r = copy_contents(p2, p1))) {
                e = errno;
                lost = copy_contents(t, p1);
                errno = e;
            } else if ((r = copy_contents(t, p2))) {
                e = errno;
                lost = copy_contents(p1, p2) || copy_contents(t, p1);
                errno = e;
            }
        }
        e = errno;
        if (!lost) unlink(t);
        errno = e;
        TR(1, "[sys] exchangedata(%s, %s) -> %d\n", p1, p2, r);
        sys_return(c, r ? -1 : 0);
        return;
    }
    /* fgetattrlist */
    case 228: sys_return(c, attr_get(c, 0, (int)A(0))); return;
    /* fsetattrlist */
    case 229: sys_return(c, attr_set(c, 0, (int)A(0))); return;
    case 222: {
        s64 r;
        if (attr_getdirentries(c, &r))
            sys_return(c, -1);
        else
            sys_return(c, r);
        return;
    }
    /* getfsstat(buf, size, flags): the old 272-byte statfs (Zoo
       Tycoon 2's getmntinfo looking for its disc: "not implemented") */
    case 18: {
        int n = getfsstat(0, 0, MNT_NOWAIT), k, m;
        struct statfs *f;
        if (n < 0) {
            sys_return(c, -1);
            return;
        }
        if (!A(0)) {
            ret_ok(c, (u32)(root_merge_on() && n > 0 ? n - 1 : n));
            return;
        }
        f = calloc((size_t)n + 1, sizeof *f);
        m = getfsstat(f, (int)((size_t)(n + 1) * sizeof *f), (int)A(2));
        {
            int o = 0;
            for (k = 0; k < m; k++) {
                if (root_merge_on() && !strcmp(f[k].f_mntonname, "/System/Volumes/Data")) continue;
                if (macos_own_mount(&f[k])) continue;
                if ((u32)(o + 1) * STATFS_SIZE > A(1)) break;
                fix_rdonly(&f[k], 0);
                fix_browse(&f[k]);
                root_merge(&f[k]);
                put_statfs32(ga_of(A(0)) + STATFS_SIZE * (u32)o, &f[k]);
                o++;
            }
            free(f);
            ret_ok(c, (u32)o);
            return;
        }
    }
    case 347: { /* getfsstat64(buf, size, flags) */
        int n = getfsstat(0, 0, MNT_NOWAIT), k, m;
        struct statfs *f;
        if (n < 0) {
            sys_return(c, -1);
            return;
        }
        if (!A(0)) {
            ret_ok(c, (u32)n);
            return;
        }
        f = calloc((size_t)n + 1, sizeof *f);
        m = getfsstat(f, (int)((size_t)(n + 1) * sizeof *f), (int)A(2));
        {
            int o = 0;
            for (k = 0; k < m; k++) {
                /* (one startup disk: "/") */
                if (root_merge_on() && !strcmp(f[k].f_mntonname, "/System/Volumes/Data")) continue;
                if (macos_own_mount(&f[k])) continue;
                if ((u32)(o + 1) * 2168 > A(1)) break;
                fix_rdonly(&f[k], 0);
                fix_browse(&f[k]);
                root_merge(&f[k]);
                put_statfs64(ga_of(A(0)) + 2168 * (u32)o, &f[k]);
                o++;
            }
            free(f);
            ret_ok(c, (u32)o);
            return;
        }
    }
    /* workq_open */
    case 367: ret_ok(c, 0); return;
    /* workq_kernreturn */
    case 368: {
        int e = thr_workq(c, A(0), A(1), A(2), A(3));
        if (e > 0)
            ret_err(c, e);
        else if (!e)
            ret_ok(c, 0);
        return;
    }
    case 362: sys_return(c, kqueue()); return;
    case 363: sys_return(c, do_kevent(c, 0)); return;
    /* kevent64(kq, changes, n, events, n, flags, timeout) */
    case 369: sys_return(c, do_kevent(c, 1)); return;
    case 196: {
        s64 r;
        if (do_getdirentries32(c, &r))
            sys_return(c, -1);
        else
            sys_return(c, r);
        return;
    }
    case 344: {
        s64 r;
        if (do_getdirentries64(c, &r))
            sys_return(c, -1);
        else
            sys_return(c, r);
        return;
    }
    /* bsdthread_register(threadstart, wqthread, pthsize) */
    case 366:
        thr_register(A(0), A(1), ga_of(A(2)));
        ret_ok(c, 0);
        return;
    /* thread_selfid */
    case 372: ret_ok(c, (u32)pthread_mach_thread_np(pthread_self())); return;
    case 136:
        sys_return(c, mkdir(nr_path(ab_path(GSTR(0), p1, sizeof p1), p3, sizeof p3, 0), (mode_t)A(1)));
        return;
    case 128: {
        int gpr_merge(const char *, const char *);
        const char *gf = ab_path(GSTR(0), p1, sizeof p1), *gt = ab_path(GSTR(1), p2, sizeof p2),
                   *f = nr_path(gf, p3, sizeof p3, 1), *t = nr_path(gt, p4, sizeof p4, 0);
        int r, e;
        if (gpr_merge(f, t)) {
            ret_ok(c, 0);
            return;
        }
        r = rename(f, t);
        e = errno;
        if (!r) {
            drop_shadow(gf, f);
            drop_shadow(gt, t);
        }
        errno = e;
        sys_return(c, r);
        return;
    }
    case 42: {
        int fds[2];
        if (pipe(fds)) {
            sys_return(c, -1);
            return;
        }
        c->gpr[4] = (u32)fds[1];
        ret_ok(c, (u32)fds[0]);
        return;
    }
    case 37:
        /* (a signal to itself - abort - in a debugged program: this thread's, dbg.h) */
        {
            extern int g_dbg;
            int dbg_stop_of(int, int), s = (int)A(1), sig_self(u32, int);
            if (g_dbg && (pid_t)A(0) == getpid() && s > 0 && s < 32 && s != SIGKILL && s != SIGSTOP) {
                sig_self(c->thread_port, s);
                ret_ok(c, 0);
                return;
            }
            if ((s == SIGSTOP || s == SIGCONT) && dbg_stop_of((int)A(0), s)) {
                ret_ok(c, 0);
                return;
            }
        }
        sys_return(c, kill((pid_t)A(0), (int)A(1)));
        return;
    case 95: sys_return(c, fsync((int)A(0))); return;
    case 201: sys_return(c, ftruncate((int)A(0), (off_t)A64(1))); return;
    case 117: {
        struct rusage ru;
        if (getrusage((int)A(0), &ru)) {
            sys_return(c, -1);
            return;
        }
        if (!mem_mapped(A(1), 18 * WSZ)) {
            ret_err(c, EFAULT);
            return;
        }
        /* (maxrss and the counters as wait4 gives them: they were left 0 - tests/ppc/thq2) */
        put_rusage(ga_of(A(1)), &ru);
        ret_ok(c, 0);
        return;
    }
    /* mincore(addr, len, vec): this Mac's residency, a byte a guest page */
    case 78: {
        ga_t a = ga_of(A(0)) & ~(ga_t)0xfffu, len = (ga_t)A(1) + (ga_of(A(0)) & 0xfffu);
        u32 np = (len + 0xfff) / 0x1000, k;
        size_t hp = (size_t)getpagesize();
        uintptr_t h0, h1;
        char *hv;
        if (!len || !mem_mapped(a, len) || !mem_mapped(A(2), np)) {
            ret_err(c, ENOMEM);
            return;
        }
        h0 = (uintptr_t)GPTR(a) & ~(uintptr_t)(hp - 1);
        h1 = ((uintptr_t)GPTR(a) + len + hp - 1) & ~(uintptr_t)(hp - 1);
        if (!(hv = malloc((h1 - h0) / hp))) {
            ret_err(c, ENOMEM);
            return;
        }
        if (mincore((void *)h0, h1 - h0, hv)) {
            int e = errno;
            free(hv);
            ret_err(c, e);
            return;
        }
        for (k = 0; k < np; k++) ((u8 *)GPTR(A(2)))[k] = (u8)hv[((uintptr_t)GPTR(a + k * 0x1000) - h0) / hp];
        free(hv);
        ret_ok(c, 0);
        return;
    }
    case 250: { /* minherit(addr, len, inherit) */
        /* Accepted. The guest's pages share this Mac's larger pages with their neighbours, so a page's
           inheritance cannot be set alone; VM_INHERIT_SHARE (0) is applied when the range covers whole host
           pages (a block mapped for sharing with a child). It was ENOSYS. */
        size_t hp = (size_t)getpagesize();
        uintptr_t h = (uintptr_t)GPTR(A(0));
        if (!A(1) || !mem_mapped(A(0), A(1))) {
            ret_err(c, ENOMEM);
            return;
        }
        if (A(2) > 2) {
            ret_err(c, EINVAL);
            return;
        }
        if (A(2) == 0 && !(h & (hp - 1)) && !(A(1) & (hp - 1))) (void)minherit((void *)h, A(1), VM_INHERIT_SHARE);
        ret_ok(c, 0);
        return;
    }
    case 381: { /* __mac_syscall(policy, call, arg) */
        /* Snow Leopard's quarantine library marks the files a quarantined app writes through the "Quarantine"
           policy (after setting the com.apple.quarantine attribute itself with setxattr). Unimplemented, the
           File Manager failed the save with ioErr (-36) and deleted the new file: on a new Mac every app the
           user had downloaded (quarantined) could not save a document. The policy call is answered as done;
           any other policy is still ENOSYS. PPCX_NO_QTNMAC=1: as before. */
        const char *pol = A(0) && mem_mapped(A(0), 1) ? GSTR(0) : "";
        if (!strcmp(pol, "Quarantine") && !getenv("PPCX_NO_QTNMAC")) {
            TR(1, "[sys] __mac_syscall(Quarantine, %llu): done\n", (u64)A(1));
            ret_ok(c, 0);
            return;
        }
        /* "Sandbox": sandbox_check (call 2: is this process sandboxed / may it do X) and sandbox_init. 10.6's
           AddressBook asks sandbox_check on every open and logged "sandbox_check error: Function not implemented"
           twice per call. A PowerPC process is not sandboxed: allowed. PPCX_NO_SANDBOXMAC=1: ENOSYS. */
        if (!strcmp(pol, "Sandbox") && !getenv("PPCX_NO_SANDBOXMAC")) {
            TR(1, "[sys] __mac_syscall(Sandbox, %llu): not sandboxed\n", (u64)A(1));
            ret_ok(c, 0);
            return;
        }
        if (!strcmp(pol, "mb")) {
            sys_return(c, mac_mb(A(1), ga_of(A(2))));
            TR(1, "[sys] __mac_syscall(mb, %llu)\n", (u64)A(1));
            return;
        }
        TR(1, "[sys] __mac_syscall(%s, %llu): not implemented\n", pol, (u64)A(1));
        ret_err(c, ENOSYS);
        return;
    }
    /* access_extended(entries, size, int *results, uid) */
    case 284: {
        /* (the File Manager asks it before writing; unimplemented it answered ENOSYS) struct accessx_descriptor:
           name offset, flags, two pad words - 16 bytes each, the names after them; an offset of 0 repeats the
           previous name. Each entry is checked with this Mac's access(): read, write (and delete, append, the
           attribute and ACL rights) or execute/search. */
        ga_t buf = ga_of(A(0)), size = (ga_t)A(1), res = ga_of(A(2));
        u32 n, k, first, prev = 0;
        char pb[1100];
        if (!buf || size < 16 || size > 65536 || !mem_mapped(buf, size) || !res) {
            ret_err(c, EINVAL);
            return;
        }
        first = ld32(buf);
        n = first >= 16 && first <= size ? first / 16 : 1;
        if (!mem_mapped(res, 4 * n)) {
            ret_err(c, EFAULT);
            return;
        }
        for (k = 0; k < n; k++) {
            u32 off = ld32(buf + 16 * k), fl = ld32(buf + 16 * k + 4);
            int mode = 0, r;
            if (off) prev = off;
            if (!prev || prev >= size) {
                st32(res + 4 * k, (u32)EINVAL);
                continue;
            }
            /* R_OK _READ_OK _RATTR_OK _REXT_OK _RPERM_OK */
            if (fl & (4 | (1u << 9) | (1u << 15) | (1u << 17) | (1u << 19))) mode |= R_OK;
            if (fl & (2 | (1u << 10) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 16) | (1u << 18) | (1u << 20) |
                         (1u << 21)))
                mode |= W_OK;
            if (fl & (1 | (1u << 11))) mode |= X_OK;
            r = access(sys_path((const char *)GPTR(buf + prev), pb, sizeof pb), mode ? mode : F_OK);
            st32(res + 4 * k, r ? (u32)errno : 0);
        }
        ret_ok(c, 0);
        return;
    }
    }
    (void)p2;
    TR(1, "[sys] system call %d is not implemented\n", num);
    if (g_trace) fprintf(stderr, "ppcx: system call %d not implemented (pc %08x)\n", num, c->pc);
    ret_err(c, ENOSYS);
}

/* Launch Services seeding (lsregister -seed, which the guest coreservicesd starts while its database is unseeded)
   walks the whole disk by volume id and inode (/.vol/dev/ino). Under today's macOS opening the user's Desktop,
   Documents, Downloads, Pictures, Music, Movies, other apps' data in ~/Library or another volume asks the user
   for permission for "ppcx" - prompts for Photos and Apple Music nobody asked for, after every update of ppcx
   (its ad-hoc signature changes), for any user's home it reaches. While a prompt waits, open() blocks: the seed never
   ended and coreservicesd started another every few minutes (seven hung on GG after an hour). The seeding scan skips
   those places (EPERM, as if refused); applications are not kept there. PPCX_SEED_TCC=1: it opens them as before. */

static int vol_resolve(const char *hp, char *rp, size_t n) {
    unsigned long long dev, ino;
    int m = 0, cnt, k, found = 0;
    struct statfs *mnt;
    fsid_t fs;
    if (!hp || strncmp(hp, "/.vol/", 6)) return 0;
    if (sscanf(hp + 6, "%llu/%llu%n", &dev, &ino, &m) != 2) return 0;
    cnt = getmntinfo(&mnt, MNT_NOWAIT);
    for (k = 0; k < cnt; k++)
        if ((unsigned long long)(unsigned)mnt[k].f_fsid.val[0] == dev) {
            fs = mnt[k].f_fsid;
            found = 1;
            break;
        }
    if (!found || fsgetpath(rp, n, &fs, ino) < 0) return 0;
    if (hp[6 + m]) strlcat(rp, hp + 6 + m, n);
    return 1;
}

/* Is hp in a folder that macOS protects (Documents, Pictures, ...) or on another volume? Asked for lsregister and
   Installer VISE's installers only, which look through the whole disk: they skip it, or macOS would ask the user
   about each one. Any program with "Installer" in its path counted as one: Adobe CS2's could not list its own bundle
   on its disc ("No Info.plist file in application bundle"). "Installer" is asked of CFM programs only now, as VISE's
   are, and an installer reads the folder it is in, its own disk and read-only ones (its other discs). */
int seed_skip(const char *hp) {
    static int on = -1;
    static char home[PATH_MAX], instdir[PATH_MAX];
    static const char *const sub[] = {"Desktop", "Documents", "Downloads", "Pictures", "Music", "Movies", "Public",
        "Library/Mail", "Library/Messages", "Library/Safari", "Library/Calendars", "Library/Containers",
        "Library/Group Containers", "Library/Mobile Documents", "Library/Application Support/AddressBook",
        "Library/Application Support/CallHistoryDB", "Library/Reminders", "Library/HomeKit", "Library/Cookies",
        "Library/Metadata", "Library/Suggestions", "Library/IdentityServices", "Library/Accounts",
        "Library/Application Support/com.apple.TCC", "Library/Daemon Containers", "Library/Biome", "Library/Trial",
        "Library/Photos", "Library/Autosave Information", "Library/Caches", "Library/Developer", "Library/CloudStorage",
        ".Trash", ".gemini", 0};
    char rp[PATH_MAX];
    const char *p = hp;
    size_t hl;
    int i;
    if (on < 0) {
        const char *b = strrchr(g_exe_path, '/'), *ge = getenv("OAH_GUEST_EXE"), *h = getenv("HOME");
        struct passwd *pw;
        int is_lsreg = b && !strcmp(b + 1, "lsregister") && !getenv("PPCX_SEED_TCC");
        int is_cfm = b && !strcmp(b + 1, "LaunchCFMApp");
        int is_vise = !getenv("PPCX_VISE_FULLSCAN") && ((ge && ((is_cfm && strstr(ge, "Installer")) || strstr(ge, "VISE"))) ||
                                                           (b && strstr(b + 1, "VISE")));
        on = is_lsreg ? 1 : (is_vise ? 2 : 0);
        if (!h || !*h) h = (pw = getpwuid(getuid())) ? pw->pw_dir : "";
        snprintf(home, sizeof home, "%s", h);
        if (is_vise && ge && *ge) {
            char *sl;
            snprintf(instdir, sizeof instdir, "%s", ge);
            if ((sl = strstr(instdir, ".app/Contents/"))) *sl = 0; /* (the folder that the bundle is in) */
            if ((sl = strrchr(instdir, '/'))) *sl = 0;
        }
    }
    if (!on || !hp) return 0;
    if (!strncmp(hp, "/.vol/", 6)) { /* /.vol/<dev>/<inode>[/rest]: its path, without opening it */
        if (!vol_resolve(hp, rp, sizeof rp)) return 0;
        p = rp;
    }
    /* allow opening the installer's own folder/files, but still skip scanning ~/Downloads etc. */
    if (on == 2 && instdir[0]) {
        size_t il = strlen(instdir), pl = strlen(p);
        if (pl >= il && !strncmp(p, instdir, il) && (pl == il || p[il] == '/')) return 0;
    }
    if (!strncmp(p, "/System/Volumes/Data/", 21)) p += 20;
    if (!strncmp(p, "/Volumes/", 9)) {
        char r2[PATH_MAX];
        struct statfs sf;
        size_t vl = 9 + strcspn(p + 9, "/");
        if (on == 2 && ((!strncmp(p, instdir, vl) && (!instdir[vl] || instdir[vl] == '/')) ||
                           (!statfs(p, &sf) && (sf.f_flags & MNT_RDONLY))))
            return 0;
        return !(realpath(p, r2) && !strcmp(r2, "/"));
    }
    /* any user's folders (the scan can reach other home directories as well) */
    if (!strncmp(p, "/Users/", 7) && strchr(p + 7, '/'))
        hl = (size_t)(strchr(p + 7, '/') - p);
    else {
        hl = strlen(home);
        if (!hl || strncmp(p, home, hl) || p[hl] != '/') return 0;
    }
    for (i = 0; sub[i]; i++) {
        size_t sl = strlen(sub[i]);
        if (!strncmp(p + hl + 1, sub[i], sl) && (!p[hl + 1 + sl] || p[hl + 1 + sl] == '/')) return 1;
    }
    return 0;
}

/* The global preferences domain (.GlobalPreferences.plist, and ByHost/.GlobalPreferences.<host>.plist): 10.6's
   CFPreferences writes a domain by writing the whole dictionary to a temporary file and renaming it over the
   plist. Today cfprefsd owns these files: a PowerPC app's save panel (NSNavRecentPlaces and the like are global)
   replaced the file with the dictionary the app had read, which can drop a value another app had just set
   through cfprefsd, and lost the file's extended attributes. The guest's new dictionary is applied through this
   Mac's CFPreferences instead, key by key where it differs (keys the guest no longer has are left: they may be
   other apps' new ones), and the temporary file removed. App domains are still written by the guest.
   PPCX_NO_GPREFS=1: the rename, as before. */
int gpr_merge(const char *from, const char *to) {
    static int on = -1;
    const char *h = getenv("HOME"), *base;
    char pre[PATH_MAX], bh[PATH_MAX];
    CFStringRef host = NULL;
    CFDataRef d;
    CFPropertyListRef pl;
    FILE *fp;
    char *buf;
    size_t n;
    CFIndex i, cnt;
    int applied = 0;
    if (on < 0) on = !getenv("PPCX_NO_GPREFS");
    if (!on || !h || !to || !from) return 0;
    snprintf(pre, sizeof pre, "%s/Library/Preferences/.GlobalPreferences.plist", h);
    snprintf(bh, sizeof bh, "%s/Library/Preferences/ByHost/.GlobalPreferences.", h);
    if (strcmp(to, pre)) {
        if (strncmp(to, bh, strlen(bh))) return 0;
        base = to + strlen(bh);
        if (!strstr(base, ".plist")) return 0;
        host = kCFPreferencesCurrentHost;
    } else
        host = kCFPreferencesAnyHost;
    if (!(fp = fopen(from, "rb"))) return 0;
    buf = malloc(8 << 20);
    n = buf ? fread(buf, 1, 8 << 20, fp) : 0;
    fclose(fp);
    if (!n) {
        free(buf);
        return 0;
    }
    d = CFDataCreate(NULL, (const UInt8 *)buf, (CFIndex)n);
    free(buf);
    pl = d ? CFPropertyListCreateWithData(NULL, d, 0, NULL, NULL) : NULL;
    if (d) CFRelease(d);
    if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID()) {
        if (pl) CFRelease(pl);
        return 0;
    }
    cnt = CFDictionaryGetCount(pl);
    {
        const void **k = malloc(sizeof *k * (size_t)(cnt + 1)), **v = malloc(sizeof *v * (size_t)(cnt + 1));
        CFDictionaryGetKeysAndValues(pl, k, v);
        for (i = 0; i < cnt; i++) {
            CFPropertyListRef cur;
            if (CFGetTypeID(k[i]) != CFStringGetTypeID()) continue;
            cur = CFPreferencesCopyValue(k[i], kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, host);
            if (!cur || !CFEqual(cur, v[i])) {
                CFPreferencesSetValue(k[i], v[i], kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, host);
                applied++;
            }
            if (cur) CFRelease(cur);
        }
        free(k);
        free(v);
    }
    CFPreferencesSynchronize(kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, host);
    CFRelease(pl);
    unlink(from);
    TR(1, "[prefs] global domain%s: %d of %ld values set through cfprefsd\n",
        host == kCFPreferencesCurrentHost ? " (this host)" : "", applied, (long)cnt);
    return 1;
}
