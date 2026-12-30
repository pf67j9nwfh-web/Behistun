/* fontcache.c - puts macOS's font database right after Behistun 1.1.0 and earlier.

   Their Snow Leopard font server shared the user's com.apple.FontRegistry folder with macOS's (bridge.c, br_confstr)
   and left a fontregistry.user of its own there. macOS's fontd makes a new one when there is none. Which fonts are
   turned off in Font Book is not in it (~/Library/Preferences/com.apple.FontRegistry.user.plist, not touched), so
   that is kept. Only the database goes: SQLite itself drops a -wal or -journal left beside a new, empty one, and
   macOS's fontd may have those open.

   Snow Leopard's file is known by its header: SQLite 3.7 and later write their version number at byte 96, 10.6's
   (3.6) leaves it 0. One that a program has open is macOS's by now, and stays.
   Checked by tests/goldengate/fontcache.sh. */
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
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
