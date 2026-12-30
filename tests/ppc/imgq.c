/* imgq: ImageIO / Quartz 2D with deterministic outputs - draw into an RGBA bitmap context (paths, gradient, text-free),
   encode PNG / TIFF (LZW) / JPEG / GIF / BMP to memory, decode back, checksum pixels; properties; CGPDFContext writes
   a 2-page PDF that CGPDFDocument reads back (page count, media box); CGImage scaling and colour conversion; the
   display's colour space. The PDF render goes through the display profile (DeviceRGB is calibrated in the PDF), so it
   is allowed to differ. gcc -arch ppc -o imgq imgq.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <zlib.h>
#include <stdlib.h>
#define W 96
#define H 64

static unsigned long sum(const unsigned char *p, size_t n) {
    return crc32(0, p, (uInt)n);
}

static CGImageRef draw(void) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(0, W, H, 8, W * 4, cs, kCGImageAlphaPremultipliedLast);
    CGFloat comps[8] = {1, 0, 0, 1, 0, 0, 1, 1}, locs[2] = {0, 1};
    CGGradientRef g = CGGradientCreateWithColorComponents(cs, comps, locs, 2);
    CGImageRef im;
    CGContextDrawLinearGradient(c, g, CGPointMake(0, 0), CGPointMake(W, H), 0);
    CGContextSetRGBFillColor(c, 0, 1, 0, 0.5);
    CGContextFillEllipseInRect(c, CGRectMake(10, 8, 50, 40));
    CGContextSetRGBStrokeColor(c, 1, 1, 1, 1);
    CGContextSetLineWidth(c, 3);
    CGContextMoveToPoint(c, 0, 0);
    CGContextAddCurveToPoint(c, 30, 60, 60, 0, 95, 63);
    CGContextStrokePath(c);
    im = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    return im;
}

static unsigned long pix(CGImageRef im, int *w, int *h) { /* redraw into RGBA8 and crc it */
    static unsigned char buf[W * H * 4 * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c;
    *w = (int)CGImageGetWidth(im);
    *h = (int)CGImageGetHeight(im);
    memset(buf, 0, sizeof buf);
    c = CGBitmapContextCreate(buf, *w, *h, 8, *w * 4, cs, kCGImageAlphaPremultipliedLast);
    CGContextDrawImage(c, CGRectMake(0, 0, *w, *h), im);
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    return sum(buf, (size_t)*w * *h * 4);
}

static void rt(CGImageRef im, CFStringRef type, const char *name, int showbytes) {
    CFMutableDataRef d = CFDataCreateMutable(0, 0);
    CGImageDestinationRef dst = CGImageDestinationCreateWithData(d, type, 1, 0);
    CGImageSourceRef src;
    CGImageRef back;
    int w, h;
    CFDictionaryRef props = 0;
    CGImageDestinationAddImage(dst, im, 0);
    CGImageDestinationFinalize(dst);
    src = CGImageSourceCreateWithData(d, 0);
    back = CGImageSourceCreateImageAtIndex(src, 0, 0);
    props = CGImageSourceCopyPropertiesAtIndex(src, 0, 0);
    {
        unsigned long ps = pix(back, &w, &h);
        CFNumberRef depth = props ? CFDictionaryGetValue(props, kCGImagePropertyDepth) : 0;
        int dp = 0;
        if (depth) CFNumberGetValue(depth, kCFNumberIntType, &dp);
        printf("%s count %ld %dx%d depth %d pixels %08lx", name, (long)CGImageSourceGetCount(src), w, h, dp, ps);
        if (showbytes)
            printf(" bytes %ld crc %08lx", (long)CFDataGetLength(d), sum(CFDataGetBytePtr(d), CFDataGetLength(d)));
        printf("\n");
    }
}

int main(void) {
    CGImageRef im = draw();
    int w, h;
    printf("drawn %08lx\n", pix(im, &w, &h));
    {
        CGColorSpaceRef d = CGDisplayCopyColorSpace(CGMainDisplayID());
        printf("display colorspace %s model %d\n", d ? "yes" : "NULL", d ? (int)CGColorSpaceGetModel(d) : -1);
    }
    rt(im, CFSTR("public.png"), "png", 0);
    rt(im, CFSTR("public.tiff"), "tiff", 0);
    rt(im, CFSTR("public.jpeg"), "jpeg", 1);
    rt(im, CFSTR("com.compuserve.gif"), "gif", 1);
    rt(im, CFSTR("com.microsoft.bmp"), "bmp", 1);
    {
        CGColorSpaceRef g = CGColorSpaceCreateDeviceGray();
        CGImageRef gi = CGImageCreateCopyWithColorSpace(im, g);
        CGContextRef c = CGBitmapContextCreate(0, W / 2, H / 2, 8, W / 2, g, kCGImageAlphaNone);
        unsigned long s;
        CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
        CGContextDrawImage(c, CGRectMake(0, 0, W / 2, H / 2), im);
        s = sum(CGBitmapContextGetData(c), (W / 2) * (H / 2));
        printf("gray half %08lx copyWithColorSpace %s\n", s, gi ? "image" : "NULL");
    }
    {
        CFMutableDataRef d = CFDataCreateMutable(0, 0);
        CGDataConsumerRef dc = CGDataConsumerCreateWithCFData(d);
        CGRect mb = CGRectMake(0, 0, 612, 792);
        CGContextRef pc = CGPDFContextCreate(dc, &mb, 0);
        CGPDFDocumentRef doc;
        CGDataProviderRef dp;
        int i;
        for (i = 0; i < 2; i++) {
            CGContextBeginPage(pc, &mb);
            CGContextDrawImage(pc, CGRectMake(100, 100, W, H), im);
            CGContextSetRGBFillColor(pc, 0, 0, 1, 1);
            CGContextFillRect(pc, CGRectMake(10, 10, 50 + i, 50));
            CGContextEndPage(pc);
        }
        CGPDFContextClose(pc);
        CGContextRelease(pc);
        CGDataConsumerRelease(dc);
        dp = CGDataProviderCreateWithCFData(d);
        doc = CGPDFDocumentCreateWithProvider(dp);
        mb = CGPDFPageGetBoxRect(CGPDFDocumentGetPage(doc, 2), kCGPDFMediaBox);
        printf("pdf pages %ld box %.0fx%.0f header %.5s\n", (long)CGPDFDocumentGetNumberOfPages(doc), mb.size.width,
            mb.size.height, (const char *)CFDataGetBytePtr(d));
        {
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CGContextRef c = CGBitmapContextCreate(0, 61, 79, 8, 61 * 4, cs, kCGImageAlphaPremultipliedLast);
            CGContextSetRGBFillColor(c, 1, 1, 1, 1);
            CGContextFillRect(c, CGRectMake(0, 0, 61, 79));
            CGContextScaleCTM(c, 0.1, 0.1);
            CGContextDrawPDFPage(c, CGPDFDocumentGetPage(doc, 1));
            printf("pdf render %08lx\n", sum(CGBitmapContextGetData(c), 61 * 79 * 4));
            if (getenv("IMGQ_DUMP")) {
                FILE *f = fopen(getenv("IMGQ_DUMP"), "wb");
                fwrite(CGBitmapContextGetData(c), 1, 61 * 79 * 4, f);
                fwrite(CFDataGetBytePtr(d), 1, CFDataGetLength(d), f);
                fclose(f);
            }
        }
    }
    return 0;
}
