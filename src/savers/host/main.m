// Behistun Saver Host - a PowerPC program that runs a PowerPC screen saver on macOS 10.14 and later.
//
// macOS's screen saver engine cannot load PowerPC .saver bundles. The native shim saver
// (src/savers/shim) starts this host through Behistun (ppcx) when the screen saver starts; the host loads
// the original saver here, inside the translated 10.6 frameworks, and shows its view in a
// borderless window over the screen saver (mouse events pass through, so moving the mouse still
// ends the screen saver). The shim kills the host when the screen saver stops; the host also exits
// when its parent goes away.
//
// usage: "Behistun Saver Host" SAVER.saver X Y WIDTH HEIGHT [LEVEL]   (window level: one above LEVEL)
//        "Behistun Saver Host" SAVER.saver configure    the saver's options (its configure sheet) on a small window
//                                                       with a preview; ends when the sheet does
// build (Snow Leopard, Xcode 3.2): src/savers/build_ppc.sh
#import <Cocoa/Cocoa.h>
#import <ScreenSaver/ScreenSaver.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

static pid_t g_parent;

@interface RSHWatch : NSObject
@end
@implementation RSHWatch

- (void)check:(NSTimer *)t {
    if (getppid() != g_parent) exit(0);
}

@end

/* the options: the settings are the saver's own (ScreenSaverDefaults), read again when it next starts */
static NSWindow *g_sheet;
@interface RSHConfigure : NSObject
@end
@implementation RSHConfigure

- (void)done {
    [NSUserDefaults resetStandardUserDefaults];
    exit(0);
}

- (void)ended:(NSWindow *)s code:(int)code info:(void *)info {
    [s orderOut:nil];
    [self done];
}

/* (a saver that only orders its sheet out) */
- (void)check:(NSTimer *)t {
    if (![g_sheet isVisible]) [self done];
}

@end

// Shows the saver in a small window with its options.
static int configure(Class cls, NSString *name) {
    NSRect r = NSMakeRect(0, 0, 400, 260);
    if ([NSApp respondsToSelector:@selector(setActivationPolicy:)]) [NSApp setActivationPolicy:0 /* regular */];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:r
                                              styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    ScreenSaverView *v = [[cls alloc] initWithFrame:r isPreview:YES];
    [w setTitle:name];
    [w setBackgroundColor:[NSColor blackColor]];
    if (v) [w setContentView:v];
    [w center];
    [NSApp activateIgnoringOtherApps:YES];
    [w makeKeyAndOrderFront:nil];
    g_sheet = v && [v hasConfigureSheet] ? [v configureSheet] : nil;
    if (!g_sheet) {
        NSRunAlertPanel(name, @"This screen saver has no options.", @"OK", nil, nil);
        return 0;
    }
    [v startAnimation];
    RSHConfigure *d = [[RSHConfigure alloc] init];
    [NSApp beginSheet:g_sheet
        modalForWindow:w
         modalDelegate:d
        didEndSelector:@selector(ended:code:info:)
           contextInfo:nil];
    [NSTimer scheduledTimerWithTimeInterval:0.5 target:d selector:@selector(check:) userInfo:nil repeats:YES];
    [NSApp run];
    return 0;
}

// Loads the saver and runs it in a borderless window at the place given, or shows its options.
int main(int argc, char *argv[]) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    BOOL options = argc == 3 && !strcmp(argv[2], "configure");
    if (argc != 6 && argc != 7 && !options) {
        fprintf(stderr, "usage: %s SAVER X Y WIDTH HEIGHT [LEVEL]\n", argv[0]);
        return 2;
    }
    g_parent = getppid();
    [NSApplication sharedApplication];
    if ([NSApp respondsToSelector:@selector(setActivationPolicy:)])
        [NSApp setActivationPolicy:1 /* NSApplicationActivationPolicyAccessory */];

    [NSApp finishLaunching]; /* screens are known after this; window frames depend on them */
    {
        NSArray *sc = [NSScreen screens];
        NSRect f0 = [sc count] ? [[sc objectAtIndex:0] frame] : NSZeroRect;
        fprintf(stderr, "saverhost: %u screen(s), main %gx%g\n", (unsigned)[sc count], f0.size.width, f0.size.height);
    }
    NSString *path = [NSString stringWithUTF8String:argv[1]];
    NSRect frame = options ? NSZeroRect : NSMakeRect(atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5]));
    NSBundle *b = [NSBundle bundleWithPath:path];
    if (![b load]) {
        fprintf(stderr, "saverhost: cannot load %s\n", argv[1]);
        return 1;
    }
    Class cls = [b principalClass];
    if (!cls || ![cls isSubclassOfClass:[ScreenSaverView class]]) {
        fprintf(stderr, "saverhost: %s has no ScreenSaverView principal class\n", argv[1]);
        return 1;
    }
    if (options) {
        NSString *n = [b objectForInfoDictionaryKey:@"CFBundleName"];
        return configure(cls, n ? n : [[path lastPathComponent] stringByDeletingPathExtension]);
    }
    NSWindow *w = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:NSBorderlessWindowMask
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    /* above the screen saver engine's window */
    [w setLevel:(argc == 7 ? atoi(argv[6]) : NSScreenSaverWindowLevel) + 1];
    [w setBackgroundColor:[NSColor blackColor]];
    [w setIgnoresMouseEvents:YES];
    [w setHasShadow:NO];
    /* a small area is System Preferences' preview (relayed on macOS 14+): tell the saver, as 10.6 did
       (shareware savers such as After Dark X animate there and show their nag full screen) */
    BOOL preview = frame.size.width < 600 || frame.size.height < 400;
    ScreenSaverView *v = [[cls alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)
                                          isPreview:preview];
    if (!v) {
        fprintf(stderr, "saverhost: the saver did not create its view\n");
        return 1;
    }
    [w setContentView:v];
    [w orderFrontRegardless];
    [v startAnimation];
    [NSTimer scheduledTimerWithTimeInterval:1.0
                                     target:[[RSHWatch alloc] init]
                                   selector:@selector(check:)
                                   userInfo:nil
                                    repeats:YES];
    signal(SIGTERM, SIG_DFL);
    [NSApp run];
    [pool release];
    return 0;
}
