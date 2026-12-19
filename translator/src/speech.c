/* speech.c - the Speech Synthesis Manager (10.6's SpeechSynthesis.framework) on this Mac's.

   10.6's synthesizer finds its voices in /System/Library/Speech/Voices, which today's macOS no longer has
   (and the root's copy never had): CountVoices said 0 and Kid Pix Deluxe 4 quit at launch. Rosetta bridged
   speech to the host; here the guest's calls are this Mac's Carbon speech API, which still has every voice.
   Guest structures are big-endian, mac68k-aligned (as the host's). Channels are handles of our own.
   Callbacks (soSpeechDoneCallBack and the others) are kept but not called: speech is asynchronous as
   before, and SpeechBusy / soStatus tell when it ends. PPCX_NO_SPEECH=1: the guest's own synthesizer. */
#include "ppcx.h"
#include <ApplicationServices/ApplicationServices.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define R(n) (c->gpr[n])
#define NCH 64
static struct { SpeechChannel ch; u32 refcon; u32 done_cb; int speaking; } g_channels[NCH];
static pthread_mutex_t g_speech_lock = PTHREAD_MUTEX_INITIALIZER;
#define CH_TAG 0x5ce00000u
#define H_SPWAIT 0x2ff5u
#define SPQ 32
static struct { u32 gch, refcon, fn; } g_spq[SPQ];
static int g_spq_h, g_spq_t, g_sp_started;
static u32 g_sp_stub;
static pthread_mutex_t g_spq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_spq_cv = PTHREAD_COND_INITIALIZER;
static void sp_native_done(SpeechChannel ch, long ref) {
    u32 k = (u32)(uintptr_t)ref, fn = 0, rc = 0;
    (void)ch;
    pthread_mutex_lock(&g_speech_lock);
    if (k < NCH && g_channels[k].ch && g_channels[k].speaking) { g_channels[k].speaking = 0; fn = g_channels[k].done_cb; rc = g_channels[k].refcon; }
    pthread_mutex_unlock(&g_speech_lock);
    if (!fn) return;
    pthread_mutex_lock(&g_spq_mu);
    if ((g_spq_t + 1) % SPQ != g_spq_h) {
        g_spq[g_spq_t].gch = CH_TAG + k; g_spq[g_spq_t].refcon = rc; g_spq[g_spq_t].fn = fn;
        g_spq_t = (g_spq_t + 1) % SPQ;
        pthread_cond_signal(&g_spq_cv);
    }
    pthread_mutex_unlock(&g_spq_mu);
}
static void sp_start_thread(cpu_t *c) {
    u32 fn, m, tid, a[4];
    if (g_sp_started) return;
    fn = guest_sym("libSystem.B.dylib", "_pthread_create"); if (!fn) fn = guest_sym("libSystem", "_pthread_create");
    if (!fn) return;
    g_sp_stub = mem_alloc(0x10000000u, 4096, MEM_ANYWHERE);
    if (!g_sp_stub) return;
    /* +0 bcl 20,31,.+4 ; +4 H_SPWAIT ; +8 blr ; +12 mtctr r12 ; +16 bctrl ; +20 b +4 */
    st32(g_sp_stub + 0,  0x429f0005u);
    st32(g_sp_stub + 4,  0x04000000u | H_SPWAIT);
    st32(g_sp_stub + 8,  0x4e800020u);
    st32(g_sp_stub + 12, 0x7d8903a6u);
    st32(g_sp_stub + 16, 0x4e800421u);
    st32(g_sp_stub + 20, 0x4bfffff0u);
    g_sp_started = 1;
    m = guest_scratch_mark(); tid = guest_scratch(4);
    a[0] = tid; a[1] = 0; a[2] = g_sp_stub; a[3] = 0;
    guest_call(c, fn, 4, a);
    guest_scratch_release(m);
}
int speech_hostcall(cpu_t *c, u32 n) {
    u32 gch = 0, rc = 0, fn = 0;
    if (n != H_SPWAIT) return -1;
    pthread_mutex_lock(&g_spq_mu);
    while (g_spq_h == g_spq_t) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50000000L; if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&g_spq_cv, &g_spq_mu, &ts);
        if (g_spq_h == g_spq_t) {
            int k;
            pthread_mutex_unlock(&g_spq_mu);
            for (k = 0; k < NCH; k++) {
                SpeechChannel ch = 0; int spk = 0;
                pthread_mutex_lock(&g_speech_lock);
                if (g_channels[k].ch && g_channels[k].done_cb && g_channels[k].speaking) { ch = g_channels[k].ch; spk = 1; }
                pthread_mutex_unlock(&g_speech_lock);
                if (spk && ch) {
                    SpeechStatusInfo st; memset(&st, 0, sizeof st);
                    if (!GetSpeechInfo(ch, soStatus, &st) && !st.outputBusy && !st.outputPaused) sp_native_done(ch, (long)k);
                }
            }
            pthread_mutex_lock(&g_spq_mu);
        }
    }
    gch = g_spq[g_spq_h].gch; rc = g_spq[g_spq_h].refcon; fn = g_spq[g_spq_h].fn;
    g_spq_h = (g_spq_h + 1) % SPQ;
    pthread_mutex_unlock(&g_spq_mu);
    c->gpr[3] = gch; c->gpr[4] = rc; c->gpr[12] = fn;
    c->lr = g_sp_stub + 12;
    return 0;
}

static SpeechChannel chan_native(u32 h) {
    u32 k = h - CH_TAG;
    if ((h & 0xfff00000u) != CH_TAG || k >= NCH) return 0;
    return g_channels[k].ch;
}
static void put_voice(u32 ga, const VoiceSpec *v) { if (ga) { st32(ga, (u32)v->creator); st32(ga + 4, (u32)v->id); } }
static void get_voice(u32 ga, VoiceSpec *v) { v->creator = (OSType)ld32(ga); v->id = (OSType)ld32(ga + 4); }
static void put_desc(u32 ga, u32 len, const VoiceDescription *d) {   /* VoiceDescription, 362 bytes */
    u8 b[362]; u32 k;
    memset(b, 0, sizeof b);
#define P32(o, v) do { u32 x_ = (u32)(v); b[o] = (u8)(x_ >> 24); b[o + 1] = (u8)(x_ >> 16); b[o + 2] = (u8)(x_ >> 8); b[o + 3] = (u8)x_; } while (0)
#define P16(o, v) do { u16 x_ = (u16)(v); b[o] = (u8)(x_ >> 8); b[o + 1] = (u8)x_; } while (0)
    P32(0, 362); P32(4, d->voice.creator); P32(8, d->voice.id); P32(12, d->version);
    memcpy(b + 16, d->name, 64); memcpy(b + 80, d->comment, 256);
    P16(336, d->gender); P16(338, d->age); P16(340, d->script); P16(342, d->language); P16(344, d->region);
    for (k = 0; k < 4; k++) P32(346 + 4 * k, d->reserved[k]);
    if (len > sizeof b) len = sizeof b;
    if (ga && len) mem_copyout(ga, b, len);
}
static CFStringRef text_of(u32 ga, u32 n) {        /* the guest's text: Mac Roman, as 10.6's SpeakText took it */
    if (!ga || !n || !mem_mapped(ga, n)) return 0;
    return CFStringCreateWithBytes(0, (const UInt8 *)GPTR(ga), (CFIndex)n, kCFStringEncodingMacRoman, false);
}
static int speech_trace_on(void) { static int t = -1; if (t < 0) t = getenv("PPCX_SPEECHTRACE") ? 1 : 0; return t; }

void br_CountVoices(cpu_t *c) { SInt16 n = 0; OSErr e = CountVoices(&n); if (R(3)) st16(R(3), (u16)n); if (speech_trace_on()) fprintf(stderr, "[speech] %d voices\n", n); R(3) = (u32)(s32)e; }
void br_GetIndVoice(cpu_t *c) { VoiceSpec v; OSErr e = GetIndVoice((SInt16)R(3), &v); if (!e) put_voice(R(4), &v); R(3) = (u32)(s32)e; }
/* The system default voice, for a NULL VoiceSpec: 10.6 described it (NSSpeechSynthesizer's defaultVoice asks so),
   this Mac answers -50. Taken from a new channel of the default voice. PPCX_NO_SPEECHDEFAULT=1: as before. */
static VoiceSpec *default_voice(VoiceSpec *v) {
    SpeechChannel ch = 0; OSErr e;
    if (getenv("PPCX_NO_SPEECHDEFAULT") || NewSpeechChannel(0, &ch)) return 0;
    memset(v, 0, sizeof *v);
    e = GetSpeechInfo(ch, soCurrentVoice, v);
    DisposeSpeechChannel(ch);
    return e || (!v->creator && !v->id) ? 0 : v;
}
void br_GetVoiceDescription(cpu_t *c) {
    VoiceSpec v, *vp = 0; VoiceDescription d; OSErr e;
    if (R(3)) { get_voice(R(3), &v); vp = &v; } else vp = default_voice(&v);
    memset(&d, 0, sizeof d);
    if (!(e = GetVoiceDescription(vp, &d, sizeof d))) put_desc(R(4), R(5), &d);
    R(3) = (u32)(s32)e;
}
void br_GetVoiceInfo(cpu_t *c) {                   /* (voice, selector, info): the description; a voice file has none */
    VoiceSpec v, *vp = 0; VoiceDescription d; OSErr e = -231;
    if (R(3)) { get_voice(R(3), &v); vp = &v; } else vp = default_voice(&v);
    if (R(4) == 'info') { memset(&d, 0, sizeof d); if (!(e = GetVoiceDescription(vp, &d, sizeof d))) put_desc(R(5), 362, &d); }
    else if (R(4) == 'attr' && R(5)) {             /* (the attributes dictionary NSSpeechSynthesizer reads; the caller owns it) */
        CFTypeRef a = 0;
        if (!(e = GetVoiceInfo(vp, 'attr', &a)) && a) { st32(R(5), guest_cf_from_native(c, a)); CFRelease(a); }
        else if (!e) e = -231;
    }
    if (speech_trace_on()) fprintf(stderr, "[speech] GetVoiceInfo(%08x/%08x, '%c%c%c%c') -> %d\n", vp ? (u32)vp->creator : 0, vp ? (u32)vp->id : 0,
                                   (int)(R(4) >> 24), (int)(R(4) >> 16 & 0xff), (int)(R(4) >> 8 & 0xff), (int)(R(4) & 0xff), (int)e);
    R(3) = (u32)(s32)e;
}
void br_NewSpeechChannel(cpu_t *c) {               /* (VoiceSpec *voice or 0, SpeechChannel *chan) */
    VoiceSpec v, *vp = 0; SpeechChannel ch = 0; OSErr e; int k;
    if (R(3)) { get_voice(R(3), &v); vp = &v; }
    if ((e = NewSpeechChannel(vp, &ch))) { R(3) = (u32)(s32)e; return; }
    pthread_mutex_lock(&g_speech_lock);
    for (k = 0; k < NCH && g_channels[k].ch; k++) ;
    if (k == NCH) { pthread_mutex_unlock(&g_speech_lock); DisposeSpeechChannel(ch); R(3) = (u32)-108; return; }   /* memFullErr */
    g_channels[k].ch = ch; g_channels[k].refcon = 0;
    pthread_mutex_unlock(&g_speech_lock);
    if (R(4)) st32(R(4), CH_TAG + (u32)k);
    if (speech_trace_on()) fprintf(stderr, "[speech] channel %d\n", k);
    R(3) = 0;
}
void br_DisposeSpeechChannel(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3)); u32 k = R(3) - CH_TAG;
    if (!ch) { R(3) = (u32)-50; return; }
    DisposeSpeechChannel(ch);
    pthread_mutex_lock(&g_speech_lock); g_channels[k].ch = 0; pthread_mutex_unlock(&g_speech_lock);
    R(3) = 0;
}
static OSErr speak(SpeechChannel ch, u32 ga, u32 n) {
    CFStringRef s = text_of(ga, n); OSErr e;
    if (!s) return 0;
    if (speech_trace_on()) { char b[200] = ""; CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8); fprintf(stderr, "[speech] speak \"%s\"\n", b); }
    e = SpeakCFString(ch, s, 0);
    CFRelease(s);
    return e;
}
static SpeechChannel g_default;                    /* (SpeakString's) */
void br_SpeakString(cpu_t *c) {                    /* (Str255): on a channel of the default voice */
    u32 n = R(3) ? (u32)*(u8 *)GPTR(R(3)) : 0;
    if (!g_default && NewSpeechChannel(0, &g_default)) { R(3) = (u32)-50; return; }
    if (!n) { StopSpeech(g_default); R(3) = 0; return; }
    R(3) = (u32)(s32)speak(g_default, R(3) + 1, n);
}
void br_SpeakText(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); OSErr e = ch ? speak(ch, R(4), R(5)) : -50; if (!e && ch) { u32 k = R(3) - CH_TAG; if (k < NCH) g_channels[k].speaking = 1; } R(3) = (u32)(s32)e; }
void br_SpeakBuffer(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); OSErr e = ch ? speak(ch, R(4), R(5)) : -50; if (!e && ch) { u32 k = R(3) - CH_TAG; if (k < NCH) g_channels[k].speaking = 1; } R(3) = (u32)(s32)e; }
void br_SpeakCFString(cpu_t *c) {                  /* (chan, CFStringRef, CFDictionaryRef options) */
    CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
    SpeechChannel ch = chan_native(R(3)); CFStringRef s; OSErr e;
    if (!ch) { R(3) = (u32)-50; return; }
    if (!(s = guest_cfstring_native(c, R(4)))) { R(3) = 0; return; }
    e = SpeakCFString(ch, s, 0); CFRelease(s);
    if (!e) { u32 k = R(3) - CH_TAG; if (k < NCH) g_channels[k].speaking = 1; }
    R(3) = (u32)(s32)e;
}
void br_StopSpeech(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)StopSpeech(ch) : (u32)-50; }
void br_StopSpeechAt(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)StopSpeechAt(ch, (SInt32)R(4)) : (u32)-50; }
void br_PauseSpeechAt(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)PauseSpeechAt(ch, (SInt32)R(4)) : (u32)-50; }
void br_ContinueSpeech(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)ContinueSpeech(ch) : (u32)-50; }
void br_SpeechBusy(cpu_t *c) { R(3) = (u32)(s32)SpeechBusy(); }
void br_SpeechBusySystemWide(cpu_t *c) { R(3) = (u32)(s32)SpeechBusySystemWide(); }
void br_SpeechManagerVersion(cpu_t *c) { R(3) = 0x03b08000u; }   /* NumVersion 3.11 (10.6's; today's says 0.0) */
void br_SetSpeechRate(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)SetSpeechRate(ch, (Fixed)R(4)) : (u32)-50; }
void br_SetSpeechPitch(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); R(3) = ch ? (u32)(s32)SetSpeechPitch(ch, (Fixed)R(4)) : (u32)-50; }
void br_GetSpeechRate(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); Fixed f = 0; OSErr e = ch ? GetSpeechRate(ch, &f) : -50; if (!e && R(4)) st32(R(4), (u32)f); R(3) = (u32)(s32)e; }
void br_GetSpeechPitch(cpu_t *c) { SpeechChannel ch = chan_native(R(3)); Fixed f = 0; OSErr e = ch ? GetSpeechPitch(ch, &f) : -50; if (!e && R(4)) st32(R(4), (u32)f); R(3) = (u32)(s32)e; }
void br_SetSpeechInfo(cpu_t *c) {                  /* (chan, selector, info) */
    SpeechChannel ch = chan_native(R(3)); u32 sel = R(4), info = R(5), k = R(3) - CH_TAG; OSErr e = 0;
    if (!ch) { R(3) = (u32)-50; return; }
    switch (sel) {
    case 'rate': case 'pbas': case 'pmod': case 'volm': { Fixed f = (Fixed)ld32(info); e = SetSpeechInfo(ch, sel, &f); break; }
    case 'refc': g_channels[k].refcon = info; break;
    case 'sdcb':
        g_channels[k].done_cb = info;
        if (info) {
            sp_start_thread(c);
            SetSpeechInfo(ch, soRefCon, (void *)(uintptr_t)k);
            e = SetSpeechInfo(ch, soSpeechDoneCallBack, (void *)sp_native_done);
        } else {
            e = SetSpeechInfo(ch, soSpeechDoneCallBack, 0);
        }
        break;
    case 'cvox': { VoiceSpec v; get_voice(info, &v); e = SetSpeechInfo(ch, sel, &v); break; }
    case 'rset': e = SetSpeechInfo(ch, sel, 0); break;
    case 'opaf': {                                 /* soOutputToFileWithCFURL: a guest CFURL, or 0 to speak aloud again */
        static u32 fgetrep; CFURLRef u = 0;
        if (info) {
            u32 m = guest_scratch_mark(), buf = guest_scratch(1024), a[4];
            if (!fgetrep) fgetrep = guest_sym("CoreFoundation", "_CFURLGetFileSystemRepresentation");
            a[0] = info; a[1] = 1; a[2] = buf; a[3] = 1024;
            if (fgetrep && (guest_call(c, fgetrep, 4, a) & 0xff)) {
                const char *gp = (const char *)GPTR(buf);
                u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)gp, (CFIndex)strlen(gp), false);
            }
            guest_scratch_release(m);
            if (!u) { e = -50; break; }
        }
        e = SetSpeechInfo(ch, sel, (void *)u);
        if (u) CFRelease(u);
        break; }
    case 'inpt': case 'char': case 'nmbr': { OSType t = (OSType)ld32(info); e = SetSpeechInfo(ch, sel, &t); break; }
    default: break;                                /* (callbacks and the rest: kept quiet) */
    }
    if (speech_trace_on()) fprintf(stderr, "[speech] set %c%c%c%c -> %d\n", (int)(sel >> 24), (int)(sel >> 16) & 0xff, (int)(sel >> 8) & 0xff, (int)sel & 0xff, e);
    R(3) = (u32)(s32)e;
}
void br_GetSpeechInfo(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3)); u32 sel = R(4), info = R(5), k = R(3) - CH_TAG; OSErr e;
    if (!ch) { R(3) = (u32)-50; return; }
    switch (sel) {
    case 'stat': {                                 /* SpeechStatusInfo: busy, paused (bytes), inputBytesLeft, phonemeCode */
        SpeechStatusInfo s; memset(&s, 0, sizeof s);
        if (!(e = GetSpeechInfo(ch, sel, &s)) && info) { u8 b[8]; b[0] = s.outputBusy; b[1] = s.outputPaused; mem_copyout(info, b, 2); st32(info + 2, (u32)s.inputBytesLeft); st16(info + 6, (u16)s.phonemeCode); }
        break; }
    case 'rate': case 'pbas': case 'pmod': case 'volm': { Fixed f = 0; if (!(e = GetSpeechInfo(ch, sel, &f)) && info) st32(info, (u32)f); break; }
    case 'refc': e = 0; if (info) st32(info, g_channels[k].refcon); break;
    default: e = -231;                             /* siUnknownInfoType */
    }
    R(3) = (u32)(s32)e;
}
void br_UseDictionary(cpu_t *c) { R(3) = 0; }
/* TextToPhonemes(chan, textBuf, len, Handle phonemeBuf, long *phonemeBytes): this Mac's phonemes, into the
   guest's handle (its own SetHandleSize). macOS 27's voices give none (-50 from every one of them, as
   under Rosetta); the guest's own call would have looked for 10.6's synthesizer. tests/ppc/phon */
void br_TextToPhonemes(cpu_t *c) {
    static u32 shs;
    SpeechChannel ch = chan_native(R(3));
    u32 text = R(4), n = R(5), gh = R(6), outp = R(7), p;
    Handle h = NewHandle(0); long len = 0; OSErr e;
    if (!ch) { R(3) = (u32)(s32)-50; if (h) DisposeHandle(h); return; }    /* paramErr (siNoChannel... as -50) */
    if (!h || (n && !mem_mapped(text, n))) { R(3) = (u32)(s32)-108; if (h) DisposeHandle(h); return; }
    e = TextToPhonemes(ch, n ? GPTR(text) : "", (unsigned long)n, h, &len);
    if (!e && gh) {
        u32 a[2];
        if (!shs) shs = guest_sym("CarbonCore", "_SetHandleSize");
        a[0] = gh; a[1] = (u32)len;
        if (!shs) e = -108;
        else {
            guest_call(c, shs, 2, a);
            p = ld32(gh);
            if (!p || (len && !mem_mapped(p, (u32)len))) e = -108;
            else if (len) { HLock(h); mem_copyout(p, *h, (u32)len); HUnlock(h); }
        }
    }
    if (outp) st32(outp, (u32)len);
    if (speech_trace_on()) fprintf(stderr, "[speech] TextToPhonemes %u bytes -> %ld (%d)\n", n, len, (int)e);
    DisposeHandle(h);
    R(3) = (u32)(s32)e;
}

/* NSSpeechSynthesizer (10.6's AppKit) names voices by identifier strings (com.apple.speech.synthesis.voice.Alex):
   CopyIdentifierStringForVoiceSpec / MakeVoiceSpecForIdentifierString, answered by the guest's synthesizer from
   10.6's voice files - none here: "Error getting voice identifier string" for every voice and
   availableVoices empty. They are this Mac's now, and Copy/SetSpeechProperty (rate, pitch, volume, the voice by
   identifier) for our channels, whose handles the guest's own would read as its structures. */
#include <dlfcn.h>
u32 guest_cf_from_native(cpu_t *c, CFTypeRef o);
CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
static void *sp_sym(const char *n) { void *h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY); return h ? dlsym(h, n) : 0; }
void br_CopyIdentifierStringForVoiceSpec(cpu_t *c) {        /* CFStringRef (const VoiceSpec *): a new string, or NULL */
    static CFStringRef (*f)(const VoiceSpec *); VoiceSpec v; CFStringRef s;
    if (!f) *(void **)&f = sp_sym("CopyIdentifierStringForVoiceSpec");
    if (!f || !R(3)) { R(3) = 0; return; }
    get_voice(R(3), &v); s = f(&v);
    R(3) = s ? guest_cf_from_native(c, s) : 0;
    if (s) CFRelease(s);
}
void br_MakeVoiceSpecForIdentifierString(cpu_t *c) {        /* (CFStringRef, VoiceSpec *) */
    static u32 (*f)(CFStringRef, VoiceSpec *); VoiceSpec v; CFStringRef s; u32 r;   /* (the result as this Mac gives it) */
    if (!f) *(void **)&f = sp_sym("MakeVoiceSpecForIdentifierString");
    if (!R(3)) {                                   /* (NULL: the default voice, as 10.6 answered - NSSpeechSynthesizer's defaultVoice) */
        VoiceSpec *d = default_voice(&v);
        if (d) put_voice(R(4), d);
        R(3) = d != 0; return;
    }
    if (!f || !(s = guest_cfstring_native(c, R(3)))) { R(3) = 0; return; }
    memset(&v, 0, sizeof v); r = f(s, &v); CFRelease(s);
    if (getenv("PPCX_SPEECHTRACE")) fprintf(stderr, "[speech] MakeVoiceSpecForIdentifierString -> %u %08x/%08x\n", r, (u32)v.creator, (u32)v.id);
    if (r && !getenv("PPCX_NO_SPEECHIDCHECK")) {
        /* This Mac answers every identifier: one it does not have gets the default voice (Samantha). 10.6 said no to
           an unknown one (setVoice: returned NO). 10.6's own voices this Mac lacks (Alex, Victoria, Bruce...) keep the
           default voice, so that an app's saved choice still speaks; any other identifier that does not come back
           the same is unknown. */
        static CFStringRef (*cp)(const VoiceSpec *); CFStringRef back = 0, again = guest_cfstring_native(c, R(3));
        if (!cp) *(void **)&cp = sp_sym("CopyIdentifierStringForVoiceSpec");
        if (cp && again && !CFStringHasPrefix(again, CFSTR("com.apple.speech.synthesis.voice.")) &&
            (!(back = cp(&v)) || CFStringCompare(back, again, 0) != kCFCompareEqualTo)) { r = 0; memset(&v, 0, sizeof v); }
        if (back) CFRelease(back);
        if (again) CFRelease(again);
    }
    if (v.creator || v.id) put_voice(R(4), &v);
    R(3) = r;
}
void br_CopySpeechProperty(cpu_t *c) {                      /* (chan, CFStringRef property, CFTypeRef *object) */
    SpeechChannel ch = chan_native(R(3)); CFStringRef p; CFTypeRef v = 0; OSErr e;
    if (!ch || !(p = guest_cfstring_native(c, R(4)))) { R(3) = (u32)-50; return; }
    e = CopySpeechProperty(ch, p, &v); CFRelease(p);
    if (R(5)) st32(R(5), (!e && v) ? guest_cf_from_native(c, v) : 0);
    if (v) CFRelease(v);
    R(3) = (u32)(s32)e;
}
void br_SetSpeechProperty(cpu_t *c) {                       /* (chan, CFStringRef property, CFTypeRef object): strings and numbers */
    static u32 ftid, fstid, fntid, fnget;
    SpeechChannel ch = chan_native(R(3)); CFStringRef p; CFTypeRef v = 0; OSErr e = 0; u32 g = R(5), a[3], t;
    if (!ch || !(p = guest_cfstring_native(c, R(4)))) { R(3) = (u32)-50; return; }
    if (!ftid) { ftid = guest_sym("CoreFoundation", "_CFGetTypeID"); fstid = guest_sym("CoreFoundation", "_CFStringGetTypeID");
                 fntid = guest_sym("CoreFoundation", "_CFNumberGetTypeID"); fnget = guest_sym("CoreFoundation", "_CFNumberGetValue"); }
    if (g && ftid && fstid && fntid && fnget) {
        a[0] = g; t = guest_call(c, ftid, 1, a);
        if (t == guest_call(c, fstid, 0, a)) v = guest_cfstring_native(c, g);
        else if (t == guest_call(c, fntid, 0, a)) {
            u32 m = guest_scratch_mark(), out = guest_scratch(8); double d = 0; u64 u;
            a[0] = g; a[1] = 13 /* kCFNumberDoubleType */; a[2] = out;
            if (guest_call(c, fnget, 3, a) & 0xff) { u = ((u64)ld32(out) << 32) | ld32(out + 4); memcpy(&d, &u, 8); v = CFNumberCreate(0, kCFNumberDoubleType, &d); }
            guest_scratch_release(m);
        }
    }
    if (v && CFStringHasSuffix(p, CFSTR("cb"))) { CFRelease(v); v = 0; }   /* (eccb, wccb: guest code addresses, never handed to this Mac) */
    if (v) { e = SetSpeechProperty(ch, p, v); CFRelease(v); }
    if (speech_trace_on()) { char b[128] = ""; CFStringGetCString(p, b, sizeof b, kCFStringEncodingUTF8); fprintf(stderr, "[speech] SetSpeechProperty %s -> %d%s\n", b, (int)e, v ? "" : " (value not passed on)"); }
    CFRelease(p);
    R(3) = (u32)(s32)e;
}

/* CopyPhonemesFromText(chan, CFStringRef, CFStringRef *phonemes) (NSSpeechSynthesizer's phonemesFromText:) and
   UseSpeechDictionary(chan, CFDictionaryRef): the guest's own read our channel handles as its structures (a fault
   at SpeechSynthesis+0x9254). Phonemes are this Mac's (often -50, as TextToPhonemes); dictionaries are taken
   and ignored, as UseDictionary's. tests/ppc/spq */
void br_CopyPhonemesFromText(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3)); CFStringRef s, out = 0; OSErr e;
    if (R(5)) st32(R(5), 0);
    if (!ch) { R(3) = (u32)-50; return; }
    if (!(s = guest_cfstring_native(c, R(4)))) { R(3) = (u32)-50; return; }
    e = CopyPhonemesFromText(ch, s, &out); CFRelease(s);
    if (!e && out && R(5)) st32(R(5), guest_cf_from_native(c, out));
    if (out) CFRelease(out);
    if (speech_trace_on()) fprintf(stderr, "[speech] CopyPhonemesFromText -> %d\n", (int)e);
    R(3) = (u32)(s32)e;
}
void br_UseSpeechDictionary(cpu_t *c) { R(3) = chan_native(R(3)) ? 0 : (u32)-50; }
