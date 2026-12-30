/* icontest: the generic document icon and the startup disk's icon drawn at several sizes over white, as
   an Open window's preview draws them; prints the corner and centre pixels and how many pixels are near black.
   A transparent corner must stay white. Build (Snow Leopard): gcc -arch ppc -o icontest icontest.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void one(NSImage *im, const char *what, int sz) {
    NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                  pixelsWide:sz
                                                                  pixelsHigh:sz
                                                               bitsPerSample:8
                                                             samplesPerPixel:4
                                                                    hasAlpha:YES
                                                                    isPlanar:NO
                                                              colorSpaceName:NSDeviceRGBColorSpace
                                                                 bytesPerRow:sz * 4
                                                                bitsPerPixel:32];
    NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithBitmapImageRep:r];
    unsigned char *p;
    int x, y, black = 0;
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:g];
    [[NSColor whiteColor] set];
    NSRectFill(NSMakeRect(0, 0, sz, sz));
    [im setSize:NSMakeSize(sz, sz)];
    [im drawInRect:NSMakeRect(0, 0, sz, sz) fromRect:NSZeroRect operation:NSCompositeSourceOver fraction:1.0];
    [NSGraphicsContext restoreGraphicsState];
    p = [r bitmapData];
    for (y = 0; y < sz; y++)
        for (x = 0; x < sz; x++) {
            unsigned char *q = p + y * sz * 4 + x * 4;
            if (q[0] < 40 && q[1] < 40 && q[2] < 40) black++;
        }
    printf("%s %dpx: corner %02x%02x%02x%02x centre %02x%02x%02x%02x, %d%% near black\n", what, sz, p[0], p[1], p[2],
        p[3], p[(sz / 2 * sz + sz / 2) * 4], p[(sz / 2 * sz + sz / 2) * 4 + 1], p[(sz / 2 * sz + sz / 2) * 4 + 2],
        p[(sz / 2 * sz + sz / 2) * 4 + 3], black * 100 / (sz * sz));
    [r release];
}

int main(void) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSImage *doc = [[NSWorkspace sharedWorkspace] iconForFileType:@"txt"];
    NSImage *hd = [[NSWorkspace sharedWorkspace] iconForFile:@"/"];
    int sizes[] = {16, 32, 128, 256, 512}, i;
    [NSApplication sharedApplication];
    for (i = 0; i < 5; i++) one(doc, "document", sizes[i]);
    for (i = 0; i < 5; i++) one(hd, "startup disk", sizes[i]);
    [pool release];
    return 0;
}
