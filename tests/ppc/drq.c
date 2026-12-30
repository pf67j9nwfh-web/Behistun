/* drq: DiscRecording without a burner - the device list, a track and burn object made from data in memory, the
   notification center; content creation: a filesystem track from a folder (sizes). Prints counts and errors. */
#include <DiscRecording/DiscRecording.h>
#include <stdio.h>
#include <unistd.h>

static void note(DRNotificationCenterRef c, void *ref, CFStringRef name, DRTypeRef obj, CFDictionaryRef info) {
    (void)c;
    (void)ref;
    (void)name;
    (void)obj;
    (void)info;
}

int main(void) {
    CFArrayRef devs;
    DRNotificationCenterRef nc;
    DRFolderRef root;
    DRFileRef f;
    DRTrackRef tr;
    CFRunLoopSourceRef src;
    setvbuf(stdout, 0, _IONBF, 0);
    devs = DRCopyDeviceArray();
    printf("devices %s (%ld)\n", devs ? "array" : "NULL", devs ? (long)CFArrayGetCount(devs) : -1L);
    nc = DRNotificationCenterCreate();
    printf("notification center %s\n", nc ? "made" : "NULL");
    if (nc) {
        src = DRNotificationCenterCreateRunLoopSource(nc);
        printf("run loop source %s\n", src ? "made" : "NULL");
        if (src) { CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopCommonModes); }
        DRNotificationCenterAddObserver(nc, 0, note, kDRDeviceAppearedNotification, 0);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
        printf("ran the run loop 1 s\n");
    }
    root = DRFolderCreateVirtual(CFSTR("ROOT"));
    {
        const char *s = "hello disc";
        CFDataRef d = CFDataCreate(0, (const UInt8 *)s, 10);
        f = DRFileCreateVirtualWithData(CFSTR("a.txt"), (void *)CFDataGetBytePtr(d), 10);
        printf("virtual folder %s, file %s\n", root ? "made" : "NULL", f ? "made" : "NULL");
        if (root && f) DRFolderAddChild(root, f);
        printf("children %ld\n", root ? (long)DRFolderCountChildren(root) : -1L);
    }
    tr = root ? DRFilesystemTrackCreate(root) : 0;
    printf("filesystem track %s\n", tr ? "made" : "NULL");
    if (tr) {
        UInt64 len = DRTrackEstimateLength(tr);
        CFDictionaryRef p = DRTrackGetProperties(tr);
        printf("estimated length %s blocks, properties %s\n", len > 0 && len < 2000 ? "a few hundred" : "odd",
            p ? "there" : "none");
        fprintf(stderr, "(length %llu)\n", (unsigned long long)len);
    }
    {
        CFStringRef v = DRCopyLocalizedStringForValue(kDRDeviceSupportLevelUnsupported);
        printf("localized string %s\n", v ? "there" : "NULL");
        if (v) CFRelease(v);
    }
    return 0;
}
