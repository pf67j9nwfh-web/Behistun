/* fakeff - a stand-in for ForceFeedback.framework that has one device, prints what it is given and keeps one effect:
   clang -dynamiclib fakeff.c -framework CoreFoundation -o fakeff.dylib; PPCX_FFLIB=.../fakeff.dylib ppcx ... ffq */
#include <ForceFeedback/ForceFeedback.h>
#include <stdio.h>
#include <string.h>
static FFEFFECT e;
static DWORD ax[32];
static LONG dir[32];
static FFENVELOPE env;
static unsigned ts[64];
static int custom;
static unsigned gain = 10000;

static void show(const char *w, const FFEFFECT *f) {
    unsigned k;
    printf("lib: %s size %d flags %#x duration %u period %u gain %u trigger %#x repeat %u axes %u delay %u", w,
        f->dwSize == sizeof *f, (unsigned)f->dwFlags, (unsigned)f->dwDuration, (unsigned)f->dwSamplePeriod,
        (unsigned)f->dwGain, (unsigned)f->dwTriggerButton, (unsigned)f->dwTriggerRepeatInterval, (unsigned)f->cAxes,
        (unsigned)f->dwStartDelay);
    for (k = 0; f->rgdwAxes && k < f->cAxes; k++) printf(" axis %u", (unsigned)f->rgdwAxes[k]);
    for (k = 0; f->rglDirection && k < f->cAxes; k++) printf(" dir %d", (int)f->rglDirection[k]);
    if (f->lpEnvelope)
        printf(" envelope %d %u %u %u %u", f->lpEnvelope->dwSize == sizeof(FFENVELOPE),
            (unsigned)f->lpEnvelope->dwAttackLevel, (unsigned)f->lpEnvelope->dwAttackTime,
            (unsigned)f->lpEnvelope->dwFadeLevel, (unsigned)f->lpEnvelope->dwFadeTime);
    if (custom && f->lpvTypeSpecificParams) {
        const FFCUSTOMFORCE *c = f->lpvTypeSpecificParams;
        printf(" custom %u %u:", (unsigned)c->cChannels, (unsigned)c->dwSamplePeriod);
        for (k = 0; k < c->cSamples; k++) printf(" %d", (int)c->rglForceData[k]);
    } else
        for (k = 0; f->lpvTypeSpecificParams && k < f->cbTypeSpecificParams / 4; k++)
            printf(" %d", ((int *)f->lpvTypeSpecificParams)[k]);
    printf("\n");
    fflush(stdout);
}

HRESULT FFIsForceFeedback(io_service_t s) {
    return FF_OK;
}

HRESULT FFCreateDevice(io_service_t s, FFDeviceObjectReference *d) {
    *d = (void *)&e;
    return FF_OK;
}

HRESULT FFReleaseDevice(FFDeviceObjectReference d) {
    printf("lib: release %d\n", d == (void *)&e);
    fflush(stdout);
    return FF_OK;
}

HRESULT FFDeviceCreateEffect(FFDeviceObjectReference d, CFUUIDRef u, FFEFFECT *f, FFEffectObjectReference *r) {
    custom = CFEqual(u, kFFEffectType_CustomForce_ID);
    show(CFEqual(u, kFFEffectType_Sine_ID)     ? "sine"
         : CFEqual(u, kFFEffectType_Spring_ID) ? "spring"
         : custom                              ? "custom"
                                               : "other",
        f);
    e = *f;
    memcpy(ax, f->rgdwAxes, 4 * f->cAxes);
    memcpy(dir, f->rglDirection, 4 * f->cAxes);
    if (f->lpEnvelope) env = *f->lpEnvelope;
    if (!custom) memcpy(ts, f->lpvTypeSpecificParams, f->cbTypeSpecificParams);
    *r = (void *)ax;
    return FF_OK;
}

HRESULT FFDeviceReleaseEffect(FFDeviceObjectReference d, FFEffectObjectReference r) {
    return r == (void *)ax ? FF_OK : FFERR_INVALIDPARAM;
}

HRESULT FFEffectSetParameters(FFEffectObjectReference r, FFEFFECT *f, FFEffectParameterFlag fl) {
    show("set", f);
    if (fl & FFEP_GAIN) e.dwGain = f->dwGain;
    return FF_OK;
}

HRESULT FFEffectGetParameters(FFEffectObjectReference r, FFEFFECT *f, FFEffectParameterFlag fl) {
    f->dwGain = e.dwGain;
    f->dwDuration = e.dwDuration;
    f->cAxes = e.cAxes;
    if (fl & FFEP_AXES) memcpy(f->rgdwAxes, ax, 4 * e.cAxes);
    if (fl & FFEP_DIRECTION) memcpy(f->rglDirection, dir, 4 * e.cAxes);
    if (fl & FFEP_ENVELOPE) *f->lpEnvelope = env;
    if (fl & FFEP_TYPESPECIFICPARAMS) {
        memcpy(f->lpvTypeSpecificParams, ts, e.cbTypeSpecificParams);
        f->cbTypeSpecificParams = e.cbTypeSpecificParams;
    }
    return FF_OK;
}

HRESULT FFEffectStart(FFEffectObjectReference r, UInt32 n, FFEffectStartFlag f) {
    printf("lib: start %u %#x\n", (unsigned)n, (unsigned)f);
    fflush(stdout);
    return FF_OK;
}

HRESULT FFEffectStop(FFEffectObjectReference r) {
    return FF_OK;
}

HRESULT FFEffectDownload(FFEffectObjectReference r) {
    return FF_OK;
}

HRESULT FFEffectUnload(FFEffectObjectReference r) {
    return FF_OK;
}

HRESULT FFEffectGetEffectStatus(FFEffectObjectReference r, FFEffectStatusFlag *s) {
    *s = FFEGES_PLAYING;
    return FF_OK;
}

HRESULT FFDeviceGetForceFeedbackState(FFDeviceObjectReference d, FFState *s) {
    *s = FFGFFS_ACTUATORSON | FFGFFS_POWERON;
    return FF_OK;
}

HRESULT FFDeviceSendForceFeedbackCommand(FFDeviceObjectReference d, FFCommandFlag f) {
    printf("lib: command %#x\n", (unsigned)f);
    fflush(stdout);
    return FF_OK;
}

HRESULT FFDeviceSetForceFeedbackProperty(FFDeviceObjectReference d, FFProperty p, void *v) {
    gain = *(unsigned *)v;
    return FF_OK;
}

HRESULT FFDeviceGetForceFeedbackProperty(FFDeviceObjectReference d, FFProperty p, void *v, IOByteCount n) {
    *(unsigned *)v = gain;
    return FF_OK;
}

HRESULT FFDeviceSetCooperativeLevel(FFDeviceObjectReference d, void *t, FFCooperativeLevelFlag f) {
    return FF_OK;
}

HRESULT FFDeviceGetForceFeedbackCapabilities(FFDeviceObjectReference d, FFCAPABILITIES *c) {
    memset(c, 0, sizeof *c);
    c->ffSpecVer.majorRev = 1;
    c->supportedEffects = FFCAP_ET_SINE | FFCAP_ET_SPRING;
    c->numFfAxes = 2;
    c->ffAxes[0] = FFJOFS_X;
    c->ffAxes[1] = FFJOFS_Y;
    c->storageCapacity = 40;
    c->playbackCapacity = 10;
    c->driverVer.majorRev = 3;
    return FF_OK;
}

HRESULT FFDeviceEscape(FFDeviceObjectReference d, FFEFFESCAPE *q) {
    ((char *)q->lpvOutBuffer)[0] = ((char *)q->lpvInBuffer)[0] + 1;
    q->cbOutBuffer = 1;
    return q->dwCommand == 7 ? FF_OK : FFERR_INVALIDPARAM;
}

HRESULT FFEffectEscape(FFEffectObjectReference r, FFEFFESCAPE *q) {
    return FF_OK;
}
