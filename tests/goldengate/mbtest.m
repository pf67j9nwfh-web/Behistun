// mbtest.m: publish a menu bar the way macOS 27's AppKit does - windows the height of the menu bar with
// AppKit's menu bar tags (0x200000090040), never ordered in, then SLSSetMenuBars with AppKit's keys.
// clang -fobjc-arc -o mbtest mbtest.m -framework AppKit -F/System/Library/PrivateFrameworks -framework SkyLight
// mbtest [N windows (default 1)] [tagsHex]
#import <AppKit/AppKit.h>
typedef int CID;
extern CID CGSMainConnectionID(void);
extern int CGSNewRegionWithRect(const CGRect *, void **);
extern int CGSNewWindow(CID, int, float, float, void *, uint32_t *);
extern CGContextRef CGWindowContextCreate(CID, uint32_t, CFDictionaryRef);
extern int SLSSetWindowTags(CID, uint32_t, uint64_t *, int);
extern int SLSSetWindowOpacity(CID, uint32_t, int);
extern int SLSSetWindowResolution(CID, uint32_t, double);
extern int SLSSetMenuBars(CID, CFArrayRef, CFDictionaryRef, uint32_t);
extern int SLSGetDisplayMenubarHeight(uint32_t, double *);

int main(int argc, char **argv) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app finishLaunching];
        [app activateIgnoringOtherApps:YES];
        int n = argc > 1 ? atoi(argv[1]) : 1;
        uint64_t tags = argc > 2 ? strtoull(argv[2], 0, 16) : 0x200000090040ull;
        CID c = CGSMainConnectionID();
        double mh = 30;
        SLSGetDisplayMenubarHeight(CGMainDisplayID(), &mh);
        printf("menu bar height %.0f\n", mh);
        uint32_t wid[4] = {0};
        for (int k = 0; k < n; k++) {
            CGRect b = CGRectMake(0, 0, 2560, mh);
            void *rg = 0;
            CGSNewRegionWithRect(&b, &rg);
            CGSNewWindow(c, 2, 0, 0, rg, &wid[k]);
            SLSSetWindowOpacity(c, wid[k], 0);
            SLSSetWindowResolution(c, wid[k], 2.0);
            uint64_t t[2] = {tags, 0};
            printf(
                "window %u tags %#llx -> %d\n", wid[k], (unsigned long long)tags, SLSSetWindowTags(c, wid[k], t, 64));
            CGContextRef ctx = CGWindowContextCreate(c, wid[k], 0);
            CGContextClearRect(ctx, b);
            CGContextSetRGBFillColor(ctx, 1, 0.2, 0.2, 1);
            CGContextFillRect(ctx, CGRectMake(60 + 140 * k, 6, 120, mh - 12));
            CGContextFlush(ctx);
        }
        NSDictionary *bar = @{
            @"kSLMenuBarIsRevealedKey" : @YES,
            @"kSLMenuBarRevealDurationKey" : @0,
            @"menuBarDisplayID" : @(CGMainDisplayID()),
            @"menuBarFlags" : @2
        };
        NSDictionary *props = @{@"menuBarRTL" : @NO, @"kSLSMenuBarHasHiddenUserspaceBarKey" : @NO};
        printf("SLSSetMenuBars -> %d\n",
            SLSSetMenuBars(c, (__bridge CFArrayRef) @[ bar ], (__bridge CFDictionaryRef)props, CGMainDisplayID()));
        fflush(stdout);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ exit(0); });
        [app run];
    }
    return 0;
}
