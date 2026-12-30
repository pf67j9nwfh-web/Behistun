/* cgq: session and window-server queries - system power notifications, display reconfiguration callbacks,
   CGWindowList info and images, CGEvent sources and events (nothing posted), event taps, accessibility
   state, the session dictionary. Facts only. */
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/IOMessage.h>
#include <stdio.h>

static void pwr(void *ref, io_service_t s, natural_t type, void *arg) {}

static void recfg(CGDirectDisplayID d, CGDisplayChangeSummaryFlags f, void *u) {}

static CGEventRef tapcb(CGEventTapProxy p, CGEventType t, CGEventRef e, void *u) {
    return e;
}

int main(void) {
    IONotificationPortRef np = NULL;
    io_object_t notifier = 0;
    io_connect_t root;
    CGDirectDisplayID ds[8];
    CGDisplayCount n = 0;
    CFArrayRef wl;
    CGImageRef img;
    CGEventSourceRef src;
    CGEventRef ev;
    CFMachPortRef tap;
    CFDictionaryRef sd;
    root = IORegisterForSystemPower(NULL, &np, pwr, &notifier);
    printf("IORegisterForSystemPower %s, port %d, run loop source %d\n", root ? "connected" : "0", np != NULL,
        np && IONotificationPortGetRunLoopSource(np) != NULL);
    if (root) {
        IODeregisterForSystemPower(&notifier);
        IOServiceClose(root);
        IONotificationPortDestroy(np);
    }
    printf("display reconfiguration callback %d\n", (int)CGDisplayRegisterReconfigurationCallback(recfg, NULL));
    CGDisplayRemoveReconfigurationCallback(recfg, NULL);
    printf("active displays %d %s, main %s, bounds %s\n", (int)CGGetActiveDisplayList(8, ds, &n), n ? "some" : "none",
        CGMainDisplayID() ? "some" : "0", CGRectIsEmpty(CGDisplayBounds(CGMainDisplayID())) ? "empty" : "some");
    wl = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    printf("window list %s", wl ? (CFArrayGetCount(wl) ? "some" : "empty") : "NULL");
    if (wl && CFArrayGetCount(wl)) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(wl, 0);
        printf(", first has number %d layer %d bounds %d pid %d", CFDictionaryGetValue(w, kCGWindowNumber) != NULL,
            CFDictionaryGetValue(w, kCGWindowLayer) != NULL, CFDictionaryGetValue(w, kCGWindowBounds) != NULL,
            CFDictionaryGetValue(w, kCGWindowOwnerPID) != NULL);
    }
    printf("\n");
    if (wl) CFRelease(wl);
    {
        CFArrayRef ids = CGWindowListCreate(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        printf("window id list %s\n", ids ? (CFArrayGetCount(ids) ? "some" : "empty") : "NULL");
        if (ids) CFRelease(ids);
    }
    img = CGWindowListCreateImage(
        CGRectMake(0, 0, 64, 64), kCGWindowListOptionOnScreenOnly, kCGNullWindowID, kCGWindowImageDefault);
    printf("window list image %s\n", img ? (CGImageGetWidth(img) > 0 ? "made" : "empty") : "NULL");
    if (img) CGImageRelease(img);
    src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    printf("event source %d\n", src != NULL);
    ev = CGEventCreateKeyboardEvent(src, 0, true);
    printf("keyboard event %d type %d\n", ev != NULL, ev ? (int)CGEventGetType(ev) : -1);
    if (ev) CFRelease(ev);
    ev = CGEventCreate(NULL);
    printf("current event %d location %s\n", ev != NULL, ev ? "some" : "none");
    if (ev) CFRelease(ev);
    printf("key state answered %d, seconds since last event %s\n",
        (int)CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, 0) >= 0,
        CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType) >= 0
            ? "some"
            : "negative");
    if (src) CFRelease(src);
    tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly,
        CGEventMaskBit(kCGEventMouseMoved), tapcb, NULL);
    printf("listen-only tap %s\n", tap ? "made" : "NULL");
    if (tap) {
        CFMachPortInvalidate(tap);
        CFRelease(tap);
    }
    printf("AXAPIEnabled %d AXIsProcessTrusted %d\n", AXAPIEnabled(), AXIsProcessTrusted());
    sd = CGSessionCopyCurrentDictionary();
    printf("session dictionary %s", sd ? "some" : "NULL");
    if (sd) {
        CFBooleanRef oc = CFDictionaryGetValue(sd, kCGSessionOnConsoleKey);
        printf(", on console %d, user name %d", oc == kCFBooleanTrue,
            CFDictionaryGetValue(sd, kCGSessionUserNameKey) != NULL);
        CFRelease(sd);
    }
    printf("\ncursor visible answered %d\n", CGCursorIsVisible() >= 0);
    return 0;
}
