/* aqq: audio without sound reaching a device: AudioQueue offline rendering (a 1 kHz sine through
   AudioQueueOfflineRender, frames and peak), an AUGraph of a converter into a generic output rendered by hand,
   MusicSequence built in memory (tracks, events, tempo, length, beats to seconds) and saved as MIDI data,
   AudioFormat queries (encode formats, format info for AAC). Facts only. */
#include <AudioToolbox/AudioToolbox.h>
#include <CoreServices/CoreServices.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_phase;

static void fill(void *ud, AudioQueueRef q, AudioQueueBufferRef b) {
    SInt16 *s = (SInt16 *)b->mAudioData;
    UInt32 n = b->mAudioDataBytesCapacity / 2, i;
    for (i = 0; i < n; i++, g_phase++) s[i] = (SInt16)(8000 * sin(2 * M_PI * 1000 * g_phase / 44100.0));
    b->mAudioDataByteSize = n * 2;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static OSStatus render_cb(
    void *ud, AudioUnitRenderActionFlags *f, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *io) {
    UInt32 i;
    Float32 *d = (Float32 *)io->mBuffers[0].mData;
    for (i = 0; i < frames; i++) d[i] = (i % 100) / 100.0f;
    return 0;
}

int main(void) {
    AudioStreamBasicDescription fmt = {44100, kAudioFormatLinearPCM,
        kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked | kLinearPCMFormatFlagIsBigEndian, 2, 1, 2,
        1, 16, 0};
    AudioQueueRef q;
    OSStatus e;
    int i;
    e = AudioQueueNewOutput(&fmt, fill, NULL, NULL, NULL, 0, &q);
    printf("AudioQueueNewOutput %ld\n", (long)e);
    AudioQueueBufferRef bufs[3];
    for (i = 0; i < 3; i++) {
        AudioQueueAllocateBuffer(q, 4096, &bufs[i]);
        fill(NULL, q, bufs[i]);
    }
    AudioStreamBasicDescription off = fmt;
    AudioChannelLayout lay;
    memset(&lay, 0, sizeof lay);
    lay.mChannelLayoutTag = kAudioChannelLayoutTag_Mono;
    e = AudioQueueSetOfflineRenderFormat(q, &off, &lay);
    printf("SetOfflineRenderFormat %ld\n", (long)e);
    e = AudioQueueStart(q, NULL);
    printf("AudioQueueStart %ld\n", (long)e);
    AudioQueueBufferRef ob;
    AudioQueueAllocateBuffer(q, 8192, &ob);
    AudioTimeStamp ts;
    memset(&ts, 0, sizeof ts);
    ts.mFlags = kAudioTimeStampSampleTimeValid;
    ts.mSampleTime = 0;
    e = AudioQueueOfflineRender(q, &ts, ob, 0);
    printf("offline render priming %ld\n", (long)e);
    UInt32 total = 0;
    int peak = 0;
    for (i = 0; i < 4; i++) {
        e = AudioQueueOfflineRender(q, &ts, ob, 1024);
        UInt32 k, n = ob->mAudioDataByteSize / 2;
        SInt16 *s = (SInt16 *)ob->mAudioData;
        for (k = 0; k < n; k++) {
            int v = s[k] < 0 ? -s[k] : s[k];
            if (v > peak) peak = v;
        }
        total += n;
        ts.mSampleTime += 1024;
    }
    printf("offline render %ld frames %lu peak near 8000 %d\n", (long)e, (unsigned long)total,
        peak > 7900 && peak <= 8000);
    AudioQueueStop(q, true);
    AudioQueueDispose(q, true);

    AUGraph g;
    AUNode outN, convN;
    AudioUnit outU, convU;
    AudioComponentDescription od = {
        kAudioUnitType_Output, kAudioUnitSubType_GenericOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponentDescription cd = {
        kAudioUnitType_FormatConverter, kAudioUnitSubType_AUConverter, kAudioUnitManufacturer_Apple, 0, 0};
    NewAUGraph(&g);
    AUGraphAddNode(g, &od, &outN);
    AUGraphAddNode(g, &cd, &convN);
    e = AUGraphOpen(g);
    AUGraphNodeInfo(g, outN, NULL, &outU);
    AUGraphNodeInfo(g, convN, NULL, &convU);
    AudioStreamBasicDescription f32 = {44100, kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved, 4, 1, 4, 1, 32, 0};
    AudioStreamBasicDescription f22 = f32;
    f22.mSampleRate = 22050;
    AudioUnitSetProperty(convU, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f22, sizeof f22);
    AudioUnitSetProperty(convU, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f32, sizeof f32);
    AudioUnitSetProperty(outU, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f32, sizeof f32);
    AudioUnitSetProperty(outU, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f32, sizeof f32);
    AURenderCallbackStruct cb = {render_cb, NULL};
    AUGraphSetNodeInputCallback(g, convN, 0, &cb);
    AUGraphConnectNodeInput(g, convN, 0, outN, 0);
    printf("AUGraphOpen %ld Initialize %ld\n", (long)e, (long)AUGraphInitialize(g));
    Float32 data[512];
    AudioBufferList abl;
    abl.mNumberBuffers = 1;
    abl.mBuffers[0].mNumberChannels = 1;
    abl.mBuffers[0].mDataByteSize = sizeof data;
    abl.mBuffers[0].mData = data;
    AudioUnitRenderActionFlags fl = 0;
    AudioTimeStamp t2;
    memset(&t2, 0, sizeof t2);
    t2.mFlags = kAudioTimeStampSampleTimeValid;
    e = AudioUnitRender(outU, &fl, &t2, 0, 512, &abl);
    float mx = 0;
    for (i = 0; i < 512; i++)
        if (data[i] > mx) mx = data[i];
    printf("generic output render %ld bytes %lu max below 1 %d above 0.5 %d\n", (long)e,
        (unsigned long)abl.mBuffers[0].mDataByteSize, mx < 1.0f, mx > 0.5f);
    UInt32 nn = 0;
    AUGraphGetNodeCount(g, &nn);
    printf("graph nodes %lu\n", (unsigned long)nn);
    DisposeAUGraph(g);

    MusicSequence seq;
    MusicTrack tr, tempo;
    NewMusicSequence(&seq);
    MusicSequenceNewTrack(seq, &tr);
    for (i = 0; i < 8; i++) {
        MIDINoteMessage m = {0, 60 + i, 100, 0, 0.5};
        MusicTrackNewMIDINoteEvent(tr, i * 0.5, &m);
    }
    MusicSequenceGetTempoTrack(seq, &tempo);
    MusicTrackNewExtendedTempoEvent(tempo, 0, 120);
    MusicTrackNewExtendedTempoEvent(tempo, 2, 60);
    UInt32 ntr = 0;
    MusicSequenceGetTrackCount(seq, &ntr);
    MusicTimeStamp len = 0;
    UInt32 sz = sizeof len;
    MusicTrackGetProperty(tr, kSequenceTrackProperty_TrackLength, &len, &sz);
    Float64 secs = 0;
    MusicSequenceGetSecondsForBeats(seq, 4.0, &secs);
    printf("sequence tracks %lu length %.2f beats 4 -> %.2f s\n", (unsigned long)ntr, len, secs);
    MusicEventIterator it;
    NewMusicEventIterator(tr, &it);
    Boolean has = 0;
    int count = 0;
    MusicEventIteratorHasCurrentEvent(it, &has);
    while (has) {
        count++;
        MusicEventIteratorNextEvent(it);
        MusicEventIteratorHasCurrentEvent(it, &has);
    }
    DisposeMusicEventIterator(it);
    printf("events %d\n", count);
    CFDataRef midi = NULL;
    e = MusicSequenceFileCreateData(seq, kMusicSequenceFile_MIDIType, 0, 480, &midi);
    printf("MIDI data %ld %d starts MThd %d\n", (long)e, midi && CFDataGetLength(midi) > 50,
        midi && !memcmp(CFDataGetBytePtr(midi), "MThd", 4));
    MusicSequence seq2;
    NewMusicSequence(&seq2);
    e = MusicSequenceFileLoadData(seq2, midi, kMusicSequenceFile_MIDIType, 0);
    UInt32 ntr2 = 0;
    MusicSequenceGetTrackCount(seq2, &ntr2);
    printf("MIDI data loaded %ld tracks %lu\n", (long)e, (unsigned long)ntr2);
    if (midi) CFRelease(midi);
    DisposeMusicSequence(seq);
    DisposeMusicSequence(seq2);

    UInt32 psz = 0;
    AudioFormatGetPropertyInfo(kAudioFormatProperty_EncodeFormatIDs, 0, NULL, &psz);
    UInt32 ids[256];
    UInt32 isz = psz < sizeof ids ? psz : sizeof ids;
    AudioFormatGetProperty(kAudioFormatProperty_EncodeFormatIDs, 0, NULL, &isz, ids);
    int hasAAC = 0, hasIMA = 0;
    for (i = 0; i < (int)(isz / 4); i++) {
        if (ids[i] == kAudioFormatMPEG4AAC) hasAAC = 1;
        if (ids[i] == kAudioFormatAppleIMA4) hasIMA = 1;
    }
    printf("encoders some %d AAC %d IMA4 %d\n", isz > 8, hasAAC, hasIMA);
    AudioStreamBasicDescription aac;
    memset(&aac, 0, sizeof aac);
    aac.mFormatID = kAudioFormatMPEG4AAC;
    aac.mSampleRate = 44100;
    aac.mChannelsPerFrame = 2;
    UInt32 asz = sizeof aac;
    e = AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, 0, NULL, &asz, &aac);
    printf("AAC format info %ld frames per packet %lu\n", (long)e, (unsigned long)aac.mFramesPerPacket);
    return 0;
}
