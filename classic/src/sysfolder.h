/* bhost.c and startup.c, whichever comes first: the startup window looked at the disk of the last start, and offered to
   update the files there. The System Folder that Classic starts from: CLASSIC_SYSTEM_FOLDER, written each time as the
   Classic pane of 10.4 wrote it (its volume and folder numbers are this start's; not BlessedDirID and SystemVRefNum,
   which other programs' frameworks look at) */
#include <sys/param.h>
#include <sys/mount.h>

static void system_folder(void) {
    const char *p = getenv("CLASSIC_SYSTEM_FOLDER");
    FSRef r;
    FSCatalogInfo ci;
    AliasHandle al = 0;
    struct statfs f;
    const void *k[5], *v[5];
    CFDictionaryRef d;
    SInt32 vol, dir;
    CFStringRef app = CFSTR("com.apple.Classic");
    if (!p || !*p) return;
    if (FSPathMakeRef((const UInt8 *)p, &r, 0) ||
        FSGetCatalogInfo(&r, kFSCatInfoVolume | kFSCatInfoNodeID, &ci, 0, 0, 0) || FSNewAlias(0, &r, &al) || !al ||
        statfs(p, &f)) {
        LOG("no System Folder at %s\n", p);
        return;
    }
    vol = ci.volume;
    dir = ci.nodeID;
    k[0] = CFSTR("AliasRecord");
    v[0] = CFDataCreate(0, (const UInt8 *)*al, GetHandleSize((Handle)al));
    k[1] = CFSTR("FullPath");
    v[1] = CFStringCreateWithCString(0, p, kCFStringEncodingUTF8);
    k[2] = CFSTR("DeviceName");
    v[2] = CFStringCreateWithCString(0, f.f_mntfromname, kCFStringEncodingUTF8);
    k[3] = CFSTR("DirID");
    v[3] = CFNumberCreate(0, kCFNumberSInt32Type, &dir);
    k[4] = CFSTR("VRefNum");
    v[4] = CFNumberCreate(0, kCFNumberSInt32Type, &vol);
    d = CFDictionaryCreate(0, k, v, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFPreferencesSetValue(CFSTR("SystemFolder"), d, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSynchronize(app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    LOG("System Folder %s: volume %d, folder %d\n", p, (int)vol, (int)dir);
}
