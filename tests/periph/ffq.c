/* ffq - ForceFeedback calls against fakeff.dylib (see there): every structure must arrive whole and come back whole.
   gcc -arch ppc ffq.c -framework ForceFeedback -framework CoreFoundation -framework IOKit */
#include <ForceFeedback/ForceFeedback.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    FFDeviceObjectReference d = 0;
    FFEffectObjectReference r = 0;
    FFCAPABILITIES q;
    FFEFFECT f, g;
    DWORD ax[2] = {FFJOFS_X, FFJOFS_Y}, ax2[2];
    LONG dir[2] = {1, -2}, dir2[2], smp[4] = {100, -200, 300, -400};
    FFENVELOPE env = {sizeof env, 1000, 250000, 2000, 500000}, env2;
    FFPERIODIC p = {7000, -30, 9000, 100000}, p2;
    FFCONDITION cn[2] = {{1, 2, 3, 4, 5, 6}, {-1, -2, -3, 40, 50, 60}};
    FFCUSTOMFORCE cu = {1, 5000, 4, smp};
    FFState s = 0;
    FFEffectStatusFlag es = 0;
    UInt32 v = 6000, w = 0;
    char in = 'a', out = 0;
    FFEFFESCAPE x = {sizeof x, 7, &in, 1, &out, 1};
    printf("is %#x create %#x\n", (unsigned)FFIsForceFeedback(1), (unsigned)FFCreateDevice(1, &d));
    printf("caps %#x", (unsigned)FFDeviceGetForceFeedbackCapabilities(d, &q));
    printf(" version %d effects %#x axes %u: %u %u storage %u playback %u driver %d\n", q.ffSpecVer.majorRev,
        (unsigned)q.supportedEffects, (unsigned)q.numFfAxes, q.ffAxes[0], q.ffAxes[1], (unsigned)q.storageCapacity,
        (unsigned)q.playbackCapacity, q.driverVer.majorRev);
    FFDeviceSetCooperativeLevel(d, 0, FFSCL_EXCLUSIVE | FFSCL_FOREGROUND);
    FFDeviceSendForceFeedbackCommand(d, FFSFFC_RESET);
    FFDeviceGetForceFeedbackState(d, &s);
    printf("state %#x\n", (unsigned)s);
    FFDeviceSetForceFeedbackProperty(d, FFPROP_FFGAIN, &v);
    FFDeviceGetForceFeedbackProperty(d, FFPROP_FFGAIN, &w, 4);
    printf("gain %u\n", (unsigned)w);
    printf("escape %#x", (unsigned)FFDeviceEscape(d, &x));
    printf(" %c\n", out);
    memset(&f, 0, sizeof f);
    f.dwSize = sizeof f;
    f.dwFlags = FFEFF_CARTESIAN | FFEFF_OBJECTOFFSETS;
    f.dwDuration = 3000000;
    f.dwSamplePeriod = 4;
    f.dwGain = 5000;
    f.dwTriggerButton = FFEB_NOTRIGGER;
    f.dwTriggerRepeatInterval = 8;
    f.cAxes = 2;
    f.rgdwAxes = ax;
    f.rglDirection = dir;
    f.lpEnvelope = &env;
    f.cbTypeSpecificParams = sizeof p;
    f.lpvTypeSpecificParams = &p;
    f.dwStartDelay = 77;
    fflush(stdout);
    printf("sine %#x\n", (unsigned)FFDeviceCreateEffect(d, kFFEffectType_Sine_ID, &f, &r));
    fflush(stdout);
    FFEffectDownload(r);
    FFEffectStart(r, 3, 1);
    FFEffectGetEffectStatus(r, &es);
    printf("status %#x\n", (unsigned)es);
    f.dwGain = 1234;
    fflush(stdout);
    FFEffectSetParameters(r, &f, FFEP_GAIN);
    memset(&g, 0, sizeof g);
    g.dwSize = sizeof g;
    g.cAxes = 2;
    g.rgdwAxes = ax2;
    g.rglDirection = dir2;
    g.lpEnvelope = &env2;
    env2.dwSize = sizeof env2;
    g.cbTypeSpecificParams = sizeof p2;
    g.lpvTypeSpecificParams = &p2;
    printf("get %#x", (unsigned)FFEffectGetParameters(r, &g, FFEP_ALLPARAMS));
    printf(" size %d gain %u duration %u axes %u %u dir %d %d envelope %d sine %d\n", g.dwSize == sizeof g,
        (unsigned)g.dwGain, (unsigned)g.dwDuration, (unsigned)ax2[0], (unsigned)ax2[1], (int)dir2[0], (int)dir2[1],
        !memcmp(&env, &env2, sizeof env), !memcmp(&p, &p2, sizeof p));
    FFEffectStop(r);
    FFEffectUnload(r);
    printf("release effect %#x\n", (unsigned)FFDeviceReleaseEffect(d, r));
    fflush(stdout);
    f.lpEnvelope = 0;
    f.cbTypeSpecificParams = sizeof cn;
    f.lpvTypeSpecificParams = cn;
    printf("spring %#x\n", (unsigned)FFDeviceCreateEffect(d, kFFEffectType_Spring_ID, &f, &r));
    FFDeviceReleaseEffect(d, r);
    fflush(stdout);
    f.cbTypeSpecificParams = sizeof cu;
    f.lpvTypeSpecificParams = &cu;
    printf("custom %#x\n", (unsigned)FFDeviceCreateEffect(d, kFFEffectType_CustomForce_ID, &f, &r));
    fflush(stdout);
    printf("release %#x\n", (unsigned)FFReleaseDevice(d));
    return 0;
}
