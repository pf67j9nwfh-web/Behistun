/* emq: an emoji (U+1F600) and a CJK character in the text system - the font CoreText falls back to, a glyph
   for it, and whether drawing it into a bitmap leaves any ink. Facts only. */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void one(const char *label, NSString *s) {
    CTFontRef base = CTFontCreateWithName(CFSTR("Helvetica"), 24, NULL),
              f = CTFontCreateForString(base, (CFStringRef)s, CFRangeMake(0, [s length]));
    UniChar ch[4];
    CGGlyph g[4] = {0};
    NSUInteger n = [s length];
    CFStringRef nm = f ? CTFontCopyPostScriptName(f) : NULL;
    char b[128] = "";
    [s getCharacters:ch range:NSMakeRange(0, n)];
    BOOL has = f && CTFontGetGlyphsForCharacters(f, ch, g, (CFIndex)n);
    if (nm) CFStringGetCString(nm, b, sizeof b, kCFStringEncodingUTF8);
    {
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                      pixelsWide:64
                                                                      pixelsHigh:64
                                                                   bitsPerSample:8
                                                                 samplesPerPixel:4
                                                                        hasAlpha:YES
                                                                        isPlanar:NO
                                                                  colorSpaceName:NSCalibratedRGBColorSpace
                                                                     bytesPerRow:256
                                                                    bitsPerPixel:32];
        long ink = 0;
        int i;
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:r]];
        [s drawAtPoint:NSMakePoint(4, 16)
            withAttributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Helvetica" size:32]
                                                       forKey:NSFontAttributeName]];
        [NSGraphicsContext restoreGraphicsState];
        for (i = 0; i < 64 * 64; i++)
            if ([r bitmapData][i * 4 + 3]) ink++;
        printf("%s: fallback font %s, glyph %d, ink %s\n", label,
            getenv("EMQ_NAMES") ? b
            : b[0]              ? "some"
                                : "none",
            has, ink > 20 ? "yes" : "no");
        if (getenv("EMQ_PNG")) {
            char fn[256];
            snprintf(fn, sizeof fn, "/tmp/emq-%c.png", label[0]);
            [[r representationUsingType:NSPNGFileType properties:nil] writeToFile:[NSString stringWithUTF8String:fn]
                                                                       atomically:NO];
        }
        [r release];
    }
    if (nm) CFRelease(nm);
    if (f) CFRelease(f);
    CFRelease(base);
}

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    one("latin A", @"A");
    one("CJK", [NSString stringWithUTF8String:"\xe6\xbc\xa2"]);
    one("emoji", [NSString stringWithUTF8String:"\xf0\x9f\x98\x80"]);
    [p release];
    return 0;
}
