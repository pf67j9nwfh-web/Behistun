// mbinj.c: injected into an AppKit app (DYLD_INSERT_LIBRARIES): after 3 s, publish a menu bar made of our own
// windows with the macOS 26+ image window keys. MBINJ_TAGS=hex sets tags on them, MBINJ_NOKEYS=1 leaves the keys out.
#include <ApplicationServices/ApplicationServices.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
typedef int CID;
extern CID CGSMainConnectionID(void);
extern int CGSNewRegionWithRect(const CGRect *, void **);
extern int CGSNewWindow(CID, int, float, float, void *, uint32_t *);
extern CGContextRef CGWindowContextCreate(CID, uint32_t, CFDictionaryRef);
extern int SLSSetWindowTags(CID, uint32_t, uint64_t *, int);
extern int SLSSetWindowOpacity(CID, uint32_t, int);
extern int SLSClearWindowTags(CID, uint32_t, uint64_t *, int);
extern int SLSGetWindowOwner(CID, uint32_t, int *);
extern int SLSGetWindowBounds(CID, uint32_t, CGRect *);
extern int SLSGetWindowTags(CID, uint32_t, uint64_t *, int);
extern int SLSReleaseWindow(CID, uint32_t);
extern int SLSSetMenuBars(CID, CFArrayRef, CFDictionaryRef, uint32_t);

static void setn(CFMutableDictionaryRef d, CFStringRef k, int v) {
    CFNumberRef n = CFNumberCreate(0, kCFNumberIntType, &v);
    CFDictionarySetValue(d, k, n);
    CFRelease(n);
}

static void go(void *u) {
    CID c = CGSMainConnectionID();
    uint32_t wid[4];
    for (int k = 0; k < 4; k++) {
        CGRect b = CGRectMake(0, 0, 2560, 30);
        void *rg;
        CGSNewRegionWithRect(&b, &rg);
        CGSNewWindow(c, 2, 0, 0, rg, &wid[k]);
        SLSSetWindowOpacity(c, wid[k], 0);
        if (getenv("MBINJ_TAGS")) {
            uint64_t t[2] = {strtoull(getenv("MBINJ_TAGS"), 0, 16), 0};
            SLSSetWindowTags(c, wid[k], t, 64);
        }
        CGContextRef x = CGWindowContextCreate(c, wid[k], 0);
        CGContextClearRect(x, b);
        CGContextSetRGBFillColor(x, k == 0 || k == 2, 0.2, k >= 2, 1);
        CGContextFillRect(x, CGRectMake(150 + 60 * k, 5, 50, 20));
        CGContextFlush(x);
    }
    if (getenv("MBINJ_CLEAR"))
        for (int w = wid[0] - 40; w < (int)wid[0]; w++) {
            int o = 0;
            CGRect b;
            if (w <= 0 || SLSGetWindowOwner(c, w, &o) || o != c || SLSGetWindowBounds(c, w, &b) || b.size.height > 40)
                continue;
            uint64_t t[2] = {0};
            SLSGetWindowTags(c, w, t, 64);
            uint64_t cl[2] = {strtoull(getenv("MBINJ_CLEAR"), 0, 16), 0};
            fprintf(stderr, "[mbinj] appkit bar window %d tags %#llx: clear %#llx -> %d\n", w, t[0], cl[0],
                SLSClearWindowTags(c, w, cl, 64));
            if (getenv("MBINJ_RELEASE")) fprintf(stderr, "[mbinj] release %d -> %d\n", w, SLSReleaseWindow(c, w));
        }
    CFMutableDictionaryRef bar =
        CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(bar, CFSTR("kSLMenuBarIsRevealedKey"), kCFBooleanTrue);
    setn(bar, CFSTR("kSLMenuBarRevealDurationKey"), 0);
    setn(bar, CFSTR("menuBarDisplayID"), CGMainDisplayID());
    setn(bar, CFSTR("menuBarFlags"), 2);
    if (!getenv("MBINJ_NOKEYS")) {
        setn(bar, CFSTR("kSLMenuBarImageWindowLight"), wid[0]);
        setn(bar, CFSTR("kSLMenuBarImageWindowDark"), wid[1]);
        setn(bar, CFSTR("kSLMenuBarInactiveImageWindowLight"), wid[2]);
        setn(bar, CFSTR("kSLMenuBarInactiveImageWindowDark"), wid[3]);
        setn(bar, CFSTR("kSLMenuBarFirstMenuMaxX"), 400);
    }
    CFMutableDictionaryRef props =
        CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(props, CFSTR("menuBarRTL"), kCFBooleanFalse);
    CFArrayRef bars = CFArrayCreate(0, (const void **)&bar, 1, &kCFTypeArrayCallBacks);
    fprintf(stderr, "[mbinj] windows %u %u %u %u SLSSetMenuBars -> %d\n", wid[0], wid[1], wid[2], wid[3],
        SLSSetMenuBars(c, bars, props, CGMainDisplayID()));
}

__attribute__((constructor)) static void init(void) {
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), 0, go);
}
