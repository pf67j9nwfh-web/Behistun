/* misc3q: code signing of the running program (SecCodeCopySelf, SecCodeCheckValidity - this
   probe is unsigned); CoreText framesetting (three paragraphs in a wide frame: three lines, the visible range);
   NSPDFImageRep of a PDF drawn by the probe (pages, bounds); SMLoginItemSetEnabled for a helper that does not
   exist (refused - nothing is added to the login items).
   gcc -arch ppc -O1 -o misc3q misc3q.m -framework Cocoa -framework Security -framework ApplicationServices -framework
   ServiceManagement */
#import <Cocoa/Cocoa.h>
#import <Security/Security.h>
#import <Security/SecCode.h>
#import <ApplicationServices/ApplicationServices.h>
#import <ServiceManagement/ServiceManagement.h>
#include <stdio.h>

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    {
        SecCodeRef self = NULL;
        OSStatus e = SecCodeCopySelf(kSecCSDefaultFlags, &self), v = 0;
        if (!e) v = SecCodeCheckValidity(self, kSecCSDefaultFlags, NULL);
        printf("SecCodeCopySelf %d, validity %s\n", (int)e,
            e                       ? "-"
            : v == errSecCSUnsigned ? "unsigned"
            : v == 0                ? "valid"
                                    : "other error");
        if (v && v != errSecCSUnsigned) printf("  (validity %d)\n", (int)v);
        if (self) CFRelease(self);
    }
    {
        CFStringRef s = CFSTR("First paragraph.\nSecond one.\nThird.");
        CTFontRef f = CTFontCreateWithName(CFSTR("Helvetica"), 12, NULL);
        CFDictionaryRef at = CFDictionaryCreate(NULL, (const void **)&kCTFontAttributeName, (const void **)&f, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFAttributedStringRef as = CFAttributedStringCreate(NULL, s, at);
        CTFramesetterRef fs = CTFramesetterCreateWithAttributedString(as);
        CGMutablePathRef path = CGPathCreateMutable();
        CGPathAddRect(path, NULL, CGRectMake(0, 0, 600, 200));
        CTFrameRef fr = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), path, NULL);
        CFRange vis = CTFrameGetVisibleStringRange(fr);
        printf("CTFramesetter: lines %ld, visible %ld of %ld\n", (long)CFArrayGetCount(CTFrameGetLines(fr)),
            (long)vis.length, (long)CFStringGetLength(s));
        {
            CGPathRef small = CGPathCreateWithRect(CGRectMake(0, 0, 600, 20), NULL);
            CTFrameRef f2 = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), small, NULL);
            printf("CTFramesetter: a one-line frame shows %ld characters\n",
                (long)CTFrameGetVisibleStringRange(f2).length);
            CFRelease(f2);
            CGPathRelease(small);
        }
        CFRelease(fr);
        CGPathRelease(path);
        CFRelease(fs);
        CFRelease(as);
        CFRelease(at);
        CFRelease(f);
    }
    {
        NSMutableData *d = [NSMutableData data];
        CGDataConsumerRef c = CGDataConsumerCreateWithCFData((CFMutableDataRef)d);
        CGRect mb = CGRectMake(0, 0, 200, 100);
        CGContextRef pc = CGPDFContextCreate(c, &mb, NULL);
        int i;
        for (i = 0; i < 2; i++) {
            CGContextBeginPage(pc, &mb);
            CGContextSetRGBFillColor(pc, 1, 0, 0, 1);
            CGContextFillRect(pc, CGRectMake(10, 10, 50, 50));
            CGContextEndPage(pc);
        }
        CGContextRelease(pc);
        CGDataConsumerRelease(c);
        NSPDFImageRep *r = [NSPDFImageRep imageRepWithData:d];
        printf("NSPDFImageRep: %s, pages %ld, bounds %.0f x %.0f\n", r ? "yes" : "no", (long)[r pageCount],
            NSWidth([r bounds]), NSHeight([r bounds]));
        NSImage *im = [[[NSImage alloc] initWithData:d] autorelease];
        NSBitmapImageRep *bm = im ? [NSBitmapImageRep imageRepWithData:[im TIFFRepresentation]] : nil;
        NSColor *px = [[bm colorAtX:30 y:100 - 30] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        printf("drawn into a bitmap: %s, pixel inside the square red %d\n", bm ? "yes" : "no",
            px && [px redComponent] > 0.9 && [px greenComponent] < 0.1);
    }
    printf("SMLoginItemSetEnabled for a missing helper: %d\n",
        (int)SMLoginItemSetEnabled(CFSTR("com.behistun.no.such.helper"), true));
    printf("done\n");
    [p release];
    return 0;
}
