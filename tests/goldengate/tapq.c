/* tapq: a Quartz event tap - a listen-only session tap on mouse and key events, on this thread's run loop:
   created, enabled, the events it sees (type, location, button / keycode, characters), disabled (nothing
   more), the tap list. tapq SECONDS (default 10): move the mouse and click / type meanwhile.
   gcc -arch ppc -O1 -o tapq tapq.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
static int n, nmove, ndown, nkey;
static CFMachPortRef tap;

static CGEventRef cb(CGEventTapProxy proxy, CGEventType type, CGEventRef e, void *refcon) {
    CGPoint p = CGEventGetLocation(e);
    n++;
    if (type == kCGEventMouseMoved) {
        if (nmove++ < 3)
            printf("  moved to %.0f,%.0f (delta %lld,%lld) refcon %s proxy %s\n", p.x, p.y,
                CGEventGetIntegerValueField(e, kCGMouseEventDeltaX),
                CGEventGetIntegerValueField(e, kCGMouseEventDeltaY), (char *)refcon, proxy ? "set" : "NULL");
    } else if (type == kCGEventLeftMouseDown || type == kCGEventLeftMouseUp) {
        if (ndown++ < 4)
            printf("  left %s at %.0f,%.0f clicks %lld\n", type == kCGEventLeftMouseDown ? "down" : "up", p.x, p.y,
                CGEventGetIntegerValueField(e, kCGMouseEventClickState));
    } else if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
        UniChar u[8];
        UniCharCount k = 0;
        CGEventKeyboardGetUnicodeString(e, 8, &k, u);
        if (nkey++ < 6)
            printf("  key %s keycode %lld char %c flags %llx\n", type == kCGEventKeyDown ? "down" : "up",
                CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode), k ? (char)u[0] : '?',
                (unsigned long long)CGEventGetFlags(e));
    } else if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        printf("  tap disabled (%u): enabling\n", (unsigned)type);
        CGEventTapEnable(tap, true);
    } else
        printf("  event type %u\n", (unsigned)type);
    fflush(stdout);
    return e;
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 10;
    CGEventMask m = CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDown) |
                    CGEventMaskBit(kCGEventLeftMouseUp) | CGEventMaskBit(kCGEventKeyDown) |
                    CGEventMaskBit(kCGEventKeyUp);
    CGTableCount cnt = 99;
    CFRunLoopSourceRef src;
    int before;
    setvbuf(stdout, 0, _IOLBF, 0);
    tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly, m, cb, "tapq");
    printf("tap %s\n", tap ? "created" : "NULL");
    if (!tap) return 1;
    printf("is CFMachPort %d, enabled %d\n", CFGetTypeID(tap) == CFMachPortGetTypeID(), CGEventTapIsEnabled(tap));
    src = CFMachPortCreateRunLoopSource(0, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopCommonModes);
    CGGetEventTapList(0, 0, &cnt);
    printf("tap list call returned, count %s\n", cnt < 99 ? "set" : "unset");
    printf("listening %.0f s\n", secs);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, false);
    printf("events %d (moves %d, clicks %d, keys %d)\n", n, nmove, ndown, nkey);
    CGEventTapEnable(tap, false);
    printf("disabled: enabled %d\n", CGEventTapIsEnabled(tap));
    before = n;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs / 2, false);
    printf("events while disabled: %d\n", n - before);
    CFMachPortInvalidate(tap);
    CFRelease(src);
    CFRelease(tap);
    printf("done\n");
    return 0;
}
