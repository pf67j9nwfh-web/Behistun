/* sndrec.c: Sound Manager recording (SPBOpenDevice / SPBGetDeviceInfo / SPBRecord, synchronous
   and asynchronous with a completion routine), 1 s each; prints the device's format and whether the
   bytes arrived. Levels go on "#" lines (sndrec.allow drops them).
   gcc-4.2 -arch ppc -o sndrec sndrec.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
static volatile int g_done;

static pascal void done(SPBPtr p) {
    g_done = 1;
}

static void level(const char *what, unsigned char *b, long n, short bits) {
    long i, peak = 0;
    if (bits == 16)
        for (i = 0; i + 1 < n; i += 2) {
            short v = (short)((b[i] << 8) | b[i + 1]);
            if (v < 0) v = -v;
            if (v > peak) peak = v;
        }
    else
        for (i = 0; i < n; i++) {
            long v = (long)b[i] - 128;
            if (v < 0) v = -v;
            if (v > peak) peak = v;
        }
    printf("# %s peak %ld\n", what, peak);
}

int main(void) {
    long ref = 0;
    OSErr e;
    short bits = 0, ch = 0;
    UnsignedFixed rate = 0;
    OSType comp = 0;
    e = SPBOpenDevice(0, siWritePermission, &ref);
    printf("SPBOpenDevice %d\n", e);
    if (e) return 1;
    printf("info %d", SPBGetDeviceInfo(ref, siSampleSize, &bits));
    printf(" %d", SPBGetDeviceInfo(ref, siNumberChannels, &ch));
    printf(" %d", SPBGetDeviceInfo(ref, siSampleRate, &rate));
    printf(" %d\n", SPBGetDeviceInfo(ref, siCompressionType, &comp));
    printf("# bits %d channels %d rate %lu comp %.4s\n", bits, ch, (unsigned long)(rate >> 16), (char *)&comp);
    {
        long need = (long)(rate >> 16) * ch * (bits / 8);
        unsigned char *buf = calloc(1, need + 64);
        SPB s;
        memset(&s, 0, sizeof s);
        s.inRefNum = ref;
        s.count = need;
        s.bufferLength = need;
        s.bufferPtr = (Ptr)buf;
        e = SPBRecord(&s, false);
        printf("SPBRecord sync %d error %d %s\n", e, s.error,
            s.count == 0 || s.count == need ? "count ok" : "count short");
        level("sync", buf, need, bits);
        memset(&s, 0, sizeof s);
        memset(buf, 0, need);
        s.inRefNum = ref;
        s.count = need;
        s.bufferLength = need;
        s.bufferPtr = (Ptr)buf;
        s.completionRoutine = NewSICompletionUPP(done);
        g_done = 0;
        e = SPBRecord(&s, true);
        {
            int t;
            for (t = 0; t < 400 && !g_done; t++) {
                EventRecord ev;
                WaitNextEvent(0, &ev, 1, 0);
            }
        }
        printf("SPBRecord async %d completed %s error %d\n", e, g_done ? "yes" : "no", s.error);
        level("async", buf, need, bits);
    }
    printf("SPBCloseDevice %d\n", SPBCloseDevice(ref));
    return 0;
}
