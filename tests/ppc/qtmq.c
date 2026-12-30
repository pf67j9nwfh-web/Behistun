/* qtmq: QuickTime movie authoring, as editors and capture tools do it - a new movie file (CreateMovieStorage)
   with a 10-frame JPEG video track drawn in a GWorld (CompressImage, AddMediaSample2) and a 1 s 16-bit sound
   track, saved; reopened: tracks, duration, sample counts, sample descriptions, a frame decoded back
   (colour rounded), an edit (copy/paste of a segment), FlattenMovieData to a second file, and the sound
   exported to AIFF (ConvertMovieToFile). Files in /tmp, removed at the end.
   gcc -arch ppc -O1 -o qtmq qtmq.c -framework QuickTime -framework Carbon */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <sys/stat.h>

#define W 64
#define H 48
static const char *MOV = "/tmp/qtmq.mov", *FLAT = "/tmp/qtmq-flat.mov", *AIF = "/tmp/qtmq.aif";

static OSErr dref_for(const char *path, Handle *dr, OSType *drt) {
    CFStringRef s = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
    OSErr e = QTNewDataReferenceFromFullPathCFString(s, kQTPOSIXPathStyle, 0, dr, drt);
    CFRelease(s);
    return e;
}

static void paint(GWorldPtr gw, int i) {
    CGrafPtr sp;
    GDHandle sd;
    RGBColor c;
    Rect r;
    GetGWorld(&sp, &sd);
    SetGWorld(gw, NULL);
    c.red = (unsigned short)(i * 6500);
    c.green = 0x8000;
    c.blue = (unsigned short)(65535 - i * 6500);
    RGBForeColor(&c);
    SetRect(&r, 0, 0, W, H);
    PaintRect(&r);
    c.red = c.green = c.blue = 0xffff;
    RGBForeColor(&c);
    SetRect(&r, i * 5, 10, i * 5 + 8, 30);
    PaintRect(&r);
    SetGWorld(sp, sd);
}

static void pixel(GWorldPtr gw, int x, int y, int *r, int *g, int *b) {
    PixMapHandle pm = GetGWorldPixMap(gw);
    LockPixels(pm);
    unsigned char *p = (unsigned char *)GetPixBaseAddr(pm) + y * GetPixRowBytes(pm) + x * 4;
    *r = p[1];
    *g = p[2];
    *b = p[3];
    UnlockPixels(pm);
}

static long fsize(const char *p) {
    struct stat st;
    return stat(p, &st) ? -1 : (long)st.st_size;
}

int main(void) {
    OSErr e;
    Handle dr;
    OSType drt;
    DataHandler dh;
    Movie m;
    Track vt, st;
    Media vm, sm;
    GWorldPtr gw;
    Rect r = {0, 0, H, W};
    int i;
    e = EnterMovies();
    printf("EnterMovies %d\n", e);
    unlink(MOV);
    unlink(FLAT);
    unlink(AIF);
    e = dref_for(MOV, &dr, &drt);
    printf("data ref %d\n", e);
    e = CreateMovieStorage(dr, drt, 'TVOD', smSystemScript, createMovieFileDeleteCurFile, &dh, &m);
    printf("CreateMovieStorage %d\n", e);
    if (e) return 1;

    /* video: 10 JPEG frames at 10 fps */
    vt = NewMovieTrack(m, FixRatio(W, 1), FixRatio(H, 1), kNoVolume);
    vm = NewTrackMedia(vt, VideoMediaType, 600, NULL, 0);
    printf("video track %d media %d\n", vt != NULL, vm != NULL);
    e = NewGWorld(&gw, 32, &r, NULL, NULL, 0);
    printf("NewGWorld %d\n", e);
    BeginMediaEdits(vm);
    {
        long maxsz;
        Handle ch;
        ImageDescriptionHandle idh = (ImageDescriptionHandle)NewHandle(4);
        PixMapHandle pm = GetGWorldPixMap(gw);
        e = GetMaxCompressionSize(pm, &r, 0, codecNormalQuality, kJPEGCodecType, anyCodec, &maxsz);
        ch = NewHandle(maxsz);
        printf("max compression size %d %s\n", e, maxsz > 0 ? "positive" : "zero");
        for (i = 0; i < 10; i++) {
            paint(gw, i);
            LockPixels(pm);
            HLock(ch);
            e = CompressImage(pm, &r, codecNormalQuality, kJPEGCodecType, idh, *ch);
            UnlockPixels(pm);
            if (e) {
                printf("CompressImage %d: %d\n", i, e);
                break;
            }
            e = AddMediaSample2(vm, (UInt8 *)*ch, (*idh)->dataSize, 60, 0, (SampleDescriptionHandle)idh, 1, 0, NULL);
            HUnlock(ch);
            if (e) {
                printf("AddMediaSample2 %d: %d\n", i, e);
                break;
            }
        }
        printf("frames added %d, description codec %.4s %dx%d depth %d\n", i, (char *)&(*idh)->cType, (*idh)->width,
            (*idh)->height, (*idh)->depth);
        DisposeHandle(ch);
        DisposeHandle((Handle)idh);
    }
    EndMediaEdits(vm);
    e = InsertMediaIntoTrack(vt, 0, 0, GetMediaDuration(vm), fixed1);
    printf("insert video %d\n", e);

    /* sound: 1 s of 440 Hz, 16-bit mono 22050 Hz big-endian ('twos') */
    st = NewMovieTrack(m, 0, 0, kFullVolume);
    sm = NewTrackMedia(st, SoundMediaType, 22050, NULL, 0);
    {
        SoundDescriptionHandle sdh = (SoundDescriptionHandle)NewHandleClear(sizeof(SoundDescription));
        short *buf = (short *)NewPtr(22050 * 2);
        for (i = 0; i < 22050; i++) buf[i] = (short)(8000 * sin(2 * M_PI * 440 * i / 22050.0));
        (*sdh)->descSize = sizeof(SoundDescription);
        (*sdh)->dataFormat = k16BitBigEndianFormat;
        (*sdh)->numChannels = 1;
        (*sdh)->sampleSize = 16;
        (*sdh)->sampleRate = 22050UL << 16;
        BeginMediaEdits(sm);
        {
            Handle h;
            PtrToHand(buf, &h, 22050 * 2);
            e = AddMediaSample(sm, h, 0, 22050 * 2, 1, (SampleDescriptionHandle)sdh, 22050, 0, NULL);
            DisposeHandle(h);
        }
        EndMediaEdits(sm);
        printf("sound sample %d\n", e);
        DisposePtr((Ptr)buf);
        DisposeHandle((Handle)sdh);
    }
    e = InsertMediaIntoTrack(st, 0, 0, GetMediaDuration(sm), fixed1);
    printf("insert sound %d\n", e);

    e = AddMovieToStorage(m, dh);
    printf("AddMovieToStorage %d\n", e);
    e = CloseMovieStorage(dh);
    printf("CloseMovieStorage %d\n", e);
    DisposeMovie(m);
    DisposeHandle(dr);
    printf("movie file %s\n", fsize(MOV) > 1000 ? "written" : "small");

    /* reopen */
    {
        short id = 0;
        Movie m2;
        Track t;
        Media md;
        long n;
        TimeValue dur;
        SampleDescriptionHandle sd = (SampleDescriptionHandle)NewHandle(0);
        e = dref_for(MOV, &dr, &drt);
        e = NewMovieFromDataRef(&m2, newMovieActive, &id, dr, drt);
        printf("reopen %d\n", e);
        if (e) return 1;
        printf("tracks %ld, time scale %ld, duration %ld\n", GetMovieTrackCount(m2), GetMovieTimeScale(m2),
            GetMovieDuration(m2));
        for (i = 1; i <= GetMovieTrackCount(m2); i++) {
            OSType mt;
            t = GetMovieIndTrack(m2, i);
            md = GetTrackMedia(t);
            GetMediaHandlerDescription(md, &mt, NULL, NULL);
            n = GetMediaSampleCount(md);
            dur = GetMediaDuration(md);
            GetMediaSampleDescription(md, 1, sd);
            if (mt == VideoMediaType) {
                ImageDescriptionHandle id2 = (ImageDescriptionHandle)sd;
                printf("track %d vide: samples %ld duration %ld/%ld codec %.4s %dx%d\n", i, n, dur,
                    GetMediaTimeScale(md), (char *)&(*id2)->cType, (*id2)->width, (*id2)->height);
            } else if (mt == SoundMediaType) {
                SoundDescriptionHandle s2 = (SoundDescriptionHandle)sd;
                printf("track %d soun: samples %ld duration %ld/%ld format %.4s channels %d size %d rate %lu\n", i, n,
                    dur, GetMediaTimeScale(md), (char *)&(*s2)->dataFormat, (*s2)->numChannels, (*s2)->sampleSize,
                    (unsigned long)((*s2)->sampleRate >> 16));
            }
        }
        /* frame 8 decoded into a GWorld */
        {
            int rr, gg, bb, r2, g2, b2;
            SetMovieGWorld(m2, gw, NULL);
            SetMovieBox(m2, &r);
            SetMovieTimeValue(m2, GetMovieTimeScale(m2) * 8 / 10 + 5); /* frame 8 */
            UpdateMovie(m2);
            MoviesTask(m2, 0);
            pixel(gw, 2, 40, &rr, &gg, &bb);
            pixel(gw, 44, 20, &r2, &g2, &b2);
            printf("frame 8 background ~%d,%d,%d bar ~%d,%d,%d (/32)\n", (rr + 16) / 32, (gg + 16) / 32, (bb + 16) / 32,
                (r2 + 16) / 32, (g2 + 16) / 32, (b2 + 16) / 32);
            printf("movie error %d\n", GetMoviesError());
        }
        /* edit: copy 0.2-0.4 s and paste at the end */
        {
            Movie clip;
            TimeScale ts = GetMovieTimeScale(m2);
            TimeValue before = GetMovieDuration(m2);
            SetMovieSelection(m2, ts / 5, ts / 5);
            clip = CopyMovieSelection(m2);
            SetMovieSelection(m2, before, 0);
            PasteMovieSelection(m2, clip);
            printf("edit: clip %ld, duration %ld -> %ld\n", clip ? GetMovieDuration(clip) * 1000 / ts : -1,
                before * 1000 / ts, GetMovieDuration(m2) * 1000 / ts);
            if (clip) DisposeMovie(clip);
        }
        /* flatten to a new file */
        {
            Handle fdr;
            OSType fdrt;
            Movie fm;
            dref_for(FLAT, &fdr, &fdrt);
            fm = FlattenMovieDataToDataRef(m2, flattenAddMovieToDataFork | flattenForceMovieResourceBeforeMovieData,
                fdr, fdrt, 'TVOD', smSystemScript, createMovieFileDeleteCurFile);
            printf("flatten %s err %d, file %s\n", fm ? "ok" : "failed", GetMoviesError(),
                fsize(FLAT) > 1000 ? "written" : "small");
            if (fm) {
                printf("flattened duration %ld tracks %ld\n", GetMovieDuration(fm) * 1000 / GetMovieTimeScale(fm),
                    GetMovieTrackCount(fm));
                DisposeMovie(fm);
            }
            DisposeHandle(fdr);
        }
        /* sound to AIFF */
        {
            FSRef dir;
            FSSpec spec;
            UniChar u[16];
            const char *nm = "qtmq.aif";
            int k, l = (int)strlen(nm);
            FSPathMakeRef((const UInt8 *)"/tmp", &dir, NULL);
            for (k = 0; k < l; k++) u[k] = nm[k];
            {
                FSRef f;
                FSCatalogInfo ci;
                FSCreateFileUnicode(&dir, l, u, kFSCatInfoNone, NULL, &f, NULL);
                FSGetCatalogInfo(&f, kFSCatInfoNone, &ci, NULL, &spec, NULL);
            }
            e = ConvertMovieToFile(
                m2, NULL, &spec, kQTFileTypeAIFF, 'TVOD', smSystemScript, NULL, createMovieFileDeleteCurFile, NULL);
            printf("ConvertMovieToFile AIFF %d\n", e);
            {
                FILE *f = fopen(AIF, "rb");
                unsigned char hd[12] = {0};
                if (f) {
                    fread(hd, 1, 12, f);
                    fclose(f);
                }
                printf("aiff header %.4s %.4s, size %s\n", hd, hd + 8,
                    fsize(AIF) > 40000 ? "about 1.2 s of sound or more" : "small");
            }
        }
        DisposeMovie(m2);
        DisposeHandle(dr);
        DisposeHandle((Handle)sd);
    }
    DisposeGWorld(gw);
    unlink(MOV);
    unlink(FLAT);
    unlink(AIF);
    printf("done\n");
    return 0;
}
