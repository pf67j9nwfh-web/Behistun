/* ifq [dir]: image formats - for imgfmt/sample.{png,jpg,heic,avif}: ImageIO (CGImageSource: type, count,
   image size), NSImage (file and data), NSBitmapImageRep, QuickTime GraphicsImporter. Facts only. */
#import <Cocoa/Cocoa.h>
#import <QuickTime/QuickTime.h>
#include <stdio.h>

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    const char *dir = argc > 1 ? argv[1] : "imgfmt";
    const char *ext[] = {"png", "jpg", "heic", "avif"};
    int i;
    for (i = 0; i < 4; i++) {
        NSString *path = [NSString stringWithFormat:@"%s/sample.%s", dir, ext[i]];
        NSURL *u = [NSURL fileURLWithPath:path];
        CGImageSourceRef src = CGImageSourceCreateWithURL((CFURLRef)u, NULL);
        CGImageRef im = NULL;
        NSImage *ni;
        NSBitmapImageRep *br;
        if (src && CGImageSourceGetCount(src) > 0) im = CGImageSourceCreateImageAtIndex(src, 0, NULL);
        printf("%s: source %d type %s count %d image %dx%d\n", ext[i], src != NULL,
            src && CGImageSourceGetType(src) ? "some" : "none", src ? (int)CGImageSourceGetCount(src) : -1,
            im ? (int)CGImageGetWidth(im) : 0, im ? (int)CGImageGetHeight(im) : 0);
        if (im) CGImageRelease(im);
        if (src) CFRelease(src);
        ni = [[[NSImage alloc] initWithContentsOfFile:path] autorelease];
        printf("%s: NSImage file %d size %dx%d, valid %d\n", ext[i], ni != nil, (int)[ni size].width,
            (int)[ni size].height, ni ? [ni isValid] : 0);
        ni = [[[NSImage alloc] initWithData:[NSData dataWithContentsOfFile:path]] autorelease];
        br = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:path]];
        printf("%s: NSImage data %d, bitmap rep %d %dx%d\n", ext[i], ni != nil && [ni isValid], br != nil,
            (int)[br pixelsWide], (int)[br pixelsHigh]);
        {
            FSRef r;
            FSSpec fs;
            ComponentInstance gi = 0;
            Rect b = {0, 0, 0, 0};
            OSErr e = -1;
            if (!FSPathMakeRef((const UInt8 *)[path fileSystemRepresentation], &r, NULL) &&
                !FSGetCatalogInfo(&r, kFSCatInfoNone, NULL, NULL, &fs, NULL))
                e = GetGraphicsImporterForFile(&fs, &gi);
            if (!e && gi) GraphicsImportGetNaturalBounds(gi, &b);
            printf("%s: QuickTime importer %d bounds %dx%d\n", ext[i], !e && gi, b.right - b.left, b.bottom - b.top);
            if (gi) CloseComponent(gi);
        }
    }
    [p release];
    return 0;
}
