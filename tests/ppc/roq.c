/* roq: a read-only volume (a disc, an image attached read-only) - the volume's locked flag, PBHGetVolParms,
   File Manager writes refused with their 10.6 errors (create, open for writing, delete, rename, set catalog info),
   POSIX open for writing (EROFS), and reads that still work. gcc -arch ppc -O1 -o roq roq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>

int main(void) {
    const char *mp = "/tmp/roq.mnt";
    FSRef root, f, out;
    FSCatalogInfo ci;
    FSVolumeInfo vi;
    HFSUniStr255 dn;
    FSIORefNum fr;
    OSErr e;
    char b[16] = "";
    ByteCount got;
    system(
        "rm -rf /tmp/roq.d /tmp/roq.dmg; mkdir -p /tmp/roq.d; echo disc > /tmp/roq.d/f.txt; "
        "hdiutil create -quiet -srcfolder /tmp/roq.d -fs HFS+ -volname ROQ /tmp/roq.dmg >/dev/null 2>&1; mkdir -p /tmp/roq.mnt; "
        "hdiutil attach -quiet -readonly -nobrowse -mountpoint /tmp/roq.mnt /tmp/roq.dmg >/dev/null 2>&1");
    e = FSPathMakeRef((const UInt8 *)mp, &root, NULL);
    printf("mounted %d\n", e);
    if (e) return 1;
    FSGetCatalogInfo(&root, kFSCatInfoVolume, &ci, NULL, NULL, NULL);
    e = FSGetVolumeInfo(ci.volume, 0, NULL, kFSVolInfoFlags, &vi, NULL, NULL);
    printf("volume info %d hardware locked %d software locked %d\n", e, (vi.flags & kFSVolFlagHardwareLockedMask) != 0,
        (vi.flags & kFSVolFlagSoftwareLockedMask) != 0);
    {
        UniChar u[] = {'n', 'e', 'w'};
        e = FSCreateFileUnicode(&root, 3, u, kFSCatInfoNone, NULL, &out, NULL);
        printf("create %d\n", e);
    }
    e = FSPathMakeRef((const UInt8 *)"/tmp/roq.mnt/f.txt", &f, NULL);
    printf("file ref %d\n", e);
    FSGetDataForkName(&dn);
    e = FSOpenFork(&f, dn.length, dn.unicode, fsRdWrPerm, &fr);
    printf("open for writing %d\n", e);
    if (!e) FSCloseFork(fr);
    e = FSOpenFork(&f, dn.length, dn.unicode, fsRdPerm, &fr);
    printf("open for reading %d", e);
    if (!e) {
        FSReadFork(fr, fsFromStart, 0, 4, b, &got);
        FSCloseFork(fr);
    }
    printf(" read '%s'\n", b);
    e = FSDeleteObject(&f);
    printf("delete %d\n", e);
    {
        UniChar u[] = {'g'};
        e = FSRenameUnicode(&f, 1, u, kTextEncodingUnknown, NULL);
        printf("rename %d\n", e);
    }
    {
        FSCatalogInfo c2;
        FSGetCatalogInfo(&f, kFSCatInfoFinderInfo, &c2, NULL, NULL, NULL);
        ((FileInfo *)c2.finderInfo)->fileType = 'TEXT';
        e = FSSetCatalogInfo(&f, kFSCatInfoFinderInfo, &c2);
        printf("set catalog info %d\n", e);
    }
    {
        int fd = open("/tmp/roq.mnt/f.txt", O_WRONLY);
        printf("posix open for writing %d errno %s\n", fd, fd < 0 ? (errno == EROFS ? "EROFS" : "other") : "-");
        if (fd >= 0) close(fd);
    }
    system(
        "hdiutil detach -quiet /tmp/roq.mnt >/dev/null 2>&1; rm -rf /tmp/roq.dmg /tmp/roq.d; rmdir /tmp/roq.mnt 2>/dev/null");
    return 0;
}
