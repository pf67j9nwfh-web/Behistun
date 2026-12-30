/* attr.c - getattrlist / setattrlist / getdirentriesattr for the guest (the Carbon File Manager's
   way to the file system). The host call does the work; the attribute buffer is rebuilt in the guest's
   layout: big-endian, a 32-bit process's 8-byte timespec, and attrreference_t offsets recomputed
   because the fixed part changes size. Attributes come in the canonical order of <sys/attr.h>. */
#include "ppcx.h"
#include <sys/mount.h>
#include <errno.h>
#include <stdlib.h>
#include <fcntl.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <strings.h>

/* attribute kinds */
enum { T_U32 = 1, T_U64, T_TS, T_REF, T_RAW, T_FSID, T_OBJID, T_ATTRSET };

/* raw: size of a T_RAW (bytes copied as they are) or u32 words (swapped) */
typedef struct {
    u32 bit;
    int type;
    int raw;
} adesc_t;

/* T_RAW with raw > 0: bytes copied unchanged (Finder info is stored big-endian); raw < 0: -raw u32 words swapped */
static const adesc_t g_common_attrs[] = {
    {ATTR_CMN_RETURNED_ATTRS, T_ATTRSET, 0},
    {ATTR_CMN_NAME, T_REF, 0},
    {ATTR_CMN_DEVID, T_U32, 0},
    {ATTR_CMN_FSID, T_FSID, 0},
    {ATTR_CMN_OBJTYPE, T_U32, 0},
    {ATTR_CMN_OBJTAG, T_U32, 0},
    {ATTR_CMN_OBJID, T_OBJID, 0},
    {ATTR_CMN_OBJPERMANENTID, T_OBJID, 0},
    {ATTR_CMN_PAROBJID, T_OBJID, 0},
    {ATTR_CMN_SCRIPT, T_U32, 0},
    {ATTR_CMN_CRTIME, T_TS, 0},
    {ATTR_CMN_MODTIME, T_TS, 0},
    {ATTR_CMN_CHGTIME, T_TS, 0},
    {ATTR_CMN_ACCTIME, T_TS, 0},
    {ATTR_CMN_BKUPTIME, T_TS, 0},
    {ATTR_CMN_FNDRINFO, T_RAW, 32},
    {ATTR_CMN_OWNERID, T_U32, 0},
    {ATTR_CMN_GRPID, T_U32, 0},
    {ATTR_CMN_ACCESSMASK, T_U32, 0},
    {ATTR_CMN_FLAGS, T_U32, 0},
    {ATTR_CMN_USERACCESS, T_U32, 0},
    {ATTR_CMN_EXTENDED_SECURITY, T_REF, 0},
    {ATTR_CMN_UUID, T_RAW, 16},
    {ATTR_CMN_GRPUUID, T_RAW, 16},
    {ATTR_CMN_FILEID, T_U64, 0},
    {ATTR_CMN_PARENTID, T_U64, 0},
    {0x08000000 /* ATTR_CMN_FULLPATH */, T_REF, 0},
};
static const adesc_t g_volume_attrs[] = {
    {ATTR_VOL_FSTYPE, T_U32, 0},
    {ATTR_VOL_SIGNATURE, T_U32, 0},
    {ATTR_VOL_SIZE, T_U64, 0},
    {ATTR_VOL_SPACEFREE, T_U64, 0},
    {ATTR_VOL_SPACEAVAIL, T_U64, 0},
    {ATTR_VOL_MINALLOCATION, T_U64, 0},
    {ATTR_VOL_ALLOCATIONCLUMP, T_U64, 0},
    {ATTR_VOL_IOBLOCKSIZE, T_U32, 0},
    {ATTR_VOL_OBJCOUNT, T_U32, 0},
    {ATTR_VOL_FILECOUNT, T_U32, 0},
    {ATTR_VOL_DIRCOUNT, T_U32, 0},
    {ATTR_VOL_MAXOBJCOUNT, T_U32, 0},
    {ATTR_VOL_MOUNTPOINT, T_REF, 0},
    {ATTR_VOL_NAME, T_REF, 0},
    {ATTR_VOL_MOUNTFLAGS, T_U32, 0},
    {ATTR_VOL_MOUNTEDDEVICE, T_REF, 0},
    {ATTR_VOL_ENCODINGSUSED, T_U64, 0},
    {ATTR_VOL_CAPABILITIES, T_RAW, -8},
    {ATTR_VOL_UUID, T_RAW, 16},
    {ATTR_VOL_ATTRIBUTES, T_RAW, -10},
};
static const adesc_t g_dir_attrs[] = {
    {ATTR_DIR_LINKCOUNT, T_U32, 0}, {ATTR_DIR_ENTRYCOUNT, T_U32, 0}, {ATTR_DIR_MOUNTSTATUS, T_U32, 0}};
static const adesc_t g_file[] = {
    {ATTR_FILE_LINKCOUNT, T_U32, 0},
    {ATTR_FILE_TOTALSIZE, T_U64, 0},
    {ATTR_FILE_ALLOCSIZE, T_U64, 0},
    {ATTR_FILE_IOBLOCKSIZE, T_U32, 0},
    {ATTR_FILE_CLUMPSIZE, T_U32, 0},
    {ATTR_FILE_DEVTYPE, T_U32, 0},
    {ATTR_FILE_FILETYPE, T_U32, 0},
    {ATTR_FILE_FORKCOUNT, T_U32, 0},
    {ATTR_FILE_FORKLIST, T_REF, 0},
    {ATTR_FILE_DATALENGTH, T_U64, 0},
    {ATTR_FILE_DATAALLOCSIZE, T_U64, 0},
    {ATTR_FILE_DATAEXTENTS, T_RAW, -16},
    {ATTR_FILE_RSRCLENGTH, T_U64, 0},
    {ATTR_FILE_RSRCALLOCSIZE, T_U64, 0},
    {ATTR_FILE_RSRCEXTENTS, T_RAW, -16},
};
static const adesc_t g_fork[] = {{ATTR_FORK_TOTALSIZE, T_U64, 0}, {ATTR_FORK_ALLOCSIZE, T_U64, 0}};

static const struct {
    const adesc_t *d;
    int n;
} g_groups[5] = {
    {g_common_attrs, sizeof g_common_attrs / sizeof g_common_attrs[0]},
    {g_volume_attrs, sizeof g_volume_attrs / sizeof g_volume_attrs[0]},
    {g_dir_attrs, sizeof g_dir_attrs / sizeof g_dir_attrs[0]},
    {g_file, sizeof g_file / sizeof g_file[0]},
    {g_fork, sizeof g_fork / sizeof g_fork[0]},
};

/* the guest's struct attrlist at a */
static void get_alist(ga_t a, struct attrlist *al) {
    memset(al, 0, sizeof *al);
    al->bitmapcount = ld16(a);
    al->reserved = ld16(a + 2);
    al->commonattr = ld32(a + 4);
    al->volattr = ld32(a + 8);
    al->dirattr = ld32(a + 12);
    al->fileattr = ld32(a + 16);
    al->forkattr = ld32(a + 20);
}

static u32 attr_host_size(int t, int raw) { /* the host's size of an attribute */
    switch (t) {
    case T_U32: return 4;
    case T_U64: return 8;
    case T_TS: return 16;
    case T_REF: return 8;
    case T_FSID:
    case T_OBJID: return 8;
    case T_ATTRSET: return 20;
    default: return (u32)(raw > 0 ? raw : -raw * 4);
    }
}

static u32 attr_guest_size(int t, int raw) {
    return t == T_TS ? 2 * WSZ : attr_host_size(t, raw);
}

static u32 align4(u32 v) {
    return (v + 3) & ~3u;
}

/* File names as 10.6's HFS+ gave them: decomposed (NFD), whatever spelling made the file. APFS keeps the
   spelling it was given, and native apps usually write precomposed names (NFC): a PowerPC app listing a folder
   then saw a name byte for byte unlike its own (decomposed) spelling of the same name. Names from readdir,
   getattrlist and getdirentriesattr on APFS and HFS volumes are handed over decomposed the way HFS+ does it
   (CFStringGetFileSystemRepresentation). Opening by either spelling works there (normalisation-insensitive);
   other file systems (SMB, FAT) are left as they are. tests/ppc/normq. PPCX_NO_NFD=1: as given. */
static __thread int t_decompose_names;

static int nfd_fs(const struct statfs *sf) {
    return !strcmp(sf->f_fstypename, "apfs") || !strcmp(sf->f_fstypename, "hfs");
}

static int nfd_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_NFD");
    return on;
}

static int nfd_fd(int fd) {
    struct statfs sf;
    return nfd_on() && fd >= 0 && !fstatfs(fd, &sf) && nfd_fs(&sf);
}

static int nfd_path(const char *p) {
    struct statfs sf;
    return nfd_on() && p && !statfs(p, &sf) && nfd_fs(&sf);
}

/* s: len bytes, the last a NUL. Returns the decomposed name's length (with its NUL) in out, 0 when unchanged */
static u32 nfd_conv(const u8 *s, u32 len, u8 *out, u32 osz) {
    u32 i;
    CFStringRef cs;
    u32 n = 0;
    if (!len || s[len - 1]) return 0;
    for (i = 0; i + 1 < len && s[i] < 0x80; i++);
    if (i + 1 >= len) return 0; /* (ASCII: as it is) */
    if (!(cs = CFStringCreateWithBytes(NULL, s, (CFIndex)(len - 1), kCFStringEncodingUTF8, false))) return 0;
    if (CFStringGetFileSystemRepresentation(cs, (char *)out, (CFIndex)osz)) {
        n = (u32)strlen((char *)out) + 1;
        if (n == len && !memcmp(out, s, len)) n = 0;
    }
    CFRelease(cs);
    return n;
}

/* The script that a name is in (ATTR_CMN_SCRIPT). Up to 10.6 or so the kernel noted it for each file, from the name and
   the user's language; today's says 0, Roman, for all on HFS+ and 0x7e, Unicode, on APFS, and Carbon's older calls
   (FSSpec, PBGetCatInfo) then gave "???#1F1" for a Japanese name, to Mac OS 9 too. The user's own if all of the name
   can be written in it, else Roman. PPCX_NO_NAMESCRIPT=1: as given. */
static int name_enc(void) {
    static int enc = -1;
    if (enc < 0)
        enc = getenv("PPCX_NO_NAMESCRIPT") || CFStringGetSystemEncoding() > 0x7f ? 0 : (int)CFStringGetSystemEncoding();
    return enc;
}

/* for a record without the name (PBGetCatInfo asks so) */
static __thread const u8 *t_name;
static __thread u32 t_namelen;

static u32 name_script(const u8 *s, u32 len, u32 as) {
    int enc = name_enc();
    u32 i;
    CFStringRef cs;
    CFMutableStringRef m;
    CFIndex n;
    for (i = 0; s && i < len && s[i] && s[i] < 0x80; i++);
    if (!enc || !s || i >= len || !s[i] ||
        !(cs = CFStringCreateWithBytes(NULL, s, (CFIndex)strnlen((const char *)s, len), kCFStringEncodingUTF8, false)))
        return as;
    if ((m = CFStringCreateMutableCopy(NULL, 0, cs))) {
        CFStringNormalize(m, kCFStringNormalizationFormC);
        n = CFStringGetLength(m);
        if (CFStringGetBytes(m, CFRangeMake(0, n), (CFStringEncoding)enc, 0, false, NULL, 0, NULL) == n)
            as = (u32)enc;
        else if (CFStringGetBytes(m, CFRangeMake(0, n), kCFStringEncodingMacRoman, 0, false, NULL, 0, NULL) == n)
            as = 0;
        CFRelease(m);
    }
    CFRelease(cs);
    return as;
}

/* isdir: 1 a directory, 0 not, -1 unknown (then ATTR_CMN_OBJTYPE decides, if asked for): the kernel
   returns directory attributes only for a directory and file attributes only for anything else, and
   neither with volume attributes */
/* The file number of the top folder of a disk of another format (exFAT: 5), 0 for one that has 2 as on HFS+. 10.4's
   CarbonCore knows a disk connected while the program runs by that 2: an exFAT one was taken for a folder of the
   startup disk, and Mac OS 9 didn't list it. It is given as 2 (convert_record). */
static __thread u32 t_root;

static u32 other_root(const char *p, int fd) {
    struct statfs sf;
    struct stat st;
    return guest_tiger() && !(p ? statfs(p, &sf) : fstatfs(fd, &sf)) && !nfd_fs(&sf) && !stat(sf.f_mntonname, &st) &&
                   st.st_ino != 2
               ? (u32)st.st_ino
               : 0;
}

/* one record: host attribute buffer h (starting at its u32 length) to the guest at g (room gsz).
   returns the guest record's length, or 0 if it does not fit */
static u32 convert_record(const u8 *h, const struct attrlist *al, ga_t g, u32 gsz, int pack_inval, int isdir) {
    u32 sets[5] = {al->commonattr, al->volattr, al->dirattr, al->fileattr, al->forkattr}, have[5];
    u32 hp = 4, gp = 4, gi, k;
    int grp;

    struct {
        u32 gpos;
        const u8 *data;
        u32 len;
        int filesec;
    } refs[16];

    int nref = 0;
    memcpy(have, sets, sizeof have);
    if ((al->commonattr & ATTR_CMN_RETURNED_ATTRS) && !pack_inval) {
        u32 w[5];
        memcpy(w, h + 4, 20);
        have[0] = w[0] | ATTR_CMN_RETURNED_ATTRS;
        have[1] = w[1];
        have[2] = w[2];
        have[3] = w[3];
        have[4] = w[4];
        for (k = 0; k < 5; k++) have[k] &= sets[k];
    }
    if (have[1]) have[2] = have[3] = have[4] = 0;
    /* the fixed part */
    for (grp = 0; grp < 5; grp++)
        for (gi = 0; gi < (u32)g_groups[grp].n; gi++) {
            const adesc_t *d = &g_groups[grp].d[gi];
            u32 hs, gs;
            if (grp == 2 && isdir == 0) break;
            if (grp == 3 && isdir == 1) break;
            if (grp == 4 && isdir == 1) break;
            if (!(have[grp] & d->bit)) continue;
            if (grp == 1 && d->bit == ATTR_VOL_INFO) continue;
            hs = attr_host_size(d->type, d->raw);
            gs = attr_guest_size(d->type, d->raw);
            if (gp + gs > gsz) return 0;
            switch (d->type) {
            /* (the startup disk is writable: sys.c fix_rdonly) */
            case T_U32: {
                u32 v;
                memcpy(&v, h + hp, 4);
                if (grp == 1 && d->bit == ATTR_VOL_MOUNTFLAGS && !getenv("PPCX_ROOT_LOCKED")) v &= ~(u32)MNT_RDONLY;
                /* APFS volumes give 'BD' (0x4244), HFS standard's signature, and 10.6 CarbonCore (FSMount::hfsstandard)
                   then took them for HFS standard volumes, whose dates are local time: every date in daylight time it
                   set came out an hour late and every one it read an hour early (FSSetCatalogInfo / FSGetCatalogInfo,
                   tests/ppc/dateq). This macOS cannot mount HFS standard at all, so a 'BD' here is APFS: given as 'H+',
                   as 10.6's own startup disk did. PPCX_NO_VOLSIGFIX=1: as given. */
                if (grp == 1 && d->bit == ATTR_VOL_SIGNATURE && v == 0x4244 && !getenv("PPCX_NO_VOLSIGFIX")) v = 0x482B;
                if (grp == 0 && d->bit == ATTR_CMN_SCRIPT && (!v || v == 0x7e))
                    v = nref && (have[0] & ATTR_CMN_NAME) ? name_script(refs[0].data, refs[0].len, v)
                                                          : name_script(t_name, t_namelen, v);
                st32(g + gp, v);
                if (grp == 0 && d->bit == ATTR_CMN_OBJTYPE && isdir < 0) isdir = v == 2 /* VDIR */;
                break;
            }
            case T_U64: {
                u64 v;
                memcpy(&v, h + hp, 8);
                st64(g + gp, v);
                break;
            }
            /* (whole seconds: sys.c put_ts) */
            case T_TS: {
                s64 sec;
                long ns;
                memcpy(&sec, h + hp, 8);
                memcpy(&ns, h + hp + 8, 8);
                stl(g + gp, (reg_t)sec);
                stl(g + gp + WSZ, 0);
                (void)ns;
                break;
            }
            case T_FSID:
            case T_OBJID: {
                u32 v[2];
                memcpy(v, h + hp, 8);
                if (d->type == T_OBJID && t_root && v[0] == t_root) v[0] = 2;
                st32(g + gp, v[0]);
                st32(g + gp + 4, v[1]);
                break;
            }
            case T_ATTRSET: {
                u32 v[5];
                memcpy(v, h + hp, 20);
                for (k = 0; k < 5; k++) st32(g + gp + 4 * k, v[k]);
                break;
            }
            case T_REF: {
                s32 off;
                u32 len;
                memcpy(&off, h + hp, 4);
                memcpy(&len, h + hp + 4, 4);
                if (grp == 0 && d->bit == ATTR_CMN_NAME && len > 11 &&
                    !memcmp(h + hp + off + len - 11, ".prebridge", 11)) {
                    /* (the Rosetta-patched library's original copy, which ppcx opens: the guest knows it by its own
                     * name) */
                    ((u8 *)(uintptr_t)h)[hp + off + len - 11] = 0;
                    len -= 10;
                }
                if (nref < 16) {
                    refs[nref].gpos = gp;
                    refs[nref].data = h + hp + off;
                    refs[nref].len = len;
                    refs[nref].filesec = grp == 0 && d->bit == ATTR_CMN_EXTENDED_SECURITY;
                    if (t_decompose_names && grp == 0 && d->bit == ATTR_CMN_NAME) {
                        static __thread u8 nb[16][1024];
                        u32 nl = nfd_conv(refs[nref].data, len, nb[nref], sizeof nb[nref]);
                        if (nl) {
                            refs[nref].data = nb[nref];
                            refs[nref].len = nl;
                        }
                    }
                    nref++;
                }
                break;
            }
            case T_RAW:
                if (d->raw > 0)
                    memcpy(GPTR(g + gp), h + hp, (size_t)d->raw);
                else
                    for (k = 0; k < (u32)-d->raw; k++) {
                        u32 v;
                        memcpy(&v, h + hp + 4 * k, 4);
                        /* exchangedata: APFS has none, sys.c's exchanges the contents in place. CarbonCore asks the
                           volume first and FSExchangeObjects gave up without calling it (Word: "cannot save this
                           document due to a naming or permissions error", its work file) */
                        if (grp == 1 && d->bit == ATTR_VOL_CAPABILITIES && (k == 1 || k == 5) &&
                            !getenv("PPCX_NO_XCHG"))
                            v |= VOL_CAP_INT_EXCHANGEDATA;
                        st32(g + gp + 4 * k, v);
                    }
                break;
            }
            hp += align4(hs);
            gp += align4(gs);
        }
    /* the variable part: names and the like, each 4-byte aligned after the fixed part */
    for (k = 0; k < (u32)nref; k++) {
        u32 at = align4(gp);
        if (at + refs[k].len > gsz) return 0;
        mem_copyout(g + at, refs[k].data, refs[k].len);
        if (refs[k].filesec && refs[k].len >= 44) {
            /* kauth_filesec: its integers in the guest's byte order (magic, the ACL's count and flags, each
               entry's flags and rights; the GUIDs are bytes). Copied as they were, DesktopServices read an ACL
               of 16 million entries for the home folder and every open or save panel crashed in TNode */
            u32 n, i;
            memcpy(&n, refs[k].data + 36, 4);
            st32(g + at, *(const u32 *)(const void *)refs[k].data);
            st32(g + at + 36, n);
            st32(g + at + 40, *(const u32 *)(const void *)(refs[k].data + 40));
            for (i = 0; n != 0xffffffffu && i < n && 44 + 24 * (i + 1) <= refs[k].len; i++) {
                st32(g + at + 44 + 24 * i + 16, *(const u32 *)(const void *)(refs[k].data + 44 + 24 * i + 16));
                st32(g + at + 44 + 24 * i + 20, *(const u32 *)(const void *)(refs[k].data + 44 + 24 * i + 20));
            }
        }
        st32(g + refs[k].gpos, at - refs[k].gpos);
        st32(g + refs[k].gpos + 4, refs[k].len);
        gp = at + refs[k].len;
    }
    gp = align4(gp);
    st32(g, gp);
    return gp;
}

/* searchfs(path, fssearchblock, nummatches, scriptcode, options, searchstate): Carbon's catalog search
   (FSCatalogSearch, PBCatSearch: "find files named..." over a whole volume) was unimplemented, and the File
   Manager answered ioErr (-36). The guest's search block (32-bit pointers and sizes) and its two parameter
   records (attribute records in the guest's layout, like setattrlist's: big-endian, 8-byte timespecs) go to the
   host's; each record found comes back through convert_record. The search state is the kernel's own, opaque, of
   the same size on both sides: passed as it is. tests/ppc/sysq2 (searches for a file it made). */
static u32 record_to_host(ga_t g, ga_t gsz, const struct attrlist *al, u8 *h, u32 hsz) {
    u32 sets[5] = {al->commonattr, al->volattr, al->dirattr, al->fileattr, al->forkattr}, gp = 4, hp = 4, gi, k;
    int grp;

    struct {
        u32 hpos;
        ga_t gdata;
        u32 len;
    } refs[8];

    int nref = 0;
    if (gsz < 4 || !mem_mapped(g, gsz)) return 0;
    for (grp = 0; grp < 5; grp++)
        for (gi = 0; gi < (u32)g_groups[grp].n; gi++) {
            const adesc_t *d = &g_groups[grp].d[gi];
            u32 hs, gs;
            if (!(sets[grp] & d->bit)) continue;
            hs = attr_host_size(d->type, d->raw);
            gs = attr_guest_size(d->type, d->raw);
            if (gp + gs > gsz || hp + hs > hsz) return 0;
            switch (d->type) {
            case T_U32: {
                u32 v = ld32(g + gp);
                memcpy(h + hp, &v, 4);
                break;
            }
            case T_U64: {
                u64 v = (u64)ld32(g + gp) << 32 | ld32(g + gp + 4);
                memcpy(h + hp, &v, 8);
                break;
            }
            case T_TS: {
                s64 sec = (sreg_t)ldl(g + gp);
                long ns = (sreg_t)ldl(g + gp + WSZ);
                memcpy(h + hp, &sec, 8);
                memcpy(h + hp + 8, &ns, 8);
                break;
            }
            case T_FSID:
            case T_OBJID: {
                u32 v[2] = {ld32(g + gp), ld32(g + gp + 4)};
                memcpy(h + hp, v, 8);
                break;
            }
            case T_ATTRSET:
                for (k = 0; k < 5; k++) {
                    u32 v = ld32(g + gp + 4 * k);
                    memcpy(h + hp + 4 * k, &v, 4);
                }
                break;
            case T_REF: {
                s32 off = (s32)ld32(g + gp);
                u32 len = ld32(g + gp + 4);
                if (nref < 8 && off > 0 && (u32)off + len <= gsz - gp) {
                    refs[nref].hpos = hp;
                    refs[nref].gdata = g + gp + (u32)off;
                    refs[nref].len = len;
                    nref++;
                } else
                    memset(h + hp, 0, 8);
                break;
            }
            case T_RAW:
                if (d->raw > 0)
                    memcpy(h + hp, GPTR(g + gp), (size_t)d->raw);
                else
                    for (k = 0; k < (u32)-d->raw; k++) {
                        u32 v = ld32(g + gp + 4 * k);
                        memcpy(h + hp + 4 * k, &v, 4);
                    }
                break;
            }
            gp += align4(gs);
            hp += align4(hs);
        }
    for (k = 0; k < (u32)nref; k++) {
        u32 at = align4(hp);
        s32 off = (s32)(at - refs[k].hpos);
        if (at + refs[k].len > hsz) return 0;
        memcpy(h + at, GPTR(refs[k].gdata), refs[k].len);
        memcpy(h + refs[k].hpos, &off, 4);
        memcpy(h + refs[k].hpos + 4, &refs[k].len, 4);
        hp = at + refs[k].len;
    }
    hp = align4(hp);
    memcpy(h, &hp, 4);
    return hp;
}

/* searchfs(path, searchblock, &matches, script, options, state), the File Manager's catalog search: the search
   criteria and the attribute lists translated for this Mac's call, the records found put back in the guest's
   layout. hpath: the volume's path here. */
int attr_searchfs(cpu_t *c, const char *hpath) {
    ga_t sb = ga_of(c->gpr[4]), nmp = ga_of(c->gpr[5]), stp = ga_of(c->gpr[8]), rbuf, rsz;
    u32 maxm;
    ga_t sp1, sz1, sp2, sz2;
    u32 used = 0, k, n2 = 0;
    struct fssearchblock b;
    struct attrlist ra, sa;
    u8 *p1 = NULL, *p2 = NULL, *rb = NULL;
    u_long n = 0;
    int r, e;
    size_t hsz;
    if (!mem_mapped(sb, WSZ == 8 ? 104 : 64) || !mem_mapped(nmp, 4) || !mem_mapped(stp, 556)) {
        errno = EFAULT;
        return -1;
    }
    if (!ldp(sb) || !mem_mapped(ldp(sb), 24)) {
        errno = EFAULT;
        return -1;
    }
    get_alist(ldp(sb), &ra);
    get_alist(sb + (WSZ == 8 ? 80 : 40), &sa);
    rbuf = ldp(sb + WSZ);
    rsz = (ga_t)ldl(sb + 2 * WSZ);
    maxm = (u32)ldl(sb + 3 * WSZ);
    sp1 = ldp(sb + 6 * WSZ);
    sz1 = ga_of(ldl(sb + 7 * WSZ));
    sp2 = ldp(sb + 8 * WSZ);
    sz2 = ga_of(ldl(sb + 9 * WSZ));
    if (!mem_mapped(rbuf, rsz ? rsz : 1)) {
        errno = EFAULT;
        return -1;
    }
    memset(&b, 0, sizeof b);
    p1 = calloc(1, (size_t)sz1 * 2 + 256);
    p2 = calloc(1, (size_t)sz2 * 2 + 256);
    hsz = (size_t)rsz * 2 + 4096;
    rb = malloc(hsz);
    if (!p1 || !p2 || !rb) {
        free(p1);
        free(p2);
        free(rb);
        errno = ENOMEM;
        return -1;
    }
    b.returnattrs = &ra;
    b.returnbuffer = rb;
    b.returnbuffersize = hsz;
    b.maxmatches = maxm;
    b.timelimit.tv_sec = (sreg_t)ldl(sb + 4 * WSZ);
    b.timelimit.tv_usec = (s32)ld32(sb + 5 * WSZ);
    b.searchparams1 = p1;
    b.sizeofsearchparams1 = sp1 ? record_to_host(sp1, sz1, &sa, p1, sz1 * 2 + 256) : 0;
    b.searchparams2 = p2;
    b.sizeofsearchparams2 = sp2 ? record_to_host(sp2, sz2, &sa, p2, sz2 * 2 + 256) : 0;
    b.searchattrs = sa;
    { /* the startup disk: this Mac's "/" is the sealed system volume; its users' files and /Applications are on the
         Data volume (one disk to the guest, two volumes here). A catalog search of it searches the Data volume,
         where whatever an app looks for is. PPCX_SEARCHFS_SYSVOL=1: the system volume, as asked. */
        struct statfs sf;
        if (!getenv("PPCX_SEARCHFS_SYSVOL") && !statfs(hpath, &sf) && !strcmp(sf.f_mntonname, "/") &&
            !statfs("/System/Volumes/Data", &sf) && !strcmp(sf.f_mntonname, "/System/Volumes/Data"))
            hpath = "/System/Volumes/Data";
    }
    t_decompose_names = nfd_path(hpath);
    t_root = other_root(hpath, -1);
    r = searchfs(hpath, &b, &n, (unsigned)c->gpr[6], (unsigned)c->gpr[7], (struct searchstate *)GPTR(stp));
    e = errno;
    TR(1, "[attr] searchfs %s (attrs %08x, params %u/%u bytes, max %u) -> %d errno %d, %lu found\n", hpath,
        sa.commonattr, (unsigned)b.sizeofsearchparams1, (unsigned)b.sizeofsearchparams2, maxm, r, r ? e : 0,
        (unsigned long)n);
    if (r == 0 || e == EAGAIN) {
        const u8 *h = rb;
        for (k = 0; k < (u32)n; k++) {
            u32 hl, gl;
            memcpy(&hl, h, 4);
            if (!hl || (size_t)(h - rb) + hl > hsz) break;
            /* (no room: the rest is not handed over) */
            if (!(gl = convert_record(h, &ra, rbuf + used, rsz - used, 0, -1))) break;
            used += gl;
            h += hl;
            n2++;
        }
        n = n2;
    }
    t_decompose_names = 0;
    stl(nmp, (reg_t)n);
    free(p1);
    free(p2);
    free(rb);
    errno = e;
    return r;
}

/* getattrlist(path, alist, buf, size, options) and fgetattrlist(fd, ...) */
int attr_get(cpu_t *c, const char *hpath, int fd) {
    reg_t *r = c->gpr;
    ga_t alp = ga_of(r[4]), buf = ga_of(r[5]);
    u32 size = r[6], opts = r[7];
    struct attrlist al;
    u8 *h;
    int e, isdir;
    u32 hsz = size * 2 + 4096;
    get_alist(alp, &al);
    if (al.bitmapcount != ATTR_BIT_MAP_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if (!(h = calloc(1, hsz))) {
        errno = ENOMEM;
        return -1;
    }
    /* (Photos' pictures: media.c) */
    media_attr(hpath, al.commonattr, al.volattr, al.dirattr, al.fileattr, al.forkattr);
    e = hpath ? getattrlist(hpath, &al, h, hsz, opts) : fgetattrlist(fd, &al, h, hsz, opts);
    if (e) {
        int k = errno;
        free(h);
        TR(1, "[attr] get %s: errno %d\n", hpath ? hpath : "(fd)", k);
        errno = k;
        return -1;
    }
    if ((al.commonattr & ATTR_CMN_PAROBJID) && !getenv("PPCX_NO_ROOTPARFIX")) {
        /* An APFS volume root says its parent is itself (2); HFS+ said 1 (fsRtParID), and Carbon walks parents
           until it sees 1: CFURL's HFS path (Excel 2004 at launch) and NSSavePanel spun for ever. (liboah) */
        struct attrlist q;

        struct {
            u32 len;
            fsobj_id_t obj, par;
        } __attribute__((packed)) ids;

        memset(&q, 0, sizeof q);
        q.bitmapcount = ATTR_BIT_MAP_COUNT;
        q.commonattr = ATTR_CMN_OBJID | ATTR_CMN_PAROBJID;
        static u64 rootino;
        static int rootdone;
        extern char g_root[];
        extern int sys_root_is_host(void);
        if (!rootdone) {
            struct stat rs;
            rootdone = 1;
            if (g_root[0] && sys_root_is_host() && !getenv("PPCX_NO_ROOTCHILDPAR") && !stat(g_root, &rs))
                rootino = rs.st_ino;
        }
        if (!(hpath ? getattrlist(hpath, &q, &ids, sizeof ids, opts) : fgetattrlist(fd, &q, &ids, sizeof ids, opts)) &&
            (ids.obj.fid_objno == ids.par.fid_objno || (rootino && ids.par.fid_objno == (u32)rootino))) {
            /* (also: a folder of the root's copy that stands for this Mac's - /Library/Behistun/Applications for
               /Applications - has "/" for its parent, as the guest knows it: InDesign CS2 walked up from its
               Applications folder by parent IDs, looked for /Library/Behistun/Applications/Adobe InDesign
               CS2/Plug-ins, loaded only its Required plug-ins and said "Cannot load Spelling Service.framework
               because it requires Text Walker". PPCX_NO_ROOTCHILDPAR=1.) */
            u32 newpar = ids.obj.fid_objno == 2 || ids.obj.fid_objno == ids.par.fid_objno ? 1 : 2;
            u32 off = 4;
            if (al.commonattr & ATTR_CMN_RETURNED_ATTRS) off += sizeof(attribute_set_t);
            if (al.commonattr & ATTR_CMN_NAME) off += sizeof(attrreference_t);
            if (al.commonattr & ATTR_CMN_DEVID) off += sizeof(dev_t);
            if (al.commonattr & ATTR_CMN_FSID) off += sizeof(fsid_t);
            if (al.commonattr & ATTR_CMN_OBJTYPE) off += sizeof(fsobj_type_t);
            if (al.commonattr & ATTR_CMN_OBJTAG) off += sizeof(fsobj_tag_t);
            if (al.commonattr & ATTR_CMN_OBJID) off += sizeof(fsobj_id_t);
            if (al.commonattr & ATTR_CMN_OBJPERMANENTID) off += sizeof(fsobj_id_t);
            if (off + sizeof(fsobj_id_t) <= hsz) ((fsobj_id_t *)(h + off))->fid_objno = newpar;
        }
    }
    if ((al.commonattr & (ATTR_CMN_OBJID | ATTR_CMN_PAROBJID)) && hpath) {
        extern void sys_note_sysids(const char *, unsigned);
        sys_note_sysids(hpath, opts);
    }
    TR(1, "[attr] get %s: cmn %08x vol %08x dir %08x file %08x fork %08x opts %x, host %u bytes\n",
        hpath ? hpath : "(fd)", al.commonattr, al.volattr, al.dirattr, al.fileattr, al.forkattr, opts, *(u32 *)h);
    {
        struct stat st;
        isdir = -1;
        if (!(al.commonattr & ATTR_CMN_OBJTYPE) &&
            !(hpath ? (opts & FSOPT_NOFOLLOW ? lstat(hpath, &st) : stat(hpath, &st)) : fstat(fd, &st)))
            isdir = S_ISDIR(st.st_mode);
    }

    struct {
        u32 len;
        attrreference_t ref;
        char s[1024];
    } nm;

    if (name_enc() && (al.commonattr & (ATTR_CMN_SCRIPT | ATTR_CMN_NAME)) == ATTR_CMN_SCRIPT) {
        struct attrlist q;
        memset(&q, 0, sizeof q);
        q.bitmapcount = ATTR_BIT_MAP_COUNT;
        q.commonattr = ATTR_CMN_NAME;
        if (!(hpath ? getattrlist(hpath, &q, &nm, sizeof nm, opts & FSOPT_NOFOLLOW)
                    : fgetattrlist(fd, &q, &nm, sizeof nm, 0))) {
            t_name = (const u8 *)&nm.ref + nm.ref.attr_dataoffset;
            t_namelen = nm.ref.attr_length;
        }
    }
    t_decompose_names = (al.commonattr & ATTR_CMN_NAME) && (hpath ? nfd_path(hpath) : nfd_fd(fd));
    t_root =
        (al.commonattr & (ATTR_CMN_OBJID | ATTR_CMN_OBJPERMANENTID | ATTR_CMN_PAROBJID)) ? other_root(hpath, fd) : 0;
    if (!convert_record(h, &al, buf, size, (opts & FSOPT_PACK_INVAL_ATTRS) != 0, isdir)) {
        /* (too small: the guest gets what fits of the length word, as the kernel truncates) */
        if (size >= 4) st32(buf, size);
    }
    t_name = NULL;
    free(h);
    return 0;
}

/* setattrlist(path, alist, buf, size, options): the guest buffer to the host's layout */
int attr_set(cpu_t *c, const char *hpath, int fd) {
    reg_t *r = c->gpr;
    ga_t alp = ga_of(r[4]), buf = ga_of(r[5]);
    u32 size = r[6], opts = r[7];
    struct attrlist al;
    u8 *h;
    u32 sets[5], gp = 0, hp = 0, gi;
    int grp, e, nref = 0;

    struct {
        u32 hpos, len;
        ga_t gsrc;
    } refs[4];

    get_alist(alp, &al);
    sets[0] = al.commonattr;
    sets[1] = al.volattr;
    sets[2] = al.dirattr;
    sets[3] = al.fileattr;
    sets[4] = al.forkattr;
    if (!(h = calloc(1, size * 2 + 64))) {
        errno = ENOMEM;
        return -1;
    }
    for (grp = 0; grp < 5; grp++)
        for (gi = 0; gi < (u32)g_groups[grp].n; gi++) {
            const adesc_t *d = &g_groups[grp].d[gi];
            u32 hs, gs, k;
            if (!(sets[grp] & d->bit)) continue;
            hs = attr_host_size(d->type, d->raw);
            gs = attr_guest_size(d->type, d->raw);
            if (gp + gs > size) break;
            switch (d->type) {
            case T_U32: {
                u32 v = ld32(buf + gp);
                memcpy(h + hp, &v, 4);
                break;
            }
            case T_U64: {
                u64 v = ld64(buf + gp);
                memcpy(h + hp, &v, 8);
                break;
            }
            case T_TS: {
                s64 sec = (sreg_t)ldl(buf + gp);
                long ns = (sreg_t)ldl(buf + gp + WSZ);
                memcpy(h + hp, &sec, 8);
                memcpy(h + hp + 8, &ns, 8);
                break;
            }
            case T_FSID:
            case T_OBJID: {
                u32 v[2] = {ld32(buf + gp), ld32(buf + gp + 4)};
                memcpy(h + hp, v, 8);
                break;
            }
            case T_RAW:
                if (d->raw > 0)
                    memcpy(h + hp, GPTR(buf + gp), (size_t)d->raw);
                else
                    for (k = 0; k < (u32)-d->raw; k++) {
                        u32 v = ld32(buf + gp + 4 * k);
                        memcpy(h + hp + 4 * k, &v, 4);
                    }
                break;
            case T_REF:
                /* ATTR_CMN_EXTENDED_SECURITY (a kauth_filesec): NSFileManager puts the original file's ACL on its
                   replacement when a document is saved over (Pages '09: "The document could not be saved", EINVAL
                   here). The data follows the fixed part; its integers in this Mac's order (as attr_get swaps them).
                   Other references (names) are not set this way. PPCX_NO_SETACL=1: EINVAL as before. */
                if (grp == 0 && d->bit == ATTR_CMN_EXTENDED_SECURITY && !getenv("PPCX_NO_SETACL") && nref < 4) {
                    s32 off = (s32)ld32(buf + gp);
                    u32 len = ld32(buf + gp + 4);
                    if (len > 65536 || (u32)((s32)gp + off) + len > size) {
                        free(h);
                        errno = EINVAL;
                        return -1;
                    }
                    refs[nref].hpos = hp;
                    refs[nref].gsrc = buf + gp + (sreg_t)off;
                    refs[nref].len = len;
                    nref++;
                    break;
                }
                free(h);
                errno = EINVAL;
                return -1;
            /* (names and the like: not set this way) */
            default:
                free(h);
                errno = EINVAL;
                return -1;
            }
            hp += align4(hs);
            gp += align4(gs);
        }
    {
        int k;
        u32 at = align4(hp);
        for (k = 0; k < nref; k++) {
            u8 *dst = h + at;
            u32 len = refs[k].len, n, i;
            if (at + len > size * 2 + 64) {
                free(h);
                errno = EINVAL;
                return -1;
            }
            memcpy(dst, GPTR(refs[k].gsrc), len);
            if (len >= 44) {
                u32 v = ld32(refs[k].gsrc);
                memcpy(dst, &v, 4);
                n = ld32(refs[k].gsrc + 36);
                memcpy(dst + 36, &n, 4);
                v = ld32(refs[k].gsrc + 40);
                memcpy(dst + 40, &v, 4);
                for (i = 0; n != 0xffffffffu && i < n && 44 + 24 * (i + 1) <= len; i++) {
                    v = ld32(refs[k].gsrc + 44 + 24 * i + 16);
                    memcpy(dst + 44 + 24 * i + 16, &v, 4);
                    v = ld32(refs[k].gsrc + 44 + 24 * i + 20);
                    memcpy(dst + 44 + 24 * i + 20, &v, 4);
                }
            }
            {
                s32 o = (s32)(at - refs[k].hpos);
                memcpy(h + refs[k].hpos, &o, 4);
                memcpy(h + refs[k].hpos + 4, &len, 4);
            }
            at = align4(at + len);
        }
        if (nref) hp = at;
    }
    e = hpath ? setattrlist(hpath, &al, h, hp, opts) : fsetattrlist(fd, &al, h, hp, opts);
    {
        int k = errno;
        TR(1, "[attr] set %s%s: cmn %08x vol %08x dir %08x file %08x opts %u -> %s\n", hpath ? hpath : "fd ",
            hpath ? "" : "(fd)", sets[0], sets[1], sets[2], sets[3], opts, e ? strerror(k) : "ok");
        free(h);
        errno = k;
    }
    return e;
}

/* A directory's entries in HFS+ catalog order (by name, case-insensitively), as the guest's File Manager
   had them on 10.6: APFS lists them in hash order, and an indexed walk then met them in another order.
   Office 2004's Database Daemon looks in its folder for the first shared library of creator 'OPIM': on
   HFS+ that is Microsoft Framework (with the strings it needs), here it was Microsoft Synchronization, the
   daemon found no "Entourage Preferences" name, quit, and Word said "An unexpected error occurred while
   trying to load the Microsoft Framework library". The whole directory is read at the first call (the
   descriptor at its start) and handed out sorted from there. PPCX_NO_DIRSORT=1 turns it off. */

typedef struct {
    int fd;
    dev_t dev;
    ino_t ino;
    u8 **rec;
    u32 n, pos, state;
    struct attrlist al;
} dsort_t;

#define DS_SLOTS                                                                                                      \
    64 /* ponytail: fixed 64-slot cache for simultaneously open directories (deep recursive copiers like Vue 5 Esprit \
          exceed 8); upgrade to dynamic list if >64 concurrent dir fds needed */
static dsort_t g_sorted_dirs[DS_SLOTS];
static pthread_mutex_t g_ds_mu = PTHREAD_MUTEX_INITIALIZER;
/* (no names asked: the records are handed out in directory order) */
static __thread u32 g_ds_nameoff;
static __thread int g_ds_nosort;

static const char *rec_name(const u8 *r, u32 *len) {
    attrreference_t ar;
    u32 hl;
    memcpy(&hl, r, 4);
    memcpy(&ar, r + g_ds_nameoff, sizeof ar);
    if (g_ds_nameoff + (u32)ar.attr_dataoffset >= hl) {
        *len = 0;
        return "";
    }
    *len = ar.attr_length;
    return (const char *)r + g_ds_nameoff + ar.attr_dataoffset;
}

static int attr_record_cmp(const void *a, const void *b) {
    u32 la, lb;
    const char *na = rec_name(*(u8 *const *)a, &la), *nb = rec_name(*(u8 *const *)b, &lb);
    int r = strcasecmp(na, nb);
    return r ? r : strcmp(na, nb);
}

static void ds_free(dsort_t *d) {
    u32 k;
    for (k = 0; k < d->n; k++) free(d->rec[k]);
    free(d->rec);
    memset(d, 0, sizeof *d);
    d->fd = -1;
}

/* read the whole directory (fd at its start) into d, sorted; 0 when done */
static int ds_load(dsort_t *d, int fd, const struct attrlist *al, u32 opts) {
    u32 cap = 0, hsz = 256 * 1024;
    u8 *h = malloc(hsz);
    int n = 0;
    if (!h) return -1;
    d->rec = 0;
    d->n = 0;
    d->pos = 0;
    d->al = *al;
    for (;;) {
        u32 count = 256, base = 0, state = 0, k, hp = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        n = getdirentriesattr(fd, (struct attrlist *)al, h, hsz, &count, &base, &state, opts);
#pragma clang diagnostic pop
        if (getenv("PPCX_DIRTRACE"))
            fprintf(stderr,
                "[attr] host getdirentriesattr: %d, %u entries (errno %d; attrs %08x %08x %08x %08x %08x, options %x)\n",
                n, count, n < 0 ? errno : 0, al->commonattr, al->volattr, al->dirattr, al->fileattr, al->forkattr,
                opts);
        if (n < 0) {
            /* This Mac's APFS has no getdirentriesattr at all (ENOTSUP, whatever is asked): the records are made
               as for an empty answer below. tests/ppc/gdaq. PPCX_NO_GDEAEMUL=1: ENOTSUP, as before. */
            if (errno == ENOTSUP && !d->n && !getenv("PPCX_NO_GDEAEMUL")) n = 0;
            break;
        }
        d->state = state;
        for (k = 0; k < count; k++) {
            u32 hl;
            u8 *r;
            memcpy(&hl, h + hp, 4);
            if (!hl || hp + hl > hsz) break;
            if (d->n == cap) {
                u8 **nr = realloc(d->rec, (cap = cap ? cap * 2 : 64) * sizeof *nr);
                if (!nr) {
                    n = -1;
                    break;
                }
                d->rec = nr;
            }
            if (!(r = malloc(hl))) {
                n = -1;
                break;
            }
            memcpy(r, h + hp, hl);
            d->rec[d->n++] = r;
            hp += hl;
        }
        if (n != 0 || !count) break;
    }
    free(h);
    if (n >= 0 && !d->n && !getenv("PPCX_GDEA_EMPTY")) {
        /* This Mac's HFS answers getdirentriesattr with no entries at all: a disc image's folders were empty in
           Open windows (Vue 5), and 10.6's File Manager uses the call on HFS volumes. The records are made here
           then, an entry at a time (readdir, getattrlist: the same record). PPCX_GDEA_EMPTY=1: as it answers */
        int dfd = dup(fd);
        DIR *dd = dfd >= 0 ? fdopendir(dfd) : NULL;
        struct dirent *e;
        u8 *rb = malloc(8192);
        if (dd && rb) {
            rewinddir(dd);
            while ((e = readdir(dd))) {
                struct attrlist a1 = *al;
                u32 rl;
                u8 *r;
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                if (e->d_type == DT_DIR)
                    a1.fileattr = a1.forkattr = 0;
                else
                    a1.dirattr = 0;
                if (getattrlistat(fd, e->d_name, &a1, rb, 8192, FSOPT_NOFOLLOW | (opts & FSOPT_PACK_INVAL_ATTRS)))
                    continue;
                memcpy(&rl, rb, 4);
                if (rl < 4 || rl > 8192) continue;
                if (d->n == cap) {
                    u8 **nr = realloc(d->rec, (cap = cap ? cap * 2 : 64) * sizeof *nr);
                    if (!nr) break;
                    d->rec = nr;
                }
                if (!(r = malloc(rl))) break;
                memcpy(r, rb, rl);
                d->rec[d->n++] = r;
            }
            if (getenv("PPCX_DIRTRACE"))
                fprintf(stderr, "[attr] getdirentriesattr answered empty: %u records made\n", d->n);
        }
        if (dd)
            closedir(dd);
        else if (dfd >= 0)
            close(dfd);
        free(rb);
    }
    if (n < 0) {
        int e = errno;
        ds_free(d);
        errno = e;
        return -1;
    }
    if (!g_ds_nosort) qsort(d->rec, d->n, sizeof *d->rec, attr_record_cmp);
    return 0;
}

/* One getdirentriesattr call answered from the directory's sorted list: read whole and sorted when a listing
   starts, then handed out from where the last call ended. */
static int attr_getdirentries_sorted(cpu_t *c, s64 *res, const struct attrlist *al) {
    reg_t *r = c->gpr;
    ga_t buf = ga_of(r[5]);
    u32 size = r[6];
    ga_t countp = ga_of(r[7]), basep = ga_of(r[8]), statep = ga_of(r[9]);
    u32 opts = r[10];
    int fd = (int)r[3], i, slot = -1;
    struct stat st;
    dsort_t *d;
    u32 want = ld32(countp), k, gp = 0;
    if (fstat(fd, &st)) return -1;
    pthread_mutex_lock(&g_ds_mu);
    for (i = 0; i < DS_SLOTS; i++)
        if (g_sorted_dirs[i].rec && g_sorted_dirs[i].fd == fd && g_sorted_dirs[i].dev == st.st_dev &&
            g_sorted_dirs[i].ino == st.st_ino && !memcmp(&g_sorted_dirs[i].al, al, sizeof *al)) {
            slot = i;
            break;
        }
    /* (rewound or reopened: read it again) */
    if (slot >= 0 && lseek(fd, 0, SEEK_CUR) == 0 &&
        (g_sorted_dirs[slot].pos == 0 || g_sorted_dirs[slot].pos >= g_sorted_dirs[slot].n)) {
        ds_free(&g_sorted_dirs[slot]);
        slot = -1;
    }
    if (slot < 0) {
        static int rr;
        for (i = 0; i < DS_SLOTS; i++)
            if (!g_sorted_dirs[i].rec) {
                slot = i;
                break;
            }
        if (slot < 0) {
            slot = rr++ & (DS_SLOTS - 1);
            ds_free(&g_sorted_dirs[slot]);
        }
        d = &g_sorted_dirs[slot];
        if (ds_load(d, fd, al, opts)) {
            int e = errno;
            pthread_mutex_unlock(&g_ds_mu);
            errno = e;
            return -1;
        }
        d->fd = fd;
        d->dev = st.st_dev;
        d->ino = st.st_ino;
        if (!d->rec) d->rec = malloc(1); /* (an empty directory is cached too) */
    }
    d = &g_sorted_dirs[slot];
    t_root = other_root(0, fd);
    for (k = 0; k < want && d->pos < d->n; k++) {
        u32 gl;
        t_decompose_names = nfd_fd(d->fd);
        gl = convert_record(d->rec[d->pos], (struct attrlist *)al, buf + gp, size - gp, 0, -1);
        if (!gl) break;
        gp += gl;
        d->pos++;
    }
    st32(countp, k);
    st32(basep, 0);
    st32(statep, d->state);
    *res = d->pos >= d->n;
    if (getenv("PPCX_DIRTRACE")) {
        char dp[1100] = "?";
        fcntl(fd, F_GETPATH, dp);
        fprintf(stderr, "[attr] getdirentriesattr(%s) sorted: %u handed over, %u of %u, last %d\n", dp, k, d->pos, d->n,
            (int)*res);
    }
    pthread_mutex_unlock(&g_ds_mu);
    return 0;
}

/* hostoff: the descriptor's offset once read */
typedef struct {
    int fd;
    dev_t dev;
    ino_t ino;
    u8 **ent;
    u32 n, pos;
    off_t hostoff;
} gsort_t;

static gsort_t g_sorted_dirents[DS_SLOTS];

static int dirent_cmp(const void *a, const void *b) {
    const char *na = (const char *)*(u8 *const *)a + 21, *nb = (const char *)*(u8 *const *)b + 21;
    int da = !strcmp(na, ".") ? 0 : !strcmp(na, "..") ? 1 : 2, db = !strcmp(nb, ".") ? 0 : !strcmp(nb, "..") ? 1 : 2, r;
    if (da != db) return da - db;
    r = strcasecmp(na, nb);
    return r ? r : strcmp(na, nb);
}

static void gs_free(gsort_t *g) {
    u32 k;
    for (k = 0; k < g->n; k++) free(g->ent[k]);
    free(g->ent);
    memset(g, 0, sizeof *g);
    g->fd = -1;
}

/* getdirentries64 (readdir), sorted the same way: the whole directory is read when the descriptor is at its
   start, sorted by name ("." and ".." first) and handed out from there, d_seekoff the entry's index + 1 */
int attr_getdirentries64_sorted(int fd, ga_t buf, u32 size, ga_t posp, s64 *res) {
    int i, slot = -1;
    struct stat st;
    gsort_t *g;
    u32 off = 0;
    if (getenv("PPCX_NO_DIRSORT") || fstat(fd, &st)) return 1; /* (1: not done here) */
    pthread_mutex_lock(&g_ds_mu);
    for (i = 0; i < DS_SLOTS; i++)
        if (g_sorted_dirents[i].ent && g_sorted_dirents[i].fd == fd && g_sorted_dirents[i].dev == st.st_dev &&
            g_sorted_dirents[i].ino == st.st_ino) {
            slot = i;
            break;
        }
    /* (at its start again: read anew. A file system whose directory offset stays 0 once read - ISO 9660, a CD
       or disc image - says nothing so: there only a seek back, attr_dir_seek, starts again. readdir went
       round in a loop there, and Vue 5's Open window listed nothing on its disc image) */
    if (slot >= 0 && g_sorted_dirents[slot].hostoff && lseek(fd, 0, SEEK_CUR) == 0 &&
        (g_sorted_dirents[slot].pos == 0 || g_sorted_dirents[slot].pos >= g_sorted_dirents[slot].n)) {
        gs_free(&g_sorted_dirents[slot]);
        slot = -1;
    }
    if (slot < 0) {
        static int rr;
        u32 cap = 0, hsz = 64 * 1024;
        u8 *h;
        long n;
        /* (not at its start: as it is) */
        if (lseek(fd, 0, SEEK_CUR) != 0) {
            pthread_mutex_unlock(&g_ds_mu);
            return 1;
        }
        for (i = 0; i < DS_SLOTS; i++)
            if (!g_sorted_dirents[i].ent) {
                slot = i;
                break;
            }
        if (slot < 0) {
            slot = rr++ & (DS_SLOTS - 1);
            gs_free(&g_sorted_dirents[slot]);
        }
        g = &g_sorted_dirents[slot];
        u8 *prev;
        long pn = -1;
        int nfd = nfd_fd(fd);
        if (!(h = malloc(hsz))) {
            pthread_mutex_unlock(&g_ds_mu);
            return 1;
        }
        if (!(prev = malloc(hsz))) {
            free(h);
            pthread_mutex_unlock(&g_ds_mu);
            return 1;
        }
        for (;;) {
            s64 base = 0;
            u32 o = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            n = syscall(344, fd, h, (size_t)hsz, &base);
#pragma clang diagnostic pop
            if (n <= 0) break;
            /* macOS's SMB client answers an empty folder with "." and ".." at every call and never with 0
               (its offset stays 0): this went round for good, and the AppleWorks 6 installer (VISE), listing
               the empty "VISE Temp Items" it had made on a network volume, hung. The same answer again is
               the end. (Not the offset: ISO 9660's stays 0 between real batches.) */
            if (n == pn && !memcmp(h, prev, (size_t)n)) {
                n = 0;
                break;
            }
            memcpy(prev, h, (size_t)n);
            pn = n;
            while (o + 21 <= (u32)n) {
                u16 rl;
                u8 *e;
                memcpy(&rl, h + o + 16, 2);
                if (!rl || o + rl > (u32)n) break;
                if (g->n == cap) {
                    u8 **ne = realloc(g->ent, (cap = cap ? cap * 2 : 64) * sizeof *ne);
                    if (!ne) break;
                    g->ent = ne;
                }
                {
                    u8 nb[1100];
                    u16 nl0;
                    u32 nl = 0;
                    memcpy(&nl0, h + o + 18, 2);
                    if (nfd && 21u + nl0 + 1 <= rl) nl = nfd_conv(h + o + 21, (u32)nl0 + 1, nb, sizeof nb);
                    if (nl) { /* (the record again with the decomposed name) */
                        u16 nrl = (u16)((21 + nl + 3) & ~3u), nn = (u16)(nl - 1);
                        if (!(e = calloc(1, nrl))) break;
                        memcpy(e, h + o, 21);
                        memcpy(e + 16, &nrl, 2);
                        memcpy(e + 18, &nn, 2);
                        memcpy(e + 21, nb, nl);
                    } else {
                        if (!(e = malloc(rl))) break;
                        memcpy(e, h + o, rl);
                    }
                }
                g->ent[g->n++] = e;
                o += rl;
            }
        }
        free(h);
        free(prev);
        if (n < 0) {
            int e = errno;
            gs_free(g);
            pthread_mutex_unlock(&g_ds_mu);
            errno = e;
            return -1;
        }
        if (!g->ent) g->ent = malloc(1);
        qsort(g->ent, g->n, sizeof *g->ent, dirent_cmp);
        g->fd = fd;
        g->dev = st.st_dev;
        g->ino = st.st_ino;
        g->pos = 0;
        g->hostoff = lseek(fd, 0, SEEK_CUR);
    }
    g = &g_sorted_dirents[slot];
    if (posp) st64(posp, (u64)g->pos);
    while (g->pos < g->n) {
        u8 *e = g->ent[g->pos];
        u16 rl, nl;
        u64 ino;
        memcpy(&rl, e + 16, 2);
        memcpy(&nl, e + 18, 2);
        memcpy(&ino, e, 8);
        if (off + rl > size) break;
        mem_copyout(buf + off, e, rl);
        st64(buf + off, ino);
        st64(buf + off + 8, (u64)g->pos + 1);
        st16(buf + off + 16, rl);
        st16(buf + off + 18, nl);
        off += rl;
        g->pos++;
    }
    *res = off;
    pthread_mutex_unlock(&g_ds_mu);
    return 0;
}

/* the guest seeks a directory: back to its start reads it anew; elsewhere (seekdir) the offset is one it was given, an
 * entry's index */
void attr_dir_seek(int fd, off_t off, int whence) {
    int i;
    if (whence != SEEK_SET || off < 0) return;
    pthread_mutex_lock(&g_ds_mu);
    for (i = 0; i < DS_SLOTS; i++)
        if (g_sorted_dirents[i].ent && g_sorted_dirents[i].fd == fd) {
            if (!off)
                gs_free(&g_sorted_dirents[i]);
            else if (off <= g_sorted_dirents[i].n)
                g_sorted_dirents[i].pos = (u32)off;
        }
    pthread_mutex_unlock(&g_ds_mu);
}

void attr_dir_closed(int fd) { /* (close: forget the descriptor's listing) */
    int i;
    pthread_mutex_lock(&g_ds_mu);
    for (i = 0; i < DS_SLOTS; i++)
        if (g_sorted_dirs[i].rec && g_sorted_dirs[i].fd == fd) ds_free(&g_sorted_dirs[i]);
    for (i = 0; i < DS_SLOTS; i++)
        if (g_sorted_dirents[i].ent && g_sorted_dirents[i].fd == fd) gs_free(&g_sorted_dirents[i]);
    pthread_mutex_unlock(&g_ds_mu);
}

/* getdirentriesattr(fd, alist, buf, size, &count, &base, &newstate, options): records one after another */
int attr_getdirentries(cpu_t *c, s64 *res) {
    reg_t *r = c->gpr;
    ga_t alp = ga_of(r[4]), buf = ga_of(r[5]);
    u32 size = r[6];
    ga_t countp = ga_of(r[7]), basep = ga_of(r[8]), statep = ga_of(r[9]);
    u32 opts = r[10];
    struct attrlist al;
    u8 *h;
    u32 hsz = getenv("PPCX_DIRATTR_BIG") ? size * 2 + 4096 : size, count, base = 0, state = 0, k, hp = 0, gp = 0;
    int n;
    /* (as Mac OS X; success with no entries sent tests/ppc/gdaq through garbage) */
    if (!ld32(countp)) {
        errno = EINVAL;
        return -1;
    }
    get_alist(alp, &al);
    if ((al.commonattr & ATTR_CMN_NAME) && !getenv("PPCX_NO_DIRSORT")) {
        g_ds_nameoff = 4 + ((al.commonattr & ATTR_CMN_RETURNED_ATTRS) ? (u32)sizeof(attribute_set_t) : 0);
        g_ds_nosort = 0;
        return attr_getdirentries_sorted(c, res, &al);
    }
    if (!(h = calloc(1, hsz))) {
        errno = ENOMEM;
        return -1;
    }
    count = ld32(countp);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    n = getdirentriesattr((int)r[3], &al, h, hsz, &count, &base, &state, opts);
#pragma clang diagnostic pop
    /* (APFS: made from readdir and getattrlist, unsorted) */
    if (n < 0 && errno == ENOTSUP && !getenv("PPCX_NO_GDEAEMUL")) {
        free(h);
        g_ds_nosort = 1;
        return attr_getdirentries_sorted(c, res, &al);
    }
    if (n < 0) {
        int e = errno;
        free(h);
        errno = e;
        return -1;
    }
    t_root = other_root(0, (int)r[3]);
    for (k = 0; k < count; k++) {
        u32 hl, gl;
        memcpy(&hl, h + hp, 4);
        t_decompose_names = nfd_fd((int)r[3]);
        gl = convert_record(h + hp, &al, buf + gp, size - gp, 0, -1);
        if (!gl) break;
        hp += hl;
        gp += gl;
    }
    /* The host's records are no smaller than the guest's, so a host buffer of the guest's size returns no
       more entries than fit: entries read here and then not handed over were lost for good (the directory
       had moved past them) - InDesign CS2 never saw its Text Walker plug-in, the last entry of Plug-Ins/Text,
       and stopped ("Cannot load Spelling Service.framework because it requires Text Walker"). Should one
       still not fit, the listing is not reported complete. */
    if (getenv("PPCX_DIRTRACE")) {
        char dp[1100] = "?";
        fcntl((int)r[3], F_GETPATH, dp);
        fprintf(stderr, "[attr] getdirentriesattr(%s, size %u, asked %u): %u entries, %u handed over, last %d\n", dp,
            size, ld32(countp), count, k, n);
    }
    if (k < count) {
        n = 0;
        TR(1, "[attr] getdirentriesattr: %u of %u entries fit the guest's buffer\n", k, count);
    }
    st32(countp, k);
    st32(basep, base);
    st32(statep, state);
    free(h);
    *res = n;
    return 0;
}
