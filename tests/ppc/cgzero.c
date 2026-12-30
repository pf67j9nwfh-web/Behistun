/* cgzero: CGBitmapContextCreate with zero width/height (cairo's quartz font backend measures glyphs with
   CGBitmapContextCreate(NULL, 0, 0, 8, 0, gray, 0)), and small gray/ARGB contexts drawing a glyph */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(void) {
    CGColorSpaceRef g = CGColorSpaceCreateDeviceGray(), rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef c;
    c = CGBitmapContextCreate(NULL, 0, 0, 8, 0, g, kCGImageAlphaNone);
    printf("gray 0x0 alpha none: %s\n", c ? "context" : "NULL");
    if (c) {
        CGContextSetFontSize(c, 12);
        printf("  font size set, width %zu height %zu bpr %zu\n", CGBitmapContextGetWidth(c),
            CGBitmapContextGetHeight(c), CGBitmapContextGetBytesPerRow(c));
        CGContextRelease(c);
    }
    c = CGBitmapContextCreate(NULL, 0, 0, 8, 0, g, kCGImageAlphaOnly);
    printf("gray 0x0 alpha only: %s\n", c ? "context" : "NULL");
    if (c) CGContextRelease(c);
    c = CGBitmapContextCreate(NULL, 0, 0, 8, 0, rgb, kCGImageAlphaPremultipliedFirst);
    printf("rgb 0x0 premult first: %s\n", c ? "context" : "NULL");
    if (c) CGContextRelease(c);
    c = CGBitmapContextCreate(NULL, 1, 1, 8, 0, g, kCGImageAlphaNone);
    printf("gray 1x1: %s\n", c ? "context" : "NULL");
    if (c) CGContextRelease(c);
    c = CGBitmapContextCreate(NULL, 0, 5, 8, 0, g, kCGImageAlphaNone);
    printf("gray 0x5: %s\n", c ? "context" : "NULL");
    if (c) CGContextRelease(c);
    {
        unsigned char buf[16 * 16];
        int i, n = 0;
        CGFontRef f = CGFontCreateWithFontName(CFSTR("Helvetica"));
        CGGlyph gl = 36; /* 'A' in many fonts */
        c = CGBitmapContextCreate(buf, 16, 16, 8, 16, g, kCGImageAlphaNone);
        CGContextSetGrayFillColor(c, 0, 1);
        CGContextFillRect(c, CGRectMake(0, 0, 16, 16));
        CGContextSetGrayFillColor(c, 1, 1);
        CGContextSetFont(c, f);
        CGContextSetFontSize(c, 14);
        CGContextShowGlyphsAtPoint(c, 2, 2, &gl, 1);
        for (i = 0; i < 256; i++)
            if (buf[i] > 64) n++;
        printf("glyph in 16x16 gray: %s\n", n > 5 ? "drawn" : "empty");
        CGContextRelease(c);
        CGFontRelease(f);
    }
    return 0;
}
