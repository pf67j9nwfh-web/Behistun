// hostui - this Mac's windows, input events, screen and pasteboard for the test tools.
// The tests (tests/behave.py and friends) run under rpython, Snow Leopard's PowerPC Python under
// ppcx, whose Quartz sees the PowerPC side's windows rather than this Mac's. tests/hostq.py starts
// `hostui serve` once and talks to it over a pipe: one command line in, one reply line out.
//
//   windows on|all          JSON list of CGWindowListCopyWindowInfo dictionaries
//   mouse TYPE X Y [CLICKS] post a mouse event (CGEventType number)
//   key CODE 0|1 FLAGS      post a key up (0) / down (1) with these modifier flags
//   scroll LINES            post a scroll wheel event (lines; negative = down)
//   grab X Y W H            "BYTESPERROW WIDTH HEIGHT LENGTH" then LENGTH bytes of the screen image
//   display                 "WIDTH HEIGHT" of the main display in points
//   pos                     "X Y" of the mouse
//   flags                   the HID system's modifier flags
//   pbget / pbclear         the general pasteboard's string (JSON) / clear it
//   bundleid PID            the bundle id of a running app ("" if none)
//
// Build: clang -arch arm64 -O2 -fobjc-arc -framework AppKit -framework CoreGraphics -o hostui hostui.m
// (tests/hostq.py builds it into ~/Library/Caches/Behistun/hostui when it is missing or older.)
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

static void reply(NSString *s) {
    fputs(s.UTF8String, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static NSString *json(id obj) {
    NSData *d = [NSJSONSerialization dataWithJSONObject:obj options:0 error:NULL];
    return d ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] : @"null";
}

static void windows(BOOL all) {
    CFArrayRef wl =
        CGWindowListCopyWindowInfo(all ? kCGWindowListOptionAll : kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    NSMutableArray *out = [NSMutableArray array];
    for (NSDictionary *w in (__bridge NSArray *)wl) {
        NSMutableDictionary *m = [NSMutableDictionary dictionary];
        [w enumerateKeysAndObjectsUsingBlock:^(id k, id v, BOOL *stop) {
          if ([NSJSONSerialization isValidJSONObject:@[ v ]]) m[k] = v;
        }];
        [out addObject:m];
    }
    if (wl) CFRelease(wl);
    reply(json(out));
}

static void grab(double x, double y, double w, double h) {
    // (the SDK marks CGWindowListCreateImage unavailable; CoreGraphics still has it: look it up)
    typedef CGImageRef (*grab_fn)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);
    static grab_fn fn;
    if (!fn) fn = (grab_fn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    CGImageRef img =
        fn ? fn(CGRectMake(x, y, w, h), kCGWindowListOptionOnScreenOnly, kCGNullWindowID, kCGWindowImageDefault) : NULL;
    if (!img) {
        reply(@"0 0 0 0");
        return;
    }
    CFDataRef d = CGDataProviderCopyData(CGImageGetDataProvider(img));
    size_t n = d ? CFDataGetLength(d) : 0;
    printf("%zu %zu %zu %zu\n", CGImageGetBytesPerRow(img), CGImageGetWidth(img), CGImageGetHeight(img), n);
    if (n) fwrite(CFDataGetBytePtr(d), 1, n, stdout);
    fflush(stdout);
    if (d) CFRelease(d);
    CGImageRelease(img);
}

// Carries out one line of input and prints one line for it.
static void command(char *line) {
    char op[32] = "";
    double a = 0, b = 0, c = 0, e = 0;
    sscanf(line, "%31s", op);
    const char *args = line + strlen(op);
    if (!strcmp(op, "windows")) {
        windows(strstr(args, "all") != NULL);
    } else if (!strcmp(op, "mouse")) {
        int n = sscanf(args, "%lf %lf %lf %lf", &a, &b, &c, &e);
        CGEventRef ev = CGEventCreateMouseEvent(NULL, (CGEventType)a, CGPointMake(b, c), kCGMouseButtonLeft);
        if (n > 3 && e > 1) CGEventSetIntegerValueField(ev, kCGMouseEventClickState, (int64_t)e);
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        reply(@"ok");
    } else if (!strcmp(op, "key")) {
        sscanf(args, "%lf %lf %lf", &a, &b, &c);
        CGEventRef ev = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)a, b != 0);
        CGEventSetFlags(ev, (CGEventFlags)(uint64_t)c);
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        reply(@"ok");
    } else if (!strcmp(op, "scroll")) {
        sscanf(args, "%lf", &a);
        CGEventRef ev = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 1, (int32_t)a);
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        reply(@"ok");
    } else if (!strcmp(op, "grab")) {
        sscanf(args, "%lf %lf %lf %lf", &a, &b, &c, &e);
        grab(a, b, c, e);
    } else if (!strcmp(op, "display")) {
        CGRect r = CGDisplayBounds(CGMainDisplayID());
        reply([NSString stringWithFormat:@"%.0f %.0f", r.size.width, r.size.height]);
    } else if (!strcmp(op, "pos")) {
        CGEventRef ev = CGEventCreate(NULL);
        CGPoint p = CGEventGetLocation(ev);
        CFRelease(ev);
        reply([NSString stringWithFormat:@"%.1f %.1f", p.x, p.y]);
    } else if (!strcmp(op, "flags")) {
        reply([NSString
            stringWithFormat:@"%llu", (unsigned long long)CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState)]);
    } else if (!strcmp(op, "pbget")) {
        NSString *s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
        reply(s ? json(@[ s ]) : @"[null]");
    } else if (!strcmp(op, "pbclear")) {
        [[NSPasteboard generalPasteboard] clearContents];
        reply(@"ok");
    } else if (!strcmp(op, "bundleid")) {
        sscanf(args, "%lf", &a);
        NSRunningApplication *ra = [NSRunningApplication runningApplicationWithProcessIdentifier:(pid_t)a];
        reply(ra.bundleIdentifier ?: @"");
    } else {
        reply([NSString stringWithFormat:@"error unknown command %s", op]);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc > 1 && strcmp(argv[1], "serve")) {  // one command from the arguments
            char line[1024] = "";
            for (int i = 1; i < argc; i++) {
                strlcat(line, argv[i], sizeof line);
                strlcat(line, " ", sizeof line);
            }
            command(line);
            return 0;
        }
        char line[1024];
        while (fgets(line, sizeof line, stdin)) {
            @autoreleasepool {
                line[strcspn(line, "\n")] = 0;
                if (*line) command(line);
            }
        }
    }
    return 0;
}
