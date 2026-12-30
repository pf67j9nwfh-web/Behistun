/* sfq: LSSharedFileList lists, read only - session login items, sidebar favorites and volumes, recent
   applications/documents/servers: created, a snapshot, items resolvable. Facts only. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static void one(const char *label, CFStringRef type) {
    LSSharedFileListRef l = LSSharedFileListCreate(NULL, type, NULL);
    CFArrayRef snap;
    UInt32 seed = 0;
    CFIndex i, n, res = 0;
    if (!l) {
        printf("%s: NULL\n", label);
        return;
    }
    snap = LSSharedFileListCopySnapshot(l, &seed);
    n = snap ? CFArrayGetCount(snap) : -1;
    for (i = 0; i < n; i++) {
        CFURLRef u = NULL;
        LSSharedFileListItemRef it = (LSSharedFileListItemRef)CFArrayGetValueAtIndex(snap, i);
        if (!LSSharedFileListItemResolve(
                it, kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes, &u, NULL) &&
            u) {
            res++;
            CFRelease(u);
        }
    }
    printf("%s: list ok, snapshot %s, resolvable %s\n", label,
        n < 0 ? "NULL"
        : n   ? "some"
              : "empty",
        res ? "some" : "none");
    if (snap) CFRelease(snap);
    CFRelease(l);
}

int main(void) {
    one("login items", kLSSharedFileListSessionLoginItems);
    one("favorites", kLSSharedFileListFavoriteItems);
    one("volumes", kLSSharedFileListFavoriteVolumes);
    one("recent apps", kLSSharedFileListRecentApplicationItems);
    one("recent docs", kLSSharedFileListRecentDocumentItems);
    one("recent servers", kLSSharedFileListRecentServerItems);
    return 0;
}
