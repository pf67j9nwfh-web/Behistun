/* pwrq: notifications from IOKit. Under ppcx, PPCX_POWERTEST=1 pretends a sleep and wake after each registration:
   IORegisterForSystemPower's callback and NSWorkspace's notifications must get them. "pwrq match <seconds>": waits for
   disks that arrive and go (run hdiutil attach and detach meanwhile).
   Build (Snow Leopard): gcc-4.0 -arch ppc -O1 -isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4 \
                         -o pwrq pwrq.m -framework Cocoa -framework IOKit */
#import <Cocoa/Cocoa.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/storage/IOMedia.h>

static io_connect_t root;

static const char *nm(natural_t m) {
    return m == kIOMessageCanSystemSleep        ? "can sleep?"
           : m == kIOMessageSystemWillSleep     ? "will sleep"
           : m == kIOMessageSystemWillPowerOn   ? "will power on"
           : m == kIOMessageSystemHasPoweredOn  ? "has powered on"
           : m == kIOMessageServiceIsTerminated ? "terminated"
                                                : "other";
}

static void power(void *ref, io_service_t s, natural_t m, void *arg) {
    printf("power (%s): %s, id %d\n", (char *)ref, nm(m), arg != 0);
    if (m == kIOMessageCanSystemSleep || m == kIOMessageSystemWillSleep)
        printf("  allow %#x\n", IOAllowPowerChange(root, (long)arg));
    fflush(stdout);
}

static IONotificationPortRef np;

static void interest(void *ref, io_service_t s, natural_t m, void *arg) {
    if (m == kIOMessageServiceIsTerminated) {
        printf("interest in %s: terminated\n", (char *)ref);
        fflush(stdout);
    }
}

static void disks(void *ref, io_iterator_t it) {
    io_object_t o;
    int n = 0;
    while ((o = IOIteratorNext(it))) {
        CFTypeRef b = IORegistryEntryCreateCFProperty(o, CFSTR("BSD Name"), 0, 0),
                  w = IORegistryEntryCreateCFProperty(o, CFSTR("Whole"), 0, 0);
        n++;
        if (((char *)ref)[0] == 'a' && w == kCFBooleanTrue) {
            io_object_t *obj = malloc(sizeof *obj);
            IOServiceAddInterestNotification(np, o, kIOGeneralInterest, interest, "the new disk", obj);
        }
        if (b) CFRelease(b);
        if (w) CFRelease(w);
        IOObjectRelease(o);
    }
    if (((char *)ref)[0] != 'f') {
        printf("disks %s: %s\n", (char *)ref, n ? "some" : "none");
        fflush(stdout);
    }
}

@interface W : NSObject
@end
@implementation W

- (void)note:(NSNotification *)n {
    printf("workspace: %s\n", [[n name] UTF8String]);
    fflush(stdout);
}

@end

int main(int argc, char **argv) {
    [NSAutoreleasePool new];
    if (argc > 1 && !strcmp(argv[1], "match")) {
        io_iterator_t a = 0, t = 0;
        np = IONotificationPortCreate(kIOMasterPortDefault);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(np), kCFRunLoopDefaultMode);
        printf("arrivals %#x\n", IOServiceAddMatchingNotification(np, kIOFirstMatchNotification,
                                     IOServiceMatching(kIOMediaClass), disks, "arrived", &a));
        disks("first", a);
        printf("removals %#x\n", IOServiceAddMatchingNotification(np, kIOTerminatedNotification,
                                     IOServiceMatching(kIOMediaClass), disks, "gone", &t));
        disks("first", t);
        fflush(stdout);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, argc > 2 ? atof(argv[2]) : 10, false);
        IONotificationPortDestroy(np);
        return 0;
    }
    IONotificationPortRef p = 0;
    io_object_t n = 0;
    W *w = [W new];
    root = IORegisterForSystemPower("IOKit", &p, power, &n);
    printf("registered %d\n", root != 0 && p != 0);
    fflush(stdout);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(p), kCFRunLoopCommonModes);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.5, false);
    printf("deregister %#x\n", IODeregisterForSystemPower(&n));
    [NSApplication sharedApplication];
    [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:w
                                                           selector:@selector(note:)
                                                               name:NSWorkspaceWillSleepNotification
                                                             object:nil];
    [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:w
                                                           selector:@selector(note:)
                                                               name:NSWorkspaceDidWakeNotification
                                                             object:nil];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:2.5]];
    return 0;
}
