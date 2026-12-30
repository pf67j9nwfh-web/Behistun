// BehistunSaverShim - a native (arm64) screen saver that runs a PowerPC screen saver through Behistun.
//
// tools/install_saver.py copies this bundle for each PowerPC saver: the original goes into
// Contents/Resources/Original.saver, Info.plist gets BehistunRoot, and the class name placeholder
// below is replaced by a unique one (several shims can then load into one process, as System
// Preferences does). When the screen saver runs, the shim starts
//     ROOT/behistun "ROOT/savers/Behistun Saver Host.app" Original.saver X Y W H LEVEL
// which shows the original saver over this view's screen area; it is stopped (its whole process
// group) when the screen saver stops. The small preview in System Preferences shows a label.
//
// build: src/savers/build_shim.sh (Command Line Tools)
#import <ScreenSaver/ScreenSaver.h>
#import <QuartzCore/QuartzCore.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>

/* frame relay (macOS 14+): the host's pixels in a shared file (ppcx cgs_win.h) */
typedef struct {
    uint32_t magic, width, height, rowbytes, seq, opaque, scale, pad[9];
} RSFrameHeader;

#define RS_FRAME_MAGIC 0x52534652u

#define SHIM_CLASS BehistunSaverShim_000000000000 /* 12-digit placeholder, replaced per install */

@interface SHIM_CLASS : ScreenSaverView
@property pid_t host;
@property(copy) NSString *saverName;
@property(copy) NSString *token; /* sandboxed: this view's request to the saver agent */
@property(copy) NSString *framePath; /* frame relay: the file the host's pixels come through */
@property int frameFD;
@property void *frameMap;
@property size_t frameLen;
@property uint32_t frameSeq;
@property CGImageRef frameImage;
@property(strong) NSWindow *optionsSheet; /* "the options are in a window of their own" */
@property(copy) NSString *optionsToken;
@property(strong) NSTimer *frameTimer; /* polls the relay: the engine does not always animate the view */
@end

@implementation SHIM_CLASS

- (NSBundle *)myBundle {
    return [NSBundle bundleForClass:[self class]];
}

// the host's legacyScreenSaver reports isPreview YES for the full-screen view too: a preview is
// the small one in System Preferences.
- (BOOL)isSmallPreview {
    return self.isPreview && (self.bounds.size.width < 600 || self.bounds.size.height < 400);
}

- (instancetype)initWithFrame:(NSRect)frame isPreview:(BOOL)isPreview {
    if ((self = [super initWithFrame:frame isPreview:isPreview])) {
        self.animationTimeInterval = 1.0;
        self.wantsLayer = [self useRelay];
        NSString *orig = [[self myBundle] pathForResource:@"Original" ofType:@"saver"];
        NSBundle *ob = orig ? [NSBundle bundleWithPath:orig] : nil;
        self.saverName = [ob objectForInfoDictionaryKey:@"CFBundleName"]
                             ?: [[[self myBundle] bundlePath].lastPathComponent stringByDeletingPathExtension];
    }
    return self;
}

// Starts the host where this view is, once. From macOS's sandboxed process it asks the agent to do that.
- (void)startHost {
    // the small preview runs the saver too when its pixels can be relayed (it shows only a label otherwise)
    if (self.host != 0 || ([self isSmallPreview] && ![self useRelay])) return;
    if (self.bounds.size.width < 16 || self.bounds.size.height < 16) return;  // not laid out yet
    NSBundle *me = [self myBundle];
    NSString *root = [me objectForInfoDictionaryKey:@"BehistunRoot"];
    NSString *orig = [me pathForResource:@"Original" ofType:@"saver"];
    NSString *hostApp = [root stringByAppendingPathComponent:@"savers/Behistun Saver Host.app"];
    if (!root || !orig) return;
    // this view's area in global (bottom-left origin) coordinates
    NSRect r = [self.window convertRectToScreen:[self convertRect:self.bounds toView:nil]];
    // the runner is "behistun" (it was "rosetta" in early builds; a link of that name may remain)
    NSString *runner = [root stringByAppendingPathComponent:@"behistun"];
    if (![[NSFileManager defaultManager] isExecutableFileAtPath:runner])
        runner = [root stringByAppendingPathComponent:@"rosetta"];
    NSArray *args = @[
        runner, hostApp, orig, [NSString stringWithFormat:@"%g", r.origin.x],
        [NSString stringWithFormat:@"%g", r.origin.y], [NSString stringWithFormat:@"%g", r.size.width],
        [NSString stringWithFormat:@"%g", r.size.height], [NSString stringWithFormat:@"%ld", (long)self.window.level]
    ];
    if (getenv("APP_SANDBOX_CONTAINER_ID")) {
        // macOS runs third-party savers in a sandboxed process (legacyScreenSaver): a program
        // started from here would be sandboxed too and could not run the translator. Ask the
        // Behistun saver agent (ROOT/savers/behistun-saveragent, a launch agent) to start the host; the
        // arguments travel in the notification's object, separated by U+001F.
        self.token = [NSString stringWithFormat:@"%d-%p", getpid(), (void *)self];
        NSMutableArray *a = [NSMutableArray arrayWithObject:self.token];
        [a addObjectsFromArray:args];
        // macOS 14 and later show the screen saver from loginwindow, above every other window
        // and space: the host's window cannot be seen. The host then sends its pixels through a
        // file in this bundle (which this sandboxed process may read) and this view draws them.
        if ([self useRelay]) {
            self.framePath =
                [[me resourcePath] stringByAppendingPathComponent:[@"frame-" stringByAppendingString:self.token]];
            [a addObject:@"relay"];
            self.animationTimeInterval = 1.0 / 30;
            [self.frameTimer invalidate];
            __weak typeof(self) ws = self;
            self.frameTimer = [NSTimer timerWithTimeInterval:1.0 / 30
                                                     repeats:YES
                                                       block:^(NSTimer *t) { [ws pollFrame]; }];
            [[NSRunLoop mainRunLoop] addTimer:self.frameTimer forMode:NSRunLoopCommonModes];
        }
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"com.behistun.saver.start"
                                                                       object:[a componentsJoinedByString:@"\x1f"]
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
        NSLog(@"Behistun saver: asked the agent to start %@", orig);
        self.host = -1;
        return;
    }
    NSString *log = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/Behistun/ScreenSaver.log"];
    [[NSFileManager defaultManager] createDirectoryAtPath:[log stringByDeletingLastPathComponent]
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log.fileSystemRepresentation, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    char *av[9];
    int i;
    for (i = 0; i < 8; i++) av[i] = (char *)[args[i] fileSystemRepresentation];
    av[8] = NULL;
    extern char **environ;
    pid_t pid = 0;
    if (posix_spawn(&pid, av[0], &fa, &at, av, environ) == 0) self.host = pid;
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
}

- (BOOL)useRelay {
    if (getenv("BEHISTUN_SAVER_NORELAY")) return NO;
    NSOperatingSystemVersion v = [[NSProcessInfo processInfo] operatingSystemVersion];
    return v.majorVersion >= 14;
}

- (void)closeFrame {
    [self.frameTimer invalidate];
    self.frameTimer = nil;
    if (self.frameMap) munmap(self.frameMap, self.frameLen);
    if (self.frameFD > 0) close(self.frameFD);
    self.frameMap = NULL;
    self.frameLen = 0;
    self.frameFD = 0;
    self.frameSeq = 0;
    if (self.frameImage) {
        CGImageRelease(self.frameImage);
        self.frameImage = NULL;
    }
}

// a new frame from the host, if there is one: YES when the view should be drawn again
- (BOOL)pollFrame {
    struct stat st;
    if (!self.framePath) return NO;
    if (self.frameFD <= 0) {
        int fd = open(self.framePath.fileSystemRepresentation, O_RDONLY);
        if (fd < 0) return NO;
        self.frameFD = fd;
    }
    if (fstat(self.frameFD, &st) || st.st_size < (off_t)sizeof(RSFrameHeader)) return NO;
    if ((size_t)st.st_size != self.frameLen) {  // the host resized it
        if (self.frameMap) munmap(self.frameMap, self.frameLen);
        void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, self.frameFD, 0);
        self.frameMap = m == MAP_FAILED ? NULL : m;
        self.frameLen = self.frameMap ? (size_t)st.st_size : 0;
    }
    if (!self.frameMap) return NO;
    const volatile RSFrameHeader *h = self.frameMap;
    uint32_t seq = h->seq;
    if (h->magic != RS_FRAME_MAGIC || (seq & 1) || seq == self.frameSeq) return NO;
    size_t w = h->width, ht = h->height, rb = h->rowbytes;
    if (!w || !ht || rb < w * 4 || sizeof(RSFrameHeader) + rb * ht > self.frameLen) return NO;
    CFDataRef d = CFDataCreate(NULL, (const UInt8 *)self.frameMap + sizeof(RSFrameHeader), (CFIndex)(rb * ht));
    // written to meanwhile: next time
    if (h->seq != seq) {
        CFRelease(d);
        return NO;
    }
    CGDataProviderRef dp = CGDataProviderCreateWithCFData(d);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGImageRef img = CGImageCreate(w, ht, 8, 32, rb, cs,
        kCGBitmapByteOrder32Big | (h->opaque ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst), dp, NULL,
        false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(dp);
    CFRelease(d);
    if (!img) return NO;
    if (self.frameImage) CGImageRelease(self.frameImage);
    self.frameImage = img;
    if (!self.frameSeq) NSLog(@"Behistun saver: first relayed frame %zux%zu", w, ht);
    self.frameSeq = seq;
    self.wantsLayer = YES;
    [self updateLayer];
    return YES;
}

/* The relayed picture is the layer's contents, and nothing else draws into that layer. (macOS 26+'s legacyScreenSaver,
   shown through a remote layer, did not call drawRect: again after setNeedsDisplay; and with drawRect: as well AppKit
   put a new, still empty backing store in place of the picture: about every fourth frame on the screen was black.) */
/* (until the first picture: drawRect:, black or the preview's label) */
- (BOOL)wantsUpdateLayer {
    return self.frameImage != NULL;
}

- (void)updateLayer {
    self.layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
    self.layer.contentsGravity = kCAGravityResize;
    self.layer.contents = (__bridge id)self.frameImage;
}

- (void)stopHost {
    [self closeFrame];
    if (self.host < 0) {
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"com.behistun.saver.stop"
                                                                       object:self.token
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
        self.host = 0;
        return;
    }
    if (self.host > 0) {
        killpg(self.host, SIGTERM);
        kill(self.host, SIGTERM);
        int st;
        waitpid(self.host, &st, WNOHANG);
        self.host = 0;
    }
}

- (void)startAnimation {
    [super startAnimation];
    NSLog(@"Behistun saver: startAnimation (preview %d)", (int)[self isSmallPreview]);
    [self startHost];
}

- (void)stopAnimation {
    [self stopHost];
    [super stopAnimation];
}

- (void)viewDidMoveToWindow {
    NSLog(@"Behistun saver: view %@ window (%.0fx%.0f, preview %d)", self.window ? @"in a" : @"out of its",
        self.bounds.size.width, self.bounds.size.height, (int)self.isPreview);
    if (!self.window) [self stopHost];
}

- (void)dealloc {
    [[NSDistributedNotificationCenter defaultCenter] removeObserver:self];
    [self stopHost];
}

// Black behind the host's window; the small preview without a picture of the saver shows its name.
- (void)drawRect:(NSRect)rect {
    // the host's engine does not always call startAnimation for a saver's full-screen view (it
    // drew it all the same): start the host from the first drawing too
    if (self.host == 0 && (![self isSmallPreview] || [self useRelay]) && self.window) [self startHost];
    [[NSColor blackColor] setFill];
    NSRectFill(self.bounds);
    {
        static int nd;
        if (nd++ < 3) NSLog(@"Behistun saver: drawRect %.0fx%.0f", self.bounds.size.width, self.bounds.size.height);
    }
    if (![self isSmallPreview]) return;  // full screen: the PowerPC saver draws over us
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.alignment = NSTextAlignmentCenter;
    CGFloat fs = MAX(9, self.bounds.size.height / 12);
    NSDictionary *a1 = @{
        NSFontAttributeName : [NSFont boldSystemFontOfSize:fs],
        NSForegroundColorAttributeName : [NSColor whiteColor],
        NSParagraphStyleAttributeName : ps
    };
    NSDictionary *a2 = @{
        NSFontAttributeName : [NSFont systemFontOfSize:fs * 0.7],
        NSForegroundColorAttributeName : [NSColor colorWithWhite:0.75 alpha:1],
        NSParagraphStyleAttributeName : ps
    };
    NSMutableAttributedString *s =
        [[NSMutableAttributedString alloc] initWithString:[self.saverName stringByAppendingString:@"\n"] attributes:a1];
    [s appendAttributedString:[[NSAttributedString alloc]
                                  initWithString:@"PowerPC screen saver - runs full screen through Behistun"
                                      attributes:a2]];
    NSRect b = NSInsetRect(self.bounds, 8, 0);
    NSSize sz = [s boundingRectWithSize:b.size options:NSStringDrawingUsesLineFragmentOrigin].size;
    [s drawWithRect:NSMakeRect(b.origin.x, (self.bounds.size.height - sz.height) / 2, b.size.width, sz.height)
            options:NSStringDrawingUsesLineFragmentOrigin];
}

- (void)animateOneFrame {
    {
        static int na;
        if (na++ < 3) NSLog(@"Behistun saver: animateOneFrame (relay %d)", self.framePath != nil);
    }
    [self pollFrame];
    if (![self isSmallPreview] && self.host > 0) {  // restart the host if it ended early (the agent does that itself)
        int st;
        if (waitpid(self.host, &st, WNOHANG) == self.host) {
            self.host = 0;
            [self startHost];
        }
    }
}

// Options: the saver's configure sheet is PowerPC code, so it cannot be a sheet of System Settings. The agent
// has the host show it in a window of its own; the sheet here says so, and goes when that window is closed (or
// with its button). The saver then starts again with the new settings.
- (BOOL)hasConfigureSheet {
    return YES;
}

// The saver's options open in a window of the host's; the sheet macOS wants here only says so.
- (NSWindow *)configureSheet {
    NSString *orig = [[self myBundle] pathForResource:@"Original" ofType:@"saver"];
    if (!orig) return nil;
    if (!self.optionsSheet) {
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 380, 110)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:YES];
        NSTextField *t = [NSTextField wrappingLabelWithString:
                [NSString
                    stringWithFormat:@"The options for \u201c%@\u201d open in a separate window.", self.saverName]];
        NSButton *b = [NSButton buttonWithTitle:@"Done" target:self action:@selector(optionsDone:)];
        t.frame = NSMakeRect(20, 56, 340, 36);
        b.frame = NSMakeRect(270, 12, 96, 32);
        b.keyEquivalent = @"\r";
        [w.contentView addSubview:t];
        [w.contentView addSubview:b];
        w.releasedWhenClosed = NO;
        self.optionsSheet = w;
        [[NSDistributedNotificationCenter defaultCenter]
                   addObserver:self
                      selector:@selector(optionsClosed:)
                          name:@"com.behistun.saver.configured"
                        object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    }
    self.optionsToken = [NSString stringWithFormat:@"%d-%p-options", getpid(), (void *)self];
    [[NSDistributedNotificationCenter defaultCenter]
        postNotificationName:@"com.behistun.saver.configure"
                      object:[@[ self.optionsToken, orig ] componentsJoinedByString:@"\x1f"]
                    userInfo:nil
          deliverImmediately:YES];
    return self.optionsSheet;
}

- (void)optionsClosed:(NSNotification *)n {
    if ([n.object isEqual:self.optionsToken]) [self optionsDone:nil];
}

- (void)optionsDone:(id)sender {
    NSWindow *w = self.optionsSheet;
    if (!self.optionsToken) return;
    self.optionsToken = nil;
    if (w.sheetParent) [w.sheetParent endSheet:w];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    else
        [NSApp endSheet:w];
#pragma clang diagnostic pop
    [w orderOut:nil];
    if (self.host != 0) {
        [self stopHost];
        [self startHost];
    }
}

@end
