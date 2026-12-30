/*
 * Behistun Subsystem for Classic.app - starts and controls the Classic Environment (Mac OS 9) under Behistun. Without
 * what a current macOS doesn't allow: the Finder hook, and the preference pane in System Settings (Behistun
 * Launcher shows it).
 *
 *  - Starts Tiger's TruBlueEnvironment under ppcx, with bhost.dylib and tbeshim.dylib.
 *  - Opens Mac OS 9 applications and documents: File > Open, "Open With", the "Open in Classic" service, or the
 * stand-ins in ~/Library/Application Support/Behistun Subsystem for Classic/Dock. Paths go to Classic through the
 * shim's per-user FIFO.
 *  - Shows whether Classic is starting, running or stopped; stops (force quits) and restarts it.
 */
#import <Cocoa/Cocoa.h>
#import "Setup.h"
#include <Carbon/Carbon.h>
#include <unistd.h>
#include <stdlib.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>

#define TBE_PATH [Support() stringByAppendingPathComponent:@"Classic Startup.app/Contents/Resources/TruBlueEnvironment"]
#define CSICON [Support() stringByAppendingPathComponent:@"Classic Startup.app/Contents/Resources/Classic.icns"]

@interface ClassicController : NSObject {
    NSWindow *window;
    NSTextField *status;
    NSProgressIndicator *spinner;
    NSButton *startButton, *stopButton, *openButton;
    NSButton *finderButton;
    BOOL wantFinder;
    NSPopUpButton *colorsPop, *glPop;
    int colors, colorsBefore;
    NSString *colorsApp;
    BOOL colorsSeen, colorsNew;
    NSMutableSet *killed;
    NSMutableArray *pending; /* paths waiting for Mac OS 9 to come up */
    BOOL declinedStart; /* the user said Cancel to "Warn before starting Classic" */
    unsigned lastAppCount;
    int frontChecks, quitWaiting;
    NSTimer *timer;
    NSTextField *appsField;
    BOOL seen, stopping, restartAfterStop, wasReady, startHidden, frontAgain, flushing;
    int resizeTo;
    NSDate *stopDeadline;
    NSString *shown;
    NSTask *startup;
    /* Mac OS 9's windows when its applications were asked to quit; the question one of them asks since */
    NSSet *winsBefore;
    int question, questionTries;
    NSStatusItem *statusItem;
    NSMutableDictionary *proxies; /* PSN -> NSTask of the Dock proxy for each running Mac OS 9 application */
}
- (void)openPaths:(NSArray *)paths;
- (void)showWindow;
- (void)frontAfterOpen:(NSArray *)arg;
- (void)remotePrefs:(NSNotification *)n;
@end

static NSString *ListeningPath(void);
static BOOL Pref(NSString *k);

static NSString *FifoPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.fifo", (int)getuid()];
}

static NSString *AppsPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.apps", (int)getuid()];
}

/* running Mac OS 9 applications: array of {psn, creator, name, path} */
static NSArray *ClassicApps(void) {
    NSMutableArray *a = [NSMutableArray array];
    NSString *s = [NSString stringWithContentsOfFile:AppsPath() encoding:NSMacOSRomanStringEncoding error:NULL];
    NSEnumerator *e = [[s componentsSeparatedByString:@"\n"] objectEnumerator];
    NSString *l;
    while ((l = [e nextObject])) {
        NSMutableArray *f = [NSMutableArray arrayWithArray:[l componentsSeparatedByString:@"\t"]];
        unsigned i;
        /* the creator is MacRoman; name and path are UTF-8 (they come from a POSIX path) */
        for (i = 2; i < [f count]; i++) {
            NSString *u =
                [[[NSString alloc] initWithData:[[f objectAtIndex:i] dataUsingEncoding:NSMacOSRomanStringEncoding]
                                       encoding:NSUTF8StringEncoding] autorelease];
            if (u) [f replaceObjectAtIndex:i withObject:u];
        }
        if ([f count] >= 3) [a addObject:f];
    }
    return a;
}

static NSString *ReadyPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.ready", (int)getuid()];
}

/* A program had changed the resolution when Classic ended (crashed, or was forced to quit): put it back.
 * TruBlueEnvironment has left a note. */
extern int CGSConfigureDisplayMode(CGDisplayConfigRef c, CGDirectDisplayID d, int mode),
    CGSGetDisplayModeDescriptionOfLength(CGDirectDisplayID d, int mode, void *out, int len);

// Classic changes the display's resolution itself for a full-screen game. When it ended before changing it back,
// this puts each display back into the mode and place it noted in /tmp/classic-UID.modes, and removes the note.
static void RestoreModes(void) {
    char p[64], l[200];
    struct stat st;
    FILE *f;
    CGDisplayConfigRef c;
    int any = 0;
    snprintf(p, sizeof p, "/tmp/classic-%d.modes", (int)getuid());
    if (lstat(p, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() || !(f = fopen(p, "r"))) return;
    if (!CGBeginDisplayConfiguration(&c)) {
        while (fgets(l, sizeof l, f)) {
            unsigned d;
            int w, h, b, raw = -1;
            double r;
            boolean_t ex = 0;
            unsigned md[0x32] = {0};
            CFDictionaryRef m;
            CGRect now;
            /* where it was */
            if (any && sscanf(l, "@%x %d %d", &d, &w, &h) == 3) {
                if (CGDisplayIsActive(d)) CGConfigureDisplayOrigin(c, d, w, h);
                continue;
            }
            if (sscanf(l, "%x %d %d %d %lf %d", &d, &w, &h, &b, &r, &raw) < 5 || !CGDisplayIsActive(d)) continue;
            now = CGDisplayBounds(d);
            if ((int)now.size.width == w && (int)now.size.height == h) continue;
            /* the very mode it was, Retina or not */
            if (raw >= 0 && !CGSGetDisplayModeDescriptionOfLength(d, raw, md, sizeof md) && (int)md[2] == w &&
                (int)md[3] == h && !CGSConfigureDisplayMode(c, d, raw)) {
                any = 1;
                continue;
            }
            m = CGDisplayBestModeForParametersAndRefreshRate(d, b, w, h, r, &ex);
            if (m && ex && !CGConfigureDisplayMode(c, d, m)) {
                any = 1;
                NSLog(@"Classic ended while display %x was in another resolution: back to %d x %d", d, w, h);
            }
        }
        if (any)
            CGCompleteDisplayConfiguration(c, kCGConfigureForSession);
        else
            CGCancelDisplayConfiguration(c);
    }
    fclose(f);
    unlink(p);
}

/* pid of a running TruBlueEnvironment of this user, or 0 */
static pid_t RunningTBE(void) {
    pid_t found = 0;
    FILE *p = popen("/bin/ps -axww -o pid,ruid,command", "r");
    char line[1024];
    if (!p) return 0;
    while (fgets(line, sizeof line, p)) {
        int pid, uid;
        char cmd[900];
        if (sscanf(line, "%d %d %899[^\n]", &pid, &uid, cmd) == 3 && strstr(cmd, "/Resources/TruBlueEnvironment") &&
            !strstr(cmd, "/bin/") && (uid_t)uid == getuid())
            found = pid;
    }
    pclose(p);
    return found;
}

/* Behistun's ppcx. "defaults write io.github.behistun.classic Translator <path>": another one, for development */
NSString *Translator(void) {
    NSString *p = [[NSUserDefaults standardUserDefaults] stringForKey:@"Translator"], *r = Root();
    return p ? p : r ? [r stringByAppendingPathComponent:@"ppcx"] : nil;
}

BOOL ClassicRunning(void) {
    return RunningTBE() != 0;
}

static BOOL ClassicReady(void) {
    struct stat st;
    return RunningTBE() != 0 && stat([ReadyPath() fileSystemRepresentation], &st) == 0 &&
           stat([FifoPath() fileSystemRepresentation], &st) == 0;
}

/* a Mac OS 9 application that must quit before Classic can stop: not the real Mac OS 9 Finder, which has nothing to
 * save */
static NSString *OpenApp(void) {
    NSEnumerator *e = [ClassicApps() objectEnumerator];
    NSArray *f;
    while ((f = [e nextObject]))
        if (!([[f objectAtIndex:1] isEqualToString:@"MACS"] && [f count] > 3 &&
                [[[f objectAtIndex:3] lastPathComponent] isEqualToString:@"Finder"]))
            return [f objectAtIndex:0];
    return nil;
}

static BOOL RealFinder(void) /* "Use the Mac OS 9 Finder" in the Classic pane (enabled by default) */
{
    CFPropertyListRef v;
    BOOL on;
    CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    v = CFPreferencesCopyValue(
        CFSTR("UseRealFinder"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    if (!v) {
        CFPreferencesSetValue(CFSTR("UseRealFinder"), kCFBooleanTrue, CFSTR("com.apple.Classic"),
            kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
        CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
        return YES;
    }
    on = (CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue(v)) ||
         (CFGetTypeID(v) == CFNumberGetTypeID() && [(NSNumber *)v boolValue]);
    CFRelease(v);
    return on;
}

static void FinderToFront(void) /* without the new window that opening it again would make */
{
    ProcessSerialNumber n = {0, kNoProcess};
    ProcessInfoRec i;
    for (;;) {
        if (GetNextProcess(&n)) break;
        memset(&i, 0, sizeof i);
        i.processInfoLength = sizeof i;
        if (!GetProcessInformation(&n, &i) && i.processSignature == 'MACS' && i.processType == 'FNDR') {
            SetFrontProcess(&n);
            return;
        }
    }
    [[NSWorkspace sharedWorkspace] launchApplication:@"Finder"];
}

/* of Behistun Launcher > Settings for All Apps */
static NSString *GlobalSetting(NSString *name) {
    NSString *f = [NSString stringWithContentsOfFile:[@"~/Library/Application Support/Behistun/Settings/global.env"
                                                         stringByExpandingTildeInPath]
                                            encoding:NSUTF8StringEncoding
                                               error:NULL],
             *v = nil;
    name = [name stringByAppendingString:@"="];
    for (NSString *l in [f componentsSeparatedByString:@"\n"])
        if ([l hasPrefix:name]) v = [l substringFromIndex:[name length]];
    return v;
}

/* what Mac OS 9 may connect to: all, local, mac or none */
static NSString *NetworkAccess(void) {
    NSString *v = GlobalSetting(@"OAH_CLASSIC_NETWORK");
    /* its own File menu had that; the Launcher moves it over */
    if (!v && [[NSUserDefaults standardUserDefaults] boolForKey:@"DisableNetwork"]) v = @"none";
    return v ? v : @"all";
}

/* the ordinary windows of a process in a window list, front to back, without those in "before" */
static NSArray *NewWindows(NSArray *list, pid_t p, NSSet *before) {
    NSMutableArray *a = [NSMutableArray array];
    NSEnumerator *e = [list objectEnumerator];
    NSDictionary *d;
    CGRect r;
    while ((d = [e nextObject]))
        if (p && [[d objectForKey:(id)kCGWindowOwnerPID] intValue] == p &&
            ![[d objectForKey:(id)kCGWindowLayer] intValue] &&
            ![before containsObject:[d objectForKey:(id)kCGWindowNumber]] &&
            (!before ||
                (CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)[d objectForKey:(id)kCGWindowBounds], &r) &&
                    r.size.width >= 120 && r.size.height >= 50)))
            [a addObject:[d objectForKey:(id)kCGWindowNumber]];
    return a;
}

static BOOL InFrontOf(NSArray *list, NSInteger w, NSInteger other) {
    NSEnumerator *e = [list objectEnumerator];
    NSDictionary *d;
    NSInteger n;
    while ((d = [e nextObject])) {
        n = [[d objectForKey:(id)kCGWindowNumber] integerValue];
        if (n == w) return YES;
        if (n == other) return NO;
    }
    return NO;
}

@implementation ClassicController

/* what the window says while the applications quit. Only one is left: that one asks */
- (NSString *)quittingText {
    NSMutableArray *n = [NSMutableArray array];
    NSEnumerator *e = [ClassicApps() objectEnumerator];
    NSArray *f;
    if (!question)
        return [stopDeadline timeIntervalSinceNow] > 108
                   ? @"Classic is quitting applications\u2026"
                   : @"Still quitting. If nothing in Mac OS 9 needs an answer, click Stop again to force Classic to quit.";
    while ((f = [e nextObject]))
        if (!([[f objectAtIndex:1] isEqualToString:@"MACS"] && [f count] > 3 &&
                [[[f objectAtIndex:3] lastPathComponent] isEqualToString:@"Finder"]))
            [n addObject:[f objectAtIndex:2]];
    return [n count] == 1
               ? [NSString stringWithFormat:@"To quit Classic, respond to the prompt in %@.", [n objectAtIndex:0]]
               : @"To quit Classic, respond to the prompt in Mac OS 9.";
}

- (NSButton *)button:(NSString *)title action:(SEL)sel frame:(NSRect)r {
    NSButton *b = [[[NSButton alloc] initWithFrame:r] autorelease];
    [b setTitle:title];
    [b setBezelStyle:NSRoundedBezelStyle];
    [b setTarget:self];
    [b setAction:sel];
    [[window contentView] addSubview:b];
    return b;
}

/* how many colours Mac OS 9 has, for programs that want fewer than millions */
- (NSMenu *)colorsMenu {
    static const struct {
        NSString *t;
        int bits;
    } c[] = {{@"Millions of Colors", 32}, {@"Thousands of Colors", 16}, {@"256 Colors", 8}, {@"16 Colors", 4},
        {@"4 Grays", 2}, {@"Black and White", 1}};

    NSMenu *m = [[[NSMenu alloc] initWithTitle:@"Colors"] autorelease];
    int i;
    NSMenuItem *it;
    [m setAutoenablesItems:NO];
    for (i = 0; i < 6; i++) {
        it = [m addItemWithTitle:c[i].t action:@selector(setColors:) keyEquivalent:@""];
        [it setTarget:self];
        [it setTag:c[i].bits];
    }
    return m;
}

- (void)setColors:(id)s {
    colors = [s tag];
    [colorsApp release];
    colorsApp = nil;
    [self writeToFifo:[NSString stringWithFormat:@"!colors %d", colors]];
}

/* OpenGL in Mac OS 9: by itself through Metal (gl4es and ANGLE) where the Mac has no graphics hardware for its own
 * OpenGL, as in a virtual machine */
- (void)setGL:(id)s {
    static NSString *v[] = {@"", @"metal", @"host"};
    [[NSUserDefaults standardUserDefaults] setObject:v[[s indexOfSelectedItem]] forKey:@"OpenGL"];
}

// Makes the Classic window: status, open applications, progress bar, the two pop-up menus and the buttons.
- (void)buildWindow {
    NSImageView *icon;
    NSImage *img;
    window =
        [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 460, 334)
                                    styleMask:NSTitledWindowMask | NSClosableWindowMask | NSMiniaturizableWindowMask
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    [window setTitle:@"Classic"];
    [window setReleasedWhenClosed:NO];
    [window center];
    icon = [[[NSImageView alloc] initWithFrame:NSMakeRect(20, 250, 64, 64)] autorelease];
    img = [[[NSImage alloc] initWithContentsOfFile:CSICON] autorelease];
    if (img) [icon setImage:img];
    [[window contentView] addSubview:icon];
    status = [[[NSTextField alloc] initWithFrame:NSMakeRect(104, 280, 336, 34)] autorelease];
    [status setEditable:NO];
    [status setBordered:NO];
    [status setDrawsBackground:NO];
    [status setFont:[NSFont boldSystemFontOfSize:13]];
    [[window contentView] addSubview:status];
    appsField = [[[NSTextField alloc] initWithFrame:NSMakeRect(104, 252, 336, 28)] autorelease];
    [[appsField cell] setTruncatesLastVisibleLine:YES];
    [appsField setEditable:NO];
    [appsField setBordered:NO];
    [appsField setDrawsBackground:NO];
    [appsField setFont:[NSFont systemFontOfSize:11]];
    [[window contentView] addSubview:appsField];
    spinner = [[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(104, 230, 336, 16)] autorelease];
    [spinner setStyle:NSProgressIndicatorBarStyle];
    [spinner setIndeterminate:YES];
    [spinner setDisplayedWhenStopped:NO];
    [[window contentView] addSubview:spinner];
    finderButton = [self button:@"Open Mac OS 9 Finder Window"
                         action:@selector(finderWindow:)
                          frame:NSMakeRect(104, 194, 336, 32)];
    [self button:@"Always Open Documents With\u2026" action:@selector(setDefault:) frame:NSMakeRect(104, 158, 336, 32)];
    colorsPop = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(104, 117, 336, 26) pullsDown:NO] autorelease];
    [colorsPop setMenu:[self colorsMenu]];
    [colorsPop setToolTip:
            @"Color depth shown to Mac OS 9. Some older applications require 256 colors, 16 colors, or black and white."];
    [[window contentView] addSubview:colorsPop];
    glPop = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(104, 81, 336, 26) pullsDown:NO] autorelease];
    [glPop addItemsWithTitles:[NSArray arrayWithObjects:@"3D Graphics: Automatic", @"3D Graphics: Metal",
                                  @"3D Graphics: This Mac\u2019s OpenGL", nil]];
    {
        NSString *g = [[NSUserDefaults standardUserDefaults] stringForKey:@"OpenGL"];
        [glPop selectItemAtIndex:[g isEqualToString:@"metal"] ? 1 : [g isEqualToString:@"host"] ? 2 : 0];
    }
    [glPop setTarget:self];
    [glPop setAction:@selector(setGL:)];
    [glPop setToolTip:
            @"Automatic uses Metal when hardware OpenGL is unavailable (such as in a virtual machine). Changes take effect the next time Classic starts."];
    [[window contentView] addSubview:glPop];
    startButton = [self button:@"Start" action:@selector(start:) frame:NSMakeRect(128, 18, 96, 32)];
    stopButton = [self button:@"Stop" action:@selector(stop:) frame:NSMakeRect(236, 18, 96, 32)];
    [self button:@"Setup\u2026" action:@selector(openSetup:) frame:NSMakeRect(20, 18, 96, 32)];
    openButton = [self button:@"Open\u2026" action:@selector(openDocument:) frame:NSMakeRect(344, 18, 96, 32)];
}

/* the message takes one line or two; the open applications come right below it (two lines at most, all of them in the
 * tool tip), above the progress bar */
- (void)layoutText {
    CGFloat h = MIN(34, ceil([[status cell] cellSizeForBounds:NSMakeRect(0, 0, 336, 1000)].height));
    [status setFrame:NSMakeRect(104, 314 - h, 336, h)];
    [appsField setFrame:NSMakeRect(104, 314 - h - 30, 336, 28)];
    [appsField setToolTip:[appsField stringValue]];
}

// Once a second (and after each command): compares what Classic is doing with what this object knows. Finishes a
// stop, resize or restart, starts the Dock icons, posts 10.4's notifications, opens what was waiting, and brings
// the window's texts and buttons up to date.
- (void)refresh:(NSTimer *)t {
    pid_t p = RunningTBE();
    BOOL ready = ClassicReady(), starting;
    if ([NSApp activationPolicy] == NSApplicationActivationPolicyRegular && ![window isVisible] &&
        ![window isMiniaturized] && ![[SetupController shared] isOpen] && ![NSApp isHidden] && ![NSApp modalWindow] &&
        !Pref(@"ShowDockIcon"))
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    if (!p) RestoreModes();
    if (!p && [startup isRunning]) [startup terminate]; /* Classic ended while it started up */
    starting = p && !ready;
    /* it ended: forget what was waiting for it */
    if (p)
        seen = YES;
    else if (seen && !stopping) {
        seen = NO;
        [pending removeAllObjects];
    }
    if (!p && !stopping) { /* Classic ended (force quit from the pane, a crash): remove its control files */
        struct stat st;
        if (stat([ReadyPath() fileSystemRepresentation], &st) == 0) {
            unlink([ReadyPath() fileSystemRepresentation]);
            unlink([AppsPath() fileSystemRepresentation]);
            unlink([FifoPath() fileSystemRepresentation]);
        }
    }
    if (stopping) {
        if (!p) {
            stopping = NO;
        } else if (!OpenApp()) {
            stopping = NO;
            [self killTBE];
            p = RunningTBE();
            ready = NO;
        }
        /* it has something to save, or the user answered Cancel: Classic goes on. Pressing Stop twice forces it */
        else if ([stopDeadline timeIntervalSinceNow] < 0) {
            stopping = NO;
            restartAfterStop = NO;
            resizeTo = 0;
        } else if ([stopDeadline timeIntervalSinceNow] < 118)
            [self showWaiting];
        /* the next application came forward as Classic ended */
        if (!stopping && !restartAfterStop && [window isVisible])
            [self performSelector:@selector(windowToFront) withObject:nil afterDelay:1.0];
        if (!stopping && resizeTo) {
            if (!p) [self resizeDisk];
            resizeTo = 0;
        }
        if (!stopping && restartAfterStop) {
            restartAfterStop = NO;
            [self launchTBE];
            p = RunningTBE();
        }
    }
    [self syncProxies:ready];
    if (!p) { /* Mac OS 9's own Restart: the shim left a note as the old Classic ended */
        const char *note = [[NSString stringWithFormat:@"/tmp/classic-%d.restart", getuid()] fileSystemRepresentation];
        struct stat st;
        if (lstat(note, &st) == 0 && st.st_uid == getuid()) {
            BOOL fresh = time(0) - st.st_mtime < 60;
            unlink(note);
            if (fresh) {
                [self launchTBE];
                return;
            }
        }
    }
    if (ready != wasReady) { /* what 10.4's Classic posts; Classic.prefPane and Classic.menu listen for it */
        NSDistributedNotificationCenter *dc = [NSDistributedNotificationCenter defaultCenter];
        wasReady = ready;
        if (ready) {
            CFPreferencesSetValue(CFSTR("StartupKeys"), NULL, CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser,
                kCFPreferencesCurrentHost);
            CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
            [dc postNotificationName:@"AppleClassicRunning"
                              object:@"com.apple.Classic"
                            userInfo:nil
                  deliverImmediately:YES];
            [dc postNotificationName:@"AppleClassicHelperQuitting"
                              object:@"com.apple.Classic"
                            userInfo:nil
                  deliverImmediately:YES];
            /* it quits by itself; not if the two missed each other */
            [startup performSelector:@selector(terminate) withObject:nil afterDelay:15];
            /* Classic is up: get out of the way, as on 10.4 */
            [window orderOut:nil];
            if ([NSApp isActive] && ![pending count]) {
                [NSApp hide:nil];
                [NSApp performSelector:@selector(unhideWithoutActivation) withObject:nil afterDelay:1.0];
            }
        }
    }
    if (ready) {
        NSArray *apps = ClassicApps();
        NSMutableArray *names = [NSMutableArray array];
        NSEnumerator *e = [apps objectEnumerator];
        NSArray *f;
        while ((f = [e nextObject])) [names addObject:[f objectAtIndex:2]];
        [appsField setStringValue:[names count]
                                      ? [@"Open: " stringByAppendingString:[names componentsJoinedByString:@", "]]
                                      : @"No Mac OS 9 applications are open."];
        /* the last Mac OS 9 application quit while Classic was in front: give the front to the Finder, as 10.4 does
           (otherwise TruBlueEnvironment stays frontmost with no menu bar of its own) */
        if (lastAppCount > 0 && [names count] == 0) {
            ProcessSerialNumber fp;
            pid_t fpid = 0;
            if (GetFrontProcess(&fp) == noErr) GetProcessPID(&fp, &fpid);
            if (fpid == p) FinderToFront();
        }
        lastAppCount = [names count];
    } else
        [appsField setStringValue:@""];
    if (stopping) {
        [status setStringValue:[self quittingText]];
        [spinner startAnimation:nil];
    } else if (ready) {
        [status setStringValue:@"Classic is running."];
        [spinner stopAnimation:nil];

        [self colorsFollow];
        if ([pending count]) {
            frontAgain = YES;
            NSArray *a = [[pending copy] autorelease];
            [pending removeAllObjects];
            flushing = YES;
            [self openPaths:a];
            flushing = NO;
        }
    } else if (starting) {
        [status setStringValue:@"Classic is starting up\u2026"];
        [spinner startAnimation:nil];
    } else {
        [status setStringValue:@"Classic is not running."];
        [spinner stopAnimation:nil];
    }
    [self layoutText];
    [startButton setTitle:p ? @"Restart" : @"Start"];
    [stopButton setEnabled:p != 0];
    [finderButton setEnabled:!stopping && !starting];
    if (!p && ![pending count]) {
        [colorsApp release];
        colorsApp = nil;
        colors = 32;
    }
    [colorsPop setEnabled:ready && !stopping];
    if ([[colorsPop selectedItem] tag] != (colors ? colors : 32))
        [colorsPop selectItemAtIndex:[colorsPop indexOfItemWithTag:colors ? colors : 32]];
    if (ready && wantFinder) {
        wantFinder = NO;
        [self writeToFifo:@"!finderwin"];
    }
}

/* Tiger's own window with Mac OS 9 starting up: Classic Startup, with src/startup.c in it. It quits when Classic is
 * ready or gone */
- (void)openStartup:(NSString *)ppcx resources:(NSString *)res {
    NSString *p = [Support() stringByAppendingPathComponent:@"Classic Startup.app/Contents/MacOS/Classic Startup"];
    NSMutableDictionary *env = GuestEnvironment();
    if ([startup isRunning]) [startup terminate];
    [startup release];
    startup = nil;
    if (![[NSFileManager defaultManager] isExecutableFileAtPath:p] ||
        [[NSUserDefaults standardUserDefaults] boolForKey:@"NoStartupWindow"])
        return;
    [env setObject:[res stringByAppendingPathComponent:@"startup.dylib"] forKey:@"XYLD_INSERT_LIBRARIES"];
    if (ChosenSystemFolder()) [env setObject:ChosenSystemFolder() forKey:@"CLASSIC_SYSTEM_FOLDER"];
    startup = [[NSTask alloc] init];
    [startup setLaunchPath:ppcx];
    [startup setArguments:[NSArray arrayWithObject:p]];
    [startup setEnvironment:env];
    [startup setStandardInput:[NSFileHandle fileHandleWithNullDevice]];
    {
        NSFileHandle *h;
        NSString *lf = [@"~/Library/Logs/Classic Startup.log" stringByExpandingTildeInPath];
        [[NSFileManager defaultManager] createFileAtPath:lf contents:[NSData data] attributes:nil];
        if ((h = [NSFileHandle fileHandleForWritingAtPath:lf])) {
            [startup setStandardOutput:h];
            [startup setStandardError:h];
        }
    }
    NS_DURING[startup launch];
    NS_HANDLER[startup release];
    startup = nil;
    NS_ENDHANDLER
}

// Starts Classic (TruBlueEnvironment under the translator, with its two libraries), after checking that Tiger's
// files, Mac OS 9 and its language are there. Offers Setup if they aren't.
- (void)launchTBE {
    NSTask *task;
    BOOL startWasHidden = startHidden;
    if (RunningTBE()) return;
    MountMacOS9();
    if (!ClassicInstalled() || !MacOS9Installed()) {
        /* something was opened that needs what isn\u2019t there yet: say so first */
        if ([pending count] && ![[SetupController shared] isOpen]) {
            NSString *n = [pending objectAtIndex:0];
            if ([n hasPrefix:@"!openwith "])
                n = [[[n substringFromIndex:10] componentsSeparatedByString:@"\t"] objectAtIndex:0];
            [NSApp activateIgnoringOtherApps:YES];
            if (NSRunAlertPanel([NSString stringWithFormat:@"\u201c%@\u201d needs Behistun Subsystem for Classic.",
                                    [n lastPathComponent]],
                    @"It is a Mac OS 9 application or document, and Behistun Subsystem for Classic isn\u2019t set up %@. "
                     "To set it up you need a Mac OS X 10.4 Tiger install disc for PowerPC Macs, or an image of one, and Mac OS 9.",
                    @"Open Setup", @"Cancel", nil,
                    ClassicRoot() ? @"for your account yet" : @"on this Mac yet") != NSAlertDefaultReturn) {
                [pending removeAllObjects];
                declinedStart = YES;
                [NSApp performSelector:@selector(terminate:) withObject:nil afterDelay:0];
                return;
            }
        }
        [pending removeAllObjects];
        [self openSetup:nil];
        return;
    }
    ChooseSystemFolderIfNone();
    /* Classic would only say that it has no "translated versions of the files" and stop */
    {
        NSString *l = ClassicLacksLanguage();
        /* a second request to start may have been waiting behind the alert */
        static CFAbsoluteTime told;
        if (l) {
            [pending removeAllObjects];
            startHidden = NO;
            if ([[SetupController shared] isOpen] || CFAbsoluteTimeGetCurrent() - told < 5) return;
            [NSApp activateIgnoringOtherApps:YES];
            if (NSRunAlertPanel([NSString stringWithFormat:@"Classic can\u2019t start with a %@ Mac OS 9 yet.", l],
                    @"It needs its %@ language files too. Click Open Setup and choose a Mac OS X 10.4 Tiger PowerPC installation DVD (or Disc 2 of the 4-CD set). "
                     "The disc can be in any language. Mac OS 9 will remain unmodified.",
                    @"Open Setup", @"Cancel", nil, l) == NSAlertDefaultReturn)
                [self openSetup:nil];
            told = CFAbsoluteTimeGetCurrent();
            return;
        }
    }
    startHidden = NO;
    unlink([ReadyPath() fileSystemRepresentation]);
    { /* macOS's own folders on the Mac OS 9 disk, whose names only begin with a period, showed in the Mac OS 9 Finder
       */
        NSArray *c = [ChosenSystemFolder() pathComponents];
        struct stat st;
        const char *p;
        if ([c count] > 3 && [[c objectAtIndex:1] isEqualToString:@"Volumes"])
            for (NSString *n in [NSArray arrayWithObjects:@".fseventsd", @".Trashes", @".TemporaryItems",
                     @".Spotlight-V100", @".DocumentRevisions-V100", nil]) {
                p = [[NSString stringWithFormat:@"/Volumes/%@/%@", [c objectAtIndex:2], n] fileSystemRepresentation];
                if (!lstat(p, &st) && !(st.st_flags & UF_HIDDEN)) lchflags(p, st.st_flags | UF_HIDDEN);
            }
    }
    /* Tiger's file service learns which disks there are only when it starts: after the Mac OS 9 disk had been ejected
     * and opened again, Classic didn\u2019t find it */
    Run(@"/bin/launchctl",
        [NSArray arrayWithObjects:@"kickstart", @"-k",
            [NSString stringWithFormat:@"gui/%d/com.behistun.classic.coreservicesd", getuid()], nil]);
    /* the Mac OS 9 Finder looks at these two. macOS asks the user the first time, and all of Mac OS 9 would stand still
     * until the answer: have it asked now */
    [[NSFileManager defaultManager] contentsOfDirectoryAtPath:[@"~/Desktop" stringByExpandingTildeInPath] error:NULL];
    [[NSFileManager defaultManager] contentsOfDirectoryAtPath:[@"~/Documents" stringByExpandingTildeInPath] error:NULL];
    task = [[[NSTask alloc] init] autorelease];
    {
        NSString *res = [[NSBundle mainBundle] resourcePath],
                 *conf = [Support() stringByAppendingPathComponent:@"shim.conf"],
                 *lf = [@"~/Library/Logs/Classic.log" stringByExpandingTildeInPath], *ppcx = Translator(),
                 *sf = ChosenSystemFolder();
        NSFileHandle *h;
        NSMutableDictionary *env = GuestEnvironment();
        if (!ppcx) {
            [pending removeAllObjects];
            [NSApp activateIgnoringOtherApps:YES];
            NSRunAlertPanel(@"Behistun isn\u2019t installed.",
                @"Behistun Subsystem for Classic is a part of it. Install Behistun, then open this again.", @"OK", nil,
                nil);
            return;
        }
        if (![[NSFileManager defaultManager] fileExistsAtPath:conf])
            conf = [res stringByAppendingPathComponent:@"shim.conf"];
        [env setObject:conf forKey:@"CLASSIC_CONF"];
        if (sf) [env setObject:sf forKey:@"CLASSIC_SYSTEM_FOLDER"];
        if (sf && Mac9UserEncoding(sf)) [env setObject:Mac9UserEncoding(sf) forKey:@"__CF_USER_TEXT_ENCODING"];
        /* (ppcx's name for DYLD_INSERT_LIBRARIES) */
        [env setObject:[NSString stringWithFormat:@"%@/bhost.dylib:%@/tbeshim.dylib", res, res]
                forKey:@"XYLD_INSERT_LIBRARIES"];
        /* where Mac OS 9's print jobs go: Print.m */
        [env setObject:[[NSBundle mainBundle] executablePath] forKey:@"CLASSIC_PAPER"];
        /* no Dock icon: each Mac OS 9 application has one (syncProxies:) */
        [env setObject:@"1" forKey:@"PPCX_UI_ELEMENT"];
        [env setObject:@"1" forKey:@"PPCX_NCPU"]; /* Mac OS 9 knows one processor */
        {
            NSString *g = [[NSUserDefaults standardUserDefaults] stringForKey:@"OpenGL"];
            if ([g length]) [env setObject:g forKey:@"PPCX_GL"];
        }
        [env setObject:NetworkAccess() forKey:@"CLASSIC_NETWORK"];
        if ([GlobalSetting(@"OAH_CLASSIC_OLD_TLS") isEqual:@"1"]) [env setObject:@"1" forKey:@"PPCX_NO_TLS"];
        /* (AltiVec: hidden from Mac OS 9 otherwise, shim.conf) */
        if ([GlobalSetting(@"OAH_CLASSIC_G4") isEqual:@"1"]) [env setObject:@"1" forKey:@"CLASSIC_G4"];
        if ([GlobalSetting(@"OAH_CLASSIC_APPLETALK") isEqual:@"1"]) [env setObject:@"1" forKey:@"CLASSIC_APPLETALK"];
        if ([GlobalSetting(@"OAH_CLASSIC_PADKEYS") length])
            [env setObject:GlobalSetting(@"OAH_CLASSIC_PADKEYS") forKey:@"PPCX_PADKEYS"];
        if (Pref(@"HideClipboardAlerts")) [env setObject:@"1" forKey:@"CLASSIC_NO_CLIP_ALERTS"];
        if (!startWasHidden) [self openStartup:ppcx resources:res];
        if (startup) [env setObject:@"1" forKey:@"CLASSIC_STARTUP"];
        [task setLaunchPath:ppcx];
        [task setArguments:[NSArray arrayWithObject:TBE_PATH]];
        [task setEnvironment:env];
        rename([lf fileSystemRepresentation],
            [[lf stringByReplacingOccurrencesOfString:@"Classic.log"
                                           withString:@"Classic (last time).log"] fileSystemRepresentation]);
        [[NSFileManager defaultManager] createFileAtPath:lf contents:[NSData data] attributes:nil];
        h = [NSFileHandle fileHandleForWritingAtPath:lf];
        if (!h) h = [NSFileHandle fileHandleWithNullDevice];
        [task setStandardOutput:h];
        [task setStandardError:h];
        [task setStandardInput:[NSFileHandle fileHandleWithNullDevice]];
        if (!startup && ([NSApp isActive] || !startWasHidden)) [self showWindow];
    }
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"AppleClassicStarting"
                                                                   object:@"com.apple.Classic"
                                                                 userInfo:nil
                                                       deliverImmediately:YES];
    NS_DURING[task launch];
    [[NSString stringWithFormat:@"%d", [task processIdentifier]]
        writeToFile:[NSString stringWithFormat:@"/tmp/classic-%d.pid", getuid()]
         atomically:YES
           encoding:NSUTF8StringEncoding
              error:NULL];
    NS_HANDLER
    NSRunAlertPanel(@"Classic could not be started", @"%@", @"OK", nil, nil, [localException reason]);
    NS_ENDHANDLER
    [self refresh:nil];
}

- (void)killTBE {
    pid_t p = RunningTBE();
    int i;
    if (!p) return;
    kill(p, SIGTERM);
    for (i = 0; i < 50 && RunningTBE(); i++) usleep(100000);
    if (RunningTBE()) kill(p, SIGKILL);
    unlink([ReadyPath() fileSystemRepresentation]);
    unlink([AppsPath() fileSystemRepresentation]);
    unlink([FifoPath() fileSystemRepresentation]);
}

- (IBAction)start:(id)sender {
    if (RunningTBE()) {
        if (NSRunAlertPanel(@"Restart Classic?",
                @"Open Mac OS 9 applications will quit without saving unsaved changes.", @"Restart", @"Cancel",
                nil) != NSAlertDefaultReturn)
            return;
        [self killTBE];
    }
    [self launchTBE];
}

/* a window of the real Mac OS 9 Finder; starts Classic and that Finder if they aren't running */
- (IBAction)finderWindow:(id)sender {
    if (!RealFinder()) { /* Mac OS 9 only lets it run with the setting on */
        [NSApp activateIgnoringOtherApps:YES];
        if (NSRunAlertPanel(@"The Mac OS 9 Finder is turned off.",
                @"Do you want to turn it on and open a window? It will run every time Classic starts. You can turn it off again in the File menu.",
                @"Turn On", @"Cancel", nil) != NSAlertDefaultReturn)
            return;
        CFPreferencesSetValue(CFSTR("UseRealFinder"), kCFBooleanTrue, CFSTR("com.apple.Classic"),
            kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
        CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    }
    if (ClassicReady())
        [self writeToFifo:@"!finderwin"];
    else {
        wantFinder = YES;
        [self launchTBE];
    }
}

- (void)windowToFront {
    if ([window isVisible]) {
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
    }
}

- (IBAction)stop:(id)sender {
    /* like the Classic pane's Stop: ask the Mac OS 9 applications to quit (they can ask to save), then stop the
       Blue Box once none is left. If one still is after two minutes, Classic goes on */
    /* pressed again: an application doesn't quit, or Mac OS 9 hangs */
    if (stopping && [stopDeadline timeIntervalSinceNow] < 115) {
        [NSApp activateIgnoringOtherApps:YES];
        [self forceStop:sender];
        return;
    }
    if (ClassicReady() && OpenApp()) {
        [self quitApps];
        stopping = YES;
        [stopDeadline release];
        stopDeadline = [[NSDate dateWithTimeIntervalSinceNow:120] retain];
        [self refresh:nil];
        return;
    }
    [self killTBE];
    [self refresh:nil];
}

/* ask the applications to quit. One with something to save waits for the answer, and in the background nobody sees the
   question (AppleWorks even hides): bring those that are still there to the front, one after the other */
- (void)quitApps {
    NSArray *l = [(id)CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID) autorelease];
    pid_t p = RunningTBE();
    [winsBefore release];
    winsBefore = [[NSSet setWithArray:NewWindows(l, p, nil)] retain];
    question = 0;
    [shown release];
    shown = nil;
    [self writeToFifo:@"!quitapps"];
}

/* so that a click on this window doesn't cover the question again. Where there is no room beside it, this window stays
 * where it is */
- (void)moveAside:(NSArray *)list from:(int)w {
    NSEnumerator *e = [list objectEnumerator];
    NSDictionary *d;
    CGRect r;
    NSRect q, f = [window frame], s = [[window screen] visibleFrame];
    int i;
    while ((d = [e nextObject]) && [[d objectForKey:(id)kCGWindowNumber] intValue] != w);
    if (![window isVisible] || !d ||
        !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)[d objectForKey:(id)kCGWindowBounds], &r))
        return;
    q = NSMakeRect(r.origin.x, NSMaxY([[[NSScreen screens] objectAtIndex:0] frame]) - CGRectGetMaxY(r), r.size.width,
        r.size.height);
    if (!NSIntersectsRect(q, f)) return;
    for (i = 0; i < 4; i++) { /* below, right, left, above */
        NSRect n = f;
        if (i == 0)
            n.origin.y = NSMinY(q) - 12 - n.size.height;
        else if (i == 1)
            n.origin.x = NSMaxX(q) + 12;
        else if (i == 2)
            n.origin.x = NSMinX(q) - 12 - n.size.width;
        else
            n.origin.y = NSMaxY(q) + 12;
        if (NSContainsRect(s, n)) {
            [window setFrame:n display:YES animate:NO];
            return;
        }
    }
}

// While Classic stops: brings the Mac OS 9 application that is asking something (to save, mostly) to the front, and
// this window out of its way.
- (void)showWaiting {
    NSString *a = OpenApp();
    BOOL front;
    NSArray *l, *q;
    int now;
    if (!a) {
        question = 0;
        return;
    }
    l = [(id)CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID) autorelease];
    q = NewWindows(l, RunningTBE(), winsBefore);
    now = [q count] ? [[q objectAtIndex:0] intValue] : 0;
    if (now && now != question) questionTries = 3;
    question = now;
    front = ![a isEqualToString:shown];
    /* a new question: this window goes beside and behind it, once, and the application comes to the front (macOS may
     * not do that at once). Whoever then clicks this window gets it */
    if (now && questionTries > 0) {
        if (questionTries-- == 3) [self moveAside:l from:now];
        if ([NSApp isActive] && ![NSApp modalWindow]) front = YES;
        if ([window isVisible] && InFrontOf(l, [window windowNumber], [[q lastObject] intValue]))
            [window orderWindow:NSWindowBelow relativeTo:[[q lastObject] intValue]];
    }
    if (!front) return;
    a = [[a retain] autorelease];
    [shown release];
    shown = [a copy];
    [self writeToFifo:[@"!show " stringByAppendingString:a]];
    [self writeToFifo:[@"!front " stringByAppendingString:a]];
}

// Force Quit: asks first, then ends Classic without letting its applications save.
- (IBAction)forceStop:(id)sender {
    /* the question goes away by itself when Classic ends in the meantime: while it is there, the Classic subsystem
     * opens nothing */
    static BOOL asking;
    NSWindow *w;
    NSModalSession m;
    NSInteger r;
    if (asking || !RunningTBE()) {
        if (!asking) [self refresh:nil];
        return;
    }
    asking = YES;
    w = NSGetAlertPanel(
        @"Force Classic to quit?", @"Open documents that are not saved will be lost.", @"Force Quit", @"Cancel", nil);
    [NSApp activateIgnoringOtherApps:YES];
    m = [NSApp beginModalSessionForWindow:w];
    while ((r = [NSApp runModalSession:m]) == NSRunContinuesResponse && RunningTBE())
        [[NSRunLoop currentRunLoop] runMode:NSModalPanelRunLoopMode
                                 beforeDate:[NSDate dateWithTimeIntervalSinceNow:.2]];
    [NSApp endModalSession:m];
    [w orderOut:nil];
    NSReleaseAlertPanel(w);
    asking = NO;
    if (r != NSAlertDefaultReturn) {
        questionTries = 3;
        [self refresh:nil];
        return;
    }
    /* (which also starts it again for Restart) */
    stopping = YES;
    [self killTBE];
    [self refresh:nil];
}

/* ---- Dock icons for Mac OS 9 applications (10.5 has no CPS child processes, so each gets a small proxy app) ---- */
/* The document types a Mac OS 9 application declares (its FREF resources), so its Dock icon accepts them when
   dropped, and it is offered in Open With. Rank Alternate: Mac OS X applications come first unless the user chooses it.
 */
static NSArray *DocTypesFor(NSString *path) {
    /* files made by Mac OS X mostly have no type: the name tells */
    static const struct {
        const char *type, *ext;
    } known[] = {{"TEXT", "txt"}, {"TEXT", "text"}, {"PICT", "pict"}, {"PICT", "pct"}, {"GIFf", "gif"}, {"JPEG", "jpg"},
        {"JPEG", "jpeg"}, {"TIFF", "tif"}, {"TIFF", "tiff"}, {"BMPf", "bmp"}, {"BMP ", "bmp"}, {"PNGf", "png"},
        {"PNG ", "png"}, {"MooV", "mov"}, {"MooV", "qt"}, {"RTF ", "rtf"}, {"PDF ", "pdf"}, {"EPSF", "eps"},
        {"AIFF", "aif"}, {"AIFF", "aiff"}, {"AIFC", "aifc"}, {"WAVE", "wav"}, {"Midi", "mid"}, {"SIT!", "sit"},
        {"SITD", "sit"}, {"SIT5", "sit"}, {"SITx", "sitx"}, {"W6BN", "doc"}, {"W8BN", "doc"}, {"WDBN", "doc"},
        {"XLS8", "xls"}, {"XLS5", "xls"}, {"CWWP", "cwk"}, {"8BPS", "psd"}, {"MPG3", "mp3"}, {"MPEG", "mpg"},
        {"SWFL", "swf"}, {0, 0}};

    NSMutableArray *exts = [NSMutableArray array];
    int k;
    NSMutableArray *types = [NSMutableArray array];
    FSRef ref;
    ResFileRefNum rf;
    SInt16 saved = CurResFile(), i, n;
    if (path && !FSPathMakeRef((const UInt8 *)[path fileSystemRepresentation], &ref, NULL) &&
        (rf = FSOpenResFile(&ref, fsRdPerm)) != -1) {
        UseResFile(rf);
        n = Count1Resources('FREF');
        for (i = 1; i <= n; i++) {
            Handle h = Get1IndResource('FREF', i);
            OSType t;
            char b[5];
            if (!h || GetHandleSize(h) < 4) continue;
            t = *(OSType *)*h; /* the Resource Manager has swapped it on Intel */
            if (t == 'APPL' || t == 'fold' || t == 'disk') continue;
            b[0] = t >> 24;
            b[1] = t >> 16;
            b[2] = t >> 8;
            b[3] = t;
            b[4] = 0;
            {
                NSString *ts = [NSString stringWithCString:b encoding:NSMacOSRomanStringEncoding];
                if (ts && ![types containsObject:ts]) [types addObject:ts];
            }
        }
        CloseResFile(rf);
        UseResFile(saved);
    }
    /* chosen by the user (setDefault:) */
    {
        NSArray *more =
            path ? [[[NSUserDefaults standardUserDefaults] dictionaryForKey:@"DocumentNames"] objectForKey:path] : nil;
        if (more) [exts addObjectsFromArray:more];
    }
    if (![types count] && ![exts count]) return [NSArray array];
    for (k = 0; known[k].type; k++) {
        NSString *x = [NSString stringWithUTF8String:known[k].ext];
        if ([types containsObject:[NSString stringWithUTF8String:known[k].type]] && ![exts containsObject:x])
            [exts addObject:x];
    }
    return [NSArray arrayWithObject:[NSDictionary dictionaryWithObjectsAndKeys:types, @"CFBundleTypeOSTypes", exts,
                                        @"CFBundleTypeExtensions", @"Viewer", @"CFBundleTypeRole", @"Alternate",
                                        @"LSHandlerRank", @"Mac OS 9 document", @"CFBundleTypeName", nil]];
}

// The small application that stands for a Mac OS 9 application in the Dock: made in Application Support, or made
// again if it is outdated. Returns the path of its program. app: PSN, creator, name, path.
- (NSString *)proxyBundleFor:(NSArray *)app {
    NSString *name = [app objectAtIndex:2], *creator = [app objectAtIndex:1];
    NSString *dir = [@"~/Library/Application Support/Behistun Subsystem for Classic/Dock" stringByExpandingTildeInPath];
    /* or 10.6 sends it what scripts tell application "Finder" */
    if ([creator isEqualToString:@"MACS"] && [name isEqualToString:@"Finder"]) {
        name = @"Mac OS 9 Finder";
        [[NSFileManager defaultManager] removeItemAtPath:[dir stringByAppendingPathComponent:@"Finder.app"] error:NULL];
    }
    NSString *safe = [[name componentsSeparatedByString:@"/"] componentsJoinedByString:@"-"];
    NSString *b = [dir stringByAppendingPathComponent:[safe stringByAppendingPathExtension:@"app"]];
    NSString *exe = [b stringByAppendingPathComponent:@"Contents/MacOS/ClassicDockProxy"];
    NSString *src = [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"ClassicDockProxy"];
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *have =
        [NSDictionary dictionaryWithContentsOfFile:[b stringByAppendingPathComponent:@"Contents/Info.plist"]];
    NSDictionary *srcAttr = [fm attributesOfItemAtPath:src error:NULL], *exeAttr = [fm attributesOfItemAtPath:exe
                                                                                                        error:NULL];
    if (!have || ([app count] > 3 && ![[have objectForKey:@"ClassicApplicationPath"] isEqual:[app objectAtIndex:3]]) ||
        !exeAttr || ![[srcAttr fileModificationDate] isEqualToDate:[exeAttr fileModificationDate]]) {
        NSMutableString *hex = [NSMutableString string];
        const char *c = [creator cStringUsingEncoding:NSMacOSRomanStringEncoding];
        int i;
        for (i = 0; c && c[i]; i++) [hex appendFormat:@"%02x", (unsigned char)c[i]];
        [fm createDirectoryAtPath:[b stringByAppendingPathComponent:@"Contents/MacOS"]
            withIntermediateDirectories:YES
                             attributes:nil
                                  error:NULL];
        [[NSDictionary dictionaryWithObjectsAndKeys:DocTypesFor([app count] > 3 ? [app objectAtIndex:3] : nil),
            @"CFBundleDocumentTypes", [app count] > 3 ? [app objectAtIndex:3] : @"", @"ClassicApplicationPath", name,
            @"CFBundleName", @"ClassicDockProxy", @"CFBundleExecutable", @"APPL", @"CFBundlePackageType",
            [@"io.github.behistun.classic.dock." stringByAppendingString:hex], @"CFBundleIdentifier", @"6.0",
            @"CFBundleInfoDictionaryVersion", @"NSApplication", @"NSPrincipalClass", @"1.0", @"CFBundleVersion", @"1",
            @"LSUIElement", nil] writeToFile:[b stringByAppendingPathComponent:@"Contents/Info.plist"] atomically:YES];
        [fm removeItemAtPath:exe error:NULL];
        [fm copyItemAtPath:src toPath:exe error:NULL];
        [fm setAttributes:[NSDictionary dictionaryWithObject:[srcAttr fileModificationDate]
                                                      forKey:NSFileModificationDate]
             ofItemAtPath:exe
                    error:NULL];
        LSRegisterURL((CFURLRef)[NSURL fileURLWithPath:b], true);
    }
    return exe;
}

// Starts a Dock stand-in for each open Mac OS 9 application and ends those whose application has quit. A stand-in
// that was force quit ends its application, too.
- (void)syncProxies:(BOOL)ready {
    NSArray *apps = ready ? ClassicApps() : [NSArray array];
    NSMutableSet *live = [NSMutableSet set];
    NSEnumerator *e = [apps objectEnumerator];
    NSArray *f;
    NSString *k;
    if (!proxies) proxies = [[NSMutableDictionary alloc] init];
    if ([[NSUserDefaults standardUserDefaults] boolForKey:@"NoDockIcons"])
        apps = [NSArray array], e = [apps objectEnumerator];
    while ((f = [e nextObject])) {
        NSString *p = [f objectAtIndex:0];
        NSTask *t = [proxies objectForKey:p];
        [live addObject:p];
        if (t && [t isRunning]) continue;
        /* it exited by itself (application quit); do not restart it. Ended by Force Quit: end the application too */
        if (t) {
            if (([t terminationStatus] == SIGKILL || [t terminationStatus] == SIGTERM) && ![killed containsObject:p]) {
                if (!killed) killed = [[NSMutableSet alloc] init];
                [killed addObject:p];
                [self writeToFifo:[@"!kill " stringByAppendingString:p]];
            }
            continue;
        }
        [killed removeObject:p];
        t = [[[NSTask alloc] init] autorelease];
        [t setLaunchPath:[self proxyBundleFor:f]];
        [t setArguments:[NSArray arrayWithObjects:@"-classicpsn", p, @"-path",
                            [f count] > 3 ? [f objectAtIndex:3] : @"", nil]];
        NS_DURING[t launch];
        [proxies setObject:t forKey:p];
        NS_HANDLER NS_ENDHANDLER
    }
    e = [[proxies allKeys] objectEnumerator];
    while ((k = [e nextObject]))
        if (![live containsObject:k]) {
            NSTask *t = [proxies objectForKey:k];
            if ([t isRunning]) [t terminate];
            [proxies removeObjectForKey:k];
        }
}

/* ---- commands from Classic.prefPane / Classic.menu (via the Classic subsystem UI shim) ---- */
- (void)remoteStart:(NSNotification *)n {
    if (!RunningTBE()) [self launchTBE];
}

/* the size of the disk image that Mac OS 9 is on */
- (void)resizeDisk {
    NSString *e;
    [status setStringValue:@"Changing the size of the Mac OS 9 disk\u2026"];
    [self layoutText];
    [window displayIfNeeded];
    e = ResizeMac9Disk(resizeTo);
    resizeTo = 0;
    [NSApp activateIgnoringOtherApps:YES];
    if ([e length])
        NSRunAlertPanel(@"The size wasn\u2019t changed.", @"%@", @"OK", nil, nil, e);
    else {
        NSArray *d = Mac9Disk();
        NSRunAlertPanel(@"Mac OS 9 Disk Resized", @"\u201c%@\u201d now has a maximum size of %.0f GB.", @"OK", nil, nil,
            [[d objectAtIndex:1] lastPathComponent], [[d objectAtIndex:2] doubleValue] / 1048576);
    }
}

// File > Mac OS 9 Disk Size: asks for the new size and changes it, stopping Classic before and starting it again
// after if it is running.
- (IBAction)diskSize:(id)sender {
    NSArray *d = Mac9Disk();
    NSAlert *al = [[[NSAlert alloc] init] autorelease];
    NSPopUpButton *b;
    int now;
    BOOL run = RunningTBE() != 0;
    [NSApp activateIgnoringOtherApps:YES];
    if (stopping) {
        NSBeep();
        return;
    }
    if (!d) {
        NSRunAlertPanel(@"This Mac OS 9 isn\u2019t on a disk image.",
            @"Only the size of a disk image can be changed, such as the one Classic Setup makes.", @"OK", nil, nil);
        return;
    }
    now = (int)([[d objectAtIndex:2] doubleValue] / 1048576 + 0.5);
    [al setMessageText:[NSString stringWithFormat:@"How large should \u201c%@\u201d be?",
                           [[d objectAtIndex:1] lastPathComponent]]];
    [al setInformativeText:
            [NSString stringWithFormat:
                    @"It is currently %d GB. Existing files are kept, and the disk image only uses as much space on your Mac as the files inside it.%@",
                now, run ? @" Classic will stop first so applications can save their documents, then restart." : @""]];
    b = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 120, 26) pullsDown:NO] autorelease];
    FillSizes(b, now);
    [al setAccessoryView:b];
    [al addButtonWithTitle:@"Change Size"];
    [al addButtonWithTitle:@"Cancel"];
    if ([al runModal] != NSAlertFirstButtonReturn || [[b selectedItem] tag] == now) return;
    resizeTo = [[b selectedItem] tag];
    restartAfterStop = run;
    if (run) [self stop:nil];
    if (!RunningTBE()) {
        stopping = NO;
        if (resizeTo) [self resizeDisk];
        if (restartAfterStop) {
            restartAfterStop = NO;
            [self launchTBE];
        }
        [self refresh:nil];
    }
}

- (void)remoteStop:(NSNotification *)n {
    restartAfterStop = NO;
    [self stop:nil];
}

- (void)remoteRestart:(NSNotification *)n {
    if (!RunningTBE()) {
        [self launchTBE];
        return;
    }
    restartAfterStop = YES;
    [self stop:nil];
    if (!RunningTBE()) {
        restartAfterStop = NO;
        [self launchTBE];
    }
}

- (void)remoteForceQuit:(NSNotification *)n {
    stopping = NO;
    restartAfterStop = NO;
    [self killTBE];
    [self refresh:nil];
}

/* Dock menu: the running Mac OS 9 applications (they have no Dock icons of their own on 10.5) */
- (NSMenu *)applicationDockMenu:(NSApplication *)app {
    NSMenu *m = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    NSEnumerator *e = [ClassicApps() objectEnumerator];
    NSArray *f;
    while ((f = [e nextObject])) {
        NSMenuItem *it = [m addItemWithTitle:[f objectAtIndex:2] action:@selector(bringToFront:) keyEquivalent:@""];
        [it setTarget:self];
        [it setRepresentedObject:[f objectAtIndex:0]];
    }
    if ([m numberOfItems]) [m addItem:[NSMenuItem separatorItem]];
    [[m addItemWithTitle:@"Open Mac OS 9 Finder Window" action:@selector(finderWindow:)
           keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Open in Classic\u2026" action:@selector(openDocument:) keyEquivalent:@""] setTarget:self];
    return m;
}

- (IBAction)bringToFront:(id)sender {
    [self writeToFifo:[@"!front " stringByAppendingString:[sender representedObject]]];
}

- (BOOL)writeToFifo:(NSString *)path {
    int fd = open([FifoPath() fileSystemRepresentation], O_WRONLY | O_NONBLOCK);
    NSData *d;
    BOOL ok;
    if (fd < 0) return NO;
    d = [[path stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    ok = write(fd, [d bytes], [d length]) == (ssize_t)[d length];
    close(fd);
    return ok;
}

static BOOL WarnAtStartup(void) {
    CFPropertyListRef v = CFPreferencesCopyValue(
        CFSTR("WarnAtStartup"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    BOOL w = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue(v);
    if (v) CFRelease(v);
    return w;
}

static BOOL IsClassicApp(NSString *path) {
    NSDictionary *a = [[NSFileManager defaultManager] fileAttributesAtPath:path traverseLink:YES];
    OSType t = [[a objectForKey:NSFileHFSTypeCode] unsignedLongValue];
    return ![[a fileType] isEqualToString:NSFileTypeDirectory] &&
           (t == 'APPL' || t == 'appe' || t == 'APPC' || t == 'APPD');
}

/* a Carbon application in a bundle: what Mac OS 9 runs of it */
static NSString *Inside(NSString *p) {
    NSString *c = [p stringByAppendingPathComponent:@"Contents"],
             *d = [c stringByAppendingPathComponent:@"MacOSClassic"], *n;
    NSEnumerator *e;
    NSDictionary *i;
    BOOL dir = NO;
    if (![[NSFileManager defaultManager] fileExistsAtPath:c isDirectory:&dir] || !dir) return p;
    for (e = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:d error:NULL] objectEnumerator];
        (n = [e nextObject]);)
        if (IsClassicApp([d stringByAppendingPathComponent:n])) return [d stringByAppendingPathComponent:n];
    i = [NSDictionary dictionaryWithContentsOfFile:[c stringByAppendingPathComponent:@"Info.plist"]];
    n = [i objectForKey:@"BehistunOriginalExecutable"];
    if (!n) n = [i objectForKey:@"CFBundleExecutable"];
    if (!n) n = [[p lastPathComponent] stringByDeletingPathExtension];
    n = [[c stringByAppendingPathComponent:@"MacOS"] stringByAppendingPathComponent:n];
    return IsClassicApp(n) ? n : p;
}

/* a launcher (Behistun's mkwrapper.sh) stands for the program it was made for, and can have a number of colours for it:
   those are Classic's as long as that program runs, then the ones before */
- (NSString *)programOf:(NSString *)path {
    NSString *r = [path stringByAppendingPathComponent:@"Contents"],
             *app = [[NSDictionary dictionaryWithContentsOfFile:[r stringByAppendingPathComponent:@"Info.plist"]]
                 objectForKey:@"BehistunGuestApp"],
             *env;
    NSRange c;
    if (![app isKindOfClass:[NSString class]]) return Inside(path);
    app = Inside(app);
    env = [NSString stringWithContentsOfFile:[r stringByAppendingPathComponent:@"Resources/behistun.env"]
                                    encoding:NSUTF8StringEncoding
                                       error:NULL];
    c = env ? [env rangeOfString:@"CLASSIC_COLORS="] : NSMakeRange(NSNotFound, 0);
    if (c.location != NSNotFound && [[env substringFromIndex:NSMaxRange(c)] intValue] > 0) {
        if (!colorsApp) colorsBefore = colors ? colors : 32;
        [colorsApp release];
        colorsApp = [app copy];
        colorsSeen = NO;
        colors = [[env substringFromIndex:NSMaxRange(c)] intValue];
        colorsNew = YES;
    }
    return app;
}

- (void)colorsFollow /* once a second */
{
    NSEnumerator *e = [ClassicApps() objectEnumerator];
    NSArray *f;
    BOOL on = NO;
    if (!colorsApp) return;
    while ((f = [e nextObject]))
        if ([f count] >= 4 && [[f objectAtIndex:3] isEqualToString:colorsApp]) on = YES;
    if (on)
        colorsSeen = YES;
    else if (colorsSeen) {
        [colorsApp release];
        colorsApp = nil;
        colors = colorsBefore;
        [self writeToFifo:[NSString stringWithFormat:@"!colors %d", colors]];
    }
}

// Opens files, applications and "!" commands in Classic. If Classic isn't running yet they wait in "pending" while
// it starts. One application followed by documents means those documents with that application.
- (void)openPaths:(NSArray *)files {
    NSEnumerator *e;
    NSString *p;
    NSArray *front = nil;
    unsigned napps = 0;
    NSMutableArray *paths = [NSMutableArray array];
    for (e = [files objectEnumerator]; (p = [e nextObject]);) [paths addObject:[self programOf:p]];
    /* the applications are quitting: open it once Classic has stopped and started again */
    if (stopping) {
        [pending addObjectsFromArray:paths];
        restartAfterStop = YES;
        return;
    }
    if (colorsNew && ClassicReady()) {
        colorsNew = NO;
        [self writeToFifo:[NSString stringWithFormat:@"!colors %d", colors]];
    }
    for (e = [paths objectEnumerator]; (p = [e nextObject]);)
        if (![p hasPrefix:@"!"] && IsClassicApp(p)) napps++;
    /* a Mac OS 9 application followed by documents = open those documents with that application (Open With, or
       documents dropped on its Dock icon). Several applications are just that; and what waited for Classic to start
       has been sorted out already. */
    if (!flushing && napps == 1 && [paths count] > 1 && ![[paths objectAtIndex:0] hasPrefix:@"!"] &&
        IsClassicApp([paths objectAtIndex:0])) {
        NSMutableArray *cmds = [NSMutableArray array];
        unsigned i;
        for (i = 1; i < [paths count]; i++)
            if (![[paths objectAtIndex:i] hasPrefix:@"!"])
                [cmds addObject:[NSString stringWithFormat:@"!openwith %@\t%@", [paths objectAtIndex:0],
                                    [paths objectAtIndex:i]]];
        /* for frontAfterOpen: the application to bring forward */
        front = [NSArray arrayWithObject:[paths objectAtIndex:0]];
        paths = cmds;
    }
    e = [paths objectEnumerator];
    if (!ClassicReady()) {
        /* the Classic pane's "Warn before starting Classic" (com.apple.Classic WarnAtStartup, per host) */
        /* (Classic Startup asks this itself; this is for when it is missing) */
        if (!RunningTBE() && ![pending count] && WarnAtStartup()) {
            NSAlert *al = [[[NSAlert alloc] init] autorelease];
            NSInteger r;
            [al setMessageText:@"Classic needs to start."];
            [al setInformativeText:
                    @"The item you opened needs the Classic Environment, which is not running. Do you want to start Classic now?"];
            [al addButtonWithTitle:@"Start"];
            [al addButtonWithTitle:@"Cancel"];
            [NSApp activateIgnoringOtherApps:YES];
            r = [al runModal];
            if (r != NSAlertFirstButtonReturn) {
                declinedStart = YES;
                return;
            }
        }
        [pending addObjectsFromArray:paths];
        [self launchTBE];
        return;
    }
    {
        NSMutableArray *before = [NSMutableArray array];
        NSEnumerator *ae = [ClassicApps() objectEnumerator];
        NSArray *f;
        while ((f = [ae nextObject])) [before addObject:[f objectAtIndex:0]];
        if (!front) front = paths;
        for (; (p = [e nextObject]);) {
            if (![self writeToFifo:p]) NSBeep();
            /* (waited for Classic to start) */
            if ([p hasPrefix:@"!openwith "])
                front = [front arrayByAddingObject:[[[p substringFromIndex:10] componentsSeparatedByString:@"\t"]
                                                       objectAtIndex:0]];
        }
        /* bring the Mac OS 9 application that opened them forward (instead of leaving the Classic subsystem in front)
         */
        [self performSelector:@selector(frontAfterOpen:)
                   withObject:[NSArray arrayWithObjects:front, before, [NSNumber numberWithInt:0], nil]
                   afterDelay:0.7];
    }
}

static NSString *CreatorOf(NSString *path) {
    NSDictionary *a = [[NSFileManager defaultManager] fileAttributesAtPath:path traverseLink:YES];
    OSType c = [[a objectForKey:NSFileHFSCreatorCode] unsignedLongValue];
    char b[5] = {c >> 24, c >> 16, c >> 8, c, 0};
    return c ? [NSString stringWithCString:b encoding:NSMacOSRomanStringEncoding] : nil;
}

/* Classic Startup's quitting can still bring the Finder forward just after the first application opened: put it back
 * once */
- (void)frontStay:(NSString *)cmd {
    ProcessSerialNumber fp;
    pid_t fpid = 0;
    if (GetFrontProcess(&fp) == noErr) GetProcessPID(&fp, &fpid);
    if (fpid == getpid() && ![window isKeyWindow]) [self writeToFifo:cmd];
    if (--frontChecks > 0) [self performSelector:_cmd withObject:cmd afterDelay:0.25];
}

- (void)frontCheck:(NSString *)cmd {
    ProcessSerialNumber fp;
    pid_t fpid = 0;
    if (GetFrontProcess(&fp) == noErr) GetProcessPID(&fp, &fpid);
    if (fpid && fpid != RunningTBE())
        [self writeToFifo:cmd];
    else if (--frontChecks > 0)
        [self performSelector:_cmd withObject:cmd afterDelay:0.25];
}

// Finds the Mac OS 9 application that has opened the files and brings it to the front; tries for 10 seconds. arg:
// the paths, the PSNs that were there before, the number of tries so far.
- (void)frontAfterOpen:(NSArray *)arg {
    NSArray *paths = [arg objectAtIndex:0], *before = [arg objectAtIndex:1], *apps = ClassicApps(), *f;
    int tries = [[arg objectAtIndex:2] intValue];
    NSString *hit = nil, *p;
    NSEnumerator *e;
    for (e = [apps objectEnumerator]; !hit && (f = [e nextObject]);) /* the application itself */
        if ([f count] >= 4 && [paths containsObject:[f objectAtIndex:3]]) hit = [f objectAtIndex:0];
    for (e = [apps objectEnumerator]; !hit && (f = [e nextObject]);) /* a newly launched application */
        /* (the Finder comes last when Classic starts) */
        if (![before containsObject:[f objectAtIndex:0]] && ![[f objectAtIndex:1] isEqualToString:@"MACS"])
            hit = [f objectAtIndex:0];
    /* the document's creator */
    if (!hit && tries >= 3)
        for (e = [paths objectEnumerator]; !hit && (p = [e nextObject]);) {
            NSString *c = CreatorOf(p);
            NSEnumerator *e2 = [apps objectEnumerator];
            while (c && !hit && (f = [e2 nextObject]))
                if ([[f objectAtIndex:1] isEqualToString:c]) hit = [f objectAtIndex:0];
        }
    if (hit) {
        NSString *cmd = [@"!front " stringByAppendingString:hit];
        [self writeToFifo:cmd];
        frontChecks = 24;
        [self performSelector:@selector(frontStay:) withObject:cmd afterDelay:0.5];
        if (frontAgain) {
            frontAgain = NO;
            frontChecks = 12;
            [self performSelector:@selector(frontCheck:) withObject:cmd afterDelay:0.5];
        }
        return;
    }
    if (tries < 20)
        [self performSelector:@selector(frontAfterOpen:)
                   withObject:[NSArray arrayWithObjects:paths, before, [NSNumber numberWithInt:tries + 1], nil]
                   afterDelay:0.5];
}

static NSString *ClassicApplications(void) /* where Open starts */
{
    NSEnumerator *e = [SystemFolders() objectEnumerator];
    NSString *p, *a = @"/Applications (Mac OS 9)";
    if (![[NSFileManager defaultManager] fileExistsAtPath:a])
        while ((p = [e nextObject])) {
            NSString *q =
                [[p stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"Applications (Mac OS 9)"];
            if ([[NSFileManager defaultManager] fileExistsAtPath:q]) return q;
        }
    return a;
}

- (IBAction)openDocument:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setAllowsMultipleSelection:YES];
    [op setTreatsFilePackagesAsDirectories:YES];
    [op setTitle:@"Open in Classic"];
    if ([op runModalForDirectory:ClassicApplications() file:nil types:nil] == NSOKButton)
        [self openPaths:[op filenames]];
}

/* File > Make Launcher: a program of its own in Applications/Behistun that opens the Mac OS 9 one, as Behistun makes
 * them for Mac OS X's. The original stays as it is */
- (IBAction)makeLauncher:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    NSPopUpButton *pop = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 260, 26) pullsDown:NO] autorelease];
    NSMenu *cm = [self colorsMenu];
    NSTask *t;
    NSPipe *o;
    NSString *s;
    NSRange a, b;
    NSMutableArray *args;
    [NSApp activateIgnoringOtherApps:YES];
    [cm insertItemWithTitle:@"Use Classic\u2019s Current Setting" action:nil keyEquivalent:@"" atIndex:0];
    for (NSMenuItem *i in [cm itemArray]) [i setAction:nil];
    [pop setMenu:cm];
    [op setAccessoryView:pop];
    [op setAccessoryViewDisclosed:YES];
    [op setAllowsMultipleSelection:NO];
    [op setTreatsFilePackagesAsDirectories:YES];
    [op setPrompt:@"Make Launcher"];
    [op setTitle:@"Make Launcher"];
    [op setMessage:
            @"Choose a Mac OS 9 application. Its launcher opens it with a double-click, from the Dock or from Spotlight; the application itself is not changed."];
    if ([op runModalForDirectory:ClassicApplications() file:nil types:nil] != NSOKButton) return;
    if (!IsClassicApp([op filename])) {
        NSRunAlertPanel(@"This isn\u2019t a Classic Mac OS application.", @"%@", @"OK", nil, nil,
            [[op filename] lastPathComponent]);
        return;
    }
    args =
        [NSMutableArray arrayWithObjects:[Root() stringByAppendingPathComponent:@"mkwrapper.sh"], [op filename], nil];
    if ([[pop selectedItem] tag])
        [args addObject:[NSString stringWithFormat:@"CLASSIC_COLORS=%d", (int)[[pop selectedItem] tag]]];
    t = [[[NSTask alloc] init] autorelease];
    o = [NSPipe pipe];
    [t setLaunchPath:@"/bin/bash"];
    [t setArguments:args];
    [t setStandardOutput:o];
    [t setStandardError:o];
    [t launch];
    s = [[[NSString alloc] initWithData:[[o fileHandleForReading] readDataToEndOfFile]
                               encoding:NSUTF8StringEncoding] autorelease];
    [t waitUntilExit];
    a = [s rangeOfString:@"made "];
    b = [s rangeOfString:@".app -> "];
    if ([t terminationStatus] || a.location == NSNotFound || b.location == NSNotFound) {
        NSRunAlertPanel(@"The launcher could not be made.", @"%@", @"OK", nil, nil, s);
        return;
    }
    [[NSWorkspace sharedWorkspace]
                      selectFile:[s substringWithRange:NSMakeRange(NSMaxRange(a), b.location + 4 - NSMaxRange(a))]
        inFileViewerRootedAtPath:@""];
}

/* File > Always Open Documents With: a Mac OS 9 application as the default application for a kind of document. Mac OS X
   itself doesn't offer Mac OS 9 applications any more (they are gray in Get Info > Open with > Other), so the
   application's stand-in, the one with its Dock icon, is chosen. */
- (IBAction)setDefault:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    NSString *doc, *app, *ext, *creator, *kind = nil, *b;
    CFTypeRef uti = NULL;
    FSRef r;
    OSStatus e;
    NSMutableDictionary *d;
    NSMutableArray *names;
    [NSApp activateIgnoringOtherApps:YES];
    [op setAllowsMultipleSelection:NO];
    [op setTreatsFilePackagesAsDirectories:NO];
    [op setPrompt:@"Choose"];
    [op setTitle:@"Choose a Sample Document"];
    [op setMessage:@"Choose a document of the kind that a Mac OS 9 application should open."];
    if ([op runModalForDirectory:nil file:nil types:nil] != NSOKButton) return;
    doc = [op filename];
    ext = [doc pathExtension];
    [op setTreatsFilePackagesAsDirectories:YES];
    [op setTitle:@"Choose the Mac OS 9 application"];
    [op setMessage:[NSString stringWithFormat:
                           @"Choose the Mac OS 9 application that should open documents like \u201c%@\u201d.",
                       [doc lastPathComponent]]];
    for (;;) {
        if ([op runModalForDirectory:ClassicApplications() file:nil types:nil] != NSOKButton) return;
        app = [op filename];
        creator = CreatorOf(app);
        NSDictionary *at = [[NSFileManager defaultManager] fileAttributesAtPath:app traverseLink:YES];
        if (creator && [[at fileType] isEqualToString:NSFileTypeRegular] &&
            [[at objectForKey:NSFileHFSTypeCode] unsignedLongValue] == 'APPL')
            break;
        NSRunAlertPanel(@"This isn\u2019t a Classic Mac OS application.",
            @"\u201c%@\u201d can\u2019t be used for this. Choose another one.", @"OK", nil, nil,
            [app lastPathComponent]);
    }
    [op setMessage:@""];
    [op setPrompt:nil];
    if (!FSPathMakeRef((const UInt8 *)[doc fileSystemRepresentation], &r, NULL))
        LSCopyItemAttribute(&r, kLSRolesAll, kLSItemContentType, &uti);
    LSCopyKindStringForURL((CFURLRef)[NSURL fileURLWithPath:doc], (CFStringRef *)&kind);
    if (!uti) {
        NSRunAlertPanel(@"macOS doesn\u2019t know what kind of document that is.",
            @"Give it a name with an extension and try again.", @"OK", nil, nil);
        return;
    }
    if (NSRunAlertPanel([NSString stringWithFormat:@"Always open documents like \u201c%@\u201d with %@?",
                            [doc lastPathComponent], [app lastPathComponent]],
            @"This changes the default application for all documents of the kind \u201c%@\u201d%@. To change it back, choose another application in the document's Info window in the Finder, and click Change All.",
            @"Always Open", @"Cancel", nil, kind ? kind : @"Document",
            [ext length] ? [NSString stringWithFormat:@" with a name that ends in .%@", ext] : @"") !=
        NSAlertDefaultReturn) {
        CFRelease(uti);
        [kind release];
        return;
    }
    [kind release];
    if ([ext length]) {
        d = [NSMutableDictionary
            dictionaryWithDictionary:[[NSUserDefaults standardUserDefaults] dictionaryForKey:@"DocumentNames"]];
        names = [NSMutableArray arrayWithArray:[d objectForKey:app]];
        if (![names containsObject:[ext lowercaseString]]) [names addObject:[ext lowercaseString]];
        [d setObject:names forKey:app];
        [[NSUserDefaults standardUserDefaults] setObject:d forKey:@"DocumentNames"];
        [[NSUserDefaults standardUserDefaults] synchronize];
    }
    b = [[[[self proxyBundleFor:[NSArray arrayWithObjects:@"", creator, [app lastPathComponent], app, nil]]
        stringByDeletingLastPathComponent] stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
    {
        NSString *pl = [b stringByAppendingPathComponent:@"Contents/Info.plist"];
        NSMutableDictionary *info = [NSMutableDictionary dictionaryWithContentsOfFile:pl];
        [info setObject:DocTypesFor(app) forKey:@"CFBundleDocumentTypes"];
        [info writeToFile:pl atomically:YES];
        LSRegisterURL((CFURLRef)[NSURL fileURLWithPath:b], true);
        e = LSSetDefaultRoleHandlerForContentType(
            uti, kLSRolesAll, (CFStringRef)[info objectForKey:@"CFBundleIdentifier"]);
    }
    CFRelease(uti);
    if (e)
        NSRunAlertPanel(
            @"The default application couldn\u2019t be changed.", @"macOS reported error %d.", @"OK", nil, nil, (int)e);
}

/* NSServices: "Open in Classic" */
- (void)openInClassic:(NSPasteboard *)pb userData:(NSString *)ud error:(NSString **)err {
    NSArray *files = [pb propertyListForType:NSFilenamesPboardType];
    if (files) [self openPaths:files];
}

- (void)application:(NSApplication *)app openFiles:(NSArray *)files {
    if (!pending) pending = [[NSMutableArray alloc] init];
    [self openPaths:files];
    [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}

- (void)applicationWillFinishLaunching:(NSNotification *)n {
    if (!pending) pending = [[NSMutableArray alloc] init];
    [self buildWindow];
}

// Listens for the pane's and the menu's commands, starts the one-second timer, then does what it was opened for:
// start Classic (at login: hidden), show Setup, or wait quietly for the pane.
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    startHidden = [NSApp isHidden];
    [NSApp setServicesProvider:self];
    system("/usr/bin/killall ClassicDockProxy >/dev/null 2>&1"); /* proxies of an earlier run; remade below */
    {
        NSDistributedNotificationCenter *dc = [NSDistributedNotificationCenter defaultCenter];
        [dc addObserver:self selector:@selector(remoteStart:) name:@"io.github.behistun.classic.start" object:nil];
        [dc addObserver:self selector:@selector(remoteStop:) name:@"io.github.behistun.classic.stop" object:nil];
        [dc addObserver:self selector:@selector(remoteRestart:) name:@"io.github.behistun.classic.restart" object:nil];
        [dc addObserver:self
               selector:@selector(remoteForceQuit:)
                   name:@"io.github.behistun.classic.forcequit"
                 object:nil];
    }
    timer = [[NSTimer scheduledTimerWithTimeInterval:1.0
                                              target:self
                                            selector:@selector(refresh:)
                                            userInfo:nil
                                             repeats:YES] retain];
    [self refresh:nil];
    ForgetClassicDomain();
    MountMacOS9();
    {
        NSArray *arg = [[NSProcessInfo processInfo] arguments];
        BOOL login = [arg containsObject:@"-atlogin"];
        /* from the agent: 10.4 passes no arguments */
        {
            struct stat st;
            const char *f = [[NSString stringWithFormat:@"/tmp/classic-%d.atlogin", (int)getuid()] UTF8String];
            if (!lstat(f, &st)) {
                if (st.st_uid == getuid() && time(NULL) - st.st_mtime < 180) login = YES;
                unlink(f);
            }
        }
        [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                            selector:@selector(remoteMenu:)
                                                                name:@"io.github.behistun.classic.menu.on"
                                                              object:nil];
        [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                            selector:@selector(remoteMenu:)
                                                                name:@"io.github.behistun.classic.menu.off"
                                                              object:nil];
        [self remotePrefs:nil];
        [[NSString stringWithFormat:@"%d", (int)getpid()] writeToFile:ListeningPath()
                                                           atomically:YES
                                                             encoding:NSASCIIStringEncoding
                                                                error:NULL];
        /* opened by the pane, or by the launch agent it makes for "Start Classic when you login" */
        if ((login || [arg containsObject:@"-quiet"]) && ClassicInstalled()) {
            if (login && MacOS9Installed()) {
                startHidden = [arg containsObject:@"-hide"];
                [self launchTBE];
            }
            startHidden = NO;
            return;
        }
    }
    if ([[[NSProcessInfo processInfo] arguments] containsObject:@"-setup"] ||
        ((!ClassicInstalled() || !MacOS9Installed()) && !declinedStart))
        [self openSetup:nil];
    else if (![[NSUserDefaults standardUserDefaults] boolForKey:@"DontStartAtLaunch"] && !declinedStart) {
        if (RunningTBE())
            [self showWindow];
        else
            [self launchTBE];
    }
    startHidden = NO;
}

static NSString *ListeningPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.listening", (int)getuid()];
}

static BOOL Pref(NSString *k) {
    [[NSUserDefaults standardUserDefaults] synchronize];
    return [[NSUserDefaults standardUserDefaults] boolForKey:k];
}

/* our pid while the icon is in the menu bar: what the pane's checkbox shows */
static NSString *MenuPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.menu", (int)getuid()];
}

- (void)applicationWillTerminate:(NSNotification *)n {
    unlink([ListeningPath() fileSystemRepresentation]);
    unlink([MenuPath() fileSystemRepresentation]);
}

- (void)remoteMenu:(NSNotification *)n /* "Show Classic status in menu bar" in the pane */
{
    [[NSUserDefaults standardUserDefaults] setBool:[[n name] hasSuffix:@".on"] forKey:@"ShowClassicMenu"];
    [self remotePrefs:nil];
}

// Shows or removes the Classic icon in the menu bar, as the setting says.
- (void)remotePrefs:(NSNotification *)n {
    BOOL on = Pref(@"ShowClassicMenu");
    if (on && !statusItem) {
        NSImage *i = [[[NSImage alloc] initWithContentsOfFile:CSICON] autorelease];
        NSMenu *m = [[[NSMenu alloc] initWithTitle:@"Classic"] autorelease];
        statusItem = [[[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength] retain];
        [i setScalesWhenResized:YES];
        [i setSize:NSMakeSize(17, 17)];
        if (i)
            [statusItem setImage:i];
        else
            [statusItem setTitle:@"9"];
        [statusItem setHighlightMode:YES];
        [statusItem setToolTip:@"Classic"];
        [m setDelegate:(id)self];
        [m setAutoenablesItems:NO];
        [statusItem setMenu:m];
        [[NSString stringWithFormat:@"%d", (int)getpid()] writeToFile:MenuPath()
                                                           atomically:YES
                                                             encoding:NSASCIIStringEncoding
                                                                error:NULL];
    } else if (!on && statusItem) {
        unlink([MenuPath() fileSystemRepresentation]);
        [[NSStatusBar systemStatusBar] removeStatusItem:statusItem];
        [statusItem release];
        statusItem = nil;
    }
}

/* the Apple Menu Items folder, as in 10.4's Classic menu */
static void AddFolder(NSMenu *m, NSString *dir, id target, int depth) {
    NSEnumerator *e = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:NULL] objectEnumerator];
    NSString *n;
    int k = 0;
    while ((n = [e nextObject]) && k < 60) {
        NSString *p = [dir stringByAppendingPathComponent:n];
        BOOL d = NO;
        NSMenuItem *it;
        NSImage *i;
        FSRef r;
        FSCatalogInfo ci;
        Boolean isDir = false, was = false;
        if ([n hasPrefix:@"."] || [n hasPrefix:@"Icon\r"] ||
            FSPathMakeRef((const UInt8 *)[p fileSystemRepresentation], &r, NULL) ||
            FSGetCatalogInfo(&r, kFSCatInfoFinderInfo, &ci, NULL, NULL, NULL) ||
            (((FileInfo *)ci.finderInfo)->finderFlags & kIsInvisible))
            continue;
        if (FSResolveAliasFileWithMountFlags(&r, true, &isDir, &was, kResolveAliasFileNoUI) == noErr) d = isDir;
        it = [m addItemWithTitle:[n stringByReplacingOccurrencesOfString:@":" withString:@"/"]
                          action:@selector(menuOpen:)
                   keyEquivalent:@""];
        k++;
        i = [[NSWorkspace sharedWorkspace] iconForFile:p];
        [i setSize:NSMakeSize(16, 16)];
        [it setImage:i];
        [it setTarget:target];
        [it setRepresentedObject:p];
        if (d && !was && depth) {
            NSMenu *sub = [[[NSMenu alloc] initWithTitle:n] autorelease];
            [sub setAutoenablesItems:NO];
            AddFolder(sub, p, target, depth - 1);
            if ([sub numberOfItems]) [it setSubmenu:sub];
        }
    }
}

// Fills the menu bar icon's menu each time it is opened.
- (void)menuNeedsUpdate:(NSMenu *)m {
    pid_t p = RunningTBE();
    BOOL ready = ClassicReady();
    NSDictionary *d;
    NSString *sf;
    NSMenuItem *it;
    while ([m numberOfItems]) [m removeItemAtIndex:0];
    [[m addItemWithTitle:stopping ? @"Classic is stopping"
                         : ready  ? (access([[NSString stringWithFormat:@"/tmp/classic-%d.asleep", (int)getuid()]
                                               fileSystemRepresentation],
                                         F_OK)
                                            ? @"Classic is running"
                                            : @"Classic is sleeping")
                         : p      ? @"Classic is starting"
                                  : @"Classic is not running"
                  action:nil
           keyEquivalent:@""] setEnabled:NO];
    [m addItem:[NSMenuItem separatorItem]];
    [[m addItemWithTitle:p ? @"Stop Classic" : @"Start Classic"
                  action:p ? @selector(remoteStop:) : @selector(remoteStart:)
           keyEquivalent:@""] setTarget:self];
    if (p) {
        it = [m addItemWithTitle:@"Restart Classic" action:@selector(remoteRestart:) keyEquivalent:@""];
        [it setTarget:self];
        [it setEnabled:ready];
        [[m addItemWithTitle:@"Force Quit Classic" action:@selector(forceStop:) keyEquivalent:@""] setTarget:self];
    }
    [m addItem:[NSMenuItem separatorItem]];
    d = [(id)CFPreferencesCopyValue(CFSTR("SystemFolder"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser,
        kCFPreferencesCurrentHost) autorelease];
    sf = [d isKindOfClass:[NSDictionary class]] ? [d objectForKey:@"FullPath"] : nil;
    if (sf) {
        NSMenu *sub = [[[NSMenu alloc] initWithTitle:@""] autorelease];
        [sub setAutoenablesItems:NO];
        AddFolder(sub, FolderOfType(sf, 'amnu', @"Apple Menu Items"), self, 1);
        if ([sub numberOfItems]) [[m addItemWithTitle:@"Apple Menu Items" action:nil keyEquivalent:@""] setSubmenu:sub];
    }
    [[m addItemWithTitle:@"Make Launcher\u2026" action:@selector(makeLauncher:) keyEquivalent:@""] setTarget:self];
    if (ready) {
        NSMenu *cm = [self colorsMenu];
        [[cm itemWithTag:colors ? colors : 32] setState:NSOnState];
        [[m addItemWithTitle:@"Colors" action:nil keyEquivalent:@""] setSubmenu:cm];
    }
    [[m addItemWithTitle:@"Open Mac OS 9 Finder Window" action:@selector(finderWindow:)
           keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Always Open Documents With\u2026" action:@selector(setDefault:)
           keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Mac OS 9 Disk Size\u2026" action:@selector(diskSize:) keyEquivalent:@""] setTarget:self];
}

- (void)menuOpen:(id)s {
    [self openPaths:[NSArray arrayWithObject:[s representedObject]]];
}

- (IBAction)menuIcon:(id)s {
    [[NSUserDefaults standardUserDefaults] setBool:!Pref(@"ShowClassicMenu") forKey:@"ShowClassicMenu"];
    [self remotePrefs:nil];
}

- (IBAction)realFinder:(id)s /* the next time Classic starts */
{
    CFPreferencesSetValue(CFSTR("UseRealFinder"), RealFinder() ? kCFBooleanFalse : kCFBooleanTrue,
        CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSynchronize(CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
}

/* "Copying from Mac OS X to a Classic application failed." and the like: at once, and from then on */
- (IBAction)hideClipAlerts:(id)s {
    BOOL hide = !Pref(@"HideClipboardAlerts");
    [[NSUserDefaults standardUserDefaults] setBool:hide forKey:@"HideClipboardAlerts"];
    if (ClassicReady()) [self writeToFifo:hide ? @"!clipalerts 0" : @"!clipalerts 1"];
}

- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if ([i action] == @selector(menuIcon:)) [i setState:Pref(@"ShowClassicMenu") ? NSOnState : NSOffState];
    if ([i action] == @selector(realFinder:)) [i setState:RealFinder() ? NSOnState : NSOffState];
    if ([i action] == @selector(hideClipAlerts:)) [i setState:Pref(@"HideClipboardAlerts") ? NSOnState : NSOffState];
    return YES;
}

/* File > Remove Behistun Subsystem for Classic */
- (IBAction)removeAll:(id)s {
    NSTask *t;
    [NSApp activateIgnoringOtherApps:YES];
    if (NSRunAlertPanel(@"Remove Behistun Subsystem for Classic?",
            @"Classic will stop, and its files in your Library \u2014 including the Mac OS 9 disk image and everything on it \u2014 will be moved to the Trash. Shared Tiger system files remain for other users; use File \u203a Uninstall Behistun in Behistun Launcher to remove them.",
            @"Cancel", @"Remove", nil) != NSAlertAlternateReturn)
        return;
    [self killTBE];
    [self syncProxies:NO];
    t = [NSTask
        launchedTaskWithLaunchPath:@"/bin/sh"
                         arguments:[NSArray arrayWithObjects:[[[NSBundle mainBundle] resourcePath]
                                                                 stringByAppendingPathComponent:@"classic-setup"],
                                       @"remove", nil]];
    [t waitUntilExit];
    if ([t terminationStatus]) {
        NSRunAlertPanel(@"Behistun Subsystem for Classic couldn\u2019t be removed completely.",
            @"The disk with Mac OS 9 may be in use. Close what uses it and try again.", @"OK", nil, nil);
        return;
    }
    [NSApp terminate:nil];
}

- (IBAction)openSetup:(id)sender {
    [window orderOut:nil];
    [[SetupController shared] show];
}

/* like Classic on 10.4 there is no Dock icon (LSUIElement), but then no menu bar either: both while this window or
 * Setup is open (refresh: takes them away) */
- (void)showWindow {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp activateIgnoringOtherApps:YES];
    [window makeKeyAndOrderFront:nil];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app
                    hasVisibleWindows:(BOOL)v { /* opened again while Classic runs: show the control window; otherwise
                                                   just start Classic */
    if ([[SetupController shared] isOpen])
        [[SetupController shared] show];
    else if (RunningTBE())
        [self showWindow];
    else
        [self launchTBE];
    return NO;
}

/* Logging out, restarting or shutting down (loginwindow's quit event says why): let the Mac OS 9 applications quit
   first (they may ask to save), then stop Classic, as 10.4 does. An ordinary Quit leaves Classic running. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    NSTimer *t;
    if (quitWaiting) return NSTerminateLater;
    if ([[SetupController shared] isOpen] && ![[SetupController shared] mayQuit]) return NSTerminateCancel;
    if (!RunningTBE() ||
        ![[[NSAppleEventManager sharedAppleEventManager] currentAppleEvent] attributeDescriptorForKeyword:'why?'])
        return NSTerminateNow;
    if (!ClassicReady() || !OpenApp()) {
        [self killTBE];
        return NSTerminateNow;
    }
    [self quitApps];
    quitWaiting = 1;
    t = [NSTimer timerWithTimeInterval:0.5 target:self selector:@selector(quitCheck:) userInfo:nil repeats:YES];
    [[NSRunLoop currentRunLoop] addTimer:t forMode:NSModalPanelRunLoopMode];
    [[NSRunLoop currentRunLoop] addTimer:t forMode:NSDefaultRunLoopMode];
    return NSTerminateLater;
}

- (void)quitCheck:(NSTimer *)t {
    BOOL gone = !RunningTBE() || !OpenApp();
    if (!gone && ++quitWaiting < 180) {
        if (quitWaiting > 4) [self showWaiting];
        return;
    }
    [t invalidate];
    quitWaiting = 0;
    if (gone) [self killTBE];
    [NSApp replyToApplicationShouldTerminate:gone];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    return NO;
}

@end

// The menu bar of this application; it is only seen while a window is open.
static void BuildMenus(id target) {
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@""], *appm = [[NSMenu alloc] initWithTitle:@"Classic"],
           *file = [[NSMenu alloc] initWithTitle:@"File"];
    NSMenuItem *it;
    it = [bar addItemWithTitle:@"Classic" action:nil keyEquivalent:@""];
    [it setSubmenu:appm];
    [appm addItemWithTitle:@"About Behistun Subsystem for Classic"
                    action:@selector(orderFrontStandardAboutPanel:)
             keyEquivalent:@""];
    [appm addItem:[NSMenuItem separatorItem]];
    it = [appm addItemWithTitle:@"Services" action:nil keyEquivalent:@""];
    {
        NSMenu *sm = [[NSMenu alloc] initWithTitle:@"Services"];
        [it setSubmenu:sm];
        [NSApp setServicesMenu:sm];
    }
    [appm addItem:[NSMenuItem separatorItem]];
    [appm addItemWithTitle:@"Hide Behistun Subsystem for Classic" action:@selector(hide:) keyEquivalent:@"h"];
    [appm addItemWithTitle:@"Quit Behistun Subsystem for Classic" action:@selector(terminate:) keyEquivalent:@"q"];
    it = [bar addItemWithTitle:@"File" action:nil keyEquivalent:@""];
    [it setSubmenu:file];
    [[file addItemWithTitle:@"Open in Classic\u2026" action:@selector(openDocument:)
              keyEquivalent:@"o"] setTarget:target];
    [[file addItemWithTitle:@"Always Open Documents With\u2026" action:@selector(setDefault:)
              keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Make Launcher\u2026" action:@selector(makeLauncher:) keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Open Mac OS 9 Finder Window" action:@selector(finderWindow:)
              keyEquivalent:@"n"] setTarget:target];
    [[file addItemWithTitle:@"Start or Restart Classic" action:@selector(start:) keyEquivalent:@"r"] setTarget:target];
    [[file addItemWithTitle:@"Stop Classic" action:@selector(stop:) keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Force Classic to Quit" action:@selector(forceStop:) keyEquivalent:@""] setTarget:target];
    [file addItem:[NSMenuItem separatorItem]];
    [[file addItemWithTitle:@"Classic Setup\u2026" action:@selector(openSetup:) keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Mac OS 9 Disk Size\u2026" action:@selector(diskSize:)
              keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Show Classic in the Menu Bar" action:@selector(menuIcon:)
              keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Use the Mac OS 9 Finder" action:@selector(realFinder:)
              keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Hide Clipboard Alerts" action:@selector(hideClipAlerts:)
              keyEquivalent:@""] setTarget:target];
    [[file addItemWithTitle:@"Remove Behistun Subsystem for Classic\u2026"
                     action:@selector(removeAll:)
              keyEquivalent:@""] setTarget:target];
    [file addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [NSApp setMainMenu:bar];
    if ([NSApp respondsToSelector:@selector(setAppleMenu:)])
        [NSApp performSelector:@selector(setAppleMenu:) withObject:appm];
}

/* "open" hands on its environment. Opened from an installer that runs as root, TMPDIR is root's private folder; the
   Security framework can\u2019t make its temporary file there and fails (-60008) instead of asking for a password. */
static void OwnTemporaryFolder(void) {
    const char *t = getenv("TMPDIR");
    char d[PATH_MAX];
    if (t && !access(t, W_OK | X_OK)) return;
    if (confstr(_CS_DARWIN_USER_TEMP_DIR, d, sizeof d) && !access(d, W_OK | X_OK))
        setenv("TMPDIR", d, 1);
    else
        unsetenv("TMPDIR");
}

int PrintJob(const char *file); /* Print.m */

// Besides being the application, this program does three small jobs for others: "-tell NAME" posts a notification,
// "-print FILE" makes a PDF file of a print job, "-types APP FILE" writes the document types of a Mac OS 9 program.
int main(int argc, char **argv) {
    /* from the Classic pane (PowerPC), whose notifications don't get here: pass one on */
    if (argc == 3 && !strcmp(argv[1], "-tell")) {
        [[[NSAutoreleasePool alloc] init] self];
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:[NSString stringWithUTF8String:argv[2]]
                                                                       object:nil
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "-print")) return PrintJob(argv[2]);
    /* the documents a Mac OS 9 program takes, for its launcher (mkwrapper.sh) */
    if (argc == 4 && !strcmp(argv[1], "-types")) {
        [[NSAutoreleasePool alloc] init];
        return ![[NSDictionary dictionaryWithObject:DocTypesFor([NSString stringWithUTF8String:argv[2]])
                                             forKey:@"CFBundleDocumentTypes"]
            writeToFile:[NSString stringWithUTF8String:argv[3]]
             atomically:YES];
    }
    OwnTemporaryFolder();
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    ClassicController *c;
    [NSApplication sharedApplication];
    c = [[ClassicController alloc] init];
    [NSApp setDelegate:c];
    /* "defaults write io.github.behistun.classic ShowDockIcon -bool YES": a Dock icon at all times */
    if ([[NSUserDefaults standardUserDefaults] boolForKey:@"ShowDockIcon"]) {
        ProcessSerialNumber me = {0, kCurrentProcess};
        TransformProcessType(&me, kProcessTransformToForegroundApplication);
    }
    BuildMenus(c);
    [NSApp run];
    [pool release];
    return 0;
}
