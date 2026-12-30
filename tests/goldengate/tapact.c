/* tapact: an active Quartz event tap. An active session tap (head) changes F16 to F17, drops F18 and, for F19,
   posts an F20 (CGEventTapPostEvent) before it (down and up); a listen-only session tap (tail) prints what got past it.
   The program posts F16, F18 and F19 (down and up) itself (CGEventPost), and F16 again with CGPostKeyboardEvent. Needs
   "access for assistive devices" (10.6) / Accessibility (this Mac); the keys are ones no application acts on. gcc -arch
   ppc -O1 -o tapact tapact.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
static int nseen;

static const char *kname(long long k) {
    switch (k) {
    case 106: return "F16";
    case 64: return "F17";
    case 79: return "F18";
    case 80: return "F19";
    case 90: return "F20";
    }
    return 0;
}

static CGEventRef act(CGEventTapProxy proxy, CGEventType type, CGEventRef e, void *refcon) {
    long long k;
    (void)refcon;
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return e;
    k = CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode);
    if (k == 106) {
        CGEventSetIntegerValueField(e, kCGKeyboardEventKeycode, 64);
        return e;
    }
    if (k == 79) return NULL;
    if (k == 80) { /* (down and up: no F20 left down) */
        CGEventRef p = CGEventCreateCopy(e); /* (keeps e's type: down or up) */
        CGEventSetIntegerValueField(p, kCGKeyboardEventKeycode, 90);
        CGEventTapPostEvent(proxy, p);
        CFRelease(p);
    }
    return e;
}

static CGEventRef listen(CGEventTapProxy proxy, CGEventType type, CGEventRef e, void *refcon) {
    long long k;
    const char *n;
    (void)proxy;
    (void)refcon;
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return e;
    k = CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode);
    if ((n = kname(k))) {
        printf("  seen: %s %s\n", n, type == kCGEventKeyDown ? "down" : "up");
        nseen++;
    }
    return e;
}

static void post(CGKeyCode k) {
    CGEventRef d = CGEventCreateKeyboardEvent(0, k, true), u = CGEventCreateKeyboardEvent(0, k, false);
    CGEventPost(kCGHIDEventTap, d);
    CGEventPost(kCGHIDEventTap, u);
    CFRelease(d);
    CFRelease(u);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
}

int main(void) {
    CGEventMask m = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
    CFMachPortRef a, l;
    CFRunLoopSourceRef s;
    setvbuf(stdout, 0, _IOLBF, 0);
    a = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, m, act, 0);
    l = CGEventTapCreate(kCGSessionEventTap, kCGTailAppendEventTap, kCGEventTapOptionListenOnly, m, listen, 0);
    printf("active tap %s, listening tap %s\n", a ? "made" : "NULL", l ? "made" : "NULL");
    if (!a || !l) return 1;
    s = CFMachPortCreateRunLoopSource(0, a, 0);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), s, kCFRunLoopCommonModes);
    CFRelease(s);
    s = CFMachPortCreateRunLoopSource(0, l, 0);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), s, kCFRunLoopCommonModes);
    CFRelease(s);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.3, false);
    printf("F16 (changed to F17):\n");
    post(106);
    printf("F18 (dropped):\n");
    post(79);
    printf("F19 (an F20 posted before each):\n");
    post(80);
    printf("F16 by CGPostKeyboardEvent (changed to F17):\n");
    CGPostKeyboardEvent(0, 106, true);
    CGPostKeyboardEvent(0, 106, false);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
    printf("%d seen\n", nseen);
    return 0;
}
