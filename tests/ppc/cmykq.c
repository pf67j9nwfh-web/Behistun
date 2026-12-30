/* cmykq: colours through the generic CMYK, gray and Lab profiles (CGColorSpaces by name, drawn into bitmap
   contexts of those spaces): RGB primaries and a grey into CMYK, RGB into gray, and the profiles' descriptions.
   Facts only. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

static void to_cmyk(CGColorSpaceRef rgb, CGColorSpaceRef cmyk, float r, float g, float b) {
    unsigned char px[4] = {0};
    CGContextRef c = CGBitmapContextCreate(px, 1, 1, 8, 4, cmyk, kCGImageAlphaNone);
    CGFloat comp[4] = {r, g, b, 1};
    CGColorRef col = CGColorCreate(rgb, comp);
    CGContextSetFillColorWithColor(c, col);
    CGContextFillRect(c, CGRectMake(0, 0, 1, 1));
    printf("rgb %.2f %.2f %.2f -> cmyk %d %d %d %d\n", r, g, b, px[0], px[1], px[2], px[3]);
    CGColorRelease(col);
    CGContextRelease(c);
}

int main(void) {
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB),
                    cmyk = CGColorSpaceCreateWithName(kCGColorSpaceGenericCMYK);
    CGColorSpaceRef gray = CGColorSpaceCreateWithName(kCGColorSpaceGenericGray);
    to_cmyk(rgb, cmyk, 1, 0, 0);
    to_cmyk(rgb, cmyk, 0, 1, 0);
    to_cmyk(rgb, cmyk, 0, 0, 1);
    to_cmyk(rgb, cmyk, 0.5, 0.5, 0.5);
    to_cmyk(rgb, cmyk, 1, 1, 1);
    unsigned char gp[1] = {0};
    CGContextRef gc = CGBitmapContextCreate(gp, 1, 1, 8, 1, gray, kCGImageAlphaNone);
    CGFloat comp[4] = {0.2, 0.6, 0.9, 1};
    CGColorRef col = CGColorCreate(rgb, comp);
    CGContextSetFillColorWithColor(gc, col);
    CGContextFillRect(gc, CGRectMake(0, 0, 1, 1));
    printf("rgb 0.2 0.6 0.9 -> gray %d\n", gp[0]);
    CMProfileRef p = 0;
    CFStringRef d = 0;
    char b[128] = "";
    CFDataRef icc = CGColorSpaceCopyICCProfile(cmyk);
    printf("generic CMYK ICC bytes %ld\n", icc ? (long)CFDataGetLength(icc) : -1L);
    if (icc) {
        CMProfileLocation loc;
        loc.locType = cmBufferBasedProfile;
        loc.u.bufferLoc.buffer = (void *)CFDataGetBytePtr(icc);
        loc.u.bufferLoc.size = (UInt32)CFDataGetLength(icc);
        if (!CMOpenProfile(&p, &loc) && !CMCopyProfileDescriptionString(p, &d) && d)
            CFStringGetCString(d, b, sizeof b, kCFStringEncodingUTF8);
        printf("description '%s'\n", b);
        if (d) CFRelease(d);
        if (p) CMCloseProfile(p);
        CFRelease(icc);
    }
    return 0;
}
