/* fontcache.c - puts macOS's font database right after Behistun 1.1.0 and earlier, and gives the PowerPC font server
   the fonts installed on this Mac since (fonts_from_mac, below).

   Their Snow Leopard font server shared the user's com.apple.FontRegistry folder with macOS's (bridge.c, br_confstr)
   and left a fontregistry.user of its own there. macOS's fontd makes a new one when there is none. Which fonts are
   turned off in Font Book is not in it (~/Library/Preferences/com.apple.FontRegistry.user.plist, not touched), so
   that is kept. Only the database goes: SQLite itself drops a -wal or -journal left beside a new, empty one, and
   macOS's fontd may have those open.

   Snow Leopard's file is known by its header: SQLite 3.7 and later write their version number at byte 96, 10.6's
   (3.6) leaves it 0. One that a program has open is macOS's by now, and stays.
   Checked by tests/goldengate/fontcache.sh. */
#include <copyfile.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

/* 1: removed, 0: nothing to do, -1: could not */
int fontcache_repair(const char *dir) {
    char p[PATH_MAX];
    unsigned char h[100];
    int fd, pids[64];
    ssize_t n;
    if (snprintf(p, sizeof p, "%s/fontregistry.user", dir) >= (int)sizeof p) return -1;
    if ((fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)) < 0) return 0;
    n = read(fd, h, sizeof h);
    close(fd);
    if (n != sizeof h || memcmp(h, "SQLite format 3", 16) || h[96] || h[97] || h[98] || h[99]) return 0;
    /* (open somewhere, or -1: not known) */
    if (proc_listpidspath(PROC_ALL_PIDS, 0, p, 0, pids, sizeof pids)) return 0;
    return unlink(p) ? -1 : 1;
}

/* a font by its name, or a suitcase (no suffix, the font in its resource fork): the same choice as install.sh */
static int is_font(const char *path, const char *name) {
    static const char *const ext[] = {".ttf", ".otf", ".ttc", ".dfont", ".suit"};
    const char *e = strrchr(name, '.');
    size_t k;
    for (k = 0; e && k < sizeof ext / sizeof *ext; k++)
        if (!strcasecmp(e, ext[k])) return 1;
    /* ("Modern No. 20" is a suitcase) */
    if (e && isalpha((unsigned char)e[1])) return 0;
    return getxattr(path, XATTR_RESOURCEFORK_NAME, 0, 0, 0, XATTR_NOFOLLOW) > 0;
}

/* The fonts under src (this Mac's /Library/Fonts) that dst (the root's copy, which the PowerPC font server lists)
   lacks, folders too: Office 2008 puts its own in /Library/Fonts/Microsoft, and its programs showed Calibri as Arial.
   install.sh does this for the top of the folder, but only when Behistun is installed; this runs as the font server
   starts, so for whatever was installed since. Copied, since the server skips symbolic links: clones, which take no
   space. Each appears whole, under a temporary name first. Returns how many.
   ponytail: a font removed from this Mac stays in the copy; a list of what was copied would tell which to remove. */
int fonts_from_mac(const char *src, const char *dst, int depth) {
    DIR *d = opendir(src);
    struct dirent *e;
    int n = 0;
    while (d && (e = readdir(d))) {
        char s[PATH_MAX], t[PATH_MAX], w[PATH_MAX];
        struct stat a, b;
        if (e->d_name[0] == '.' || snprintf(s, sizeof s, "%s/%s", src, e->d_name) >= (int)sizeof s ||
            snprintf(t, sizeof t, "%s/%s", dst, e->d_name) >= (int)sizeof t || lstat(s, &a))
            continue;
        if (S_ISDIR(a.st_mode)) {
            if (depth > 0) n += fonts_from_mac(s, t, depth - 1);
            continue;
        }
        if (!S_ISREG(a.st_mode) || !lstat(t, &b) || !is_font(s, e->d_name)) continue;
        if (snprintf(w, sizeof w, "%s/.%d.new", dst, (int)getpid()) >= (int)sizeof w) continue;
        /* (a folder only once there is a font for it) */
        if (lstat(dst, &b) && mkdir(dst, 0775)) break;
        if (copyfile(s, w, 0, COPYFILE_ALL | COPYFILE_CLONE | COPYFILE_NOFOLLOW) || rename(w, t))
            unlink(w);
        else
            n++;
    }
    if (d) closedir(d);
    return n;
}
