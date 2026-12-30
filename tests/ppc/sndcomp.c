/* sndcomp: compressed sounds through the Sound Manager - MACE 3:1 and 6:1, IMA 4:1, u-law, A-law, and 24 bit, 32 bit
   and float samples: SndDoCommand(bufferCmd) with a CmpSoundHeader, how long the channel takes for it, SndPlay of a
   'snd ' resource made with one, and what SoundConverter makes of the same bytes.
   Build (Snow Leopard): gcc-4.0 -arch ppc -O1 -isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4 \
                         -o sndcomp sndcomp.c -framework Carbon -framework QuickTime */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>

static volatile int g_cb;

static pascal void cb(SndChannelPtr chan, SndCommand *cmd) {
    (void)chan;
    if (cmd->cmd == callBackCmd) g_cb = cmd->param1;
}

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static struct fmt {
    const char *name;
    OSType fmt;
    short id;
    int spp, bpp, bits;
} F[] = {
    {"MACE 3:1", kMACE3Compression, threeToOne, 6, 2, 8},
    {"MACE 6:1", kMACE6Compression, sixToOne, 6, 1, 8},
    {"MACE 3:1 fixed", kMACE3Compression, fixedCompression, 6, 2, 8},
    {"IMA 4:1", kIMACompression, fixedCompression, 64, 34, 16},
    {"u-law", kULawCompression, fixedCompression, 1, 1, 16},
    {"A-law", kALawCompression, fixedCompression, 1, 1, 16},
    {"24 bit", k24BitFormat, fixedCompression, 1, 3, 24},
    {"32 bit", k32BitFormat, fixedCompression, 1, 4, 32},
    {"float", kFloat32Format, fixedCompression, 1, 4, 32},
};

#define N (int)(sizeof F / sizeof F[0])

/* half a second at 22050 Hz: a header with its samples behind it; pattern bytes that every format can decode */
static CmpSoundHeader *make(struct fmt *f, int nch, long *size) {
    int pk = 11025 / f->spp, i;
    long bytes = (long)pk * f->bpp * nch;
    CmpSoundHeader *h = calloc(1, sizeof *h + bytes);
    unsigned char *d = h->sampleArea;
    unsigned r = 12345;
    for (i = 0; i < bytes; i++) {
        r = r * 1103515245u + 12345u;
        d[i] = (unsigned char)(r >> 16);
    }
    if (f->fmt == kIMACompression)
        for (i = 0; i < pk * nch; i++) {
            d[34 * i] = 0;
            d[34 * i + 1] = 20;
        }
    if (f->fmt == kFloat32Format)
        for (i = 0; i < pk * nch; i++) ((float *)d)[i] = (float)(i % 50) / 100.f - .25f;
    h->numChannels = nch;
    h->sampleRate = rate22050hz;
    h->encode = cmpSH;
    h->baseFrequency = kMiddleC;
    h->numFrames = pk;
    h->format = f->fmt;
    h->compressionID = f->id;
    h->packetSize = f->id == fixedCompression ? 0 : f->bpp * 8;
    h->sampleSize = f->bits;
    if (size) *size = sizeof *h - 2 + bytes;
    return h;
}

static void convert(struct fmt *f, int nch) {
    CmpSoundHeader *h = make(f, nch, 0);
    SoundComponentData in, out;
    SoundConverter sc = 0;
    OSErr e;
    static short buf[1 << 18];
    unsigned long fr = 0, by = 0, i, sum = 0;
    int peak = 0;
    memset(&in, 0, sizeof in);
    in.format = f->fmt;
    in.numChannels = nch;
    in.sampleSize = f->bits;
    in.sampleRate = rate22050hz;
    out = in;
    out.format = k16BitBigEndianFormat;
    out.sampleSize = 16;
    memset(buf, 0, sizeof buf);
    e = SoundConverterOpen(&in, &out, &sc);
    if (!e) e = SoundConverterBeginConversion(sc);
    if (!e) {
        e = SoundConverterConvertBuffer(sc, h->sampleArea, h->numFrames, buf, &fr, &by);
        SoundConverterEndConversion(sc, (char *)buf + by, &i, &i);
    }
    if (sc) SoundConverterClose(sc);
    for (i = 0; i < by / 2 && i < sizeof buf / 2; i++) {
        int v = buf[i] < 0 ? -buf[i] : buf[i];
        sum = sum * 31 + (unsigned short)buf[i];
        if (v > peak) peak = v;
    }
    printf("%-14s %d ch: converter %d, %lu frames, %lu bytes, sum %08lx, peak %d; %d %d %d %d %d %d %d %d\n", f->name,
        nch, e, fr, by, sum, peak, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);
    free(h);
}

static void info(struct fmt *f, int nch) {
    CompressionInfo ci;
    OSErr e;
    memset(&ci, 0x55, sizeof ci);
    ci.recordSize = sizeof ci;
    e = GetCompressionInfo(f->id, f->fmt, nch, f->bits, &ci);
    printf(
        "%-14s %d ch: GetCompressionInfo %d: %lu %08lx id %d, samples/packet %d bytes/packet %d bytes/frame %d bytes/sample %d\n",
        f->name, nch, e, ci.recordSize, ci.format, ci.compressionID, ci.samplesPerPacket, ci.bytesPerPacket,
        ci.bytesPerFrame, ci.bytesPerSample);
}

int main(void) {
    SndChannelPtr ch = 0;
    OSErr e;
    int i, n;
    SndCommand c;
    double t;
    static struct fmt P[] = {{"raw", k8BitOffsetBinaryFormat, 0, 1, 1, 8}, {"NONE 8", kSoundNotCompressed, 0, 1, 1, 8},
        {"NONE 16", kSoundNotCompressed, 0, 1, 2, 16}, {"twos 8", k16BitBigEndianFormat, 0, 1, 1, 8},
        {"twos 16", k16BitBigEndianFormat, fixedCompression, 1, 2, 16},
        {"sowt", k16BitLittleEndianFormat, fixedCompression, 1, 2, 16}};
    for (i = 0; i < 6; i++) {
        info(&P[i], 1);
        info(&P[i], 2);
    }
    for (i = 0; i < N; i++) {
        info(&F[i], 1);
        info(&F[i], 2);
    }
    for (i = 0; i < N; i++) {
        convert(&F[i], 1);
        convert(&F[i], 2);
    }
    e = SndNewChannel(&ch, sampledSynth, initStereo, NewSndCallBackUPP(cb));
    printf("SndNewChannel %d\n", e);
    if (e) return 1;
    /* (the output starting) */
    {
        CmpSoundHeader *h = make(&F[0], 1, 0);
        c.cmd = bufferCmd;
        c.param1 = 0;
        c.param2 = (long)h;
        SndDoCommand(ch, &c, true);
        usleep(900000);
    }
    for (i = 0; i < 2 * N; i++) {
        CmpSoundHeader *h = make(&F[i / 2], 1 + (i & 1), 0);
        t = now();
        c.cmd = bufferCmd;
        c.param1 = 0;
        c.param2 = (long)h;
        e = SndDoCommand(ch, &c, true);
        c.cmd = callBackCmd;
        c.param1 = i + 1;
        c.param2 = 0;
        SndDoCommand(ch, &c, true);
        for (n = 0; n < 300 && g_cb != i + 1; n++) usleep(10000);
        t = now() - t;
        printf("%-14s %d ch: bufferCmd %d, callback %d, half a second %s\n", F[i / 2].name, 1 + (i & 1), e,
            g_cb == i + 1, t > .25 && t < .9 ? "yes" : "no");
        if (getenv("SNDCOMP_TIME")) fprintf(stderr, "%.2f s\n", t);
        usleep(150000);
        free(h);
    }
    for (i = 0; i < N; i++) {
        long sz;
        CmpSoundHeader *h = make(&F[i], 1, &sz);
        Handle r = NewHandleClear(14 + sz);
        short *s = (short *)*r;
        s[0] = 2;
        s[1] = 0;
        s[2] = 1;
        s[3] = (short)(bufferCmd | 0x8000);
        s[4] = 0;
        s[5] = 0;
        s[6] = 14;
        memcpy(*r + 14, h, sz);
        HLock(r);
        t = now();
        e = SndPlay(0, (SndListHandle)r, false);
        t = now() - t;
        printf("%-14s SndPlay %d, half a second %s\n", F[i].name, e, t > .25 && t < 1.5 ? "yes" : "no");
        DisposeHandle(r);
        free(h);
    }
    SndDisposeChannel(ch, true);
    return 0;
}
