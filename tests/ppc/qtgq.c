/* qtgq: QuickTime graphics - a 48x32 image drawn with Quartz is exported by GraphicsExporter as PNG, JPEG, TIFF,
   BMP, PICT, Photoshop, TGA, SGI and JPEG 2000, each read back with GraphicsImporter (dimensions, depth, pixel
   checksum for the lossless ones); component counts for importers / exporters / codecs.
   gcc -arch ppc -o qtgq qtgq.c -framework QuickTime -framework ApplicationServices -lz */
#include <QuickTime/QuickTime.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <zlib.h>
#define W 48
#define H 32

static CGImageRef img(void) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(0, W, H, 8, W * 4, cs, kCGImageAlphaNoneSkipLast);
    int x;
    for (x = 0; x < W; x += 6) {
        CGContextSetRGBFillColor(c, x / (float)W, 0.5, 1 - x / (float)W, 1);
        CGContextFillRect(c, CGRectMake(x, 0, 6, H));
    }
    CGContextSetRGBFillColor(c, 1, 1, 1, 1);
    CGContextFillRect(c, CGRectMake(10, 10, 12, 8));
    return CGBitmapContextCreateImage(c);
}

static unsigned long pix(CGImageRef im) {
    static unsigned char b[W * H * 4 * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c;
    memset(b, 0, sizeof b);
    c = CGBitmapContextCreate(b, W, H, 8, W * 4, cs, kCGImageAlphaNoneSkipLast);
    CGContextDrawImage(c, CGRectMake(0, 0, W, H), im);
    return crc32(0, b, W * H * 4);
}

int main(void) {
    static const struct {
        OSType t;
        const char *n;
        int lossless;
    } f[] = {{kQTFileTypePNG, "png", 1}, {kQTFileTypeJPEG, "jpeg", 0}, {kQTFileTypeTIFF, "tiff", 1},
        {kQTFileTypeBMP, "bmp", 1}, {kQTFileTypePicture, "pict", 1}, {kQTFileTypePhotoShop, "psd", 1},
        {kQTFileTypeTargaImage, "tga", 1}, {kQTFileTypeSGIImage, "sgi", 1}, {kQTFileTypeJPEG2000, "jp2", 0}};

    CGImageRef im = img();
    unsigned long ref = pix(im);
    int i;
    EnterMovies();
    for (i = 0; i < (int)(sizeof f / sizeof f[0]); i++) {
        GraphicsExportComponent ge = 0;
        GraphicsImportComponent gi = 0;
        Handle h = NewHandle(0);
        OSErr e;
        unsigned long sz = 0;
        ImageDescriptionHandle d = 0;
        CGImageRef back = 0;
        e = OpenADefaultComponent(GraphicsExporterComponentType, f[i].t, &ge);
        if (!e) {
            GraphicsExportSetInputCGImage(ge, im);
            GraphicsExportSetOutputHandle(ge, h);
            e = GraphicsExportDoExport(ge, &sz);
            CloseComponent(ge);
        }
        if (e) {
            printf("%s export %d\n", f[i].n, e);
            continue;
        }
        e = OpenADefaultComponent(GraphicsImporterComponentType, f[i].t, &gi);
        if (!e) {
            GraphicsImportSetDataHandle(gi, h);
            e = GraphicsImportGetImageDescription(gi, &d);
            if (!e) e = GraphicsImportCreateCGImage(gi, &back, 0);
            CloseComponent(gi);
        }
        if (e || !d) {
            printf("%s import %d\n", f[i].n, e);
            continue;
        }
        printf("%s %dx%d depth %d", f[i].n, (*d)->width, (*d)->height, (*d)->depth);
        if (f[i].lossless) printf(" pixels %s", back && pix(back) == ref ? "same" : "differ");
        printf("\n");
    }
    printf("importers %s exporters %s compressors %s\n",
        CountComponents(&(ComponentDescription){GraphicsImporterComponentType, 0, 0, 0, 0}) > 20 ? "many" : "few",
        CountComponents(&(ComponentDescription){GraphicsExporterComponentType, 0, 0, 0, 0}) > 10 ? "many" : "few",
        CountComponents(&(ComponentDescription){compressorComponentType, 0, 0, 0, 0}) > 10 ? "many" : "few");
    return 0;
}
