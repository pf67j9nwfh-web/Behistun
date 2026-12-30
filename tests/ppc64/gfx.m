/* Graphics, media, text and URLs: prints checksums and results, to be compared between systems (same.sh). */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <Accelerate/Accelerate.h>
#import <AudioToolbox/AudioToolbox.h>
#include <CommonCrypto/CommonDigest.h>
#define P(...)                                                                \
    do {                                                                      \
        printf("%s\n", [[NSString stringWithFormat:__VA_ARGS__] UTF8String]); \
        fflush(stdout);                                                       \
    } while (0)
#define T(name)                     \
    }                               \
    @catch (id e) {                 \
        P(@"%s EXC %@", nm, e);     \
    }                               \
    [pool release];                 \
    pool = [NSAutoreleasePool new]; \
    nm = name;                      \
    @try {
static NSString *md(const void *p, size_t n) {
    unsigned char h[16];
    char s[33];
    int i;
    CC_MD5(p, n, h);
    for (i = 0; i < 16; i++) sprintf(s + 2 * i, "%02x", h[i]);
    s[12] = 0;
    return [NSString stringWithUTF8String:s];
}

static CGContextRef bm(int w, int h) {
    CGColorSpaceRef s = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(calloc(w * 4, h), w, h, 8, w * 4, s, kCGImageAlphaPremultipliedFirst);
    CGContextClearRect(c, CGRectMake(0, 0, w, h));
    return c;
}

static NSString *sum(CGContextRef c) {
    unsigned char *p = CGBitmapContextGetData(c);
    size_t n = CGBitmapContextGetBytesPerRow(c) * CGBitmapContextGetHeight(c), i;
    double a = 0;
    for (i = 0; i < n; i++) a += p[i];
    return [NSString stringWithFormat:@"%.2f", a / n];
}

static void fn(void *i, const CGFloat *in, CGFloat *o) {
    o[0] = in[0];
    o[1] = 1 - in[0];
    o[2] = .5;
    o[3] = 1;
}

static void pat(void *i, CGContextRef c) {
    CGContextFillRect(c, CGRectMake(0, 0, 3, 3));
}

static OSStatus in(AudioConverterRef a, UInt32 *n, AudioBufferList *b, AudioStreamPacketDescription **d, void *x) {
    static short s[4096];
    static int t;
    int i;
    if (*n > 4096) *n = 4096;
    for (i = 0; i < *n; i++, t++) s[i] = 10000 * sin(t * .05);
    b->mBuffers[0].mData = s;
    b->mBuffers[0].mDataByteSize = *n * 2;
    return 0;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    const char *nm = "";
    @try {
        T("cg") CGContextRef c = bm(200, 200);
        CGContextSetRGBFillColor(c, 1, .5, 0, .8);
        CGContextFillEllipseInRect(c, CGRectMake(20, 20, 100, 60));
        CGContextSetShadow(c, CGSizeMake(4, -4), 5);
        CGContextRotateCTM(c, .3);
        CGContextSetLineWidth(c, 7.5);
        CGFloat ds[2] = {9, 4};
        CGContextSetLineDash(c, 1, ds, 2);
        CGContextStrokeRect(c, CGRectMake(60, 10, 100, 80));
        P(@"cg %@", sum(c));
        CGFunctionCallbacks cb = {0, fn, 0};
        CGFloat d[2] = {0, 1}, r[8] = {0, 1, 0, 1, 0, 1, 0, 1};
        CGShadingRef s = CGShadingCreateRadial(CGColorSpaceCreateDeviceRGB(), CGPointMake(100, 100), 5,
            CGPointMake(100, 100), 90, CGFunctionCreate(0, 1, d, 4, r, &cb), 0, 1);
        c = bm(200, 200);
        CGContextDrawShading(c, s);
        P(@"shading %@", sum(c));
        CGPatternCallbacks pc = {0, pat, 0};
        CGColorSpaceRef ps = CGColorSpaceCreatePattern(0);
        CGPatternRef pt = CGPatternCreate(
            0, CGRectMake(0, 0, 3, 3), CGAffineTransformIdentity, 6, 6, kCGPatternTilingConstantSpacing, true, &pc);
        CGFloat al = 1;
        c = bm(120, 120);
        CGContextSetFillColorSpace(c, ps);
        CGContextSetFillPattern(c, pt, &al);
        CGContextFillRect(c, CGRectMake(0, 0, 120, 120));
        P(@"pattern %@", sum(c));
        CGContextSetBlendMode(c, kCGBlendModeDifference);
        CGContextSetRGBFillColor(c, .2, .4, .6, 1);
        CGContextFillRect(c, CGRectMake(0, 0, 60, 120));
        P(@"blend %@", sum(c));
        T("pdf") NSMutableData *m = [NSMutableData data];
        CGRect r = CGRectMake(0, 0, 300, 200);
        CGContextRef p = CGPDFContextCreate(CGDataConsumerCreateWithCFData((CFMutableDataRef)m), &r, 0);
        int i;
        for (i = 0; i < 3; i++) {
            CGContextBeginPage(p, &r);
            CGContextSelectFont(p, "Helvetica", 24, kCGEncodingMacRoman);
            CGContextShowTextAtPoint(p, 20, 50 + i * 20, "Hello PDF", 9);
            CGContextFillRect(p, CGRectMake(10, 10, 50 * (i + 1), 20));
            CGContextEndPage(p);
        }
        CGPDFContextClose(p);
        CGPDFDocumentRef doc = CGPDFDocumentCreateWithProvider(CGDataProviderCreateWithCFData((CFDataRef)m));
        CGContextRef c = bm(300, 200);
        CGContextDrawPDFPage(c, CGPDFDocumentGetPage(doc, 3));
        P(@"pdf %d pages %@", (int)CGPDFDocumentGetNumberOfPages(doc), sum(c));
        T("imageio") CGContextRef c = bm(64, 48);
        CGContextSetRGBFillColor(c, .1, .6, .9, 1);
        CGContextFillRect(c, CGRectMake(8, 8, 30, 30));
        CGImageRef im = CGBitmapContextCreateImage(c);
        NSString *t;
        NSEnumerator *e = [[NSArray arrayWithObjects:@"public.png", @"public.jpeg", @"public.tiff",
            @"com.compuserve.gif", @"com.microsoft.bmp", @"public.jpeg-2000", @"com.adobe.photoshop-image",
            @"com.apple.pict", nil] objectEnumerator];
        while ((t = [e nextObject])) {
            NSMutableData *m = [NSMutableData data];
            CGImageDestinationRef d = CGImageDestinationCreateWithData((CFMutableDataRef)m, (CFStringRef)t, 1, 0);
            if (!d) {
                P(@"%@ no writer", t);
                continue;
            }
            CGImageDestinationAddImage(d, im,
                (CFDictionaryRef)[NSDictionary dictionaryWithObject:[NSNumber numberWithInt:6]
                                                             forKey:(id)kCGImagePropertyOrientation]);
            BOOL ok = CGImageDestinationFinalize(d);
            CGImageSourceRef s = CGImageSourceCreateWithData((CFDataRef)m, 0);
            CGImageRef j = CGImageSourceCreateImageAtIndex(s, 0, 0);
            CGContextRef k = bm(64, 48);
            if (j) CGContextDrawImage(k, CGRectMake(0, 0, 64, 48), j);
            P(@"%@ %d %@ %dx%d %@", t, ok, CGImageSourceGetType(s), j ? (int)CGImageGetWidth(j) : 0,
                j ? (int)CGImageGetHeight(j) : 0, sum(k));
        }
        T("ci")
        CIImage *i =
            [[CIImage imageWithColor:[CIColor colorWithRed:.8 green:.3
                                                      blue:.1]] imageByCroppingToRect:CGRectMake(0, 0, 60, 60)];
        CIFilter *f = [CIFilter filterWithName:@"CIGaussianBlur"];
        [f setDefaults];
        [f setValue:i forKey:@"inputImage"];
        [f setValue:[NSNumber numberWithFloat:4] forKey:@"inputRadius"];
        CGContextRef c = bm(100, 100);
        CIContext *x =
            [CIContext contextWithCGContext:c
                                    options:[NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                                        forKey:kCIContextUseSoftwareRenderer]];
        [x drawImage:[f valueForKey:@"outputImage"]
             atPoint:CGPointMake(20, 20)
            fromRect:CGRectMake(-20, -20, 100, 100)];
        P(@"ci %d %@", (int)[[CIFilter filterNamesInCategory:kCICategoryBlur] count] > 3, sum(c));
        T("ct")
        NSAttributedString *a = [[[NSAttributedString alloc]
            initWithString:@"Core Text \u0645\u0631\u062d\u0628\u0627 \u65e5\u672c fi"
                attributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Times New Roman" size:18]
                                                       forKey:NSFontAttributeName]] autorelease];
        CTLineRef l = CTLineCreateWithAttributedString((CFAttributedStringRef)a);
        CGFloat as, de, le;
        double w = CTLineGetTypographicBounds(l, &as, &de, &le);
        P(@"ct %.3f %.3f %.3f glyphs %d runs %d hit %d", w, as, de, (int)CTLineGetGlyphCount(l),
            (int)[(NSArray *)CTLineGetGlyphRuns(l) count], (int)CTLineGetStringIndexForPosition(l, CGPointMake(50, 0)));
        CGContextRef c = bm(300, 40);
        CGContextSetTextPosition(c, 5, 10);
        CTLineDraw(l, c);
        P(@"ctdraw %d", [sum(c) floatValue] > 1);
        NSLayoutManager *lm = [[NSLayoutManager new] autorelease];
        NSTextStorage *ts = [[[NSTextStorage alloc]
            initWithString:@"one two three four five six seven"
                attributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Helvetica" size:12]
                                                       forKey:NSFontAttributeName]] autorelease];
        NSTextContainer *tc = [[[NSTextContainer alloc] initWithContainerSize:NSMakeSize(60, 1e6)] autorelease];
        [lm addTextContainer:tc];
        [ts addLayoutManager:lm];
        [lm glyphRangeForTextContainer:tc];
        P(@"layout %@", NSStringFromRect([lm usedRectForTextContainer:tc]));
        T("nsimage")
        NSBitmapImageRep *b = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:0
                                                                       pixelsWide:50
                                                                       pixelsHigh:50
                                                                    bitsPerSample:8
                                                                  samplesPerPixel:4
                                                                         hasAlpha:YES
                                                                         isPlanar:NO
                                                                   colorSpaceName:NSCalibratedRGBColorSpace
                                                                      bytesPerRow:200
                                                                     bitsPerPixel:32] autorelease];
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:b]];
        [[NSColor redColor] set];
        NSRectFill(NSMakeRect(5, 5, 20, 20));
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(20, 20, 25, 25)] fill];
        [[[[NSGradient alloc] initWithStartingColor:[NSColor blueColor] endingColor:[NSColor whiteColor]] autorelease]
            drawInRect:NSMakeRect(0, 40, 50, 10)
                 angle:0];
        [NSGraphicsContext restoreGraphicsState];
        NSColor *k = [b colorAtX:10 y:40];
        P(@"rep %.2f %.2f png %d hsb %.3f", [k redComponent], [k greenComponent],
            (int)[[b representationUsingType:NSPNGFileType properties:nil] length] > 100,
            [[NSColor colorWithCalibratedRed:.2 green:.4 blue:.6 alpha:1] hueComponent]);
        T("rtf")
        NSMutableAttributedString *a = [[[NSMutableAttributedString alloc]
                  initWithHTML:[@"<h1>T\u00ef</h1><p>a <b>b</b> <a href='http://x.y/'>l</a></p>"
                                   dataUsingEncoding:NSUTF16StringEncoding]
            documentAttributes:0] autorelease];
        NSData *r = [a RTFFromRange:NSMakeRange(0, [a length]) documentAttributes:nil];
        NSAttributedString *b = [[[NSAttributedString alloc] initWithRTF:r documentAttributes:0] autorelease];
        P(@"rtf %d %@ %d", (int)[a length], [[b string] stringByReplacingOccurrencesOfString:@"\n" withString:@"|"],
            [b attribute:NSLinkAttributeName atIndex:[b length] - 2 effectiveRange:0] != nil);
        NSData *w = [a docFormatFromRange:NSMakeRange(0, [a length]) documentAttributes:nil];
        P(@"doc %d", (int)[[[[NSAttributedString alloc] initWithDocFormat:w documentAttributes:0] autorelease] length]);
        T("accel") float x[64], y[64], z[64];
        double A[9] = {2, 1, 0, 1, 3, 1, 0, 1, 4}, B[3] = {1, 2, 3};
        __CLPK_integer n = 3, nr = 1, ip[3], inf;
        int i;
        for (i = 0; i < 64; i++) {
            x[i] = sin(i * .5);
            y[i] = i;
        }
        vDSP_vmul(x, 1, y, 1, z, 1, 64);
        float s;
        vDSP_sve(z, 1, &s, 64);
        dgesv_(&n, &nr, A, &n, ip, B, &n, &inf);
        P(@"vdsp %.3f blas %.3f lapack %.5f %.5f %.5f %d", s, cblas_sdot(64, x, 1, y, 1), B[0], B[1], B[2], (int)inf);
        FFTSetup f = vDSP_create_fftsetup(6, 0);
        float re[32], im[32];
        DSPSplitComplex sc = {re, im};
        vDSP_ctoz((DSPComplex *)x, 2, &sc, 1, 32);
        vDSP_fft_zrip(f, &sc, 1, 6, 1);
        P(@"fft %.3f %.3f %.3f", re[0], re[5], im[5]);
        unsigned char src[400], dst[100];
        for (i = 0; i < 400; i++) src[i] = i;
        vImage_Buffer v1 = {src, 10, 10, 40}, v2 = {dst, 5, 5, 20};
        P(@"vimage %d %@", (int)vImageScale_ARGB8888(&v1, &v2, 0, 0), md(dst, 100));
        T("audio")
        AudioStreamBasicDescription a = {44100, 'lpcm',
                                        kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsBigEndian |
                                            kAudioFormatFlagIsPacked,
                                        2, 1, 2, 1, 16},
                                    b = {22050, 'lpcm',
                                        kAudioFormatFlagIsFloat | kAudioFormatFlagIsBigEndian |
                                            kAudioFormatFlagIsPacked,
                                        4, 1, 4, 1, 32},
                                    q = {44100, 'ima4', 0, 34, 64, 0, 1, 0}, aac = {44100, 'aac ', 0, 0, 1024, 0, 1, 0};
        AudioConverterRef cv;
        float o[2048];
        AudioBufferList l = {1, {{1, sizeof o, o}}};
        UInt32 n = 2048;
        OSStatus e = AudioConverterNew(&a, &b, &cv), e2 = AudioConverterFillComplexBuffer(cv, in, 0, &n, &l, 0);
        double r = 0;
        int i;
        for (i = 500; i < n; i++) r += o[i] * o[i];
        P(@"resample %d %d %d rms %.3f", (int)e, (int)e2, (int)n, sqrt(r / (n - 500)));
        NSString *f = [NSString stringWithFormat:@"/tmp/gfx.%d.m4a", getpid()];
        ExtAudioFileRef x;
        e = ExtAudioFileCreateWithURL((CFURLRef)[NSURL fileURLWithPath:f], 'm4af', &aac, 0, 1, &x);
        e2 = ExtAudioFileSetProperty(x, 'cfmt', sizeof a, &a);
        short s[4096];
        int k;
        OSStatus e3 = 0;
        for (k = 0; k < 10; k++) {
            for (i = 0; i < 4096; i++) s[i] = 9000 * sin((k * 4096 + i) * .05);
            AudioBufferList w = {1, {{1, sizeof s, s}}};
            e3 |= ExtAudioFileWrite(x, 4096, &w);
        }
        ExtAudioFileDispose(x);
        ExtAudioFileOpenURL((CFURLRef)[NSURL fileURLWithPath:f], &x);
        ExtAudioFileSetProperty(x, 'cfmt', sizeof a, &a);
        SInt64 tot = 0;
        r = 0;
        for (;;) {
            AudioBufferList w = {1, {{1, sizeof s, s}}};
            n = 4096;
            if (ExtAudioFileRead(x, &n, &w) || !n) break;
            tot += n;
            for (i = 0; i < n; i++) r += (double)s[i] * s[i];
        }
        P(@"aac %d %d %d frames %lld rms %.0f", (int)e, (int)e2, (int)e3, tot, tot ? sqrt(r / tot) / 100 : 0);
        unlink([f UTF8String]);
        T("url") NSString *s = [NSString stringWithFormat:@"/tmp/gfx.%d", getpid()];
        [@"file" writeToFile:s atomically:NO encoding:4 error:0];
        NSURLResponse *r = nil;
        NSError *e = nil;
        NSData *d = [NSURLConnection sendSynchronousRequest:[NSURLRequest requestWithURL:[NSURL fileURLWithPath:s]]
                                          returningResponse:&r
                                                      error:&e];
        P(@"url %d %@", (int)[d length], e);
        unlink([s UTF8String]);
        NSMutableURLRequest *q =
            [NSMutableURLRequest requestWithURL:[NSURL URLWithString:@"https://www.apple.com/robots.txt"]];
        [q setValue:@"gzip" forHTTPHeaderField:@"Accept-Encoding"];
        d = [NSURLConnection sendSynchronousRequest:q returningResponse:&r error:&e];
        P(@"https %d %d", (int)[(NSHTTPURLResponse *)r statusCode], (int)[d length] > 100);
        NSHTTPCookie *c = [NSHTTPCookie
            cookieWithProperties:[NSDictionary dictionaryWithObjectsAndKeys:@"n", NSHTTPCookieName, @"v",
                                     NSHTTPCookieValue, @"x.y", NSHTTPCookieDomain, @"/", NSHTTPCookiePath, nil]];
        P(@"cookie %@",
            [[NSHTTPCookie requestHeaderFieldsWithCookies:[NSArray arrayWithObject:c]] objectForKey:@"Cookie"]);
        T("anim") CABasicAnimation *a = [CABasicAnimation animationWithKeyPath:@"opacity"];
        [a setDuration:2];
        CALayer *l = [CALayer layer];
        [l setFrame:CGRectMake(1, 2, 30, 40)];
        [l setAffineTransform:CGAffineTransformMakeRotation(1)];
        CATransform3D t = CATransform3DRotate(CATransform3DMakeScale(2, 2, 2), .5, 0, 0, 1);
        P(@"ca %@ %.4f %g", NSStringFromRect(NSRectFromCGRect([l bounds])), t.m12, [a duration]);
        T("end") P(@"end");
    } @catch (id e) { P(@"%s EXC %@", nm, e); }
    return 0;
}
