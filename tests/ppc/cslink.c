/* cslink: ColorSync links through the profiles a PowerPC app meets at launch - sRGB (its 12-byte 'tech' tag makes
   10.6's CMMTechnologyTag throw a C++ exception inside ColorSync, which ColorSync catches) to Generic RGB, both
   directly (ColorSyncProfileCreateLink) and as CoreGraphics does it (an sRGB image drawn into a Generic RGB
   context). On 10.6 every step returns; under a translator that loses the exception the process ends. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(void) {
    CFURLRef su = CFURLCreateWithFileSystemPath(
        0, CFSTR("/System/Library/ColorSync/Profiles/sRGB Profile.icc"), kCFURLPOSIXPathStyle, false);
    CFURLRef gu = CFURLCreateWithFileSystemPath(
        0, CFSTR("/System/Library/ColorSync/Profiles/Generic RGB Profile.icc"), kCFURLPOSIXPathStyle, false);
    ColorSyncProfileRef s = ColorSyncProfileCreateWithURL(su, 0), g = ColorSyncProfileCreateWithURL(gu, 0);
    printf("profiles: sRGB %s, Generic RGB %s\n", s ? "ok" : "none", g ? "ok" : "none");
    {
        CFDataRef t = s ? ColorSyncProfileCopyTag(s, CFSTR("tech")) : 0;
        printf("sRGB tech tag: %ld bytes\n", t ? (long)CFDataGetLength(t) : -1L);
        if (t) CFRelease(t);
    }
    if (s && g) {
        const void *k[] = {kColorSyncProfile, kColorSyncRenderingIntent, kColorSyncTransformTag};
        const void *v1[] = {s, kColorSyncRenderingIntentPerceptual, kColorSyncTransformDeviceToPCS};
        const void *v2[] = {g, kColorSyncRenderingIntentPerceptual, kColorSyncTransformPCSToDevice};
        CFDictionaryRef d1 =
            CFDictionaryCreate(0, k, v1, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionaryRef d2 =
            CFDictionaryCreate(0, k, v2, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *seq[] = {d1, d2};
        CFArrayRef a = CFArrayCreate(0, seq, 2, &kCFTypeArrayCallBacks);
        ColorSyncProfileRef l = ColorSyncProfileCreateLink(a, 0);
        printf("ColorSyncProfileCreateLink: %s\n", l ? "a link" : "none");
        if (l) CFRelease(l);
        CFRelease(a);
        CFRelease(d1);
        CFRelease(d2);
    }
    { /* as CoreGraphics: an sRGB image drawn into a Generic RGB context */
        CGColorSpaceRef scs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB),
                        gcs = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
        unsigned char src[4 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255}, dst[4 * 4];
        CGDataProviderRef dp = CGDataProviderCreateWithData(0, src, sizeof src, 0);
        CGImageRef im =
            CGImageCreate(2, 2, 8, 32, 8, scs, kCGImageAlphaNoneSkipLast, dp, 0, false, kCGRenderingIntentDefault);
        CGContextRef c = CGBitmapContextCreate(dst, 2, 2, 8, 8, gcs, kCGImageAlphaNoneSkipLast);
        CGContextDrawImage(c, CGRectMake(0, 0, 2, 2), im);
        printf("drawn: first pixel red %s\n", dst[8] > 200 && dst[9] < 80 ? "yes" : "no");
        CGContextRelease(c);
        CGImageRelease(im);
        CGDataProviderRelease(dp);
        CGColorSpaceRelease(scs);
        CGColorSpaceRelease(gcs);
    }
    printf("end\n");
    return 0;
}
