// mbtest3.c: no AppKit. Become a foreground app, show a window, and draw a bar into N windows with AppKit's
// menu bar tags (0x200000090040). mbtest3 [N=4] [tagsHex] [publish 0/1]
#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>
typedef int CID;
extern CID CGSMainConnectionID(void);
extern int CGSNewRegionWithRect(const CGRect *, void **);
extern int CGSNewWindow(CID, int, float, float, void *, uint32_t *);
extern CGContextRef CGWindowContextCreate(CID, uint32_t, CFDictionaryRef);
extern int SLSSetWindowTags(CID, uint32_t, uint64_t *, int);
extern int SLSSetWindowOpacity(CID, uint32_t, int);
extern int SLSSetWindowResolution(CID, uint32_t, double);
extern int SLSOrderWindow(CID, uint32_t, int, uint32_t);
extern int SLSSetMenuBars(CID, CFArrayRef, CFDictionaryRef, uint32_t);

int main(int argc, char **argv) {
    ProcessSerialNumber psn = {0, kCurrentProcess};
    printf("transform %d\n", TransformProcessType(&psn, kProcessTransformToForegroundApplication));
    CID c = CGSMainConnectionID();
    int n = argc > 1 ? atoi(argv[1]) : 4;
    uint64_t tags = argc > 2 ? strtoull(argv[2], 0, 16) : 0x200000090040ull;
    int pub = argc > 3 ? atoi(argv[3]) : 1;
    CGRect fr = CGRectMake(300, 300, 300, 200);
    void *r0;
    CGSNewRegionWithRect(&fr, &r0);
    uint32_t mw;
    CGSNewWindow(c, 2, 0, 0, r0, &mw);
    CGContextRef m = CGWindowContextCreate(c, mw, 0);
    CGContextSetRGBFillColor(m, 0.2, 0.5, 0.9, 1);
    CGContextFillRect(m, CGRectMake(0, 0, 300, 200));
    CGContextFlush(m);
    SLSOrderWindow(c, mw, 1, 0);
    printf("front %d\n", SetFrontProcess(&psn));
    uint32_t wid[8];
    for (int k = 0; k < n; k++) {
        CGRect b = CGRectMake(0, 0, 2560, 30);
        void *rg;
        CGSNewRegionWithRect(&b, &rg);
        CGSNewWindow(c, 2, 0, 0, rg, &wid[k]);
        SLSSetWindowOpacity(c, wid[k], 0);
        uint64_t t[2] = {tags, 0};
        int e = SLSSetWindowTags(c, wid[k], t, 64);
        CGContextRef x = CGWindowContextCreate(c, wid[k], 0);
        CGContextClearRect(x, b);
        CGContextSetRGBFillColor(x, k & 1, 0.3, (k >> 1) & 1, 1);
        CGContextFillRect(x, CGRectMake(100 + 120 * k, 5, 100, 20));
        CGContextFlush(x);
        printf("bar window %u tags -> %d\n", wid[k], e);
    }
    if (pub) {
        const void *bk[] = {CFSTR("kSLMenuBarIsRevealedKey"), CFSTR("kSLMenuBarRevealDurationKey"),
            CFSTR("menuBarDisplayID"), CFSTR("menuBarFlags")};
        int z = 0, two = 2;
        uint32_t d = CGMainDisplayID();
        const void *bv[] = {kCFBooleanTrue, CFNumberCreate(0, kCFNumberIntType, &z),
            CFNumberCreate(0, kCFNumberIntType, &d), CFNumberCreate(0, kCFNumberIntType, &two)};
        CFMutableDictionaryRef bar =
            CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        for (int i = 0; i < 4; i++) CFDictionarySetValue(bar, bk[i], bv[i]);
        const CFStringRef ik[] = {CFSTR("kSLMenuBarImageWindowLight"), CFSTR("kSLMenuBarImageWindowDark"),
            CFSTR("kSLMenuBarInactiveImageWindowLight"), CFSTR("kSLMenuBarInactiveImageWindowDark")};
        if (getenv("IMGKEYS"))
            for (int i = 0; i < 4 && i < n; i++) {
                int v = (int)wid[i];
                CFDictionarySetValue(bar, ik[i], CFNumberCreate(0, kCFNumberIntType, &v));
            }
        int fx = 500;
        if (getenv("IMGKEYS"))
            CFDictionarySetValue(bar, CFSTR("kSLMenuBarFirstMenuMaxX"), CFNumberCreate(0, kCFNumberIntType, &fx));
        const void *pk[] = {CFSTR("menuBarRTL"), CFSTR("kSLSMenuBarHasHiddenUserspaceBarKey")};
        const void *pv[] = {kCFBooleanFalse, kCFBooleanFalse};
        CFDictionaryRef props =
            CFDictionaryCreate(0, pk, pv, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFArrayRef bars = CFArrayCreate(0, (const void **)&bar, 1, &kCFTypeArrayCallBacks);
        printf("SLSSetMenuBars -> %d\n", SLSSetMenuBars(c, bars, props, d));
    }
    fflush(stdout);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 10, false);
    return 0;
}
