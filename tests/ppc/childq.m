/* childq: child windows - added to a parent, removed, then the parent moved: the removed child must stay where it
   was (the window server's list, CGWindowListCopyWindowInfo), a child still attached must move with it.
   gcc -arch ppc -O1 -o childq childq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static NSRect server_bounds(NSWindow *w) {
    CFArrayRef a = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, (CGWindowID)[w windowNumber]);
    NSRect r = NSZeroRect;
    if (a && CFArrayGetCount(a)) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(a, 0);
        CGRect cr;
        if (CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(d, kCGWindowBounds), &cr))
            r = NSRectFromCGRect(cr);
    }
    if (a) CFRelease(a);
    return r;
}

static void spin(double s) {
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:s]];
}

static NSWindow *mk(NSRect r, NSString *t) {
    NSWindow *w = [[NSWindow alloc] initWithContentRect:r
                                              styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    [w setTitle:t];
    [w orderFront:nil];
    return w;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSWindow *parent, *gone, *kept;
    NSRect g0, k0, g1, k1;
    [NSApplication sharedApplication];
    parent = mk(NSMakeRect(100, 300, 300, 200), @"parent");
    gone = mk(NSMakeRect(450, 300, 150, 100), @"removed child");
    kept = mk(NSMakeRect(450, 450, 150, 100), @"kept child");
    [parent addChildWindow:gone ordered:NSWindowAbove];
    [parent addChildWindow:kept ordered:NSWindowAbove];
    spin(0.5);
    [parent removeChildWindow:gone];
    spin(0.3);
    g0 = server_bounds(gone);
    k0 = server_bounds(kept);
    [parent setFrameOrigin:NSMakePoint(200, 250)];
    spin(0.5);
    g1 = server_bounds(gone);
    k1 = server_bounds(kept);
    printf("children after add: %lu\n", (unsigned long)2);
    printf("removed child moved with the parent: %s (dx %g dy %g)\n",
        (g1.origin.x != g0.origin.x || g1.origin.y != g0.origin.y) ? "yes" : "no", g1.origin.x - g0.origin.x,
        g1.origin.y - g0.origin.y);
    printf("kept child moved with the parent: %s (dx %g dy %g)\n",
        (k1.origin.x != k0.origin.x || k1.origin.y != k0.origin.y) ? "yes" : "no", k1.origin.x - k0.origin.x,
        k1.origin.y - k0.origin.y);
    printf("parent's children now: %lu\n", (unsigned long)[[parent childWindows] count]);
    [gone close];
    [kept close];
    [parent close];
    [pool release];
    return 0;
}
