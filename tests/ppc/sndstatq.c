/* sndstatq: SndChannelStatus around a callBackCmd, as Build-a-lot loops its music - a buffer and a callBackCmd queued;
   when the callback has come, is the channel busy? (then a new buffer: busy again; and the callback with a second
   buffer queued behind it: still busy).
   Build (Snow Leopard): gcc -arch ppc -O1 -o sndstatq sndstatq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static volatile int g_cb;

static pascal void cb(SndChannelPtr chan, SndCommand *cmd) {
    (void)chan;
    if (cmd->cmd == callBackCmd) g_cb = cmd->param1;
}

static int busy(SndChannelPtr ch) {
    SCStatus st;
    OSErr e = SndChannelStatus(ch, sizeof st, &st);
    return e ? -e : st.scChannelBusy;
}

static void queue(SndChannelPtr ch, ExtSoundHeader *h, short tag) {
    SndCommand c;
    c.cmd = bufferCmd;
    c.param1 = 0;
    c.param2 = (long)h;
    SndDoCommand(ch, &c, true);
    c.cmd = callBackCmd;
    c.param1 = tag;
    c.param2 = 0;
    SndDoCommand(ch, &c, true);
}

static int wait_cb(int tag) {
    int n;
    for (n = 0; n < 400 && g_cb != tag; n++) usleep(10000);
    return g_cb == tag;
}

int main(void) {
    /* half a second */
    SndChannelPtr ch = 0;
    OSErr e;
    int frames = 22050 / 2, i;
    ExtSoundHeader *h = calloc(1, sizeof(ExtSoundHeader) + frames * 2),
                   *h2 = calloc(1, sizeof(ExtSoundHeader) + frames * 2);
    short *s = (short *)h->sampleArea, *s2 = (short *)h2->sampleArea;
    for (i = 0; i < frames; i++) {
        s[i] = (short)((i % 50) * 200 - 5000);
        s2[i] = (short)((i % 70) * 150 - 5000);
    }
    h->samplePtr = 0;
    h->numChannels = 1;
    h->sampleRate = rate22050hz;
    h->encode = extSH;
    h->numFrames = frames;
    h->sampleSize = 16;
    *h2 = *h;
    e = SndNewChannel(&ch, sampledSynth, initMono, NewSndCallBackUPP(cb));
    printf("SndNewChannel %d\n", e);
    if (e) return 1;
    printf("idle: busy %d\n", busy(ch));
    queue(ch, h, 1);
    printf("queued: busy %d\n", busy(ch));
    printf("callback 1 came %d, then busy %d\n", wait_cb(1), busy(ch));
    usleep(200000);
    printf("200 ms later: busy %d\n", busy(ch));
    /* two buffers, the callback after the first: busy at that callback (the second still to play) */
    queue(ch, h, 2);
    {
        SndCommand c;
        c.cmd = bufferCmd;
        c.param1 = 0;
        c.param2 = (long)h2;
        SndDoCommand(ch, &c, true);
    }
    printf("callback 2 came %d, then busy %d\n", wait_cb(2), busy(ch));
    usleep(700000);
    printf("700 ms later: busy %d\n", busy(ch));
    /* the Build-a-lot way: at the callback, busy? if not, play again - three times */
    for (i = 3; i < 6; i++) {
        queue(ch, h2, (short)i);
        printf("loop %d: callback came %d, busy %d\n", i, wait_cb(i), busy(ch));
    }
    SndDisposeChannel(ch, true);
    return 0;
}
