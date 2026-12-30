/* auq: Audio Units in the process, offline - the components of each type (counted by manufacturer 'appl'),
   AudioUnitGetPropertyInfo of parameters, and a 440 Hz sine rendered through Apple's effect units (lowpass,
   highpass, delay, dynamics processor, peak limiter, matrix reverb) by calling AudioUnitRender with a render
   callback as input: output RMS and peak per unit, rounded. gcc -arch ppc -O1 -o auq auq.c -framework AudioUnit
   -framework CoreServices -framework AudioToolbox */
#include <AudioUnit/AudioUnit.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

#define FR 512
static double ph;

static OSStatus src(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    UInt32 i, b;
    float *l = io->mBuffers[0].mData;
    for (i = 0; i < n; i++) {
        l[i] = (float)(0.5 * sin(ph));
        ph += 2 * M_PI * 440 / 44100;
    }
    for (b = 1; b < io->mNumberBuffers; b++) memcpy(io->mBuffers[b].mData, l, n * 4);
    return 0;
}

static void count(OSType type, const char *nm) {
    ComponentDescription d = {type, 0, 0, 0, 0};
    Component c = NULL;
    int n = 0, appl = 0;
    while ((c = FindNextComponent(c, &d))) {
        ComponentDescription g;
        GetComponentInfo(c, &g, NULL, NULL, NULL);
        n++;
        if (g.componentManufacturer == 'appl') appl++;
    }
    printf("%-14s %s, Apple's %d\n", nm, n ? "some" : "none", appl);
}

static void run(OSType sub, const char *nm) {
    ComponentDescription d = {kAudioUnitType_Effect, sub, kAudioUnitManufacturer_Apple, 0, 0};
    Component c = FindNextComponent(NULL, &d);
    AudioUnit u;
    OSStatus e;
    UInt32 sz;
    int k, i;
    if (!c) {
        printf("%-16s not found\n", nm);
        return;
    }
    e = OpenAComponent(c, &u);
    if (e) {
        printf("%-16s open %d\n", nm, (int)e);
        return;
    }
    AudioStreamBasicDescription f = {44100, kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved, 4, 1, 4, 2, 32, 0};
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f, sizeof f);
    UInt32 mx = FR;
    AudioUnitSetProperty(u, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &mx, sizeof mx);
    AURenderCallbackStruct cb = {src, NULL};
    AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
    e = AudioUnitInitialize(u);
    sz = 0;
    AudioUnitGetPropertyInfo(u, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &sz, NULL);
    float buf[2][FR];
    AudioBufferList *bl = (AudioBufferList *)alloca(sizeof(AudioBufferList) + sizeof(AudioBuffer));
    AudioTimeStamp ts;
    memset(&ts, 0, sizeof ts);
    ts.mFlags = kAudioTimeStampSampleTimeValid;
    double sum = 0, peak = 0;
    long n = 0;
    ph = 0;
    for (k = 0; k < 172 && !e; k++) { /* 2 s */
        AudioUnitRenderActionFlags fl = 0;
        bl->mNumberBuffers = 2;
        for (i = 0; i < 2; i++) {
            bl->mBuffers[i].mNumberChannels = 1;
            bl->mBuffers[i].mDataByteSize = FR * 4;
            bl->mBuffers[i].mData = buf[i];
        }
        e = AudioUnitRender(u, &fl, &ts, 0, FR, bl);
        ts.mSampleTime += FR;
        if (k >= 86)
            for (i = 0; i < FR; i++) {
                double v = ((float *)bl->mBuffers[0].mData)[i];
                sum += v * v;
                if (fabs(v) > peak) peak = fabs(v);
                n++;
            }
    }
    printf("%-16s init/render %d, parameters %lu, second second: rms %.2f peak %.2f\n", nm, (int)e,
        (unsigned long)(sz / 4), n ? sqrt(sum / n) : 0, peak);
    AudioUnitUninitialize(u);
    CloseComponent(u);
}

int main(void) {
    count(kAudioUnitType_Output, "output");
    count(kAudioUnitType_Effect, "effects");
    count(kAudioUnitType_MusicDevice, "instruments");
    count(kAudioUnitType_FormatConverter, "converters");
    count(kAudioUnitType_Mixer, "mixers");
    count(kAudioUnitType_Generator, "generators");
    run(kAudioUnitSubType_LowPassFilter, "lowpass");
    run(kAudioUnitSubType_HighPassFilter, "highpass");
    run(kAudioUnitSubType_BandPassFilter, "bandpass");
    run(kAudioUnitSubType_Delay, "delay");
    run(kAudioUnitSubType_DynamicsProcessor, "dynamics");
    run(kAudioUnitSubType_PeakLimiter, "peak limiter");
    run(kAudioUnitSubType_MatrixReverb, "matrix reverb");
    run(kAudioUnitSubType_GraphicEQ, "graphic EQ");
    run(kAudioUnitSubType_ParametricEQ, "parametric EQ");
    printf("done\n");
    return 0;
}
