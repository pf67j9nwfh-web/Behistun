/* a HAL IOProc on the default input device: input buffers arrive */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>
static volatile int g_calls, g_incalls;
static volatile long g_inbytes;

static OSStatus io(AudioDeviceID d, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *it,
    AudioBufferList *out, const AudioTimeStamp *ot, void *cl) {
    g_calls++;
    if (in && in->mNumberBuffers >= 1 && in->mBuffers[0].mDataByteSize && in->mBuffers[0].mData) {
        g_incalls++;
        g_inbytes += in->mBuffers[0].mDataByteSize;
    }
    return 0;
}

int main(void) {
    AudioDeviceID dev = 0;
    UInt32 sz = sizeof dev;
    AudioDeviceIOProcID id = 0;
    OSStatus e;
    e = AudioHardwareGetProperty(kAudioHardwarePropertyDefaultInputDevice, &sz, &dev);
    printf("default input %s (%d)\n", dev ? "found" : "none", (int)e);
    e = AudioDeviceCreateIOProcID(dev, io, 0, &id);
    printf("CreateIOProcID %d\n", (int)e);
    e = AudioDeviceStart(dev, id);
    printf("Start %d\n", (int)e);
    sleep(2);
    AudioDeviceStop(dev, id);
    AudioDeviceDestroyIOProcID(dev, id);
    printf("calls %s, with input %s, input bytes %s\n", g_calls >= 20 ? "ok" : "few", g_incalls >= 20 ? "ok" : "few",
        g_inbytes >= 100000 ? "ok" : "few");
    fprintf(stderr, "calls %d incalls %d bytes %ld\n", g_calls, g_incalls, g_inbytes);
    return 0;
}
