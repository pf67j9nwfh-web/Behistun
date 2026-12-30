/* afq: audio files and codecs in the guest - ExtAudioFile writes a 1 s 440 Hz stereo tone as AIFF, WAVE, CAF
   (Apple Lossless), M4A (AAC) and CAF (IMA4), reads each back as float, prints frame count and checksum / RMS;
   AudioFileGetGlobalInfo type counts; AudioConverter sample-rate conversion 44.1k -> 48k.
   gcc -arch ppc -o afq afq.c -framework AudioToolbox -framework CoreFoundation -lz */
#include <AudioToolbox/AudioToolbox.h>
#include <stdio.h>
#include <math.h>
#include <unistd.h>
#include <zlib.h>
#define SR 44100.0
#define N 44100

static AudioStreamBasicDescription fl(double sr) {
    AudioStreamBasicDescription d;
    memset(&d, 0, sizeof d);
    d.mSampleRate = sr;
    d.mFormatID = kAudioFormatLinearPCM;
    d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian;
    d.mChannelsPerFrame = 2;
    d.mBitsPerChannel = 32;
    d.mBytesPerFrame = d.mBytesPerPacket = 8;
    d.mFramesPerPacket = 1;
    return d;
}

static float buf[N * 2 + 8192], back[N * 2 * 2 + 16384];

static void one(const char *name, AudioFileTypeID ft, AudioStreamBasicDescription f, int lossless) {
    char path[256];
    CFURLRef u;
    ExtAudioFileRef x;
    AudioStreamBasicDescription c = fl(SR);
    AudioBufferList bl;
    UInt32 n, tot = 0;
    OSStatus e;
    double rms = 0;
    SInt64 len = 0;
    UInt32 sz = sizeof len;
    snprintf(path, sizeof path, "/tmp/afq.%d.%s", (int)getpid(), name);
    u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)path, strlen(path), false);
    e = ExtAudioFileCreateWithURL(u, ft, &f, 0, kAudioFileFlags_EraseFile, &x);
    if (e) {
        printf("%s create %d\n", name, (int)e);
        return;
    }
    ExtAudioFileSetProperty(x, kExtAudioFileProperty_ClientDataFormat, sizeof c, &c);
    bl.mNumberBuffers = 1;
    bl.mBuffers[0].mNumberChannels = 2;
    bl.mBuffers[0].mData = buf;
    bl.mBuffers[0].mDataByteSize = N * 8;
    e = ExtAudioFileWrite(x, N, &bl);
    ExtAudioFileDispose(x);
    if (e) {
        printf("%s write %d\n", name, (int)e);
        return;
    }
    ExtAudioFileOpenURL(u, &x);
    ExtAudioFileSetProperty(x, kExtAudioFileProperty_ClientDataFormat, sizeof c, &c);
    ExtAudioFileGetProperty(x, kExtAudioFileProperty_FileLengthFrames, &sz, &len);
    for (;;) {
        n = 4096;
        bl.mBuffers[0].mData = back + tot * 2;
        bl.mBuffers[0].mDataByteSize = n * 8;
        if (ExtAudioFileRead(x, &n, &bl) || !n) break;
        tot += n;
        if (tot > N + 8192) break;
    }
    ExtAudioFileDispose(x);
    unlink(path);
    {
        UInt32 i;
        for (i = 0; i < tot * 2; i++) rms += back[i] * back[i];
        rms = sqrt(rms / (tot * 2 ? tot * 2 : 1));
    }
    if (lossless)
        printf("%s frames %u length %lld crc %08lx\n", name, (unsigned)tot, (long long)len,
            crc32(0, (Bytef *)back, tot * 8));
    else
        printf("%s frames>=%d %d rms %.3f\n", name, N, tot >= N, rms);
}

int main(void) {
    int i;
    AudioStreamBasicDescription f;
    for (i = 0; i < N; i++) buf[2 * i] = buf[2 * i + 1] = (float)(0.5 * sin(2 * M_PI * 440 * i / SR));
    memset(&f, 0, sizeof f);
    f.mSampleRate = SR;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = f.mBytesPerPacket = 4;
    f.mFramesPerPacket = 1;
    one("aiff", kAudioFileAIFFType, f, 1);
    f.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    one("wav", kAudioFileWAVEType, f, 1);
    memset(&f, 0, sizeof f);
    f.mSampleRate = SR;
    f.mFormatID = kAudioFormatAppleLossless;
    f.mChannelsPerFrame = 2;
    f.mFormatFlags = 1;
    f.mFramesPerPacket = 4096;
    one("alac.caf", kAudioFileCAFType, f, 1);
    memset(&f, 0, sizeof f);
    f.mSampleRate = SR;
    f.mFormatID = kAudioFormatMPEG4AAC;
    f.mChannelsPerFrame = 2;
    one("m4a", kAudioFileM4AType, f, 0);
    memset(&f, 0, sizeof f);
    f.mSampleRate = SR;
    f.mFormatID = kAudioFormatAppleIMA4;
    f.mChannelsPerFrame = 2;
    f.mFramesPerPacket = 64;
    f.mBytesPerPacket = 68;
    one("ima4.caf", kAudioFileCAFType, f, 0);
    {
        UInt32 sz = 0;
        AudioFileGetGlobalInfoSize(kAudioFileGlobalInfo_ReadableTypes, 0, 0, &sz);
        printf("readable file types %s\n", sz / 4 > 8 ? "many" : "few");
    }
    {
        AudioStreamBasicDescription a = fl(44100), b = fl(48000);
        AudioConverterRef cv;
        UInt32 osz = sizeof(back), isz = 4410 * 8;
        OSStatus e = AudioConverterNew(&a, &b, &cv);
        e = e ? e : AudioConverterConvertBuffer(cv, isz, buf, &osz, back);
        printf("src 44.1k->48k %d out frames %u\n", (int)e, (unsigned)(osz / 8));
    }
    return 0;
}
