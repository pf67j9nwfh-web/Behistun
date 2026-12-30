/* qtimpq: QuickTime movie import components - a WAV and an AIFF file the probe writes (one second of a 440 Hz tone)
   opened as movies through their importers (GetMovieImporterForDataRef, NewMovieFromDataRef), the movie's
   duration, track count and the sound track's sample rate; a text file through the text importer.
   gcc -arch ppc -O1 -o qtimpq qtimpq.c -framework QuickTime -framework Carbon */
#include <QuickTime/QuickTime.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

static void w32le(FILE *f, unsigned v) {
    fputc(v, f);
    fputc(v >> 8, f);
    fputc(v >> 16, f);
    fputc(v >> 24, f);
}

static void w16le(FILE *f, unsigned v) {
    fputc(v, f);
    fputc(v >> 8, f);
}

static void w32be(FILE *f, unsigned v) {
    fputc(v >> 24, f);
    fputc(v >> 16, f);
    fputc(v >> 8, f);
    fputc(v, f);
}

static void w16be(FILE *f, unsigned v) {
    fputc(v >> 8, f);
    fputc(v, f);
}

static void write_wav(const char *p) {
    FILE *f = fopen(p, "wb");
    int i, n = 22050;
    fwrite("RIFF", 1, 4, f);
    w32le(f, 36 + n * 2);
    fwrite("WAVEfmt ", 1, 8, f);
    w32le(f, 16);
    w16le(f, 1);
    w16le(f, 1);
    w32le(f, 22050);
    w32le(f, 44100);
    w16le(f, 2);
    w16le(f, 16);
    fwrite("data", 1, 4, f);
    w32le(f, n * 2);
    for (i = 0; i < n; i++) w16le(f, (unsigned)(short)(8000 * sin(i * 2 * 3.14159265 * 440 / 22050)) & 0xffff);
    fclose(f);
}

static void write_aiff(const char *p) { /* 22050 Hz as an 80-bit extended: 0x400D AC44 0000 0000 0000 */
    FILE *f = fopen(p, "wb");
    int i, n = 22050;
    static const unsigned char rate[10] = {0x40, 0x0D, 0xAC, 0x44, 0, 0, 0, 0, 0, 0};
    fwrite("FORM", 1, 4, f);
    w32be(f, 4 + 26 + 16 + n * 2);
    fwrite("AIFF", 1, 4, f);
    fwrite("COMM", 1, 4, f);
    w32be(f, 18);
    w16be(f, 1);
    w32be(f, n);
    w16be(f, 16);
    fwrite(rate, 1, 10, f);
    fwrite("SSND", 1, 4, f);
    w32be(f, 8 + n * 2);
    w32be(f, 0);
    w32be(f, 0);
    for (i = 0; i < n; i++) w16be(f, (unsigned)(short)(8000 * sin(i * 2 * 3.14159265 * 440 / 22050)) & 0xffff);
    fclose(f);
}

static void open_movie(const char *label, const char *path, OSType ftype) {
    CFStringRef s = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
    Handle dr = NULL;
    OSType drt = 0;
    Movie m = NULL;
    short id = 0;
    Component imp = NULL;
    OSErr e;
    QTNewDataReferenceFromFullPathCFString(s, kQTNativeDefaultPathStyle, 0, &dr, &drt);
    e = GetMovieImporterForDataRef(
        drt == 0 ? rAliasType : drt, dr, kGetMovieImporterDontConsiderGraphicsImporters, &imp);
    printf("%s: importer %s (%d)", label, imp ? "found" : "none", (int)e);
    (void)ftype;
    e = NewMovieFromDataRef(&m, newMovieActive, &id, dr, drt);
    if (!e && m) {
        TimeValue d = GetMovieDuration(m);
        TimeScale ts = GetMovieTimeScale(m);
        long nt = GetMovieTrackCount(m);
        Track t = GetMovieIndTrackType(m, 1, SoundMediaType, movieTrackMediaType);
        double rate = 0;
        if (t) {
            SoundDescriptionHandle sd = (SoundDescriptionHandle)NewHandle(0);
            GetMediaSampleDescription(GetTrackMedia(t), 1, (SampleDescriptionHandle)sd);
            rate = (double)((unsigned long)(**sd).sampleRate >> 16);
            DisposeHandle((Handle)sd);
        }
        printf(", movie: duration %.2f s, tracks %ld, sound track %s, rate %.0f\n", ts ? (double)d / ts : -1.0, nt,
            t ? "yes" : "no", rate);
        DisposeMovie(m);
    } else
        printf(", movie: error %d\n", (int)e);
    if (dr) DisposeHandle(dr);
    CFRelease(s);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    EnterMovies();
    write_wav("/tmp/qtimpq.wav");
    write_aiff("/tmp/qtimpq.aiff");
    {
        FILE *f = fopen("/tmp/qtimpq.txt", "w");
        fputs("Hello\nQuickTime text\n", f);
        fclose(f);
    }
    open_movie("WAV", "/tmp/qtimpq.wav", 'WAVE');
    open_movie("AIFF", "/tmp/qtimpq.aiff", 'AIFF');
    open_movie("text", "/tmp/qtimpq.txt", 'TEXT');
    unlink("/tmp/qtimpq.wav");
    unlink("/tmp/qtimpq.aiff");
    unlink("/tmp/qtimpq.txt");
    ExitMovies();
    printf("done\n");
    return 0;
}
