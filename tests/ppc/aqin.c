/* AudioQueue input: record 2 s of 16-bit 44.1 kHz mono, print buffers and peak level */
#include <AudioToolbox/AudioToolbox.h>
#include <stdio.h>
#include <unistd.h>
static int g_bufs;
static long g_bytes;
static int g_peak;

static void cb(void *ud, AudioQueueRef q, AudioQueueBufferRef b, const AudioTimeStamp *ts, UInt32 n,
    const AudioStreamPacketDescription *pd) {
    short *s = b->mAudioData;
    UInt32 i;
    g_bufs++;
    g_bytes += b->mAudioDataByteSize;
    for (i = 0; i < b->mAudioDataByteSize / 2; i++) {
        int v = s[i] < 0 ? -s[i] : s[i];
        if (v > g_peak) g_peak = v;
    }
    AudioQueueEnqueueBuffer(q, b, 0, 0);
}

int main(void) {
    AudioStreamBasicDescription f = {44100, kAudioFormatLinearPCM,
        kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsBigEndian | kLinearPCMFormatFlagIsPacked, 2, 1, 2,
        1, 16, 0};
    AudioQueueRef q;
    OSStatus e;
    int i;
    AudioQueueBufferRef b;
    e = AudioQueueNewInput(&f, cb, 0, CFRunLoopGetCurrent(), kCFRunLoopCommonModes, 0, &q);
    printf("NewInput %d\n", (int)e);
    if (e) return 1;
    for (i = 0; i < 3; i++) {
        AudioQueueAllocateBuffer(q, 8820, &b);
        AudioQueueEnqueueBuffer(q, b, 0, 0);
    }
    e = AudioQueueStart(q, 0);
    printf("Start %d\n", (int)e);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.0, false);
    AudioQueueStop(q, true);
    printf("buffers %s, bytes %s\n", g_bufs >= 15 ? "ok" : "few", g_bytes >= 150000 ? "ok" : "few");
    fprintf(stderr, "bufs %d bytes %ld peak %d\n", g_bufs, g_bytes, g_peak);
    AudioQueueDispose(q, true);
    return 0;
}
