/* dirlist DIR: the directory's entries three ways - readdir, the File Manager's FSGetCatalogInfoBulk
   (as the Open window lists a folder), and FSGetCatalogInfo of each (type, creator, flags).
   Build (Snow Leopard): gcc -arch ppc -o dirlist dirlist.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <dirent.h>
#include <stdio.h>

int main(int argc, char **argv) {
    DIR *d;
    struct dirent *e;
    int n = 0;
    FSRef ref;
    FSIterator it;
    OSErr err;
    ItemCount got, total = 0;
    if (argc < 2) return 1;
    if ((d = opendir(argv[1]))) {
        while ((e = readdir(d))) n++;
        closedir(d);
    }
    printf("readdir: %d entries\n", n);
    err = FSPathMakeRef((const UInt8 *)argv[1], &ref, NULL);
    printf("FSPathMakeRef: %d\n", err);
    if (err) return 1;
    err = FSOpenIterator(&ref, kFSIterateFlat, &it);
    printf("FSOpenIterator: %d\n", err);
    if (err) return 1;
    do {
        FSCatalogInfo ci[16];
        FSRef refs[16];
        HFSUniStr255 nm[16];
        ItemCount i;
        err = FSGetCatalogInfoBulk(
            it, 16, &got, NULL, kFSCatInfoNodeFlags | kFSCatInfoFinderInfo | kFSCatInfoDataSizes, ci, refs, NULL, nm);
        for (i = 0; i < got; i++) {
            char s[300];
            CFStringRef cs = CFStringCreateWithCharacters(NULL, nm[i].unicode, nm[i].length);
            FileInfo *fi = (FileInfo *)ci[i].finderInfo;
            CFStringGetCString(cs, s, sizeof s, kCFStringEncodingUTF8);
            CFRelease(cs);
            printf("  %-28s %s type %.4s creator %.4s size %llu\n", s,
                (ci[i].nodeFlags & kFSNodeIsDirectoryMask) ? "dir " : "file", (char *)&fi->fileType,
                (char *)&fi->fileCreator, (unsigned long long)ci[i].dataLogicalSize);
        }
        total += got;
    } while (!err);
    printf("FSGetCatalogInfoBulk: %lu entries, last error %d\n", (unsigned long)total, err);
    FSCloseIterator(it);
    return 0;
}
