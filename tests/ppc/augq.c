/* augq: an AUGraph (generator callback -> stereo mixer -> converter -> default output), render notifications on
   the output and the mixer, the graph's running state, a node disconnected and connected again while running,
   AudioUnitRender pulled by hand from the mixer. Sound at gain 0 (silent). */
#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <stdio.h>
#include <unistd.h>
#include <math.h>

static volatile int g_cb, g_pre, g_post, g_mpre, g_mpost;
static volatile double g_phase;
static volatile UInt32 g_frames;

static OSStatus gen(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    UInt32 i, b;
    (void)ref;
    (void)fl;
    (void)ts;
    (void)bus;
    for (b = 0; b < io->mNumberBuffers; b++) {
        float *p = io->mBuffers[b].mData;
        for (i = 0; i < n; i++) p[i] = 0.2f * (float)sin(g_phase + i * 2 * M_PI * 440 / 44100.0);
    }
    g_phase += n * 2 * M_PI * 440 / 44100.0;
    g_frames += n;
    g_cb++;
    return noErr;
}

static OSStatus note(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    int which = (int)(long)ref;
    (void)ts;
    (void)bus;
    (void)n;
    (void)io;
    if (*fl & kAudioUnitRenderAction_PreRender) {
        if (which)
            g_mpre++;
        else
            g_pre++;
    }
    if (*fl & kAudioUnitRenderAction_PostRender) {
        if (which)
            g_mpost++;
        else
            g_mpost += 0, g_post++;
    }
    return noErr;
}

static const char *range(int v, int lo, int hi) {
    return v >= lo && v <= hi ? "in range" : "OUT OF RANGE";
}

int main(void) {
    AUGraph g;
    AUNode outn, mixn;
    AudioUnit out, mix;
    AudioComponentDescription od = {
        kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponentDescription md = {
        kAudioUnitType_Mixer, kAudioUnitSubType_StereoMixer, kAudioUnitManufacturer_Apple, 0, 0};
    AURenderCallbackStruct cb = {gen, 0};
    AudioStreamBasicDescription f = {44100, kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved, 4, 1, 4, 2, 32, 0};
    Boolean running = 0;
    OSStatus e;
    UInt32 sz;
    setvbuf(stdout, 0, _IONBF, 0);
    printf("new graph %d\n", (int)NewAUGraph(&g));
    printf("add nodes %d %d\n", (int)AUGraphAddNode(g, &od, &outn), (int)AUGraphAddNode(g, &md, &mixn));
    printf("open %d\n", (int)AUGraphOpen(g));
    AUGraphNodeInfo(g, outn, 0, &out);
    AUGraphNodeInfo(g, mixn, 0, &mix);
    printf("connect %d\n", (int)AUGraphConnectNodeInput(g, mixn, 0, outn, 0));
    printf("mixer input format %d\n",
        (int)AudioUnitSetProperty(mix, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f));
    printf("callback %d\n", (int)AUGraphSetNodeInputCallback(g, mixn, 0, &cb));
    printf("mixer output volume 0: %d\n",
        (int)AudioUnitSetParameter(mix, kStereoMixerParam_Volume, kAudioUnitScope_Output, 0, 0.0f, 0));
    printf("notify out %d, mixer %d\n", (int)AudioUnitAddRenderNotify(out, note, (void *)0),
        (int)AudioUnitAddRenderNotify(mix, note, (void *)1));
    printf("initialize %d\n", (int)AUGraphInitialize(g));
    sz = sizeof f;
    e = AudioUnitGetProperty(out, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, &sz);
    printf("output input format: %d, %.0f Hz, %u ch\n", (int)e, f.mSampleRate, (unsigned)f.mChannelsPerFrame);
    printf("start %d\n", (int)AUGraphStart(g));
    AUGraphIsRunning(g, &running);
    printf("running %d\n", running);
    usleep(1000000);
    {
        int cb1 = g_cb, fr = g_frames;
        printf("1 s: callbacks %s, frames %s (%s)\n", cb1 > 0 ? "yes" : "no", range(fr, 30000, 60000),
            fr ? "pulled" : "none");
        printf("  output notifications pre %s post %s\n", g_pre > 0 && g_pre >= cb1 / 2 ? "yes" : "no",
            g_post > 0 && abs(g_post - g_pre) <= 1 ? "paired" : "no");
        printf("  mixer notifications pre %s post %s\n", g_mpre > 0 ? "yes" : "no",
            g_mpost > 0 && abs(g_mpost - g_mpre) <= 1 ? "paired" : "no");
    }
    /* disconnect the mixer while running: no more callbacks; connect again: they resume */
    printf("disconnect %d update %d\n", (int)AUGraphDisconnectNodeInput(g, outn, 0), (int)AUGraphUpdate(g, 0));
    usleep(300000);
    {
        int c0 = g_cb;
        usleep(500000);
        printf("while disconnected: %s\n", g_cb - c0 <= 2 ? "no callbacks" : "callbacks go on");
    }
    printf("connect %d update %d\n", (int)AUGraphConnectNodeInput(g, mixn, 0, outn, 0), (int)AUGraphUpdate(g, 0));
    {
        int c0 = g_cb;
        usleep(500000);
        printf("connected again: %s\n", g_cb - c0 > 5 ? "callbacks" : "none");
    }
    printf("stop %d\n", (int)AUGraphStop(g));
    AUGraphIsRunning(g, &running);
    printf("running %d\n", running);
    {
        int c0 = g_cb;
        usleep(300000);
        printf("after stop: %s\n", g_cb - c0 <= 1 ? "quiet" : "callbacks go on");
    }
    /* the mixer rendered by hand */
    {
        AudioBufferList *bl = malloc(sizeof(AudioBufferList) + sizeof(AudioBuffer));
        float l[512], r[512];
        AudioTimeStamp ts = {0};
        AudioUnitRenderActionFlags fl = 0;
        int c0 = g_cb;
        bl->mNumberBuffers = 2;
        bl->mBuffers[0].mNumberChannels = bl->mBuffers[1].mNumberChannels = 1;
        bl->mBuffers[0].mDataByteSize = bl->mBuffers[1].mDataByteSize = sizeof l;
        bl->mBuffers[0].mData = l;
        bl->mBuffers[1].mData = r;
        ts.mSampleTime = 0;
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitSetParameter(mix, kStereoMixerParam_Volume, kAudioUnitScope_Output, 0, 1.0f, 0);
        e = AudioUnitRender(mix, &fl, &ts, 0, 512, bl);
        printf("render by hand %d: callback %s, samples %s\n", (int)e, g_cb > c0 ? "called" : "not",
            fabsf(l[10]) > 0.001f || fabsf(l[11]) > 0.001f ? "there" : "silent");
        free(bl);
    }
    printf("uninitialize %d close %d dispose %d\n", (int)AUGraphUninitialize(g), (int)AUGraphClose(g),
        (int)DisposeAUGraph(g));
    return 0;
}
