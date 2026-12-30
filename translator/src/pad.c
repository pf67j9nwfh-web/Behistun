/* pad.c - a game controller as a keyboard, for games that know none (and Mac OS 9's, whose InputSprocket finds no USB
 * here)
 *
 * PPCX_PADKEYS=1, or the key codes of button 1, 2, ... ("49,36,55,58,53,48", the default: space, return, command,
 * option, escape, tab;
 * -: nothing; after a slash, those of left, right, up and down: "49,36/0,2,13,1"). Any stick or gamepad macOS has as a
 * HID device: its first stick and its hat are the arrow keys. The keys come to this program only, while it is active:
 * as events, and held in GetKeys. PPCX_PADLOG=1 logs; PPCX_PADTEST=s: after s seconds a pretended one presses button 1,
 * button 3 and left, for tests (tests/ppc/padq). */
#include "ppcx.h"
#include <pthread.h>
#include <unistd.h>
#include <IOKit/hid/IOHIDLib.h>
#include <ApplicationServices/ApplicationServices.h>
void cgs_post_own(CGEventRef e);
int cgs_app_active(void);
#define NBTN 32
static int g_button_keys[NBTN], g_direction_keys[4] = {123, 124, 126, 125}, g_nbutton_keys, g_log, g_test;
static volatile unsigned char g_held[128];
static CGEventFlags g_flags;

int pad_down(int k) {
    return k >= 0 && k < 128 && g_held[k];
}

unsigned pad_flags(void) {
    return (unsigned)g_flags;
}

static CGEventFlags mod_of(int k) {
    switch (k) {
    case 55:
    case 54: return kCGEventFlagMaskCommand;
    case 56:
    case 60: return kCGEventFlagMaskShift;
    case 58:
    case 61: return kCGEventFlagMaskAlternate;
    case 59:
    case 62: return kCGEventFlagMaskControl;
    }
    return 0;
}

static void send_key(int k, int down) {
    CGEventRef e;
    CGEventFlags m;
    if (k < 0 || k > 127 || g_held[k] == down || (down && !g_test && !cgs_app_active())) return;
    g_held[k] = (unsigned char)down;
    if ((m = mod_of(k))) g_flags = down ? g_flags | m : g_flags & ~m;
    if (g_log) fprintf(stderr, "ppcx: [pad] key %d %s\n", k, down ? "down" : "up");
    if (!(e = CGEventCreateKeyboardEvent(0, (CGKeyCode)k, down != 0))) return;
    if (m) CGEventSetType(e, kCGEventFlagsChanged);
    CGEventSetFlags(e, (CGEventGetFlags(e) & ~(CGEventFlags)0x1e0000) |
                           (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & 0x1e0000) | g_flags);
    cgs_post_own(e);
}

static void dirs(int x, int y) {
    send_key(g_direction_keys[0], x < 0);
    send_key(g_direction_keys[1], x > 0);
    send_key(g_direction_keys[2], y < 0);
    send_key(g_direction_keys[3], y > 0);
}

/* the stick and the hat of each device; what either says counts */
static struct {
    IOHIDDeviceRef d;
    int sx, sy, hx, hy;
} P[8];

/* A pad reports a new value: a button, the stick or the hat, sent as keys. */
static void pad_value(void *ctx, IOReturn r, void *sender, IOHIDValueRef v) {
    IOHIDElementRef e = IOHIDValueGetElement(v);
    IOHIDDeviceRef d = IOHIDElementGetDevice(e);
    u32 pg = IOHIDElementGetUsagePage(e), u = IOHIDElementGetUsage(e);
    CFIndex n = IOHIDValueGetIntegerValue(v), lo = IOHIDElementGetLogicalMin(e), hi = IOHIDElementGetLogicalMax(e);
    int i, x = 0, y = 0;
    if (pg == 9) {
        if (u >= 1 && u <= (u32)g_nbutton_keys) send_key(g_button_keys[u - 1], n != 0);
        return;
    }
    if (pg != 1 || (u != 0x30 && u != 0x31 && u != 0x39)) return;
    for (i = 0; i < 7 && P[i].d && P[i].d != d; i++);
    P[i].d = d;
    if (u == 0x39) { /* 8 directions clockwise from up (4 on some), out of range: at rest */
        static const signed char hx[8] = {0, 1, 1, 1, 0, -1, -1, -1}, hy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
        int k = n < lo || n > hi ? -1 : (int)(n - lo) * (hi - lo == 3 ? 2 : 1);
        P[i].hx = k < 0 || k > 7 ? 0 : hx[k];
        P[i].hy = k < 0 || k > 7 ? 0 : hy[k];
    } else { /* pressed past half of the way, released under 35% */
        double f = hi > lo ? 2.0 * (double)(n - lo) / (double)(hi - lo) - 1 : 0;
        int *s = u == 0x30 ? &P[i].sx : &P[i].sy;
        *s = f > (*s > 0 ? 0.35 : 0.5) ? 1 : f < (*s < 0 ? -0.35 : -0.5) ? -1 : 0;
    }
    for (i = 0; i < 8; i++) {
        if (P[i].sx | P[i].hx) x = P[i].sx ? P[i].sx : P[i].hx;
        if (P[i].sy | P[i].hy) y = P[i].sy ? P[i].sy : P[i].hy;
    }
    dirs(x, y);
}

static void all_up(void) {
    int k;
    for (k = 0; k < 128; k++) send_key(k, 0);
}

static void pad_gone(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d) {
    int i;
    for (i = 0; i < 8; i++)
        if (P[i].d == d) memset(&P[i], 0, sizeof P[i]);
    all_up();
}

static void pad_came(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d) {
    CFTypeRef n = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDProductKey));
    char b[128] = "?";
    if (n && CFGetTypeID(n) == CFStringGetTypeID()) CFStringGetCString(n, b, sizeof b, kCFStringEncodingUTF8);
    if (g_log) fprintf(stderr, "ppcx: [pad] %s\n", b);
}

/* The thread that listens to game pads and joysticks; with PPCX_PADTEST=s it plays a fixed pattern instead, after s
   seconds. */
static void *pad_thread(void *a) {
    IOHIDManagerRef m;
    CFMutableArrayRef l;
    int u;
    if (g_test) {
        static const int s[3] = {0, 2, -1};
        int i;
        for (sleep((unsigned)atoi(getenv("PPCX_PADTEST")));;)
            for (i = 0; i < 3; i++) {
                sleep(1);
                if (s[i] < 0)
                    dirs(-1, 0);
                else
                    send_key(g_button_keys[s[i]], 1);
                usleep(300000);
                if (s[i] < 0)
                    dirs(0, 0);
                else
                    send_key(g_button_keys[s[i]], 0);
            }
    }
    m = IOHIDManagerCreate(0, 0);
    l = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    for (u = 4; u <= 5; u++) { /* joysticks and gamepads: no keyboard, so macOS asks nothing */
        int pg = 1;
        CFNumberRef a1 = CFNumberCreate(0, kCFNumberIntType, &pg), a2 = CFNumberCreate(0, kCFNumberIntType, &u);
        const void *k[2] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)}, *v[2] = {a1, a2};
        CFDictionaryRef d =
            CFDictionaryCreate(0, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFArrayAppendValue(l, d);
        CFRelease(d);
        CFRelease(a1);
        CFRelease(a2);
    }
    IOHIDManagerSetDeviceMatchingMultiple(m, l);
    CFRelease(l);
    IOHIDManagerRegisterInputValueCallback(m, pad_value, 0);
    IOHIDManagerRegisterDeviceRemovalCallback(m, pad_gone, 0);
    IOHIDManagerRegisterDeviceMatchingCallback(m, pad_came, 0);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(m, 0);
    for (;;) {
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false) == kCFRunLoopRunFinished) usleep(500000);
        if (!cgs_app_active()) all_up();
    }
    return 0;
}

static void parse_keys(const char *s, const char *end, int *o, int max, int *n) {
    int k = 0;
    while (s < end && k < max) {
        o[k++] = *s >= '0' && *s <= '9' ? atoi(s) : -1;
        while (s < end && *s != ',') s++;
        s++;
    }
    if (n) *n = k;
}

void pad_start(void) {
    static int once;
    const char *e = getenv("PPCX_PADKEYS"), *sl;
    pthread_t t;
    if (once || !e || !*e || !strcmp(e, "0")) return;
    once = 1;
    g_log = getenv("PPCX_PADLOG") != 0;
    g_test = getenv("PPCX_PADTEST") != 0;
    if (!strcmp(e, "1")) e = "49,36,55,58,53,48";
    sl = strchr(e, '/');
    parse_keys(e, sl ? sl : e + strlen(e), g_button_keys, NBTN, &g_nbutton_keys);
    if (sl) parse_keys(sl + 1, sl + strlen(sl), g_direction_keys, 4, 0);
    if (!pthread_create(&t, 0, pad_thread, 0)) pthread_detach(t);
}
