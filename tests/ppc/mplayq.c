/* mplayq: MusicPlayer playing a MusicSequence through the sequence's own AUGraph (DLS synth -> default output);
   a post-render notification on the output measures the synth's level and then silences the buffer. Checks
   the player's time against the tempo, the synth's output (notes on, then quiet after the last note off),
   preroll, stop, and a MIDI file round trip played the same way. */
#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <stdio.h>
#include <unistd.h>
#include <math.h>

static volatile float g_peak;
static volatile int g_renders;

static OSStatus post(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    UInt32 b, i;
    (void)ref;
    (void)ts;
    (void)bus;
    if (!(*fl & kAudioUnitRenderAction_PostRender) || !io) return noErr;
    for (b = 0; b < io->mNumberBuffers; b++) {
        float *p = io->mBuffers[b].mData;
        UInt32 cnt = io->mBuffers[b].mDataByteSize / 4;
        for (i = 0; i < cnt && p; i++) {
            float v = fabsf(p[i]);
            if (v > g_peak) g_peak = v;
        }
        if (p) memset(p, 0, io->mBuffers[b].mDataByteSize);
    }
    (void)n;
    g_renders++;
    return noErr;
}

static AudioUnit output_of(AUGraph g) {
    UInt32 n = 0, i;
    AUGraphGetNodeCount(g, &n);
    for (i = 0; i < n; i++) {
        AUNode node;
        AudioComponentDescription d;
        AudioUnit u;
        AUGraphGetIndNode(g, i, &node);
        AUGraphNodeInfo(g, node, &d, &u);
        if (d.componentType == kAudioUnitType_Output) return u;
    }
    return 0;
}

static void play(MusicSequence seq, const char *label) {
    MusicPlayer pl;
    AUGraph g = 0;
    AudioUnit out;
    MusicTimeStamp t = 0;
    Boolean on = 0;
    float p1, p2;
    int r0;
    NewMusicPlayer(&pl);
    printf("%s: set sequence %d\n", label, (int)MusicPlayerSetSequence(pl, seq));
    printf("  preroll %d\n", (int)MusicPlayerPreroll(pl));
    MusicSequenceGetAUGraph(seq, &g);
    out = g ? output_of(g) : 0;
    printf("  graph %s, output %s, notify %d\n", g ? "yes" : "no", out ? "found" : "none",
        out ? (int)AudioUnitAddRenderNotify(out, post, 0) : -1);
    g_peak = 0;
    r0 = g_renders;
    printf("  start %d\n", (int)MusicPlayerStart(pl));
    MusicPlayerIsPlaying(pl, &on);
    printf("  playing %d\n", on);
    usleep(1000000);
    MusicPlayerGetTime(pl, &t);
    p1 = g_peak;
    printf("  after 1 s: beat %s, synth %s, renders %s\n", t > 1.6 && t < 2.6 ? "about 2" : "wrong",
        p1 > 0.01f ? "sounding" : "silent", g_renders - r0 > 20 ? "yes" : "no");
    fprintf(stderr, "(%s: beat %.2f peak %.3f renders %d)\n", label, t, p1, g_renders - r0);
    usleep(2500000); /* (the notes end at beat 4; the decay) */
    g_peak = 0;
    usleep(500000);
    p2 = g_peak;
    printf("  after the last note: %s\n", p2 < p1 / 4 ? "quiet" : "still loud");
    fprintf(stderr, "(%s: peak after %.4f)\n", label, p2);
    printf("  stop %d\n", (int)MusicPlayerStop(pl));
    MusicPlayerIsPlaying(pl, &on);
    printf("  playing %d\n", on);
    if (out) AudioUnitRemoveRenderNotify(out, post, 0);
    DisposeMusicPlayer(pl);
}

int main(void) {
    MusicSequence seq, seq2;
    MusicTrack tr, tempo;
    CFDataRef midi = 0;
    int i;
    setvbuf(stdout, 0, _IONBF, 0);
    NewMusicSequence(&seq);
    MusicSequenceNewTrack(seq, &tr);
    MusicSequenceGetTempoTrack(seq, &tempo);
    MusicTrackNewExtendedTempoEvent(tempo, 0, 120.0);
    for (i = 0; i < 4; i++) {
        MIDINoteMessage m = {0, (UInt8)(60 + 4 * i), 100, 0, 0.9f};
        MusicTrackNewMIDINoteEvent(tr, i, &m);
    }
    play(seq, "built");
    printf("MIDI data %d\n", (int)MusicSequenceFileCreateData(seq, kMusicSequenceFile_MIDIType, 0, 480, &midi));
    NewMusicSequence(&seq2);
    printf("load %d\n", midi ? (int)MusicSequenceFileLoadData(seq2, midi, kMusicSequenceFile_MIDIType, 0) : -1);
    play(seq2, "loaded");
    if (midi) CFRelease(midi);
    DisposeMusicSequence(seq);
    DisposeMusicSequence(seq2);
    return 0;
}
