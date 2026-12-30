/* Sound through output AudioUnits. Snow Leopard's PowerPC CoreAudio cannot reach
   today's coreaudiod: an output unit opens, "starts" and never calls its render callback. The guest's
   own unit still answers the property calls; hooks watch it (the render callback, the input stream
   format, the volume) and, for an output unit ('auou' 'def ' / 'sys ' / 'ahal'), Start / Stop / close
   drive a native default output unit instead. The guest render callback is guest code: a guest
   audio thread (started with the guest's own pthread_create) runs a small stub that calls it
   whenever the ring wants data (about 90 ms queued), and the samples are converted (any 8/16/32-bit
   or float format, either byte order, resampled to 44100 Hz) into a ring the native unit plays.
   PPCX_NO_AU=1 disables, PPCX_AUTRACE=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <pthread.h>
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <time.h>
#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>

#define H_AUWAIT 0x2ffdu
#define H_AUDONE 0x2ffeu
#define AU_RING 16384 /* stereo frames (a power of two) */
#define AU_OUTRATE 44100.0

static int au_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_AUTRACE") ? 1 : 0;
    return t;
}

int au_on(void) {
    return !getenv("PPCX_NO_AU");
}

typedef struct au_s {
    struct au_s *next;
    ga_t gci; /* the guest ComponentInstance */
    int output; /* -1 unknown, 0 no, 1 an output unit */
    AudioUnit nau;
    int running;
    ga_t cbproc, cbref; /* guest render callback */
    /* (cbproc AudioUnitRender of a connected unit: its output bus) */
    u32 srcbus;
    int conn;
    /* render notifications (AudioUnitAddRenderNotify) on an output unit */
    ga_t nproc[4], nref[4];
    int nn;
    /* a pull with notifications: pre-render ones, the render, post-render ones */
    int inseq, pos;
    ga_t sargs[7];
    /* (added during a pull: taken in before the next one) */
    ga_t pproc[4], pref[4];
    int np;
    /* the guest's input format */
    double rate;
    u32 fmtflags, ch, bits, nonint;
    float vol;
    float ring[AU_RING * 2];
    volatile u32 rd, wr;
    double rs_pos;
    float rs_l, rs_r, gl[4096], gr[4096];
    double sampletime, isampletime;
    /* guest scratch for the callback's arguments */
    ga_t gbuf;
    u32 gbufsize, gabl, gflags, gts;
    unsigned long renders, underruns, pulls;
    u32 dev; /* kAudioOutputUnitProperty_CurrentDevice as set */
    /* recording (EnableIO on input element 1): a native AUHAL records into iring (resampled to the guest's
       rate); the guest input callback is called when 512 frames are there; its AudioUnitRender(bus 1)
       takes them in the guest's format (output scope of element 1) */
    int in_on, out_off, cur_in;
    ga_t incb, incbref;
    double irate;
    u32 iflags, ich, ibits, inonint;
    float iring[AU_RING * 2];
    volatile u32 ird, iwr;
    double ipos, idrate;
    float il, ir;
    AudioUnit nin;
    /* its guest thread */
    u32 stub, need;
    volatile int busy, thr;
    pthread_t busy_thr; /* the host thread running its callback while busy */
    int phase;
    unsigned long icalls, ioverruns;
    /* (a HAL IOProc's calls paced to real time: halio_pace; its thread real-time: halio_rt) */
    u64 next_due;
    int pace_init, rt_set;
    /* its component is gone: the record is used again once its thread has ended */
    int closed;
    /* a HAL IOProc (AudioDeviceAddIOProc / CreateIOProcID) on device hdev; its first call at go_at (ns) */
    int ioproc, ioin;
    ga_t hdev;
    u32 nframes;
    ga_t ibuf;
    u32 ibufsize;
    u64 go_at;
} au_t;

static au_t *g_units;
static pthread_mutex_t g_au_lock = PTHREAD_MUTEX_INITIALIZER;

static au_t *au_find(ga_t gci) {
    au_t *a;
    for (a = g_units; a; a = a->next)
        if (a->gci == gci) return a;
    return 0;
}

/* The record of guest audio unit gci: the one it has, a closed one's used again, or a new one. */
static au_t *au_get(ga_t gci) {
    au_t *a;
    pthread_mutex_lock(&g_au_lock);
    if ((a = au_find(gci))) {
        pthread_mutex_unlock(&g_au_lock);
        return a;
    }
    for (a = g_units; a && !(a->closed && !a->thr && !a->busy); a = a->next);
    if (a) { /* a closed unit's record (300 KB), with its guest buffers */
        au_t *next = a->next;
        ga_t gbuf = a->gbuf, ibuf = a->ibuf;
        u32 gbufsize = a->gbufsize, ibufsize = a->ibufsize, gabl = a->gabl;
        memset(a, 0, sizeof *a);
        a->next = next;
        a->gbuf = gbuf;
        a->gbufsize = gbufsize;
        a->ibuf = ibuf;
        a->ibufsize = ibufsize;
        if ((a->gabl = gabl)) {
            a->gflags = gabl + 0x200;
            a->gts = gabl + 0x300;
        }
    } else if ((a = calloc(1, sizeof *a))) {
        a->next = g_units;
        g_units = a;
    }
    if (a) {
        a->gci = gci;
        a->output = -1;
        a->vol = 1.0f;
        a->rate = 44100;
        a->fmtflags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsPacked;
        a->ch = 2;
        a->bits = 32;
        a->irate = 44100;
        a->iflags = a->fmtflags;
        a->ich = 2;
        a->ibits = 32;
    }
    pthread_mutex_unlock(&g_au_lock);
    return a;
}

static int au_is_output(cpu_t *c, au_t *a) { /* guest GetComponentInfo */
    static u32 fn;
    if (a->output >= 0) return a->output;
    if (!fn) fn = guest_sym("CarbonCore", "_GetComponentInfo");
    if (!fn) return 0;
    {
        u32 m = guest_scratch_mark(), d = guest_scratch(20);
        ga_t args[5];
        u32 ty, st;
        args[0] = a->gci;
        args[1] = d;
        args[2] = 0;
        args[3] = 0;
        args[4] = 0;
        guest_call(c, fn, 5, args);
        ty = ld32(d);
        st = ld32(d + 4);
        guest_scratch_release(m);
        a->output = ty == 'auou' && (st == 'def ' || st == 'sys ' || st == 'ahal');
        if (au_trace_on())
            fprintf(stderr, "[au] instance %08llx is '%c%c%c%c'/'%c%c%c%c'%s\n", (u64)a->gci, ty >> 24,
                (ty >> 16) & 255, (ty >> 8) & 255, ty & 255, st >> 24, (st >> 16) & 255, (st >> 8) & 255, st & 255,
                a->output ? ": native output" : "");
    }
    return a->output;
}

/* ---- the native side ---- */
static OSStatus native_render(
    void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    au_t *a = (au_t *)ref;
    float *out = (float *)io->mBuffers[0].mData;
    u32 avail = a->wr - a->rd, i, take = n < avail ? n : avail;
    (void)fl;
    (void)ts;
    (void)bus;
    for (i = 0; i < take; i++) {
        u32 k = (a->rd + i) & (AU_RING - 1);
        out[2 * i] = a->ring[2 * k] * a->vol;
        out[2 * i + 1] = a->ring[2 * k + 1] * a->vol;
    }
    for (; i < n; i++) out[2 * i] = out[2 * i + 1] = 0;
    __sync_synchronize();
    a->rd += take;
    if (take < n && a->running) a->underruns++;
    a->renders++;
    e2e_audio_out(0, out, n);
    return noErr;
}

/* Makes (once) and starts this Mac's output unit that plays what the guest's unit renders: stereo Float32 at the
   guest's rate. */
static int native_start(au_t *a) {
    AudioStreamBasicDescription f;
    AURenderCallbackStruct cb;
    OSStatus e;
    if (!a->nau) {
        AudioComponentDescription d = {
            kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent comp = AudioComponentFindNext(0, &d);
        if (!comp || AudioComponentInstanceNew(comp, &a->nau)) {
            fprintf(stderr, "ppcx: [au] no native default output\n");
            a->nau = 0;
            return -1;
        }
        memset(&f, 0, sizeof f);
        f.mSampleRate = AU_OUTRATE;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
        f.mFramesPerPacket = 1;
        f.mChannelsPerFrame = 2;
        f.mBitsPerChannel = 32;
        f.mBytesPerFrame = f.mBytesPerPacket = 8;
        AudioUnitSetProperty(a->nau, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
        cb.inputProc = native_render;
        cb.inputProcRefCon = a;
        AudioUnitSetProperty(a->nau, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
        if ((e = AudioUnitInitialize(a->nau))) fprintf(stderr, "ppcx: [au] native output: initialize %d\n", (int)e);
    }
    e = AudioOutputUnitStart(a->nau);
    if (au_trace_on())
        fprintf(stderr, "[au] %08llx: native output started (%d), guest %.0f Hz %u ch %u bits flags %#x\n", (u64)a->gci,
            (int)e, a->rate, a->ch, a->bits, a->fmtflags);
    return (int)e;
}

/* This Mac's input unit has recorded n frames: read, brought to the guest's sample rate and put into the unit's
   ring for its input callback. */
static OSStatus native_input(void *ref, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n,
    AudioBufferList *unused) {
    au_t *a = (au_t *)ref;
    float tmp[2 * 4096]; /* (each unit records on a thread of its own) */
    AudioBufferList bl;
    double step = a->irate > 1000 ? a->idrate / a->irate : 1, pos = a->ipos;
    u32 w = a->iwr, out = 0;
    (void)bus;
    (void)unused;
    if (n > 4096) n = 4096;
    bl.mNumberBuffers = 1;
    bl.mBuffers[0].mNumberChannels = 2;
    bl.mBuffers[0].mDataByteSize = n * 8;
    bl.mBuffers[0].mData = tmp;
    if (AudioUnitRender(a->nin, fl, ts, 1, n, &bl)) return noErr;
    if (!(pos >= -1.0 && pos < 1.0)) pos = 0; /* (a position from a buffer that overran) */
    /* linear interpolation to the guest's rate (pos -1: the last frame of the previous buffer) */
    while (pos <= (double)n - 1) {
        int i0 = (int)floor(pos);
        float fr = (float)(pos - i0);
        float l0 = i0 < 0 ? a->il : tmp[2 * i0], r0 = i0 < 0 ? a->ir : tmp[2 * i0 + 1];
        float l1 = i0 + 1 < (int)n ? tmp[2 * i0 + 2] : l0, r1 = i0 + 1 < (int)n ? tmp[2 * i0 + 3] : r0;
        /* full (nobody reads): the rest of this buffer is dropped. (The
           position stayed behind before and went 512 further back at
           every full buffer, until a read far below tmp - SIGSEGV
           in a Sound Manager recording that was not being read.) */
        if (w + out - a->ird >= AU_RING) {
            a->ioverruns++;
            pos = (double)n - 1 + step;
            break;
        }
        {
            u32 k = (w + out) & (AU_RING - 1);
            a->iring[2 * k] = l0 + fr * (l1 - l0);
            a->iring[2 * k + 1] = r0 + fr * (r1 - r0);
        }
        out++;
        pos += step;
    }
    a->ipos = pos - n;
    if (n > 0) {
        a->il = tmp[2 * n - 2];
        a->ir = tmp[2 * n - 1];
    }
    __sync_synchronize();
    a->iwr = w + out;
    return noErr;
}

/* Makes (once) and starts this Mac's unit that records from the default input device for a guest unit with input.
   An error of the audio system, or 0. */
static int native_input_start(au_t *a) {
    AudioComponentDescription d = {
        kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent comp = AudioComponentFindNext(0, &d);
    AudioObjectPropertyAddress ad = {
        kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioDeviceID dev = 0;
    UInt32 sz = sizeof dev, one = 1, zero = 0;
    Float64 drate = 44100;
    AudioStreamBasicDescription f;
    AURenderCallbackStruct cb = {native_input, a};
    OSStatus e = -1;
    if (!a->nin) {
        if (!comp || AudioComponentInstanceNew(comp, &a->nin)) {
            a->nin = 0;
            fprintf(stderr, "ppcx: [au] no native input unit\n");
            return -1;
        }
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &ad, 0, 0, &sz, &dev);
        ad.mSelector = kAudioDevicePropertyNominalSampleRate;
        ad.mScope = kAudioDevicePropertyScopeInput;
        sz = sizeof drate;
        AudioObjectGetPropertyData(dev, &ad, 0, 0, &sz, &drate);
        AudioUnitSetProperty(a->nin, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &one, sizeof one);
        AudioUnitSetProperty(a->nin, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &zero, sizeof zero);
        e = AudioUnitSetProperty(
            a->nin, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &dev, sizeof dev);
        memset(&f, 0, sizeof f);
        f.mSampleRate = drate;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
        f.mFramesPerPacket = 1;
        f.mChannelsPerFrame = 2;
        f.mBitsPerChannel = 32;
        f.mBytesPerFrame = f.mBytesPerPacket = 8;
        if (!e)
            e = AudioUnitSetProperty(a->nin, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &f, sizeof f);
        if (!e)
            e = AudioUnitSetProperty(
                a->nin, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &cb, sizeof cb);
        if (!e) e = AudioUnitInitialize(a->nin);
        a->idrate = drate;
        if (au_trace_on() || e)
            fprintf(stderr, "[au] %08llx: input from device %u at %.0f Hz (guest %.0f Hz) -> %d\n", (u64)a->gci,
                (unsigned)dev, drate, a->irate, (int)e);
        if (e) {
            AudioComponentInstanceDispose(a->nin);
            a->nin = 0;
            return (int)e;
        }
    }
    a->ipos = 0;
    a->il = a->ir = 0;
    return (int)AudioOutputUnitStart(a->nin);
}

/* ---- guest samples ---- */
/* AudioBufferList: a count, then per buffer {channels, bytes, data *} - 12 bytes from +4, 16 from +8 in 64-bit */
#define ABUF(l, i) ((l) + WSZ + O64(12, 16) * (u32)(i))

static float gsample(au_t *a, u32 frame, u32 c) { /* sample `frame` of channel c from the guest buffer list */
    u32 nb = ld32(a->gabl), buf, ch;
    ga_t p;
    int be = (a->fmtflags & kAudioFormatFlagIsBigEndian) != 0;
    if (a->nonint) {
        if (c >= nb) c = nb ? nb - 1 : 0;
        buf = ABUF(a->gabl, c);
        ch = 1;
        c = 0;
    } else {
        buf = ABUF(a->gabl, 0);
        ch = a->ch ? a->ch : 2;
        if (c >= ch) c = ch - 1;
    }
    p = ldp(buf + 8) + (frame * ch + c) * (a->bits / 8);
    if (!mem_mapped(p, a->bits / 8)) return 0;
    if (a->fmtflags & kAudioFormatFlagIsFloat) {
        u32 u;
        float f;
        memcpy(&u, GPTR(p), 4);
        u = be ? __builtin_bswap32(u) : u;
        memcpy(&f, &u, 4);
        return f;
    }
    if (a->bits == 16) {
        u16 u;
        memcpy(&u, GPTR(p), 2);
        u = be ? __builtin_bswap16(u) : u;
        return (int16_t)u / 32768.f;
    }
    if (a->bits == 32) {
        u32 u;
        memcpy(&u, GPTR(p), 4);
        u = be ? __builtin_bswap32(u) : u;
        return (a->fmtflags & 0x1f80) ? (int32_t)u / 16777216.f : (int32_t)u / 2147483648.f;
    }
    if (a->bits == 8) return ((int)ld8(p) - 128) / 128.f;
    return 0;
}

static void st64f(ga_t p, double d) {
    u64 u;
    memcpy(&u, &d, 8);
    st32(p, (u32)(u >> 32));
    st32(p + 4, (u32)u);
}

/* one render of 512 frames: the guest buffers and the callback's arguments */
static u64 mono_ns(void);
static void input_sample_put(struct au_s *a, ga_t p, float v);

/* Sets up the guest's next callback: buffers, flags and time stamp in guest memory, and the arguments of the call
   in args - a render callback, an input callback (in), or an IOProc of the audio device with what was recorded.
   *need_out: the bytes to take from the buffers afterwards. */
static void au_prep(au_t *a, ga_t args[7], u32 *need_out, int in) {
    u32 n = a->nframes ? a->nframes : 512, i, nb = a->nonint ? (a->ch ? a->ch : 2) : 1;
    u32 need = n * (a->bits / 8) * (a->nonint ? 1 : (a->ch ? a->ch : 2));
    if (!a->gabl) {
        a->gabl = (u32)mem_alloc(0, 0x1000, MEM_LOW);
        a->gflags = a->gabl + 0x200;
        a->gts = a->gabl + 0x300;
    }
    if (a->gbufsize < need * nb) {
        if (a->gbuf) mem_free(a->gbuf, a->gbufsize);
        a->gbufsize = (need * nb + 0xfff) & ~0xfffu;
        a->gbuf = mem_alloc(0, a->gbufsize, MEM_ANYWHERE);
    }
    st32(a->gabl, nb);
    for (i = 0; i < nb; i++) {
        st32(ABUF(a->gabl, i), a->nonint ? 1 : (a->ch ? a->ch : 2));
        st32(ABUF(a->gabl, i) + 4, need);
        stp(ABUF(a->gabl, i) + 8, a->gbuf + need * i);
    }
    st32(a->gflags, 0);
    memset(GPTR(a->gts), 0, 64);
    /* AudioTimeStamp: sample time, host time, rate scalar */
    st64f(a->gts, in ? a->isampletime : a->sampletime);
    /* in the guest's host time: its timebase runs at 1 GHz (cpu.c); AudioQueue dropped every recorded buffer as older
     * than its start */
    {
        u64 ht = mono_ns();
        st32(a->gts + 8, (u32)(ht >> 32));
        st32(a->gts + 12, (u32)ht);
    }
    st64f(a->gts + 16, 1.0);
    st32(a->gts + 56, kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid | kAudioTimeStampRateScalarValid);
    if (in) { /* the input callback: (ref, flags, ts, bus 1, frames, NULL) */
        a->cur_in = 1;
        args[0] = a->incbref;
        args[1] = a->gflags;
        args[2] = a->gts;
        args[3] = 1;
        args[4] = n;
        args[5] = 0;
        args[6] = 0;
        *need_out = 0;
        return;
    }
    a->cur_in = 0;
    /* IOProc(dev, now, inInput, inInputTime, outOutput, inOutputTime, client) */
    if (a->ioproc) {
        memset(GPTR(a->gbuf), 0, need * nb); /* (the HAL hands over silence) */
        st32(a->gabl + 0x400, 0); /* no input buffers */
        if (a->ioin) { /* the recorded frames (silence for what is not there yet) */
            u32 ineed = n * a->ich * 4, avail = a->iwr - a->ird, take = n < avail ? n : avail, f, ch;
            if (a->ibufsize < ineed) {
                if (a->ibuf) mem_free(a->ibuf, a->ibufsize);
                a->ibufsize = (ineed + 0xfff) & ~0xfffu;
                a->ibuf = mem_alloc(0, a->ibufsize, MEM_ANYWHERE);
            }
            if (a->ibuf) {
                st32(a->gabl + 0x400, 1);
                st32(ABUF(a->gabl + 0x400, 0), a->ich);
                st32(ABUF(a->gabl + 0x400, 0) + 4, ineed);
                stp(ABUF(a->gabl + 0x400, 0) + 8, a->ibuf);
                for (f = 0; f < n; f++)
                    for (ch = 0; ch < a->ich; ch++) {
                        u32 k = (a->ird + f) & (AU_RING - 1);
                        input_sample_put(
                            a, a->ibuf + (f * a->ich + ch) * 4, f < take ? a->iring[2 * k + (ch ? 1 : 0)] : 0);
                    }
                __sync_synchronize();
                a->ird += take;
                if (a->iwr - a->ird > AU_RING - 1024) a->ird = a->iwr - 2048;
            }
        }
        args[0] = a->hdev;
        args[1] = a->gts;
        args[2] = a->gabl + 0x400;
        args[3] = a->gts;
        args[4] = a->gabl;
        args[5] = a->gts;
        args[6] = a->cbref;
        /* (experiment) now; input a buffer in the past; output when it will be heard */
        if (getenv("PPCX_HALIO_TS")) {
            u64 now = mono_ns(), q = (u64)(a->wr - a->rd) * 1000000000ull / 44100ull,
                per = (u64)n * 1000000000ull / (u64)(a->rate > 1000 ? a->rate : 44100);
            u32 ti = a->gts + 64, to = a->gts + 128;
            memset(GPTR(ti), 0, 64);
            memset(GPTR(to), 0, 64);
            st64f(ti, a->sampletime - n);
            st32(ti + 8, (u32)((now - per) >> 32));
            st32(ti + 12, (u32)(now - per));
            st64f(ti + 16, 1.0);
            st32(ti + 56, 7);
            st64f(to, a->sampletime);
            st32(to + 8, (u32)((now + q) >> 32));
            st32(to + 12, (u32)(now + q));
            st64f(to + 16, 1.0);
            st32(to + 56, 7);
            args[3] = ti;
            args[5] = to;
        }
        *need_out = need;
        return;
    }
    args[0] = a->cbref;
    args[1] = a->gflags;
    args[2] = a->gts;
    args[3] = a->conn ? a->srcbus : 0;
    args[4] = n;
    args[5] = a->gabl;
    args[6] = 0;
    *need_out = need;
}

/* A HAL IOProc is called once per buffer period, as a HAL calls it, after a prefill of silence; not as the
   ring empties (up to 16 calls back to back every ~90 ms). GarageBand's engine counts its play position by those
   calls (MD::DriverCallback, +0x1bcc) and its render threads (MD::CallProcessThread*) render ahead of it
   (+0x19c8); in a burst the position ran past what they had rendered: "Audio engine overloaded, resetting" twice
   a second, nothing heard; with other timing, "Sequencer engine timed out after 800 milliseconds" and a "conflict
   with MIDI or audio drivers" alert. PPCX_NO_HALIOPACE=1: as before; PPCX_HALIO_PREFILL=frames (3072, ~70 ms: about the
   buffering the ring had). */
static int halio_pace(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_HALIOPACE");
    return v;
}

static u64 halio_period(au_t *a) {
    u32 n = a->nframes ? a->nframes : 512;
    double r = a->rate > 1000 ? a->rate : 44100;
    return (u64)((double)n * 1e9 / r);
}

static void au_take(au_t *a, u32 need) { /* the callback's samples into the ring */
    u32 n = a->nframes ? a->nframes : 512, i, bytes = ld32(ABUF(a->gabl, 0) + 4), w;
    if (a->ioproc && !a->cur_in && halio_pace()) {
        u64 now = mono_ns(), per = halio_period(a);
        if (!a->pace_init) {
            u32 pre = getenv("PPCX_HALIO_PREFILL") ? (u32)atoi(getenv("PPCX_HALIO_PREFILL")) : 3072, k;
            if (pre > 8192) pre = 8192;
            for (k = 0; k < pre; k++) {
                u32 q = (a->wr + k) & (AU_RING - 1);
                a->ring[2 * q] = 0;
                a->ring[2 * q + 1] = 0;
            }
            __sync_synchronize();
            a->wr += pre;
            a->pace_init = 1;
            a->next_due = now;
        }
        a->next_due += per;
        if (a->next_due + 8 * per < now) a->next_due = now; /* (far behind - a stall: no catch-up burst) */
    }
    w = a->wr;
    a->pulls++;
    if (a->cur_in) { /* the guest took its frames in AudioUnitRender */
        a->icalls++;
        a->isampletime += 512;
        if (a->iwr - a->ird > AU_RING - 1024) a->ird = a->iwr - 2048; /* far behind: drop old data */
        return;
    }
    if (!a->ioproc && bytes && bytes < need) n = bytes / ((a->bits / 8) * (a->nonint ? 1 : (a->ch ? a->ch : 2)));
    if (n > 4096) n = 4096;
    for (i = 0; i < n; i++) {
        a->gl[i] = gsample(a, i, 0);
        a->gr[i] = (a->ch ? a->ch : 2) > 1 ? gsample(a, i, 1) : a->gl[i];
    }
    if (n && a->rate > 1000 && fabs(a->rate - AU_OUTRATE) > 1) { /* linear interpolation to 44100 Hz */
        double step = a->rate / AU_OUTRATE, pos = a->rs_pos;
        u32 out = 0;
        while (pos <= (double)n - 1 && out < AU_RING / 2) {
            int i0 = (int)floor(pos);
            double fr = pos - i0;
            float l0 = i0 < 0 ? a->rs_l : a->gl[i0], r0 = i0 < 0 ? a->rs_r : a->gr[i0];
            float l1 = i0 + 1 < (int)n ? a->gl[i0 + 1] : l0, r1 = i0 + 1 < (int)n ? a->gr[i0 + 1] : r0;
            u32 k = (w + out) & (AU_RING - 1);
            a->ring[2 * k] = l0 + (float)fr * (l1 - l0);
            a->ring[2 * k + 1] = r0 + (float)fr * (r1 - r0);
            out++;
            pos += step;
        }
        a->rs_pos = pos - n;
        a->rs_l = a->gl[n - 1];
        a->rs_r = a->gr[n - 1];
        __sync_synchronize();
        a->wr += out;
    } else {
        for (i = 0; i < n; i++) {
            u32 k = (w + i) & (AU_RING - 1);
            a->ring[2 * k] = a->gl[i];
            a->ring[2 * k + 1] = a->gr[i];
        }
        __sync_synchronize();
        a->wr += n;
    }
    a->sampletime += n;
    e2e_audio_guest(0, n, a->rate > 1000 ? a->rate : AU_OUTRATE);
    if (au_trace_on()) {
        static time_t last;
        time_t now = time(0);
        if (now - last >= 5) {
            last = now;
            fprintf(stderr, "[au] %08llx: pulls %lu renders %lu underruns %lu queued %u\n", (u64)a->gci, a->pulls,
                a->renders, a->underruns, a->wr - a->rd);
        }
    }
}

/* recorded data waiting */
static int au_in_ready(au_t *a) {
    return a->running && a->in_on && a->incb && a->iwr - a->ird >= 512;
}

static u64 mono_ns(void) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom;
}

/* (a HAL IOProc: PPCX_HALIO_QUEUE=frames queued at most - a smaller queue calls it at a steadier cadence, as a
   HAL does, instead of 8 calls in a row every ~90 ms) */
static u32 halio_queue(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("PPCX_HALIO_QUEUE");
        v = e ? atoi(e) : 4096;
        if (v < 512) v = 512;
        if (v > 4096) v = 4096;
    }
    return (u32)v;
}

static int halio_pace(void);

static int au_out_ready(au_t *a) { /* keep ~90 ms queued; a paced IOProc when its next buffer is due */
    if (!(a->running && (a->cbproc || (a->nn && !a->ioproc)) && !a->out_off &&
            a->wr - a->rd < (a->ioproc ? halio_queue() : 4096) && (!a->go_at || mono_ns() >= a->go_at)))
        return 0;
    return !(a->ioproc && a->pace_init && halio_pace() && mono_ns() < a->next_due);
}

static int au_wants(au_t *a) {
    return au_in_ready(a) || au_out_ready(a);
}

/* Nothing to do yet. A paced HAL IOProc sleeps until its next buffer is due, on a real-time thread as a HAL's
   IO thread is: with a flat 5 ms sleep on an ordinary thread (timer coalescing stretched it to 20-50 ms at times)
   GarageBand's 256-frame IOProc ran about 90 times a second instead of 172, the ring underran (1859 of 2723
   pulls) and its engine reported "Audio engine overloaded, resetting". PPCX_NO_HALIO_RT=1: as before. */
static int halio_rt(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_HALIO_RT");
    return v;
}

/* The pause of a guest audio thread between two looks at its ring: with real-time priority and the device's own
   rhythm for an IOProc, else 5 ms. */
static void halio_wait(au_t *a) {
    u64 now, d = 5000000;
    if (a->ioproc && a->pace_init && halio_pace() && halio_rt()) {
        u64 per = halio_period(a);
        if (!a->rt_set) {
            thread_time_constraint_policy_data_t pol;
            mach_timebase_info_data_t tb;
            mach_timebase_info(&tb);
            pol.period = (uint32_t)(per * tb.denom / tb.numer);
            pol.computation = (uint32_t)(per / 2 * tb.denom / tb.numer);
            pol.constraint = pol.period;
            pol.preemptible = 1;
            kern_return_t kr = thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY,
                (thread_policy_t)&pol, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
            if (au_trace_on())
                fprintf(stderr, "[au] %08llx: IOProc thread real-time (period %llu ns) -> %d\n", (u64)a->gci,
                    (unsigned long long)per, kr);
            a->rt_set = 1;
        }
        now = mono_ns();
        d = a->next_due > now ? a->next_due - now : 0;
        if (d > 5000000) d = 5000000;
        if (d < 100000) d = 100000;
    }
    {
        struct timespec ts = {0, (long)d};
        nanosleep(&ts, 0);
    }
}

/* ---- the guest audio threads: one per unit (a callback that blocks, as AudioQueue's do while it is
   disposed of, holds up only its own unit); a closed unit's thread ends (pthread_exit) ----
       +0   bcl 20,31,.+4     LR = +4
       +4   (H_AUWAIT)        nothing to do: sleep 5 ms, LR stays +4; else r3..r8 = arguments,
       +8   blr                 r12 = the callback (render or input), LR = +12
       +12  mtctr r12
       +16  bctrl             the callback, as guest code on this guest thread
       +20  (H_AUDONE)        samples into the ring, LR = +4
       +24  blr                                                                                    */
/* An output unit's render notifications (AudioUnitAddRenderNotify): the guest unit's own render, which called them
   before and after each render, is not run (the native output pulls instead), so they are called here: the
   pre-render ones (flags kAudioUnitRenderAction_PreRender), the render, the post-render ones (PostRender), each
   with the render's arguments. OpenAL marks a source stopped, and its queued buffers processed, in its post-render
   notification: without it a source played to its end and stayed "playing". PPCX_NO_AUNOTIFY=1: not called. */
/* (g_au_lock held, no pull running) removed ones out, added ones in */
static void notify_settle(au_t *a) {
    int i, j;
    if (a->inseq) return;
    for (i = j = 0; i < a->nn; i++)
        if (a->nproc[i]) {
            a->nproc[j] = a->nproc[i];
            a->nref[j] = a->nref[i];
            j++;
        }
    a->nn = j;
    for (i = 0; i < a->np && a->nn < 4; i++) {
        a->nproc[a->nn] = a->pproc[i];
        a->nref[a->nn] = a->pref[i];
        a->nn++;
    }
    a->np = 0;
}

static int seq_dispatch(cpu_t *c, au_t *a, u32 st) { /* 0: the pull is done */
    int i, k;
    ga_t proc, ref;
    u32 fl;
    for (;;) {
        k = a->pos;
        if (k > 2 * a->nn) {
            a->inseq = 0;
            a->busy = 0;
            c->lr = st + 4;
            return 0;
        }
        if (k == a->nn) {
            /* (nothing connected: silence; the notifications still run - an
               AUGraph changes its connections in its own, so a node connected
               again while running was never taken up: AUGraphUpdate -10863) */
            if (!a->cbproc) {
                if (a->gbuf) memset(GPTR(a->gbuf), 0, a->gbufsize);
                au_take(a, a->need);
                a->pos++;
                continue;
            }
            proc = a->cbproc;
            ref = a->sargs[0];
            fl = 0;
        } else if (k < a->nn) {
            proc = a->nproc[k];
            ref = a->nref[k];
            fl = kAudioUnitRenderAction_PreRender;
        } else {
            proc = a->nproc[k - a->nn - 1];
            ref = a->nref[k - a->nn - 1];
            fl = kAudioUnitRenderAction_PostRender;
        }
        /* (a notification removed meanwhile) */
        if (!proc) {
            a->pos++;
            continue;
        }
        break;
    }
    st32(a->gflags, fl);
    gint(a->sargs[4]); /* (the frames) */
    for (i = 0; i < 7; i++) c->gpr[3 + i] = g2r(a->sargs[i]);
    c->gpr[3] = g2r(ref);
    c->gpr[12] = canon(proc);
    c->lr = st + 12;
    return 1;
}

void au_fix_addnotify(cpu_t *c) { /* AudioUnitAddRenderNotify(ci, proc, ref) */
    ga_t r3 = ga_of(c->gpr[3]), proc = ga_of(c->gpr[4]), ref = ga_of(c->gpr[5]);
    au_t *a;
    int i;
    if (getenv("PPCX_NO_AUNOTIFY") || !(a = au_get(r3))) return;
    i = au_is_output(c, a); /* (a guest call: the argument registers are put back) */
    c->gpr[3] = g2r(r3);
    c->gpr[4] = g2r(proc);
    c->gpr[5] = g2r(ref);
    if (!i) return;
    pthread_mutex_lock(&g_au_lock);
    for (i = 0; i < a->nn; i++)
        if (a->nproc[i] == proc && a->nref[i] == ref) break;
    if (i == a->nn) {
        if (!a->inseq && a->nn < 4) {
            a->nproc[a->nn] = proc;
            a->nref[a->nn] = ref;
            a->nn++;
        }
        /* (mid-pull: at the next) */
        else if (a->inseq && a->np < 4) {
            a->pproc[a->np] = proc;
            a->pref[a->np] = ref;
            a->np++;
        }
    }
    pthread_mutex_unlock(&g_au_lock);
    if (au_trace_on())
        fprintf(stderr, "[au] %08llx: render notification %08llx (%08llx), %d in all\n", (u64)a->gci, (u64)proc,
            (u64)ref, a->nn);
}

void au_fix_rmnotify(cpu_t *c) { /* AudioUnitRemoveRenderNotify(ci, proc, ref) */
    au_t *a = au_find(ga_of(c->gpr[3]));
    int i;
    if (!a) return;
    pthread_mutex_lock(&g_au_lock);
    for (i = 0; i < a->np; i++)
        if (a->pproc[i] == ga_of(c->gpr[4]) && a->pref[i] == ga_of(c->gpr[5])) {
            a->pproc[i] = a->pproc[a->np - 1];
            a->pref[i] = a->pref[a->np - 1];
            a->np--;
            break;
        }
    for (i = 0; i < a->nn; i++)
        if (a->nproc[i] == ga_of(c->gpr[4]) && a->nref[i] == ga_of(c->gpr[5])) {
            /* (mid-pull: skipped from here on, dropped before the next pull) */
            if (a->inseq) {
                a->nproc[i] = 0;
                break;
            }
            for (; i + 1 < a->nn; i++) {
                a->nproc[i] = a->nproc[i + 1];
                a->nref[i] = a->nref[i + 1];
            }
            a->nn--;
            break;
        }
    pthread_mutex_unlock(&g_au_lock);
}

/* stubs of ended threads, for the next ones (each is a page of low guest memory, and an app may open a unit for every
   sound; the ending thread still runs its last two instructions, which are the same for every unit) */
static u32 g_free_stubs[64];
static int g_nfree_stubs;

static au_t *by_stub(u32 st) {
    au_t *a;
    for (a = g_units; a; a = a->next)
        if (a->stub == st) return a;
    return 0;
}

/* The two host calls in a guest audio thread's loop (start_thread): H_AUWAIT waits until the unit needs sound and
   sets up the callback, or ends the thread; H_AUDONE takes the sound the callback made. */
int au_hostcall(cpu_t *c, u32 n) {
    au_t *a;
    if (n == H_AUWAIT) {
        static u32 pexit;
        u32 st = c->lr - 4;
        int want, ends;
        pthread_mutex_lock(&g_au_lock);
        a = by_stub(st);
        if (a && a->inseq) { /* (the next call of a pull with notifications) */
            pthread_mutex_unlock(&g_au_lock);
            if (!seq_dispatch(c, a, st)) c->lr = st + 4;
            return 0;
        }
        if (a) notify_settle(a);
        want = a && au_wants(a);
        if (want) {
            a->busy = 1;
            a->busy_thr = pthread_self();
        }
        ends = !a || (!a->running && !a->cbproc && !a->incb); /* closed: the thread ends */
        if (a && ends) {
            if (g_nfree_stubs < 64) g_free_stubs[g_nfree_stubs++] = st;
            a->stub = 0;
            a->thr = 0;
        }
        pthread_mutex_unlock(&g_au_lock);
        c->lr = st + 4;
        if (ends) {
            if (!pexit) pexit = guest_sym("libSystem.B.dylib", "_pthread_exit");
            if (pexit) {
                c->gpr[3] = 0;
                c->gpr[12] = canon(pexit);
                c->lr = st + 12;
            } else
                usleep(50000);
            return 0;
        }
        if (!want) {
            halio_wait(a);
            return 0;
        }
        {
            ga_t args[7];
            u32 i;
            /* a duplex unit (AudioQueue input): input and output callbacks in turn */
            int in = au_in_ready(a) && (!a->phase || !au_out_ready(a));
            a->phase = in;
            au_prep(a, args, &a->need, in);
            if (!in && !a->ioproc && a->nn) { /* the output unit's render notifications around the render */
                for (i = 0; i < 7; i++) a->sargs[i] = args[i];
                a->inseq = 1;
                a->pos = 0;
                if (!seq_dispatch(c, a, st)) c->lr = st + 4;
                return 0;
            }
            if (!a->ioproc) gint(args[4]);
            for (i = 0; i < 7; i++) c->gpr[3 + i] = g2r(args[i]);
            c->gpr[12] = canon(a->cur_in ? a->incb : a->cbproc);
            c->lr = st + 12;
        }
        return 0;
    }
    if (n == H_AUDONE) {
        u32 st = c->lr - 20;
        pthread_mutex_lock(&g_au_lock);
        a = by_stub(st);
        pthread_mutex_unlock(&g_au_lock);
        if (a && a->inseq) {
            /* (the render: its frames, before the post-render notifications) */
            if (a->pos == a->nn) au_take(a, a->need);
            if (++a->pos > 2 * a->nn) {
                a->inseq = 0;
                a->busy = 0;
            }
        } else if (a) {
            au_take(a, a->need);
            a->busy = 0;
        }
        c->lr = st + 4;
        return 0;
    }
    return -1;
}

/* Starts the guest thread that calls the unit's callback, with its loop in guest code: H_AUWAIT, call the callback,
   H_AUDONE, and again. */
static void start_thread(cpu_t *c, au_t *a) {
    static u32 pc;
    ga_t args[4];
    u32 st;
    if (a->thr) return;
    if (!pc && !(pc = guest_sym("libSystem.B.dylib", "_pthread_create")) &&
        !(pc = guest_sym("libSystem", "_pthread_create")))
        return;
    pthread_mutex_lock(&g_au_lock);
    st = g_nfree_stubs ? g_free_stubs[--g_nfree_stubs] : 0;
    pthread_mutex_unlock(&g_au_lock);
    if (!st) {
        if (!(st = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return;
        st32(st, 0x429f0005u);
        st32(st + 4, 0x04000000u | H_AUWAIT);
        st32(st + 8, 0x4e800020u);
        st32(st + 12, 0x7d8903a6u);
        st32(st + 16, 0x4e800421u);
        st32(st + 20, 0x04000000u | H_AUDONE);
        st32(st + 24, 0x4e800020u);
    }
    a->stub = st;
    a->thr = 1;
    args[0] = st + 0x100;
    args[1] = 0;
    args[2] = st;
    args[3] = 0;
    {
        u32 e = guest_call(c, pc, 4, args);
        if (au_trace_on() || e) fprintf(stderr, "[au] %08llx: guest audio thread -> %u\n", (u64)a->gci, e);
        if (e) a->thr = 0;
    }
}

/* ---- hooks (guest.c's table): they watch, the guest's own unit still answers ---- */
/* a running output unit that had nothing to play when it was started has a source now */
static void source_added(au_t *a) {
    if (a->running && a->cbproc && !a->out_off && !a->ioproc) native_start(a);
}

void au_fix_setprop(cpu_t *c) { /* AudioUnitSetProperty(ci, prop, scope, elem, data, size) */
    ga_t ci = ga_of(c->gpr[3]);
    u32 prop = c->gpr[4], scope = c->gpr[5], elem = c->gpr[6];
    ga_t d = ga_of(c->gpr[7]);
    u32 sz = c->gpr[8];
    au_t *a;
    if (!d || !(a = au_get(ci))) return;
    if (prop == kAudioOutputUnitProperty_EnableIO && sz >= 4) {
        u32 v = ld32(d);
        if (scope == kAudioUnitScope_Input && elem == 1)
            a->in_on = v != 0;
        else if (scope == kAudioUnitScope_Output && elem == 0)
            a->out_off = v == 0;
        if (au_trace_on()) fprintf(stderr, "[au] %08llx: EnableIO scope %u elem %u = %u\n", (u64)ci, scope, elem, v);
        return;
    }
    if (prop == kAudioOutputUnitProperty_SetInputCallback && sz >= 2 * WSZ) {
        a->incb = ldp(d);
        a->incbref = ldp(d + WSZ);
        if (au_trace_on()) {
            const char *guest_where(u32, char *, int);
            char w[96];
            fprintf(stderr, "[au] %08llx: input callback %08llx (%08llx) %s\n", (u64)ci, (u64)a->incb, (u64)a->incbref,
                guest_where(a->incb, w, sizeof w));
        }
        return;
    }
    if (prop == kAudioUnitProperty_StreamFormat && scope == kAudioUnitScope_Output && elem == 1 && sz >= 40 &&
        mem_mapped(d, 40)) {
        u64 r = (u64)ld32(d) << 32 | ld32(d + 4);
        double rate;
        memcpy(&rate, &r, 8);
        if (rate > 1000) a->irate = rate;
        a->iflags = ld32(d + 12);
        a->ich = ld32(d + 28);
        a->ibits = ld32(d + 32);
        a->inonint = (a->iflags & kAudioFormatFlagIsNonInterleaved) != 0;
        if (a->ibits != 8 && a->ibits != 16 && a->ibits != 32) a->ibits = 32;
        if (au_trace_on())
            fprintf(stderr, "[au] %08llx: input format %.0f Hz %u ch %u bits flags %#x\n", (u64)ci, a->irate, a->ich,
                a->ibits, a->iflags);
        return;
    }
    /* the guest AUHAL knows no device: take it, play through ours (AudioQueue) */
    if (prop == kAudioOutputUnitProperty_CurrentDevice && sz >= 4) {
        a->dev = ld32(d);
        if (au_trace_on()) fprintf(stderr, "[au] %08llx: current device %u\n", (u64)ci, a->dev);
        hook_skip(0);
        return;
    }
    /* A unit connected to the output's input (kAudioUnitProperty_MakeConnection: an AUGraph's node connection, or
       set directly) is pulled as a render callback would be - AudioUnitRender(source, flags, ts, its output bus,
       frames, buffers) has the callback's arguments. Without it OpenAL's 3D mixer was never pulled: its sources
       stayed "playing" at offset 0. PPCX_NO_AUCONN=1: as before. */
    if (prop == kAudioUnitProperty_MakeConnection && scope == kAudioUnitScope_Input && elem == 0 && sz >= 8 + WSZ &&
        mem_mapped(d, 8 + WSZ) && !getenv("PPCX_NO_AUCONN")) {
        static u32 render, getp;
        ga_t src = ldp(d);
        u32 sbus = ld32(d + WSZ), i;
        reg_t r[6];
        for (i = 0; i < 6; i++) r[i] = c->gpr[3 + i];
        if (!au_is_output(c, a)) {
            for (i = 0; i < 6; i++) c->gpr[3 + i] = r[i];
            return;
        }
        if (!render) {
            render = guest_sym("AudioUnit", "_AudioUnitRender");
            getp = guest_sym("AudioUnit", "_AudioUnitGetProperty");
        }
        if (src && render) {
            a->cbproc = render;
            a->cbref = src;
            a->srcbus = sbus;
            a->conn = 1;
            /* (the output takes the source's output format, as the guest's own unit does on a connection: the
               stereo mixer renders non-interleaved, and an interleaved buffer list for it was refused) */
            if (getp) {
                u32 m = guest_scratch_mark(), f = guest_scratch(40), szp = guest_scratch(4);
                ga_t args[6];
                st32(szp, 40);
                args[0] = src;
                args[1] = kAudioUnitProperty_StreamFormat;
                args[2] = kAudioUnitScope_Output;
                args[3] = sbus;
                args[4] = f;
                args[5] = szp;
                if (!guest_call(c, getp, 6, args) && ld32(f + 8) == kAudioFormatLinearPCM) {
                    u64 rr = (u64)ld32(f) << 32 | ld32(f + 4);
                    double rate;
                    memcpy(&rate, &rr, 8);
                    a->rate = rate;
                    a->fmtflags = ld32(f + 12);
                    a->ch = ld32(f + 28);
                    a->bits = ld32(f + 32);
                    a->nonint = (a->fmtflags & kAudioFormatFlagIsNonInterleaved) != 0;
                    if (a->bits != 8 && a->bits != 16 && a->bits != 32) a->bits = 32;
                }
                guest_scratch_release(m);
            }
            source_added(a);
        } else if (!src && a->conn) {
            a->cbproc = 0;
            a->cbref = 0;
            a->conn = 0;
        }
        if (au_trace_on())
            fprintf(stderr, "[au] %08llx: input connected to %08llx bus %u (%.0f Hz %u ch %u bits flags %#x)\n",
                (u64)ci, (u64)src, sbus, a->rate, a->ch, a->bits, a->fmtflags);
        for (i = 0; i < 6; i++) c->gpr[3 + i] = r[i];
        return;
    }
    if (prop == kAudioUnitProperty_SetRenderCallback && sz >= 2 * WSZ && mem_mapped(d, 2 * WSZ)) {
        a->cbproc = ldp(d);
        a->cbref = ldp(d + WSZ);
        a->conn = 0;
        source_added(a);
        if (au_trace_on())
            fprintf(stderr, "[au] %08llx: render callback %08llx (%08llx)\n", (u64)ci, (u64)a->cbproc, (u64)a->cbref);
    } else if (prop == kAudioUnitProperty_StreamFormat && scope == kAudioUnitScope_Input && elem == 0 && sz >= 40 &&
               mem_mapped(d, 40)) {
        u64 r = (u64)ld32(d) << 32 | ld32(d + 4);
        double rate;
        memcpy(&rate, &r, 8);
        if (ld32(d + 8) == kAudioFormatLinearPCM) {
            a->rate = rate;
            a->fmtflags = ld32(d + 12);
            a->ch = ld32(d + 28);
            a->bits = ld32(d + 32);
            a->nonint = (a->fmtflags & kAudioFormatFlagIsNonInterleaved) != 0;
            if (a->bits != 8 && a->bits != 16 && a->bits != 32) a->bits = 32;
        }
    }
}

/* AudioUnitSetParameter(ci, id, scope, elem, Float32 value (f1), frames) */
void au_fix_setparam(cpu_t *c) {
    au_t *a = au_find(ga_of(c->gpr[3]));
    double v;
    if (a && c->gpr[4] == 14 /* kHALOutputParam_Volume */) {
        memcpy(&v, &c->fpr[1], 8);
        a->vol = (float)v;
    }
}

void au_fix_start(cpu_t *c) { /* AudioOutputUnitStart(ci) */
    au_t *a = au_get(ga_of(c->gpr[3]));
    reg_t r3 = c->gpr[3];
    if (!a || !au_is_output(c, a)) {
        c->gpr[3] = r3;
        return;
    }
    c->gpr[3] = r3;
    if (!a->running) {
        a->rd = a->wr = 0;
        a->ird = a->iwr = 0;
        a->running = 1;
        if (a->in_on) native_input_start(a);
        if (!a->out_off && a->cbproc) native_start(a);
    }
    start_thread(c, a);
    c->gpr[3] = r3;
}

static void au_stop(au_t *a) {
    int k;
    if (!a || !a->running) return;
    /* (under the lock the audio thread takes to decide on a call and mark itself busy: otherwise it could start
       one just after the busy test below, and the app tore its objects down under a running IOProc - SimCity
       4's intro movie skipped: QuickTime's render called a half-destroyed object) */
    pthread_mutex_lock(&g_au_lock);
    a->running = 0;
    pthread_mutex_unlock(&g_au_lock);
    if (a->nau) AudioOutputUnitStop(a->nau);
    if (a->nin) AudioOutputUnitStop(a->nin);
    if (au_trace_on() && a->in_on)
        fprintf(stderr, "[au] %08llx: stopped (input calls %lu, overruns %lu, output pulls %lu renders %lu)\n",
            (u64)a->gci, a->icalls, a->ioverruns, a->pulls, a->renders);
    /* A stop from inside the unit's own callback (the Sound Manager's HAL input IOProc calls AudioDeviceStop
       when a recording is complete) does not wait for that callback: it waited for itself, 1000 x 1 ms, which
       timer coalescing stretched past 10 s in a background session - SPBRecord's async completion came after
       the app had given up (tests/ppc/sndrec on GG). The HAL defers such a stop too. PPCX_AU_SELFSTOPWAIT=1:
       waits as before. */
    if (a->busy && pthread_equal(a->busy_thr, pthread_self()) && !getenv("PPCX_AU_SELFSTOPWAIT")) return;
    for (k = 0; k < 1000 && a->busy; k++) usleep(1000); /* a render of this unit still running */
}

/* the unit's component is closed: nothing finds the record by its instance any more (a new component with the same
   number kept the old one's volume and format) */
static void au_forget(au_t *a) {
    pthread_mutex_lock(&g_au_lock);
    a->gci = 0;
    a->closed = 1;
    pthread_mutex_unlock(&g_au_lock);
}

void au_fix_stop(cpu_t *c) {
    au_stop(au_find(ga_of(c->gpr[3])));
}

void au_fix_close(cpu_t *c) { /* CloseComponent / AudioComponentInstanceDispose */
    au_t *a = au_find(ga_of(c->gpr[3]));
    if (!a) return;
    if (au_trace_on()) {
        char w[96];
        const char *guest_where(u32, char *, int);
        fprintf(
            stderr, "[au] %08llx: close (io %d) from %s\n", (u64)a->gci, a->ioproc, guest_where(c->lr, w, sizeof w));
    }
    au_stop(a);
    a->cbproc = 0;
    if (a->nau) {
        AudioUnitUninitialize(a->nau);
        AudioComponentInstanceDispose(a->nau);
        a->nau = 0;
    }
    if (a->nin) {
        AudioUnitUninitialize(a->nin);
        AudioComponentInstanceDispose(a->nin);
        a->nin = 0;
    }
    a->in_on = 0;
    a->incb = 0;
    au_forget(a);
}

/* AudioUnitRender(unit, flags, ts, bus, frames, AudioBufferList *) from a recording unit's input callback:
   recorded frames in the guest's format (silence for what is not recorded yet) */
static void input_sample_put(au_t *a, ga_t p, float v) {
    int be = (a->iflags & kAudioFormatFlagIsBigEndian) != 0;
    if (!mem_mapped(p, a->ibits / 8)) return;
    if (v > 1.f)
        v = 1.f;
    else if (v < -1.f)
        v = -1.f;
    if (a->iflags & kAudioFormatFlagIsFloat) {
        u32 u;
        memcpy(&u, &v, 4);
        u = be ? __builtin_bswap32(u) : u;
        memcpy(GPTR(p), &u, 4);
    } else if (a->ibits == 16) {
        u16 u = (u16)(int16_t)(v * 32767.f);
        u = be ? __builtin_bswap16(u) : u;
        memcpy(GPTR(p), &u, 2);
    } else if (a->ibits == 32) {
        u32 u = (a->iflags & 0x1f80) ? (u32)(int32_t)(v * 16777216.f) : (u32)(int32_t)((double)v * 2147483647.0);
        u = be ? __builtin_bswap32(u) : u;
        memcpy(GPTR(p), &u, 4);
    } else if (a->ibits == 8)
        (*(u8 *)GPTR(p)) = (u8)(int)(v * 127.f + 128.f);
}

/* AudioUnitRender on bus 1 of a unit that records (called from its input callback): the recorded frames in the
   format the guest set for that bus. */
void au_fix_render(cpu_t *c) {
    au_t *a = au_find(ga_of(c->gpr[3]));
    u32 n = c->gpr[7];
    ga_t abl = ga_of(c->gpr[8]);
    u32 nb, b, f, ch, bps, avail, take;
    /* other units render in their own guest code */
    if (!a || !a->in_on || c->gpr[6] != 1 || !abl || !mem_mapped(abl, 4)) return;
    bps = a->ibits / 8;
    avail = a->iwr - a->ird;
    take = n < avail ? n : avail;
    nb = ld32(abl);
    if (nb > 8) nb = 8;
    for (b = 0; b < nb; b++) {
        ga_t bp = ABUF(abl, b);
        u32 nch = a->inonint ? 1 : (a->ich ? a->ich : 2);
        ga_t data = ldp(bp + 8);
        u32 need = n * nch * bps;
        if (!data) { /* the guest asks the unit for the buffer */
            if (a->gbufsize < need * nb) {
                if (a->gbuf) mem_free(a->gbuf, a->gbufsize);
                a->gbufsize = (need * nb + 0xfff) & ~0xfffu;
                a->gbuf = mem_alloc(0, a->gbufsize, MEM_ANYWHERE);
            }
            data = a->gbuf + need * b;
            stp(bp + 8, data);
        }
        st32(bp, nch);
        st32(bp + 4, need);
        for (f = 0; f < n; f++)
            for (ch = 0; ch < nch; ch++) {
                u32 src = a->inonint ? b : ch, k = (a->ird + f) & (AU_RING - 1);
                input_sample_put(a, data + (f * nch + ch) * bps, f < take ? a->iring[2 * k + (src ? 1 : 0)] : 0);
            }
    }
    __sync_synchronize();
    a->ird += take;
    if (au_trace_on()) {
        static int k;
        if (k++ < 3)
            fprintf(stderr,
                "[au] %08llx: AudioUnitRender(bus 1, %u frames): %u recorded, %u buffer(s), %u bytes each\n",
                (u64)a->gci, n, take, nb, nb ? ld32(ABUF(abl, 0) + 4) : 0);
    }
    hook_skip(0);
}

/* ---- HAL properties, answered from the host's HAL ----
   The guest HAL reaches no coreaudiod: the default device was 0 and device properties failed. The
   10.4 calls (AudioHardware*, AudioDevice*) and the 10.5 AudioObject* ones are answered from the
   host's AudioObject API, values byte-swapped by property. */
/* The guest's device sample rate is its own. A guest's AudioDeviceSetProperty / AudioObjectSetPropertyData of the
   nominal rate went to this Mac's device: Kid Pix's recorder (Sound Manager input at 22 kHz) left this Mac's
   output at 96 kHz. And a device's rate of today (48 kHz here) was not one the apps knew: Snow Leopard's
   hardware ran at 44.1 kHz, and Kid Pix said "Bad wave format in opening recording device" at 48 kHz.
   The guest now sees a device at 44.1 kHz ('nsrt', 'asrt', the sample rate in 'sfmt' / 'pft '), whose
   available rates ('nsr#') are 44.1 and 48 kHz; its sets of those choose between them, other rates are
   refused (kAudioDeviceUnsupportedFormatError, as 10.6's hardware refused 22.05 kHz), and nothing is set
   on this Mac's device. IOProcs run at that rate; their output and input are resampled to and from the
   device's (as before, when the two differed). PPCX_AU_REALRATE=1: the device's own rate, sets passed on, as
   before; PPCX_AU_RATE=48000: the guest's rate at the start. */
static double g_vrate;

static int vrate_on(void) {
    static int v = -1;
    if (v < 0) {
        v = !getenv("PPCX_AU_REALRATE");
        g_vrate = getenv("PPCX_AU_RATE") && atof(getenv("PPCX_AU_RATE")) == 48000 ? 48000 : 44100;
    }
    return v;
}

static int vrate_ok(double r) {
    return r == 44100 || r == 48000;
}

static int prop_israte(u32 p) {
    return p == 'nsrt' || p == 'asrt';
}

static int prop_is_float64(u32 p) {
    return p == 'nsrt' || p == 'nsr#' || p == 'fsz#' || p == 'bsz#' || p == 'srat' || p == 'asrt' || p == 'vfsz';
}

static int prop_cfstr(u32 p) {
    return p == 'lnam' || p == 'lmak' || p == 'uid ' || p == 'muid' || p == 'modl' || p == 'lcnm' || p == 'lmkr' ||
           p == 'lsnm';
}

static void swap_out(u32 prop, ga_t g, const u8 *nat, u32 size) { /* host data into the guest's buffer */
    u32 i;
    if (!g || !mem_mapped(g, size ? size : 1)) return;
    if (prop == 'sfmt' || prop == 'pft ' || prop == 'sfma') { /* AudioStreamBasicDescription(s) */
        /* The virtual format ('sfmt', 'sfma': what IOProcs see) of float linear PCM is big-endian for the guest:
           the IOProc bridge (below) hands over big-endian Float32, and a PowerPC Mac's HAL says
           kAudioFormatFlagsNativeFloatPacked (0xb). The Sound Manager's HAL input component takes nothing
           else: with the host's flags (0x9) it removed its IOProc at SPBOpenDevice, and SPBRecord then waited
           for input for ever. PPCX_SFMT_HOSTFLAGS=1: the host's flags, as before. */
        static int hostflags = -1;
        if (hostflags < 0) hostflags = getenv("PPCX_SFMT_HOSTFLAGS") ? 1 : 0;
        for (i = 0; i + 40 <= size; i += 40) {
            double sr;
            u32 k;
            memcpy(&sr, nat + i, 8);
            if (prop != 'sfma' && vrate_on() && sr > 0) sr = g_vrate; /* (the guest's device rate, above) */
            st64f(g + i, sr);
            for (k = 8; k < 40; k += 4) {
                u32 v;
                memcpy(&v, nat + i + k, 4);
                if (k == 12 && prop != 'pft ' && !hostflags) {
                    u32 id;
                    memcpy(&id, nat + i + 8, 4);
                    if (id == kAudioFormatLinearPCM && (v & kAudioFormatFlagIsFloat)) v |= kAudioFormatFlagIsBigEndian;
                }
                st32(g + i + k, v);
            }
        }
        return;
    }
    if (prop_is_float64(prop)) {
        for (i = 0; i + 8 <= size; i += 8) {
            double d;
            memcpy(&d, nat + i, 8);
            st64f(g + i, d);
        }
        return;
    }
    if (prop == 'name' || prop == 'makr') {
        mem_copyout(g, nat, size);
        return;
    }
    for (i = 0; i + 4 <= size; i += 4) {
        u32 v;
        memcpy(&v, nat + i, 4);
        st32(g + i, v);
    }
}

static void swap_in(u32 prop, u8 *nat, ga_t g, ga_t size) { /* the guest's data for a set */
    u32 i;
    if (!mem_mapped(g, size ? size : 1)) return;
    if (prop_is_float64(prop))
        for (i = 0; i + 8 <= size; i += 8) {
            u64 u = (u64)ld32(g + i) << 32 | ld32(g + i + 4);
            memcpy(nat + i, &u, 8);
        }
    else
        for (i = 0; i + 4 <= size; i += 4) {
            u32 v = ld32(g + i);
            memcpy(nat + i, &v, 4);
        }
}

/* kAudioHardwarePropertyRunLoop: the guest's main run loop, retained (QuickTime releases it) */
static ga_t guest_main_runloop(cpu_t *c) {
    static u32 gm, rt;
    ga_t a[1], rl;
    if (!gm) {
        gm = guest_sym("CoreFoundation", "_CFRunLoopGetMain");
        rt = guest_sym("CoreFoundation", "_CFRetain");
    }
    if (!gm || !rt || !(rl = guest_call(c, gm, 0, a))) return 0;
    a[0] = rl;
    guest_call(c, rt, 1, a);
    return rl;
}

/* Properties whose data is an AudioValueTranslation (input pointer and size, output pointer and size): the name of a
   data source or a clock source, the device with a UID. The host was given a buffer that was never filled in and
   followed what was there as pointers (10.5's Photo Booth, asking for the microphone's name). The older forms that
   give C strings are gone from today's HAL: answered from the CFString ones. */
static u32 prop_avt(u32 p, int *cstr) {
    static const u32 old[][2] = {
        {'sscn', 'lscn'}, {'cscn', 'lcsn'}, {'mddn', 'mddc'}, {'cnlv', 'lcnl'}, {'chip', 'hipl'}};
    u32 i;
    *cstr = 0;
    for (i = 0; i < 5; i++)
        if (p == old[i][0]) {
            *cstr = 1;
            return old[i][1];
        }
    return p == 'lscn' || p == 'lcsn' || p == 'mddc' || p == 'lcnl' || p == 'hipl' || p == 'ssck' || p == 'csck' ||
                   p == 'duid' || p == 'pibi'
               ? p
               : 0;
}

static u32 prop_gsize(u32 p, u32 sz) {
    int k;
    return prop_cfstr(p) ? WSZ : prop_avt(p, &k) ? 4 * WSZ : sz;
}

/* A property whose value is an AudioValueTranslation (a device for its UID, a name for a data source): the input
   taken from guest memory, translated by this Mac's HAL, the answer written to the guest's output buffer. */
static OSStatus hal_get_avt(cpu_t *c, u32 obj, AudioObjectPropertyAddress *ad, u32 want, ga_t gdata, u32 *outsz) {
    AudioObjectPropertyAddress a2 = *ad;
    int cstr;
    u32 p = a2.mSelector = prop_avt(ad->mSelector, &cstr);
    ga_t gi, go;
    u32 gn, id = 0, outid = 0;
    int instr = p == 'duid' || p == 'pibi', outstr = !instr && p != 'ssck' && p != 'csck';
    CFStringRef is = 0, os = 0;
    UInt32 sz = sizeof(AudioValueTranslation);
    OSStatus e;
    AudioValueTranslation t = {instr ? (void *)&is : (void *)&id, instr ? sizeof is : 4,
        outstr ? (void *)&os : (void *)&outid, outstr ? sizeof os : 4};
    if (want < 4 * WSZ || !gdata || !mem_mapped(gdata, 4 * WSZ)) return kAudioHardwareBadPropertySizeError;
    gi = ldp(gdata);
    go = ldp(gdata + 2 * WSZ);
    gn = ld32(gdata + 3 * WSZ);
    if (!gi || !go || !mem_mapped(gi, 4) || !mem_mapped(go, gn ? gn : 1) || (!cstr && gn < (outstr ? WSZ : 4)))
        return kAudioHardwareIllegalOperationError;
    if (!instr)
        id = ld32(gi);
    else if (!(is = guest_cfstring_native(c, ldp(gi))))
        return kAudioHardwareIllegalOperationError;
    e = AudioObjectGetPropertyData(obj, &a2, 0, 0, &sz, &t);
    if (!e && cstr) {
        char b[256] = "";
        u32 n;
        if (os) CFStringGetCString(os, b, sizeof b, kCFStringEncodingMacRoman);
        if ((n = (u32)strlen(b) + 1) > gn) n = gn;
        if (n) {
            mem_copyout(go, b, n);
            st8(go + n - 1, 0);
            st32(gdata + 3 * WSZ, n);
        }
    } else if (!e && outstr)
        stp(go, os ? guest_cf_from_native(c, os) : 0);
    else if (!e)
        st32(go, outid);
    if (is) CFRelease(is);
    if (os) CFRelease(os);
    *outsz = 4 * WSZ;
    return e;
}

/* the AudioObject call behind every form: get (data != 0) or size (data == 0) of obj's property */
static OSStatus hal_get(cpu_t *c, u32 obj, AudioObjectPropertyAddress *ad, ga_t gsize, ga_t gdata, u32 *outsz) {
    u8 buf[4096];
    UInt32 sz = sizeof buf;
    OSStatus e;
    u32 want = gsize && mem_mapped(gsize, 4) ? ld32(gsize) : 0;
    if (ad->mSelector == 'rnlp') {
        if (gdata && want >= WSZ) stp(gdata, guest_main_runloop(c));
        *outsz = WSZ;
        return 0;
    }
    {
        int k;
        if (prop_avt(ad->mSelector, &k)) return hal_get_avt(c, obj, ad, want, gdata, outsz);
    }
    /* (IOProcStreamUsage: names an IOProc of the host's) */
    if (ad->mSelector == 'suse') return kAudioHardwareUnknownPropertyError;
    if (ad->mSelector == 'cfst' || ad->mSelector == 'svna') return kAudioHardwareUnknownPropertyError;
    if (obj != kAudioObjectSystemObject && vrate_on() && (prop_israte(ad->mSelector) || ad->mSelector == 'nsr#')) {
        u32 n = prop_israte(ad->mSelector) ? 8 : 32;
        double r[4] = {g_vrate, g_vrate, 44100, 48000};
        if (ad->mSelector == 'nsr#') {
            r[0] = r[1] = 44100;
            r[2] = r[3] = 48000;
        }
        if (prop_israte(ad->mSelector)) r[0] = g_vrate;
        if (gdata && want >= n && mem_mapped(gdata, n))
            for (u32 k = 0; k < n / 8; k++) st64f(gdata + 8 * k, r[k]);
        *outsz = n;
        return 0;
    }
    if (prop_cfstr(ad->mSelector)) {
        CFStringRef s = 0;
        sz = sizeof s;
        e = AudioObjectGetPropertyData(obj, ad, 0, 0, &sz, &s);
        if (!e && gdata) stp(gdata, s ? guest_cf_from_native(c, s) : 0);
        if (s) CFRelease(s);
        *outsz = WSZ;
        return e;
    }
    /* an AudioBufferList: 16-byte AudioBuffers here, 12 in the guest */
    if (ad->mSelector == kAudioDevicePropertyStreamConfiguration) {
        u32 nb, i, gsz;
        e = AudioObjectGetPropertyData(obj, ad, 0, 0, &sz, buf);
        if (e) return e;
        nb = ((AudioBufferList *)buf)->mNumberBuffers;
        gsz = ABUF(0, nb);
        if (gdata && want >= gsz && mem_mapped(gdata, gsz)) {
            st32(gdata, nb);
            for (i = 0; i < nb; i++) {
                AudioBuffer *ab = &((AudioBufferList *)buf)->mBuffers[i];
                st32(ABUF(gdata, i), ab->mNumberChannels);
                st32(ABUF(gdata, i) + 4, ab->mDataByteSize);
                stp(ABUF(gdata, i) + 8, 0);
            }
        }
        *outsz = gsz;
        return 0;
    }
    if (want < sz) sz = want;
    e = AudioObjectGetPropertyData(obj, ad, 0, 0, &sz, buf);
    if (!e) swap_out(ad->mSelector, gdata, buf, sz);
    *outsz = sz;
    return e;
}

void au_fix_hwget(cpu_t *c) { /* AudioHardwareGetProperty(prop, UInt32 *ioSize, void *data) */
    AudioObjectPropertyAddress ad = {c->gpr[3], kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    u32 sz = 0;
    OSStatus e = hal_get(c, kAudioObjectSystemObject, &ad, ga_of(c->gpr[4]), ga_of(c->gpr[5]), &sz);
    if (!e && c->gpr[4]) st32(c->gpr[4], sz);
    if (au_trace_on())
        fprintf(stderr, "[au] AudioHardwareGetProperty('%c%c%c%c') -> %d\n", (int)(c->gpr[3] >> 24),
            (int)((c->gpr[3] >> 16) & 255), (int)((c->gpr[3] >> 8) & 255), (int)(c->gpr[3] & 255), (int)e);
    hook_skip((u32)e);
}

/* AudioHardwareGetPropertyInfo(prop, UInt32 *outSize, Boolean *outWritable) */
void au_fix_hwinfo(cpu_t *c) {
    AudioObjectPropertyAddress ad = {c->gpr[3], kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    Boolean wr = 0;
    OSStatus e = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &ad, 0, 0, &sz);
    if (!e) AudioObjectIsPropertySettable(kAudioObjectSystemObject, &ad, &wr);
    sz = prop_gsize(c->gpr[3], sz);
    if (!e && c->gpr[4]) st32(c->gpr[4], sz);
    if (!e && c->gpr[5]) st8(c->gpr[5], wr);
    hook_skip((u32)e);
}

/* AudioDeviceGetProperty(dev, ch, isInput, prop, UInt32 *ioSize, void *data) */
void au_fix_devget(cpu_t *c) {
    AudioObjectPropertyAddress ad = {
        c->gpr[6], (c->gpr[5] & 0xff) ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput, c->gpr[4]};
    u32 sz = 0;
    OSStatus e = hal_get(c, c->gpr[3], &ad, ga_of(c->gpr[7]), ga_of(c->gpr[8]), &sz);
    if (e && ad.mElement == 0) {
        ad.mScope = kAudioObjectPropertyScopeGlobal;
        e = hal_get(c, c->gpr[3], &ad, ga_of(c->gpr[7]), ga_of(c->gpr[8]), &sz);
    }
    if (!e && c->gpr[7]) st32(c->gpr[7], sz);
    if (au_trace_on())
        fprintf(stderr, "[au] AudioDeviceGetProperty(%llu, '%c%c%c%c') -> %d\n", (u64)c->gpr[3], (int)(c->gpr[6] >> 24),
            (int)((c->gpr[6] >> 16) & 255), (int)((c->gpr[6] >> 8) & 255), (int)(c->gpr[6] & 255), (int)e);
    hook_skip((u32)e);
}

/* AudioDeviceGetPropertyInfo(dev, ch, isInput, prop, UInt32 *outSize, Boolean *outWritable) */
void au_fix_devinfo(cpu_t *c) {
    AudioObjectPropertyAddress ad = {
        c->gpr[6], (c->gpr[5] & 0xff) ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput, c->gpr[4]};
    UInt32 sz = 0;
    Boolean wr = 0;
    OSStatus e = AudioObjectGetPropertyDataSize(c->gpr[3], &ad, 0, 0, &sz);
    if (e && ad.mElement == 0) {
        ad.mScope = kAudioObjectPropertyScopeGlobal;
        e = AudioObjectGetPropertyDataSize(c->gpr[3], &ad, 0, 0, &sz);
    }
    if (!e) AudioObjectIsPropertySettable(c->gpr[3], &ad, &wr);
    sz = prop_gsize(c->gpr[6], sz);
    if (!e && c->gpr[7]) st32(c->gpr[7], sz);
    if (!e && c->gpr[8]) st8(c->gpr[8], wr);
    hook_skip((u32)e);
}

/* a guest's set of the device's rate (or of a format, which carries one): the guest's rate (above); 1 if taken here */
static void lis_notify(cpu_t *c, ga_t obj, u32 prop);

/* The guest sets a device's sample rate or format. This Mac's device is left alone; the guest's view of it
   (g_vrate) changes if the rate is one it may have, and its listeners are told. 0: another property; *err: the
   call's result. */
static int vrate_set(cpu_t *c, ga_t obj, u32 prop, ga_t g, u32 size, OSStatus *err) {
    double r = 0;
    au_t *a;
    if (obj == kAudioObjectSystemObject || !vrate_on()) return 0;
    if (prop_israte(prop) && size >= 8 && mem_mapped(g, 8)) {
        u64 u = (u64)ld32(g) << 32 | ld32(g + 4);
        memcpy(&r, &u, 8);
    } else if ((prop == 'sfmt' || prop == 'pft ') && size >= 40 && mem_mapped(g, 40)) {
        u64 u = (u64)ld32(g) << 32 | ld32(g + 4);
        memcpy(&r, &u, 8);
        /* (a format the guest's device has not: only Float32 linear PCM, as 10.6's hardware refused the Sound
           Manager's 8-bit 'raw ' with -201) */
        if (ld32(g + 8) != kAudioFormatLinearPCM || !(ld32(g + 12) & kAudioFormatFlagIsFloat) || ld32(g + 36) != 32)
            r = -1;
    } else
        return 0;
    if (au_trace_on())
        fprintf(stderr, "[au] guest sets '%c%c%c%c' of device %llu: %.0f Hz (%s)\n", prop >> 24, (prop >> 16) & 255,
            (prop >> 8) & 255, prop & 255, (u64)obj, r, vrate_ok(r) ? "taken" : "refused");
    if (!vrate_ok(r)) {
        *err = kAudioDeviceUnsupportedFormatError;
        return 1;
    }
    g_vrate = r;
    *err = 0;
    /* (IOProcs there already run at it too) */
    for (a = g_units; a; a = a->next)
        if (a->ioproc && !a->closed) a->rate = a->irate = r;
    lis_notify(c, obj, 'nsrt');
    lis_notify(c, obj, 'sfmt');
    lis_notify(c, obj, 'asrt');
    return 1;
}

/* AudioDeviceSetProperty(dev, when, ch, isInput, prop, UInt32 size, const void *data) */
void au_fix_devset(cpu_t *c) {
    AudioObjectPropertyAddress ad = {
        c->gpr[7], (c->gpr[6] & 0xff) ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput, c->gpr[5]};
    u8 buf[2048];
    ga_t size = c->gpr[8] > sizeof buf ? ga_of(sizeof buf) : ga_of(c->gpr[8]);
    OSStatus ve;
    if (vrate_set(c, ga_of(c->gpr[3]), ad.mSelector, ga_of(c->gpr[9]), c->gpr[8], &ve)) {
        hook_skip((u32)ve);
        return;
    }
    swap_in(ad.mSelector, buf, ga_of(c->gpr[9]), size);
    hook_skip((u32)AudioObjectSetPropertyData(c->gpr[3], &ad, 0, 0, size, buf));
}

static int obj_addr(cpu_t *c, AudioObjectPropertyAddress *ad) {
    ga_t g = ga_of(c->gpr[4]);
    if (!g || !mem_mapped(g, 12)) return 0;
    ad->mSelector = ld32(g);
    ad->mScope = ld32(g + 4);
    ad->mElement = ld32(g + 8);
    return 1;
}

void au_fix_objhas(cpu_t *c) {
    AudioObjectPropertyAddress ad;
    hook_skip(obj_addr(c, &ad) && AudioObjectHasProperty(c->gpr[3], &ad) ? 1 : 0);
}

void au_fix_objsettable(cpu_t *c) { /* (obj, addr, Boolean *) */
    AudioObjectPropertyAddress ad;
    Boolean wr = 0;
    OSStatus e;
    if (!obj_addr(c, &ad)) {
        hook_skip((u32)kAudioHardwareIllegalOperationError);
        return;
    }
    e = AudioObjectIsPropertySettable(c->gpr[3], &ad, &wr);
    if (!e && c->gpr[5]) st8(c->gpr[5], wr);
    hook_skip((u32)e);
}

/* (obj, addr, qsize, qdata, UInt32 *outSize): qualifiers are not passed */
void au_fix_objsize(cpu_t *c) {
    AudioObjectPropertyAddress ad;
    UInt32 sz = 0;
    OSStatus e;
    if (!obj_addr(c, &ad)) {
        hook_skip((u32)kAudioHardwareIllegalOperationError);
        return;
    }
    e = AudioObjectGetPropertyDataSize(c->gpr[3], &ad, 0, 0, &sz);
    sz = prop_gsize(ad.mSelector, sz);
    if (!e && c->gpr[7]) st32(c->gpr[7], sz);
    hook_skip((u32)e);
}

void au_fix_objget(cpu_t *c) { /* (obj, addr, qsize, qdata, UInt32 *ioSize, void *data) */
    AudioObjectPropertyAddress ad;
    u32 sz = 0;
    OSStatus e;
    if (!obj_addr(c, &ad)) {
        hook_skip((u32)kAudioHardwareIllegalOperationError);
        return;
    }
    e = hal_get(c, c->gpr[3], &ad, ga_of(c->gpr[7]), ga_of(c->gpr[8]), &sz);
    if (!e && c->gpr[7]) st32(c->gpr[7], sz);
    if (au_trace_on())
        fprintf(stderr, "[au] AudioObjectGetPropertyData(%llu, '%c%c%c%c') -> %d\n", (u64)c->gpr[3], ad.mSelector >> 24,
            (ad.mSelector >> 16) & 255, (ad.mSelector >> 8) & 255, ad.mSelector & 255, (int)e);
    hook_skip((u32)e);
}

void au_fix_objset(cpu_t *c) { /* (obj, addr, qsize, qdata, UInt32 size, const void *data) */
    AudioObjectPropertyAddress ad;
    u8 buf[4096];
    ga_t size = c->gpr[7] > sizeof buf ? ga_of(sizeof buf) : ga_of(c->gpr[7]);
    OSStatus ve;
    if (!obj_addr(c, &ad)) {
        hook_skip((u32)kAudioHardwareIllegalOperationError);
        return;
    }
    if (vrate_set(c, ga_of(c->gpr[3]), ad.mSelector, ga_of(c->gpr[8]), c->gpr[7], &ve)) {
        hook_skip((u32)ve);
        return;
    }
    swap_in(ad.mSelector, buf, ga_of(c->gpr[8]), size);
    hook_skip((u32)AudioObjectSetPropertyData(c->gpr[3], &ad, 0, 0, size, buf));
}

/* Guest property listeners. They were taken and never called. The changes the guest itself makes here (its
   device rate, vrate_set) are now told to the listeners on that device, as the HAL tells them: the Sound
   Manager's input component sets a format and waits in its run loop for the 'sfmt' notification
   (SPBSetDeviceInfo of a rate the device has never came back). Device listeners
   (AudioDeviceAddPropertyListener: proc(dev, ch, isInput, prop, client)) and object listeners
   (AudioObjectAddPropertyListener: proc(obj, 1, &address, client)) on the device are called, on the
   guest thread that made the change, before its call returns. Stream listeners are taken, not called. */
/* form 1: device, 2: object */
typedef struct {
    ga_t obj, ch, isin;
    u32 prop, scope, proc;
    ga_t ref;
    int form;
} glis_t;

static glis_t g_listeners[64];
static int g_nlisteners;

static void lis_add(int form, ga_t obj, ga_t ch, ga_t isin, u32 prop, u32 scope, u32 proc, ga_t ref) {
    int k;
    pthread_mutex_lock(&g_au_lock);
    for (k = 0; k < g_nlisteners; k++)
        if (g_listeners[k].form == form && g_listeners[k].obj == obj && g_listeners[k].prop == prop &&
            g_listeners[k].proc == proc && g_listeners[k].isin == isin && g_listeners[k].ref == ref)
            break;
    if (k == g_nlisteners && g_nlisteners < 64) {
        glis_t l = {obj, ch, isin, prop, scope, proc, ref, form};
        g_listeners[g_nlisteners++] = l;
    }
    pthread_mutex_unlock(&g_au_lock);
}

static void lis_remove(int form, ga_t obj, u32 prop, u32 proc) {
    int k, j = 0;
    pthread_mutex_lock(&g_au_lock);
    for (k = 0; k < g_nlisteners; k++)
        if (!(g_listeners[k].form == form && g_listeners[k].obj == obj && g_listeners[k].prop == prop &&
                g_listeners[k].proc == proc))
            g_listeners[j++] = g_listeners[k];
    g_nlisteners = j;
    pthread_mutex_unlock(&g_au_lock);
}

/* Calls the guest's listeners for property prop of an audio object. */
static void lis_notify(cpu_t *c, ga_t obj, u32 prop) {
    glis_t l[64];
    int n, k;
    pthread_mutex_lock(&g_au_lock);
    n = g_nlisteners;
    memcpy(l, g_listeners, sizeof(glis_t) * (size_t)n);
    pthread_mutex_unlock(&g_au_lock);
    for (k = 0; k < n; k++) {
        ga_t a[5];
        if (l[k].obj != obj || (l[k].prop != prop && l[k].prop != '****')) continue;
        if (au_trace_on())
            fprintf(stderr, "[au] '%c%c%c%c' of device %llu changed: listener %08x\n", prop >> 24, (prop >> 16) & 255,
                (prop >> 8) & 255, prop & 255, (u64)obj, l[k].proc);
        if (l[k].form == 1) {
            a[0] = obj;
            a[1] = l[k].ch;
            a[2] = l[k].isin;
            a[3] = prop;
            a[4] = l[k].ref;
            guest_call(c, l[k].proc, 5, a);
        } else {
            u32 m = guest_scratch_mark(), ad = guest_scratch(12);
            st32(ad, prop);
            st32(ad + 4, l[k].scope);
            st32(ad + 8, 0);
            a[0] = obj;
            a[1] = 1;
            a[2] = ad;
            a[3] = l[k].ref;
            guest_call(c, l[k].proc, 4, a);
            guest_scratch_release(m);
        }
    }
}

/* stream listeners: taken, not called */
void au_fix_objlistener(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void au_fix_devlis_add(cpu_t *c) {
    lis_add(1, ga_of(c->gpr[3]), ga_of(c->gpr[4]), ga_of(c->gpr[5]) & 0xff, c->gpr[6], 0, c->gpr[7], ga_of(c->gpr[8]));
    hook_skip(0);
}

void au_fix_devlis_remove(cpu_t *c) {
    lis_remove(1, ga_of(c->gpr[3]), c->gpr[6], c->gpr[7]);
    hook_skip(0);
}

void au_fix_objlis_add(cpu_t *c) { /* (obj, const AudioObjectPropertyAddress *, proc, client) */
    AudioObjectPropertyAddress ad;
    if (obj_addr(c, &ad)) lis_add(2, ga_of(c->gpr[3]), 0, 0, ad.mSelector, ad.mScope, c->gpr[5], ga_of(c->gpr[6]));
    hook_skip(0);
}

void au_fix_objlis_remove(cpu_t *c) {
    AudioObjectPropertyAddress ad;
    if (obj_addr(c, &ad)) lis_remove(2, ga_of(c->gpr[3]), ad.mSelector, c->gpr[5]);
    hook_skip(0);
}

/* AudioUnitGetProperty(unit, kAudioUnitProperty_FastDispatch, scope, kAudioUnitRenderSelect, data, ioSize):
   AudioQueue renders its recording unit through the fast-dispatch render proc, not AudioUnitRender. For a
   recording unit the proc is a stub that puts the unit in r3 and goes on in AudioUnitRender (hooked). */
void au_fix_getprop(cpu_t *c) {
    au_t *a = au_find(ga_of(c->gpr[3]));
    static u32 ren;
    ga_t d = ga_of(c->gpr[7]), szp = ga_of(c->gpr[8]);
    u32 st;
    if (au_trace_on() && c->gpr[4] == kAudioUnitProperty_FastDispatch)
        fprintf(stderr, "[au] %08llx: fast-dispatch %llu asked (unit %s, input %d)\n", (u64)c->gpr[3], (u64)c->gpr[6],
            a ? "known" : "unknown", a ? a->in_on : -1);
    if (!a || !a->in_on || c->gpr[4] != kAudioUnitProperty_FastDispatch || c->gpr[6] != kAudioUnitRenderSelect || !d ||
        !mem_mapped(d, 4))
        return;
    if (!ren && !(ren = guest_sym("AudioUnit", "_AudioUnitRender"))) return;
    if (!(st = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return;
    {
        const u32 code[] = {0x3c600000u | (a->gci >> 16), 0x60630000u | (a->gci & 0xffff), /* lis r3 ; ori r3 */
            /* lis r12 ; ori r12 */
            0x3d800000u | (ren >> 16), 0x618c0000u | (ren & 0xffff),
            /* clrldi r3,r3,32 ; clrldi r12,r12,32 */
            WSZ == 8 ? 0x78630020u : 0x60000000u, WSZ == 8 ? 0x798c0020u : 0x60000000u,
            /* mtctr r12 ; bctr */
            0x7d8903a6u, 0x4e800420u};
        u32 k;
        for (k = 0; k < 8; k++) st32(st + 4 * k, code[k]);
    }
    stp(d, st);
    if (szp && mem_mapped(szp, 4)) st32(szp, WSZ);
    if (au_trace_on()) fprintf(stderr, "[au] %08llx: fast-dispatch render -> stub %08x\n", (u64)a->gci, st);
    hook_skip(0);
}

/* ---- HAL IOProcs (GarageBand's audio engine: "Error code 25974 was returned by the Audio driver", the
   guest's HAL knowing no device, AudioDeviceAddIOProc -> '!dev'). An IOProc on a device is played as an
   output unit's render callback is: on a guest thread of its own, its output buffers (the device's format
   as the guest was told it: Float32, interleaved, big-endian) resampled into the native output. On a device
   that records, its input buffers come from a native input unit (resampled to the device's rate).
   PPCX_NO_HALIO=1 leaves the guest's HAL. ---- */
int au_halio_on(void) {
    return au_on() && !getenv("PPCX_NO_HALIO");
}

static u32 g_next_ioproc_id = 0x7e100000u;

/* frames in each call: the device's, which the guest may have set */
static void io_buffer_size(au_t *a) {
    AudioObjectPropertyAddress ad = {
        kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 f = 0, sz = sizeof f;
    a->nframes =
        !AudioObjectGetPropertyData((AudioObjectID)a->hdev, &ad, 0, 0, &sz, &f) && f >= 32 && f <= 4096 ? f : 512;
}

/* The record for an IOProc the guest added to an audio device (key names the pair): rate, channels and, for the
   default input device, recording, as the device has them. */
static au_t *io_new(ga_t key, ga_t dev, ga_t proc, ga_t ref) {
    au_t *a = au_get(key);
    if (!a) return 0;
    a->ioproc = 1;
    a->output = 0;
    a->hdev = dev;
    a->cbproc = proc;
    a->cbref = ref;
    a->running = 0;
    {
        AudioObjectPropertyAddress ad = {
            kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        Float64 r = 0;
        UInt32 sz = sizeof r;
        if (!AudioObjectGetPropertyData(dev, &ad, 0, 0, &sz, &r) && r > 1000) a->rate = r;
        /* (the guest's device rate, above: resampled to and from the device's) */
        if (vrate_on()) a->rate = g_vrate;
        io_buffer_size(a);
        ad.mSelector = kAudioDevicePropertyStreamFormat;
        ad.mScope = kAudioDevicePropertyScopeOutput;
        {
            AudioStreamBasicDescription d;
            sz = sizeof d;
            if (!AudioObjectGetPropertyData(dev, &ad, 0, 0, &sz, &d) && d.mChannelsPerFrame >= 1 &&
                d.mChannelsPerFrame <= 8)
                a->ch = d.mChannelsPerFrame;
        }
        /* a device that records: its input buffers (Float32, interleaved, big-endian, as the guest was told) from
           a native input unit on the default input device - only for the default input device itself: an IOProc
           on the output device that also had input streams started recording, and macOS asked whether Mactracker
           (which plays its startup chimes) may use the microphone. PPCX_NO_HALIN=1: no input buffers at all;
           PPCX_HALIN_ANY=1: any device with input streams, as before */
        ad.mScope = kAudioDevicePropertyScopeInput;
        {
            AudioStreamBasicDescription d;
            sz = sizeof d;
            AudioObjectID din = 0;
            UInt32 dsz = sizeof din;
            AudioObjectPropertyAddress da = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &da, 0, 0, &dsz, &din)) din = 0;
            if (!getenv("PPCX_NO_HALIN") && (din == dev || getenv("PPCX_HALIN_ANY")) &&
                !AudioObjectGetPropertyData(dev, &ad, 0, 0, &sz, &d) && d.mChannelsPerFrame >= 1 &&
                d.mChannelsPerFrame <= 8) {
                a->ioin = d.mChannelsPerFrame;
                a->ich = d.mChannelsPerFrame;
                a->ibits = 32;
                a->inonint = 0;
                a->iflags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsPacked;
            }
        }
    }
    a->irate = a->rate;
    a->fmtflags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsPacked;
    a->bits = 32;
    a->nonint = 0;
    if (au_trace_on())
        fprintf(stderr, "[au] IOProc %08llx (client %08llx) on device %llu: %.0f Hz, %u ch, %u frames -> key %08llx\n",
            (u64)proc, (u64)ref, (u64)dev, a->rate, a->ch, a->nframes, (u64)key);
    return a;
}

static au_t *io_find(ga_t dev, ga_t procOrId) {
    au_t *a;
    pthread_mutex_lock(&g_au_lock);
    for (a = g_units; a; a = a->next)
        if (a->ioproc && a->hdev == dev && a->gci == procOrId) break;
    pthread_mutex_unlock(&g_au_lock);
    return a;
}

void au_fix_dev_addio(cpu_t *c) { /* AudioDeviceAddIOProc(dev, proc, client) */
    if (au_trace_on()) {
        char w[96];
        const char *guest_where(u32, char *, int);
        fprintf(stderr, "[au] add IOProc(%llu, %08llx, %08llx) from %s\n", (u64)c->gpr[3], (u64)c->gpr[4],
            (u64)c->gpr[5], guest_where(c->lr, w, sizeof w));
    }
    if (!io_new(ga_of(c->gpr[4]), ga_of(c->gpr[3]), ga_of(c->gpr[4]), ga_of(c->gpr[5]))) return;
    hook_skip(0);
}

/* AudioDeviceCreateIOProcID(dev, proc, client, AudioDeviceIOProcID *out) */
void au_fix_dev_createio(cpu_t *c) {
    u32 id = __sync_add_and_fetch(&g_next_ioproc_id, 0x10);
    ga_t out = ga_of(c->gpr[6]);
    if (!c->gpr[4] || !io_new(id, ga_of(c->gpr[3]), ga_of(c->gpr[4]), ga_of(c->gpr[5]))) return;
    if (out && mem_mapped(out, WSZ)) stp(out, id);
    hook_skip(0);
}

static void io_close(au_t *a) {
    if (!a) return;
    if (au_trace_on()) fprintf(stderr, "[au] %08llx: IOProc removed\n", (u64)a->gci);
    au_stop(a);
    a->cbproc = 0;
    if (a->nau) {
        AudioUnitUninitialize(a->nau);
        AudioComponentInstanceDispose(a->nau);
        a->nau = 0;
    }
    if (a->nin) {
        AudioUnitUninitialize(a->nin);
        AudioComponentInstanceDispose(a->nin);
        a->nin = 0;
    }
    au_forget(a);
}

/* AudioDeviceRemoveIOProc(dev, proc) / AudioDeviceDestroyIOProcID(dev, id) */
void au_fix_dev_removeio(cpu_t *c) {
    au_t *a = io_find(ga_of(c->gpr[3]), ga_of(c->gpr[4]));
    if (au_trace_on()) {
        char w[96];
        const char *guest_where(u32, char *, int);
        fprintf(stderr, "[au] remove IOProc(%llu, %08llx) from %s: %s\n", (u64)c->gpr[3], (u64)c->gpr[4],
            guest_where(c->lr, w, sizeof w), a ? "ours" : "not ours");
    }
    if (!a) return;
    io_close(a);
    hook_skip(0);
}

/* AudioDeviceStart(dev, procOrId) / AudioDeviceStartAtTime(dev, procOrId, ...) */
void au_fix_dev_start(cpu_t *c) {
    ga_t dev = ga_of(c->gpr[3]), key = ga_of(c->gpr[4]);
    au_t *a;
    int any = 0;
    if (au_trace_on()) {
        fprintf(stderr, "[au] AudioDeviceStart(%llu, %08llx):", (u64)dev, (u64)key);
        for (a = g_units; a; a = a->next)
            fprintf(stderr, " [%08llx io %d dev %llu proc %08llx run %d]", (u64)a->gci, a->ioproc, (u64)a->hdev,
                (u64)a->cbproc, a->running);
        fprintf(stderr, "\n");
    }
    /* (NULL: the device's hardware alone; each IOProc is started by its own call) */
    if (!key) {
        c->gpr[3] = dev;
        hook_skip(0);
        return;
    }
    for (a = g_units; a; a = a->next) {
        if (!a->ioproc || a->hdev != dev || !a->cbproc || a->gci != key) continue;
        any = 1;
        if (!a->running) {
            /* (the silence before the first call, at every start) */
            a->rd = a->wr = 0;
            a->rs_pos = 0;
            a->ird = a->iwr = 0;
            a->pace_init = 0;
            io_buffer_size(a);
            {
                const char *e = getenv("PPCX_HALIO_DELAYMS");
                a->go_at = mono_ns() + (u64)((e ? atof(e) : 100.0) * 1e6);
            }
            a->running = 1;
            native_start(a);
            if (a->ioin && native_input_start(a)) a->ioin = 0; /* (no input unit: no input buffers) */
        }
        start_thread(c, a);
    }
    /* an IOProc not ours: the guest's HAL (a NULL one: the device alone, answered) */
    if (!any && key) return;
    c->gpr[3] = dev;
    hook_skip(0);
}

void au_fix_dev_stop(cpu_t *c) { /* AudioDeviceStop(dev, procOrId) */
    ga_t dev = ga_of(c->gpr[3]), key = ga_of(c->gpr[4]);
    au_t *a;
    int any = 0;
    if (!key) {
        hook_skip(0);
        return;
    }
    for (a = g_units; a; a = a->next)
        if (a->ioproc && a->hdev == dev && a->gci == key) {
            au_stop(a);
            any = 1;
        }
    if (any) hook_skip(0);
}

/* An output unit's AudioDevice properties ('fsiz', 'ltnc', 'saft', 'vfsz', 'dch2', 'srnd'...): 10.6's AUHAL
   answers them from its device; the guest's has none and said kAudioUnitErr_InvalidProperty. QuickTime
   sizes its renders from them: its AudioContextProcessor then called through a NULL converter in the
   render callback (Halo's sound: SIGBUS at 0, QuickTimeComponents' RenderInputProc). When the guest's call
   fails so on an output unit, the default output device answers (liboah's fix); CurrentDevice, answered 0,
   is that device. PPCX_NO_AUDEVPROPS=1: as before. */
/* the arguments of the AudioUnitGetProperty(Info) calls under way, for their returns; a call is known by its stack
   pointer (a unit's own code asks other units while it answers, and the inner call's arguments took the outer's place)
 */
typedef struct {
    reg_t r1;
    ga_t arg[6];
    int info;
} getprop_call_t;

static __thread getprop_call_t t_getprop[8];
static __thread unsigned t_ngetprop;

static void getprop_save(cpu_t *c, int info) {
    getprop_call_t *g = &t_getprop[t_ngetprop++ % 8];
    int k;
    g->r1 = c->gpr[1];
    g->info = info;
    for (k = 0; k < 6; k++) g->arg[k] = ga_of(c->gpr[3 + k]);
}

static getprop_call_t *getprop_saved(cpu_t *c) {
    unsigned k;
    getprop_call_t *g;
    for (k = 1; k <= 8; k++)
        if ((g = &t_getprop[(t_ngetprop - k) % 8])->r1 == c->gpr[1]) return g;
    return 0;
}

static int devprops_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_AUDEVPROPS");
    return v;
}

void au_fix_getprop_save(cpu_t *c) {
    getprop_save(c, 0);
    au_fix_getprop(c);
}

void au_fix_getinfo_save(cpu_t *c) {
    getprop_save(c, 1);
}

static AudioObjectID default_out(void) {
    AudioObjectPropertyAddress ad = {
        kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectID d = 0;
    UInt32 sz = sizeof d;
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &ad, 0, 0, &sz, &d);
    return d;
}

/* After AudioUnitGetProperty(Info): a property of the output unit's device that the guest's own unit could not
   answer is taken from this Mac's audio system. */
void au_ret_getprop(cpu_t *c, ga_t a0) {
    getprop_call_t *g = getprop_saved(c);
    ga_t gci, p4, p5;
    u32 prop, scope, elem;
    int info;
    au_t *a;
    OSStatus e;
    (void)a0;
    if (!devprops_on() || !g) return;
    gci = g->arg[0];
    prop = g->arg[1];
    scope = g->arg[2];
    elem = g->arg[3];
    p4 = g->arg[4];
    p5 = g->arg[5];
    info = g->info;
    /* StreamFormat of an output unit's output scope (element 0): 10.6's AUHAL answers its device's format
       (Float32, interleaved, big-endian here); the guest's, with no device, its canonical non-interleaved one.
       NSSound builds its converter's output from that (the non-interleaved flag kept, 4 bytes a sample times
       the channels a frame) and AudioConverterNew said 'fmt?': every NSSound was nil (soundNamed:, files,
       data: tests/ppc/snq). The device's format answers then. PPCX_NO_AUOUTFMT=1: as before. */
    if (!info && prop == kAudioUnitProperty_StreamFormat && scope == kAudioUnitScope_Output && elem == 0 &&
        c->gpr[3] == 0 && p4 && mem_mapped(p4, 40) && (ld32(p4 + 12) & kAudioFormatFlagIsNonInterleaved) &&
        !getenv("PPCX_NO_AUOUTFMT")) {
        u32 save[10], k, sz = 0;
        AudioObjectPropertyAddress ad = {kAudioDevicePropertyStreamFormat, kAudioDevicePropertyScopeOutput, 0};
        pthread_mutex_lock(&g_au_lock);
        a = au_find(gci);
        pthread_mutex_unlock(&g_au_lock);
        if (!a) a = au_get(gci);
        if (a && au_is_output(c, a)) {
            for (k = 0; k < 10; k++) save[k] = ld32(p4 + 4 * k);
            e = hal_get(c, default_out(), &ad, p5, p4, &sz);
            if (e || sz < 40 || ld32(p4 + 8) != kAudioFormatLinearPCM) {
                for (k = 0; k < 10; k++) st32(p4 + 4 * k, save[k]);
            }
            /* (the unit's own sample rate) */
            else {
                st32(p4, save[0]);
                st32(p4 + 4, save[1]);
            }
            if (au_trace_on())
                fprintf(stderr, "[au] %08llx: output StreamFormat -> the device's (%d, flags %08x)\n", (u64)gci, (int)e,
                    ld32(p4 + 12));
        }
        return;
    }
    if (!(prop >= 0x20202020u && (s32)c->gpr[3] == kAudioUnitErr_InvalidProperty) &&
        !(!info && prop == kAudioOutputUnitProperty_CurrentDevice && c->gpr[3] == 0 && p4 && mem_mapped(p4, 4) &&
            ld32(p4) == 0))
        return;
    pthread_mutex_lock(&g_au_lock);
    a = au_find(gci);
    pthread_mutex_unlock(&g_au_lock);
    if (!a) a = au_get(gci);
    if (!a || !au_is_output(c, a)) return;
    if (prop == kAudioOutputUnitProperty_CurrentDevice) {
        AudioObjectID d = default_out();
        if (d) st32(p4, d);
        if (au_trace_on()) fprintf(stderr, "[au] %08llx: CurrentDevice -> default output %u\n", (u64)gci, (unsigned)d);
        return;
    }
    {
        AudioObjectPropertyAddress ad = {
            prop, scope == kAudioUnitScope_Input ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput, 0};
        AudioObjectID dev = default_out();
        u32 sz = 0;
        /* Info: (unit, prop, scope, elem, UInt32 *outSize, Boolean *outWritable) */
        if (info) {
            UInt32 n = 0;
            Boolean wr = 0;
            e = AudioObjectGetPropertyDataSize(dev, &ad, 0, 0, &n);
            if (e) {
                ad.mScope = kAudioObjectPropertyScopeGlobal;
                e = AudioObjectGetPropertyDataSize(dev, &ad, 0, 0, &n);
            }
            if (!e) {
                AudioObjectIsPropertySettable(dev, &ad, &wr);
                if (p4 && mem_mapped(p4, 4)) st32(p4, n);
                if (p5 && mem_mapped(p5, 1)) st8(p5, wr ? 1 : 0);
            }
            sz = n;
        } else { /* Get: (unit, prop, scope, elem, void *data, UInt32 *ioSize) */
            e = hal_get(c, dev, &ad, p5, p4, &sz);
            if (e) {
                ad.mScope = kAudioObjectPropertyScopeGlobal;
                e = hal_get(c, dev, &ad, p5, p4, &sz);
            }
            if (!e && p5 && mem_mapped(p5, 4)) st32(p5, sz);
        }
        if (au_trace_on())
            fprintf(stderr, "[au] %08llx: AudioUnitGetProperty%s('%c%c%c%c') from device %u -> %d (size %u)\n",
                (u64)gci, info ? "Info" : "", prop >> 24, (prop >> 16) & 255, (prop >> 8) & 255, prop & 255,
                (unsigned)dev, (int)e, sz);
        c->gpr[3] = (u32)(s32)e;
    }
}
