/* fsq3: File Manager calls behind "safe save" and document handling in older apps - FSExchangeObjects, locked files,
   catalog info set/get (dates, permissions, Finder info), FSMoveObject, Unicode and case-only renames, long names
   through FSSpecs (31-character short names), FSGetCatalogInfoBulk order and count, file ID references,
   PBHGetVolParms and FSGetVolumeInfo. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <CoreServices/CoreServices.h>
static char D[256];

static const char *P(const char *n) {
    static char b[4][512];
    static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s/%s", D, n);
    return b[i];
}

static void put(const char *p, const char *s) {
    FILE *f = fopen(p, "w");
    fputs(s, f);
    fclose(f);
}

static void get(const char *p, char *b, int n) {
    FILE *f = fopen(p, "r");
    memset(b, 0, n);
    if (f) {
        fread(b, 1, n - 1, f);
        fclose(f);
    }
}

static FSRef ref(const char *p) {
    FSRef r;
    memset(&r, 0, sizeof r);
    FSPathMakeRef((const UInt8 *)p, &r, NULL);
    return r;
}

static UniChar *U(const char *s, UniCharCount *n) {
    static UniChar b[256];
    CFStringRef c = CFStringCreateWithCString(0, s, kCFStringEncodingUTF8);
    *n = CFStringGetLength(c);
    CFStringGetCharacters(c, CFRangeMake(0, *n), b);
    CFRelease(c);
    return b;
}

int main(void) {
    char b[256];
    OSErr e;
    FSRef d, f1, f2, out;
    UniCharCount n;
    struct stat st;
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(D, sizeof D, "/tmp/fsq3.%d", (int)getpid());
    mkdir(D, 0755);
    mkdir(P("sub"), 0755);
    d = ref(D);
    /* exchange */
    put(P("a.txt"), "contents of A");
    put(P("b.txt"), "B's");
    f1 = ref(P("a.txt"));
    f2 = ref(P("b.txt"));
    e = FSExchangeObjects(&f1, &f2);
    get(P("a.txt"), b, sizeof b);
    printf("FSExchangeObjects %d a now '%s'", e, b);
    get(P("b.txt"), b, sizeof b);
    printf(" b now '%s'", b);
    {
        UInt8 p[512];
        FSRefMakePath(&f1, p, sizeof p);
        printf(" ref1 still names %s\n", strstr((char *)p, "a.txt") ? "a.txt" : (char *)p);
    }
    /* locking and catalog info */
    {
        FSCatalogInfo ci;
        FSRef lk;
        put(P("lock.txt"), "x");
        lk = ref(P("lock.txt"));
        e = FSGetCatalogInfo(&lk, kFSCatInfoNodeFlags, &ci, NULL, NULL, NULL);
        ci.nodeFlags |= kFSNodeLockedMask;
        printf("lock %d", FSSetCatalogInfo(&lk, kFSCatInfoNodeFlags, &ci));
        stat(P("lock.txt"), &st);
        printf(" uchg %d", (st.st_flags & UF_IMMUTABLE) != 0);
        printf(" delete locked %d", FSDeleteObject(&lk));
        {
            FSRef dst = ref(P("sub"));
            printf(" move locked %d", FSMoveObject(&lk, &dst, NULL));
        }
        ci.nodeFlags &= ~kFSNodeLockedMask;
        printf(" unlock %d delete %d\n", FSSetCatalogInfo(&lk, kFSCatInfoNodeFlags, &ci), FSDeleteObject(&lk));
    }
    {
        FSCatalogInfo ci;
        FSRef r = ref(P("a.txt"));
        UTCDateTime t;
        FileInfo *fi;
        memset(&ci, 0, sizeof ci);
        t.highSeconds = 0;
        t.lowSeconds = 3300000000u;
        t.fraction = 0;
        ci.contentModDate = t;
        ci.createDate = t;
        e = FSSetCatalogInfo(&r, kFSCatInfoContentMod | kFSCatInfoCreateDate, &ci);
        stat(P("a.txt"), &st);
        printf("set dates %d mtime %ld", e, (long)st.st_mtime);
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo | kFSCatInfoPermissions, &ci, NULL, NULL, NULL);
        fi = (FileInfo *)ci.finderInfo;
        fi->fileType = 'TEXT';
        fi->fileCreator = 'R*ch';
        ((FSPermissionInfo *)ci.permissions)->mode = (((FSPermissionInfo *)ci.permissions)->mode & ~0777) | 0640;
        e = FSSetCatalogInfo(&r, kFSCatInfoFinderInfo | kFSCatInfoPermissions, &ci);
        stat(P("a.txt"), &st);
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL);
        fi = (FileInfo *)ci.finderInfo;
        printf(" finder info + permissions %d type %.4s creator %.4s mode %o\n", e, (char *)&fi->fileType,
            (char *)&fi->fileCreator, st.st_mode & 0777);
    }
    /* move and rename */
    {
        FSRef r = ref(P("b.txt")), dst = ref(P("sub"));
        HFSUniStr255 nm;
        e = FSMoveObject(&r, &dst, &out);
        printf("move %d exists in sub %d", e, access(P("sub/b.txt"), 0) == 0);
        {
            UniChar *u = U("Résumé — 日本.txt", &n);
            e = FSRenameUnicode(&out, n, u, kTextEncodingUnknown, &f2);
            printf(" rename unicode %d", e);
        }
        FSGetCatalogInfo(&f2, kFSCatInfoNone, NULL, &nm, NULL, NULL);
        printf(" name length %d", nm.length);
        {
            UniChar *u = U("RÉSUMÉ — 日本.TXT", &n);
            e = FSRenameUnicode(&f2, n, u, kTextEncodingUnknown, &out);
            printf(" case-only rename %d", e);
        }
        FSGetCatalogInfo(&out, kFSCatInfoNone, NULL, &nm, NULL, NULL);
        {
            CFStringRef s = CFStringCreateWithCharacters(0, nm.unicode, nm.length);
            CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(s);
        }
        printf(" now '%s'\n", b);
    }
    /* long names through FSSpecs */
    {
        const char *ln = "This is a long file name well over thirty-one characters.txt";
        FSSpec sp;
        FSRef r;
        short ref2;
        long cnt = 5;
        put(P(ln), "long");
        r = ref(P(ln));
        e = FSGetCatalogInfo(&r, kFSCatInfoNone, NULL, NULL, &sp, NULL);
        printf(
            "FSSpec of long name %d name len %d has # %d", e, sp.name[0], memchr(sp.name + 1, '#', sp.name[0]) != NULL);
        e = FSpOpenDF(&sp, fsRdPerm, &ref2);
        memset(b, 0, sizeof b);
        if (!e) {
            FSRead(ref2, &cnt, b);
            FSClose(ref2);
        }
        printf(" FSpOpenDF %d read '%s'", e, b);
        {
            FSRef back;
            e = FSpMakeFSRef(&sp, &back);
            printf(" back to FSRef %d same %d\n", e, FSCompareFSRefs(&back, &r) == noErr);
        }
    }
    /* bulk catalog info */
    {
        int k;
        FSIterator it;
        ItemCount got, total = 0;
        FSRef refs[64];
        HFSUniStr255 names[64];
        char first[64] = "", prev[64] = "";
        int sorted = 1;
        mkdir(P("many"), 0755);
        for (k = 0; k < 150; k++) {
            char nm[64];
            snprintf(nm, sizeof nm, "many/item%03d", (k * 37) % 150);
            put(P(nm), "z");
        }
        {
            FSRef m = ref(P("many"));
            FSOpenIterator(&m, kFSIterateFlat, &it);
        }
        do {
            got = 0;
            e = FSGetCatalogInfoBulk(it, 64, &got, NULL, kFSCatInfoNone, NULL, refs, NULL, names);
            for (k = 0; k < (int)got; k++) {
                CFStringRef s = CFStringCreateWithCharacters(0, names[k].unicode, names[k].length);
                char c[64];
                CFStringGetCString(s, c, sizeof c, kCFStringEncodingUTF8);
                CFRelease(s);
                if (!total && !k) strcpy(first, c);
                if (prev[0] && strcmp(c, prev) < 0) sorted = 0;
                strcpy(prev, c);
            }
            total += got;
        } while (e == noErr);
        FSCloseIterator(it);
        printf("bulk end %d total %lu first %s sorted %d\n", e, (unsigned long)total, first, sorted);
    }
    /* file IDs */
    {
        FSRef r = ref(P("a.txt"));
        FSCatalogInfo ci;
        FSSpec sp;
        HParamBlockRec pb;
        Str255 nm;
        long fid;
        FSGetCatalogInfo(&r, kFSCatInfoVolume | kFSCatInfoParentDirID | kFSCatInfoNodeID, &ci, NULL, &sp, NULL);
        memset(&pb, 0, sizeof pb);
        pb.fidParam.ioVRefNum = sp.vRefNum;
        pb.fidParam.ioSrcDirID = sp.parID;
        pb.fidParam.ioNamePtr = (StringPtr)sp.name;
        e = PBCreateFileIDRefSync(&pb);
        fid = pb.fidParam.ioFileID;
        printf("create file ID %d", e);
        rename(P("a.txt"), P("a-renamed.txt"));
        memset(&pb, 0, sizeof pb);
        nm[0] = 0;
        pb.fidParam.ioVRefNum = sp.vRefNum;
        pb.fidParam.ioNamePtr = nm;
        pb.fidParam.ioFileID = fid;
        e = PBResolveFileIDRefSync(&pb);
        printf(" resolve after rename %d name %.*s\n", e, nm[0], (char *)nm + 1);
    }
    /* volume */
    {
        FSRef r = ref(D);
        FSCatalogInfo ci;
        FSVolumeInfo vi;
        HFSUniStr255 vn;
        GetVolParmsInfoBuffer vp;
        HParamBlockRec pb;
        FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, NULL, NULL, NULL);
        e = FSGetVolumeInfo(ci.volume, 0, NULL, kFSVolInfoSizes | kFSVolInfoFlags | kFSVolInfoFSInfo, &vi, &vn, NULL);
        printf("volume info %d free>0 %d total>free %d locked %d name len>0 %d", e, vi.freeBytes > 0,
            vi.totalBytes > vi.freeBytes, (vi.flags & kFSVolFlagHardwareLockedMask) != 0, vn.length > 0);
        memset(&pb, 0, sizeof pb);
        pb.ioParam.ioVRefNum = ci.volume;
        pb.ioParam.ioBuffer = (Ptr)&vp;
        pb.ioParam.ioReqCount = sizeof vp;
        e = PBHGetVolParmsSync(&pb);
        printf(" volparms %d version>=3 %d long names %d unicode %d\n", e, vp.vMVersion >= 3,
            (vp.vMExtendedAttributes & (1L << bSupportsLongNames)) != 0,
            (vp.vMExtendedAttributes & (1L << bSupportsHFSPlusAPIs)) != 0);
    }
    {
        char cmd[300];
        snprintf(cmd, sizeof cmd, "rm -rf %s", D);
        system(cmd);
    }
    return 0;
}
