/* daq: DiskArbitration while the program runs: a disk image attached, its volume renamed, unmounted, mounted and
   ejected; the appeared, changed and disappeared callbacks, with match and watch lists.
   Build (Snow Leopard): gcc-4.0 -arch ppc -O1 -isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4 \
                         -o daq daq.c -framework DiskArbitration -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char dev[64];
static int n_app, n_chg_name, n_chg_path, n_dis, n_other, started, done;
static char last[256];

static int ours(DADiskRef d) {
    CFDictionaryRef x = DADiskCopyDescription(d);
    int r = 0;
    CFStringRef n;
    last[0] = 0;
    if (x) {
        n = CFDictionaryGetValue(x, kDADiskDescriptionVolumeNameKey);
        if (n && CFStringGetCString(n, last, 256, kCFStringEncodingUTF8)) r = !strncmp(last, "DaQ", 3);
        CFRelease(x);
    }
    return r;
}

static void appeared(DADiskRef d, void *x) {
    if (started && ours(d)) {
        n_app++;
        snprintf(dev, sizeof dev, "%s", DADiskGetBSDName(d));
    }
}

static void gone(DADiskRef d, void *x) {
    if (dev[0] && DADiskGetBSDName(d) && !strcmp(dev, DADiskGetBSDName(d))) {
        n_dis++;
        ours(d);
    }
}

static void name(DADiskRef d, CFArrayRef k, void *x) {
    if (ours(d) && CFArrayContainsValue(k, CFRangeMake(0, CFArrayGetCount(k)), kDADiskDescriptionVolumeNameKey))
        n_chg_name++;
}

static void path(DADiskRef d, CFArrayRef k, void *x) {
    if (dev[0] && !strcmp(dev, DADiskGetBSDName(d)) &&
        CFArrayContainsValue(k, CFRangeMake(0, CFArrayGetCount(k)), kDADiskDescriptionVolumePathKey))
        n_chg_path++;
}

static void never(DADiskRef d, void *x) {
    n_other++;
}

static void fin(DADiskRef d, DADissenterRef no, void *x) {
    done = no ? 2 : 1;
}

static void run(double s, int *until) {
    double t;
    for (t = 0; t < s && !(until && *until); t += .1) CFRunLoopRunInMode(kCFRunLoopDefaultMode, .1, false);
}

static int mounted(const char *p) {
    struct stat a, b;
    return !stat(p, &a) && !stat("/Volumes", &b) && a.st_dev != b.st_dev;
}

int main(void) {
    DASessionRef s = DASessionCreate(0);
    DADiskRef d;
    const void *k[1], *v[1];
    CFDictionaryRef m;
    CFStringRef none = CFSTR("no such name");
    system("rm -f /tmp/daq.dmg; hdiutil create -size 2m -fs HFS+ -volname DaQ1 /tmp/daq.dmg >/dev/null 2>&1");
    k[0] = kDADiskDescriptionVolumeNameKey;
    v[0] = none;
    m = CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    DARegisterDiskAppearedCallback(s, 0, appeared, 0);
    DARegisterDiskAppearedCallback(s, m, never, 0);
    DARegisterDiskDisappearedCallback(s, 0, gone, 0);
    DARegisterDiskDisappearedCallback(s, m, never, 0);
    DARegisterDiskDescriptionChangedCallback(s, 0, kDADiskDescriptionWatchVolumeName, name, 0);
    DARegisterDiskDescriptionChangedCallback(s, 0, kDADiskDescriptionWatchVolumePath, path, 0);
    DASessionScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    run(1, 0);
    started = 1;
    system("hdiutil attach -nobrowse /tmp/daq.dmg >/dev/null 2>&1");
    run(8, &n_app);
    run(1, 0);
    printf("attached: appeared %d, mounted %d\n", n_app, mounted("/Volumes/DaQ1"));
    if (!dev[0]) return 1;
    d = DADiskCreateFromBSDName(0, s, dev);
    done = n_chg_name = 0;
    DADiskRename(d, CFSTR("DaQ2"), 0, fin, 0);
    run(8, &done);
    run(3, &n_chg_name);
    printf("renamed: answer %d, name changed %d, mounted %d\n", done, n_chg_name > 0, mounted("/Volumes/DaQ2"));
    done = n_chg_path = 0;
    DADiskUnmount(d, 0, fin, 0);
    run(8, &done);
    run(3, &n_chg_path);
    printf("unmounted: answer %d, path changed %d, mounted %d, still there %d\n", done, n_chg_path > 0,
        mounted("/Volumes/DaQ2"), n_dis == 0);
    done = n_chg_path = 0;
    DADiskMount(d, 0, 0, fin, 0);
    run(8, &done);
    run(3, &n_chg_path);
    printf("mounted: answer %d, path changed %d, mounted %d\n", done, n_chg_path > 0, mounted("/Volumes/DaQ2"));
    done = 0;
    DADiskUnmount(d, 0, fin, 0);
    run(8, &done);
    {
        DADiskRef w = DADiskCopyWholeDisk(d);
        done = 0;
        DADiskEject(w, 0, fin, 0);
        run(8, &done);
        run(4, &n_dis);
    }
    printf("ejected: answer %d, disappeared %d, its name then \"%s\"; the callbacks for another name %d\n", done, n_dis,
        last, n_other);
    unlink("/tmp/daq.dmg");
    return 0;
}
