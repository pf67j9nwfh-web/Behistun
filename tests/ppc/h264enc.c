/* h264enc: QuickTime CompressImage / DecompressImage round trip of a 320x240 test picture in H.264 ('avc1'),
   JPEG and PNG; prints the compressed size class and the mean error of each round trip.
   gcc -arch ppc -o h264enc h264enc.c -framework QuickTime -framework ApplicationServices -framework Carbon */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#define W 320
#define H 240

static void fill(GWorldPtr g) {
    PixMapHandle pm = GetGWorldPixMap(g);
    unsigned char *b;
    long rb;
    int x, y;
    LockPixels(pm);
    b = (unsigned char *)GetPixBaseAddr(pm);
    rb = GetPixRowBytes(pm);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            unsigned char *p = b + y * rb + x * 4;
            int inbox = x > 100 && x < 220 && y > 80 && y < 160;
            p[0] = 255;
            p[1] = inbox ? 240 : (unsigned char)(x * 255 / W);
            p[2] = inbox ? 30 : (unsigned char)(y * 255 / H);
            p[3] = inbox ? 30 : 128;
        }
}

static double err(GWorldPtr a, GWorldPtr b) {
    PixMapHandle pa = GetGWorldPixMap(a), pb = GetGWorldPixMap(b);
    unsigned char *x = (unsigned char *)GetPixBaseAddr(pa), *y = (unsigned char *)GetPixBaseAddr(pb);
    long ra = GetPixRowBytes(pa), rb = GetPixRowBytes(pb), s = 0;
    int i, j, k;
    for (j = 0; j < H; j++)
        for (i = 0; i < W; i++)
            for (k = 1; k < 4; k++) s += abs(x[j * ra + i * 4 + k] - y[j * rb + i * 4 + k]);
    return (double)s / (W * H * 3);
}

static void trip(GWorldPtr src, OSType codec, const char *name) {
    Rect r = {0, 0, H, W};
    ImageDescriptionHandle d = (ImageDescriptionHandle)NewHandle(0);
    long max = 0;
    Handle data;
    OSErr e;
    GWorldPtr out = 0;
    e = GetMaxCompressionSize(GetGWorldPixMap(src), &r, 24, codecNormalQuality, codec, anyCodec, &max);
    if (e) {
        printf("%s: GetMaxCompressionSize %d\n", name, e);
        return;
    }
    data = NewHandle(max);
    HLock(data);
    e = CompressImage(GetGWorldPixMap(src), &r, codecNormalQuality, codec, d, *data);
    if (e) {
        printf("%s: CompressImage %d\n", name, e);
        return;
    }
    printf("%s: compressed %s (%c%c%c%c)\n", name, (*d)->dataSize > 100 ? "yes" : "tiny", (char)((*d)->cType >> 24),
        (char)((*d)->cType >> 16), (char)((*d)->cType >> 8), (char)(*d)->cType);
    NewGWorld(&out, 32, &r, 0, 0, 0);
    LockPixels(GetGWorldPixMap(out));
    {
        CGrafPtr sp;
        GDHandle sd;
        GetGWorld(&sp, &sd);
        SetGWorld(out, 0);
        e = DecompressImage(*data, d, GetGWorldPixMap(out), &r, &r, srcCopy, 0);
        SetGWorld(sp, sd);
    }
    if (e) {
        printf("%s: DecompressImage %d\n", name, e);
        return;
    }
    {
        double m = err(src, out);
        printf("%s: round trip error %s\n", name, m < 6 ? "small" : m < 20 ? "MEDIUM" : "LARGE");
        fprintf(stderr, "# %s mean error %.2f size %ld\n", name, m, (long)(*d)->dataSize);
    }
}

int main(void) {
    Rect r = {0, 0, H, W};
    GWorldPtr g = 0;
    EnterMovies();
    if (NewGWorld(&g, 32, &r, 0, 0, 0)) {
        printf("NewGWorld failed\n");
        return 1;
    }
    fill(g);
    trip(g, kJPEGCodecType, "jpeg");
    trip(g, kPNGCodecType, "png");
    trip(g, kH264CodecType, "h264");
    return 0;
}
