/* trk: a window with a tracking rect (left half) and a tracking area (right half); logs the events to stderr */
#import <Cocoa/Cocoa.h>
@interface V : NSView {
    NSTrackingRectTag t;
}
@end
@implementation V

- (void)viewDidMoveToWindow {
    NSRect b = [self bounds], l = b, r = b;
    l.size.width /= 2;
    r.origin.x = l.size.width;
    r.size.width /= 2;
    t = [self addTrackingRect:l owner:self userData:(void *)0x1234 assumeInside:NO];
    NSTrackingArea *a = [[NSTrackingArea alloc]
        initWithRect:r
             options:NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingActiveAlways
               owner:self
            userInfo:nil];
    [self addTrackingArea:a];
    fprintf(stderr, "trk: rect tag %ld, area %p\n", (long)t, a);
}

- (void)mouseEntered:(NSEvent *)e {
    fprintf(stderr, "trk: entered tn %ld ud %p area %p\n", (long)[e trackingNumber], [e userData], [e trackingArea]);
}

- (void)mouseExited:(NSEvent *)e {
    fprintf(stderr, "trk: exited tn %ld ud %p area %p\n", (long)[e trackingNumber], [e userData], [e trackingArea]);
}

- (void)mouseMoved:(NSEvent *)e {
    NSPoint p = [e locationInWindow];
    fprintf(stderr, "trk: moved %.0f,%.0f\n", p.x, p.y);
}

- (void)drawRect:(NSRect)r {
    [[NSColor whiteColor] set];
    NSRectFill(r);
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 400, 200)
                                              styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    [w setContentView:[[V alloc] initWithFrame:NSMakeRect(0, 0, 400, 200)]];
    [w makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [NSApp run];
    [p release];
    return 0;
}
