/* ffq: FSFindFolder and FSPathMakeRef/FSRefMakePath for the system's top-level folders, all domains */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static void show(const char *l, OSErr e, const FSRef *r) {
    char p[1024] = "-";
    FSCatalogInfo ci;
    HFSUniStr255 nm;
    char n[256] = "";
    if (!e) {
        FSRefMakePath(r, (UInt8 *)p, sizeof p);
        if (!FSGetCatalogInfo(r, kFSCatInfoNodeID | kFSCatInfoParentDirID, &ci, &nm, NULL, NULL)) {
            CFStringRef s = CFStringCreateWithCharacters(0, nm.unicode, nm.length);
            CFStringGetCString(s, n, sizeof n, kCFStringEncodingUTF8);
            CFRelease(s);
        }
    }
    printf("%-28s %4d %-24s name '%s'\n", l, e, p, n);
}

int main(void) {
    static const char *paths[] = {"/", "/System", "/Applications", "/Users", "/Library", "/System/Library", "/usr",
        "/Applications/Utilities", "/Volumes", "/private/tmp"};

    static const struct {
        OSType t;
        const char *n;
    } F[] = {{kSystemFolderType, "system"}, {kApplicationsFolderType, "applications"}, {kUsersFolderType, "users"},
        {kApplicationSupportFolderType, "appsupport"}, {kDomainLibraryFolderType, "library"},
        {kUtilitiesFolderType, "utilities"}, {kVolumeRootFolderType, "volumeroot"},
        {kSharedUserDataFolderType, "shared"}, {kSystemPreferencesFolderType, "sysprefs"},
        {kInternetPlugInFolderType, "plugins"}, {kFontsFolderType, "fonts"}};

    static const struct {
        short d;
        const char *n;
    } D[] = {{kOnSystemDisk, "onsys"}, {kLocalDomain, "local"}, {kSystemDomain, "system"}, {kUserDomain, "user"}};

    int k, d;
    FSRef r;
    for (k = 0; k < (int)(sizeof paths / sizeof *paths); k++) {
        OSErr e = FSPathMakeRef((const UInt8 *)paths[k], &r, NULL);
        show(paths[k], e, &r);
    }
    for (k = 0; k < (int)(sizeof F / sizeof *F); k++)
        for (d = 0; d < 4; d++) {
            char l[64];
            OSErr e = FSFindFolder(D[d].d, F[k].t, kDontCreateFolder, &r);
            snprintf(l, sizeof l, "%s/%s", F[k].n, D[d].n);
            if (D[d].d == kUserDomain && !e) {
                char p[1024];
                FSRefMakePath(&r, (UInt8 *)p, sizeof p);
                if (!strncmp(p, "/Users/", 7)) {
                    printf("%-28s %4d ~%s\n", l, e, strchr(p + 7, '/') ? strchr(p + 7, '/') : "");
                    continue;
                }
            }
            show(l, e, &r);
        }
    return 0;
}
