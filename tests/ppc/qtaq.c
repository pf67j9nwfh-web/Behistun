/* qtaq: QuickTime with sound files - an AIFF and an AAC .m4a (1 s, 440 Hz, made with ExtAudioFile) opened as
   movies: duration, track count, MovieAudioExtraction to float (frames, RMS class), playing muted with
   MoviesTask until the end, IsMovieDone. gcc -arch ppc -o qtaq qtaq.c -framework QuickTime -framework AudioToolbox
   -framework Carbon */
#include <QuickTime/QuickTime.h>
#include <AudioToolbox/AudioToolbox.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <math.h>
#include <unistd.h>

static void mk(const char *path, AudioFileTypeID ft, AudioStreamBasicDescription f) {
    static float b[44100 * 2];
    int i;
    ExtAudioFileRef x;
    AudioStreamBasicDescription c;
    AudioBufferList bl;
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)path, strlen(path), false);
    for (i = 0; i < 44100; i++) b[2 * i] = b[2 * i + 1] = 0.5f * (float)sin(2 * M_PI * 440 * i / 44100.0);
    memset(&c, 0, sizeof c);
    c.mSampleRate = 44100;
    c.mFormatID = kAudioFormatLinearPCM;
    c.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian;
    c.mChannelsPerFrame = 2;
    c.mBitsPerChannel = 32;
    c.mBytesPerFrame = c.mBytesPerPacket = 8;
    c.mFramesPerPacket = 1;
    ExtAudioFileCreateWithURL(u, ft, &f, 0, kAudioFileFlags_EraseFile, &x);
    ExtAudioFileSetProperty(x, kExtAudioFileProperty_ClientDataFormat, sizeof c, &c);
    bl.mNumberBuffers = 1;
    bl.mBuffers[0].mNumberChannels = 2;
    bl.mBuffers[0].mData = b;
    bl.mBuffers[0].mDataByteSize = sizeof b;
    ExtAudioFileWrite(x, 44100, &bl);
    ExtAudioFileDispose(x);
}

static void one(const char *name, const char *path) {
    FSRef r;
    FSSpec fs;
    short ref;
    Movie m = 0;
    OSErr e;
    MovieAudioExtractionRef ex;
    AudioStreamBasicDescription d;
    static float out[4096 * 2];
    UInt32 total = 0, flags = 0;
    double ss = 0;
    FSPathMakeRef((UInt8 *)path, &r, 0);
    FSGetCatalogInfo(&r, kFSCatInfoNone, 0, 0, &fs, 0);
    e = OpenMovieFile(&fs, &ref, fsRdPerm);
    if (!e) e = NewMovieFromFile(&m, ref, 0, 0, newMovieActive, 0);
    if (e || !m) {
        printf("%s open %d\n", name, e);
        return;
    }
    printf("%s duration %.2f s tracks %ld\n", name, GetMovieDuration(m) / (double)GetMovieTimeScale(m),
        GetMovieTrackCount(m));
    if (!MovieAudioExtractionBegin(m, 0, &ex)) {
        memset(&d, 0, sizeof d);
        d.mSampleRate = 44100;
        d.mFormatID = kAudioFormatLinearPCM;
        d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian;
        d.mChannelsPerFrame = 2;
        d.mBitsPerChannel = 32;
        d.mBytesPerFrame = d.mBytesPerPacket = 8;
        d.mFramesPerPacket = 1;
        MovieAudioExtractionSetProperty(ex, kQTPropertyClass_MovieAudioExtraction_Audio,
            kQTMovieAudioExtractionAudioPropertyID_AudioStreamBasicDescription, sizeof d, &d);
        while (!(flags & kQTMovieAudioExtractionComplete) && total < 200000) {
            AudioBufferList bl;
            UInt32 n = 4096, i;
            bl.mNumberBuffers = 1;
            bl.mBuffers[0].mNumberChannels = 2;
            bl.mBuffers[0].mData = out;
            bl.mBuffers[0].mDataByteSize = sizeof out;
            if (MovieAudioExtractionFillBuffer(ex, &n, &bl, &flags) || !n) break;
            for (i = 0; i < n * 2; i++) ss += out[i] * out[i];
            total += n;
        }
        MovieAudioExtractionEnd(ex);
        printf("  extracted frames>=44000 %d rms %.2f\n", total >= 44000, total ? sqrt(ss / (total * 2)) : 0);
    }
    SetMovieVolume(m, kNoVolume);
    StartMovie(m);
    {
        UInt32 t0 = TickCount();
        while (!IsMovieDone(m) && TickCount() - t0 < 300) {
            MoviesTask(m, 0);
            usleep(10000);
        }
        printf("  played to end %d\n", IsMovieDone(m));
    }
    DisposeMovie(m);
    CloseMovieFile(ref);
}

int main(void) {
    char a[64], b[64];
    AudioStreamBasicDescription f;
    snprintf(a, sizeof a, "/tmp/qtaq.%d.aiff", (int)getpid());
    snprintf(b, sizeof b, "/tmp/qtaq.%d.m4a", (int)getpid());
    memset(&f, 0, sizeof f);
    f.mSampleRate = 44100;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = f.mBytesPerPacket = 4;
    f.mFramesPerPacket = 1;
    mk(a, kAudioFileAIFFType, f);
    memset(&f, 0, sizeof f);
    f.mSampleRate = 44100;
    f.mFormatID = kAudioFormatMPEG4AAC;
    f.mChannelsPerFrame = 2;
    mk(b, kAudioFileM4AType, f);
    EnterMovies();
    one("aiff", a);
    one("m4a", b);
    unlink(a);
    unlink(b);
    return 0;
}
