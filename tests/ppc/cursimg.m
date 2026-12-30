/* cursimg: the pictures of AppKit's standard cursors ([NSCursor arrowCursor] ... image). 10.6 builds them from the
   window server's system cursors (CoreCursorGetData -> CGSGetSystemDefinedCursorData); an empty answer made AppKit
   throw "Expecting ARGB cursor data". Prints whether each has a picture with an opaque dark
   pixel (black or dark gray: the cursors drawn today differ in shade and outline), which also shows the pixels' byte
   order is right. Sizes differ between systems and are not printed. Behistun test (gcc -arch ppc -framework Cocoa). */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void one(const char *name, NSCursor *c) {
    NSImage *img = nil;
    NSBitmapImageRep *rep = nil;
    int black = 0, white = 0, x, y;
    @try {
        img = [c image];
    } @catch (NSException *e) {
        printf("%s: exception %s\n", name, [[e reason] UTF8String]);
        return;
    }
    if (img && [img size].width > 0) {
        NSSize s = [img size];
        [img lockFocus];
        rep = [[[NSBitmapImageRep alloc] initWithFocusedViewRect:NSMakeRect(0, 0, s.width, s.height)] autorelease];
        [img unlockFocus];
        for (y = 0; rep && y < [rep pixelsHigh]; y++)
            for (x = 0; x < [rep pixelsWide]; x++) {
                NSColor *k = [[rep colorAtX:x y:y] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
                if ([k alphaComponent] > 0.9) {
                    if ([k redComponent] < 0.4 && [k greenComponent] < 0.4 && [k blueComponent] < 0.4) black++;
                    if ([k redComponent] > 0.9 && [k greenComponent] > 0.9 && [k blueComponent] > 0.9) white++;
                }
            }
    }
    printf("%s: picture %s, opaque dark %s\n", name, img && [img size].width > 0 ? "yes" : "no", black ? "yes" : "no");
    (void)white;
}

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    one("arrow", [NSCursor arrowCursor]);
    one("IBeam", [NSCursor IBeamCursor]);
    one("pointingHand", [NSCursor pointingHandCursor]);
    one("crosshair", [NSCursor crosshairCursor]);
    one("closedHand", [NSCursor closedHandCursor]);
    one("openHand", [NSCursor openHandCursor]);
    one("resizeLeft", [NSCursor resizeLeftCursor]);
    one("resizeRight", [NSCursor resizeRightCursor]);
    one("resizeLeftRight", [NSCursor resizeLeftRightCursor]);
    one("resizeUp", [NSCursor resizeUpCursor]);
    one("resizeDown", [NSCursor resizeDownCursor]);
    one("resizeUpDown", [NSCursor resizeUpDownCursor]);
    one("disappearingItem", [NSCursor disappearingItemCursor]);
    one("operationNotAllowed", [NSCursor operationNotAllowedCursor]);
    one("dragLink", [NSCursor dragLinkCursor]);
    one("dragCopy", [NSCursor dragCopyCursor]);
    one("contextualMenu", [NSCursor contextualMenuCursor]);
    [p release];
    return 0;
}
