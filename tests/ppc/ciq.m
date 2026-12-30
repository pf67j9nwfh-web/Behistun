/* ciq: Core Image - filters listed by category, a generated checkerboard blurred, colour-controlled and
   cropped, rendered by the software renderer and by the default (GPU) one into a bitmap; checksums and a
   sampled pixel. Unmanaged (no colour spaces) so the screen's profile does not enter; the managed line does. gcc -arch
   ppc -o ciq ciq.m -framework Cocoa -framework QuartzCore -lz */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <zlib.h>

static void render(const char *name, NSDictionary *opts, CIImage *img) {
    unsigned char *buf = calloc(64 * 64, 4);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef bc = CGBitmapContextCreate(buf, 64, 64, 8, 64 * 4, cs, kCGImageAlphaPremultipliedLast);
    CIContext *ctx = [CIContext contextWithCGContext:bc options:opts];
    [ctx drawImage:img inRect:CGRectMake(0, 0, 64, 64) fromRect:CGRectMake(0, 0, 64, 64)];
    CGContextFlush(bc);
    printf("%s crc %08lx pixel(32,32) %d %d %d\n", name, crc32(0, buf, 64 * 64 * 4), buf[(32 * 64 + 32) * 4],
        buf[(32 * 64 + 32) * 4 + 1], buf[(32 * 64 + 32) * 4 + 2]);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    CIFilter *cb, *bl, *cc;
    CIImage *out;
    printf("blur filters %lu generators %s\n", (unsigned long)[[CIFilter filterNamesInCategory:kCICategoryBlur] count],
        [[CIFilter filterNamesInCategory:kCICategoryGenerator] count] > 3 ? "several" : "few");
    cb = [CIFilter filterWithName:@"CICheckerboardGenerator"];
    [cb setDefaults];
    [cb setValue:[NSNumber numberWithFloat:8] forKey:@"inputWidth"];
    [cb setValue:[CIColor colorWithRed:1 green:0 blue:0] forKey:@"inputColor0"];
    [cb setValue:[CIColor colorWithRed:0 green:0 blue:1] forKey:@"inputColor1"];
    bl = [CIFilter filterWithName:@"CIGaussianBlur"];
    [bl setValue:[cb valueForKey:@"outputImage"] forKey:@"inputImage"];
    [bl setValue:[NSNumber numberWithFloat:2] forKey:@"inputRadius"];
    cc = [CIFilter filterWithName:@"CIColorControls"];
    [cc setDefaults];
    [cc setValue:[bl valueForKey:@"outputImage"] forKey:@"inputImage"];
    [cc setValue:[NSNumber numberWithFloat:0.5] forKey:@"inputSaturation"];
    out = [[cc valueForKey:@"outputImage"] imageByCroppingToRect:CGRectMake(0, 0, 64, 64)];
    printf("extent %.0f %.0f %.0f %.0f\n", [out extent].origin.x, [out extent].origin.y, [out extent].size.width,
        [out extent].size.height);
    render("software",
        [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithBool:YES], kCIContextUseSoftwareRenderer,
            [NSNull null], kCIContextWorkingColorSpace, [NSNull null], kCIContextOutputColorSpace, nil],
        out);
    render("default",
        [NSDictionary dictionaryWithObjectsAndKeys:[NSNull null], kCIContextWorkingColorSpace, [NSNull null],
            kCIContextOutputColorSpace, nil],
        out);
    render("managed (display profile)",
        [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES] forKey:kCIContextUseSoftwareRenderer], out);
    [pool release];
    return 0;
}
