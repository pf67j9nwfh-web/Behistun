// tests/goldengate/mcprobe.m - see docs/NOTES-goldengate.md, "Mission Control and PowerPC windows" (Dec 14). Options:
// -space -title -proxy -wrap; pids to list. mcprobe: does Mission Control take a raw window server window (as ppcx
// makes) the way it takes an NSWindow? A regular app with (A) an NSWindow and (B) a raw CGSNewWindow carrying the
// document tags ppcx sets. After 4 s it opens Mission Control, waits, and prints every on-screen window's transform
// (CGSGetWindowTransform), tags and level, for this process and for any pids given as arguments; then Escape closes
// Mission Control and it quits. Build: clang -fobjc-arc -framework AppKit -framework CoreGraphics
// -F/System/Library/PrivateFrameworks -framework SkyLight mcprobe.m -o mcprobe
#import <AppKit/AppKit.h>
#import <objc/message.h>
#import <QuartzCore/QuartzCore.h>
extern int CGSMoveWindow(int, uint32_t, CGPoint *);
typedef int CGSConnectionID;
extern CGSConnectionID CGSMainConnectionID(void);
extern int CGSNewWindow(CGSConnectionID, int, float, float, CFTypeRef, uint32_t *);
extern int CGSNewRegionWithRect(const CGRect *, CFTypeRef *);
extern int CGSOrderWindow(CGSConnectionID, uint32_t, int, uint32_t);
extern int CGSSetWindowTags(CGSConnectionID, uint32_t, const uint32_t *, int);
extern int CGSGetWindowTags(CGSConnectionID, uint32_t, uint32_t *, int);
extern int CGSGetWindowTransform(CGSConnectionID, uint32_t, CGAffineTransform *);
extern int CGSGetWindowLevel(CGSConnectionID, uint32_t, int *);
extern CGContextRef CGWindowContextCreate(CGSConnectionID, uint32_t, CFDictionaryRef);
extern int CGSSetWindowLevel(CGSConnectionID, uint32_t, int);
extern CFArrayRef CGSCopySpacesForWindows(CGSConnectionID, int, CFArrayRef);
extern uint64_t CGSGetActiveSpace(CGSConnectionID);
extern void CGSAddWindowsToSpaces(CGSConnectionID, CFArrayRef, CFArrayRef);
extern int CGSSetWindowTitle(CGSConnectionID, uint32_t, CFStringRef);
static int g_opt_space, g_opt_title, g_opt_wrap, g_opt_proxy;
extern int CGSAddWindowToWindowOrderingGroup(CGSConnectionID, uint32_t, uint32_t, int);

static uint32_t g_raw;

static void dump(NSArray *pids) {
    CGSConnectionID cid = CGSMainConnectionID();
    NSArray *ws = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID));
    for (NSDictionary *d in ws) {
        NSNumber *pid = d[(id)kCGWindowOwnerPID];
        uint32_t wid = [d[(id)kCGWindowNumber] unsignedIntValue];
        if (![pids containsObject:pid] && pid.intValue != getpid()) continue;
        if ([d[(id)kCGWindowLayer] intValue] != 0) continue;
        CGAffineTransform t = {0};
        uint32_t tg[2] = {0, 0};
        int lv = -99;
        CGSGetWindowTransform(cid, wid, &t);
        CGSGetWindowTags(cid, wid, tg, 64);
        CGSGetWindowLevel(cid, wid, &lv);
        NSDictionary *b = d[(id)kCGWindowBounds];
        NSArray *sp = CFBridgingRelease(CGSCopySpacesForWindows(cid, 7, (__bridge CFArrayRef) @[ @(wid) ]));
        printf("  spaces %s\n", [[sp componentsJoinedByString:@","] UTF8String]);
        printf(
            "pid %d wid %u %-24.24s onscreen %d bounds %4.0f,%4.0f %4.0fx%4.0f  transform a %.3f d %.3f tx %.0f ty %.0f  tags %08x%08x level %d\n",
            pid.intValue, wid, [d[(id)kCGWindowOwnerName] UTF8String] ?: "?", [d[(id)kCGWindowIsOnscreen] intValue],
            [b[@"X"] doubleValue], [b[@"Y"] doubleValue], [b[@"Width"] doubleValue], [b[@"Height"] doubleValue], t.a,
            t.d, t.tx, t.ty, tg[1], tg[0], lv);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        NSMutableArray *pids = [NSMutableArray array];
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "-space"))
                g_opt_space = 1;
            else if (!strcmp(argv[i], "-title"))
                g_opt_title = 1;
            else if (!strcmp(argv[i], "-wrap"))
                g_opt_wrap = 1;
            else if (!strcmp(argv[i], "-proxy"))
                g_opt_proxy = 1;
            else
                [pids addObject:@(atoi(argv[i]))];
        }
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(200, 300, 400, 300)
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        w.title = @"mcprobe NSWindow";
        [w makeKeyAndOrderFront:nil];
        {
            CGSConnectionID cid = CGSMainConnectionID();
            CGRect r = CGRectMake(0, 0, 400, 300);
            CFTypeRef rg = NULL;
            CGSNewRegionWithRect(&r, &rg);
            CGSNewWindow(cid, 2, 700, 300, rg, &g_raw);
            /* as ppcx sets on a guest document window */
            uint32_t tg[2] = {0x00482001, 0x03000001};
            CGSSetWindowTags(cid, g_raw, tg, 64);
            CGContextRef cx = CGWindowContextCreate(cid, g_raw, NULL);
            if (cx) {
                CGContextSetRGBFillColor(cx, 0.2, 0.5, 0.9, 1);
                CGContextFillRect(cx, r);
                CGContextFlush(cx);
            }
            CGSOrderWindow(cid, g_raw, 1, 0);
            if (g_opt_space) {
                uint64_t asp = CGSGetActiveSpace(cid);
                CGSAddWindowsToSpaces(cid, (__bridge CFArrayRef) @[ @(g_raw) ], (__bridge CFArrayRef) @[ @(asp) ]);
                printf("raw window added to space %llu\n", asp);
            }
            /* a clear borderless NSWindow over the raw one (AppKit coordinates: bottom-left; raw at 700,300 top-left)
             */
            if (g_opt_proxy) {
                CGFloat sh = NSScreen.screens[0].frame.size.height;
                NSWindow *px = [[NSWindow alloc] initWithContentRect:NSMakeRect(700, sh - 300 - 300, 400, 300)
                                                           styleMask:NSWindowStyleMaskBorderless
                                                             backing:NSBackingStoreBuffered
                                                               defer:NO];
                px.opaque = NO;
                px.backgroundColor = NSColor.clearColor;
                px.hasShadow = NO;
                px.ignoresMouseEvents = YES;
                [px orderFront:nil];
                int e = CGSAddWindowToWindowOrderingGroup(cid, (uint32_t)px.windowNumber, g_raw, 1);
                printf("proxy %ld, raw %u into its group -> %d\n", (long)px.windowNumber, g_raw, e);
                CFBridgingRetain(px);
            }
            if (g_opt_wrap) {
                SEL sel = NSSelectorFromString(@"_initWithWindowNumber:");
                printf(
                    "NSWindow responds to _initWithWindowNumber: %d\n", (int)[NSWindow instancesRespondToSelector:sel]);
                if ([NSWindow instancesRespondToSelector:sel]) {
                    NSWindow *ww = ((id (*)(id, SEL, NSInteger))objc_msgSend)([NSWindow alloc], sel, (NSInteger)g_raw);
                    printf("wrapped: %p number %ld\n", (__bridge void *)ww, (long)ww.windowNumber);
                    if (ww) {
                        CFBridgingRetain(ww);
                        [ww orderFront:nil];
                    }
                    CGContextRef cx2 = CGWindowContextCreate(cid, g_raw, NULL);
                    printf("context after wrap %p\n", cx2);
                }
            }
            if (g_opt_title) printf("title -> %d\n", CGSSetWindowTitle(cid, g_raw, CFSTR("mcprobe raw")));
        }
        { /* (C) a borderless NSWindow drawn like ppcx draws its raw windows: through a window context on its number */
            NSWindow *bw = [[NSWindow alloc] initWithContentRect:NSMakeRect(1200, 300, 400, 300)
                                                       styleMask:NSWindowStyleMaskBorderless
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
            [bw orderFront:nil];
            CGSConnectionID cid = CGSMainConnectionID();
            uint32_t wid = (uint32_t)bw.windowNumber;
            CGContextRef cx = CGWindowContextCreate(cid, wid, NULL);
            if (cx) {
                CGContextSetRGBFillColor(cx, 0.9, 0.5, 0.2, 1);
                CGContextFillRect(cx, CGRectMake(0, 0, 400, 300));
                CGContextFlush(cx);
            }
            printf("borderless NSWindow %u, context %p\n", wid, cx);
            /* draw through a layer from another thread, then move it with CGSMoveWindow */
            NSView *v = bw.contentView;
            v.wantsLayer = YES;
            CALayer *ly = v.layer;
            dispatch_async(dispatch_get_global_queue(0, 0), ^{
              CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
              CGContextRef bc = CGBitmapContextCreate(
                  NULL, 400, 300, 8, 1600, cs, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
              CGContextSetRGBFillColor(bc, 0.1, 0.8, 0.3, 1);
              CGContextFillRect(bc, CGRectMake(0, 0, 400, 300));
              CGContextSetRGBFillColor(bc, 0.9, 0.1, 0.1, 1);
              CGContextFillRect(bc, CGRectMake(20, 20, 100, 60));
              CGImageRef im = CGBitmapContextCreateImage(bc);
              [CATransaction begin];
              ly.contents = (__bridge id)im;
              [CATransaction commit];
              [CATransaction flush];
              CGImageRelease(im);
              CGContextRelease(bc);
              CGColorSpaceRelease(cs);
              CGPoint p = CGPointMake(1250, 340);
              int e = CGSMoveWindow(CGSMainConnectionID(), wid, &p);
              printf("layer drawn off the main thread; CGSMoveWindow -> %d\n", e);
              fflush(stdout);
            });
            CFBridgingRetain(bw);
        }
        [app activateIgnoringOtherApps:YES];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
          printf("-- before\n");
          dump(pids);
          fflush(stdout);
          [[NSWorkspace sharedWorkspace]
              openApplicationAtURL:[NSURL fileURLWithPath:@"/System/Applications/Mission Control.app"]
                     configuration:[NSWorkspaceOpenConfiguration configuration]
                 completionHandler:nil];
          dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            printf("-- in Mission Control\n");
            dump(pids);
            fflush(stdout);
            [[NSWorkspace sharedWorkspace]
                openApplicationAtURL:[NSURL fileURLWithPath:@"/System/Applications/Mission Control.app"]
                       configuration:[NSWorkspaceOpenConfiguration configuration]
                   completionHandler:nil];
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(),
                ^{ [app terminate:nil]; });
          });
        });
        [app run];
    }
    return 0;
}
