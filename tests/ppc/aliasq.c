/* aliasq: Alias Manager and 10.6 bookmarks - FSNewAlias / FSResolveAlias after a rename and a move, a relative
   alias, minimal aliases by path, FSCopyAliasInfo, an alias kept as bytes (as prefs and recent lists keep them)
   and resolved from those bytes, an alias to a deleted file, and CFURL bookmark data (create, resolve after a
   move, resource values). */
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

static void touch(const char *p) {
    FILE *f = fopen(p, "w");
    if (f) {
        fputs("alias target", f);
        fclose(f);
    }
}

static const char *tail(const FSRef *r) {
    static char p[1024];
    if (FSRefMakePath(r, (UInt8 *)p, sizeof p)) return "?";
    return strstr(p, "/aliasq.")
               ? strchr(strstr(p, "/aliasq."), '/') + 1 + strcspn(strchr(strstr(p, "/aliasq."), '/') + 1, "/")
               : p;
}

int main(void) {
    FSRef f, dir, out;
    AliasHandle a = 0, rel = 0;
    Boolean ch = 0;
    OSErr e;
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(D, sizeof D, "/tmp/aliasq.%d", (int)getpid());
    mkdir(D, 0755);
    mkdir(P("sub"), 0755);
    mkdir(P("other"), 0755);
    touch(P("sub/target.txt"));
    FSPathMakeRef((const UInt8 *)P("sub/target.txt"), &f, NULL);
    FSPathMakeRef((const UInt8 *)D, &dir, NULL);
    e = FSNewAlias(NULL, &f, &a);
    printf("FSNewAlias %d size %ld\n", e, a ? (long)GetHandleSize((Handle)a) > 100 : 0);
    e = FSNewAlias(&dir, &f, &rel);
    printf("relative alias %d\n", e);
    e = FSResolveAlias(NULL, a, &out, &ch);
    printf("resolve %d changed %d -> %s\n", e, ch, tail(&out));
    rename(P("sub/target.txt"), P("sub/renamed.txt"));
    ch = 0;
    e = FSResolveAlias(NULL, a, &out, &ch);
    printf("after rename %d changed %d -> %s\n", e, ch, tail(&out));
    rename(P("sub/renamed.txt"), P("other/moved.txt"));
    ch = 0;
    e = FSResolveAlias(NULL, a, &out, &ch);
    printf("after move %d changed %d -> %s\n", e, ch, tail(&out));
    {
        HFSUniStr255 tn, vn;
        CFStringRef path = 0;
        FSAliasInfo inf;
        FSAliasInfoBitmap which = 0;
        e = FSCopyAliasInfo(a, &tn, &vn, &path, &which, &inf);
        printf("FSCopyAliasInfo %d target name len %d has path %d\n", e, tn.length, path != 0);
        if (path) CFRelease(path);
    }
    { /* bytes, as saved in a preferences file, then a new handle from them */
        Size n = GetHandleSize((Handle)a);
        Handle h = NewHandle(n);
        char *bytes = malloc(n);
        memcpy(bytes, *(Handle)a, (size_t)n);
        memcpy(*h, bytes, (size_t)n);
        printf(
            "alias record type '%.4s'? version bytes %02x%02x\n", "", (unsigned char)bytes[6], (unsigned char)bytes[7]);
        ch = 0;
        e = FSResolveAlias(NULL, (AliasHandle)h, &out, &ch);
        printf("from bytes %d -> %s\n", e, tail(&out));
        DisposeHandle(h);
        free(bytes);
    }
    {
        AliasHandle m = 0;
        e = FSNewAliasMinimalUnicode(&dir, 9, (const UniChar *)"\0o\0t\0h\0e\0r\0/\0m\0o", &m, NULL);
        AliasHandle m2 = 0;
        UInt8 pp[600];
        snprintf((char *)pp, sizeof pp, "%s", P("other/moved.txt"));
        e = FSNewAliasFromPath(NULL, (const char *)pp, 0, &m2, NULL);
        printf("FSNewAliasFromPath %d", e);
        if (!e) {
            ch = 0;
            e = FSResolveAlias(NULL, m2, &out, &ch);
            printf(" resolve %d -> %s", e, tail(&out));
        }
        printf("\n");
        (void)m;
    }
    {
        unlink(P("other/moved.txt"));
        ch = 0;
        e = FSResolveAliasWithMountFlags(NULL, a, &out, &ch, kResolveAliasFileNoUI);
        printf("deleted target %d (fnfErr -43)\n", e);
    }
    /* 10.6 bookmarks */
    {
        CFURLRef u, r;
        CFDataRef bm;
        CFErrorRef err = 0;
        Boolean stale = 0;
        char p[1024];
        touch(P("sub/bm.txt"));
        u = CFURLCreateFromFileSystemRepresentation(
            0, (const UInt8 *)P("sub/bm.txt"), (CFIndex)strlen(P("sub/bm.txt")), false);
        bm = CFURLCreateBookmarkData(0, u, 0, NULL, NULL, &err);
        printf("bookmark %d bytes>100 %d", bm != 0, bm ? CFDataGetLength(bm) > 100 : 0);
        rename(P("sub/bm.txt"), P("other/bm-moved.txt"));
        r = bm ? CFURLCreateByResolvingBookmarkData(0, bm, kCFBookmarkResolutionWithoutUIMask, NULL, NULL, &stale, &err)
               : 0;
        if (r && CFURLGetFileSystemRepresentation(r, true, (UInt8 *)p, sizeof p))
            printf(" resolved after move %s stale %d", strstr(p, "other/bm-moved.txt") ? "yes" : p, stale);
        else
            printf(" resolve failed");
        if (bm) {
            CFArrayRef keys;
            CFDictionaryRef vals;
            const void *k[1] = {kCFURLNameKey};
            keys = CFArrayCreate(0, k, 1, &kCFTypeArrayCallBacks);
            vals = CFURLCreateResourcePropertiesForKeysFromBookmarkData(0, keys, bm);
            if (vals) {
                CFStringRef nm = CFDictionaryGetValue(vals, kCFURLNameKey);
                char b[64] = "";
                if (nm) CFStringGetCString(nm, b, sizeof b, kCFStringEncodingUTF8);
                printf(" name from data '%s'", b);
                CFRelease(vals);
            }
            CFRelease(keys);
        }
        printf("\n");
    }
    {
        char cmd[300];
        snprintf(cmd, sizeof cmd, "rm -rf %s", D);
        system(cmd);
    }
    return 0;
}
