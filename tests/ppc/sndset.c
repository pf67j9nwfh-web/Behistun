/* sndset.c: Sound Manager input settings an app asks for before recording (Kid Pix: "Bad wave format
   in opening recording device"): SPBSetDeviceInfo of rate, sample size, channels, compression - each
   alone and then together - its result and what SPBGetDeviceInfo says after; then 0.5 s recorded in the
   last format. gcc-4.2 -arch ppc -o sndset sndset.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

static void show(long ref, const char *what, OSErr e) {
    short bits = 0, ch = 0;
    UnsignedFixed rate = 0;
    OSType comp = 0;
    SPBGetDeviceInfo(ref, siSampleSize, &bits);
    SPBGetDeviceInfo(ref, siNumberChannels, &ch);
    SPBGetDeviceInfo(ref, siSampleRate, &rate);
    SPBGetDeviceInfo(ref, siCompressionType, &comp);
    printf("%-22s -> %d: %d bits %d ch %lu Hz %.4s\n", what, e, bits, ch, (unsigned long)(rate >> 16), (char *)&comp);
}

int main(void) {
    long ref = 0;
    OSErr e;
    short v;
    UnsignedFixed r;
    OSType c;
    e = SPBOpenDevice(0, siWritePermission, &ref);
    printf("SPBOpenDevice %d\n", e);
    if (e) return 1;
    show(ref, "initial", 0);
    r = 22050u << 16;
    show(ref, "rate 22050", SPBSetDeviceInfo(ref, siSampleRate, &r));
    r = 11025u << 16;
    show(ref, "rate 11025", SPBSetDeviceInfo(ref, siSampleRate, &r));
    v = 8;
    show(ref, "size 8", SPBSetDeviceInfo(ref, siSampleSize, &v));
    v = 1;
    show(ref, "channels 1", SPBSetDeviceInfo(ref, siNumberChannels, &v));
    c = 'raw ';
    show(ref, "comp raw", SPBSetDeviceInfo(ref, siCompressionType, &c));
    v = 16;
    show(ref, "size 16", SPBSetDeviceInfo(ref, siSampleSize, &v));
    c = 'twos';
    show(ref, "comp twos", SPBSetDeviceInfo(ref, siCompressionType, &c));
    r = 44100u << 16;
    show(ref, "rate 44100", SPBSetDeviceInfo(ref, siSampleRate, &r));
    v = 8;
    SPBSetDeviceInfo(ref, siSampleSize, &v);
    v = 1;
    SPBSetDeviceInfo(ref, siNumberChannels, &v);
    r = 22050u << 16;
    show(ref, "22050/8/mono", SPBSetDeviceInfo(ref, siSampleRate, &r));
    {
        long need = 22050 / 2;
        unsigned char *buf = calloc(1, need + 16);
        SPB s;
        memset(&s, 0, sizeof s);
        s.inRefNum = ref;
        s.count = need;
        s.bufferLength = need;
        s.bufferPtr = (Ptr)buf;
        e = SPBRecord(&s, false);
        printf("SPBRecord %d error %d %s\n", e, s.error, s.count == 0 || s.count == need ? "count ok" : "count short");
    }
    printf("SPBCloseDevice %d\n", SPBCloseDevice(ref));
    return 0;
}
