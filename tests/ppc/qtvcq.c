/* qtvcq: QuickTime visual contexts - a movie played into a QTOpenGLTextureContext and a QTPixelBufferContext, as
   Keynote's slideshow (SFRendering) plays movies. Makes its own movie first (30 raw frames, 10 fps, each a different
   colour), then counts the new images each context hands out and how many distinct colours they show.
   Build (Snow Leopard): gcc -arch ppc -o qtvcq qtvcq.c -framework QuickTime -framework Carbon -framework OpenGL
   -framework QuartzCore -framework CoreVideo */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <CoreVideo/CoreVideo.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>

#define W 160
#define H 120
#define NF 30

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static int make_movie(const char *path) {
    FSRef dir;
    FSSpec spec;
    Movie m = 0;
    short rf = 0;
    Track tr;
    Media md;
    GWorldPtr gw = 0;
    Rect r = {0, 0, H, W};
    ImageDescriptionHandle desc = (ImageDescriptionHandle)NewHandle(4);
    long max = 0;
    Handle data;
    OSErr e;
    int f;
    CFStringRef name;
    HFSUniStr255 un;
    char dirpath[256], *slash;
    strcpy(dirpath, path);
    slash = strrchr(dirpath, '/');
    *slash = 0;
    unlink(path);
    if (FSPathMakeRef((const UInt8 *)dirpath, &dir, 0)) {
        printf("no dir\n");
        return 1;
    }
    name = CFStringCreateWithCString(0, slash + 1, kCFStringEncodingUTF8);
    un.length = (UInt16)CFStringGetLength(name);
    CFStringGetCharacters(name, CFRangeMake(0, un.length), un.unicode);
    {
        FSRef fr;
        FSCatalogInfo ci;
        e = FSCreateFileUnicode(&dir, un.length, un.unicode, kFSCatInfoNone, 0, &fr, &spec);
        (void)ci;
        if (e) {
            printf("FSCreateFileUnicode %d\n", e);
            return 1;
        }
    }
    e = CreateMovieFile(
        &spec, 'TVOD', smSystemScript, createMovieFileDontCreateResFile | createMovieFileDeleteCurFile, &rf, &m);
    if (e) {
        printf("CreateMovieFile %d\n", e);
        return 1;
    }
    tr = NewMovieTrack(m, FixRatio(W, 1), FixRatio(H, 1), kNoVolume);
    md = NewTrackMedia(tr, VideoMediaType, 600, 0, 0);
    NewGWorld(&gw, 32, &r, 0, 0, 0);
    GetMaxCompressionSize(GetGWorldPixMap(gw), &r, 32, codecNormalQuality, kRawCodecType, anyCodec, &max);
    data = NewHandle(max);
    BeginMediaEdits(md);
    for (f = 0; f < NF; f++) {
        PixMapHandle pm = GetGWorldPixMap(gw);
        unsigned char *base;
        long rb;
        int x, y;
        LockPixels(pm);
        base = (unsigned char *)GetPixBaseAddr(pm);
        rb = GetPixRowBytes(pm) & 0x3fff;
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++) {
                unsigned char *p = base + y * rb + x * 4;
                p[0] = 255;
                p[1] = (unsigned char)(f * 8);
                p[2] = (unsigned char)(255 - f * 8);
                p[3] = 64;
            }
        HLock(data);
        e = CompressImage(pm, &r, codecNormalQuality, kRawCodecType, desc, *data);
        HUnlock(data);
        UnlockPixels(pm);
        if (e) {
            printf("CompressImage %d\n", e);
            return 1;
        }
        e = AddMediaSample(md, data, 0, (**desc).dataSize, 60, (SampleDescriptionHandle)desc, 1, 0, 0);
        if (e) {
            printf("AddMediaSample %d\n", e);
            return 1;
        }
    }
    EndMediaEdits(md);
    InsertMediaIntoTrack(tr, 0, 0, GetMediaDuration(md), fixed1);
    {
        short id = movieInDataForkResID;
        e = AddMovieResource(m, rf, &id, 0);
        if (e) {
            printf("AddMovieResource %d\n", e);
            return 1;
        }
    }
    CloseMovieFile(rf);
    DisposeMovie(m);
    DisposeGWorld(gw);
    return 0;
}

static Movie open_movie(const char *path) {
    FSRef ref;
    FSSpec spec;
    short rf = 0;
    Movie m = 0;
    OSErr e;
    if (FSPathMakeRef((const UInt8 *)path, &ref, 0)) return 0;
    FSGetCatalogInfo(&ref, kFSCatInfoNone, 0, 0, &spec, 0);
    if ((e = OpenMovieFile(&spec, &rf, fsRdPerm))) {
        printf("OpenMovieFile %d\n", e);
        return 0;
    }
    if ((e = NewMovieFromFile(&m, rf, 0, 0, newMovieActive, 0))) {
        printf("NewMovieFromFile %d\n", e);
        return 0;
    }
    CloseMovieFile(rf);
    return m;
}

/* distinct frames: a hash of the picture's first bytes (the frames differ in colour, whatever the layout) */
static unsigned long seen[64];
static int nseen;

static int note(const unsigned char *p, int n) {
    unsigned long h = 5381;
    int i;
    for (i = 0; i < n; i++) h = h * 33 + p[i];
    for (i = 0; i < nseen; i++)
        if (seen[i] == h) return 0;
    if (nseen < 64) seen[nseen++] = h;
    return 1;
}

static void run(const char *what, Movie m, QTVisualContextRef vc, CGLContextObj ctx) {
    int images = 0, distinct = 0;
    double t0;
    OSStatus e;
    nseen = 0;
    e = SetMovieVisualContext(m, vc);
    if (e) {
        printf("%s: SetMovieVisualContext %d\n", what, (int)e);
        return;
    }
    GoToBeginningOfMovie(m);
    StartMovie(m);
    t0 = now();
    while (now() - t0 < 5 && !IsMovieDone(m)) {
        MoviesTask(m, 0);
        QTVisualContextTask(vc);
        if (QTVisualContextIsNewImageAvailable(vc, 0)) {
            CVImageBufferRef img = 0;
            if (!QTVisualContextCopyImageForTime(vc, 0, 0, &img) && img) {
                images++;
                if (CFGetTypeID(img) == CVPixelBufferGetTypeID()) {
                    unsigned char *b;
                    CVPixelBufferLockBaseAddress(img, 0);
                    b = (unsigned char *)CVPixelBufferGetBaseAddress(img);
                    if (b) distinct += note(b, 64);
                    CVPixelBufferUnlockBaseAddress(img, 0);
                } else if (CFGetTypeID(img) == CVOpenGLTextureGetTypeID() && ctx) {
                    unsigned char px[W * H * 4];
                    GLenum tg = CVOpenGLTextureGetTarget(img);
                    CGLSetCurrentContext(ctx);
                    glEnable(tg);
                    glBindTexture(tg, CVOpenGLTextureGetName(img));
                    glGetTexImage(tg, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px);
                    glBindTexture(tg, 0);
                    glDisable(tg);
                    distinct += note(px, 64);
                }
                CVBufferRelease(img);
            }
        }
        usleep(5000);
    }
    StopMovie(m);
    SetMovieVisualContext(m, 0);
    /* (a texture read back with glGetTexImage: Snow Leopard's GPU gave the same picture every time, so only the
       pixel buffers' pictures are compared) */
    if (ctx)
        printf("%s: done %d, images %s\n", what, IsMovieDone(m),
            images >= 20 ? "20 or more"
            : images     ? "some"
                         : "none");
    else
        printf("%s: done %d, images %s, distinct frames %s\n", what, IsMovieDone(m),
            images >= 20 ? "20 or more"
            : images     ? "some"
                         : "none",
            distinct >= 20 ? "20 or more"
            : distinct     ? "some"
                           : "none");
    fflush(stdout);
}

int main(void) {
    const char *path = "/tmp/qtvcq.mov";
    Movie m;
    QTVisualContextRef vc = 0;
    OSStatus e;
    CGLPixelFormatAttribute at[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj pf = 0;
    GLint npf = 0;
    CGLContextObj ctx = 0;
    EnterMovies();
    if (make_movie(path)) return 1;
    if (!(m = open_movie(path))) return 1;
    {
        Rect r;
        GetMovieBox(m, &r);
        printf("movie %dx%d, %ld ticks of %ld\n", r.right - r.left, r.bottom - r.top, (long)GetMovieDuration(m),
            (long)GetMovieTimeScale(m));
    }

    /* a pixel buffer context (32ARGB) */
    {
        int fmt = k32ARGBPixelFormat;
        CFNumberRef n = CFNumberCreate(0, kCFNumberIntType, &fmt);
        const void *k[1] = {kCVPixelBufferPixelFormatTypeKey}, *v[1] = {n};
        CFDictionaryRef pba =
            CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *k2[1] = {kQTVisualContextPixelBufferAttributesKey}, *v2[1] = {pba};
        CFDictionaryRef opts =
            CFDictionaryCreate(0, k2, v2, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        e = QTPixelBufferContextCreate(0, opts, &vc);
        printf("QTPixelBufferContextCreate %d\n", (int)e);
        if (!e && vc) {
            run("pixel buffers", m, vc, 0);
            QTVisualContextRelease(vc);
            vc = 0;
        }
    }

    /* an OpenGL texture context, as Keynote's slideshow uses */
    e = CGLChoosePixelFormat(at, &pf, &npf);
    if (!e && pf) e = CGLCreateContext(pf, 0, &ctx);
    printf("CGL context %s\n", !e && ctx ? "ok" : "failed");
    if (ctx) {
        CGLSetCurrentContext(ctx);
        e = QTOpenGLTextureContextCreate(0, ctx, pf, 0, &vc);
        printf("QTOpenGLTextureContextCreate %d\n", (int)e);
        if (!e && vc) {
            run("OpenGL textures", m, vc, ctx);
            QTVisualContextRelease(vc);
        }
    }
    DisposeMovie(m);
    unlink(path);
    return 0;
}
