/* qlq: QLThumbnailImageCreate for a plain text file and a PDF (both made here) - a thumbnail or none, and whether
   it fits the size asked for. Facts only. */
#include <QuickLook/QuickLook.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

static void one(const char *label, const char *path) {
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageRef im = QLThumbnailImageCreate(NULL, u, CGSizeMake(128, 128), NULL);
    printf("%s: %s", label, im ? "a thumbnail" : "none");
    if (im)
        printf(", fits 128x128 %s",
            CGImageGetWidth(im) <= 128 && CGImageGetHeight(im) <= 128 && CGImageGetWidth(im) > 0 ? "yes" : "no");
    printf("\n");
    if (im) CGImageRelease(im);
    CFRelease(u);
}

int main(void) {
    FILE *f = fopen("/tmp/qlq.txt", "w");
    CGContextRef pc;
    CGRect mb = CGRectMake(0, 0, 612, 792);
    CFURLRef pu;
    int i;
    for (i = 0; i < 40; i++) fprintf(f, "Line %d of a plain text file for Quick Look.\n", i);
    fclose(f);
    pu = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)"/tmp/qlq.pdf", 12, false);
    pc = CGPDFContextCreateWithURL(pu, &mb, NULL);
    CGContextBeginPage(pc, &mb);
    CGContextSetRGBFillColor(pc, 0.2, 0.4, 0.8, 1);
    CGContextFillRect(pc, CGRectMake(100, 100, 400, 500));
    CGContextEndPage(pc);
    CGContextRelease(pc);
    CFRelease(pu);
    one("text file", "/tmp/qlq.txt");
    one("PDF", "/tmp/qlq.pdf");
    return 0;
}
