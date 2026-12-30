/* svc.c: system services a PowerPC app expects (keychain, configd, DA, icons, CFHost, display manager) */
#include <Carbon/Carbon.h>
#include <Security/Security.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <DiskArbitration/DiskArbitration.h>
#include <stdio.h>

static void pr(const char *what, CFTypeRef o) {
    char b[512] = "(null)";
    if (o) {
        CFStringRef d = CFCopyDescription(o);
        CFStringGetCString(d, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(d);
    }
    printf("%s: %.200s\n", what, b);
}

static void appeared(DADiskRef disk, void *ctx) {
    const char *n = DADiskGetBSDName(disk);
    (*(int *)ctx)++;
    if (*(int *)ctx <= 3) printf("DA appeared: %s\n", n ? n : "?");
}

int main(void) {
    OSStatus e;
    SecKeychainRef kc = 0;
    UInt32 len = 0;
    void *data = 0;
    e = SecKeychainCopyDefault(&kc);
    printf("SecKeychainCopyDefault -> %d\n", (int)e);
    if (kc) {
        char p[1024];
        UInt32 pl = sizeof p;
        e = SecKeychainGetPath(kc, &pl, p);
        printf("SecKeychainGetPath -> %d %.*s\n", (int)e, (int)pl, p);
    }
    e = SecKeychainFindGenericPassword(0, 13, "ppcx-svc-test", 4, "none", &len, &data, 0);
    printf("SecKeychainFindGenericPassword(absent) -> %d (want -25300)\n", (int)e);
    {
        SecKeychainStatus st = 0;
        e = SecKeychainGetStatus(kc, &st);
        printf("SecKeychainGetStatus -> %d status %u\n", (int)e, (unsigned)st);
    }

    {
        SCDynamicStoreRef s = SCDynamicStoreCreate(0, CFSTR("svc"), 0, 0);
        printf("SCDynamicStoreCreate -> %p\n", s);
        pr("ComputerName", SCDynamicStoreCopyComputerName(s, 0));
        pr("LocalHostName", SCDynamicStoreCopyLocalHostName(s));
        pr("Proxies", SCDynamicStoreCopyProxies(s));
        pr("State:/Network/Global/IPv4", SCDynamicStoreCopyValue(s, CFSTR("State:/Network/Global/IPv4")));
        {
            uid_t u = 0;
            pr("ConsoleUser", SCDynamicStoreCopyConsoleUser(s, &u, 0));
        }
    }
    {
        DASessionRef ds = DASessionCreate(0);
        int n = 0;
        printf("DASessionCreate -> %p\n", ds);
        if (ds) {
            DARegisterDiskAppearedCallback(ds, 0, appeared, &n);
            DASessionScheduleWithRunLoop(ds, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2, false);
            printf("DA disks appeared: %d\n", n);
            {
                CFURLRef u = CFURLCreateWithFileSystemPath(0, CFSTR("/"), kCFURLPOSIXPathStyle, true);
                DADiskRef d = DADiskCreateFromVolumePath(0, ds, u);
                pr("DADiskCopyDescription(/)", d ? DADiskCopyDescription(d) : 0);
            }
        }
    }
    {
        IconRef ic = 0;
        e = GetIconRef(kOnSystemDisk, kSystemIconsCreator, kGenericFolderIcon, &ic);
        printf("GetIconRef(folder) -> %d %p\n", (int)e, ic);
    }
    {
        CFHostRef h = CFHostCreateWithName(0, CFSTR("localhost"));
        CFStreamError se;
        Boolean ok = CFHostStartInfoResolution(h, kCFHostAddresses, &se);
        printf("CFHostStartInfoResolution(localhost) -> %d err %d/%d\n", ok, (int)se.domain, (int)se.error);
    }
    {
        GDHandle gd = 0;
        e = DMGetGDeviceByDisplayID((DisplayIDType)CGMainDisplayID(), &gd, false);
        printf("DMGetGDeviceByDisplayID -> %d %p\n", (int)e, gd);
    }
    {
        long t = GetDblTime();
        printf("GetDblTime -> %ld\n", t);
    }
    {
        FSRef r;
        CFURLRef u;
        e = FSPathMakeRef((const UInt8 *)"/Applications", &r, 0);
        u = CFURLCreateWithString(0, CFSTR("http://localhost:1/"), 0);
        (void)u;
        printf("FSPathMakeRef(/Applications) -> %d\n", (int)e);
    }
    return 0;
}
