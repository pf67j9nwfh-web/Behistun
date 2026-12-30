/* vols: the volume refnums the 10.6 File Manager gives paths, and FSFindFolder results */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static void p(const char *path) {
    FSRef r;
    FSCatalogInfo ci;
    OSStatus e = FSPathMakeRef((const UInt8 *)path, &r, 0);
    if (e) {
        printf("%-28s FSPathMakeRef %d\n", path, (int)e);
        return;
    }
    e = FSGetCatalogInfo(&r, kFSCatInfoVolume | kFSCatInfoNodeID | kFSCatInfoParentDirID, &ci, 0, 0, 0);
    printf("%-28s vol %d node %lu parent %lu (err %d)\n", path, ci.volume, (unsigned long)ci.nodeID,
        (unsigned long)ci.parentDirID, (int)e);
}

static void f(short dom, OSType t, const char *n) {
    FSRef r;
    UInt8 path[1024] = "";
    OSErr e = FSFindFolder(dom, t, kDontCreateFolder, &r);
    FSCatalogInfo ci;
    ci.volume = 0;
    if (!e) {
        FSRefMakePath(&r, path, sizeof path);
        FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, 0, 0, 0);
    }
    printf("FSFindFolder(%d, %s) %d vol %d %s\n", dom, n, e, ci.volume, path);
}

int main(void) {
    const char *paths[] = {"/", "/tmp", "/private/tmp", "/private/var/folders", "/Users", "/Library", "/System",
        "/System/Library", "/System/Volumes/Data", "/System/Volumes/Preboot", "/Volumes", "/Applications", 0};
    int i;
    for (i = 0; paths[i]; i++) p(paths[i]);
    for (i = 1; i <= 6; i++) {
        FSVolumeRefNum v = 0;
        HFSUniStr255 n;
        FSRef root;
        OSErr e = FSGetVolumeInfo(kFSInvalidVolumeRefNum, i, &v, kFSVolInfoNone, 0, &n, &root);
        if (e) {
            printf("volume index %d: %d\n", i, e);
            break;
        }
        UInt8 path[1024] = "";
        FSRefMakePath(&root, path, sizeof path);
        printf("volume index %d: vref %d root %s\n", i, v, path);
    }
    f(kOnSystemDisk, 'temp', "kOnSystemDisk temp");
    f(kOnSystemDisk, 'pref', "kOnSystemDisk pref");
    f(kUserDomain, 'temp', "kUserDomain temp");
    f(kSystemDomain, 'cmpd', "kSystemDomain components");
    f(kLocalDomain, 'cmpd', "kLocalDomain components");
    f(kOnSystemDisk, 'macs', "kOnSystemDisk system");
    return 0;
}
