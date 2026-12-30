/* acq: the default output device's stream format as the HAL gives it, and AudioConverterNew from common
   file formats (16/24-bit big-endian integer, 32-bit float) to it and to canonical float. */
#include <CoreAudio/CoreAudio.h>
#include <AudioToolbox/AudioToolbox.h>
#include <stdio.h>

static void pr(const char *l, const AudioStreamBasicDescription *d) {
    printf("%s: %.4s flags %08x bytes/pkt %u frames/pkt %u bytes/frame %u ch %u bits %u\n", l,
        (const char *)&d->mFormatID, (unsigned)d->mFormatFlags, (unsigned)d->mBytesPerPacket,
        (unsigned)d->mFramesPerPacket, (unsigned)d->mBytesPerFrame, (unsigned)d->mChannelsPerFrame,
        (unsigned)d->mBitsPerChannel);
}

static AudioStreamBasicDescription pcm(int bits, int isfloat, int ch, double rate) {
    AudioStreamBasicDescription d = {0};
    d.mSampleRate = rate;
    d.mFormatID = kAudioFormatLinearPCM;
    d.mChannelsPerFrame = ch;
    d.mBitsPerChannel = bits;
    d.mFramesPerPacket = 1;
    d.mBytesPerFrame = d.mBytesPerPacket = ch * bits / 8;
    d.mFormatFlags = (isfloat ? kAudioFormatFlagIsFloat : kAudioFormatFlagIsSignedInteger) | kAudioFormatFlagIsPacked |
                     kAudioFormatFlagIsBigEndian;
    return d;
}

static void conv(const char *l, AudioStreamBasicDescription s, AudioStreamBasicDescription d) {
    AudioConverterRef c = 0;
    OSStatus e = AudioConverterNew(&s, &d, &c);
    printf("convert %s: %d\n", l, (int)e);
    if (!e) AudioConverterDispose(c);
}

int main(void) {
    AudioDeviceID dev = 0;
    UInt32 sz = sizeof dev;
    AudioStreamBasicDescription df;
    OSStatus e;
    e = AudioHardwareGetProperty(kAudioHardwarePropertyDefaultOutputDevice, &sz, &dev);
    printf("default output %d %s\n", (int)e, dev ? "some" : "none");
    sz = sizeof df;
    memset(&df, 0, sizeof df);
    e = AudioDeviceGetProperty(dev, 0, false, kAudioDevicePropertyStreamFormat, &sz, &df);
    printf("stream format %d\n", (int)e);
    pr("device", &df);
    df.mSampleRate = 44100;
    conv("int16 BE 44.1k st -> device", pcm(16, 0, 2, 44100), df);
    conv("int24 BE 48k st -> device", pcm(24, 0, 2, 48000), df);
    conv("int16 BE 22k mono -> device", pcm(16, 0, 1, 22050), df);
    conv("float32 BE -> device", pcm(32, 1, 2, 44100), df);
    conv("int24 BE -> float32 BE", pcm(24, 0, 2, 48000), pcm(32, 1, 2, 44100));
    {
        AudioStreamBasicDescription le = pcm(32, 1, 2, 44100);
        le.mFormatFlags &= ~kAudioFormatFlagIsBigEndian;
        conv("int24 BE -> float32 LE", pcm(24, 0, 2, 48000), le);
    }
    {
        AudioStreamBasicDescription ni = pcm(32, 1, 2, 44100);
        ni.mFormatFlags |= kAudioFormatFlagIsNonInterleaved;
        ni.mBytesPerFrame = ni.mBytesPerPacket = 4;
        conv("int24 BE -> float32 BE non-interleaved", pcm(24, 0, 2, 48000), ni);
    }
    return 0;
}
