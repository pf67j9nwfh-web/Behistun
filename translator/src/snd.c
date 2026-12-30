/* snd.c - the Sound Manager for the guest.

   Snow Leopard's PowerPC CarbonSound cannot reach today's coreaudiod: SndNewChannel fails
   (-2004) and SndPlay with it. SndNewChannel, SndDisposeChannel, SndDoCommand, SndDoImmediate,
   SndChannelStatus, SndPlay, GetCompressionInfo and SysBeep are answered here (hooks on
   CarbonSound, guest.c's table).

   All channels are mixed into one native default output unit (44.1 kHz float stereo). A
   bufferCmd's samples are read from guest memory while they play (apps that stream through a
   ring queue a segment before they fill it); a stream of small buffers refilled from callbacks
   has its samples copied when queued. callBackCmd callbacks are guest code: as on the real
   Sound Manager (interrupt time) they run on a thread of their own, a guest thread started with
   the guest's pthread_create running this stub:
       +0   bcl 20,31,.+4     LR = +4
       +4   (H_SNDWAIT)       wait for a callback: r3 = the channel, r4 = the SndCommand,
       +8   blr                 r12 = the callback, LR = +12 (none within 1 s: LR stays +4)
       +12  mtctr r12
       +16  bctrl             the callback
       +20  (H_SNDDONE)       commands it inserted into the channel's queue run; LR = +4
       +24  blr
   SndDisposeChannel waits for a callback in flight and drops the channel's undelivered ones.
   After 10 s of silence (PPCX_SND_IDLE_SECS) the output unit stops; the next call starts it.
   PPCX_NO_SND=1 leaves the guest Sound Manager alone; PPCX_SNDTRACE=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <AudioUnit/AudioUnit.h>
#include <AudioToolbox/AudioToolbox.h>

#define H_SNDWAIT 0x2ffbu
#define H_SNDDONE 0x2ffau
#define OUTRATE 44100.0
#define EARLY (OUTRATE * 0.06) /* callbacks fire this many frames before the audio before them ends */
#define MAXPEND 1024
#define STALL (OUTRATE * 0.10)

static int snd_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SNDTRACE") ? (atoi(getenv("PPCX_SNDTRACE")) > 1 ? 2 : 1) : 0;
    return t;
}

/* PPCX_SNDTRACE=2: every command, callback and status answer, with the time (a channel's whole story) */
static double snd_t(void) {
    static double t0;
    struct timeval tv;
    double t;
    gettimeofday(&tv, 0);
    t = tv.tv_sec + tv.tv_usec / 1e6;
    if (!t0) t0 = t;
    return t - t0;
}

int snd_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("PPCX_NO_SND") ? 0 : 1;
    return on;
}

typedef struct item {
    struct item *next;
    int kind; /* 0 audio, 1 callback, 2 wait (silence) */
    float *pcm; /* interleaved stereo, or 0: read src at play time */
    u32 frames;
    double rate, pos;
    u16 cmd;
    short p1;
    u32 p2;
    u32 src;
    unsigned char nch, bits, sgn, le;
    unsigned char imm; /* a bufferCmd sent with SndDoImmediate */
} item_t;

static inline float sample_at(const item_t *it, u32 frame, int ch) {
    u32 idx = frame * it->nch + (it->nch == 2 ? (u32)ch : 0);
    if (it->bits == 8) {
        unsigned char b = (*(u8 *)GPTR(it->src + idx));
        return it->sgn ? (signed char)b / 128.f : ((int)b - 128) / 128.f;
    } else {
        u16 w;
        memcpy(&w, (u8 *)GPTR(it->src + 2 * idx), 2);
        return (short)(it->le ? w : __builtin_bswap16(w)) / 32768.f;
    }
}

typedef struct chan {
    struct chan *next;
    u32 guest, cbfn;
    int ours; /* the guest SndChannel record was allocated here */
    item_t *head, *tail;
    u32 volword, amp, ratemul, nqueued, npend;
    unsigned long pend_frames;
    float gm;
    int stream;
    u32 lasthdr, reuse;
    /* its last command, a callBackCmd, has fired: only the audio's tail is left */
    int drained;
} chan_t;

typedef struct {
    u32 guest, fn;
    u16 cmd;
    short p1;
    u32 p2;
} pend_t;

static pthread_mutex_t g_snd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_snd_cond = PTHREAD_COND_INITIALIZER;
static chan_t *g_chans;
static item_t *g_garbage;
static pend_t g_pend[MAXPEND];
static volatile u32 g_npend;
static AudioUnit g_output_unit;
static int g_au_state; /* 0 not tried, 1 running, -1 failed */
static unsigned long g_bufs, g_ncallbacks, g_renders, g_ngaps;
static volatile unsigned long g_quiet;
static volatile int g_paused, g_pause_req;
static pthread_mutex_t g_run_mx = PTHREAD_MUTEX_INITIALIZER;

static unsigned long idle_frames(void) {
    static long f = -1;
    if (f < 0) {
        const char *e = getenv("PPCX_SND_IDLE_SECS");
        f = (long)((e ? atof(e) : 10.0) * OUTRATE);
        if (f < 0) f = 0;
    }
    return (unsigned long)f;
}

static void pause_fn(void *a) {
    (void)a;
    pthread_mutex_lock(&g_run_mx);
    if (!g_paused && idle_frames() && g_quiet >= idle_frames() && !AudioOutputUnitStop(g_output_unit)) {
        g_paused = 1;
        if (snd_trace_on()) fprintf(stderr, "[snd] output stopped (silent)\n");
    }
    g_pause_req = 0;
    pthread_mutex_unlock(&g_run_mx);
}

static void wake_mixer(void) {
    pthread_mutex_lock(&g_run_mx);
    g_quiet = 0;
    if (g_paused && !AudioOutputUnitStart(g_output_unit)) {
        g_paused = 0;
        if (snd_trace_on()) fprintf(stderr, "[snd] output running again\n");
    }
    pthread_mutex_unlock(&g_run_mx);
}

static chan_t *chan_find(u32 guest) {
    chan_t *c;
    for (c = g_chans; c; c = c->next)
        if (c->guest == guest) return c;
    return 0;
}

static void item_discard(item_t *it) {
    it->next = g_garbage;
    g_garbage = it;
}

static void free_garbage(void) { /* g_snd_lock held, not on the mix_output thread */
    item_t *it = g_garbage, *n;
    g_garbage = 0;
    for (; it; it = n) {
        n = it->next;
        free(it->pcm);
        free(it);
    }
}

static void unlink_item(chan_t *c, item_t *prev, item_t *it) {
    if (prev)
        prev->next = it->next;
    else
        c->head = it->next;
    if (c->tail == it) c->tail = prev;
    if (c->nqueued) c->nqueued--;
    item_discard(it);
}

static void item_fire(chan_t *c, item_t *it) {
    /* the callback is the record's callBack field when it fires (CarbonSndPlayDoubleBuffer stores it after
     * SndNewChannel) */
    u32 fn = c->guest ? ld32(c->guest + 8) : 0;
    if (!fn) fn = c->cbfn;
    if (fn && g_npend < MAXPEND) {
        pend_t *p = &g_pend[g_npend];
        p->guest = c->guest;
        p->fn = fn;
        p->cmd = it->cmd;
        p->p1 = it->p1;
        p->p2 = it->p2;
        g_npend++;
        if (!c->npend++) c->pend_frames = 0;
        pthread_cond_signal(&g_snd_cond);
    }
}

static double step_of(chan_t *c, item_t *it) {
    return it->rate * ((double)c->ratemul / 65536.0) / OUTRATE;
}

/* a stream of small buffers (under 1000 frames, the same one three times running): callbacks due 100 ms ahead */
static double stream_early(void) {
    static double v = -1;
    if (v < 0) {
        const char *e = getenv("PPCX_SND_STREAMMS");
        v = (e ? atof(e) : 100.0) * OUTRATE / 1000.0;
        if (v < 0) v = 0;
    }
    return v;
}

static double chan_early(chan_t *c) {
    double s = c->stream ? stream_early() : 0;
    return s > EARLY ? s : EARLY;
}

/* A callBackCmd fires up to EARLY (60 ms; a stream 100 ms) before the audio ahead of it has played. When it was the
   channel's last command, SndChannelStatus says the channel is not busy from then on, as the Sound Manager did once a
   channel had run its last command: Build-a-lot plays its music as one buffer and a callBackCmd, and on the callback
   asks SndChannelStatus - "busy" (the last 60 ms still playing) and it never started the music again. Anything queued
   after clears it. PPCX_NO_SNDDRAIN=1: busy until the last sample, as before. */
static int drain_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_SNDDRAIN");
    return v;
}

static void fire_due(chan_t *c) { /* g_snd_lock held */
    item_t *it, *prev = 0;
    double acc = 0, early = chan_early(c);
    for (it = c->head; it;) {
        if (it->kind == 0) {
            double st = step_of(c, it);
            acc += (it->frames - it->pos) / (st > 0 ? st : 1);
        } else if (it->kind == 2)
            acc += it->frames - it->pos;
        else {
            item_t *nx = it->next;
            if (acc >= early) break;
            if (!nx && drain_on()) c->drained = 1;
            item_fire(c, it);
            unlink_item(c, prev, it);
            it = nx;
            continue;
        }
        if (acc >= early) break;
        prev = it;
        it = it->next;
    }
}

/* ---- mix_output ---- */
static void mix_chan(chan_t *c, float *out, u32 n) {
    u32 f = 0;
    float gl = (float)((c->volword & 0xffff) / 256.0 * c->amp / 255.0);
    float gr = (float)((c->volword >> 16) / 256.0 * c->amp / 255.0);
    float g0 = c->gm, g1 = (c->npend && c->pend_frames >= STALL) ? 0.f : 1.f, gd;
    item_t *it;
    if (c->npend) c->pend_frames += n;
    if (g1 > g0) g1 = g0 + 0.25f > 1.f ? 1.f : g0 + 0.25f;
    gd = (g1 - g0) / (float)n;
    c->gm = g1;
#define GM(f) (g0 + gd * (float)(f))
    while (f < n && (it = c->head)) {
        if (it->kind == 1) {
            item_fire(c, it);
            unlink_item(c, 0, it);
            continue;
        }
        if (it->kind == 2) {
            u32 left = it->frames - (u32)it->pos, k = n - f < left ? n - f : left;
            f += k;
            it->pos += k;
            if ((u32)it->pos >= it->frames) unlink_item(c, 0, it);
            continue;
        }
        {
            double step = step_of(c, it), pos = it->pos;
            const float *s = it->pcm;
            u32 nf = it->frames;
            if (step <= 0) step = 1;
            while (f < n && pos < nf) {
                u32 i = (u32)pos, j = i + 1 < nf ? i + 1 : i;
                float fr = (float)(pos - i), l, r;
                if (s) {
                    l = s[2 * i] + (s[2 * j] - s[2 * i]) * fr;
                    r = s[2 * i + 1] + (s[2 * j + 1] - s[2 * i + 1]) * fr;
                } else {
                    float l0 = sample_at(it, i, 0), r0 = sample_at(it, i, 1);
                    l = l0 + (sample_at(it, j, 0) - l0) * fr;
                    r = r0 + (sample_at(it, j, 1) - r0) * fr;
                }
                out[2 * f] += l * gl * GM(f);
                out[2 * f + 1] += r * gr * GM(f);
                pos += step;
                f++;
            }
            it->pos = pos;
            if (pos >= nf) unlink_item(c, 0, it);
        }
    }
#undef GM
    if (f && f < n) g_ngaps++;
    fire_due(c);
}

/* The output unit's callback: mixes the sounds of all channels into n stereo frames. */
static OSStatus mix_output(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    float *out = (float *)io->mBuffers[0].mData;
    u32 i;
    int k, active = 0;
    chan_t *c;
    (void)ref;
    (void)fl;
    (void)ts;
    (void)bus;
    memset(out, 0, n * 8);
    /* (never block the audio thread long) */
    for (k = 0; pthread_mutex_trylock(&g_snd_lock); k++) {
        if (k >= 200) return noErr;
        usleep(5);
    }
    for (c = g_chans; c; c = c->next) {
        mix_chan(c, out, n);
        if (c->head) active = 1;
    }
    if (g_npend) active = 1;
    pthread_mutex_unlock(&g_snd_lock);
    g_renders++;
    for (i = 0; i < 2 * n; i++) {
        if (out[i] != 0.f) active = 1;
        if (out[i] > 1.f)
            out[i] = 1.f;
        else if (out[i] < -1.f)
            out[i] = -1.f;
    }
    e2e_audio_out(1, out, n);
    if (active)
        g_quiet = 0;
    else if ((g_quiet += n) >= idle_frames() && idle_frames() && !g_paused && !g_pause_req) {
        g_pause_req = 1;
        dispatch_async_f(dispatch_get_global_queue(0, 0), 0, pause_fn);
    }
    return noErr;
}

/* no output device: a silent clock, so channels drain and callbacks come */
static void *null_thread(void *a) {
    static float buf[512 * 2];

    struct {
        UInt32 n;
        AudioBuffer b;
    } bl;

    (void)a;
    for (;;) {
        bl.n = 1;
        bl.b.mNumberChannels = 2;
        bl.b.mDataByteSize = sizeof buf;
        bl.b.mData = buf;
        mix_output(0, 0, 0, 0, 512, (AudioBufferList *)&bl);
        usleep((useconds_t)(512 / OUTRATE * 1e6));
    }
    return 0;
}

/* Makes and starts the output unit at the first sound, or wakes it when it was stopped. A Mac without a sound
   output gets a silent clock, so that the guest's sounds still end. */
static void start_output(void) {
    AudioComponentDescription d = {
        kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioStreamBasicDescription f;
    AURenderCallbackStruct cb = {mix_output, 0};
    AudioComponent comp;
    if (g_au_state) {
        if (g_au_state > 0) wake_mixer();
        return;
    }
    g_au_state = -1;
    memset(&f, 0, sizeof f);
    f.mSampleRate = OUTRATE;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 8;
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = 8;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 32;
    if ((comp = AudioComponentFindNext(0, &d)) && !AudioComponentInstanceNew(comp, &g_output_unit) &&
        !AudioUnitSetProperty(g_output_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) &&
        !AudioUnitSetProperty(
            g_output_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) &&
        !AudioUnitInitialize(g_output_unit) && !AudioOutputUnitStart(g_output_unit)) {
        g_au_state = 1;
        if (snd_trace_on()) fprintf(stderr, "[snd] output unit running at %.0f Hz\n", OUTRATE);
        return;
    }
    {
        pthread_t t;
        fprintf(stderr, "ppcx: [snd] no audio output: a silent clock\n");
        if (!pthread_create(&t, 0, null_thread, 0)) pthread_detach(t);
        g_au_state = 2;
    }
}

/* ---- compressed sounds ----
   A CmpSoundHeader of MACE 3:1 or 6:1, IMA 4:1, u-law, A-law, or 24 bit, 32 bit and float samples was refused (-206:
   the sound did not play). The guest's own SoundConverter (CarbonSound, QuickTime's codecs) decodes it, bit for bit
   what Snow Leopard plays, before the command is queued: guest code can not run under g_snd_lock, so the decoded item
   waits in t_decoded for load_sound(). numFrames counts packets. PPCX_NO_SNDCODEC=1: as before. Test:
   tests/ppc/sndcomp. */
static __thread item_t *t_decoded;

/* a format's packet: samples and bytes per channel, and the size of a sample */
static int snd_packet(u32 fmt, u32 *spp, u32 *bpp, u32 *bits) {
    static const struct {
        u32 fmt;
        unsigned char spp, bpp, bits;
    } t[] = {{'raw ', 1, 1, 8}, {'twos', 1, 2, 16}, {'sowt', 1, 2, 16}, {'MAC3', 6, 2, 8}, {'MAC6', 6, 1, 8},
        {'ima4', 64, 34, 16}, {'ulaw', 1, 1, 16}, {'alaw', 1, 1, 16}, {'in24', 1, 3, 24}, {'in32', 1, 4, 32},
        {'fl32', 1, 4, 32}, {'fl64', 1, 8, 64}};

    unsigned k;
    for (k = 0; k < sizeof t / sizeof *t; k++)
        if (t[k].fmt == fmt) {
            *spp = t[k].spp;
            *bpp = t[k].bpp;
            *bits = t[k].bits;
            return 1;
        }
    return 0;
}

static u32 cmp_format(u32 h) { /* the format, or 0: samples load_sound() reads itself */
    u32 fmt = ld32(h + 40);
    short id = (short)ld16(h + 56);
    if ((*(u8 *)GPTR(h + 20)) != 0xFE) return 0;
    if (id == 3) return 'MAC3';
    if (id == 4) return 'MAC6';
    return fmt == 'twos' || fmt == 'sowt' || fmt == 'raw ' || fmt == 'NONE' || fmt == 0 ? 0 : fmt;
}

/* Decodes a sound (header h) in a compressed format with the guest's Sound Converter and keeps the samples for the
   channel that is about to play it (t_decoded). */
static void predecode(cpu_t *c, u32 h) {
    static u32 f_open, f_begin, f_conv, f_end, f_close;
    static int off = -1;
    u32 mk, s;
    ga_t a[6];
    u32 fmt, sp, nch, n, data;
    ga_t out;
    u32 cap, fr, by, by2 = 0, err, sc, spp, bpp, bits, k;
    item_t *it;
    if (off < 0) off = getenv("PPCX_NO_SNDCODEC") != 0;
    if (t_decoded) {
        free(t_decoded->pcm);
        free(t_decoded);
        t_decoded = 0;
    }
    if (off || !h || !mem_mapped(h, 64) || !(fmt = cmp_format(h))) return;
    sp = ld32(h);
    nch = ld32(h + 4);
    n = ld32(h + 22);
    data = sp ? sp : h + 64;
    if (nch < 1 || nch > 2 || !n || !ld32(h + 8)) return;
    if (!f_open) {
        f_begin = guest_sym("CarbonSound", "_SoundConverterBeginConversion");
        f_conv = guest_sym("CarbonSound", "_SoundConverterConvertBuffer");
        f_end = guest_sym("CarbonSound", "_SoundConverterEndConversion");
        f_close = guest_sym("CarbonSound", "_SoundConverterClose");
        f_open = guest_sym("CarbonSound", "_SoundConverterOpen");
    }
    if (!f_open || !f_begin || !f_conv || !f_end || !f_close) return;
    if (!snd_packet(fmt, &spp, &bpp, &bits)) return;
    if (n > 50000000 / spp || !mem_mapped(data, n * bpp * nch)) return;
    cap = n * spp * nch * 2 + 0x10000;
    if (!(out = mem_alloc(0, cap, MEM_ANYWHERE))) return;
    mk = guest_scratch_mark();
    s = guest_scratch(80);
    memset((u8 *)GPTR(s), 0, 80);
    /* two SoundComponentData (28 bytes each), the converter, frames, bytes */
    for (k = 0; k < 2; k++) {
        u32 d = s + 28 * k;
        st32(d + 4, k ? 'twos' : fmt);
        st16(d + 8, (u16)nch);
        st16(d + 10, (u16)(k ? 16 : bits));
        st32(d + 12, ld32(h + 8));
    }
    a[0] = s;
    a[1] = s + 28;
    a[2] = s + 56;
    err = guest_call(c, f_open, 3, a) & 0xffff;
    sc = ld32(s + 56);
    fr = by = 0;
    if (!err && sc) {
        a[0] = sc;
        err = guest_call(c, f_begin, 1, a) & 0xffff;
        if (!err) {
            a[0] = sc;
            a[1] = data;
            a[2] = n;
            a[3] = out;
            a[4] = s + 60;
            a[5] = s + 64;
            err = guest_call(c, f_conv, 6, a) & 0xffff;
            by = ld32(s + 64);
            if (!err && by < cap) {
                a[0] = sc;
                a[1] = out + by;
                a[2] = s + 60;
                a[3] = s + 64;
                st32(s + 64, 0);
                guest_call(c, f_end, 4, a);
                by2 = ld32(s + 64);
            }
        }
        a[0] = sc;
        guest_call(c, f_close, 1, a);
    }
    guest_scratch_release(mk);
    by += by2;
    fr = by / 2 / nch;
    if (!err && by <= cap && fr && (it = calloc(1, sizeof *it))) {
        if ((it->pcm = malloc((size_t)fr * 8))) {
            for (k = 0; k < fr; k++) {
                it->pcm[2 * k] = (short)ld16(out + 2 * nch * k) / 32768.f;
                it->pcm[2 * k + 1] = nch == 2 ? (short)ld16(out + 4 * k + 2) / 32768.f : it->pcm[2 * k];
            }
            it->frames = fr;
            it->rate = ld32(h + 8) / 65536.0;
            it->src = h;
            it->nch = 2;
            it->bits = 16;
            t_decoded = it;
        } else
            free(it);
    }
    if (snd_trace_on() || err)
        fprintf(stderr, "ppcx: [snd] %c%c%c%c, %u packet(s) of %u channel(s) -> %u frames (%d)\n", fmt >> 24,
            fmt >> 16 & 255, fmt >> 8 & 255, fmt & 255, n, nch, fr, (short)err);
    mem_free(out, cap);
}

/* ---- sound header -> item ---- */
static item_t *load_sound(u32 h) {
    u32 sp = ld32(h), nch = 1, frames, bits = 8, fmt = 0, data;
    unsigned char enc = (*(u8 *)GPTR(h + 20));
    double rate = ld32(h + 8) / 65536.0;
    int sgn = 0, le = 0;
    item_t *it;
    if ((it = t_decoded)) {
        t_decoded = 0;
        if (it->src == h) return it;
        free(it->pcm);
        free(it);
    }
    if (enc == 0x00) {
        frames = ld32(h + 4);
        data = sp ? sp : h + 22;
    } else if (enc == 0xFF || enc == 0xFE) {
        nch = ld32(h + 4);
        frames = ld32(h + 22);
        data = sp ? sp : h + 64;
        if (enc == 0xFF)
            bits = ld16(h + 48);
        else {
            fmt = ld32(h + 40);
            bits = ld16(h + 62);
            if (cmp_format(h)) {
                fprintf(stderr, "ppcx: [snd] compressed format %08x not supported\n", cmp_format(h));
                return 0;
            }
            if (fmt == 'twos')
                sgn = 1;
            else if (fmt == 'sowt') {
                sgn = 1;
                le = 1;
            } else
                sgn = 0;
        }
    } else {
        fprintf(stderr, "ppcx: [snd] unknown sound header encode 0x%02x\n", enc);
        return 0;
    }
    if (nch < 1 || nch > 2 || (bits != 8 && bits != 16) || frames > 50000000 || rate <= 0 ||
        !mem_mapped(data, frames * nch * (bits / 8) ? frames * nch * (bits / 8) : 1)) {
        fprintf(stderr, "ppcx: [snd] unsupported header: ch=%u bits=%u frames=%u rate=%g\n", nch, bits, frames, rate);
        return 0;
    }
    if (!(it = calloc(1, sizeof *it))) return 0;
    it->frames = frames;
    it->rate = rate;
    it->src = data;
    it->nch = (unsigned char)nch;
    it->bits = (unsigned char)bits;
    it->sgn = (unsigned char)sgn;
    it->le = (unsigned char)le;
    if (snd_trace_on())
        fprintf(
            stderr, "[snd] header %08x enc=%02x ch=%u bits=%u frames=%u rate=%.1f\n", h, enc, nch, bits, frames, rate);
    return it;
}

static void append(chan_t *c, item_t *it, int front) {
    c->drained = 0;
    if (front) {
        it->next = c->head;
        c->head = it;
        if (!c->tail) c->tail = it;
    } else {
        it->next = 0;
        if (c->tail)
            c->tail->next = it;
        else
            c->head = it;
        c->tail = it;
    }
    c->nqueued++;
}

static void chan_quiet(chan_t *c) {
    if (c->head && c->head->kind != 1) unlink_item(c, 0, c->head);
}

static void flush(chan_t *c) {
    item_t *keep = c->head && c->head->kind == 0 && c->head->pos > 0 ? c->head : 0, *it, *n;
    for (it = keep ? keep->next : c->head; it; it = n) {
        n = it->next;
        item_discard(it);
    }
    if (keep) {
        keep->next = 0;
        c->head = c->tail = keep;
        c->nqueued = 1;
    } else {
        c->head = c->tail = 0;
        c->nqueued = 0;
    }
}

static int cmd_run(chan_t *c, u16 cmd, short p1, u32 p2, int imm) { /* g_snd_lock held; an OSErr */
    item_t *it;
    if (snd_trace_on()) { /* (how many of each command, every 5 s) */
        static unsigned long cnt[2][128];
        static time_t last;
        time_t now = time(0);
        int k;
        if (cmd < 128) cnt[imm ? 1 : 0][cmd]++;
        if (now - last >= 5) {
            last = now;
            fprintf(stderr, "[snd] commands:");
            for (k = 0; k < 128; k++) {
                if (cnt[0][k]) fprintf(stderr, " %d:%lu", k, cnt[0][k]);
                if (cnt[1][k]) fprintf(stderr, " %d!:%lu", k, cnt[1][k]);
            }
            fprintf(stderr, " (queued %u)\n", c->nqueued);
        }
    }
    if (snd_trace_on() > 1 && cmd != 46)
        fprintf(stderr, "[snd2] %8.3f chan %08x %s cmd %u p1 %d p2 %08x (queued %u)\n", snd_t(), c->guest,
            imm ? "imm" : "cmd", cmd, p1, p2, c->nqueued);
    switch (cmd) {
    /* null, available, version/reInit, pause, resume */
    case 0:
    case 24:
    case 25:
    case 8:
    case 9: return 0;
    case 3: chan_quiet(c); return 0;
    case 4: flush(c); return 0;
    case 13: /* callBackCmd */
        if (!(it = calloc(1, sizeof *it))) return -108;
        it->kind = 1;
        it->cmd = cmd;
        it->p1 = p1;
        it->p2 = p2;
        if (imm) {
            item_fire(c, it);
            free(it);
            return 0;
        }
        append(c, it, 0);
        if (c->stream) fire_due(c);
        return 0;
    case 10: /* waitCmd: half-milliseconds */
        if (!(it = calloc(1, sizeof *it))) return -108;
        it->kind = 2;
        it->frames = (u32)((u16)p1 * OUTRATE / 2000.0);
        append(c, it, imm);
        return 0;
    case 80: return 0; /* soundCmd */
    case 81: /* bufferCmd */
        if (!p2) return -50;
        if (!(it = load_sound(p2))) return -206;
        g_bufs++;
        e2e_audio_guest(1, it->frames, it->rate * ((double)c->ratemul / 65536.0));
        if (p2 == c->lasthdr)
            c->reuse++;
        else
            c->reuse = 0;
        c->lasthdr = p2;
        if (!imm && it->frames && it->frames < 1000 && c->reuse >= 2 && stream_early() > 0) c->stream = 1;
        /* The samples are taken now, not when they play: a buffer the app fills again after its callback (which fires
           a little before the sound ends) was played with its next contents - Zoo Tycoon 2's menu music, decoded
           into one 1024-frame buffer again and again, played about twice as fast and broken up. (A long one-shot
           sound, over 1M frames, is still read where it is.) PPCX_SND_BYREF=1: only streams, as before. */
        if (!it->pcm && (c->stream || (it->frames <= (1u << 20) && !getenv("PPCX_SND_BYREF"))) &&
            (it->pcm = malloc((size_t)it->frames * 8))) {
            u32 k;
            for (k = 0; k < it->frames; k++) {
                it->pcm[2 * k] = sample_at(it, k, 0);
                it->pcm[2 * k + 1] = sample_at(it, k, 1);
            }
        }
        if (imm && !getenv("PPCX_SND_IMMCUT")) {
            /* SndDoImmediate(bufferCmd) while a buffer plays: the next buffer, after the one playing (and any sent
               the same way before it) - CarbonSndPlayDoubleBuffer's way of streaming, with a callBackCmd queued
               after each. Cutting the playing buffer off for it played Zoo Tycoon 2's menu music 2.2 times too
               fast and broken up. PPCX_SND_IMMCUT=1: the playing buffer stops, as before. */
            item_t *p = 0, *q = c->head;
            while (q && q->kind == 0 && (q == c->head || q->imm)) {
                p = q;
                q = q->next;
            }
            it->imm = 1;
            if (!p)
                append(c, it, 1);
            else {
                it->next = p->next;
                p->next = it;
                if (c->tail == p) c->tail = it;
                c->nqueued++;
            }
        } else if (imm) {
            chan_quiet(c);
            append(c, it, 1);
        } else
            append(c, it, 0);
        return 0;
    /* ampCmd */
    case 43: c->amp = (u16)p1 > 255 ? 255 : (u16)p1; return 0;
    case 44:
        if (p2) st16(p2, (u16)c->amp);
        return 0;
    /* volumeCmd */
    case 46: c->volword = p2; return 0;
    case 47:
        if (p2) st32(p2, c->volword);
        return 0;
    case 82:
    case 86:
        if (snd_trace_on())
            fprintf(stderr, "[snd] %s %08x (%.4f)\n", cmd == 82 ? "rateCmd" : "rateMultiplierCmd", p2, p2 / 65536.0);
        /* rateCmd, rateMultiplierCmd */
        c->ratemul = p2 ? p2 : 0x10000;
        return 0;
    case 85:
    case 87:
        if (p2) st32(p2, c->ratemul);
        return 0;
    default:
        if (snd_trace_on()) fprintf(stderr, "[snd] command %u (p1=%d p2=%08x) ignored\n", cmd, p1, p2);
        return 0;
    }
}

/* The record's own command queue (qLength +0x1e, qHead +0x20, qTail +0x22, commands from +0x24):
   CarbonSndPlayDoubleBuffer (FMOD 3) writes commands in front of qHead from its callback. Keep
   qHead = qTail = the middle; after each callback run what was inserted. g_snd_lock held. */
static void queue_reset(u32 g) {
    u16 ql = ld16(g + 0x1e), mid;
    if (!ql || ql > 128) {
        ql = 128;
        st16(g + 0x1e, ql);
    }
    mid = ql / 2;
    st16(g + 0x20, mid);
    st16(g + 0x22, mid);
}

static void drain_inserted(chan_t *c) {
    u32 g = c->guest;
    u16 ql, mid, hd;
    int i;
    if (!g) return;
    ql = ld16(g + 0x1e);
    if (!ql || ql > 128) return;
    mid = ql / 2;
    hd = ld16(g + 0x20);
    if (hd >= mid) return;
    for (i = hd; i < mid; i++) {
        u32 e = g + 0x24 + 8 * (u32)i;
        cmd_run(c, ld16(e) & 0x7fff, (short)ld16(e + 2), ld32(e + 4), 0);
    }
    queue_reset(g);
}

/* ---- the callback thread ---- */
static pthread_mutex_t g_callback_lock;
static pthread_once_t g_cbmx_once = PTHREAD_ONCE_INIT;

static void cbmx_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_callback_lock, &a);
    pthread_mutexattr_destroy(&a);
}

static void cb_lock(void) {
    pthread_once(&g_cbmx_once, cbmx_init);
    pthread_mutex_lock(&g_callback_lock);
}

static void cb_unlock(void) {
    pthread_mutex_unlock(&g_callback_lock);
}

static u32 g_stub, g_last;
static volatile int g_thread;

int snd_hostcall(cpu_t *c, u32 n) {
    if (n == H_SNDDONE) { /* the callback returned */
        chan_t *ch;
        pthread_mutex_lock(&g_snd_lock);
        if ((ch = chan_find(g_last))) drain_inserted(ch);
        pthread_mutex_unlock(&g_snd_lock);
        g_ncallbacks++;
        cb_unlock();
        c->lr = g_stub + 4;
        return 0;
    }
    if (n != H_SNDWAIT) return -1;
    c->lr = g_stub + 4;
    for (;;) {
        pend_t p;
        chan_t *ch;
        int alive;
        struct timespec ts;
        struct timeval tv;
        pthread_mutex_lock(&g_snd_lock);
        if (!g_npend) {
            gettimeofday(&tv, 0);
            ts.tv_sec = tv.tv_sec + 1;
            ts.tv_nsec = tv.tv_usec * 1000;
            pthread_cond_timedwait(&g_snd_cond, &g_snd_lock, &ts);
        }
        /* back to the guest now and then */
        if (!g_npend) {
            pthread_mutex_unlock(&g_snd_lock);
            return 0;
        }
        pthread_mutex_unlock(&g_snd_lock);
        cb_lock(); /* delivery atomic with SndDisposeChannel */
        pthread_mutex_lock(&g_snd_lock);
        if (!g_npend) {
            pthread_mutex_unlock(&g_snd_lock);
            cb_unlock();
            continue;
        }
        p = g_pend[0];
        memmove(g_pend, g_pend + 1, (g_npend - 1) * sizeof p);
        g_npend--;
        free_garbage();
        alive = (ch = chan_find(p.guest)) != 0;
        if (ch && ch->npend) ch->npend--;
        pthread_mutex_unlock(&g_snd_lock);
        if (!alive) {
            cb_unlock();
            continue;
        }
        st32(g_stub + 0x40, ((u32)p.cmd << 16) | (u16)p.p1);
        st32(g_stub + 0x44, p.p2);
        g_last = p.guest;
        if (snd_trace_on() && g_ncallbacks < 4)
            fprintf(stderr, "[snd] callback %08x chan=%08x p1=%d p2=%08x\n", p.fn, p.guest, p.p1, p.p2);
        if (snd_trace_on() > 1)
            fprintf(
                stderr, "[snd2] %8.3f chan %08x callback cmd %u p1 %d p2 %08x\n", snd_t(), p.guest, p.cmd, p.p1, p.p2);
        c->gpr[3] = p.guest;
        c->gpr[4] = g_stub + 0x40;
        c->gpr[12] = p.fn;
        c->lr = g_stub + 12;
        return 0;
    }
}

static void start_thread(cpu_t *c) {
    u32 pc;
    ga_t args[4];
    if (g_thread) return;
    if (!(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) && !(pc = guest_sym("libSystem", "_pthread_create")))
        return;
    if (!g_stub && !(g_stub = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return;
    st32(g_stub, 0x429f0005u);
    st32(g_stub + 4, 0x04000000u | H_SNDWAIT);
    st32(g_stub + 8, 0x4e800020u);
    st32(g_stub + 12, 0x7d8903a6u);
    st32(g_stub + 16, 0x4e800421u);
    st32(g_stub + 20, 0x04000000u | H_SNDDONE);
    st32(g_stub + 24, 0x4e800020u);
    args[0] = g_stub + 0x100;
    args[1] = 0;
    args[2] = g_stub;
    args[3] = 0;
    g_thread = 1;
    {
        u32 e = guest_call(c, pc, 4, args);
        if (snd_trace_on() || e) fprintf(stderr, "[snd] callback thread -> %u\n", e);
        if (e) g_thread = 0;
    }
}

/* ---- the calls (hooks: arguments in r3.., hook_skip(result)) ---- */
/* SndNewChannel(SndChannelPtr *chan, short synth, long init, SndCallBackUPP) */
static void new_channel(cpu_t *c, ga_t pp, u32 cb) {
    u32 g = pp ? ld32(pp) : 0;
    chan_t *ch;
    if (!pp || !(ch = calloc(1, sizeof *ch))) {
        hook_skip((u32)-50);
        return;
    }
    start_output();
    start_thread(c);
    if (!g) {
        if (!(g = (u32)mem_alloc(0, 0x1000, MEM_LOW))) {
            free(ch);
            hook_skip((u32)-108);
            return;
        }
        ch->ours = 1;
        st32(pp, g);
        st16(g + 0x1e, 128);
    }
    st32(g + 8, cb);
    queue_reset(g);
    ch->guest = g;
    ch->cbfn = cb;
    ch->volword = 0x01000100;
    ch->amp = 255;
    ch->ratemul = 0x10000;
    pthread_mutex_lock(&g_snd_lock);
    ch->next = g_chans;
    g_chans = ch;
    pthread_mutex_unlock(&g_snd_lock);
    if (snd_trace_on()) fprintf(stderr, "[snd] SndNewChannel cb=%08x -> chan %08x\n", cb, g);
    hook_skip(0);
}

void snd_fix_new(cpu_t *c) {
    new_channel(c, ga_of(c->gpr[3]), c->gpr[6]);
}

/* SndDisposeChannel for channel g: its sounds stop, its memory is freed. 0: not one of ours. */
static int channel_dispose(u32 g) {
    chan_t **pc, *ch;
    u32 k, m;
    int ours = 0;
    cb_lock();
    pthread_mutex_lock(&g_snd_lock);
    for (k = m = 0; k < g_npend; k++)
        if (g_pend[k].guest != g) g_pend[m++] = g_pend[k];
    g_npend = m;
    for (pc = &g_chans; *pc; pc = &(*pc)->next)
        if ((*pc)->guest == g) break;
    if ((ch = *pc)) {
        *pc = ch->next;
        flush(ch);
        if (ch->head) {
            item_discard(ch->head);
            ch->head = 0;
        }
        ours = ch->ours;
        free_garbage();
    }
    pthread_mutex_unlock(&g_snd_lock);
    if (ch) {
        if (ours) mem_free(ch->guest, 0x1000);
        free(ch);
    }
    cb_unlock();
    return ch ? 0 : -205;
}

void snd_fix_dispose(cpu_t *c) {
    hook_skip((u32)channel_dispose(c->gpr[3]));
}

static void do_command(cpu_t *c, int imm) {
    ga_t cp = ga_of(c->gpr[4]);
    int err;
    chan_t *ch;
    if (!cp) {
        hook_skip((u32)-50);
        return;
    }
    if (g_au_state == 1) wake_mixer();
    if ((ld16(cp) & 0x7fff) == 81) predecode(c, ld32(cp + 4));
    pthread_mutex_lock(&g_snd_lock);
    err = (ch = chan_find(c->gpr[3])) ? cmd_run(ch, ld16(cp) & 0x7fff, (short)ld16(cp + 2), ld32(cp + 4), imm) : -205;
    free_garbage();
    pthread_mutex_unlock(&g_snd_lock);
    if (snd_trace_on() && (g_bufs < 6 || err) && ld16(cp) != 13)
        fprintf(stderr, "[snd] %s chan=%08llx cmd=%u -> %d\n", imm ? "SndDoImmediate" : "SndDoCommand", (u64)c->gpr[3],
            ld16(cp), err);
    hook_skip((u32)err);
}

void snd_fix_docmd(cpu_t *c) {
    do_command(c, 0);
}

void snd_fix_doimm(cpu_t *c) {
    do_command(c, 1);
}

void snd_fix_status(cpu_t *c) { /* SndChannelStatus(SndChannelPtr, short len, SCStatus *) */
    u32 len = (u16)c->gpr[4];
    ga_t out = ga_of(c->gpr[5]);
    u32 k;
    chan_t *ch;
    int busy = 0, found;
    pthread_mutex_lock(&g_snd_lock);
    if ((found = (ch = chan_find(c->gpr[3])) != 0)) busy = ch->head != 0 && !ch->drained;
    pthread_mutex_unlock(&g_snd_lock);
    /* scChannelBusy */
    if (out)
        for (k = 0; k < len && k < 24; k++) (*(u8 *)GPTR(out + k)) = k == 12 ? (unsigned char)busy : 0;
    if (snd_trace_on() > 1) {
        static ga_t lastch;
        static int lastb = -1;
        if (lastch != ga_of(c->gpr[3]) || lastb != busy) {
            fprintf(stderr, "[snd2] %8.3f chan %08llx status busy %d\n", snd_t(), (u64)c->gpr[3], busy);
            lastch = ga_of(c->gpr[3]);
            lastb = busy;
        }
    }
    hook_skip(found ? 0 : (u32)-205);
}

/* SndPlay(SndChannelPtr, SndListHandle, Boolean async): the 'snd ' (format 1 or 2) parsed here, its
   commands queued on the channel; no channel: one of our own, synchronous, disposed of afterwards. */
void snd_fix_play(cpu_t *c) {
    u32 chan = c->gpr[3];
    ga_t h = ga_of(c->gpr[4]);
    u32 async = c->gpr[5] & 0xff, d, ncmd, k, off;
    int err = 0, tmp = 0, fmt;
    chan_t *ch;
    if (!h || !(d = ld32(h))) {
        hook_skip((u32)-50);
        return;
    }
    fmt = ld16(d);
    if (fmt == 1) {
        u32 nmod = ld16(d + 2);
        off = 4 + nmod * 6;
        ncmd = ld16(d + off);
        off += 2;
    } else if (fmt == 2) {
        ncmd = ld16(d + 4);
        off = 6;
    } else {
        hook_skip((u32)-206);
        return;
    }
    if (!chan) {
        u32 mk = guest_scratch_mark(), slot = guest_scratch(4);
        st32(slot, 0);
        new_channel(c, slot, 0);
        chan = ld32(slot);
        tmp = 1;
        async = 0;
        guest_scratch_release(mk);
        if (!chan) {
            hook_skip((u32)-205);
            return;
        }
    }
    start_output();
    for (k = 0; k < ncmd && k < 64; k++) { /* (a 'snd ' has one sound) */
        u32 a = d + off + k * 8;
        if ((ld16(a) & 0x7fff) == 81) {
            predecode(c, ld32(a + 4) + (ld16(a) & 0x8000 ? d : 0));
            break;
        }
    }
    pthread_mutex_lock(&g_snd_lock);
    ch = chan_find(chan);
    for (k = 0; k < ncmd && k < 64 && ch && !err; k++) {
        u32 a = d + off + k * 8, p2 = ld32(a + 4);
        u16 cmd = ld16(a);
        if (cmd & 0x8000) p2 += d; /* dataPointerFlag: an offset into the resource */
        err = cmd_run(ch, cmd & 0x7fff, (short)ld16(a + 2), p2, 0);
    }
    if (!ch) err = -205;
    pthread_mutex_unlock(&g_snd_lock);
    if (snd_trace_on())
        fprintf(stderr, "[snd] SndPlay chan=%08x fmt %d, %u command(s), %s -> %d\n", chan, fmt, ncmd,
            async ? "async" : "sync", err);
    if (!err && !async) {
        int n;
        const item_t *head = 0;
        double pos = -1;
        for (n = 0; n < 6000; n++) { /* (until it has played; 30 s without any progress: no more) */
            int busy;
            pthread_mutex_lock(&g_snd_lock);
            ch = chan_find(chan);
            busy = ch && ch->head;
            if (busy && (ch->head != head || ch->head->pos != pos)) {
                head = ch->head;
                pos = head->pos;
                n = 0;
            }
            pthread_mutex_unlock(&g_snd_lock);
            if (!busy) break;
            usleep(5000);
        }
    }
    if (tmp) channel_dispose(chan);
    hook_skip((u32)err);
}

/* GetCompressionInfo(short compressionID, OSType format, short numChannels, short sampleSize, CompressionInfoPtr):
   the guest has no codec components (SimCity 4 then freed a buffer twice). The answers are Snow Leopard's
   (tests/ppc/sndcomp): SoundConverter counts with them, and IMA 4:1 came out at 1/64 of its length while the packets
   of a format asked for with fixedCompression (-1) were given as single samples. */
void snd_fix_compinfo(cpu_t *c) {
    ga_t cp = ga_of(c->gpr[7]);
    u32 fmt = c->gpr[4], nch = (u16)c->gpr[5] ? (u16)c->gpr[5] : 1, bits = (u16)c->gpr[6], spp = 1, bpp, bps;
    short id = (short)c->gpr[3];
    if (!cp) {
        hook_skip((u32)-50);
        return;
    }
    if ((fmt == 'NONE' || fmt == 0) && (id == 3 || id == 4)) fmt = id == 3 ? 'MAC3' : 'MAC6';
    if (fmt == 'NONE' || fmt == 0 || fmt == 'raw ' || fmt == 'twos') {
        fmt = bits == 8 || fmt == 'raw ' ? 'raw ' : 'twos';
        bits = bits == 8 || fmt == 'raw ' ? 8 : 16;
    }
    if (!snd_packet(fmt, &spp, &bpp, &bits)) {
        hook_skip((u32)-206);
        return;
    }
    bps = bits == 8 ? 1 : 2; /* (of the samples it decodes to) */
    id = fmt == 'raw ' ? 0 : fmt == 'MAC3' ? 3 : fmt == 'MAC6' ? 4 : -1;
    st32(cp + 4, fmt);
    st16(cp + 8, (u16)id);
    st16(cp + 10, (u16)spp);
    st16(cp + 12, (u16)bpp);
    st16(cp + 14, (u16)(bpp * nch));
    st16(cp + 16, (u16)bps);
    hook_skip(0);
}

void snd_fix_sysbeep(cpu_t *c) {
    (void)c;
    AudioServicesPlayAlertSound(kSystemSoundID_UserPreferredAlert);
    hook_skip(0);
}

/* AudioServices system sounds (AudioServicesCreateSystemSoundID, PlaySystemSound, PlayAlertSound...): the
   guest's AudioToolbox asks "com.apple.audio.systemsoundserver", which this Mac does not have: creating a
   sound said -1500 (tests/ppc/snq) and nothing played. This Mac's AudioServices answer, its sound IDs used
   as they are. A completion procedure is accepted but not called (no guest thread to call it on).
   PPCX_NO_AUDSVC=1: as before. */
CFURLRef svc_native_url(cpu_t *c, ga_t g);

int snd_audsvc_on(void) {
    return !getenv("PPCX_NO_AUDSVC");
}

static int audsvc_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_AUTRACE") != NULL;
    return v;
}

void snd_fix_ss_create(cpu_t *c) { /* (CFURLRef, SystemSoundID *) */
    CFURLRef u = c->gpr[3] ? svc_native_url(c, ga_of(c->gpr[3])) : NULL;
    SystemSoundID id = 0;
    OSStatus e = -50;
    if (u) {
        e = AudioServicesCreateSystemSoundID(u, &id);
        CFRelease(u);
    }
    if (!e && c->gpr[4] && mem_mapped(c->gpr[4], 4)) st32(c->gpr[4], id);
    if (audsvc_log()) fprintf(stderr, "[audsvc] CreateSystemSoundID -> %d (id %u)\n", (int)e, (unsigned)id);
    hook_skip((u32)e);
}

void snd_fix_ss_dispose(cpu_t *c) {
    hook_skip((u32)AudioServicesDisposeSystemSoundID((SystemSoundID)c->gpr[3]));
}

void snd_fix_ss_play(cpu_t *c) {
    if (audsvc_log()) fprintf(stderr, "[audsvc] PlaySystemSound %llu\n", (u64)c->gpr[3]);
    AudioServicesPlaySystemSound((SystemSoundID)c->gpr[3]);
    hook_skip(0);
}

void snd_fix_ss_alert(cpu_t *c) {
    if (audsvc_log()) fprintf(stderr, "[audsvc] PlayAlertSound %llu\n", (u64)c->gpr[3]);
    AudioServicesPlayAlertSound((SystemSoundID)c->gpr[3]);
    hook_skip(0);
}

/* Add/RemoveSystemSoundCompletion */
void snd_fix_ss_ok(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

/* AudioServicesGetProperty(id, UInt32 specSize, const void *spec, UInt32 *ioSize, void *data) and Set (id, specSize,
   spec, size, data): the properties are UInt32s (IsUISound, CompletePlaybackIfAppDies), their specifier a SystemSoundID
 */
void snd_fix_ss_getprop(cpu_t *c) {
    u32 spec = 0, v = 0, sz = 4, ssz = c->gpr[4];
    ga_t ps = ga_of(c->gpr[5]), pio = ga_of(c->gpr[6]), pd = ga_of(c->gpr[7]);
    OSStatus e;
    if (ssz >= 4 && ps && mem_mapped(ps, 4)) spec = ld32(ps);
    if (pio && mem_mapped(pio, 4) && ld32(pio) < 4) {
        hook_skip((u32)-50);
        return;
    }
    e = AudioServicesGetProperty(
        (AudioServicesPropertyID)c->gpr[3], ssz >= 4 ? 4 : 0, ssz >= 4 ? &spec : NULL, &sz, &v);
    if (!e && pd && mem_mapped(pd, 4)) st32(pd, v);
    if (!e && pio && mem_mapped(pio, 4)) st32(pio, 4);
    hook_skip((u32)e);
}

void snd_fix_ss_setprop(cpu_t *c) {
    u32 spec = 0, v = 0, ssz = c->gpr[4];
    ga_t ps = ga_of(c->gpr[5]), pd = ga_of(c->gpr[7]);
    OSStatus e;
    if (ssz >= 4 && ps && mem_mapped(ps, 4)) spec = ld32(ps);
    if (c->gpr[6] < 4 || !pd || !mem_mapped(pd, 4)) {
        hook_skip((u32)-50);
        return;
    }
    v = ld32(pd);
    e = AudioServicesSetProperty((AudioServicesPropertyID)c->gpr[3], ssz >= 4 ? 4 : 0, ssz >= 4 ? &spec : NULL, 4, &v);
    hook_skip((u32)e);
}
