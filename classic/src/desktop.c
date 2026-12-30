/* The desktop database for Mac OS 9 on Mac OS X 10.6. Mac OS X's coreservicesd kept one for each disk until 10.5, and
   TruBlueEnvironment passes Mac OS 9's Desktop Manager on to it. 10.6 still has the calls, but nobody answers them
   (error 5). Without it Mac OS 9's Finder shows generic icons, documents don't find their applications and there are no
   comments. So these are the calls again: one file for each disk in ~/Library/Application Support/Behistun Subsystem
   for Classic/Desktop, filled by looking for the disk's applications and their bundle resources. */
#include <CoreServices/CoreServices.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#define LOG(...) fprintf(stderr, "[desktop] " __VA_ARGS__)
#define NOTFOUND (-5012) /* afpItemNotFound */

struct appl {
    UInt32 creator, dir, date;
    unsigned char name[64];
};

struct icon {
    UInt32 creator, type, tag;
    UInt32 kind, len;
    unsigned char *data;
};

struct note {
    UInt32 id, len;
    char text[200];
};

struct db {
    int used, dirty, scan, rebuild, cancel, percent;
    FSVolumeRefNum vol;
    char file[1024];
    struct appl *a;
    struct icon *i;
    struct note *n;
    int na, ni, nn;
};
static struct db g_databases[32];
static pthread_mutex_t g_db_lock = PTHREAD_MUTEX_INITIALIZER;
static int saver;
#define LOCK pthread_mutex_lock(&g_db_lock)
#define UNLOCK pthread_mutex_unlock(&g_db_lock)
#define GROW(p, n)                                       \
    if (!((n) & 63)) {                                   \
        void *q_ = realloc(p, ((n) + 64) * sizeof *(p)); \
        if (!q_) return;                                 \
        p = q_;                                          \
    }

static void add_appl(struct db *d, UInt32 creator, UInt32 dir, UInt32 date, const unsigned char *name) {
    int k;
    for (k = 0; k < d->na; k++)
        if (d->a[k].creator == creator && d->a[k].dir == dir && EqualString(d->a[k].name, name, false, true)) {
            d->a[k].date = date;
            return;
        }
    GROW(d->a, d->na);
    memset(&d->a[d->na], 0, sizeof *d->a);
    d->a[d->na].creator = creator;
    d->a[d->na].dir = dir;
    d->a[d->na].date = date;
    memcpy(d->a[d->na].name, name, (name[0] > 63 ? 63 : name[0]) + 1);
    if (name[0] > 63) d->a[d->na].name[0] = 63;
    d->na++;
    d->dirty = 1;
}

/* Adds an icon to the database, or replaces the one it has for the same creator, type and kind. */
static void add_icon(struct db *d, UInt32 creator, UInt32 type, UInt32 kind, UInt32 tag, const void *data, UInt32 len) {
    int k;
    struct icon *i;
    unsigned char *c;
    if (len > 65536) return;
    for (k = 0; k < d->ni; k++)
        if (d->i[k].creator == creator && d->i[k].type == type && d->i[k].kind == kind) break;
    if (k < d->ni && d->i[k].len == len && !memcmp(d->i[k].data, data, len)) {
        d->i[k].tag = tag;
        return;
    }
    if (!(c = malloc(len ? len : 1))) return;
    memcpy(c, data, len);
    if (k == d->ni) {
        GROW(d->i, d->ni);
        d->ni++;
    } else
        free(d->i[k].data);
    i = &d->i[k];
    i->creator = creator;
    i->type = type;
    i->kind = kind;
    i->tag = tag;
    i->len = len;
    i->data = c;
    d->dirty = 1;
}

static void set_note(struct db *d, UInt32 id, const void *text, UInt32 len) {
    int k;
    for (k = 0; k < d->nn && d->n[k].id != id; k++);
    if (!len) {
        if (k < d->nn) {
            d->n[k] = d->n[--d->nn];
            d->dirty = 1;
        }
        return;
    }
    if (k == d->nn) {
        GROW(d->n, d->nn);
        d->nn++;
    }
    if (len > 200) len = 200;
    d->n[k].id = id;
    d->n[k].len = len;
    memcpy(d->n[k].text, text, len);
    d->dirty = 1;
}

/* ---- the file: 'CDsk', version, counts, then the records ---- */
static void empty(struct db *d) {
    int k;
    for (k = 0; k < d->ni; k++) free(d->i[k].data);
    free(d->a);
    free(d->i);
    free(d->n);
    d->a = 0;
    d->i = 0;
    d->n = 0;
    d->na = d->ni = d->nn = 0;
}

static void save_database(struct db *d) {
    char t[1100];
    FILE *f;
    UInt32 h[5];
    int k, bad;
    snprintf(t, sizeof t, "%s.new", d->file);
    if (!(f = fopen(t, "wb"))) return;
    h[0] = 'CDsk';
    h[1] = 1;
    h[2] = d->na;
    h[3] = d->ni;
    h[4] = d->nn;
    fwrite(h, sizeof h, 1, f);
    fwrite(d->a, sizeof *d->a, d->na, f);
    fwrite(d->n, sizeof *d->n, d->nn, f);
    for (k = 0; k < d->ni; k++) {
        fwrite(&d->i[k], 20, 1, f);
        fwrite(d->i[k].data, 1, d->i[k].len, f);
    }
    bad = ferror(f);
    if (fclose(f) || bad || rename(t, d->file))
        unlink(t);
    else
        d->dirty = 0;
}

static int load_database(struct db *d) {
    FILE *f = fopen(d->file, "rb");
    UInt32 h[5], k;
    int ok = 0;
    if (!f) return 0;
    if (fread(h, sizeof h, 1, f) == 1 && h[0] == 'CDsk' && h[1] == 1 && h[2] < 100000 && h[3] < 200000 &&
        h[4] < 100000) {
        struct appl a;
        struct note n;
        struct icon i;
        static unsigned char buf[65536];
        ok = 1;
        for (k = 0; ok && k < h[2]; k++)
            if ((ok = fread(&a, sizeof a, 1, f) == 1)) add_appl(d, a.creator, a.dir, a.date, a.name);
        for (k = 0; ok && k < h[4]; k++)
            if ((ok = fread(&n, sizeof n, 1, f) == 1)) set_note(d, n.id, n.text, n.len);
        for (k = 0; ok && k < h[3]; k++)
            if ((ok = fread(&i, 20, 1, f) == 1 && i.len <= sizeof buf && fread(buf, 1, i.len, f) == i.len))
                add_icon(d, i.creator, i.type, i.kind, i.tag, buf, i.len);
    }
    fclose(f);
    d->dirty = 0;
    if (!ok) empty(d);
    return ok;
}

static void *save_thread(void *x) {
    for (;;) {
        int k;
        sleep(3);
        LOCK;
        for (k = 0; k < 32; k++)
            if (g_databases[k].used && g_databases[k].dirty && !g_databases[k].scan) save_database(&g_databases[k]);
        UNLOCK;
    }
    return 0;
}

static void save_all(void) {
    int k;
    if (pthread_mutex_trylock(&g_db_lock)) return;
    for (k = 0; k < 32; k++)
        if (g_databases[k].used && g_databases[k].dirty) save_database(&g_databases[k]);
    UNLOCK;
}

/* ---- a file's bundle: BNDL gives the creator and, by way of FREF, the icons for its file types ---- */
struct rsrc {
    int fd;
    unsigned char *map;
    UInt32 maplen, data;
};

#define B2(p) ((UInt32)(p)[0] << 8 | (p)[1])
#define B4(p) (B2(p) << 16 | B2((p) + 2))

static unsigned char *res_get(struct rsrc *r, UInt32 type, int id, UInt32 *len, int *rid) /* id -1: the first one */
{
    UInt32 tl = B2(r->map + 24), t, k, n;
    unsigned char *m = r->map, h[4], *out;
    if (tl + 2 > r->maplen) return 0;
    n = (B2(m + tl) + 1) & 0xffff;
    for (t = 0; t < n && tl + 2 + 8 * t + 8 <= r->maplen; t++) {
        unsigned char *e = m + tl + 2 + 8 * t;
        UInt32 c = B2(e + 4) + 1, rl = tl + B2(e + 6);
        if (B4(e) != type) continue;
        for (k = 0; k < c && rl + 12 * k + 12 <= r->maplen; k++) {
            unsigned char *q = m + rl + 12 * k;
            UInt32 o = r->data + (B4(q + 4) & 0xffffff), l;
            if (id != -1 && (int)B2(q) != (id & 0xffff)) continue;
            if (pread(r->fd, h, 4, o) != 4 || (l = B4(h)) > 65536 || !(out = malloc(l + 1))) return 0;
            if (pread(r->fd, out, l, o + 4) != (ssize_t)l) {
                free(out);
                return 0;
            }
            if (len) *len = l;
            if (rid) *rid = B2(q);
            return out;
        }
    }
    return 0;
}

/* Reads the icons an application declares for itself and its documents (its BNDL, FREF and icon resources) into the
   database. */
static void read_bundle(struct db *d, const char *path) {
    /* kinds 1 to 6 of the Desktop Manager */
    static const struct {
        UInt32 type;
        UInt32 len;
    } kinds[6] = {{'ICN#', 256}, {'icl4', 512}, {'icl8', 1024}, {'ics#', 64}, {'ics4', 128}, {'ics8', 256}};

    char p[1100];
    unsigned char h[16], *b;
    struct rsrc r;
    UInt32 bl, o, t, k;
    struct stat st;
    snprintf(p, sizeof p, "%s/..namedfork/rsrc", path);
    if ((r.fd = open(p, O_RDONLY)) < 0) return;
    r.map = 0;
    if (fstat(r.fd, &st) || pread(r.fd, h, 16, 0) != 16) goto out;
    r.data = B4(h);
    r.maplen = B4(h + 12);
    o = B4(h + 4);
    if (r.maplen < 30 || r.maplen > 1 << 20 || (off_t)o + r.maplen > st.st_size || !(r.map = malloc(r.maplen)))
        goto out;
    if (pread(r.fd, r.map, r.maplen, o) != (ssize_t)r.maplen) goto out;
    if ((b = res_get(&r, 'BNDL', -1, &bl, 0))) {
        UInt32 creator, fref = 0, icn = 0, nt;
        if (bl >= 8) {
            creator = B4(b);
            nt = B2(b + 6) + 1;
            for (o = 8, t = 0; t < nt && o + 6 <= bl; t++) {
                UInt32 c = (B2(b + o + 4) + 1) & 0xffff;
                if (B4(b + o) == 'FREF') fref = o;
                if (B4(b + o) == 'ICN#') icn = o;
                o += 6 + 4 * c;
            }
            if (fref && icn)
                for (k = 0; k <= B2(b + fref + 4) && fref + 10 + 4 * k <= bl; k++) {
                    UInt32 fl, ty, li, j, q;
                    int rid = -1;
                    unsigned char *f = res_get(&r, 'FREF', B2(b + fref + 8 + 4 * k), &fl, 0);
                    if (!f) continue;
                    if (fl < 6) {
                        free(f);
                        continue;
                    }
                    ty = B4(f);
                    li = B2(f + 4);
                    free(f);
                    for (j = 0; j <= B2(b + icn + 4) && icn + 10 + 4 * j <= bl; j++)
                        if (B2(b + icn + 6 + 4 * j) == li) rid = B2(b + icn + 8 + 4 * j);
                    if (rid < 0) continue;
                    for (q = 0; q < 6; q++) {
                        UInt32 l;
                        unsigned char *i = res_get(&r, kinds[q].type, rid, &l, 0);
                        if (i && l >= kinds[q].len) {
                            LOCK;
                            add_icon(d, creator, ty, q + 1, 0, i, kinds[q].len);
                            UNLOCK;
                        }
                        free(i);
                    }
                }
        }
        free(b);
    }
out:
    free(r.map);
    close(r.fd);
}

/* ---- looking through a disk ---- */
static void scan(struct db *d, int bundles, UInt32 *found) {
    FSRef root;
    FSIterator it;
    FSSearchParams sp;
    FSCatalogInfo c1, c2;
    OSErr e = 0;
    if (FSGetVolumeInfo(d->vol, 0, 0, kFSVolInfoNone, 0, 0, &root) || FSOpenIterator(&root, kFSIterateSubtree, &it))
        return;
    memset(&sp, 0, sizeof sp);
    memset(&c1, 0, sizeof c1);
    memset(&c2, 0, sizeof c2);
    sp.searchTime = 0;
    sp.searchBits = fsSBFlFndrInfo;
    sp.searchInfo1 = &c1;
    sp.searchInfo2 = &c2;
    if (bundles) {
        ((FileInfo *)c1.finderInfo)->finderFlags = kHasBundle;
        ((FileInfo *)c2.finderInfo)->finderFlags = kHasBundle;
    } else {
        ((FileInfo *)c1.finderInfo)->fileType = 'APPL';
        ((FileInfo *)c2.finderInfo)->fileType = 0xffffffff;
    }
    while (!e && !d->cancel) {
        FSRef refs[32];
        FSSpec sp2[32];
        FSCatalogInfo ci[32];
        ItemCount n = 0, k;
        e = FSCatalogSearch(it, &sp, 32, &n, 0,
            kFSCatInfoFinderInfo | kFSCatInfoCreateDate | kFSCatInfoNodeFlags | kFSCatInfoParentDirID, ci, refs, sp2,
            0);
        if (e && e != errFSNoMoreItems) {
            if (e != -8 /* tmwdoErr */) LOG("search on %d: %d\n", d->vol, e);
            break;
        }
        for (k = 0; k < n && !d->cancel; k++) {
            FileInfo *f = (FileInfo *)ci[k].finderInfo;
            char path[1024];
            UInt32 date;
            if (ci[k].nodeFlags & kFSNodeIsDirectoryMask) continue;
            date = ci[k].createDate.lowSeconds;
            if (!bundles) {
                LOCK;
                add_appl(d, f->fileCreator, sp2[k].parID, date, sp2[k].name);
                UNLOCK;
                if (found) (*found)++;
            }
            if ((f->finderFlags & kHasBundle) && FSRefMakePath(&refs[k], (UInt8 *)path, sizeof path) == 0)
                read_bundle(d, path);
        }
        d->percent += d->percent < (bundles ? 95 : 55) ? 1 : 0;
    }
    FSCloseIterator(it);
}

static void drop_gone(struct db *d) /* applications that are not there any more */
{
    int k;
    for (k = 0; k < d->na;) {
        FSSpec s;
        FSRef r;
        if (FSMakeFSSpec(d->vol, d->a[k].dir, d->a[k].name, &s) || FSpMakeFSRef(&s, &r)) {
            LOCK;
            d->a[k] = d->a[--d->na];
            d->dirty = 1;
            UNLOCK;
        } else
            k++;
    }
}

static void *scan_thread(void *x) {
    struct db *d = x;
    UInt32 n = 0;
    drop_gone(d);
    d->percent = 5;
    scan(d, 0, &n);
    d->percent = 60;
    if (!d->cancel) scan(d, 1, 0);
    LOG("disk %d: %lu applications, %d icons%s\n", d->vol, (unsigned long)n, d->ni, d->cancel ? ", cancelled" : "");
    d->percent = 100;
    d->dirty = 1;
    d->scan = 0;
    d->rebuild = 0;
    d->cancel = 0;
    return 0;
}

/* The startup disk is not searched: that takes minutes, and macOS would ask the user about each folder it protects. Its
   Mac OS 9 applications get in when they are opened. ponytail: other APFS disks still are (they look like Mac OS
   Extended here) */
static int startup_disk(struct db *d) {
    FSRef r;
    char p[1024];
    return !FSGetVolumeInfo(d->vol, 0, 0, kFSVolInfoNone, 0, 0, &r) && !FSRefMakePath(&r, (UInt8 *)p, sizeof p) &&
           !strcmp(p, "/");
}

static void start_scan(struct db *d) {
    pthread_t t;
    if (d->scan || startup_disk(d)) return;
    d->scan = 1;
    d->percent = 0;
    d->cancel = 0;
    if (pthread_create(&t, 0, scan_thread, d))
        d->scan = 0;
    else
        pthread_detach(t);
}

static short host_vol(DTPBPtr p) {
    static short (*fix)(short);
    static int looked;
    short v = p->ioVRefNum;
    HParamBlockRec h;
    if (!looked) {
        fix = (short (*)(short))dlsym(RTLD_DEFAULT, "classic_host_vref");
        looked = 1;
    }
    if (fix) v = fix(v);
    memset(&h, 0, sizeof h);
    h.volumeParam.ioVRefNum = v;
    h.volumeParam.ioVolIndex = 0;
    return PBHGetVInfoSync(&h) ? 0 : h.volumeParam.ioVRefNum;
}

static struct db *by_vol(short v, int make) {
    int k, w = -1, again = 0;
    FSVolumeInfo vi;
    HFSUniStr255 nm;
    struct db *d;
    UInt32 h = 5381;
    const char *home = getenv("HOME");
    char dir[900];
    if (!v) return 0;
    for (k = 0; k < 32; k++) {
        if (g_databases[k].used && g_databases[k].vol == v) return &g_databases[k];
        if (!g_databases[k].used && w < 0) w = k;
    }
    if (!make || w < 0 || !home ||
        FSGetVolumeInfo(v, 0, 0, kFSVolInfoCreateDate | kFSVolInfoFileCount | kFSVolInfoFSInfo, &vi, &nm, 0))
        return 0;
    d = &g_databases[w];
    memset(d, 0, sizeof *d);
    d->used = 1;
    d->vol = v;
    d->percent = 100;
    for (k = 0; k < nm.length; k++) h = h * 33 ^ nm.unicode[k];
    snprintf(dir, sizeof dir, "%s/Library/Application Support/Behistun Subsystem for Classic", home);
    mkdir(dir, 0755);
    strlcat(dir, "/Desktop", sizeof dir);
    mkdir(dir, 0755);
    snprintf(
        d->file, sizeof d->file, "%s/%08lx-%08lx.db", dir, (unsigned long)vi.createDate.lowSeconds, (unsigned long)h);
    { /* the pane's Rebuild Desktop while Classic wasn't running */
        char req[960], line[1024] = "", path[1024] = "/";
        FILE *f;
        FSRef root;
        snprintf(req, sizeof req, "%s/rebuild", dir);
        FSGetVolumeInfo(v, 0, 0, kFSVolInfoNone, 0, 0, &root);
        FSRefMakePath(&root, (UInt8 *)path, sizeof path);
        if ((f = fopen(req, "r"))) {
            fgets(line, sizeof line, f);
            fclose(f);
            line[strcspn(line, "\n")] = 0;
            again = !strcmp(line, path);
            if (again) unlink(req);
        }
    }
    k = load_database(d);
    if (again) {
        int j;
        for (j = 0; j < d->ni; j++) free(d->i[j].data);
        d->na = d->ni = 0;
        k = 0;
    }
    /* the Finder's mark for "rebuilt": it goes through the whole disk itself otherwise */
    if (!k) add_icon(d, 'atco', 'atco', 0xfe, 0, "\0\2", 2);
    if (!saver) {
        pthread_t t;
        saver = 1;
        pthread_create(&t, 0, save_thread, 0);
        atexit(save_all);
    }
    LOG("disk %d (%lu files): %s, %d applications, %d icons, %d comments\n", v, (unsigned long)vi.fileCount,
        k ? "opened" : "new", d->na, d->ni, d->nn);
    /* a disk of another kind can't be searched quickly */
    if (vi.signature != kHFSSigWord && vi.signature != kHFSPlusSigWord && vi.signature != 0x4858) return d;
    /* again each time, for what was added in Mac OS X; a big disk only once, or on request */
    if (!k || vi.fileCount < 100000) start_scan(d);
    return d;
}

static struct db *by_ref(DTPBPtr p) {
    int k = p->ioDTRefNum - 101;
    return k >= 0 && k < 32 && g_databases[k].used ? &g_databases[k] : 0;
}

static OSErr finish_call(DTPBPtr p, OSErr e) {
    p->ioResult = e;
    return e;
}

static UInt32 node_id(struct db *d, DTPBPtr p) {
    FSRefParam r;
    FSRef ref;
    FSCatalogInfo ci;
    memset(&r, 0, sizeof r);
    r.ioNamePtr = p->ioNamePtr;
    r.ioVRefNum = d->vol;
    r.ioDirID = p->ioDirID;
    r.newRef = &ref;
    if (PBMakeFSRefSync(&r) || FSGetCatalogInfo(&ref, kFSCatInfoNodeID, &ci, 0, 0, 0)) return 0;
    return ci.nodeID;
}

/* ---- the calls ---- */
static OSErr dt_open(DTPBPtr p) {
    struct db *d;
    short v = host_vol(p);
    LOCK;
    d = by_vol(v, 1);
    UNLOCK;
    if (!d) return finish_call(p, nsvErr);
    p->ioDTRefNum = 101 + (d - g_databases);
    return finish_call(p, 0);
}

/* 1: it was there. Mac OS 9's Finder goes through the whole disk itself otherwise */
static OSErr dt_openinform(DTPBPtr p) {
    OSErr e = dt_open(p);
    p->ioTagInfo = 1;
    return e;
}

static OSErr dt_close(DTPBPtr p) {
    return finish_call(p, 0);
}

static OSErr dt_addicon(DTPBPtr p) {
    struct db *d = by_ref(p);
    if (!d) return finish_call(p, rfNumErr);
    LOCK;
    add_icon(
        d, p->ioFileCreator, p->ioFileType, (unsigned char)p->ioIconType, p->ioTagInfo, p->ioDTBuffer, p->ioDTReqCount);
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_geticon(DTPBPtr p) {
    struct db *d = by_ref(p);
    int k;
    OSErr e = NOTFOUND;
    if (!d) return finish_call(p, rfNumErr);
    p->ioDTActCount = 0;
    LOCK;
    for (k = 0; k < d->ni; k++)
        if (d->i[k].creator == p->ioFileCreator && d->i[k].type == p->ioFileType &&
            d->i[k].kind == (unsigned char)p->ioIconType) {
            if ((UInt32)p->ioDTReqCount < d->i[k].len) break; /* as on 10.5 */
            if (p->ioDTBuffer) memcpy(p->ioDTBuffer, d->i[k].data, d->i[k].len);
            p->ioDTActCount = d->i[k].len;
            p->ioTagInfo = d->i[k].tag;
            e = 0;
            break;
        }
    UNLOCK;
    return finish_call(p, e);
}

static OSErr dt_iconinfo(DTPBPtr p) {
    struct db *d = by_ref(p);
    int k, n = p->ioIndex;
    OSErr e = NOTFOUND;
    if (!d) return finish_call(p, rfNumErr);
    LOCK;
    for (k = 0; k < d->ni; k++)
        if (d->i[k].creator == p->ioFileCreator && --n == 0) {
            p->ioFileType = d->i[k].type;
            p->ioIconType = d->i[k].kind;
            p->ioTagInfo = d->i[k].tag;
            p->ioDTActCount = d->i[k].len;
            e = 0;
            break;
        }
    UNLOCK;
    return finish_call(p, e);
}

static OSErr dt_addappl(DTPBPtr p) {
    struct db *d = by_ref(p);
    if (!d) return finish_call(p, rfNumErr);
    if (!p->ioNamePtr) return finish_call(p, bdNamErr);
    LOCK;
    add_appl(d, p->ioFileCreator, p->ioDirID, p->ioTagInfo, p->ioNamePtr);
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_removeappl(DTPBPtr p) {
    struct db *d = by_ref(p);
    int k;
    OSErr e = NOTFOUND;
    if (!d) return finish_call(p, rfNumErr);
    if (!p->ioNamePtr) return finish_call(p, bdNamErr);
    LOCK;
    for (k = 0; k < d->na; k++)
        if (d->a[k].creator == p->ioFileCreator && d->a[k].dir == (UInt32)p->ioDirID &&
            EqualString(d->a[k].name, p->ioNamePtr, false, true)) {
            d->a[k] = d->a[--d->na];
            d->dirty = 1;
            e = 0;
            break;
        }
    UNLOCK;
    return finish_call(p, e);
}

/* index 0: the one with the latest creation date; 1 and up: one after the other */
static OSErr dt_getappl(DTPBPtr p) {
    struct db *d = by_ref(p);
    int k, b = -1, n = p->ioIndex;
    if (!d) return finish_call(p, rfNumErr);
    LOCK;
    for (k = 0; k < d->na; k++)
        if (d->a[k].creator == p->ioFileCreator) {
            /* moved or thrown away */
            FSSpec s;
            FSRef r;
            if (FSMakeFSSpec(d->vol, d->a[k].dir, d->a[k].name, &s) || FSpMakeFSRef(&s, &r)) continue;
            if (p->ioIndex > 0) {
                if (--n == 0) {
                    b = k;
                    break;
                }
            } else if (b < 0 || d->a[k].date > d->a[b].date)
                b = k;
        }
    if (b >= 0) {
        if (p->ioNamePtr) memcpy(p->ioNamePtr, d->a[b].name, d->a[b].name[0] + 1);
        p->ioTagInfo = d->a[b].date;
        p->ioAPPLParID = d->a[b].dir;
    }
    UNLOCK;
    return finish_call(p, b >= 0 ? 0 : NOTFOUND);
}

static OSErr dt_setcomment(DTPBPtr p) {
    struct db *d = by_ref(p);
    UInt32 id;
    if (!d) return finish_call(p, rfNumErr);
    if (!(id = node_id(d, p))) return finish_call(p, fnfErr);
    LOCK;
    set_note(d, id, p->ioDTBuffer, p->ioDTReqCount);
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_removecomment(DTPBPtr p) {
    struct db *d = by_ref(p);
    UInt32 id;
    if (!d) return finish_call(p, rfNumErr);
    if (!(id = node_id(d, p))) return finish_call(p, fnfErr);
    LOCK;
    set_note(d, id, 0, 0);
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_getcomment(DTPBPtr p) {
    struct db *d = by_ref(p);
    UInt32 id;
    int k;
    OSErr e = NOTFOUND;
    if (!d) return finish_call(p, rfNumErr);
    p->ioDTActCount = 0;
    if (!(id = node_id(d, p))) return finish_call(p, fnfErr);
    LOCK;
    for (k = 0; k < d->nn; k++)
        if (d->n[k].id == id) {
            if (p->ioDTBuffer) memcpy(p->ioDTBuffer, d->n[k].text, d->n[k].len);
            p->ioDTActCount = d->n[k].len;
            e = 0;
            break;
        }
    UNLOCK;
    return finish_call(p, e);
}

static OSErr dt_reset(DTPBPtr p) {
    struct db *d = by_ref(p);
    if (!d) return finish_call(p, rfNumErr);
    LOCK;
    empty(d);
    d->dirty = 1;
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_delete(DTPBPtr p) {
    struct db *d;
    short v = host_vol(p);
    LOCK;
    if ((d = by_vol(v, 0))) {
        empty(d);
        d->dirty = 1;
    }
    UNLOCK;
    return finish_call(p, 0);
}

static OSErr dt_rebuild(DTPBPtr p) {
    struct db *d;
    short v = host_vol(p);
    int k;
    /* the comments stay */
    LOCK;
    if ((d = by_vol(v, 1)) && !d->scan) {
        for (k = 0; k < d->ni; k++) free(d->i[k].data);
        d->na = d->ni = 0;
        d->dirty = 1;
        start_scan(d);
    }
    if (d && d->scan) d->rebuild = 1;
    UNLOCK;
    return finish_call(p, d ? 0 : nsvErr);
}

/* 10.5 says rfNumErr when it is finished */
static OSErr dt_status(DTPBPtr p) {
    struct db *d;
    short v = host_vol(p);
    LOCK;
    d = by_vol(v, 0);
    UNLOCK;
    if (!d) return finish_call(p, nsvErr);
    if (!d->scan || !d->rebuild) return finish_call(p, rfNumErr);
    p->ioDTActCount = d->percent;
    return finish_call(p, 0);
}

static OSErr dt_cancel(DTPBPtr p) {
    struct db *d;
    short v = host_vol(p);
    LOCK;
    d = by_vol(v, 0);
    if (d && d->scan) d->cancel = 1;
    UNLOCK;
    return finish_call(p, d ? 0 : nsvErr);
}

extern OSErr PBDTRebuildAsync(DTPBPtr), PBDTGetRebuildStatus(DTPBPtr), PBDTCancelRebuild(DTPBPtr);
#define INTERPOSE(n, o)                   \
    __attribute__((used)) static struct { \
        const void *a, *b;                \
    } _ip_##o __attribute__((section("__DATA,__interpose"))) = {(const void *)&n, (const void *)&o};
INTERPOSE(dt_open, PBDTGetPath)
INTERPOSE(dt_openinform, PBDTOpenInform)
INTERPOSE(dt_close, PBDTCloseDown)
INTERPOSE(dt_addicon, PBDTAddIconSync)
INTERPOSE(dt_geticon, PBDTGetIconSync)
INTERPOSE(dt_iconinfo, PBDTGetIconInfoSync)
INTERPOSE(dt_addappl, PBDTAddAPPLSync)
INTERPOSE(dt_removeappl, PBDTRemoveAPPLSync)
INTERPOSE(dt_getappl, PBDTGetAPPLSync)
INTERPOSE(dt_setcomment, PBDTSetCommentSync)
INTERPOSE(dt_removecomment, PBDTRemoveCommentSync)
INTERPOSE(dt_getcomment, PBDTGetCommentSync)
INTERPOSE(dt_reset, PBDTResetSync)
INTERPOSE(dt_delete, PBDTDeleteSync)
INTERPOSE(dt_rebuild, PBDTRebuildAsync)
INTERPOSE(dt_status, PBDTGetRebuildStatus)
INTERPOSE(dt_cancel, PBDTCancelRebuild)
