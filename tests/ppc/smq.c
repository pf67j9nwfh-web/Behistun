/* smq: Sound Manager playback, quietly (amplitude 1%) - a sampled-sound channel plays a 0.3 s 16-bit buffer
   (bufferCmd) then a callBackCmd arrives; SndChannelStatus while and after; SndPlay of an in-memory 'snd '
   format 1 resource synchronously; SndDoImmediate quietCmd / flushCmd; output volume read; SndSoundManagerVersion.
   gcc -arch ppc -o smq smq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <math.h>
#define N 6615
static volatile int cb;

static void done(SndChannelPtr ch, SndCommand *c) {
    cb = c->param1;
}

static short pcm[N];

int main(void) {
    SndChannelPtr ch = NULL;
    OSErr e;
    ExtSoundHeader h;
    SndCommand c;
    SCStatus st;
    int i;
    NumVersion v = SndSoundManagerVersion();
    for (i = 0; i < N; i++) pcm[i] = (short)(327 * sin(2 * M_PI * 440 * i / 22050.0));
    printf("version %d\n", v.majorRev >= 3);
    e = SndNewChannel(&ch, sampledSynth, initMono, NewSndCallBackUPP(done));
    printf("new channel %d\n", e);
    memset(&h, 0, sizeof h);
    h.samplePtr = (Ptr)pcm;
    h.numChannels = 1;
    h.sampleRate = 22050 << 16;
    h.encode = extSH;
    h.numFrames = N;
    h.sampleSize = 16;
    h.baseFrequency = kMiddleC;
    c.cmd = bufferCmd;
    c.param1 = 0;
    c.param2 = (long)&h;
    e = SndDoCommand(ch, &c, false);
    printf("bufferCmd %d\n", e);
    c.cmd = callBackCmd;
    c.param1 = 77;
    c.param2 = 0;
    SndDoCommand(ch, &c, false);
    memset(&st, 0, sizeof st);
    SndChannelStatus(ch, sizeof st, &st);
    printf("busy while playing %d\n", st.scChannelBusy != 0);
    {
        UInt32 t0 = TickCount();
        while (!cb && TickCount() - t0 < 180) {
            EventRecord ev;
            WaitNextEvent(0, &ev, 1, NULL);
        }
        printf("callback %d\n", cb);
    }
    memset(&st, 0, sizeof st);
    SndChannelStatus(ch, sizeof st, &st);
    printf("busy after %d\n", st.scChannelBusy != 0);
    c.cmd = quietCmd;
    c.param1 = 0;
    c.param2 = 0;
    printf("quiet %d", SndDoImmediate(ch, &c));
    c.cmd = flushCmd;
    printf(" flush %d\n", SndDoImmediate(ch, &c));
    {
        Handle snd = NewHandleClear(20 + sizeof(SoundHeader) + 2000);
        Ptr p = *snd;
        SoundHeader *sh;
        short *sp;
        *(short *)p = 1;
        *(short *)(p + 2) = 1;
        *(short *)(p + 4) = sampledSynth;
        *(long *)(p + 6) = initMono;
        *(short *)(p + 10) = 1;
        *(short *)(p + 12) = bufferCmd | 0x8000;
        *(short *)(p + 14) = 0;
        *(long *)(p + 16) = 20;
        sh = (SoundHeader *)(p + 20);
        sh->length = 2000;
        sh->sampleRate = 22050 << 16;
        sh->encode = stdSH;
        sh->baseFrequency = kMiddleC;
        for (i = 0, sp = 0; i < 2000; i++)
            ((unsigned char *)sh->sampleArea)[i] = (unsigned char)(128 + 2 * sin(i / 5.0));
        (void)sp;
        printf("SndPlay %d\n", SndPlay(NULL, (SndListHandle)snd, false));
    }
    {
        long vol = 0;
        printf("default output volume %d\n", GetDefaultOutputVolume(&vol) == 0);
    }
    printf("dispose %d\n", SndDisposeChannel(ch, true));
    return 0;
}
