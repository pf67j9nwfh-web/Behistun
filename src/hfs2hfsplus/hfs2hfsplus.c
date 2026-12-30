/* hfs2hfsplus - make an HFS+ disk image from a disk image of an old HFS ("Mac OS Standard") volume.

   usage: hfs2hfsplus IMAGE [OUT.dmg] [--rw] [--list] [--folder DIR]

   macOS dropped HFS (Mac OS Standard) in 10.15: the image of an older Mac program's CD or floppy - AppleWorks 6's
   installer CD, a hybrid CD whose Mac side is HFS (Bejeweled 2's: only its PC side, ISO 9660, mounts) - opens empty
   or not at all. This reads the HFS volume itself (its catalog and extents B-trees) and writes its files, with their
   resource forks, type and creator codes, Finder flags and dates, into a new HFS+ image that macOS mounts (hdiutil
   create -srcfolder), with the same volume name. The original image is not changed.

   IMAGE: a raw image (.iso .toast .cdr .img .dsk .hfs ...), bare or with an Apple partition map (its first HFS
   partition), a Disk Copy 4.2 image, or a UDIF / Disk Copy 6 image (made raw first with hdiutil convert).
   OUT.dmg: default "<image name> (HFS+).dmg" beside the image. --rw: a read/write image (default: compressed,
   read-only). --list: list the files only. --folder DIR: write the files into DIR (no image).
   Build: clang -O2 -framework CoreFoundation -o hfs2hfsplus hfs2hfsplus.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/xattr.h>
#include <sys/attr.h>
#include <sys/wait.h>
#include <CoreFoundation/CoreFoundation.h>

#define HFS_EPOCH 2082844800u /* 1904-01-01 to 1970-01-01, in seconds */

/* the image, the volume's offset in it */
static int g_fd;
static off_t g_vol;
/* allocation block size; first allocation block (bytes from the volume) */
static uint32_t g_absize;
static uint32_t g_abstart;
static int g_list;
static char g_tmp[1024]; /* our temporary folder, once there is one */

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void die(const char *m) {
    fprintf(stderr, "hfs2hfsplus: %s\n", m);
    exit(1);
}

/* at exit, however it comes: the raw copy of an image in there is as big as the disc */
static void remove_tmp(void) {
    char cmd[2200];
    if (!g_tmp[0]) return;
    snprintf(cmd, sizeof cmd, "/bin/chmod -R u+w '%s' 2>/dev/null; /bin/rm -rf '%s'", g_tmp, g_tmp);
    if (system(cmd)) {}
}

static void make_tmp(void) {
    char t[sizeof g_tmp];
    snprintf(t, sizeof t, "%s/hfs2hfsplus.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(t)) die("no temporary folder");
    strcpy(g_tmp, t);
    atexit(remove_tmp);
}

static void rd(void *b, size_t n, off_t off) {
    ssize_t r = pread(g_fd, b, n, off);
    if (r < 0) die(strerror(errno));
    if ((size_t)r < n) memset((uint8_t *)b + r, 0, n - (size_t)r); /* (past the end of a short image: zeros) */
}

/* ---- forks: up to 3 extents in the record, more in the extents overflow B-tree ---- */
typedef struct {
    uint16_t start, count;
} ext_t;

typedef struct {
    uint8_t *data;
    uint32_t nodesize, root, first, nnodes;
} btree_t;

static btree_t g_cat, g_ext;
static uint8_t *read_extents(const ext_t *e, int n, uint32_t len, uint32_t fileid, int rsrc);

/* overflow extents from startblk */
static int ext_lookup(uint32_t fileid, int rsrc, uint16_t startblk, ext_t out[3]) {
    uint32_t node = g_ext.first;
    int guard = 0;
    while (node && node < g_ext.nnodes && guard++ < 1000000) {
        const uint8_t *nd = g_ext.data + (size_t)node * g_ext.nodesize;
        int nrec = be16(nd + 10), i;
        for (i = 0; i < nrec; i++) {
            uint16_t ro = be16(nd + g_ext.nodesize - 2 * (i + 1));
            const uint8_t *k = nd + ro;
            if (ro + 20 > g_ext.nodesize || k[0] < 7) continue;
            if (k[1] == (rsrc ? 0xFF : 0) && be32(k + 2) == fileid && be16(k + 6) == startblk) {
                const uint8_t *d = k + ((k[0] + 2) & ~1);
                int j;
                for (j = 0; j < 3; j++) {
                    out[j].start = be16(d + 4 * j);
                    out[j].count = be16(d + 4 * j + 2);
                }
                return 1;
            }
        }
        node = be32(nd);
    }
    return 0;
}

/* Reads one fork of a file: its first three pieces from the catalog (e0), the others from the extents tree. A
   damaged file comes out short, filled up with zeros. The caller frees the result. */
static uint8_t *read_extents(const ext_t *e0, int n, uint32_t len, uint32_t fileid, int rsrc) {
    uint8_t *b = calloc(1, len ? len : 1);
    uint32_t got = 0, blocks = 0;
    ext_t e[3];
    int i;
    if (!b) die("out of memory");
    memcpy(e, e0, sizeof e);
    for (;;) {
        uint32_t before = blocks;
        for (i = 0; i < n && got < len; i++) {
            uint64_t bytes = (uint64_t)e[i].count * g_absize, take = bytes < len - got ? bytes : len - got;
            if (!e[i].count) continue;
            rd(b + got, (size_t)take, g_vol + g_abstart + (off_t)e[i].start * g_absize);
            got += (uint32_t)take;
            blocks += e[i].count;
        }
        if (got >= len || !fileid) break;
        /* (a damaged record with no blocks in it would be found again and again) */
        if (blocks == before || !ext_lookup(fileid, rsrc, (uint16_t)blocks, e)) {
            fprintf(stderr, "hfs2hfsplus: file %u: %s fork short (%u of %u bytes)\n", fileid,
                rsrc ? "resource" : "data", got, len);
            break;
        }
        n = 3;
    }
    return b;
}

static void load_btree(btree_t *t, const uint8_t *extrec, uint32_t size, uint32_t fileid) {
    ext_t e[3];
    int i;
    const uint8_t *hd;
    for (i = 0; i < 3; i++) {
        e[i].start = be16(extrec + 4 * i);
        e[i].count = be16(extrec + 4 * i + 2);
    }
    /* (the catalog may overflow into the extents file) */
    t->data = read_extents(e, 3, size, fileid == 3 ? 0 : fileid, 0);
    hd = t->data + 14;
    t->root = be32(hd + 2);
    t->first = be32(hd + 10);
    t->nodesize = be16(hd + 18);
    if (t->nodesize < 512 || t->nodesize > 32768) die("bad B-tree node size");
    t->nnodes = size / t->nodesize;
}

/* ---- the catalog ---- */
typedef struct {
    uint32_t id, parent;
    char name[256];
    int isdir;
    const uint8_t *rec, *key;
    char *path;
} ent_t;

static ent_t *g_ents;
static int g_nents, g_cap;
static int g_japanese;

/* HFS names are bytes in the script of the Mac that wrote them, and the volume doesn't say which (the Finder's script
   code is in few files). Two kana in a row, which Western names don't have, tell a Japanese disc. ponytail: Japanese
   only; Chinese and Korean discs still get Western letters */
static int kana2(const uint8_t *s, int n) {
    int i, run = 0;
    for (i = 0; i + 1 < n; i++) {
        if ((s[i] == 0x82 && s[i + 1] >= 0x9f && s[i + 1] <= 0xf1) ||
            (s[i] == 0x83 && s[i + 1] >= 0x40 && s[i + 1] <= 0x96)) {
            i++;
            if (++run == 2) return 1;
        } else
            run = 0;
    }
    return 0;
}

static void hfsname(const uint8_t *s, int n, char *out, size_t outsz) {
    CFStringRef cs = g_japanese ? CFStringCreateWithBytes(0, s, n, kCFStringEncodingMacJapanese, false) : 0;
    char *p;
    if (!cs) cs = CFStringCreateWithBytes(0, s, n, kCFStringEncodingMacRoman, false);
    out[0] = 0;
    if (cs) {
        CFStringGetCString(cs, out, (CFIndex)outsz, kCFStringEncodingUTF8);
        CFRelease(cs);
    }
    for (p = out; *p; p++)
        if (*p == '/') *p = ':'; /* (":" was HFS's separator; "/" is a POSIX one) */
    if (!strcmp(out, ".") || !strcmp(out, "..")) strlcat(out, "_", outsz);
}

/* Reads all files and folders of the volume into g_ents, and finds out whether their names are Japanese. */
static void read_catalog(void) {
    uint32_t node = g_cat.first;
    int guard = 0, i, j, high = 0, kana = 0;
    while (node && node < g_cat.nnodes && guard++ < 1000000) {
        const uint8_t *nd = g_cat.data + (size_t)node * g_cat.nodesize;
        int nrec = be16(nd + 10);
        if ((int8_t)nd[8] != -1) break; /* (a leaf node) */
        for (i = 0; i < nrec; i++) {
            uint16_t ro = be16(nd + g_cat.nodesize - 2 * (i + 1));
            const uint8_t *k = nd + ro, *d;
            ent_t *e;
            if (ro + 8 > g_cat.nodesize || k[0] < 6) continue;
            d = k + ((k[0] + 2) & ~1);
            if (d[0] != 1 && d[0] != 2) continue; /* (threads) */
            /* (the Finder's Desktop DB / DF) */
            if (d[0] == 2 && be32(k + 2) == 2 && (!memcmp(d + 4, "BTFLDMGR", 8) || !memcmp(d + 4, "DTFLDMGR", 8)))
                continue;
            if (g_nents == g_cap) {
                g_cap = g_cap ? g_cap * 2 : 1024;
                g_ents = realloc(g_ents, sizeof *g_ents * (size_t)g_cap);
                if (!g_ents) die("out of memory");
            }
            e = &g_ents[g_nents++];
            memset(e, 0, sizeof *e);
            e->parent = be32(k + 2);
            e->isdir = d[0] == 1;
            e->rec = d;
            e->id = e->isdir ? be32(d + 6) : be32(d + 20);
            e->key = k;
        }
        node = be32(nd);
    }
#define NAME(e) (e)->key + 7, (e)->key[6] > 31 ? 31 : (e)->key[6]
    for (i = 0; i < g_nents; i++) {
        const uint8_t *k = g_ents[i].key;
        for (j = 0; j < k[6] && j < 31; j++)
            if (k[7 + j] > 127) {
                high++;
                kana += kana2(NAME(&g_ents[i]));
                break;
            }
    }
    g_japanese = kana * 4 > high;
    for (i = 0; i < g_nents; i++) hfsname(NAME(&g_ents[i]), g_ents[i].name, sizeof g_ents[i].name);
}

static ent_t *find_dir(uint32_t id) {
    int i;
    for (i = 0; i < g_nents; i++)
        if (g_ents[i].isdir && g_ents[i].id == id) return &g_ents[i];
    return 0;
}

static const char *path_of(ent_t *e, const char *top) {
    char buf[4096];
    ent_t *p;
    if (e->path) return e->path;
    /* the root folder: the output folder */
    if (e->isdir && e->id == 2) {
        e->path = strdup(top);
        return e->path;
    }
    p = find_dir(e->parent);
    snprintf(buf, sizeof buf, "%s/%s", p && p != e ? path_of(p, top) : top, e->name);
    e->path = strdup(buf);
    return e->path;
}

static void set_dates(const char *path, uint32_t cr, uint32_t md) {
    struct attrlist al;
    struct timespec ts[1];
    struct timeval tv[2];
    if (md > HFS_EPOCH) {
        tv[0].tv_sec = tv[1].tv_sec = md - HFS_EPOCH;
        tv[0].tv_usec = tv[1].tv_usec = 0;
        lutimes(path, tv);
    }
    if (cr > HFS_EPOCH) {
        memset(&al, 0, sizeof al);
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_CRTIME;
        ts[0].tv_sec = cr - HFS_EPOCH;
        ts[0].tv_nsec = 0;
        setattrlist(path, &al, ts, sizeof ts, FSOPT_NOFOLLOW);
    }
}

/* Finds the HFS volume in the image (a plain volume, a partitioned disk or a compressed image), copies its files
   with both forks, and makes an HFS Plus image of them. --list only lists, --folder DIR leaves the files in DIR. */
int main(int argc, char **argv) {
    const char *img = 0, *out = 0, *folder = 0;
    int rw = 0, i;
    char raw[1100] = "", top[2048], volname[256];
    uint8_t m[512], b[512];
    off_t size;
    ext_t e3[3];
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--rw"))
            rw = 1;
        else if (!strcmp(argv[i], "--list"))
            g_list = 1;
        else if (!strcmp(argv[i], "--folder") && i + 1 < argc)
            folder = argv[++i];
        else if (!img)
            img = argv[i];
        else if (!out)
            out = argv[i];
    }
    if (!img) {
        fprintf(stderr, "usage: hfs2hfsplus IMAGE [OUT.dmg] [--rw] [--list] [--folder DIR]\n");
        return 2;
    }
    if ((g_fd = open(img, O_RDONLY)) < 0) die(strerror(errno));
    size = lseek(g_fd, 0, SEEK_END);
    rd(b, 512, size - 512);
    {
        const char *x = strrchr(img, '.');
        /* UDIF etc.: raw first */
        if (!memcmp(b, "koly", 4) ||
            (x && (!strcasecmp(x, ".dmg") || !strcasecmp(x, ".smi") || !strcasecmp(x, ".dc6")))) {
            pid_t pid;
            int st;
            make_tmp();
            snprintf(raw, sizeof raw, "%s/raw.cdr", g_tmp);
            if (!(pid = fork())) {
                execl("/usr/bin/hdiutil", "hdiutil", "convert", "-quiet", img, "-format", "UDTO", "-o", raw, (char *)0);
                _exit(127);
            }
            waitpid(pid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st)) die("hdiutil could not read the image");
            close(g_fd);
            if ((g_fd = open(raw, O_RDONLY)) < 0) die(strerror(errno));
            size = lseek(g_fd, 0, SEEK_END);
        }
    }
    /* where the HFS volume is */
    g_vol = -1;
    rd(m, 512, 1024);
    if (m[0] == 'B' && m[1] == 'D') g_vol = 0;
    /* Disk Copy 4.2 */
    if (g_vol < 0) {
        rd(m, 512, 0x54 + 1024);
        if (m[0] == 'B' && m[1] == 'D') g_vol = 0x54;
    }
    rd(b, 512, 0);
    if (g_vol < 0 && b[0] == 'E' && b[1] == 'R')
        for (i = 1; i < 64 && g_vol < 0; i++) {
            rd(b, 512, 512 * i);
            if (b[0] != 'P' || b[1] != 'M') break;
            if (!strncmp((char *)b + 48, "Apple_HFS", 32)) {
                off_t o = (off_t)be32(b + 8) * 512;
                rd(m, 512, o + 1024);
                if (m[0] == 'B' && m[1] == 'D') g_vol = o;
            }
        }
    if (g_vol < 0) {
        rd(m, 2, 1024);
        die(m[0] == 'H' && (m[1] == '+' || m[1] == 'X') ? "the volume is HFS+ already: macOS mounts it as it is"
                                                        : "no HFS (Mac OS Standard) volume in this image");
    }
    rd(m, 512, g_vol + 1024);
    if (m[0x7c] == 'H' && m[0x7d] == '+') die("an HFS+ volume in an HFS wrapper: macOS mounts it as it is");
    g_absize = be32(m + 20);
    g_abstart = (uint32_t)be16(m + 28) * 512;
    if (!g_absize || g_absize % 512) die("bad allocation block size");
    load_btree(&g_ext, m + 134, be32(m + 130), 3);
    load_btree(&g_cat, m + 150, be32(m + 146), 4);
    read_catalog();
    if (!g_nents) die("the catalog is empty");
    hfsname(m + 37, m[36] > 27 ? 27 : m[36], volname, sizeof volname);
    if (!volname[0]) strcpy(volname, "Untitled");

    if (g_list) {
        for (i = 0; i < g_nents; i++) {
            ent_t *e = &g_ents[i];
            const uint8_t *d = e->rec;
            if (e->isdir) continue;
            printf("%-64s %.4s/%.4s %10u data %10u rsrc\n", path_of(e, volname), (const char *)d + 4,
                (const char *)d + 8, be32(d + 26), be32(d + 36));
        }
        return 0;
    }
    if (!g_tmp[0] && !folder) make_tmp();
    if (folder)
        snprintf(top, sizeof top, "%s", folder);
    else
        snprintf(top, sizeof top, "%s/%s", g_tmp, volname);
    mkdir(top, 0755);
    {
        int nf = 0, nr = 0, pass;
        for (pass = 0; pass < 2; pass++) /* folders first, then files */
            for (i = 0; i < g_nents; i++) {
                ent_t *e = &g_ents[i];
                const uint8_t *d = e->rec;
                const char *p = path_of(e, top);
                uint8_t fi[32];
                if (pass == 0 && e->isdir) {
                    if (e->id != 2) mkdir(p, 0755);
                    memcpy(fi, d + 22, 32);
                    if (e->id != 2 &&
                        memcmp(fi, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 32))
                        setxattr(p, XATTR_FINDERINFO_NAME, fi, 32, 0, 0);
                } else if (pass == 1 && !e->isdir) {
                    uint32_t dl = be32(d + 26), rl = be32(d + 36);
                    uint8_t *buf;
                    int fd, k;
                    for (k = 0; k < 3; k++) {
                        e3[k].start = be16(d + 74 + 4 * k);
                        e3[k].count = be16(d + 76 + 4 * k);
                    }
                    buf = read_extents(e3, 3, dl, e->id, 0);
                    if ((fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) {
                        fprintf(stderr, "hfs2hfsplus: %s: %s\n", p, strerror(errno));
                        free(buf);
                        continue;
                    }
                    if (dl && write(fd, buf, dl) != (ssize_t)dl)
                        fprintf(stderr, "hfs2hfsplus: %s: %s\n", p, strerror(errno));
                    close(fd);
                    free(buf);
                    if (rl) {
                        for (k = 0; k < 3; k++) {
                            e3[k].start = be16(d + 86 + 4 * k);
                            e3[k].count = be16(d + 88 + 4 * k);
                        }
                        buf = read_extents(e3, 3, rl, e->id, 1);
                        if (setxattr(p, XATTR_RESOURCEFORK_NAME, buf, rl, 0, 0))
                            fprintf(stderr, "hfs2hfsplus: %s: resource fork: %s\n", p, strerror(errno));
                        else
                            nr++;
                        free(buf);
                    }
                    /* FInfo, FXInfo */
                    memcpy(fi, d + 4, 16);
                    memcpy(fi + 16, d + 56, 16);
                    if (memcmp(fi, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 32))
                        setxattr(p, XATTR_FINDERINFO_NAME, fi, 32, 0, 0);
                    set_dates(p, be32(d + 44), be32(d + 48));
                    if (d[2] & 1) chmod(p, 0444); /* locked */
                    nf++;
                }
            }
        for (i = g_nents - 1; i >= 0; i--)
            if (g_ents[i].isdir && g_ents[i].id != 2)
                set_dates(g_ents[i].path, be32(g_ents[i].rec + 10), be32(g_ents[i].rec + 14));
        if (folder) {
            printf("%s: volume \"%s\", %d files (%d with resource forks) -> %s\n", img, volname, nf, nr, folder);
            return 0;
        }
        {
            char o[2048], vn[300];
            pid_t pid;
            int st;
            if (out)
                snprintf(o, sizeof o, "%s", out);
            else {
                const char *x = strrchr(img, '.'), *sl = strrchr(img, '/');
                int n = (int)(x && (!sl || x > sl) ? x - img : (long)strlen(img));
                snprintf(o, sizeof o, "%.*s (HFS+).dmg", n, img);
            }
            if (!access(o, F_OK)) {
                fprintf(stderr, "hfs2hfsplus: %s exists already\n", o);
                return 1;
            }
            snprintf(vn, sizeof vn, "%s", volname);
            if (!(pid = fork())) {
                execl("/usr/bin/hdiutil", "hdiutil", "create", "-quiet", "-srcfolder", top, "-volname", vn, "-fs",
                    "HFS+", "-format", rw ? "UDRW" : "UDZO", o, (char *)0);
                _exit(127);
            }
            waitpid(pid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st)) die("hdiutil create failed");
            printf("%s: volume \"%s\", %d files (%d with resource forks) -> %s\n", img, volname, nf, nr, o);
        }
    }
    return 0;
}
