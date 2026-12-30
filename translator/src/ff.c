/* Force feedback (ForceFeedback.framework): the device's own driver is this Mac's, a plug-in its maker supplies for a
   wheel, stick or pad; 10.6's framework loads that plug-in into the program, which a PowerPC program cannot. The
   guest's calls go to this Mac's framework: devices and effects are handles, FFEFFECT and its parts are translated both
   ways. Without such a driver a device has no force feedback (FFERR_NOINTERFACE), as on 10.6: rumble of today's game
   pads is not reached this way. PPCX_NO_FF=1: no device has it, as before; PPCX_FFLOG=1 logs; PPCX_FFLIB=path: another
   library in the framework's place (tests/periph/fakeff.c). */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>
#include <CoreFoundation/CoreFoundation.h>
#include <ForceFeedback/ForceFeedback.h>

void hook_skip(ga_t v);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);

int ff_on(void) {
    return !getenv("PPCX_NO_FF");
}

static int ff_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_FFLOG") != 0;
    return v;
}

#define FLOG(...)                                   \
    do {                                            \
        if (ff_log()) fprintf(stderr, __VA_ARGS__); \
    } while (0)

static void *ff_sym(const char *n) {
    static void *h;
    const char *p = getenv("PPCX_FFLIB");
    if (!h)
        h = dlopen(p ? p : "/System/Library/Frameworks/ForceFeedback.framework/ForceFeedback", RTLD_LAZY | RTLD_LOCAL);
    return h ? dlsym(h, n) : 0;
}

#define FF(ret, name, args)                             \
    static ret(*n_##name) args;                         \
    if (!n_##name) *(void **)&n_##name = ff_sym(#name); \
    if (!n_##name) {                                    \
        hook_skip((u32)FFERR_NOINTERFACE);              \
        return;                                         \
    }

/* handles: 'FD' or 'FE' and a slot */
#define NFF 512

/* kind 1 device, 2 effect (of dev) */
static struct {
    void *n;
    int kind, dev, custom;
} g_ff[NFF];

static pthread_mutex_t g_ffmu = PTHREAD_MUTEX_INITIALIZER;
#define FFH(k, i) ((k) == 1 ? 0x46440000u | (u32)(i) : 0x46450000u | (u32)(i))

static u32 ff_new(int kind, void *n, int dev, int custom) {
    int i;
    pthread_mutex_lock(&g_ffmu);
    for (i = 1; i < NFF && g_ff[i].kind; i++);
    if (i < NFF) {
        g_ff[i].n = n;
        g_ff[i].kind = kind;
        g_ff[i].dev = dev;
        g_ff[i].custom = custom;
    }
    pthread_mutex_unlock(&g_ffmu);
    return i < NFF ? FFH(kind, i) : 0;
}

static int ff_slot(reg_t h, int kind) {
    int i = (int)(h & 0xffff);
    return i > 0 && i < NFF && g_ff[i].kind == kind && (u32)h == FFH(kind, i) ? i : 0;
}

#define DEVARG                              \
    int d = ff_slot(c->gpr[3], 1);          \
    if (!d) {                               \
        hook_skip((u32)FFERR_INVALIDPARAM); \
        return;                             \
    }
#define EFFARG                              \
    int e = ff_slot(c->gpr[3], 2);          \
    if (!e) {                               \
        hook_skip((u32)FFERR_INVALIDPARAM); \
        return;                             \
    }
#define DREF ((FFDeviceObjectReference)g_ff[d].n)
#define EREF ((FFEffectObjectReference)g_ff[e].n)

/* FFEFFECT in the guest: eight words, then { axes *, direction *, envelope *, type size, type data *, start delay } */
#define G_AXES 32
#define G_DIR (32 + WSZ)
#define G_ENV (32 + 2 * WSZ)
#define G_CB (32 + 3 * WSZ)
#define G_TS (32 + 4 * WSZ)
#define G_DELAY (32 + 5 * WSZ)
#define G_SIZE (WSZ == 8 ? 80 : 56)

typedef struct {
    FFEFFECT f;
    DWORD axes[32];
    LONG dir[32];
    FFENVELOPE env;
    u32 ts[64];
    FFCUSTOMFORCE cf;
    LONG *samples;
} effect_t;

static void words_in(ga_t g, void *p, u32 n) {
    u32 k;
    for (k = 0; k < n; k++) ((u32 *)p)[k] = ld32(g + 4 * k);
}

static void words_out(ga_t g, const void *p, u32 n) {
    u32 k;
    for (k = 0; k < n; k++) st32(g + 4 * k, ((const u32 *)p)[k]);
}

static int effect_in(ga_t g, effect_t *x, int custom) { /* also the buffers of an effect to be filled in */
    ga_t a;
    u32 n;
    memset(x, 0, sizeof *x);
    if (!g) return 0;
    if (!mem_mapped(g, G_SIZE)) return -1;
    /* size, flags, duration, sample period, gain, trigger, repeat, axes */
    words_in(g, &x->f, 8);
    x->f.dwSize = sizeof(FFEFFECT);
    x->f.dwStartDelay = ld32(g + G_DELAY);
    n = x->f.cAxes > 32 ? 32 : x->f.cAxes;
    x->f.cAxes = n;
    if ((a = ldp(g + G_AXES))) {
        words_in(a, x->axes, n);
        x->f.rgdwAxes = x->axes;
    }
    if ((a = ldp(g + G_DIR))) {
        words_in(a, x->dir, n);
        x->f.rglDirection = x->dir;
    }
    if ((a = ldp(g + G_ENV))) {
        words_in(a, &x->env, 5);
        x->env.dwSize = sizeof(FFENVELOPE);
        x->f.lpEnvelope = &x->env;
    }
    n = ld32(g + G_CB);
    a = ldp(g + G_TS);
    if (a && custom) { /* { channels, period, count, samples * } */
        words_in(a, &x->cf, 3);
        if (x->cf.cSamples > 65536) return -1;
        if (ldp(a + O64(12, 16))) {
            if (!(x->samples = calloc(x->cf.cSamples + 1u, 4))) return -1;
            words_in(ldp(a + O64(12, 16)), x->samples, x->cf.cSamples);
            x->cf.rglForceData = x->samples;
        }
        x->f.lpvTypeSpecificParams = &x->cf;
        x->f.cbTypeSpecificParams = sizeof x->cf;
    } else if (a) { /* (every other type is words: one structure, or a condition for each axis) */
        if (n > sizeof x->ts) return -1;
        words_in(a, x->ts, n / 4);
        x->f.lpvTypeSpecificParams = x->ts;
        x->f.cbTypeSpecificParams = n;
    }
    return 1;
}

/* Writes effect x back into the guest's structure at g: the parts that fl names. */
static void effect_out(ga_t g, const effect_t *x, int custom, FFEffectParameterFlag fl) {
    ga_t a;
    u32 sz = ld32(g);
    words_out(g, &x->f, 8);
    st32(g, sz);
    st32(g + G_DELAY, x->f.dwStartDelay);
    if ((fl & FFEP_AXES) && (a = ldp(g + G_AXES)) && x->f.rgdwAxes)
        words_out(a, x->axes, x->f.cAxes > 32 ? 32 : x->f.cAxes);
    if ((fl & FFEP_DIRECTION) && (a = ldp(g + G_DIR)) && x->f.rglDirection)
        words_out(a, x->dir, x->f.cAxes > 32 ? 32 : x->f.cAxes);
    if ((fl & FFEP_ENVELOPE)) {
        if (!x->f.lpEnvelope)
            stp(g + G_ENV, 0);
        else if ((a = ldp(g + G_ENV)))
            words_out(a + 4, &x->env.dwAttackLevel, 4);
    }
    if ((fl & FFEP_TYPESPECIFICPARAMS)) {
        if (!custom) {
            st32(g + G_CB, x->f.cbTypeSpecificParams);
            if ((a = ldp(g + G_TS)) && x->f.lpvTypeSpecificParams)
                words_out(a, x->ts, x->f.cbTypeSpecificParams / 4 > 64 ? 64 : x->f.cbTypeSpecificParams / 4);
        } else if ((a = ldp(g + G_TS))) {
            words_out(a, &x->cf, 3);
            if (x->samples && ldp(a + O64(12, 16))) words_out(ldp(a + O64(12, 16)), x->samples, x->cf.cSamples);
        }
    }
}

static CFUUIDRef uuid_in(cpu_t *c, ga_t gu) {
    static u32 fstr;
    ga_t a[2] = {0, gu}, gs;
    CFStringRef s;
    CFUUIDRef u;
    if (!fstr) fstr = guest_sym("CoreFoundation", "_CFUUIDCreateString");
    if (!gu || !fstr || !(gs = guest_call(c, fstr, 2, a))) return 0;
    s = guest_cfstring_native(c, gs);
    guest_cf_release(c, gs);
    if (!s) return 0;
    u = CFUUIDCreateFromString(NULL, s);
    CFRelease(s);
    return u;
}

void ff_is(cpu_t *c) {
    FF(HRESULT, FFIsForceFeedback, (io_service_t)) hook_skip((u32)n_FFIsForceFeedback((io_service_t)c->gpr[3]));
}

void ff_create(cpu_t *c) { /* (service, FFDeviceObjectReference *) */
    FFDeviceObjectReference r = 0;
    HRESULT h;
    u32 g = 0;
    FF(HRESULT, FFCreateDevice, (io_service_t, FFDeviceObjectReference *))
    h = n_FFCreateDevice((io_service_t)c->gpr[3], &r);
    if (!h && r && !(g = ff_new(1, r, 0, 0))) h = FFERR_OUTOFMEMORY;
    if (c->gpr[4]) stp(c->gpr[4], g);
    FLOG("[ff] device %#x -> %#x\n", (u32)c->gpr[3], (unsigned)h);
    hook_skip((u32)h);
}

void ff_release(cpu_t *c) {
    HRESULT h;
    int i;
    FF(HRESULT, FFReleaseDevice, (FFDeviceObjectReference)) DEVARG h = n_FFReleaseDevice(DREF);
    g_ff[d].kind = 0;
    /* (its effects went with it) */
    for (i = 1; i < NFF; i++)
        if (g_ff[i].kind == 2 && g_ff[i].dev == d) g_ff[i].kind = 0;
    hook_skip((u32)h);
}

void ff_mkeffect(cpu_t *c) { /* (device, CFUUIDRef type, FFEFFECT *, FFEffectObjectReference *) */
    effect_t x;
    CFUUIDRef u;
    FFEffectObjectReference r = 0;
    HRESULT h;
    u32 g = 0;
    int custom, k;
    FF(HRESULT, FFDeviceCreateEffect, (FFDeviceObjectReference, CFUUIDRef, FFEFFECT *, FFEffectObjectReference *))
    DEVARG if (!(u = uuid_in(c, ga_of(c->gpr[4])))) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    custom = CFEqual(u, kFFEffectType_CustomForce_ID);
    k = effect_in(ga_of(c->gpr[5]), &x, custom);
    h = k < 0 ? FFERR_INVALIDPARAM : n_FFDeviceCreateEffect(DREF, u, k ? &x.f : NULL, &r);
    if (!h && r && !(g = ff_new(2, r, d, custom))) h = FFERR_OUTOFMEMORY;
    if (c->gpr[6]) stp(c->gpr[6], g);
    if (ff_log()) {
        CFStringRef s = CFUUIDCreateString(NULL, u);
        char b[64] = "";
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(s);
        fprintf(stderr, "[ff] effect %s, %u axes -> %#x\n", b, (unsigned)x.f.cAxes, (unsigned)h);
    }
    free(x.samples);
    CFRelease(u);
    hook_skip((u32)h);
}

void ff_rmeffect(cpu_t *c) { /* (device, effect) */
    HRESULT h;
    int e;
    FF(HRESULT, FFDeviceReleaseEffect, (FFDeviceObjectReference, FFEffectObjectReference))
    DEVARG if (!(e = ff_slot(c->gpr[4], 2))) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFDeviceReleaseEffect(DREF, EREF);
    g_ff[e].kind = 0;
    hook_skip((u32)h);
}

static int escape_in(ga_t g, FFEFFESCAPE *q) { /* { size, command, in *, in size, out *, out size } */
    if (!g || !mem_mapped(g, O64(24, 40))) return 0;
    memset(q, 0, sizeof *q);
    q->dwSize = sizeof *q;
    q->dwCommand = ld32(g + 4);
    q->lpvInBuffer = ldp(g + 8) ? GPTR(ldp(g + 8)) : 0;
    q->cbInBuffer = ld32(g + O64(12, 16));
    q->lpvOutBuffer = ldp(g + O64(16, 24)) ? GPTR(ldp(g + O64(16, 24))) : 0;
    q->cbOutBuffer = ld32(g + O64(20, 32));
    return 1;
}

void ff_descape(cpu_t *c) {
    FFEFFESCAPE q;
    HRESULT h;
    FF(HRESULT, FFDeviceEscape, (FFDeviceObjectReference, FFEFFESCAPE *)) DEVARG if (!escape_in(ga_of(c->gpr[4]), &q)) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFDeviceEscape(DREF, &q);
    st32(c->gpr[4] + O64(20, 32), q.cbOutBuffer);
    hook_skip((u32)h);
}

void ff_eescape(cpu_t *c) {
    FFEFFESCAPE q;
    HRESULT h;
    FF(HRESULT, FFEffectEscape, (FFEffectObjectReference, FFEFFESCAPE *)) EFFARG if (!escape_in(ga_of(c->gpr[4]), &q)) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFEffectEscape(EREF, &q);
    st32(c->gpr[4] + O64(20, 32), q.cbOutBuffer);
    hook_skip((u32)h);
}

void ff_state(cpu_t *c) {
    FFState s = 0;
    HRESULT h;
    FF(HRESULT, FFDeviceGetForceFeedbackState, (FFDeviceObjectReference, FFState *))
    DEVARG h = n_FFDeviceGetForceFeedbackState(DREF, &s);
    if (c->gpr[4]) st32(c->gpr[4], s);
    hook_skip((u32)h);
}

void ff_command(cpu_t *c) {
    FF(HRESULT, FFDeviceSendForceFeedbackCommand, (FFDeviceObjectReference, FFCommandFlag))
    DEVARG hook_skip((u32)n_FFDeviceSendForceFeedbackCommand(DREF, (FFCommandFlag)c->gpr[4]));
}

void ff_setprop(cpu_t *c) {
    u32 v;
    FF(HRESULT, FFDeviceSetForceFeedbackProperty, (FFDeviceObjectReference, FFProperty, void *))
    DEVARG if (!c->gpr[5]) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    v = ld32(c->gpr[5]);
    hook_skip((u32)n_FFDeviceSetForceFeedbackProperty(DREF, (FFProperty)c->gpr[4], &v));
}

void ff_getprop(cpu_t *c) {
    u32 v = 0;
    HRESULT h;
    FF(HRESULT, FFDeviceGetForceFeedbackProperty, (FFDeviceObjectReference, FFProperty, void *, IOByteCount))
    DEVARG if (!c->gpr[5] || (u32)c->gpr[6] < 4) {
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFDeviceGetForceFeedbackProperty(DREF, (FFProperty)c->gpr[4], &v, 4);
    if (!h) st32(c->gpr[5], v);
    hook_skip((u32)h);
}

void ff_coop(cpu_t *c) {
    FF(HRESULT, FFDeviceSetCooperativeLevel, (FFDeviceObjectReference, void *, FFCooperativeLevelFlag))
    DEVARG hook_skip(
        (u32)n_FFDeviceSetCooperativeLevel(DREF, (void *)(uintptr_t)c->gpr[4], (FFCooperativeLevelFlag)c->gpr[5]));
}

/* { spec version, supported, emulated, subtype, axes, axis[32], storage, playback, firmware, hardware, driver } */
void ff_caps(cpu_t *c) {
    FFCAPABILITIES q;
    HRESULT h;
    ga_t g = ga_of(c->gpr[4]);
    FF(HRESULT, FFDeviceGetForceFeedbackCapabilities, (FFDeviceObjectReference, FFCAPABILITIES *))
    DEVARG memset(&q, 0, sizeof q);
    h = n_FFDeviceGetForceFeedbackCapabilities(DREF, &q);
    if (!h && g) {
        words_out(g, &q, 5);
        mem_copyout(g + 20, q.ffAxes, 32);
        words_out(g + 52, &q.storageCapacity, 5);
    }
    hook_skip((u32)h);
}

void ff_download(cpu_t *c) {
    FF(HRESULT, FFEffectDownload, (FFEffectObjectReference)) EFFARG hook_skip((u32)n_FFEffectDownload(EREF));
}

void ff_unload(cpu_t *c) {
    FF(HRESULT, FFEffectUnload, (FFEffectObjectReference)) EFFARG hook_skip((u32)n_FFEffectUnload(EREF));
}

void ff_stop(cpu_t *c) {
    FF(HRESULT, FFEffectStop, (FFEffectObjectReference)) EFFARG hook_skip((u32)n_FFEffectStop(EREF));
}

void ff_start(cpu_t *c) {
    FF(HRESULT, FFEffectStart, (FFEffectObjectReference, UInt32, FFEffectStartFlag))
    EFFARG hook_skip((u32)n_FFEffectStart(EREF, (UInt32)c->gpr[4], (FFEffectStartFlag)c->gpr[5]));
}

void ff_status(cpu_t *c) {
    FFEffectStatusFlag s = 0;
    HRESULT h;
    FF(HRESULT, FFEffectGetEffectStatus, (FFEffectObjectReference, FFEffectStatusFlag *))
    EFFARG h = n_FFEffectGetEffectStatus(EREF, &s);
    if (c->gpr[4]) st32(c->gpr[4], s);
    hook_skip((u32)h);
}

void ff_getparam(cpu_t *c) {
    effect_t x;
    HRESULT h;
    FF(HRESULT, FFEffectGetParameters, (FFEffectObjectReference, FFEFFECT *, FFEffectParameterFlag))
    EFFARG if (effect_in(ga_of(c->gpr[4]), &x, g_ff[e].custom) != 1) {
        free(x.samples);
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFEffectGetParameters(EREF, &x.f, (FFEffectParameterFlag)c->gpr[5]);
    if (h >= 0) effect_out(ga_of(c->gpr[4]), &x, g_ff[e].custom, (FFEffectParameterFlag)c->gpr[5]);
    free(x.samples);
    hook_skip((u32)h);
}

void ff_setparam(cpu_t *c) {
    effect_t x;
    HRESULT h;
    FF(HRESULT, FFEffectSetParameters, (FFEffectObjectReference, FFEFFECT *, FFEffectParameterFlag))
    EFFARG if (effect_in(ga_of(c->gpr[4]), &x, g_ff[e].custom) != 1) {
        free(x.samples);
        hook_skip((u32)FFERR_INVALIDPARAM);
        return;
    }
    h = n_FFEffectSetParameters(EREF, &x.f, (FFEffectParameterFlag)c->gpr[5]);
    free(x.samples);
    hook_skip((u32)h);
}
