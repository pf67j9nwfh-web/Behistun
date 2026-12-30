// probe.m - the eyes and hands of the end-to-end tests (tests/e2e): window lists, window and screen
// captures with picture statistics, filming a window over time, synthetic mouse and keyboard input,
// cursor state. Builds on macOS 27 (arm64) and on Mac OS X 10.6 (i386/x86_64, the reference Mac):
// no ARC, no literals, only APIs Snow Leopard has.
//   probe serve            one command per line on stdin, one reply line each (e2e.py uses this)
//   probe CMD ARGS...      one command
// Commands (coordinates are global points, top-left origin, as CGEvent uses):
//   windows PID            "wid x y w h layer onscreen alpha|name" per line, then "."
//   front                  pid of the frontmost app
//   top X Y                pid of the program whose window is on top at that point (before a click there)
//   shot WID PATH          the window (its own pixels, nothing over it) as PNG; "w h"
//   shotrect X Y W H PATH  the screen rectangle as PNG
//   stats WID              "w h luma black% white% colors hash" (picture statistics, see pstats)
//   statsrect X Y W H      the same for a screen rectangle
//   film WID SECS FPS DIR  capture the window (WID: or a screen rectangle X,Y,W,H) for SECS at up to FPS:
//   DIR/frames.tsv (t luma black% white%
//                          diff hash), DIR/fNNNN.png for every frame that changed a lot; replies a summary
//   move X Y / click X Y [N] / rclick X Y / down X Y / up X Y / dragto X Y (held) / drag X1 Y1 X2 Y2 [STEPS] [MS]
//   key CODE [FLAGS]       virtual key code; FLAGS: c=cmd s=shift o=option t=control
//   type TEXT              unicode text, one key event pair per character
//   scroll DY [DX]
//   cursor                 "visible hash w h" for the current system cursor (hash 0: no image)
//   pos                    mouse location
//   release                all modifier keys and the mouse button up
//   display                main display size in points
//   ocr WID|-  [X Y W H]   the text in the window (or "-": the screen rectangle): "l|w x y w h conf|text" per line
//                          in global points, then "."  (macOS 10.15+: Vision; Snow Leopard: "error")
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dlfcn.h>
#ifndef MAC_OS_X_VERSION_10_7
#define kCGWindowImageNominalResolution (1 << 4) /* (10.7's: Snow Leopard has only nominal resolution) */
#endif
#if defined(MAC_OS_X_VERSION_10_15) && MAC_OS_X_VERSION_MAX_ALLOWED >= MAC_OS_X_VERSION_10_15
#import <Vision/Vision.h>
#define HAVE_VISION 1
#endif

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, 0);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void out(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

// ---- pictures ----
typedef struct {
    int w, h;
    double luma, black, white;
    int colors;
    unsigned long long hash;
    unsigned char small[64 * 48];
} pstats_t;

static int savepng(CGImageRef img, const char *path) {
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)path, strlen(path), false);
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(u, CFSTR("public.png"), 1, 0);
    CFRelease(u);
    if (!d) return 0;
    CGImageDestinationAddImage(d, img, 0);
    int ok = CGImageDestinationFinalize(d);
    CFRelease(d);
    return ok;
}

// statistics on a 64x48 copy: mean luma (0-255), % near black (<16), % near white (>240), how many distinct
// colours among the 64x48 samples (quantized to 4 bits a channel: 1-2 for a flat picture), an 8x8 average hash
static void pstats(CGImageRef img, pstats_t *s) {
    memset(s, 0, sizeof *s);
    if (!img) return;
    s->w = (int)CGImageGetWidth(img);
    s->h = (int)CGImageGetHeight(img);

    enum { W = 64, H = 48 };

    unsigned char px[W * H * 4];
    memset(px, 0, sizeof px);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(px, W, H, 8, W * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    CGContextSetInterpolationQuality(c, kCGInterpolationLow);
    CGContextDrawImage(c, CGRectMake(0, 0, W, H), img);
    CGContextRelease(c);
    static unsigned char seen[4096];
    memset(seen, 0, sizeof seen);
    double sum = 0;
    int nb = 0, nw = 0, ncol = 0;
    for (int i = 0; i < W * H; i++) {
        unsigned char *p = px + i * 4;
        int y = (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000;
        s->small[i] = (unsigned char)y;
        sum += y;
        if (y < 16) nb++;
        if (y > 240) nw++;
        int q = ((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4);
        if (!seen[q]) {
            seen[q] = 1;
            ncol++;
        }
    }
    s->luma = sum / (W * H);
    s->black = 100.0 * nb / (W * H);
    s->white = 100.0 * nw / (W * H);
    s->colors = ncol;
    double cell[64];
    memset(cell, 0, sizeof cell);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) cell[(y * 8 / H) * 8 + x * 8 / W] += s->small[y * W + x];
    double m = 0;
    for (int i = 0; i < 64; i++) m += cell[i];
    m /= 64;
    for (int i = 0; i < 64; i++)
        if (cell[i] > m) s->hash |= 1ULL << i;
}

static double pdiff(const pstats_t *a, const pstats_t *b) {  // mean absolute luma difference of the 64x48 copies
    double d = 0;
    for (int i = 0; i < 64 * 48; i++) d += abs((int)a->small[i] - (int)b->small[i]);
    return d / (64 * 48);
}

// (the macOS 15+ SDK marks CGWindowListCreateImage unavailable; CoreGraphics still has it: look it up)
typedef CGImageRef (*grab_fn)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);

static CGImageRef wlimage(CGRect r, CGWindowListOption o, CGWindowID w, CGWindowImageOption io) {
    static grab_fn fn;
    if (!fn) fn = (grab_fn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    return fn ? fn(r, o, w, io) : 0;
}

static CGImageRef grabwin(CGWindowID wid) {
    return wlimage(CGRectNull, kCGWindowListOptionIncludingWindow, wid,
        kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
}

// ---- input ----
static CGPoint cur(void) {
    CGEventRef e = CGEventCreate(0);
    CGPoint p = CGEventGetLocation(e);
    CFRelease(e);
    return p;
}

static void mouse(CGEventType t, CGPoint p, CGMouseButton b, int clicks) {
    CGEventRef e = CGEventCreateMouseEvent(0, t, p, b);
    if (clicks > 1) CGEventSetIntegerValueField(e, kCGMouseEventClickState, clicks);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static CGEventFlags flagsOf(const char *f) {
    CGEventFlags fl = 0;
    for (; f && *f; f++) switch (*f) {
        case 'c': fl |= kCGEventFlagMaskCommand; break;
        case 's': fl |= kCGEventFlagMaskShift; break;
        case 'o': fl |= kCGEventFlagMaskAlternate; break;
        case 't': fl |= kCGEventFlagMaskControl; break;
        }
    return fl;
}

// modifier keys go down and up as real keys (a game reads the key map, and a flag alone leaves nothing to
// release), in the order a person presses them
static const struct {
    char f;
    int code;
    CGEventFlags mask;
} kMods[] = {{'c', 55, kCGEventFlagMaskCommand}, {'s', 56, kCGEventFlagMaskShift}, {'o', 58, kCGEventFlagMaskAlternate},
    {'t', 59, kCGEventFlagMaskControl}};

static void post_key(int code, int down, CGEventFlags fl) {
    CGEventRef e = CGEventCreateKeyboardEvent(0, (CGKeyCode)code, down ? true : false);
    /* a modifier key is a flags-changed event, as the keyboard sends it (as a key down / up, Shift stayed down
       in a PowerPC app's text field: everything typed after Cmd-Shift-G came out shifted) */
    if (code >= 54 && code <= 63) CGEventSetType(e, kCGEventFlagsChanged);
    CGEventSetFlags(e, fl);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void key(int code, CGEventFlags fl) {
    CGEventFlags held = 0;
    int i;
    for (i = 0; i < 4; i++)
        if (fl & kMods[i].mask) {
            held |= kMods[i].mask;
            post_key(kMods[i].code, 1, held);
            usleep(15000);
        }
    post_key(code, 1, held);
    usleep(30000);
    post_key(code, 0, held);
    usleep(15000);
    for (i = 3; i >= 0; i--)
        if (fl & kMods[i].mask) {
            held &= ~kMods[i].mask;
            post_key(kMods[i].code, 0, held);
            usleep(10000);
        }
}

static void release_all(void) { /* every modifier key up (a test that stopped half way must not leave Command held) */
    int codes[] = {54, 55, 56, 57, 58, 59, 60, 61, 62, 63}, i;
    for (i = 0; i < 10; i++) post_key(codes[i], 0, 0);
    mouse(kCGEventLeftMouseUp, cur(), kCGMouseButtonLeft, 1);
}

// ---- commands ----
static void cmd(int argc, char **argv) {
    if (argc < 1) {
        out("error no command\n");
        return;
    }
    const char *op = argv[0];
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    if (!strcmp(op, "windows") && argc >= 2) {
        int pid = atoi(argv[1]);
        CFArrayRef a = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
        for (CFIndex i = 0; a && i < CFArrayGetCount(a); i++) {
            NSDictionary *d = (NSDictionary *)CFArrayGetValueAtIndex(a, i);
            if ([[d objectForKey:(id)kCGWindowOwnerPID] intValue] != pid) continue;
            CGRect r;
            CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)[d objectForKey:(id)kCGWindowBounds], &r);
            NSString *n = [d objectForKey:(id)kCGWindowName];
            out("%u %d %d %d %d %d %d %.2f|%s\n", [[d objectForKey:(id)kCGWindowNumber] unsignedIntValue],
                (int)r.origin.x, (int)r.origin.y, (int)r.size.width, (int)r.size.height,
                [[d objectForKey:(id)kCGWindowLayer] intValue], [[d objectForKey:(id)kCGWindowIsOnscreen] intValue],
                [[d objectForKey:(id)kCGWindowAlpha] doubleValue],
                n ? [[n stringByReplacingOccurrencesOfString:@"\n" withString:@" "] UTF8String] : "");
        }
        if (a) CFRelease(a);
        out(".\n");
    } else if (!strcmp(op, "top") && argc >= 3) {
        CGPoint pt = CGPointMake(atof(argv[1]), atof(argv[2]));
        int pid = 0;
        CFArrayRef l = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        for (CFIndex i = 0; l && i < CFArrayGetCount(l) && !pid; i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(l, i);
            CGRect r;
            double al = 1;
            if (!CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(d, kCGWindowBounds), &r) ||
                !CGRectContainsPoint(r, pt))
                continue;
            if (CFDictionaryGetValue(d, kCGWindowAlpha))
                CFNumberGetValue(CFDictionaryGetValue(d, kCGWindowAlpha), kCFNumberDoubleType, &al);
            // (the Dock's own is as large as the screen, and lets clicks through; the pointer is one, too)
            int ly = 0;
            CFNumberGetValue(CFDictionaryGetValue(d, kCGWindowLayer), kCFNumberIntType, &ly);
            if (al > 0 && ly != kCGDockWindowLevel && ly < 1000)
                CFNumberGetValue(CFDictionaryGetValue(d, kCGWindowOwnerPID), kCFNumberIntType, &pid);
        }
        if (l) CFRelease(l);
        out("%d\n", pid);
    } else if (!strcmp(op, "front")) {
        NSDictionary *d = [[NSWorkspace sharedWorkspace] activeApplication];
        out("%d\n", [[d objectForKey:@"NSApplicationProcessIdentifier"] intValue]);
    } else if (!strcmp(op, "shot") && argc >= 3) {
        CGImageRef img = grabwin((CGWindowID)strtoul(argv[1], 0, 10));
        if (!img) {
            out("error no image\n");
            goto done;
        }
        savepng(img, argv[2]);
        out("%d %d\n", (int)CGImageGetWidth(img), (int)CGImageGetHeight(img));
        CGImageRelease(img);
    } else if (!strcmp(op, "shotrect") && argc >= 6) {
        CGImageRef img = wlimage(CGRectMake(atof(argv[1]), atof(argv[2]), atof(argv[3]), atof(argv[4])),
            kCGWindowListOptionOnScreenOnly, kCGNullWindowID, kCGWindowImageNominalResolution);
        if (!img) {
            out("error no image\n");
            goto done;
        }
        savepng(img, argv[5]);
        out("%d %d\n", (int)CGImageGetWidth(img), (int)CGImageGetHeight(img));
        CGImageRelease(img);
    } else if (!strcmp(op, "stats") && argc >= 2) {
        CGImageRef img = grabwin((CGWindowID)strtoul(argv[1], 0, 10));
        pstats_t s;
        pstats(img, &s);
        if (img) CGImageRelease(img);
        out("%d %d %.1f %.1f %.1f %d %016llx\n", s.w, s.h, s.luma, s.black, s.white, s.colors, s.hash);
    } else if (!strcmp(op, "statsrect") && argc >= 5) {  // a screen rectangle's statistics
        CGImageRef img = wlimage(CGRectMake(atof(argv[1]), atof(argv[2]), atof(argv[3]), atof(argv[4])),
            kCGWindowListOptionOnScreenOnly, kCGNullWindowID, kCGWindowImageNominalResolution);
        pstats_t s;
        pstats(img, &s);
        if (img) CGImageRelease(img);
        out("%d %d %.1f %.1f %.1f %d %016llx\n", s.w, s.h, s.luma, s.black, s.white, s.colors, s.hash);
    } else if (!strcmp(op, "film") && argc >= 5) {
        CGWindowID wid = (CGWindowID)strtoul(argv[1], 0, 10);
        // or a screen rectangle
        double rx, ry, rw, rh;
        int isrect = sscanf(argv[1], "%lf,%lf,%lf,%lf", &rx, &ry, &rw, &rh) == 4;
        double secs = atof(argv[2]), fps = atof(argv[3]);
        const char *dir = argv[4];
        mkdir(dir, 0755);
        char p[1024];
        snprintf(p, sizeof p, "%s/frames.tsv", dir);
        FILE *f = fopen(p, "w");
        if (!f) {
            out("error %s\n", p);
            goto done;
        }
        fprintf(f, "t\tluma\tblack\twhite\tcolors\tdiff\thash\n");
        pstats_t prev, s, keyf;
        int have = 0, n = 0, changed = 0, saved = 0, blackf = 0, missing = 0;
        double t0 = now(), last = 0, maxdiff = 0, longest_still = 0, still_since = 0, grab_ms = 0;
        while (now() - t0 < secs) {
            double t = now() - t0;
            NSAutoreleasePool *ip = [[NSAutoreleasePool alloc] init];
            double g0 = now();
            CGImageRef img = isrect ? wlimage(CGRectMake(rx, ry, rw, rh), kCGWindowListOptionOnScreenOnly,
                                          kCGNullWindowID, kCGWindowImageNominalResolution)
                                    : grabwin(wid);
            grab_ms += (now() - g0) * 1000;
            if (!img) {
                missing++;
                [ip release];
                usleep(100000);
                continue;
            }
            pstats(img, &s);
            n++;
            double d = have ? pdiff(&prev, &s) : 0;
            if (d > maxdiff) maxdiff = d;
            if (s.black > 95) blackf++;
            if (!have || d > 1.0) {
                changed++;
                if (t - still_since > longest_still && have) longest_still = t - still_since;
                still_since = t;
            }
            // a frame worth keeping: the first, and any that differs a lot from the last kept one
            if ((!have || pdiff(&keyf, &s) > 12.0) && saved < 400) {
                snprintf(p, sizeof p, "%s/f%04d.png", dir, saved++);
                savepng(img, p);
                keyf = s;
            }
            fprintf(f, "%.3f\t%.1f\t%.1f\t%.1f\t%d\t%.2f\t%016llx\n", t, s.luma, s.black, s.white, s.colors, d, s.hash);
            prev = s;
            have = 1;
            CGImageRelease(img);
            [ip release];
            double next = last + 1.0 / fps;
            last = now() - t0;
            if (next > last) usleep((useconds_t)((next - last) * 1e6));
            last = now() - t0;
        }
        if (now() - t0 - still_since > longest_still) longest_still = now() - t0 - still_since;
        fclose(f);
        out("frames %d changed %d saved %d black %d missing %d maxdiff %.1f longest_still %.2f grab_ms %.1f\n", n,
            changed, saved, blackf, missing, maxdiff, longest_still, n ? grab_ms / n : 0);
    } else if (!strcmp(op, "move") && argc >= 3) {
        mouse(kCGEventMouseMoved, CGPointMake(atof(argv[1]), atof(argv[2])), kCGMouseButtonLeft, 1);
        out("ok\n");
    } else if (!strcmp(op, "click") && argc >= 3) {
        CGPoint pt = CGPointMake(atof(argv[1]), atof(argv[2]));
        int nclk = argc > 3 ? atoi(argv[3]) : 1;
        mouse(kCGEventMouseMoved, pt, kCGMouseButtonLeft, 1);
        usleep(30000);
        for (int i = 1; i <= nclk; i++) {
            mouse(kCGEventLeftMouseDown, pt, kCGMouseButtonLeft, i);
            usleep(40000);
            mouse(kCGEventLeftMouseUp, pt, kCGMouseButtonLeft, i);
            usleep(60000);
        }
        out("ok\n");
    } else if (!strcmp(op, "rclick") && argc >= 3) {
        CGPoint pt = CGPointMake(atof(argv[1]), atof(argv[2]));
        mouse(kCGEventRightMouseDown, pt, kCGMouseButtonRight, 1);
        usleep(50000);
        mouse(kCGEventRightMouseUp, pt, kCGMouseButtonRight, 1);
        out("ok\n");
    } else if (!strcmp(op, "down") && argc >= 3) {
        mouse(kCGEventLeftMouseDown, CGPointMake(atof(argv[1]), atof(argv[2])), kCGMouseButtonLeft, 1);
        out("ok\n");
    } else if (!strcmp(op, "up") && argc >= 3) {
        mouse(kCGEventLeftMouseUp, CGPointMake(atof(argv[1]), atof(argv[2])), kCGMouseButtonLeft, 1);
        out("ok\n");
    } else if (!strcmp(op, "dragto") && argc >= 3) {  // the button held (after down): the pointer moves there
        mouse(kCGEventLeftMouseDragged, CGPointMake(atof(argv[1]), atof(argv[2])), kCGMouseButtonLeft, 1);
        out("ok\n");
    } else if (!strcmp(op, "drag") && argc >= 5) {
        CGPoint a = CGPointMake(atof(argv[1]), atof(argv[2])), b = CGPointMake(atof(argv[3]), atof(argv[4]));
        int steps = argc > 5 ? atoi(argv[5]) : 20;
        int ms = argc > 6 ? atoi(argv[6]) : 15;
        mouse(kCGEventMouseMoved, a, kCGMouseButtonLeft, 1);
        usleep(30000);
        mouse(kCGEventLeftMouseDown, a, kCGMouseButtonLeft, 1);
        usleep((argc > 7 ? atoi(argv[7]) : 60) * 1000);
        for (int i = 1; i <= steps; i++) {
            CGPoint q = CGPointMake(a.x + (b.x - a.x) * i / steps, a.y + (b.y - a.y) * i / steps);
            mouse(kCGEventLeftMouseDragged, q, kCGMouseButtonLeft, 1);
            usleep(ms * 1000);
        }
        mouse(kCGEventLeftMouseUp, b, kCGMouseButtonLeft, 1);
        out("ok\n");
    } else if (!strcmp(op, "key") && argc >= 2) {
        key(atoi(argv[1]), flagsOf(argc > 2 ? argv[2] : ""));
        out("ok\n");
    } else if (!strcmp(op, "type") && argc >= 2) {
        /* each character as the US keyboard types it: its key code (and Shift), with the character set too - a
           PowerPC app reads the key code (with code 0 for every character, everything typed came out as "a") */
        static const char *lo = "asdfhgzxcv\001bqweryt123465=97-80]ou[ip\001lj'k;\\,/nm.\001 `";
        static const char *hi = "ASDFHGZXCV\001BQWERYT!@#$^%+(&_*)}OU{IP\001LJ\"K:|<?NM>\001 ~";
        NSMutableString *s = [NSMutableString stringWithUTF8String:argv[1]];
        for (int i = 2; i < argc; i++) [s appendFormat:@" %s", argv[i]];
        for (NSUInteger i = 0; i < [s length]; i++) {
            UniChar ch = [s characterAtIndex:i];
            int code = -1, shift = 0, k;
            if (ch == '\n' || ch == '\r')
                code = 36;
            else if (ch == '\t')
                code = 48;
            else if (ch < 128)
                for (k = 0; k < 51 && code < 0; k++) {
                    if (lo[k] == ch)
                        code = k;
                    else if (hi[k] == ch) {
                        code = k;
                        shift = 1;
                    }
                }
            if (shift) post_key(56, 1, kCGEventFlagMaskShift);
            CGEventRef d = CGEventCreateKeyboardEvent(0, (CGKeyCode)(code >= 0 ? code : 0), true),
                       u = CGEventCreateKeyboardEvent(0, (CGKeyCode)(code >= 0 ? code : 0), false);
            CGEventKeyboardSetUnicodeString(d, 1, &ch);
            CGEventKeyboardSetUnicodeString(u, 1, &ch);
            /* (the flags always set: a long-running probe's events otherwise took the modifiers its earlier ones
               left in its event source - everything came out shifted) */
            CGEventSetFlags(d, shift ? kCGEventFlagMaskShift : 0);
            CGEventSetFlags(u, shift ? kCGEventFlagMaskShift : 0);
            CGEventPost(kCGHIDEventTap, d);
            usleep(15000);
            CGEventPost(kCGHIDEventTap, u);
            usleep(25000);
            CFRelease(d);
            CFRelease(u);
            if (shift) post_key(56, 0, 0);
        }
        out("ok\n");
    } else if (!strcmp(op, "scroll") && argc >= 2) {
        CGEventRef e = CGEventCreateScrollWheelEvent(
            0, kCGScrollEventUnitLine, 2, (int32_t)atoi(argv[1]), (int32_t)(argc > 2 ? atoi(argv[2]) : 0));
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        out("ok\n");
    } else if (!strcmp(op, "cursor")) {
        NSCursor *c =
            [NSCursor respondsToSelector:@selector(currentSystemCursor)] ? [NSCursor currentSystemCursor] : nil;
        NSImage *im = [c image];
        unsigned long long h = 0;
        int w = 0, hh = 0;
        CGImageRef ci = im ? [im CGImageForProposedRect:0 context:nil hints:nil] : 0;
        if (ci) {
            pstats_t s;
            pstats(ci, &s);
            w = s.w;
            hh = s.h;

            // a transparent cursor draws nothing: count the opaque samples instead of trusting the hash
            enum { W = 32, H = 32 };

            unsigned char px[W * H * 4];
            memset(px, 0, sizeof px);
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CGContextRef cx =
                CGBitmapContextCreate(px, W, H, 8, W * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
            CGColorSpaceRelease(cs);
            CGContextDrawImage(cx, CGRectMake(0, 0, W, H), ci);
            CGContextRelease(cx);
            int opaque = 0;
            for (int i = 0; i < W * H; i++)
                if (px[i * 4 + 3] > 32) opaque++;
            h = opaque ? (s.hash ? s.hash : 1) : 0;
        }
        out("%d %016llx %d %d\n", (int)CGCursorIsVisible(), h, w, hh);
    } else if (!strcmp(op, "ocr") && argc >= 2) {
#ifdef HAVE_VISION
        CGRect area;
        CGImageRef img;
        if (strcmp(argv[1], "-")) {
            CGWindowID wid = (CGWindowID)strtoul(argv[1], 0, 10);
            area = CGRectNull;
            CFArrayRef a = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, wid);
            if (a && CFArrayGetCount(a))
                CGRectMakeWithDictionaryRepresentation(
                    (CFDictionaryRef)[(NSDictionary *)CFArrayGetValueAtIndex(a, 0) objectForKey:(id)kCGWindowBounds],
                    &area);
            if (a) CFRelease(a);
            img = grabwin(wid);
            if (argc >= 6) {  // a part of the window (window-relative points)
                CGRect sub = CGRectMake(atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5]));
                double sc = img ? CGImageGetWidth(img) / area.size.width : 1;
                CGImageRef c2 = img ? CGImageCreateWithImageInRect(img, CGRectMake(sub.origin.x * sc, sub.origin.y * sc,
                                                                            sub.size.width * sc, sub.size.height * sc))
                                    : 0;
                if (img) CGImageRelease(img);
                img = c2;
                area = CGRectMake(
                    area.origin.x + sub.origin.x, area.origin.y + sub.origin.y, sub.size.width, sub.size.height);
            }
        } else {
            area = CGRectMake(atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5]));
            img = wlimage(area, kCGWindowListOptionOnScreenOnly, kCGNullWindowID, 0);
        }
        if (!img) {
            out("error no image\n");
            goto done;
        }
        // the VM has no neural engine: only the "fast" recognizer runs, and it wants big letters - draw the
        // picture at 3x its size in points first
        size_t W = (size_t)(area.size.width * 3), H = (size_t)(area.size.height * 3);
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef cx = CGBitmapContextCreate(0, W, H, 8, W * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
        CGColorSpaceRelease(cs);
        CGContextSetRGBFillColor(cx, 1, 1, 1, 1);
        CGContextFillRect(cx, CGRectMake(0, 0, W, H));
        CGContextSetInterpolationQuality(cx, kCGInterpolationHigh);
        CGContextDrawImage(cx, CGRectMake(0, 0, W, H), img);
        CGImageRef big = CGBitmapContextCreateImage(cx);
        CGContextRelease(cx);
        VNRecognizeTextRequest *rq = [[[VNRecognizeTextRequest alloc] init] autorelease];
        rq.recognitionLevel = VNRequestTextRecognitionLevelFast;
        rq.usesLanguageCorrection = NO;
        VNImageRequestHandler *h =
            [[[VNImageRequestHandler alloc] initWithCGImage:big options:[NSDictionary dictionary]] autorelease];
        NSError *err = nil;
        if (![h performRequests:[NSArray arrayWithObject:rq] error:&err])
            out("error ocr %s\n", [[err description] UTF8String]);
        // one line per word ("w") and per recognized line ("l"), so that "File" can be found inside "Finder File Edit"
        for (VNRecognizedTextObservation *o in rq.results) {
            VNRecognizedText *t = [[o topCandidates:1] firstObject];
            if (!t) continue;
            NSString *str = t.string;
            CGRect b = o.boundingBox;  // normalized, bottom-left origin
            out("l %d %d %d %d %.2f|%s\n", (int)(area.origin.x + b.origin.x * area.size.width),
                (int)(area.origin.y + (1 - b.origin.y - b.size.height) * area.size.height),
                (int)(b.size.width * area.size.width), (int)(b.size.height * area.size.height), t.confidence,
                [str UTF8String]);
            NSUInteger i = 0, n = [str length];
            while (i < n) {
                while (i < n && [str characterAtIndex:i] == ' ') i++;
                NSUInteger j = i;
                while (j < n && [str characterAtIndex:j] != ' ') j++;
                if (j > i) {
                    VNRectangleObservation *r = [t boundingBoxForRange:NSMakeRange(i, j - i) error:nil];
                    if (r) {
                        CGRect w = r.boundingBox;
                        out("w %d %d %d %d %.2f|%s\n", (int)(area.origin.x + w.origin.x * area.size.width),
                            (int)(area.origin.y + (1 - w.origin.y - w.size.height) * area.size.height),
                            (int)(w.size.width * area.size.width), (int)(w.size.height * area.size.height),
                            t.confidence, [[str substringWithRange:NSMakeRange(i, j - i)] UTF8String]);
                    }
                }
                i = j;
            }
        }
        CGImageRelease(big);
        CGImageRelease(img);
        out(".\n");
#else
        out("error no ocr here\n");
#endif
    } else if (!strcmp(op, "display")) {
        CGRect b = CGDisplayBounds(CGMainDisplayID());
        out("%d %d\n", (int)b.size.width, (int)b.size.height);
    } else if (!strcmp(op, "release")) {
        release_all();
        out("ok\n");
    } else if (!strcmp(op, "pos")) {
        CGPoint p = cur();
        out("%d %d\n", (int)p.x, (int)p.y);
    } else
        out("error unknown %s\n", op);
done:
    [pool release];
}

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];  // (NSCursor and NSWorkspace want the app object)
    if (argc > 1 && strcmp(argv[1], "serve")) {
        cmd(argc - 1, argv + 1);
        [pool release];
        return 0;
    }
    char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        // split on tabs, so that a path or text may hold spaces (e2e.py sends tab-separated arguments)
        char *av[64];
        int ac = 0;
        char *s = line, *t;
        while (ac < 63 && (t = strsep(&s, "\t"))) av[ac++] = t;
        cmd(ac, av);
    }
    [pool release];
    return 0;
}
