// colq: color management with device-independent spaces: ColorSync profiles (CMGetSystemProfile, profile
// header, CMGetProfileDescriptions), CGColorSpace by name (components, model, ICC data), CGColorConverter-free
// conversions through a bitmap context (generic RGB -> generic gray, sRGB -> generic RGB), NSColor conversions
// between calibrated, generic and named spaces, NSColorSpace, NSColorList. Facts only.
#import <Cocoa/Cocoa.h>
#include <ApplicationServices/ApplicationServices.h>

static void draw1(CGColorSpaceRef dst, CGColorSpaceRef src, const CGFloat *comp, const char *what) {
    size_t n = CGColorSpaceGetNumberOfComponents(dst);
    unsigned char px[8] = {0};
    CGContextRef c = CGBitmapContextCreate(
        px, 1, 1, 8, n == 1 ? 1 : 4, dst, n == 1 ? kCGImageAlphaNone : kCGImageAlphaPremultipliedLast);
    CGColorRef col = CGColorCreate(src, comp);
    CGContextSetFillColorWithColor(c, col);
    CGContextFillRect(c, CGRectMake(0, 0, 1, 1));
    if (n == 1)
        printf("%s -> %d\n", what, px[0]);
    else
        printf("%s -> %d %d %d %d\n", what, px[0], px[1], px[2], px[3]);
    CGColorRelease(col);
    CGContextRelease(c);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    CMProfileRef sys = 0;
    CMError e = CMGetSystemProfile(&sys);
    printf("CMGetSystemProfile %ld %d\n", (long)e, sys != 0);
    if (sys) {
        CM2Header h;
        memset(&h, 0, sizeof h);
        e = CMGetProfileHeader(sys, (CMAppleProfileHeader *)&h);
        printf("header %ld class '%.4s' space '%.4s' pcs '%.4s'\n", (long)e,
            (char *)&(OSType){CFSwapInt32HostToBig(h.profileClass)},
            (char *)&(OSType){CFSwapInt32HostToBig(h.dataColorSpace)},
            (char *)&(OSType){CFSwapInt32HostToBig(h.profileConnectionSpace)});
        CFStringRef d = 0;
        e = CMCopyProfileDescriptionString(sys, &d);
        printf("description %ld %d\n", (long)e, d && CFStringGetLength(d) > 0);
        if (d) CFRelease(d);
        CMCloseProfile(sys);
    }
    CFStringRef names[] = {kCGColorSpaceGenericRGB, kCGColorSpaceGenericGray, kCGColorSpaceGenericCMYK,
        kCGColorSpaceSRGB, kCGColorSpaceGenericRGBLinear, kCGColorSpaceAdobeRGB1998};
    int i;
    for (i = 0; i < 6; i++) {
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(names[i]);
        CFDataRef icc = cs ? CGColorSpaceCopyICCProfile(cs) : 0;
        printf("%s: %d comps %d model %d icc %d\n", [(NSString *)names[i] UTF8String], cs != 0,
            cs ? (int)CGColorSpaceGetNumberOfComponents(cs) : -1, cs ? (int)CGColorSpaceGetModel(cs) : -1,
            icc && CFDataGetLength(icc) > 128);
        if (icc) CFRelease(icc);
        CGColorSpaceRelease(cs);
    }
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB),
                    gray = CGColorSpaceCreateWithName(kCGColorSpaceGenericGray);
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGFloat red[] = {1, 0, 0, 1}, mid[] = {0.5, 0.5, 0.5, 1}, white[] = {1, 1, 1, 1}, g50[] = {0.5, 1};
    draw1(rgb, rgb, red, "generic red in generic RGB");
    draw1(gray, rgb, white, "generic white in gray");
    draw1(gray, rgb, mid, "generic mid in gray");
    draw1(rgb, gray, g50, "gray 0.5 in generic RGB");
    draw1(rgb, srgb, red, "sRGB red in generic RGB");
    draw1(srgb, rgb, mid, "generic mid in sRGB");

    NSColor *c = [NSColor colorWithCalibratedRed:1 green:0.5 blue:0 alpha:1];
    NSColor *g = [c colorUsingColorSpaceName:NSCalibratedWhiteColorSpace];
    printf("calibrated orange as white %.3f\n", [g whiteComponent]);
    NSColor *cm = [c colorUsingColorSpace:[NSColorSpace genericCMYKColorSpace]];
    printf("as generic CMYK %d comps %ld\n", cm != nil, (long)[cm numberOfComponents]);
    NSColor *named = [[NSColor redColor] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
    printf("redColor calibrated %.2f %.2f %.2f\n", [named redComponent], [named greenComponent], [named blueComponent]);
    printf("NSColorSpace generic RGB model %d comps %ld name %d\n",
        (int)[[NSColorSpace genericRGBColorSpace] colorSpaceModel],
        (long)[[NSColorSpace genericRGBColorSpace] numberOfColorComponents],
        [[NSColorSpace genericRGBColorSpace] localizedName] != nil);
    NSColorSpace *fromICC =
        [[NSColorSpace alloc] initWithICCProfileData:[[NSColorSpace sRGBColorSpace] ICCProfileData]];
    printf("NSColorSpace from sRGB ICC %d model %d\n", fromICC != nil, (int)[fromICC colorSpaceModel]);
    NSColorList *apple = [NSColorList colorListNamed:@"Apple"];
    printf("Apple color list %d keys %lu\n", apple != nil, (unsigned long)[[apple allKeys] count]);
    NSColorList *mine = [[NSColorList alloc] initWithName:@"colq"];
    [mine setColor:c forKey:@"orange"];
    printf("own list %lu orange red %.2f\n", (unsigned long)[[mine allKeys] count],
        [[mine colorWithKey:@"orange"] redComponent]);
    NSColor *pat = [NSColor colorWithPatternImage:[[[NSImage alloc] initWithSize:NSMakeSize(2, 2)] autorelease]];
    printf("pattern color space %s\n", [[pat colorSpaceName] UTF8String]);
    [pool release];
    return 0;
}
