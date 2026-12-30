/* audq [dir]: audio formats - for audfmt/sample.wav, sample.flac, sample-opus.caf: AudioFileOpenURL (data
   format, packets), AudioFileOpen (FSRef), ExtAudioFileOpenURL (frames, and 4096 frames read as float). */
#include <CoreServices/CoreServices.h>
#include <AudioToolbox/AudioToolbox.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "audfmt", *f[] = {"sample.wav", "sample.flac", "sample-opus.caf"};
    int i;
    for (i = 0; i < 3; i++) {
        char p[1024];
        CFURLRef u;
        AudioFileID af = 0;
        ExtAudioFileRef ef = 0;
        OSStatus e;
        AudioStreamBasicDescription d;
        UInt32 sz;
        UInt64 np = 0;
        SInt64 nf = 0;
        FSRef r;
        snprintf(p, sizeof p, "%s/%s", dir, f[i]);
        u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)p, strlen(p), false);
        e = AudioFileOpenURL(u, fsRdPerm, 0, &af);
        printf("%s: AudioFileOpenURL %d", f[i], (int)e);
        if (!e) {
            sz = sizeof d;
            AudioFileGetProperty(af, kAudioFilePropertyDataFormat, &sz, &d);
            sz = sizeof np;
            AudioFileGetProperty(af, kAudioFilePropertyAudioDataPacketCount, &sz, &np);
            printf(", %d ch %.0f Hz, packets %s", (int)d.mChannelsPerFrame, d.mSampleRate, np ? "some" : "none");
            AudioFileClose(af);
        }
        printf("\n");
        e = FSPathMakeRef((const UInt8 *)p, &r, NULL);
        if (!e) {
            e = AudioFileOpen(&r, fsRdPerm, 0, &af);
            if (!e) AudioFileClose(af);
        }
        printf("%s: AudioFileOpen %d\n", f[i], (int)e);
        e = ExtAudioFileOpenURL(u, &ef);
        printf("%s: ExtAudioFileOpenURL %d", f[i], (int)e);
        if (!e) {
            AudioStreamBasicDescription cf = {
                44100, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, 8, 1, 8, 2, 32, 0};
            float buf[8192];
            AudioBufferList bl;
            UInt32 n = 4096;
            float peak = 0;
            UInt32 k;
            sz = sizeof nf;
            ExtAudioFileGetProperty(ef, kExtAudioFileProperty_FileLengthFrames, &sz, &nf);
            ExtAudioFileSetProperty(ef, kExtAudioFileProperty_ClientDataFormat, sizeof cf, &cf);
            bl.mNumberBuffers = 1;
            bl.mBuffers[0].mNumberChannels = 2;
            bl.mBuffers[0].mDataByteSize = sizeof buf;
            bl.mBuffers[0].mData = buf;
            e = ExtAudioFileRead(ef, &n, &bl);
            for (k = 0; k < n * 2; k++)
                if (buf[k] > peak) peak = buf[k];
            printf(", frames %s, read %d n %u, peak %.2f", nf > 20000 ? "about 22050" : "other", (int)e, (unsigned)n,
                peak);
            ExtAudioFileDispose(ef);
        }
        printf("\n");
        CFRelease(u);
    }
    return 0;
}
