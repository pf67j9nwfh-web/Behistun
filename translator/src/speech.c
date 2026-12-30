/* speech.c - the Speech Synthesis Manager (10.6's SpeechSynthesis.framework) on this Mac's.

   10.6's synthesizer finds its voices in /System/Library/Speech/Voices, which today's macOS no longer has
   (and the root's copy never had): CountVoices said 0 and Kid Pix Deluxe 4 quit at launch. Rosetta bridged
   speech to the host; here the guest's calls are this Mac's Carbon speech API, which still has every voice.
   Guest structures are big-endian, mac68k-aligned (as the host's). Channels are handles of our own.
   Callbacks: done, words (soWordCallBack and the CFString one NSSpeechSynthesizer's willSpeakWord uses), [[sync]]
   messages and text-done are called on a guest thread of ours, as 10.6 called them on one of its own. This Mac's
   voices do not report phonemes or errors: those callbacks are kept and never called. Text-done comes at the end of
   the text, not a little before, so a buffer it hands over follows after a short pause.
   PPCX_NO_SPEECH=1: the guest's own synthesizer; PPCX_NO_SPEECHWORDS=1: only the done callback, as before. */
#include "ppcx.h"
#include <ApplicationServices/ApplicationServices.h>
#include <dlfcn.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define R(n) (c->gpr[n])
#define NCH 64

static struct {
    SpeechChannel ch;
    ga_t refcon;
    u32 done_cb;
    int speaking;
    u32 word_cb, wordcf_cb, sync_cb, td_cb;
    ga_t gtext;
} g_channels[NCH];

static pthread_mutex_t g_speech_lock = PTHREAD_MUTEX_INITIALIZER;
#define CH_TAG 0x5ce00000u
#define H_SPWAIT 0x2ff5u
#define SPQ 256

static struct {
    ga_t gch, refcon;
    u32 fn;
    ga_t a, b;
    u32 d;
    int td;
} g_spq[SPQ];

static int g_spq_h, g_spq_t, g_sp_started;
/* (g_sp_td: 1 + the channel whose text-done callback runs) */
static u32 g_sp_stub;
static ga_t g_sp_td;
static pthread_mutex_t g_spq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_spq_cv = PTHREAD_COND_INITIALIZER;

static void sp_queue(ga_t k, u32 fn, ga_t rc, ga_t a, ga_t b, u32 d, int td) {
    if (!fn) return;
    pthread_mutex_lock(&g_spq_mu);
    if ((g_spq_t + 1) % SPQ != g_spq_h) {
        g_spq[g_spq_t].gch = CH_TAG + k;
        g_spq[g_spq_t].refcon = rc;
        g_spq[g_spq_t].fn = fn;
        g_spq[g_spq_t].a = a;
        g_spq[g_spq_t].b = b;
        g_spq[g_spq_t].d = d;
        g_spq[g_spq_t].td = td;
        g_spq_t = (g_spq_t + 1) % SPQ;
        pthread_cond_signal(&g_spq_cv);
    }
    pthread_mutex_unlock(&g_spq_mu);
}

static void sp_native_word(SpeechChannel ch, long ref, unsigned long pos, unsigned short len) {
    ga_t k = ga_of((uintptr_t)ref);
    u32 fn = 0;
    ga_t rc = 0;
    u32 cf = 0;
    ga_t t = 0;
    (void)ch;
    pthread_mutex_lock(&g_speech_lock);
    if (k < NCH && g_channels[k].ch) {
        fn = g_channels[k].word_cb;
        cf = g_channels[k].wordcf_cb;
        t = g_channels[k].gtext;
        rc = g_channels[k].refcon;
    }
    pthread_mutex_unlock(&g_speech_lock);
    sp_queue(k, fn, rc, ga_of(pos), len, 0, 0);
    if (t) sp_queue(k, cf, rc, t, ga_of(pos), len, 0);
}

static void sp_native_sync(SpeechChannel ch, long ref, OSType msg) {
    ga_t k = ga_of((uintptr_t)ref);
    u32 fn = 0;
    ga_t rc = 0;
    (void)ch;
    pthread_mutex_lock(&g_speech_lock);
    if (k < NCH && g_channels[k].ch) {
        fn = g_channels[k].sync_cb;
        rc = g_channels[k].refcon;
    }
    pthread_mutex_unlock(&g_speech_lock);
    sp_queue(k, fn, rc, (u32)msg, 0, 0, 0);
}

static void sp_native_done(SpeechChannel ch, long ref) {
    ga_t k = ga_of((uintptr_t)ref);
    u32 fn = 0;
    ga_t rc = 0;
    u32 td = 0;
    (void)ch;
    pthread_mutex_lock(&g_speech_lock);
    if (k < NCH && g_channels[k].ch && g_channels[k].speaking) {
        g_channels[k].speaking = 0;
        fn = g_channels[k].done_cb;
        rc = g_channels[k].refcon;
        td = g_channels[k].td_cb;
    }
    pthread_mutex_unlock(&g_speech_lock);
    /* (the done callback after its answer, unless it gives more text) */
    if (td)
        sp_queue(k, td, rc, 0, 0, 0, 1);
    else
        sp_queue(k, fn, rc, 0, 0, 0, 0);
}

static OSErr speak(SpeechChannel ch, ga_t ga, ga_t n);

static void sp_td_answer(void) { /* the text-done callback has returned: more text, or the end */
    u32 a = g_sp_stub + 0x40;
    ga_t next = ldp(a), len = (ga_t)ldl(a + 8), k = g_sp_td - 1;
    SpeechChannel ch;
    g_sp_td = 0;
    pthread_mutex_lock(&g_speech_lock);
    ch = g_channels[k].ch;
    pthread_mutex_unlock(&g_speech_lock);
    if (!ch) return;
    if (next && len && mem_mapped(next, len) && !speak(ch, next, len)) {
        g_channels[k].speaking = 1;
        return;
    }
    sp_queue(k, g_channels[k].done_cb, g_channels[k].refcon, 0, 0, 0, 0);
}

static void sp_start_thread(cpu_t *c) {
    u32 fn, m, tid;
    ga_t a[4];
    if (g_sp_started) return;
    fn = guest_sym("libSystem.B.dylib", "_pthread_create");
    if (!fn) fn = guest_sym("libSystem", "_pthread_create");
    if (!fn) return;
    g_sp_stub = (u32)mem_alloc(0x10000000u, 4096, MEM_LOW);
    if (!g_sp_stub) return;
    /* +0 bcl 20,31,.+4 ; +4 H_SPWAIT ; +8 blr ; +12 mtctr r12 ; +16 bctrl ; +20 b +4 */
    st32(g_sp_stub + 0, 0x429f0005u);
    st32(g_sp_stub + 4, 0x04000000u | H_SPWAIT);
    st32(g_sp_stub + 8, 0x4e800020u);
    st32(g_sp_stub + 12, 0x7d8903a6u);
    st32(g_sp_stub + 16, 0x4e800421u);
    st32(g_sp_stub + 20, 0x4bfffff0u);
    g_sp_started = 1;
    m = guest_scratch_mark();
    tid = guest_scratch(WSZ);
    a[0] = tid;
    a[1] = 0;
    a[2] = g_sp_stub;
    a[3] = 0;
    guest_call(c, fn, 4, a);
    guest_scratch_release(m);
}

/* H_SPWAIT, the loop of the speech thread: waits for the synthesizer's events (done, word, phoneme) and sets up the
   call of the guest's callback. */
int speech_hostcall(cpu_t *c, u32 n) {
    ga_t gch = 0, rc = 0;
    u32 fn = 0;
    if (n != H_SPWAIT) return -1;
    if (g_sp_td) sp_td_answer();
    pthread_mutex_lock(&g_spq_mu);
    while (g_spq_h == g_spq_t) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&g_spq_cv, &g_spq_mu, &ts);
        if (g_spq_h == g_spq_t) {
            int k;
            pthread_mutex_unlock(&g_spq_mu);
            for (k = 0; k < NCH; k++) {
                SpeechChannel ch = 0;
                int spk = 0;
                pthread_mutex_lock(&g_speech_lock);
                if (g_channels[k].ch && (g_channels[k].done_cb || g_channels[k].td_cb) && g_channels[k].speaking) {
                    ch = g_channels[k].ch;
                    spk = 1;
                }
                pthread_mutex_unlock(&g_speech_lock);
                if (spk && ch) {
                    SpeechStatusInfo st;
                    memset(&st, 0, sizeof st);
                    if (!GetSpeechInfo(ch, soStatus, &st) && !st.outputBusy && !st.outputPaused)
                        sp_native_done(ch, (long)k);
                }
            }
            pthread_mutex_lock(&g_spq_mu);
        }
    }
    gch = g_spq[g_spq_h].gch;
    rc = g_spq[g_spq_h].refcon;
    fn = g_spq[g_spq_h].fn;
    c->gpr[5] = g2r(g_spq[g_spq_h].a);
    c->gpr[6] = g_spq[g_spq_h].b;
    c->gpr[7] = g_spq[g_spq_h].d;
    /* (channel, refcon, const void **nextBuf, unsigned long *byteLen, SInt32 *controlFlags) */
    if (g_spq[g_spq_h].td) {
        g_sp_td = 1 + gch - CH_TAG;
        stp(g_sp_stub + 0x40, 0);
        stl(g_sp_stub + 0x48, 0);
        st32(g_sp_stub + 0x50, 0);
        c->gpr[5] = g2r(g_sp_stub + 0x40);
        c->gpr[6] = g2r(g_sp_stub + 0x48);
        c->gpr[7] = g2r(g_sp_stub + 0x50);
    }
    g_spq_h = (g_spq_h + 1) % SPQ;
    pthread_mutex_unlock(&g_spq_mu);
    c->gpr[3] = gch;
    c->gpr[4] = g2r(rc);
    c->gpr[12] = canon(fn);
    c->lr = g_sp_stub + 12;
    return 0;
}

static SpeechChannel chan_native(u32 h) {
    u32 k = h - CH_TAG;
    if ((h & ~(reg_t)0xfffffu) != CH_TAG || k >= NCH) return 0;
    return g_channels[k].ch;
}

static void put_voice(ga_t ga, const VoiceSpec *v) {
    if (ga) {
        st32(ga, (u32)v->creator);
        st32(ga + 4, (u32)v->id);
    }
}

static void get_voice(ga_t ga, VoiceSpec *v) {
    v->creator = (OSType)ld32(ga);
    v->id = (OSType)ld32(ga + 4);
}

static void put_desc(ga_t ga, u32 len, const VoiceDescription *d) { /* VoiceDescription, 362 bytes */
    u8 b[362];
    u32 k;
    memset(b, 0, sizeof b);
#define P32(o, v)                  \
    do {                           \
        u32 x_ = (u32)(v);         \
        b[o] = (u8)(x_ >> 24);     \
        b[o + 1] = (u8)(x_ >> 16); \
        b[o + 2] = (u8)(x_ >> 8);  \
        b[o + 3] = (u8)x_;         \
    } while (0)
#define P16(o, v)             \
    do {                      \
        u16 x_ = (u16)(v);    \
        b[o] = (u8)(x_ >> 8); \
        b[o + 1] = (u8)x_;    \
    } while (0)
    P32(0, 362);
    P32(4, d->voice.creator);
    P32(8, d->voice.id);
    P32(12, d->version);
    memcpy(b + 16, d->name, 64);
    memcpy(b + 80, d->comment, 256);
    P16(336, d->gender);
    P16(338, d->age);
    P16(340, d->script);
    P16(342, d->language);
    P16(344, d->region);
    for (k = 0; k < 4; k++) P32(346 + 4 * k, d->reserved[k]);
    if (len > sizeof b) len = sizeof b;
    if (ga && len) mem_copyout(ga, b, len);
}

static CFStringRef text_of(ga_t ga, ga_t n) { /* the guest's text: Mac Roman, as 10.6's SpeakText took it */
    if (!ga || !n || !mem_mapped(ga, n)) return 0;
    return CFStringCreateWithBytes(0, (const UInt8 *)GPTR(ga), (CFIndex)n, kCFStringEncodingMacRoman, false);
}

static int speech_trace_on(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SPEECHTRACE") ? 1 : 0;
    return t;
}

void br_CountVoices(cpu_t *c) {
    SInt16 n = 0;
    OSErr e = CountVoices(&n);
    if (R(3)) st16(R(3), (u16)n);
    if (speech_trace_on()) fprintf(stderr, "[speech] %d voices\n", n);
    R(3) = (u32)(s32)e;
}

void br_GetIndVoice(cpu_t *c) {
    VoiceSpec v;
    OSErr e = GetIndVoice((SInt16)R(3), &v);
    if (!e) put_voice(ga_of(R(4)), &v);
    R(3) = (u32)(s32)e;
}

/* The system default voice, for a NULL VoiceSpec: 10.6 described it (NSSpeechSynthesizer's defaultVoice asks so),
   this Mac answers -50. Taken from a new channel of the default voice. PPCX_NO_SPEECHDEFAULT=1: as before. */
static VoiceSpec *default_voice(VoiceSpec *v) {
    SpeechChannel ch = 0;
    OSErr e;
    if (getenv("PPCX_NO_SPEECHDEFAULT") || NewSpeechChannel(0, &ch)) return 0;
    memset(v, 0, sizeof *v);
    e = GetSpeechInfo(ch, soCurrentVoice, v);
    DisposeSpeechChannel(ch);
    return e || (!v->creator && !v->id) ? 0 : v;
}

/* today's GetVoiceDescription fills in the voice and its name only and leaves garbage in the rest: that from the
 * voice's attributes */
static OSErr describe(const VoiceSpec *v, VoiceDescription *d) {
    CFDictionaryRef a = 0;
    CFTypeRef x;
    LangCode lang = 0;
    RegionCode reg = 0;
    char loc[64];
    OSErr e;
    memset(d, 0, sizeof *d);
    if ((e = GetVoiceDescription(v, d, sizeof *d))) return e;
    d->comment[0] = 0;
    d->gender = d->age = d->script = d->language = d->region = 0;
    memset(d->reserved, 0, sizeof d->reserved);
    if (GetVoiceInfo(v, 'attr', &a) || !a) return 0;
    if ((x = CFDictionaryGetValue(a, CFSTR("VoiceGender"))) && CFGetTypeID(x) == CFStringGetTypeID())
        d->gender = CFEqual(x, CFSTR("VoiceGenderMale"))     ? kMale
                    : CFEqual(x, CFSTR("VoiceGenderFemale")) ? kFemale
                                                             : kNeuter;
    if ((x = CFDictionaryGetValue(a, CFSTR("VoiceDemoText"))) && CFGetTypeID(x) == CFStringGetTypeID() &&
        !CFStringGetPascalString(x, d->comment, sizeof d->comment, kCFStringEncodingMacRoman))
        d->comment[0] = 0;
    if ((x = CFDictionaryGetValue(a, CFSTR("VoiceLocaleIdentifier"))) && CFGetTypeID(x) == CFStringGetTypeID() &&
        CFStringGetCString(x, loc, sizeof loc, kCFStringEncodingUTF8) &&
        !LocaleStringToLangAndRegionCodes(loc, &lang, &reg)) {
        d->language = lang;
        d->region = reg;
    }
    CFRelease(a);
    return 0;
}

void br_GetVoiceDescription(cpu_t *c) {
    VoiceSpec v, *vp = 0;
    VoiceDescription d;
    OSErr e;
    if (R(3)) {
        get_voice(ga_of(R(3)), &v);
        vp = &v;
    } else
        vp = default_voice(&v);
    if (!(e = describe(vp, &d))) put_desc(ga_of(R(4)), R(5), &d);
    R(3) = (u32)(s32)e;
}

void br_GetVoiceInfo(cpu_t *c) { /* (voice, selector, info): the description; a voice file has none */
    VoiceSpec v, *vp = 0;
    VoiceDescription d;
    OSErr e = -231;
    if (R(3)) {
        get_voice(ga_of(R(3)), &v);
        vp = &v;
    } else
        vp = default_voice(&v);
    if (R(4) == 'info') {
        if (!(e = describe(vp, &d))) put_desc(ga_of(R(5)), 362, &d);
    }
    /* (the attributes dictionary NSSpeechSynthesizer reads; the caller owns it) */
    else if (R(4) == 'attr' && R(5)) {
        CFTypeRef a = 0;
        if (!(e = GetVoiceInfo(vp, 'attr', &a)) && a) {
            stp(R(5), guest_cf_from_native(c, a));
            CFRelease(a);
        } else if (!e)
            e = -231;
    }
    if (speech_trace_on())
        fprintf(stderr, "[speech] GetVoiceInfo(%08x/%08x, '%c%c%c%c') -> %d\n", vp ? (u32)vp->creator : 0,
            vp ? (u32)vp->id : 0, (int)(R(4) >> 24), (int)(R(4) >> 16 & 0xff), (int)(R(4) >> 8 & 0xff),
            (int)(R(4) & 0xff), (int)e);
    R(3) = (u32)(s32)e;
}

void br_NewSpeechChannel(cpu_t *c) { /* (VoiceSpec *voice or 0, SpeechChannel *chan) */
    VoiceSpec v, *vp = 0;
    SpeechChannel ch = 0;
    OSErr e;
    int k;
    if (R(3)) {
        get_voice(ga_of(R(3)), &v);
        vp = &v;
    }
    if ((e = NewSpeechChannel(vp, &ch))) {
        R(3) = (u32)(s32)e;
        return;
    }
    pthread_mutex_lock(&g_speech_lock);
    for (k = 0; k < NCH && g_channels[k].ch; k++);
    /* memFullErr */
    if (k == NCH) {
        pthread_mutex_unlock(&g_speech_lock);
        DisposeSpeechChannel(ch);
        R(3) = (u32)-108;
        return;
    }
    memset(&g_channels[k], 0, sizeof g_channels[k]);
    g_channels[k].ch = ch;
    pthread_mutex_unlock(&g_speech_lock);
    if (R(4)) stp(R(4), CH_TAG + (u32)k);
    if (speech_trace_on()) fprintf(stderr, "[speech] channel %d\n", k);
    R(3) = 0;
}

void br_DisposeSpeechChannel(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    u32 k = R(3) - CH_TAG;
    if (!ch) {
        R(3) = (u32)-50;
        return;
    }
    DisposeSpeechChannel(ch);
    pthread_mutex_lock(&g_speech_lock);
    g_channels[k].ch = 0;
    pthread_mutex_unlock(&g_speech_lock);
    if (g_channels[k].gtext) {
        guest_cf_release(c, g_channels[k].gtext);
        g_channels[k].gtext = 0;
    }
    R(3) = 0;
}

static OSErr speak(SpeechChannel ch, ga_t ga, ga_t n) {
    CFStringRef s = text_of(ga, n);
    OSErr e;
    if (!s) return 0;
    if (speech_trace_on()) {
        char b[200] = "";
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[speech] speak \"%s\"\n", b);
    }
    e = SpeakCFString(ch, s, 0);
    CFRelease(s);
    return e;
}

static SpeechChannel g_default; /* (SpeakString's) */

void br_SpeakString(cpu_t *c) { /* (Str255): on a channel of the default voice */
    ga_t n = R(3) ? (u32) * (u8 *)GPTR(R(3)) : 0;
    if (!g_default && NewSpeechChannel(0, &g_default)) {
        R(3) = (u32)-50;
        return;
    }
    if (!n) {
        StopSpeech(g_default);
        R(3) = 0;
        return;
    }
    R(3) = (u32)(s32)speak(g_default, ga_of(R(3)) + 1, n);
}

void br_SpeakText(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    OSErr e = ch ? speak(ch, ga_of(R(4)), ga_of(R(5))) : -50;
    if (!e && ch) {
        u32 k = R(3) - CH_TAG;
        if (k < NCH) g_channels[k].speaking = 1;
    }
    R(3) = (u32)(s32)e;
}

void br_SpeakBuffer(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    OSErr e = ch ? speak(ch, ga_of(R(4)), ga_of(R(5))) : -50;
    if (!e && ch) {
        u32 k = R(3) - CH_TAG;
        if (k < NCH) g_channels[k].speaking = 1;
    }
    R(3) = (u32)(s32)e;
}

void br_SpeakCFString(cpu_t *c) { /* (chan, CFStringRef, CFDictionaryRef options) */
    CFStringRef guest_cfstring_native(cpu_t * c, ga_t gs);
    SpeechChannel ch = chan_native(R(3));
    CFStringRef s;
    OSErr e;
    if (!ch) {
        R(3) = (u32)-50;
        return;
    }
    if (!(s = guest_cfstring_native(c, ga_of(R(4))))) {
        R(3) = 0;
        return;
    }
    if (g_channels[R(3) - CH_TAG].wordcf_cb) { /* (its word callback is given the string) */
        static u32 fret;
        u32 k = R(3) - CH_TAG;
        ga_t a[1] = {ga_of(R(4))}, old = g_channels[k].gtext, h = ga_of(R(3));
        if (!fret) fret = guest_sym("CoreFoundation", "_CFRetain");
        if (fret) {
            guest_call(c, fret, 1, a);
            g_channels[k].gtext = a[0];
            if (old) guest_cf_release(c, old);
        }
        R(3) = h;
    }
    e = SpeakCFString(ch, s, 0);
    CFRelease(s);
    if (!e) {
        u32 k = R(3) - CH_TAG;
        if (k < NCH) g_channels[k].speaking = 1;
    }
    R(3) = (u32)(s32)e;
}

void br_StopSpeech(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)StopSpeech(ch) : (u32)-50;
}

void br_StopSpeechAt(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)StopSpeechAt(ch, (SInt32)R(4)) : (u32)-50;
}

void br_PauseSpeechAt(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)PauseSpeechAt(ch, (SInt32)R(4)) : (u32)-50;
}

void br_ContinueSpeech(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)ContinueSpeech(ch) : (u32)-50;
}

void br_SpeechBusy(cpu_t *c) {
    R(3) = (u32)(s32)SpeechBusy();
}

void br_SpeechBusySystemWide(cpu_t *c) {
    R(3) = (u32)(s32)SpeechBusySystemWide();
}

/* NumVersion 3.11 (10.6's; today's says 0.0) */
void br_SpeechManagerVersion(cpu_t *c) {
    R(3) = 0x03b08000u;
}

void br_SetSpeechRate(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)SetSpeechRate(ch, (Fixed)R(4)) : (u32)-50;
}

void br_SetSpeechPitch(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    R(3) = ch ? (u32)(s32)SetSpeechPitch(ch, (Fixed)R(4)) : (u32)-50;
}

void br_GetSpeechRate(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    Fixed f = 0;
    OSErr e = ch ? GetSpeechRate(ch, &f) : -50;
    if (!e && R(4)) st32(R(4), (u32)f);
    R(3) = (u32)(s32)e;
}

void br_GetSpeechPitch(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    Fixed f = 0;
    OSErr e = ch ? GetSpeechPitch(ch, &f) : -50;
    if (!e && R(4)) st32(R(4), (u32)f);
    R(3) = (u32)(s32)e;
}

/* a callback given by SetSpeechInfo's selector or SetSpeechProperty's name; 0: not one */
static int set_cb(cpu_t *c, u32 k, u32 sel, u32 fn, OSErr *e) {
    SpeechChannel ch = g_channels[k].ch;
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_SPEECHWORDS") != 0;
    if (off && sel != 'sdcb') return 0;
    switch (sel) {
    case 'sdcb': g_channels[k].done_cb = fn; break;
    case 'wdcb': g_channels[k].word_cb = fn; break;
    case 'wccb': g_channels[k].wordcf_cb = fn; break;
    case 'sycb': g_channels[k].sync_cb = fn; break;
    case 'tdcb': g_channels[k].td_cb = fn; break;
    default: return 0;
    }
    if (fn) {
        sp_start_thread(c);
        SetSpeechInfo(ch, soRefCon, (void *)(uintptr_t)k);
    }
    if (sel == 'sdcb' || sel == 'tdcb')
        *e = SetSpeechInfo(
            ch, soSpeechDoneCallBack, g_channels[k].done_cb || g_channels[k].td_cb ? (void *)sp_native_done : 0);
    else if (sel == 'sycb')
        *e = SetSpeechInfo(ch, soSyncCallBack, fn ? (void *)sp_native_sync : 0);
    else
        *e = SetSpeechInfo(
            ch, soWordCallBack, g_channels[k].word_cb || g_channels[k].wordcf_cb ? (void *)sp_native_word : 0);
    return 1;
}

void br_SetSpeechInfo(cpu_t *c) { /* (chan, selector, info) */
    SpeechChannel ch = chan_native(R(3));
    u32 sel = R(4);
    ga_t info = ga_of(R(5));
    u32 k = R(3) - CH_TAG;
    OSErr e = 0;
    if (!ch) {
        R(3) = (u32)-50;
        return;
    }
    switch (sel) {
    case 'rate':
    case 'pbas':
    case 'pmod':
    case 'volm': {
        Fixed f = (Fixed)ld32(info);
        e = SetSpeechInfo(ch, sel, &f);
        break;
    }
    case 'refc': g_channels[k].refcon = info; break;
    case 'sdcb':
    case 'wdcb':
    case 'sycb':
    case 'tdcb': set_cb(c, k, sel, info, &e); break;
    case 'cvox': {
        VoiceSpec v;
        get_voice(info, &v);
        e = SetSpeechInfo(ch, sel, &v);
        break;
    }
    case 'rset': e = SetSpeechInfo(ch, sel, 0); break;
    /* soOutputToFileWithCFURL: a guest CFURL, or 0 to speak aloud again */
    case 'opaf': {
        static u32 fgetrep;
        CFURLRef u = 0;
        if (info) {
            u32 m = guest_scratch_mark(), buf = guest_scratch(1024);
            ga_t a[4];
            if (!fgetrep) fgetrep = guest_sym("CoreFoundation", "_CFURLGetFileSystemRepresentation");
            a[0] = info;
            a[1] = 1;
            a[2] = buf;
            a[3] = 1024;
            if (fgetrep && (guest_call(c, fgetrep, 4, a) & 0xff)) {
                const char *gp = (const char *)GPTR(buf);
                u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)gp, (CFIndex)strlen(gp), false);
            }
            guest_scratch_release(m);
            if (!u) {
                e = -50;
                break;
            }
        }
        e = SetSpeechInfo(ch, sel, (void *)u);
        if (u) CFRelease(u);
        break;
    }
    case 'inpt':
    case 'char':
    case 'nmbr': {
        OSType t = (OSType)ld32(info);
        e = SetSpeechInfo(ch, sel, &t);
        break;
    }
    default: break; /* (callbacks and the rest: kept quiet) */
    }
    if (speech_trace_on())
        fprintf(stderr, "[speech] set %c%c%c%c -> %d\n", (int)(sel >> 24), (int)(sel >> 16) & 0xff,
            (int)(sel >> 8) & 0xff, (int)sel & 0xff, e);
    R(3) = (u32)(s32)e;
}

/* GetSpeechInfo(channel, selector, info). */
void br_GetSpeechInfo(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    u32 sel = R(4);
    ga_t info = ga_of(R(5));
    u32 k = R(3) - CH_TAG;
    OSErr e;
    if (!ch) {
        R(3) = (u32)-50;
        return;
    }
    switch (sel) {
    /* SpeechStatusInfo: busy, paused (bytes), inputBytesLeft, phonemeCode */
    case 'stat': {
        SpeechStatusInfo s;
        memset(&s, 0, sizeof s);
        if (!(e = GetSpeechInfo(ch, sel, &s)) && info) {
            u8 b[8];
            b[0] = s.outputBusy;
            b[1] = s.outputPaused;
            mem_copyout(info, b, 2);
            stl(info + 2, ga_of(s.inputBytesLeft));
            st16(info + 2 + WSZ, (u16)s.phonemeCode);
        }
        break;
    }
    case 'rate':
    case 'pbas':
    case 'pmod':
    case 'volm': {
        Fixed f = 0;
        if (!(e = GetSpeechInfo(ch, sel, &f)) && info) st32(info, (u32)f);
        break;
    }
    case 'refc':
        e = 0;
        if (info) stp(info, g_channels[k].refcon);
        break;
    default: e = -231; /* siUnknownInfoType */
    }
    R(3) = (u32)(s32)e;
}

void br_UseDictionary(cpu_t *c) {
    R(3) = 0;
}

/* TextToPhonemes(chan, textBuf, len, Handle phonemeBuf, long *phonemeBytes): this Mac's phonemes, into the
   guest's handle (its own SetHandleSize). macOS 27's voices give none (-50 from every one of them, as
   under Rosetta); the guest's own call would have looked for 10.6's synthesizer. tests/ppc/phon */
void br_TextToPhonemes(cpu_t *c) {
    static u32 shs;
    SpeechChannel ch = chan_native(R(3));
    ga_t text = ga_of(R(4)), n = (ga_t)R(5), gh = ga_of(R(6)), outp = ga_of(R(7)), p;
    Handle h = NewHandle(0);
    long len = 0;
    OSErr e;
    /* paramErr (siNoChannel... as -50) */
    if (!ch) {
        R(3) = (u32)(s32)-50;
        if (h) DisposeHandle(h);
        return;
    }
    if (!h || (n && !mem_mapped(text, n))) {
        R(3) = (u32)(s32)-108;
        if (h) DisposeHandle(h);
        return;
    }
    e = TextToPhonemes(ch, n ? GPTR(text) : "", (unsigned long)n, h, &len);
    if (!e && gh) {
        ga_t a[2];
        if (!shs) shs = guest_sym("CarbonCore", "_SetHandleSize");
        a[0] = gh;
        a[1] = gint((u32)len);
        if (!shs)
            e = -108;
        else {
            guest_call(c, shs, 2, a);
            p = ldp(gh);
            if (!p || (len && !mem_mapped(p, (ga_t)len)))
                e = -108;
            else if (len) {
                HLock(h);
                mem_copyout(p, *h, (u32)len);
                HUnlock(h);
            }
        }
    }
    if (outp) stl(outp, (ga_t)len);
    if (speech_trace_on()) fprintf(stderr, "[speech] TextToPhonemes %llu bytes -> %ld (%d)\n", (u64)n, len, (int)e);
    DisposeHandle(h);
    R(3) = (u32)(s32)e;
}

/* NSSpeechSynthesizer (10.6's AppKit) names voices by identifier strings (com.apple.speech.synthesis.voice.Alex):
   CopyIdentifierStringForVoiceSpec / MakeVoiceSpecForIdentifierString, answered by the guest's synthesizer from
   10.6's voice files - none here: "Error getting voice identifier string" for every voice and
   availableVoices empty. They are this Mac's now, and Copy/SetSpeechProperty (rate, pitch, volume, the voice by
   identifier) for our channels, whose handles the guest's own would read as its structures. */
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);

static void *sp_sym(const char *n) {
    void *h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY);
    return h ? dlsym(h, n) : 0;
}

void br_CopyIdentifierStringForVoiceSpec(cpu_t *c) { /* CFStringRef (const VoiceSpec *): a new string, or NULL */
    static CFStringRef (*f)(const VoiceSpec *);
    VoiceSpec v;
    CFStringRef s;
    if (!f) *(void **)&f = sp_sym("CopyIdentifierStringForVoiceSpec");
    if (!f || !R(3)) {
        R(3) = 0;
        return;
    }
    get_voice(ga_of(R(3)), &v);
    s = f(&v);
    R(3) = s ? guest_cf_from_native(c, s) : 0;
    if (s) CFRelease(s);
}

void br_MakeVoiceSpecForIdentifierString(cpu_t *c) { /* (CFStringRef, VoiceSpec *) */
    /* (the result as this Mac gives it) */
    static u32 (*f)(CFStringRef, VoiceSpec *);
    VoiceSpec v;
    CFStringRef s;
    u32 r;
    if (!f) *(void **)&f = sp_sym("MakeVoiceSpecForIdentifierString");
    /* (NULL: the default voice, as 10.6 answered - NSSpeechSynthesizer's defaultVoice) */
    if (!R(3)) {
        VoiceSpec *d = default_voice(&v);
        if (d) put_voice(ga_of(R(4)), d);
        R(3) = d != 0;
        return;
    }
    if (!f || !(s = guest_cfstring_native(c, ga_of(R(3))))) {
        R(3) = 0;
        return;
    }
    memset(&v, 0, sizeof v);
    r = f(s, &v);
    CFRelease(s);
    if (getenv("PPCX_SPEECHTRACE"))
        fprintf(stderr, "[speech] MakeVoiceSpecForIdentifierString -> %u %08x/%08x\n", r, (u32)v.creator, (u32)v.id);
    if (r && !getenv("PPCX_NO_SPEECHIDCHECK")) {
        /* This Mac answers every identifier: one it does not have gets the default voice (Samantha). 10.6 said no to
           an unknown one (setVoice: returned NO). 10.6's own voices this Mac lacks (Alex, Victoria, Bruce...) keep the
           default voice, so that an app's saved choice still speaks; any other identifier that does not come back
           the same is unknown. */
        static CFStringRef (*cp)(const VoiceSpec *);
        CFStringRef back = 0, again = guest_cfstring_native(c, ga_of(R(3)));
        if (!cp) *(void **)&cp = sp_sym("CopyIdentifierStringForVoiceSpec");
        if (cp && again && !CFStringHasPrefix(again, CFSTR("com.apple.speech.synthesis.voice.")) &&
            (!(back = cp(&v)) || CFStringCompare(back, again, 0) != kCFCompareEqualTo)) {
            r = 0;
            memset(&v, 0, sizeof v);
        }
        if (back) CFRelease(back);
        if (again) CFRelease(again);
    }
    if (v.creator || v.id) put_voice(ga_of(R(4)), &v);
    R(3) = r;
}

void br_CopySpeechProperty(cpu_t *c) { /* (chan, CFStringRef property, CFTypeRef *object) */
    SpeechChannel ch = chan_native(R(3));
    CFStringRef p;
    CFTypeRef v = 0;
    OSErr e;
    if (!ch || !(p = guest_cfstring_native(c, ga_of(R(4))))) {
        R(3) = (u32)-50;
        return;
    }
    e = CopySpeechProperty(ch, p, &v);
    CFRelease(p);
    if (R(5)) stp(R(5), (!e && v) ? guest_cf_from_native(c, v) : 0);
    if (v) CFRelease(v);
    R(3) = (u32)(s32)e;
}

/* (chan, CFStringRef property, CFTypeRef object): strings and numbers */
void br_SetSpeechProperty(cpu_t *c) {
    static u32 ftid, fstid, fntid, fnget;
    SpeechChannel ch = chan_native(R(3));
    CFStringRef p;
    CFTypeRef v = 0;
    OSErr e = 0;
    ga_t g = ga_of(R(5)), a[3], t;
    if (!ch || !(p = guest_cfstring_native(c, ga_of(R(4))))) {
        R(3) = (u32)-50;
        return;
    }
    if (!ftid) {
        ftid = guest_sym("CoreFoundation", "_CFGetTypeID");
        fstid = guest_sym("CoreFoundation", "_CFStringGetTypeID");
        fntid = guest_sym("CoreFoundation", "_CFNumberGetTypeID");
        fnget = guest_sym("CoreFoundation", "_CFNumberGetValue");
    }
    if (g && ftid && fstid && fntid && fnget) {
        a[0] = g;
        t = guest_call(c, ftid, 1, a);
        if (t == guest_call(c, fstid, 0, a))
            v = guest_cfstring_native(c, g);
        else if (t == guest_call(c, fntid, 0, a)) {
            u32 m = guest_scratch_mark(), out = guest_scratch(8);
            double d = 0;
            u64 u;
            a[0] = g;
            a[1] = 13 /* kCFNumberDoubleType */;
            a[2] = out;
            if (guest_call(c, fnget, 3, a) & 0xff) {
                u = ((u64)ld32(out) << 32) | ld32(out + 4);
                memcpy(&d, &u, 8);
                v = CFNumberCreate(0, kCFNumberDoubleType, &d);
            }
            guest_scratch_release(m);
        }
    }
    /* a callback, or the reference constant: kept here */
    {
        char pn[8] = "";
        double d = 0;
        u32 k = R(3) - CH_TAG;
        if (CFStringGetLength(p) == 4 && CFStringGetCString(p, pn, sizeof pn, kCFStringEncodingMacRoman)) {
            u32 sel = (u32)(u8)pn[0] << 24 | (u32)(u8)pn[1] << 16 | (u32)(u8)pn[2] << 8 | (u8)pn[3];
            if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)v, kCFNumberDoubleType, &d);
            if (d < 0 && WSZ == 4) d += 4294967296.0; /* (an address above 2 GB in a signed number) */
            if (sel == 'refc') {
                g_channels[k].refcon = (ga_t)d;
                if (v) CFRelease(v);
                v = 0;
            } else if (sel == 'tdcb' || sel == 'wccb' || sel == 'sycb' || sel == 'sdcb' || sel == 'wdcb') {
                if (set_cb(c, k, sel, (u32)d, &e) && speech_trace_on())
                    fprintf(stderr, "[speech] callback %s %08x\n", pn, (u32)d);
            }
        }
    }
    /* (eccb, wccb: guest code addresses, never handed to this Mac) */
    if (v && CFStringHasSuffix(p, CFSTR("cb"))) {
        CFRelease(v);
        v = 0;
    }
    if (v) {
        e = SetSpeechProperty(ch, p, v);
        CFRelease(v);
    }
    if (speech_trace_on()) {
        char b[128] = "";
        CFStringGetCString(p, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[speech] SetSpeechProperty %s -> %d%s\n", b, (int)e, v ? "" : " (value not passed on)");
    }
    CFRelease(p);
    R(3) = (u32)(s32)e;
}

/* CopyPhonemesFromText(chan, CFStringRef, CFStringRef *phonemes) (NSSpeechSynthesizer's phonemesFromText:) and
   UseSpeechDictionary(chan, CFDictionaryRef): the guest's own read our channel handles as its structures (a fault
   at SpeechSynthesis+0x9254). Phonemes are this Mac's (often -50, as TextToPhonemes); dictionaries are taken
   and ignored, as UseDictionary's. tests/ppc/spq */
void br_CopyPhonemesFromText(cpu_t *c) {
    SpeechChannel ch = chan_native(R(3));
    CFStringRef s, out = 0;
    OSErr e;
    if (R(5)) stp(R(5), 0);
    if (!ch) {
        R(3) = (u32)-50;
        return;
    }
    if (!(s = guest_cfstring_native(c, ga_of(R(4))))) {
        R(3) = (u32)-50;
        return;
    }
    e = CopyPhonemesFromText(ch, s, &out);
    CFRelease(s);
    if (!e && out && R(5)) stp(R(5), guest_cf_from_native(c, out));
    if (out) CFRelease(out);
    if (speech_trace_on()) fprintf(stderr, "[speech] CopyPhonemesFromText -> %d\n", (int)e);
    R(3) = (u32)(s32)e;
}

void br_UseSpeechDictionary(cpu_t *c) {
    R(3) = chan_native(R(3)) ? 0 : (u32)-50;
}
