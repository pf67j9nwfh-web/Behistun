/* media.c - Photos and Music in PowerPC apps' media browsers (with native/Behistun Media.app, src/mediabridge).

   10.6's iLifeMediaBrowser (iWork '09's Media browser, iLife '09, and the open panels' Media section) finds
   iPhoto's AlbumData.xml and iTunes' "iTunes Music Library.xml" through ~/Library/Preferences/com.apple.iApps.plist,
   which today's Photos and Music no longer write: the browser said iPhoto and iTunes were not there. Behistun
   Media writes both from PhotoKit and iTunesLibrary, and its own com.apple.iApps.plist; here:
   - a PowerPC app's ~/Library/Preferences/com.apple.iApps.plist (and the temporary siblings CFPreferences
     writes and renames) is ~/Library/Application Support/Behistun/iApps/com.apple.iApps.plist;
   - when iLifeMediaBrowser is loaded, the helper is asked to sync (started with open -g -j if not running);
   - a picture or movie of the bridge's Photos library (Caches/Behistun/Media/Photos/Thumbs or Masters) that a
     PowerPC app looks for and is not there yet is asked of the helper first (exported from Photos: an upright JPEG
     or an H.264 movie), so nothing is copied out of Photos ahead of time but thumbnails.
   PPCX_NO_MEDIABRIDGE=1: none of this (the real com.apple.iApps.plist, as before). */
#include "ppcx.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <spawn.h>
#include <pthread.h>
#include <sys/xattr.h>

static int mb_on = -1;
static char mb_home[1024], mb_app[1100], mb_photos[1200], mb_sock[1200], mb_iapps[1200], mb_prefs[1200];
static size_t mb_hl, mb_pl, mb_fl;

static int mb_init(void) {
    const char *h, *root;
    if (mb_on >= 0) return mb_on;
    h = getenv("HOME");
    root = getenv("PPCX_KCHELPER_ROOT") ? getenv("PPCX_KCHELPER_ROOT") : "/Library/Behistun";
    snprintf(mb_app, sizeof mb_app, "%s/native/Behistun Media.app", root);
    mb_on = h && h[0] == '/' && !getenv("PPCX_NO_MEDIABRIDGE") && access(mb_app, F_OK) == 0;
    if (!mb_on) return 0;
    snprintf(mb_home, sizeof mb_home, "%s", h);
    mb_hl = strlen(mb_home);
    snprintf(mb_photos, sizeof mb_photos, "%s/Library/Caches/Behistun/Media/Photos/", h);
    mb_pl = strlen(mb_photos);
    snprintf(mb_sock, sizeof mb_sock, "%s/Library/Caches/Behistun/Media/.helper.sock", h);
    snprintf(mb_iapps, sizeof mb_iapps, "%s/Library/Application Support/Behistun/iApps/com.apple.iApps.plist", h);
    snprintf(mb_prefs, sizeof mb_prefs, "%s/Library/Preferences/com.apple.iApps.plist", h);
    mb_fl = strlen(mb_prefs);
    return 1;
}

static void *mb_open_thread(void *a) {
    char *argv[] = {(char *)"/usr/bin/open", (char *)"-g", (char *)"-j", (char *)"-a", mb_app, (char *)"--args",
        (char *)"--serve", NULL};
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int st;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char **env = env_without_identity();
    if (posix_spawn(&pid, argv[0], &fa, NULL, argv, env) == 0) { while (waitpid(pid, &st, 0) < 0 && errno == EINTR); }
    posix_spawn_file_actions_destroy(&fa);
    free(env);
    TR(1, "[media] Behistun Media started\n");
    return a;
}

static void mb_start(void) {
    static time_t last;
    pthread_t t;
    time_t now = time(NULL);
    if (now - last < 5) return; /* (one start at a time) */
    last = now;
    if (pthread_create(&t, NULL, mb_open_thread, NULL) == 0) pthread_detach(t);
}

static int mb_connect(void) {
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", mb_sock);
    /* (a helper that quits meanwhile must not end the app) */
    {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
    close(fd);
    return -1;
}

/* a request line to the helper, starting it if need be; 1 when it answered "ok" */
static int mb_ask(const char *req, int start_wait, int answer_wait) {
    int fd = mb_connect(), k;
    char buf[256];
    size_t o = 0;
    struct timeval tv;
    for (k = 0; fd < 0 && k < start_wait * 10; k++) {
        if (k == 0) mb_start();
        usleep(100000);
        fd = mb_connect();
    }
    if (fd < 0) {
        TR(1, "[media] no helper for %s\n", req);
        return 0;
    }
    tv.tv_sec = answer_wait;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    snprintf(buf, sizeof buf, "%s\n", req);
    if (write(fd, buf, strlen(buf)) < 0) {
        close(fd);
        return 0;
    }
    while (o < sizeof buf - 1) {
        ssize_t n = read(fd, buf + o, sizeof buf - 1 - o);
        if (n <= 0) break;
        o += (size_t)n;
        if (memchr(buf, '\n', o)) break;
    }
    close(fd);
    buf[o] = 0;
    TR(1, "[media] %s -> %s", req, o ? buf : "(no answer)\n");
    return !strncmp(buf, "ok", 2);
}

/* iLifeMediaBrowser was loaded: bring the libraries up to date (not waited for) */
static void *mb_sync_thread(void *a) {
    mb_ask("sync", 15, 5);
    return a;
}

void media_note_image(const char *name) {
    pthread_t t;
    static int done;
    if (done || strcmp(name, "iLifeMediaBrowser") || !mb_init()) return;
    done = 1;
    if (pthread_create(&t, NULL, mb_sync_thread, NULL) == 0) pthread_detach(t);
}

/* the stand-ins' inode numbers: a /.vol/<dev>/<id> path (the File Manager's, from an FSRef) names one with no
   folder to tell it by */
static unsigned long long mb_ino[32768];
static pthread_mutex_t mb_imx = PTHREAD_MUTEX_INITIALIZER;

static void mb_note_ino(const char *p) {
    struct stat st;
    unsigned h, i;
    if (stat(p, &st) || !st.st_ino || getxattr(p, "com.behistun.standin", 0, 0, 0, 0) < 0) return;
    h = (unsigned)(st.st_ino * 2654435761u) & 32767;
    pthread_mutex_lock(&mb_imx);
    for (i = 0; i < 32768; i++) {
        unsigned long long *v = &mb_ino[(h + i) & 32767];
        if (*v == st.st_ino) break;
        if (!*v) {
            *v = st.st_ino;
            break;
        }
    }
    pthread_mutex_unlock(&mb_imx);
}

static int mb_has_ino(unsigned long long ino) {
    unsigned h = (unsigned)(ino * 2654435761u) & 32767, i;
    int r = 0;
    pthread_mutex_lock(&mb_imx);
    for (i = 0; i < 32768; i++) {
        unsigned long long v = mb_ino[(h + i) & 32767];
        if (!v) break;
        if (v == ino) {
            r = 1;
            break;
        }
    }
    pthread_mutex_unlock(&mb_imx);
    return r;
}

/* names the helper could not make, not asked again */
static char mb_failed[64][48];
static int mb_nfailed;
static pthread_mutex_t mb_mx = PTHREAD_MUTEX_INITIALIZER;

/* The path for a file the guest names. com.apple.iApps.plist in the user's Preferences leads to Behistun Media's
   own (in t). For a picture of the photo library, Behistun Media is asked for its thumbnail, or a stand-in is made
   for the picture itself; the path stays. Anything else: g. */
const char *media_path(const char *g, char *t, size_t n) {
    const char *rest, *name;
    char id[48], req[96];
    size_t l;
    int i, thumb;
    if (!g || g[0] != '/' || !mb_init() || strncmp(g, mb_home, mb_hl) || g[mb_hl] != '/') return g;
    if (!strncmp(g, mb_prefs, mb_fl) && (!g[mb_fl] || g[mb_fl] == '.')) {
        char d[1200];
        snprintf(t, n, "%s%s", mb_iapps, g + mb_fl);
        snprintf(d, sizeof d, "%s", mb_iapps);
        *strrchr(d, '/') = 0;
        mkdir(d, 0755);
        TR(2, "[media] %s -> %s\n", g, t);
        return t;
    }
    if (strncmp(g, mb_photos, mb_pl)) return g;
    rest = g + mb_pl;
    if (!strncmp(rest, "Thumbs/", 7))
        thumb = 1;
    else if (!strncmp(rest, "Masters/", 8))
        thumb = 0;
    else
        return g;
    name = rest + (thumb ? 7 : 8);
    l = strcspn(name, ".");
    if (!l || l >= sizeof id || strchr(name, '/') || (strcmp(name + l, ".jpg") && strcmp(name + l, ".mov"))) return g;
    if (!thumb) {
        /* A picture itself: a stand-in for now - the thumbnail's JPEG, marked with the com.behistun.standin
           attribute - filled in with the picture (in place: the same file ID, for FSRefs made from it) when a
           PowerPC app opens it (media_fetch). The media browser stats, and asks the sizes of, the items it shows as
           it lists them: exporting on those copied the library as one scrolled, and an empty stand-in was "a file
           with no content" to Pages. */
        if (access(g, F_OK)) {
            char tp[PATH_MAX], q[96];
            int fd, td;
            ssize_t k;
            char buf[65536];
            snprintf(tp, sizeof tp, "%sThumbs/%.*s.jpg", mb_photos, (int)l, name);
            if (access(tp, F_OK)) {
                snprintf(q, sizeof q, "thumb %.*s", (int)l, name);
                mb_ask(q, 5, 10);
            }
            if ((fd = open(g, O_CREAT | O_EXCL | O_WRONLY, 0644)) >= 0) {
                if ((td = open(tp, O_RDONLY)) >= 0) {
                    while ((k = read(td, buf, sizeof buf)) > 0)
                        if (write(fd, buf, (size_t)k) != k) break;
                    close(td);
                }
                fsetxattr(fd, "com.behistun.standin", "1", 1, 0, 0);
                close(fd);
                TR(2, "[media] %s: stand-in\n", g);
            }
        }
        mb_note_ino(g);
        return g;
    }
    if (access(g, F_OK) == 0) return g;
    memcpy(id, name, l);
    id[l] = 0;
    pthread_mutex_lock(&mb_mx);
    for (i = 0; i < mb_nfailed; i++)
        if (!strcmp(mb_failed[i], id) && thumb == (mb_failed[i][47] == 't')) {
            pthread_mutex_unlock(&mb_mx);
            return g;
        }
    pthread_mutex_unlock(&mb_mx);
    snprintf(req, sizeof req, "%s %s", thumb ? "thumb" : "master", id);
    if (!mb_ask(req, 5, thumb ? 10 : 30)) {
        pthread_mutex_lock(&mb_mx);
        i = mb_nfailed < 64 ? mb_nfailed++ : 63;
        snprintf(mb_failed[i], 47, "%s", id);
        mb_failed[i][47] = thumb ? 't' : 'm';
        pthread_mutex_unlock(&mb_mx);
    }
    return g;
}

/* A PowerPC app opens a picture of the bridge's Photos library that is still an empty stand-in, asks its size
   (stat, getattrlist), or names it by a /.vol/<dev>/<id> path: the helper exports it into that file first. */
static void media_fetch_why(const char *hp, const char *why);

void media_fetch(const char *hp) {
    media_fetch_why(hp, "open");
}

/* media_fetch with the reason for the log. */
static void media_fetch_why(const char *hp, const char *why) {
    char id[48], req[96], real[PATH_MAX];
    const char *name;
    struct stat st;
    size_t l;
    unsigned long long dev, ino;
    int k = 0;
    if (!hp || mb_on != 1) return;
    if (!strncmp(hp, "/.vol/", 6)) {
        int fd;
        if (sscanf(hp + 6, "%llu/%llu%n", &dev, &ino, &k) != 2 || hp[6 + k] || !mb_has_ino(ino)) return;
        if ((fd = open(hp, O_RDONLY | O_NONBLOCK)) < 0) return;
        k = fcntl(fd, F_GETPATH, real);
        close(fd);
        if (k < 0) return;
        hp = real;
    }
    if (strncmp(hp, mb_photos, mb_pl) || strncmp(hp + mb_pl, "Masters/", 8)) return;
    if (stat(hp, &st) || !S_ISREG(st.st_mode) || getxattr(hp, "com.behistun.standin", 0, 0, 0, 0) < 0) return;
    name = hp + mb_pl + 8;
    l = strcspn(name, ".");
    if (!l || l >= sizeof id) return;
    memcpy(id, name, l);
    id[l] = 0;
    snprintf(req, sizeof req, "master %s", id);
    TR(1, "[media] %s %s: exported first\n", why, hp);
    mb_ask(req, 5, 30);
}

/* stat and getattrlist, by path or by an FSRef's /.vol/<dev>/<id> path: nothing is fetched. The media browser calls
   them for every item it lists, and exporting the originals then froze Keynote and Pages with photos and movies in
   iCloud. Only open() exports (above). */
const char *media_fetch_p(const char *hp) {
    return hp;
}

void media_attr(const char *hp, unsigned cmn, unsigned vol, unsigned dir, unsigned file, unsigned fork) {
    (void)hp;
    (void)cmn;
    (void)vol;
    (void)dir;
    (void)file;
    (void)fork;
}
