/* sflvol: a volume becomes known while Leopard's OSServices brings its list of volumes up to date, as in PowerPoint
   2008's save panel, which asked about a running program on the Preboot volume; OSServices waited for its own lock.
   Needs a second volume that is not known yet: the one macOS keeps its certificates on is there by itself.
   Run it also while two disk images are mounted on one folder (roq and isoq leave that behind): a volume that
   cannot be looked up is announced at every try.
   gcc -arch ppc -o sflvol sflvol.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>
int main(void) {
    LSSharedFileListRef l = LSSharedFileListCreate(0, kLSSharedFileListFavoriteVolumes, 0);
    FSVolumeRefNum v = 0;
    UInt32 seed;
    FSRef r;
    CFArrayRef a;
    OSErr e;
    alarm(20); /* (blocked: killed) */
    fprintf(stderr, "Preboot: %d\n", (int)FSPathMakeRef((const UInt8 *)"/System/Volumes/Preboot", &r, 0));
    e = FSGetVolumeInfo(-9999, 0, &v, 0, 0, 0, 0); /* (no such volume: all are looked at) */
    fprintf(stderr, "no such volume: %d\n", e);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, 0);
    a = l ? LSSharedFileListCopySnapshot(l, &seed) : 0;
    fprintf(stderr, "%d items\n", a ? (int)CFArrayGetCount(a) : -1);
    printf("volumes listed: %s\n", e == nsvErr && a ? "yes" : "no");
    return 0;
}
