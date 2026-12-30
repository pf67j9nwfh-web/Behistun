/* fatq: the File Manager on a FAT32 (MS-DOS) volume, as on a USB stick or a camera card - it makes its own disk
   image (hdiutil, MS-DOS FAT32), then: a file with a data fork, a resource fork (kept as an AppleDouble ._ file on
   FAT), Finder type and creator, dates, rename, FSExchangeObjects (unsupported there), the volume's signature and
   attributes, a directory listing; detaches the image. gcc -arch ppc -O1 -o fatq fatq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>

static OSErr mk(const char *dirp, const char *name, FSRef *out) {
    FSRef d;
    UniChar u[64];
    int i, n = (int)strlen(name);
    OSErr e = FSPathMakeRef((const UInt8 *)dirp, &d, NULL);
    if (e) return e;
    for (i = 0; i < n; i++) u[i] = (UniChar)name[i];
    return FSCreateFileUnicode(&d, n, u, kFSCatInfoNone, NULL, out, NULL);
}

int main(void) {
    const char *mnt = "/tmp/fatq.mnt";
    FSRef r, r2;
    OSErr e;
    HFSUniStr255 dn, rn;
    FSIORefNum fr;
    ByteCount got;
    char buf[64];
    FSCatalogInfo ci;
    int n;
    system(
        "rm -f /tmp/fatq.dmg; hdiutil create -quiet -size 8m -fs MS-DOS -volname FATQ /tmp/fatq.dmg >/dev/null 2>&1 && "
        "mkdir -p /tmp/fatq.mnt && hdiutil attach -quiet -nobrowse -mountpoint /tmp/fatq.mnt /tmp/fatq.dmg >/dev/null 2>&1");
    {
        FSRef v;
        FSCatalogInfo vci;
        FSVolumeInfo vi;
        GetVolParmsInfoBuffer vp;
        e = FSPathMakeRef((const UInt8 *)mnt, &v, NULL);
        printf("mounted: %d\n", e);
        if (e) return 1;
        FSGetCatalogInfo(&v, kFSCatInfoVolume, &vci, NULL, NULL, NULL);
        e = FSGetVolumeInfo(vci.volume, 0, NULL, kFSVolInfoFSInfo | kFSVolInfoFlags, &vi, NULL, NULL);
        printf("volume info %d signature %c%c\n", e, (char)(vi.signature >> 8), (char)vi.signature);
        e = FSGetVolumeParms(vci.volume, &vp, sizeof vp);
        printf("volparms %d long names %d unicode %d exchange %d\n", e,
            (vp.vMAttrib & (1L << bHasFileIDs)) != 0 ? 1 : 0,
            (vp.vMExtendedAttributes & (1L << bSupportsHFSPlusAPIs)) != 0, (vp.vMAttrib & (1L << bHasFileIDs)) != 0);
    }
    e = mk(mnt, "doc.txt", &r);
    printf("create %d\n", e);
    FSGetDataForkName(&dn);
    FSGetResourceForkName(&rn);
    e = FSOpenFork(&r, dn.length, dn.unicode, fsRdWrPerm, &fr);
    FSWriteFork(fr, fsFromStart, 0, 5, "hello", &got);
    FSCloseFork(fr);
    printf("data fork %d %lu\n", e, (unsigned long)got);
    e = FSCreateResourceFork(&r, rn.length, rn.unicode, 0);
    printf("resource fork create %d\n", e);
    {
        ResFileRefNum rf = FSOpenResFile(&r, fsRdWrPerm);
        Handle h;
        printf("open resource file %d\n", rf > 0 ? 0 : ResError());
        if (rf > 0) {
            h = NewHandle(6);
            memcpy(*h, "rsrc!!", 6);
            AddResource(h, 'TEXT', 128, "\pbh");
            UpdateResFile(rf);
            CloseResFile(rf);
        }
        rf = FSOpenResFile(&r, fsRdPerm);
        if (rf > 0) {
            h = Get1Resource('TEXT', 128);
            printf("resource read back %s\n", h && GetHandleSize(h) == 6 && !memcmp(*h, "rsrc!!", 6) ? "yes" : "no");
            CloseResFile(rf);
        }
    }
    /* the data fork opened for writing while the resource fork is (it once hung: the ._ file's lock) */
    {
        FSIORefNum rw, d;
        OSErr e2, e3;
        e = FSOpenFork(&r, rn.length, rn.unicode, fsRdWrPerm, &rw);
        e2 = FSOpenFork(&r, dn.length, dn.unicode, fsRdWrPerm, &d);
        e3 = FSWriteFork(d, fsFromStart, 0, 5, "hello", &got);
        printf("both forks for writing %d %d %d\n", e, e2, e3);
        FSCloseFork(d);
        FSCloseFork(rw);
    }
    {
        FileInfo *fi = (FileInfo *)&ci.finderInfo;
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL);
        fi->fileType = 'TEXT';
        fi->fileCreator = 'BHST';
        e = FSSetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci);
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL);
        printf("finder info %d type %.4s creator %.4s\n", e, (char *)&fi->fileType, (char *)&fi->fileCreator);
    }
    {
        UniChar u[] = {'r', 'e', 'n', 'a', 'm', 'e', 'd', '.', 't', 'x', 't'};
        e = FSRenameUnicode(&r, 11, u, kTextEncodingUnknown, &r2);
        printf("rename %d\n", e);
        if (!e) r = r2;
    }
    e = mk(mnt, "other.txt", &r2);
    e = FSExchangeObjects(&r, &r2);
    printf("exchange objects: %s\n", e ? "refused" : "done");
    {
        DIR *d = opendir(mnt);
        struct dirent *de;
        n = 0;
        char names[256] = "";
        while ((de = readdir(d)))
            if (de->d_name[0] != '.' || !strncmp(de->d_name, "._", 2)) {
                if (strncmp(de->d_name, ".", 1) || de->d_name[1] == '_') {
                    n++;
                    strlcat(names, de->d_name, sizeof names);
                    strlcat(names, " ", sizeof names);
                }
            }
        closedir(d);
        printf("listing (%d): %s\n", n, names);
    }
    memset(buf, 0, sizeof buf);
    {
        FSIORefNum f2;
        e = FSOpenFork(&r, dn.length, dn.unicode, fsRdPerm, &f2);
        FSReadFork(f2, fsFromStart, 0, 5, buf, &got);
        FSCloseFork(f2);
        printf("data after rename '%s'\n", buf);
    }
    system("hdiutil detach -quiet /tmp/fatq.mnt >/dev/null 2>&1; rm -f /tmp/fatq.dmg; rmdir /tmp/fatq.mnt 2>/dev/null");
    return 0;
}
