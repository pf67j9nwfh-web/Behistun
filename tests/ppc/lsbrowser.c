/* lsbrowser.c - the default browser as an FSRef: its catalog entry, name and parent (Save for Web in Illustrator CS2
   asks for them). On current macOS Safari lies on another volume, behind a link in /Applications. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static void look(const char *what, const FSRef *r, int say) {
    FSCatalogInfo ci;
    HFSUniStr255 n;
    FSRef par;
    FSSpec sp;
    UInt8 p[1024] = "";
    LSItemInfoRecord li;
    int a = FSGetCatalogInfo(r, kFSCatInfoGettableInfo, &ci, &n, &sp, &par), b = FSRefMakePath(r, p, sizeof p),
        c = LSCopyItemInfoForRef(r, kLSRequestAllInfo, &li);
    FSVolumeInfo vi;
    int d = FSGetVolumeInfo(ci.volume, 0, NULL, kFSVolInfoGettableInfo, &vi, NULL, NULL);
    printf("%s: catalog %d, path %d, item %d, application %d, volume %d\n", what, a, b, c,
        !c && (li.flags & kLSItemInfoIsApplication) != 0, d);
    if (say) fprintf(stderr, "   %s vol %d node flags %x creator %.4s\n", p, ci.volume, ci.nodeFlags, (char *)&li.creator);
}

int main(int argc, char **argv) {
    CFURLRef web = CFURLCreateWithString(NULL, CFSTR("http://www.example.com/"), NULL), app = NULL;
    FSRef r;
    int e = LSGetApplicationForURL(web, kLSRolesAll, &r, &app), i;
    printf("for http: %d\n", e);
    if (!e) look("http", &r, argc > 1);
    e = LSGetApplicationForInfo(kLSUnknownType, kLSUnknownCreator, CFSTR("html"), kLSRolesAll, &r, NULL);
    printf("for html: %d\n", e);
    if (!e) look("html", &r, argc > 1);
    for (i = 1; i < argc; i++)
        if (argv[i][0] == '/') {
            printf("%s: ref %d\n", argv[i], (int)FSPathMakeRef((UInt8 *)argv[i], &r, NULL));
            look("  followed", &r, 1);
            printf("  link: ref %d\n", (int)FSPathMakeRefWithOptions((UInt8 *)argv[i], kFSPathMakeRefDoNotFollowLeafSymlink, &r, NULL));
            look("  link", &r, 1);
        }
    return 0;
}
