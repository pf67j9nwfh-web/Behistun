/* qlthumb FILE: QuickLook's thumbnail of FILE in icon mode (what an Open window's preview column shows), its
   alpha info and the corner pixel drawn over white. Build: gcc -arch ppc -o qlthumb qlthumb.m -framework Cocoa
   -framework QuickLook */
#import <Cocoa/Cocoa.h>
#import <QuickLook/QuickLook.h>
#include <stdio.h>

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSURL *u = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argc > 1 ? argv[1] : "/etc/hosts"]];
    NSDictionary *o = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                  forKey:(NSString *)kQLThumbnailOptionIconModeKey];
    CGImageRef im = QLThumbnailImageCreate(kCFAllocatorDefault, (CFURLRef)u, CGSizeMake(256, 256), (CFDictionaryRef)o);
    unsigned char px[64 * 64 * 4];
    CGContextRef c;
    CGColorSpaceRef cs;
    if (!im) {
        printf("no thumbnail\n");
        return 0;
    }
    printf("thumbnail %zux%zu, alpha info %d, bits/pixel %zu\n", CGImageGetWidth(im), CGImageGetHeight(im),
        (int)CGImageGetAlphaInfo(im), CGImageGetBitsPerPixel(im));
    cs = CGColorSpaceCreateDeviceRGB();
    c = CGBitmapContextCreate(px, 64, 64, 8, 256, cs, kCGImageAlphaPremultipliedLast);
    CGContextSetRGBFillColor(c, 1, 1, 1, 1);
    CGContextFillRect(c, CGRectMake(0, 0, 64, 64));
    CGContextDrawImage(c, CGRectMake(0, 0, 64, 64), im);
    printf("over white: corner %02x%02x%02x%02x centre %02x%02x%02x%02x\n", px[0], px[1], px[2], px[3],
        px[(32 * 64 + 32) * 4], px[(32 * 64 + 32) * 4 + 1], px[(32 * 64 + 32) * 4 + 2], px[(32 * 64 + 32) * 4 + 3]);
    [pool release];
    return 0;
}
