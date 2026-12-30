/* iconpng OUTDIR PATH...: each path's icon (NSWorkspace iconForFile) at 32 px as OUTDIR/N.png, and the
   sidebar's (LSSharedFileList favorite volumes) icons as OUTDIR/sfl-N.png with their names.
   Build (Snow Leopard): gcc -arch ppc -o iconpng iconpng.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void save(NSImage *im, NSString *p) {
    NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                  pixelsWide:32
                                                                  pixelsHigh:32
                                                               bitsPerSample:8
                                                             samplesPerPixel:4
                                                                    hasAlpha:YES
                                                                    isPlanar:NO
                                                              colorSpaceName:NSDeviceRGBColorSpace
                                                                 bytesPerRow:128
                                                                bitsPerPixel:32];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:r]];
    [[NSColor whiteColor] set];
    NSRectFill(NSMakeRect(0, 0, 32, 32));
    [im setSize:NSMakeSize(32, 32)];
    [im drawInRect:NSMakeRect(0, 0, 32, 32) fromRect:NSZeroRect operation:NSCompositeSourceOver fraction:1.0];
    [NSGraphicsContext restoreGraphicsState];
    [[r representationUsingType:NSPNGFileType properties:nil] writeToFile:p atomically:NO];
    [r release];
}

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int i;
    UInt32 seed;
    CFArrayRef a;
    LSSharedFileListRef l;
    [NSApplication sharedApplication];
    for (i = 2; i < argc; i++) {
        save([[NSWorkspace sharedWorkspace] iconForFile:[NSString stringWithUTF8String:argv[i]]],
            [NSString stringWithFormat:@"%s/%d.png", argv[1], i - 1]);
        printf("%d %s\n", i - 1, argv[i]);
    }
    l = LSSharedFileListCreate(NULL, kLSSharedFileListFavoriteVolumes, NULL);
    a = l ? LSSharedFileListCopySnapshot(l, &seed) : NULL;
    for (i = 0; a && i < CFArrayGetCount(a); i++) {
        LSSharedFileListItemRef it = (LSSharedFileListItemRef)CFArrayGetValueAtIndex(a, i);
        IconRef ic = LSSharedFileListItemCopyIconRef(it);
        CFStringRef nm = LSSharedFileListItemCopyDisplayName(it);
        if (ic) {
            NSImage *im = [[NSImage alloc] initWithIconRef:ic];
            save(im, [NSString stringWithFormat:@"%s/sfl-%d.png", argv[1], i]);
            [im release];
            ReleaseIconRef(ic);
        }
        printf("sfl-%d %s icon %p\n", i, nm ? [(NSString *)nm UTF8String] : "?", ic);
        if (nm) CFRelease(nm);
    }
    [pool release];
    return 0;
}
