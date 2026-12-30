/* sflicq: the open/save panel sidebar's icons. Each sidebar favorite's icon (LSSharedFileListItemCopyIconRef: not the
   generic document icon) against its file's (GetIconRefFromFileInfo of the resolved item), asked on the main thread and
   on two threads at once; a canned search's icon (Finder's CannedSearches, the sidebar's Search For items) against the
   generic folder icon. Facts only (no names or counts: they differ from Mac to Mac). */
#include <CoreServices/CoreServices.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
static IconRef gdoc, gfold;

/* 1: no resolvable favorite has the generic document icon unless its file has; 0: one has; -1: none */
static int favorites_ok(void) {
    LSSharedFileListRef l = LSSharedFileListCreate(NULL, kLSSharedFileListFavoriteItems, NULL);
    CFArrayRef snap;
    UInt32 seed = 0;
    CFIndex i, k;
    int ok = 1, any = 0;
    if (!l) return -1;
    snap = LSSharedFileListCopySnapshot(l, &seed);
    k = snap ? CFArrayGetCount(snap) : 0;
    for (i = 0; i < k; i++) {
        LSSharedFileListItemRef it = (LSSharedFileListItemRef)CFArrayGetValueAtIndex(snap, i);
        FSRef fr;
        IconRef fi = NULL, li;
        SInt16 lab;
        if (LSSharedFileListItemResolve(
                it, kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes, NULL, &fr))
            continue;
        if (GetIconRefFromFileInfo(&fr, 0, NULL, 0, NULL, kIconServicesNormalUsageFlag, &fi, &lab) || !fi) continue;
        li = LSSharedFileListItemCopyIconRef(it);
        any = 1;
        /* (an item's IconRef need not be the same one as its file's) */
        if (!li || (li == gdoc && fi != gdoc)) ok = 0;
        if (li) ReleaseIconRef(li);
        ReleaseIconRef(fi);
    }
    if (snap) CFRelease(snap);
    CFRelease(l);
    return any ? ok : -1;
}

static int r1, r2;

static void *t1(void *a) {
    r1 = favorites_ok();
    return a;
}

static void *t2(void *a) {
    r2 = favorites_ok();
    return a;
}

static const char *say(int r) {
    return r < 0 ? "no resolvable favorites" : r ? "their own icons" : "SOME THE GENERIC DOCUMENT ICON";
}

int main(void) {
    pthread_t a, b;
    FSRef r;
    IconRef ic = NULL;
    SInt16 lab;
    const char *cs = "/System/Library/CoreServices/Finder.app/Contents/Resources/CannedSearches/Today.cannedSearch";
    GetIconRef(kOnSystemDisk, kSystemIconsCreator, kGenericDocumentIcon, &gdoc);
    GetIconRef(kOnSystemDisk, kSystemIconsCreator, kGenericFolderIcon, &gfold);
    printf("favorites (main thread): %s\n", say(favorites_ok()));
    pthread_create(&a, NULL, t1, NULL);
    pthread_create(&b, NULL, t2, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    printf("favorites (two threads): %s, %s\n", say(r1), say(r2));
    if (FSPathMakeRef((const UInt8 *)cs, &r, NULL))
        printf("canned search: not there\n");
    else {
        GetIconRefFromFileInfo(&r, 0, NULL, 0, NULL, kIconServicesNormalUsageFlag, &ic, &lab);
        printf("canned search icon: %s\n", !ic           ? "none"
                                           : ic == gfold ? "the generic folder"
                                           : ic == gdoc  ? "the generic document"
                                                         : "its own");
        if (ic) ReleaseIconRef(ic);
    }
    return 0;
}
