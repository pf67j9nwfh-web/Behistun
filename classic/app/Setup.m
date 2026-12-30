/* Classic Setup: guides through what the Classic subsystem needs that isn't part of it - Apple's Classic
 * Environment from a Mac OS X 10.4 Tiger disc, disc image, disk or Tiger Export, and a Mac OS 9 System Folder - and
 * installs it. Opens by itself when Classic isn't installed yet, and from the Classic subsystem's window at any
 * time. The work is done by classic-setup and classic-tiger, as the user. */
#import "Setup.h"
#import <QuartzCore/QuartzCore.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <Security/Authorization.h>
#include <unistd.h>

#define BIN(n) [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:n]
#define KIT BIN(@"Tiger Export Kit")
#define MACNAME @"this Mac"
#define LAUNCHER @"io.github.behistun.launcher"
#define OS9PLACE @"a dedicated disk image"
#define LOGFILE [@"~/Library/Logs/Classic Setup.log" stringByExpandingTildeInPath]

NSString *Root(void) {
    NSString *u = [@"~/Library/Behistun" stringByExpandingTildeInPath];
    NSFileManager *m = [NSFileManager defaultManager];
    /* <root>/native/Behistun Subsystem for Classic.app */
    NSString *own =
        [[[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
    if ([m isExecutableFileAtPath:[own stringByAppendingPathComponent:@"ppcx"]]) return own;
    return [m isExecutableFileAtPath:[u stringByAppendingPathComponent:@"ppcx"]] ? u
           : [m isExecutableFileAtPath:@"/Library/Behistun/ppcx"]                ? @"/Library/Behistun"
                                                                                 : nil;
}

/* The Mac OS X that Classic runs on: Tiger\u2019s files, from the user's disc. Its own, whether Behistun\u2019s
 * subsystem for Mac OS X programs is there or not */
NSString *ClassicRoot(void) {
    NSString *r = [Root() stringByAppendingPathComponent:@"Classic"];
    return r && [[NSFileManager defaultManager] fileExistsAtPath:
                        [r stringByAppendingPathComponent:@"System/Library/CoreServices/SystemVersion.plist"]]
               ? r
               : nil;
}

NSMutableDictionary *GuestEnvironment(void) /* for what runs under ppcx */
{
    NSMutableDictionary *e = [NSMutableDictionary dictionaryWithDictionary:[[NSProcessInfo processInfo] environment]];
    NSString *r = ClassicRoot();
    if (r) [e setObject:r forKey:@"PPCX_ROOT"];
    [e setObject:@"1" forKey:@"OAH_GTB"];
    return e;
}

NSString *Support(void) {
    return [@"~/Library/Application Support/Behistun Subsystem for Classic" stringByExpandingTildeInPath];
}

#define THISAPP [[NSBundle mainBundle] bundlePath]
#define TIGER_URL @"https://archive.org/details/macosx10.4tigerretaildvd"
/* installation discs for Classic, in many languages. The first one is offered first */
#define OS9_URL @"https://archive.org/details/macos9installdisc"
#define OS9_URL2 \
    @"http://www.macintoshrepository.org/1262-mac-os-9-2-2-classic-multilingual-dvd-installer-for-panther-and-tiger"

enum { WELCOME, TIGER, MACOS9, INSTALL, DONE, NPAGES };

static NSString *kNames[NPAGES] = {@"Welcome", @"Tiger", @"Mac OS 9", @"Install", @"Done"};

BOOL ClassicInstalled(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    return ClassicRoot() &&
           [fm fileExistsAtPath:[Support() stringByAppendingPathComponent:
                                        @"Classic Startup.app/Contents/Resources/TruBlueEnvironment.orig"]];
}

#include "Folders.m"

NSString *ClassicLacksLanguage(void) {
    return MissingLanguage([Support() stringByAppendingPathComponent:@"Classic Startup.app"]);
}

NSString *Run(NSString *tool, NSArray *args) /* output of a short command */
{
    NSTask *t = [[[NSTask alloc] init] autorelease];
    NSPipe *p = [NSPipe pipe];
    NSData *d;
    if (![[NSFileManager defaultManager] isExecutableFileAtPath:tool]) return @"";
    [t setLaunchPath:tool];
    [t setArguments:args];
    [t setStandardOutput:p];
    [t setStandardError:[NSFileHandle fileHandleWithNullDevice]];
    [t setStandardInput:[NSFileHandle fileHandleWithNullDevice]];
    [t launch];
    d = [[p fileHandleForReading] readDataToEndOfFile];
    [t waitUntilExit];
    return [[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease];
}

/* the disk of the chosen System Folder, or if none is chosen, the disk image that Setup made */
void MountMacOS9(void) {
    NSString *c = ChosenSystemFolder();
    if (!c || !SystemFile(c)) Run(@"/bin/sh", [NSArray arrayWithObjects:BIN(@"classic-setup"), @"mount", c, nil]);
}

/* ---- views: the look of Behistun Setup (src/launcher/setup.m) ---- */
#define GREY [NSColor secondaryLabelColor]
#define BLUE [NSColor controlAccentColor]

static NSImage *Symbol(NSString *n) {
    return [NSImage imageWithSystemSymbolName:n accessibilityDescription:nil];
}

static NSTextField *Label(NSString *s, CGFloat size, NSFontWeight w, NSColor *c) {
    NSTextField *t = [NSTextField wrappingLabelWithString:s];
    [t setFont:[NSFont systemFontOfSize:size weight:w]];
    if (c) [t setTextColor:c];
    [t setSelectable:NO];
    return t;
}

@interface SetupBackground : NSView {
  @public
    int page;
    NSImageView *dots[NPAGES];
    NSTextField *names[NPAGES];
    NSView *rows[NPAGES];
}
- (void)update;
@end
@implementation SetupBackground

- (BOOL)isFlipped {
    return YES;
}

// The window's fixed parts: the sidebar with the icon and the list of steps, and the line above the buttons.
- (id)initWithFrame:(NSRect)r {
    int i;
    NSVisualEffectView *side;
    NSImageView *logo;
    NSTextField *t;
    NSBox *line;
    if (!(self = [super initWithFrame:r])) return nil;
    side = [[[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, 0, 240, r.size.height)] autorelease];
    [side setMaterial:NSVisualEffectMaterialSidebar];
    [side setBlendingMode:NSVisualEffectBlendingModeBehindWindow];
    [self addSubview:side];
    logo = [NSImageView imageViewWithImage:[NSApp applicationIconImage]];
    [logo setFrame:NSMakeRect(24, 458, 64, 64)];
    [side addSubview:logo];
    t = Label(@"Classic Setup", 17, NSFontWeightBold, nil);
    [t setFrame:NSMakeRect(24, 426, 200, 24)];
    [side addSubview:t];
    for (i = 0; i < NPAGES; i++) {
        rows[i] = [[[NSView alloc] initWithFrame:NSMakeRect(14, 372 - 38 * i, 212, 32)] autorelease];
        [rows[i] setWantsLayer:YES];
        [[rows[i] layer] setCornerRadius:7];
        [side addSubview:rows[i]];
        dots[i] = [[[NSImageView alloc] initWithFrame:NSMakeRect(10, 6, 20, 20)] autorelease];
        [rows[i] addSubview:dots[i]];
        names[i] = Label(kNames[i], 13, NSFontWeightMedium, nil);
        [names[i] setFrame:NSMakeRect(38, 7, 170, 18)];
        [rows[i] addSubview:names[i]];
    }
    line = [[[NSBox alloc] initWithFrame:NSMakeRect(240, 516, 620, 1)] autorelease];
    [line setBoxType:NSBoxSeparator];
    [self addSubview:line];
    return self;
}

- (void)update {
    int i;
    for (i = 0; i < NPAGES; i++) {
        BOOL cur = i == page, done = i < page;
        [dots[i] setImage:Symbol(done ? @"checkmark.circle.fill"
                                      : [NSString stringWithFormat:cur ? @"%d.circle.fill" : @"%d.circle", i + 1])];
        [dots[i] setSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:15
                                                                                        weight:NSFontWeightMedium]];
        [dots[i] setContentTintColor:done ? [NSColor systemGreenColor] : cur ? BLUE : [NSColor tertiaryLabelColor]];
        [names[i] setTextColor:cur ? [NSColor labelColor] : done ? GREY : [NSColor tertiaryLabelColor]];
        [names[i] setFont:[NSFont systemFontOfSize:13 weight:cur ? NSFontWeightSemibold : NSFontWeightRegular]];
        [[rows[i] layer]
            setBackgroundColor:cur ? [[BLUE colorWithAlphaComponent:0.14] CGColor] : [[NSColor clearColor] CGColor]];
    }
}

@end

/* a grey card with a symbol, a title and a text; as a drop zone it has a dashed border and a Choose button, and takes
 * files */
/* state: 0, 1 ok, -1 wrong */
@interface SetupCard : NSView {
  @public
    NSImageView *image;
    NSTextField *title, *text;
    NSButton *button;
    BOOL zone, hot;
    int state;
    id target;
}
- (CGFloat)arrange;
@end
@implementation SetupCard

- (BOOL)isFlipped {
    return YES;
}

- (id)initWithFrame:(NSRect)r {
    if (!(self = [super initWithFrame:r])) return nil;
    image = [[[NSImageView alloc] init] autorelease];
    [self addSubview:image];
    title = Label(@"", 13, NSFontWeightSemibold, nil);
    [self addSubview:title];
    text = Label(@"", 12, NSFontWeightRegular, GREY);
    [self addSubview:text];
    return self;
}

/* puts everything in its place; the height a card needs */
- (CGFloat)arrange {
    NSRect b = [self bounds];
    CGFloat x = zone ? 78 : 52, w = b.size.width - x - (zone ? 126 : 16),
            h1 = [title sizeThatFits:NSMakeSize(w, 400)].height,
            h2 = [[text stringValue] length] ? [text sizeThatFits:NSMakeSize(w, 400)].height : 0,
            y = zone ? floor((b.size.height - h1 - h2 - 3) / 2) : 12;
    [title setFrame:NSMakeRect(x, y, w, h1)];
    [text setFrame:NSMakeRect(x, y + h1 + 3, w, h2)];
    [image setFrame:zone ? NSMakeRect(18, (b.size.height - 48) / 2, 48, 48) : NSMakeRect(14, 12, 28, 28)];
    if (button) [button setFrame:NSMakeRect(b.size.width - 110, (b.size.height - 28) / 2, 96, 28)];
    return MAX(y + h1 + 3 + h2 + 12, 52);
}

/* i: an NSImage, or the name of a symbol */
- (void)setImage:(id)i title:(NSString *)t text:(NSString *)x state:(int)s {
    BOOL sym = [i isKindOfClass:[NSString class]];
    state = s;
    if (s < 0) {
        i = @"exclamationmark.triangle.fill";
        sym = YES;
    }
    [image setImage:sym ? Symbol(i) : i];
    [image setImageScaling:NSImageScaleProportionallyUpOrDown];
    [image
        setSymbolConfiguration:sym ? [NSImageSymbolConfiguration
                                         configurationWithPointSize:zone ? 30 : 20
                                                             weight:zone && !s ? NSFontWeightLight : NSFontWeightMedium]
                                   : nil];
    [image setContentTintColor:!sym         ? nil
                               : s < 0      ? [NSColor systemOrangeColor]
                               : zone && !s ? GREY
                               : s > 0      ? [NSColor systemGreenColor]
                                            : BLUE];
    [title setStringValue:t];
    [text setStringValue:x];
    [button setTitle:s ? @"Change\u2026" : @"Choose\u2026"];
    [self arrange];
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)r {
    NSRect b = zone ? NSInsetRect([self bounds], 1.5, 1.5) : [self bounds];
    CGFloat q = zone ? 12 : 10, d[2] = {6, 4};
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:b xRadius:q yRadius:q];
    [(hot ? [BLUE colorWithAlphaComponent:0.12]
          : [[NSColor labelColor] colorWithAlphaComponent:zone ? 0.035 : 0.045]) set];
    [p fill];
    if (!zone) return;
    if (state <= 0) [p setLineDash:d count:2 phase:0];
    [p setLineWidth:hot ? 2.5 : 1.5];
    [(hot ? BLUE : [NSColor tertiaryLabelColor]) set];
    [p stroke];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i {
    hot = YES;
    [self setNeedsDisplay:YES];
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)i {
    hot = NO;
    [self setNeedsDisplay:YES];
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)i {
    hot = NO;
    [self setNeedsDisplay:YES];
    return YES;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)i {
    NSArray *f = [[i draggingPasteboard] propertyListForType:NSFilenamesPboardType];
    if ([f count]) [target performSelector:@selector(chooseAll:) withObject:f afterDelay:0.05];
    return [f count] > 0;
}

@end

@implementation SetupController

+ (SetupController *)shared {
    static SetupController *c;
    if (!c) c = [[SetupController alloc] init];
    return c;
}

static NSImage *FileIcon(NSString *p) {
    NSImage *i = [[[[NSWorkspace sharedWorkspace] iconForFile:p] copy] autorelease];
    [i setSize:NSMakeSize(128, 128)];
    return i;
}

- (NSTextField *)label:(NSString *)s at:(CGFloat)y size:(CGFloat)sz weight:(NSFontWeight)w color:(NSColor *)c {
    NSTextField *f = Label(s, sz, w, c);
    [f setFrame:NSMakeRect(36, y, 548, [f sizeThatFits:NSMakeSize(548, 400)].height)];
    [page addSubview:f];
    return f;
}

- (NSButton *)button:(NSString *)t action:(SEL)a x:(float)right y:(float)y in:(NSView *)v { /* right-aligned at x */
    NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 100, 32)] autorelease];
    NSRect r;
    [b setTitle:t];
    [b setBezelStyle:NSRoundedBezelStyle];
    [b setFont:[NSFont systemFontOfSize:13]];
    [b setTarget:self];
    [b setAction:a];
    [b sizeToFit];
    r = [b frame];
    r.size.width += 12;
    if (r.size.width < 96) r.size.width = 96;
    r.size.height = 32;
    r.origin = NSMakePoint(right - r.size.width, y);
    [b setFrame:r];
    [v addSubview:b];
    return b;
}

/* these return where the next thing on the page goes */
- (CGFloat)card:(NSString *)symbol title:(NSString *)t text:(NSString *)x at:(CGFloat)y {
    SetupCard *c = [[[SetupCard alloc] initWithFrame:NSMakeRect(36, y, 548, 60)] autorelease];
    CGFloat h;
    [c setImage:symbol title:t text:x state:0];
    h = [c arrange];
    [c setFrameSize:NSMakeSize(548, h)];
    [page addSubview:c];
    return y + h + 8;
}

- (CGFloat)zoneAt:(CGFloat)y {
    zone = [[[SetupCard alloc] initWithFrame:NSMakeRect(36, y, 548, 104)] autorelease];
    zone->zone = YES;
    zone->target = self;
    [zone registerForDraggedTypes:[NSArray arrayWithObject:NSFilenamesPboardType]];
    zone->button = [NSButton buttonWithTitle:@"Choose\u2026" target:self action:@selector(browse:)];
    [zone addSubview:zone->button];
    [page addSubview:zone];
    return y + 104 + 12;
}

- (CGFloat)head:(NSString *)t text:(NSString *)x {
    [self label:t at:28 size:24 weight:NSFontWeightBold color:nil];
    return 70 + [self label:x at:70 size:13 weight:NSFontWeightRegular color:GREY].frame.size.height + 18;
}

// Opens the Setup window, made the first time, and shows the application in the Dock while it is open.
- (void)show {
    if (!window) {
        window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 860, 580)
                                             styleMask:NSTitledWindowMask | NSClosableWindowMask |
                                                       NSMiniaturizableWindowMask | NSWindowStyleMaskFullSizeContentView
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
        [window setTitle:@"Classic Setup"];
        [window setTitlebarAppearsTransparent:YES];
        [window setTitleVisibility:NSWindowTitleHidden];
        [window setReleasedWhenClosed:NO];
        [window setDelegate:self];
        [window center];
        back = [[SetupBackground alloc] initWithFrame:[[window contentView] frame]];
        [window setContentView:back];
        [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self
                                                               selector:@selector(mounted:)
                                                                   name:NSWorkspaceDidMountNotification
                                                                 object:nil];
        [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self
                                                               selector:@selector(unmounted:)
                                                                   name:NSWorkspaceDidUnmountNotification
                                                                 object:nil];
        images = [[NSMutableArray alloc] init];
        found = [[NSMutableArray alloc] init];
        queue = [[NSMutableArray alloc] init];
        [self go:WELCOME];
    }
    /* Dock icon and menu bar while Setup is open */
    {
        ProcessSerialNumber me = {0, kCurrentProcess};
        TransformProcessType(&me, kProcessTransformToForegroundApplication);
        SetFrontProcess(&me);
    }
    [NSApp activateIgnoringOtherApps:YES];
    [window makeKeyAndOrderFront:nil];
}

- (BOOL)isOpen {
    return [window isVisible];
}

// Changes to page n: clears the old page and makes the new one with its buttons.
- (void)go:(int)n {
    NSString *fwd = n == WELCOME   ? @"Get Started"
                    : n == INSTALL ? @"Install"
                    : n == DONE    ? @"Start Classic"
                                   : @"Continue";
    /* they went with the page */
    back->page = cur = n;
    [page removeFromSuperview];
    [nextButton removeFromSuperview];
    [backButton removeFromSuperview];
    zone = nil;
    bar = nil;
    phase = nil;
    popup = nil;
    logView = nil;
    scanSpin = nil;
    scanLabel = nil;
    page = [[[SetupPage alloc] initWithFrame:NSMakeRect(240, 36, 620, 480)] autorelease];
    [back addSubview:page];
    nextButton = [self button:fwd action:@selector(next:) x:836 y:532 in:back];
    [nextButton setKeyEquivalent:@"\r"];
    backButton = [self button:n == DONE ? @"Close" : @"Go Back"
                       action:@selector(previous:)
                            x:[nextButton frame].origin.x - 8
                            y:532
                           in:back];
    if (n == WELCOME) {
        [backButton setHidden:YES];
        if (ClassicInstalled()) {
            [backButton removeFromSuperview];
            backButton = [self button:@"Remove Behistun Subsystem for Classic\u2026"
                               action:@selector(removeAll:)
                                    x:[nextButton frame].origin.x - 8
                                    y:532
                                   in:back];
            [backButton setTarget:[NSApp delegate]];
        }
    }
    if (n == WELCOME)
        [self pageWelcome];
    else if (n == TIGER)
        [self pageTiger];
    else if (n == MACOS9)
        [self pageMacOS9];
    else if (n == INSTALL)
        [self pageInstall];
    else
        [self pageDone];
    [back update];
}

- (void)next:(id)s {
    if (cur == INSTALL) {
        [self install];
        return;
    }
    if (cur == DONE) {
        [self offer:YES];
        return;
    }
    [self go:cur + 1];
}

- (void)previous:(id)s {
    if (cur == DONE)
        [self offer:NO];
    else if (cur > 0 && !busy)
        [self go:cur - 1];
}

// Page 1: what Setup needs and what it will do.
- (void)pageWelcome {
    CGFloat y = [self
        head:@"Behistun Subsystem for Classic"
        text:
            @"This brings the Classic Environment back, so Mac OS 9 applications run next to your Mac applications on " MACNAME
            @". Setup will need two additional components from you:"];
    y = [self
         card:@"opticaldisc.fill"
        title:@"Mac OS X 10.4 Tiger (PowerPC)"
         text:
             @"The Mac OS X 10.4 Tiger (PowerPC) installation DVD or CDs, either physical copies or disc images of them (.iso, .cdr, .dmg, or .toast), another partition or disk with Mac OS X Tiger installed onto it, or an export of the needed component files from another Mac running Mac OS X 10.4 Tiger (PowerPC)."
           at:y];
    y = [self
         card:@"9.square.fill"
        title:@"A Mac OS 9 System Folder"
         text:
             @"If this Mac contains one already, Setup will attempt to automatically find it. If not, Setup can install it from a Mac OS 9 package, or you can skip this step for now."
           at:y];
    y = [self
         card:@"checkmark.shield.fill"
        title:@"macOS itself will not be modified"
         text:
             @"Tiger\u2019s files (about 900 MB) are installed in Behistun\u2019s shared folder for all users, and Mac OS 9 is stored in your home Library folder. Mac OS X 10.6 Snow Leopard is not required."
           at:y];
    [self label:@"Behistun itself contains no Apple software or source code. This takes a few minutes."
             at:y + 4
           size:12
         weight:NSFontWeightRegular
          color:[NSColor tertiaryLabelColor]];
}

/* ---- Tiger ---- */
static NSString *Version(NSString *k) {
    NSRange r = [k rangeOfString:@" "];
    return r.length ? [k substringFromIndex:r.location + 1] : @"";
}

/* of the CDs: Classic\u2019s other languages are on Disc 2 */
static BOOL Disc1(NSString *k) {
    return [k hasPrefix:@"disc1"];
}

- (NSString *)lacks {
    NSString *l;
    if (langPath) return nil;
    if (!tigerPath) return ClassicInstalled() ? ClassicLacksLanguage() : nil;
    if (!Disc1(tigerKind) && ![tigerKind hasPrefix:@"disk"]) return nil;
    if (ClassicInstalled() && !ClassicLacksLanguage()) return nil;
    l = MissingLanguage(
        [tigerKind hasPrefix:@"disk"]
            ? [tigerPath stringByAppendingPathComponent:@"System/Library/CoreServices/Classic Startup.app"]
            : @"/nowhere");
    return [l isEqualToString:@"English"] ? nil : l;
}

// Shows in the drop zone what has been chosen for Tiger (disc, disk, export, second CD) and what is still missing,
// and lists the discs found if there are several.
- (void)tigerState {
    NSString *l = [self lacks];
    unsigned i;
    if (tigerPath) {
        NSString *v = Version(tigerKind), *n = tigerName ? tigerName : [tigerPath lastPathComponent], *t;
        if (Disc1(tigerKind))
            t = langPath
                    ? @"Both Disc 1 and Disc 2 of the Mac OS X Tiger installation CDs are selected for multi-language support in Classic."
                : l ? [NSString stringWithFormat:
                              @"Disc 1 of the Mac OS X Tiger installation CDs only has Classic in English, and Mac OS 9 on this Mac is in %@. Drop Disc 2 here as well for %@ support.",
                          l, l]
                    : @"Disc 1 of the Mac OS X Tiger installation CDs, for Classic in English. Drop Disc 2 as well if your Mac OS 9 is in another language.";
        else
            t = [tigerKind hasPrefix:@"disc"]
                    ? [NSString stringWithFormat:@"Mac OS X %@ installation disc. Classic has been detected on it.", v]
                : [tigerKind hasPrefix:@"disk"]
                    ? (l ? [NSString stringWithFormat:
                                   @"A disk with Mac OS X %@. Classic has been detected on it, but not its %@ language files. Drop a Tiger DVD or CD Disc 2 as well.",
                               v, l]
                         : [NSString stringWithFormat:@"A disk with Mac OS X %@. Classic has been detected on it.", v])
                    : @"An export from a Mac with Mac OS X Tiger.";
        if (langPath && !Disc1(tigerKind))
            t = [t stringByAppendingString:@" Additional Classic languages will be taken from Tiger CD Disc 2."];
        [zone setImage:FileIcon(tigerIcon ? tigerIcon : tigerPath) title:n text:t state:1];
    } else if (langPath && ClassicRoot())
        [zone
            setImage:FileIcon(langPath)
               title:langName
                text:
                    @"Disc 2 of the Mac OS X Tiger installation CDs. Setup will add languages other than English to Classic."
               state:1];
    else if (langPath)
        [zone
            setImage:FileIcon(langPath)
               title:@"Drop Disc 1 here"
                text:
                    @"Disc 2 of the Mac OS X Tiger installation CDs (language support) is selected. Now drop Disc 1 for Classic itself."
               state:0];
    else if (l)
        [zone
            setImage:@"square.and.arrow.down.on.square"
               title:[NSString stringWithFormat:@"Drop a Tiger DVD or CD Disc 2 for %@", l]
                text:
                    [NSString stringWithFormat:
                            @"Mac OS 9 on this Mac is in %@, and Classic needs its %@ files. They are on the Tiger DVD and on CD Disc 2 (in any language).",
                        l, l]
               state:0];
    else if (ClassicRoot())
        [zone setImage:@"checkmark.circle.fill"
                 title:@"Tiger\u2019s files are already installed"
                  text:@"Just continue. To install it again, drop a Mac OS X Tiger installation disc here."
                 state:1];
    else
        [zone
            setImage:@"square.and.arrow.down.on.square"
               title:@"Drop the Mac OS X Tiger installation disc or disc image here."
                text:
                    @"The DVD or CDs, disc images of them (.iso, .cdr, .dmg, .toast), a disk with Tiger, or \u201cClassic Tiger Export.cpgz\u201d"
               state:0];
    [nextButton setEnabled:tigerPath != nil || ClassicRoot()];
    [popup removeFromSuperview];
    popup = nil;
    if ([found count] > (ClassicRoot() ? 0 : 1)) {
        popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(34, NSMaxY([zone frame]) + 6, 552, 26) pullsDown:NO];
        [popup setFont:[NSFont systemFontOfSize:12]];
        if (ClassicRoot()) {
            [[popup menu] addItemWithTitle:@"Keep the Tiger files that are installed" action:NULL keyEquivalent:@""];
        }
        for (i = 0; i < [found count]; i++) {
            NSArray *f = [found objectAtIndex:i];
            NSString *k = [f objectAtIndex:1];
            [[popup menu]
                addItemWithTitle:[NSString stringWithFormat:[k hasPrefix:@"disk"] ? @"%@: Mac OS X %@"
                                                                                  : @"%@: Mac OS X %@ install disc",
                                     [[f objectAtIndex:0] lastPathComponent], Version(k)]
                          action:NULL
                   keyEquivalent:@""];
            [[popup lastItem] setRepresentedObject:f];
            if ([[f objectAtIndex:0] isEqualToString:tigerPath]) [popup selectItem:[popup lastItem]];
        }
        if (tigerPath && ![[[popup selectedItem] representedObject] containsObject:tigerPath]) {
            [[popup menu] addItemWithTitle:[tigerPath lastPathComponent] action:NULL keyEquivalent:@""];
            [[popup lastItem] setRepresentedObject:[NSArray arrayWithObjects:tigerPath, tigerKind, nil]];
            [popup selectItem:[popup lastItem]];
        }
        [popup setTarget:self];
        [popup setAction:@selector(pickTiger:)];
        [page addSubview:popup];
    }
}

- (void)pickTiger:(id)s {
    NSArray *f = [[popup selectedItem] representedObject];
    if (f) {
        if (![[f objectAtIndex:0] isEqualToString:tigerPath]) {
            [tigerPath release];
            tigerPath = [[f objectAtIndex:0] copy];
            [tigerKind release];
            tigerKind = [[f objectAtIndex:1] copy];
            [tigerName release];
            tigerName = nil;
            [tigerIcon release];
            tigerIcon = nil;
        }
    } else {
        [tigerPath release];
        tigerPath = nil;
    }
    [self performSelector:@selector(tigerState) withObject:nil afterDelay:0];
}

- (void)found:(NSString *)p kind:(NSString *)k {
    unsigned i;
    for (i = 0; i < [found count]; i++)
        if ([[[found objectAtIndex:i] objectAtIndex:0] isEqualToString:p]) return;
    if ([k hasPrefix:@"disc"] || [k hasPrefix:@"disk"]) [found addObject:[NSArray arrayWithObjects:p, k, nil]];
}

- (void)takeLanguages:(NSString *)p name:(NSString *)n {
    [langPath release];
    langPath = [p copy];
    [langName release];
    langName = [(n ? n : [p lastPathComponent]) copy];
    if (cur == TIGER) [self tigerState];
}

- (void)unmounted:(NSNotification *)n {
    NSFileManager *m = [NSFileManager defaultManager];
    int i;
    if (busy) return;
    for (i = (int)[found count] - 1; i >= 0; i--)
        if (![m fileExistsAtPath:[[[found objectAtIndex:i] objectAtIndex:0]
                                     stringByAppendingPathComponent:@"System/Library"]])
            [found removeObjectAtIndex:i];
    if (tigerPath && ![m fileExistsAtPath:tigerPath]) {
        [tigerPath release];
        tigerPath = nil;
    }
    if (langPath && ![m fileExistsAtPath:langPath]) {
        [langPath release];
        langPath = nil;
    }
    if (cur == TIGER) [self tigerState];
}

// Page 2: the source of Tiger's Classic. Looks through the mounted disks at once.
- (void)pageTiger {
    CGFloat y = [self
        head:@"Mac OS X 10.4 Tiger"
        text:
            @"Classic is extracted from Mac OS X Tiger. Any version of Mac OS X Tiger for PowerPC Macs will work (10.4 through 10.4.11), on DVD or the 4-CD set. Intel versions of Mac OS X Tiger will not contain these files."];
    NSButton *b;
    y = [self zoneAt:y] + 38;
    [self label:@"Need the Tiger DVD?" at:y size:13 weight:NSFontWeightSemibold color:nil];
    y +=
        20 +
        [self label:
                @"The Mac OS X 10.4 Tiger Retail DVD image is archived on the Internet Archive (not affiliated with Behistun or Apple). Use a copy you have a license for."
                 at:y + 20
               size:12
             weight:NSFontWeightRegular
              color:GREY]
            .frame.size.height;
    b = [NSButton buttonWithTitle:@"Open Internet Archive" target:self action:@selector(openTigerWeb:)];
    [b setFrame:NSMakeRect(32, y + 4, 176, 28)];
    [page addSubview:b];
    b = [NSButton buttonWithTitle:@"Copy Address" target:self action:@selector(copyTigerWeb:)];
    [b setFrame:NSMakeRect(214, y + 4, 126, 28)];
    [page addSubview:b];
    y += 42;
    [self label:@"Have a Mac that runs Tiger?" at:y size:13 weight:NSFontWeightSemibold color:nil];
    y +=
        20 +
        [self label:
                @"Copy the Tiger Export Kit to it and double-click \u201cExport from Tiger.command\u201d there, then drop the \u201cClassic Tiger Export.cpgz\u201d here."
                 at:y + 20
               size:12
             weight:NSFontWeightRegular
              color:GREY]
            .frame.size.height;
    b = [NSButton buttonWithTitle:@"Show Tiger Export Kit" target:self action:@selector(showKit:)];
    [b setFrame:NSMakeRect(32, y + 4, 176, 28)];
    [page addSubview:b];
    [self tigerState];
    [self performSelector:@selector(scan) withObject:nil afterDelay:0.1];
}

- (void)openTigerWeb:(id)s {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:TIGER_URL]];
}

- (void)copyTigerWeb:(id)s {
    NSPasteboard *p = [NSPasteboard generalPasteboard];
    [p declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [p setString:TIGER_URL forType:NSStringPboardType];
}

- (void)showKit:(id)s {
    [[NSWorkspace sharedWorkspace] selectFile:KIT inFileViewerRootedAtPath:@""];
}

static NSString *CheckTiger(NSString *p) {
    NSString *k = Run(@"/bin/sh", [NSArray arrayWithObjects:BIN(@"classic-tiger"), @"check", p, nil]);
    return [k stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

/* ---- Mac OS 9 ----
   What a dropped item is good for: "use" a System Folder that stays where it is; "folder" one on a read-only disk, to
   copy; "pkg" an installer package and "arc" an archive with one, "arcf" with a System Folder (see classic-os9); "cd" a
   Mac OS 9 install CD, whose own System Folder is only for starting up from the CD; "old" a System Folder before 9.1;
   "sit" an archive that has to be unpacked first */
static NSString *CheckMacOS9(NSString *p) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableArray *a = [NSMutableArray array];
    NSString *f, *k;
    BOOL dir = NO;
    if (![fm fileExistsAtPath:p isDirectory:&dir]) return nil;
    if (dir) FindSystemFolders(p, 2, a);
    if ([a count]) {
        int v = SystemVersion(f = [a objectAtIndex:0]);
        if (v && v < 0x0910) return [@"old:" stringByAppendingString:VersionText(v)];
        if (Writable(f)) return [@"use:" stringByAppendingString:f];
        if (![fm fileExistsAtPath:[p stringByAppendingPathComponent:@"Mac OS Install"]] &&
            ![fm fileExistsAtPath:[p stringByAppendingPathComponent:@"Software Installers"]])
            return [@"folder:" stringByAppendingString:f];
    }
    k = [Run(@"/bin/bash", [NSArray arrayWithObjects:BIN(@"classic-os9"), @"look", p, nil])
        stringByTrimmingCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    if ([k hasPrefix:@"pkg:"] && ![[p pathExtension] isEqualToString:@"pkg"])
        return [@"pkg:" stringByAppendingString:PreferredPackage([k substringFromIndex:4])];
    if ([k hasPrefix:@"pkg:"] || [k hasPrefix:@"arc"] || [k hasPrefix:@"sit:"]) return k;
    return [a count] ? @"cd:" : nil;
}

/* Apple's disc has a package for each language, "CPU_MacOS9_D.pkg", which is called "Mac OS 9 (Deutsch)" inside */
static NSString *PackageTitle(NSString *p) {
    NSString *t = [[NSDictionary
        dictionaryWithContentsOfFile:[p stringByAppendingPathComponent:@"Contents/Resources/Description.plist"]]
        objectForKey:@"IFPkgDescriptionTitle"];
    return [t isKindOfClass:[NSString class]] && [t hasPrefix:@"Mac OS 9"] &&
                   [[NSFileManager defaultManager]
                       fileExistsAtPath:[p stringByAppendingPathComponent:@"Contents/Archive.pax.gz"]]
               ? t
               : nil;
}

static NSArray *LanguagePackages(NSString *p) /* the ones beside it, itself included */
{
    NSString *d = [p stringByDeletingLastPathComponent], *n;
    NSEnumerator *e = [[[[NSFileManager defaultManager] directoryContentsAtPath:d]
        sortedArrayUsingSelector:@selector(compare:)] objectEnumerator];
    NSMutableArray *a = [NSMutableArray array];
    if (!PackageTitle(p)) return a;
    while ((n = [e nextObject]))
        if ([[n pathExtension] isEqualToString:@"pkg"] && PackageTitle(n = [d stringByAppendingPathComponent:n]))
            [a addObject:n];
    return a;
}

/* the one in the language of this Mac's user, or else in English; p itself if there is neither */
static NSString *PreferredPackage(NSString *p) {
    static NSString *const k[][2] = {{@"en-US", @"US"}, {@"en", @"Z"}, {@"de", @"D"}, {@"fr", @"F"}, {@"ja", @"J"},
        {@"es", @"E"}, {@"nl", @"N"}, {@"it", @"T"}, {@"pt", @"BR"}, {@"fi", @"K"}, {@"nb", @"H"}, {@"nn", @"H"},
        {@"no", @"H"}, {@"da", @"DK"}, {@"sv", @"S"}, {@"ko", @"KH"}, {@"zh-Hant", @"TA"}, {@"zh-TW", @"TA"},
        {@"zh-HK", @"TA"}, {@"zh", @"CH"}, {@"", @"US"}, {@"", @"Z"}};
    NSArray *a = LanguagePackages(p), *l = [NSLocale preferredLanguages];
    NSString *u = [l count] ? [l objectAtIndex:0] : @"en-US";
    unsigned i, j;
    for (i = 0; i < sizeof k / sizeof *k; i++)
        if (![k[i][0] length] || [u hasPrefix:k[i][0]])
            for (j = 0; j < [a count]; j++)
                if ([[[[a objectAtIndex:j] lastPathComponent] stringByDeletingPathExtension]
                        hasSuffix:[@"_" stringByAppendingString:k[i][1]]])
                    return [a objectAtIndex:j];
    return p;
}

static NSString *Where(NSString *f) {
    return [NSString stringWithFormat:@"\u201c%@\u201d on the disk \u201c%@\u201d", [f lastPathComponent], Volume(f)];
}

// Shows in the drop zone which Mac OS 9 will be used or installed, with a pop-up menu if there are several.
- (void)os9State {
    NSArray *have = SystemFolders();
    unsigned i;
    NSString *use;
    if (!os9Path && [have count]) {
        [os9Kind release];
        os9Kind = @"use";
        os9Path = [[have objectAtIndex:0] copy];
    }
    use = os9Path && [os9Kind isEqualToString:@"use"] ? os9Path : nil;
    if (use) {
        [zone setImage:@"checkmark.circle.fill"
                 title:[VersionText(SystemVersion(use)) stringByAppendingString:@" is already there"]
                  text:[Where(use) stringByAppendingString:@". There is nothing to install, just continue."]
                 state:1];
        if (![have containsObject:use]) have = [[NSArray arrayWithObject:use] arrayByAddingObjectsFromArray:have];
    } else if (os9Path)
        [zone setImage:FileIcon(os9Path)
                 title:PackageTitle(os9Path) ? PackageTitle(os9Path) : [os9Path lastPathComponent]
                  text:[os9Kind isEqualToString:@"folder"]
                           ? [NSString stringWithFormat:@"%@, %@. Setup copies it to " OS9PLACE @".",
                                 VersionText(SystemVersion(os9Path)), Where(os9Path)]
                           : @"This has Mac OS 9 in it. Setup installs it on " OS9PLACE @"."
                 state:1];
    else
        [zone
            setImage:@"square.and.arrow.down.on.square"
               title:@"Drop Mac OS 9 here"
                text:
                    @"A Mac OS 9 install disc for Classic or an image of it (.iso), an installer package (or .zip), or a disk or folder containing a System Folder."
               state:0];
    /* never released: 10.4 still sends it a message after its action, and would crash */
    [popup removeFromSuperview];
    popup = nil;
    if (use && [have count] > 1) { /* several: choose one */
        popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(34, NSMaxY([zone frame]) + 8, 552, 26) pullsDown:NO];
        [popup setFont:[NSFont systemFontOfSize:12]];
        for (i = 0; i < [have count]; i++) {
            NSString *f = [have objectAtIndex:i];
            [[popup menu] addItemWithTitle:[NSString stringWithFormat:@"%@: %@ (%@)", Volume(f), [f lastPathComponent],
                                               VersionText(SystemVersion(f))]
                                    action:NULL
                             keyEquivalent:@""];
            [[popup lastItem] setRepresentedObject:f];
            if ([f isEqualToString:use]) [popup selectItem:[popup lastItem]];
        }
        [popup setTarget:self];
        [popup setAction:@selector(pickFolder:)];
        [page addSubview:popup];
    } else if ([os9Kind isEqualToString:@"pkg"] && [have = LanguagePackages(os9Path) count] > 1) {
        popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(34, NSMaxY([zone frame]) + 8, 552, 26) pullsDown:NO];
        [popup setFont:[NSFont systemFontOfSize:12]];
        for (i = 0; i < [have count]; i++) {
            NSString *f = [have objectAtIndex:i];
            [[popup menu] addItemWithTitle:PackageTitle(f) action:NULL keyEquivalent:@""];
            [[popup lastItem] setRepresentedObject:f];
            if ([f isEqualToString:os9Path]) [popup selectItem:[popup lastItem]];
        }
        [popup setTarget:self];
        [popup setAction:@selector(pickFolder:)];
        [page addSubview:popup];
    }
    [self os9Button];
}

- (void)os9Button {
    NSRect r = [nextButton frame];
    float right = NSMaxX(r);
    [nextButton setEnabled:YES];
    [nextButton setTitle:os9Path ? @"Continue" : @"Skip"];
    [nextButton sizeToFit];
    r = [nextButton frame];
    r.size.width = r.size.width + 12 < 96 ? 96 : r.size.width + 12;
    r.size.height = 32;
    r.origin = NSMakePoint(right - r.size.width, 532);
    [nextButton setFrame:r];
    r.origin.x -= [backButton frame].size.width + 8;
    r.size = [backButton frame].size;
    [backButton setFrame:r];
}

- (void)pickFolder:(id)s {
    NSString *f = [[popup selectedItem] representedObject];
    [os9Path release];
    os9Path = [f copy];
    [self performSelector:@selector(os9State) withObject:nil afterDelay:0];
}

// Page 3: the Mac OS 9 System Folder, one that is there or one to install.
- (void)pageMacOS9 {
    CGFloat y = [self
        head:@"Mac OS 9 System Folder"
        text:
            @"Classic starts Mac OS 9 (9.1 or later) from a System Folder on any disk. If you have one, there is nothing to do here. You can also skip this step."];
    NSButton *b;
    y = [self zoneAt:y] + 12 + 28;
    [self label:@"Don\u2019t have Mac OS 9?" at:y size:13 weight:NSFontWeightSemibold color:nil];
    y +=
        22 +
        [self label:
                @"Mac OS 9 came on the retail or software restore discs of older Macs. The Internet Archive and Macintosh Repository (not affiliated with Behistun or Apple) have discs that install it for Classic, in many languages. Drop the disc image here, there is no need to open it.\n\nIf Safari can\u2019t open a page, download the disc on another computer and copy it here."
                 at:y + 22
               size:12
             weight:NSFontWeightRegular
              color:GREY]
            .frame.size.height;
    b = [NSButton buttonWithTitle:@"Open Internet Archive" target:self action:@selector(openWeb:)];
    [b setFrame:NSMakeRect(32, y + 8, 206, 28)];
    [page addSubview:b];
    b = [NSButton buttonWithTitle:@"Copy Address" target:self action:@selector(copyWeb:)];
    [b setFrame:NSMakeRect(244, y + 8, 126, 28)];
    [page addSubview:b];
    b = [NSButton buttonWithTitle:@"Open Macintosh Repository" target:self action:@selector(openWeb:)];
    [b setTag:2];
    [b setFrame:NSMakeRect(32, y + 40, 206, 28)];
    [page addSubview:b];
    b = [NSButton buttonWithTitle:@"Copy Address" target:self action:@selector(copyWeb:)];
    [b setTag:2];
    [b setFrame:NSMakeRect(244, y + 40, 126, 28)];
    [page addSubview:b];
    /* its disk has gone */
    if (os9Path && [os9Kind isEqualToString:@"use"] && !SystemFile(os9Path)) {
        [os9Path release];
        os9Path = nil;
    }
    [self os9State];
    if (!os9Path) [self performSelector:@selector(scan) withObject:nil afterDelay:0.1];
}

- (void)openWeb:(id)s {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:[s tag] == 2 ? OS9_URL2 : OS9_URL]];
}

- (void)copyWeb:(id)s {
    NSPasteboard *p = [NSPasteboard generalPasteboard];
    [p declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [p setString:[s tag] == 2 ? OS9_URL2 : OS9_URL forType:NSStringPboardType];
}

/* ---- choosing ---- */
- (void)browse:(id)s {
    NSOpenPanel *o = [NSOpenPanel openPanel];
    [o setCanChooseDirectories:YES];
    [o setCanChooseFiles:YES];
    [o setPrompt:@"Choose"];
    [o setAllowsMultipleSelection:cur == TIGER];
    [o setMessage:
            cur == TIGER
                ? @"Choose the Mac OS X Tiger disc or its image (or both Disc 1 and Disc 2 of the CDs), a disk with Tiger, or a Tiger export."
                : @"Choose a Mac OS 9 installer package, an archive or disc image with one, or a disk or folder with a System Folder."];
    [o beginSheetForDirectory:nil
                         file:nil
                        types:nil
               modalForWindow:window
                modalDelegate:self
               didEndSelector:@selector(browsed:code:info:)
                  contextInfo:NULL];
}

- (void)browsed:(NSOpenPanel *)o code:(int)c info:(void *)i {
    if (c == NSOKButton) {
        [o orderOut:nil];
        [self chooseAll:[o filenames]];
    }
}

- (void)showScanUI:(BOOL)on {
    [scanSpin removeFromSuperview];
    scanSpin = nil;
    [scanLabel removeFromSuperview];
    scanLabel = nil;
    if (!on || !zone || (cur != TIGER && cur != MACOS9)) return;
    CGFloat sy = NSMaxY([zone frame]) + 10;
    scanSpin = [[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(36, sy, 16, 16)] autorelease];
    [scanSpin setStyle:NSProgressIndicatorSpinningStyle];
    [scanSpin setControlSize:NSSmallControlSize];
    [scanSpin startAnimation:nil];
    [page addSubview:scanSpin];
    scanLabel = [self label:(cur == TIGER ? @"Searching for Tiger installation media…" : @"Searching for Mac OS 9…")
                         at:sy - 1
                       size:12
                     weight:NSFontWeightRegular
                      color:GREY];
    NSRect r = [scanLabel frame];
    r.origin.x = 58;
    [scanLabel setFrame:r];
}

- (void)scanBg:(NSNumber *)atNum {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int at = [atNum intValue];
    NSMutableArray *hits = [NSMutableArray array];
    NSArray *vols = [[NSWorkspace sharedWorkspace] mountedLocalVolumePaths];
    NSEnumerator *e = [vols objectEnumerator];
    NSString *v;
    while ((v = [e nextObject])) {
        struct statfs f;
        if ([v isEqualToString:@"/"] || statfs([v fileSystemRepresentation], &f) || !(f.f_flags & MNT_LOCAL)) continue;
        if (at == TIGER) {
            NSString *k = CheckTiger(v);
            if ([k length]) [hits addObject:[NSArray arrayWithObjects:v, k, nil]];
        } else {
            NSString *k = CheckMacOS9(v);
            if ([self good:k]) {
                [hits addObject:[NSArray arrayWithObjects:v, k, nil]];
                break;
            }
        }
    }
    [self performSelectorOnMainThread:@selector(scanDone:)
                           withObject:[NSArray arrayWithObjects:atNum, hits, nil]
                        waitUntilDone:NO];
    [pool release];
}

// The search through the mounted disks has ended: takes the best thing found if nothing has been chosen yet. arg:
// the page it was for, what was found.
- (void)scanDone:(NSArray *)arg {
    int at = [[arg objectAtIndex:0] intValue];
    NSArray *hits = [arg objectAtIndex:1];
    unsigned i;
    scanning = NO;
    [self showScanUI:NO];
    /* the other page, or a disc that came in meanwhile */
    if (scanAgain) {
        scanAgain = NO;
        [self performSelector:@selector(scan) withObject:nil afterDelay:0];
    }
    if (busy || cur != at) return;
    if (at == TIGER) {
        for (i = 0; i < [hits count]; i++) {
            NSArray *h = [hits objectAtIndex:i];
            NSString *v = [h objectAtIndex:0], *k = [h objectAtIndex:1];
            [self found:v kind:k];
            if ([k isEqualToString:@"langs"] && !langPath && (!ClassicRoot() || ClassicLacksLanguage()))
                [self takeLanguages:v name:nil];
        }
        if (!tigerPath && [found count]) {
            unsigned b = 0;
            int n, best = -1;
            NSString *k;
            for (i = 0; i < [found count]; i++) {
                k = [[found objectAtIndex:i] objectAtIndex:1];
                n = Disc1(k) ? 1 : [k hasPrefix:@"disc"] ? 2 : 0;
                if (n > best) {
                    best = n;
                    b = i;
                }
            }
            if (!ClassicRoot() || (best == 2 && !langPath && ClassicLacksLanguage())) {
                NSArray *f = [found objectAtIndex:b];
                [self takeTiger:[f objectAtIndex:0] kind:[f objectAtIndex:1] name:nil icon:nil];
                return;
            }
        }
        [self tigerState];
    } else if (at == MACOS9 && !os9Path && [hits count]) {
        [self takeMacOS9:[[hits objectAtIndex:0] objectAtIndex:1]];
    }
}

- (void)scan /* a disc that is in already, or a partition (background thread) */
{
    if (busy || (cur != TIGER && cur != MACOS9) || (cur == MACOS9 && os9Path)) return;
    if (scanning) {
        scanAgain = YES;
        return;
    }
    scanning = YES;
    [self showScanUI:YES];
    [NSThread detachNewThreadSelector:@selector(scanBg:) toTarget:self withObject:[NSNumber numberWithInt:cur]];
}

- (void)mounted:(NSNotification *)n {
    if (!busy) [self performSelector:@selector(scan) withObject:nil afterDelay:1];
}

- (void)takeTiger:(NSString *)p kind:(NSString *)k name:(NSString *)n icon:(NSString *)i {
    [tigerPath release];
    tigerPath = [p copy];
    [tigerKind release];
    tigerKind = [k copy];
    [tigerName release];
    tigerName = [n copy];
    [tigerIcon release];
    tigerIcon = [i copy];
    [self found:p kind:k];
    if (cur == TIGER) [self tigerState];
}

- (BOOL)good:(NSString *)k {
    return [k hasPrefix:@"use:"] || [k hasPrefix:@"folder:"] || [k hasPrefix:@"pkg:"] || [k hasPrefix:@"arc"];
}

- (void)takeMacOS9:(NSString *)k {
    NSRange r = [k rangeOfString:@":"];
    [os9Kind release];
    os9Kind = [[k substringToIndex:r.location] copy];
    [os9Path release];
    os9Path = [[k substringFromIndex:r.location + 1] copy];
    if (cur == MACOS9) [self os9State];
}

- (void)wrong:(NSString *)p text:(NSString *)t {
    if (cur == TIGER) {
        [tigerPath release];
        tigerPath = nil;
    } else {
        [os9Path release];
        os9Path = nil;
    }
    [zone setImage:FileIcon(p) title:[p lastPathComponent] text:t state:-1];
}

- (void)chooseAll:(NSArray *)f {
    if (busy || ![f count]) return;
    [queue setArray:cur == TIGER ? f : [NSArray arrayWithObject:[f objectAtIndex:0]]];
    [self nextInQueue];
}

- (void)nextInQueue {
    NSString *p;
    if (busy || ![queue count]) return;
    p = [[[queue objectAtIndex:0] retain] autorelease];
    [queue removeObjectAtIndex:0];
    [self choose:p];
}

- (void)choose:(NSString *)p {
    NSString *e = [[p pathExtension] lowercaseString];
    if (busy) return;
    if ([[NSArray arrayWithObjects:@"iso", @"cdr", @"dmg", @"toast", @"img", @"dvdr", nil] containsObject:e]) {
        busy = YES;
        [nextButton setEnabled:NO];
        [backButton setEnabled:NO];
        [zone setImage:FileIcon(p) title:[p lastPathComponent] text:@"Opening the disc image\u2026" state:0];
        [NSThread detachNewThreadSelector:@selector(attach:) toTarget:self withObject:p];
    } else if (cur == MACOS9 && [[[[NSFileManager defaultManager] fileAttributesAtPath:p traverseLink:YES] fileType]
                                    isEqualToString:NSFileTypeRegular]) { /* a big archive takes a while */
        busy = YES;
        [nextButton setEnabled:NO];
        [backButton setEnabled:NO];
        [popup setEnabled:NO];
        [zone setImage:FileIcon(p)
                 title:[p lastPathComponent]
                  text:@"Looking inside. This can take a minute\u2026"
                 state:0];
        [NSThread detachNewThreadSelector:@selector(lookInside:) toTarget:self withObject:p];
    } else {
        [zone setImage:FileIcon(p) title:[p lastPathComponent] text:@"Looking inside\u2026" state:0];
        [zone display];
        [self examine:p image:nil];
    }
}

- (void)lookInside:(NSString *)p /* own thread */
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *k = CheckMacOS9(p);
    [self performSelectorOnMainThread:@selector(lookedInside:)
                           withObject:[NSArray arrayWithObjects:p, k ? k : @"", nil]
                        waitUntilDone:NO];
    [pool release];
}

- (void)lookedInside:(NSArray *)a {
    busy = NO;
    [backButton setEnabled:YES];
    [popup setEnabled:YES];
    [self os9:[a objectAtIndex:1] shown:[a objectAtIndex:0]];
}

// Opens a disk image read-only and without showing it, for at most three minutes. Returns where it is mounted, or
// nil.
static NSString *Attach(NSString *p) {
    NSString *mp = nil;
    int t;
    for (t = 0; t < 2 && !mp; t++) { /* a .toast without a header needs to be told that it is a raw image */
        NSMutableArray *a = [NSMutableArray arrayWithObjects:@"attach", @"-readonly", @"-nobrowse", @"-noautoopen",
            @"-noverify", @"-noautofsck", @"-plist", nil];
        NSDictionary *d, *q;
        NSEnumerator *e;
        NSString *o;
        if (t) {
            [a addObject:@"-imagekey"];
            [a addObject:@"diskimage-class=CRawDiskImage"];
        }
        /* not a disc; hdiutil would wait forever */
        if (t && [[[NSFileManager defaultManager] fileAttributesAtPath:p traverseLink:YES] fileSize] < 10000000) break;
        [a insertObject:@"/usr/bin/hdiutil" atIndex:0];
        [a insertObject:@"180" atIndex:0];
        [a insertObject:@"alarm shift; exec @ARGV" atIndex:0];
        [a insertObject:@"-e" atIndex:0];
        [a addObject:p];
        o = Run(@"/usr/bin/perl", a);
        d = [o length] ? [NSPropertyListSerialization propertyListFromData:[o dataUsingEncoding:NSUTF8StringEncoding]
                                                          mutabilityOption:0
                                                                    format:NULL
                                                          errorDescription:NULL]
                       : nil;
        if ([d isKindOfClass:[NSDictionary class]])
            for (e = [[d objectForKey:@"system-entities"] objectEnumerator]; (q = [e nextObject]);)
                if ([q objectForKey:@"mount-point"]) mp = [q objectForKey:@"mount-point"];
        if (!mp && [d isKindOfClass:[NSDictionary class]] && [[d objectForKey:@"system-entities"] count] &&
            (o = [[[d objectForKey:@"system-entities"] objectAtIndex:0] objectForKey:@"dev-entry"]))
            /* attached, but nothing in it that Mac OS X can mount */
            Run(@"/usr/bin/hdiutil", [NSArray arrayWithObjects:@"detach", o, nil]);
    }
    return mp;
}

- (void)attach:(NSString *)p /* own thread */
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *mp = Attach(p);
    /* a disc in Mac OS Standard format, which macOS doesn\u2019t read any more (or only its PC side): look into a copy
     */
    if (cur == MACOS9 && (!mp || ![CheckMacOS9(mp) length])) {
        NSString *c = [NSTemporaryDirectory()
                     stringByAppendingPathComponent:[[[NSProcessInfo processInfo] globallyUniqueString]
                                                        stringByAppendingPathExtension:@"dmg"]],
                 *m;
        Run([Root() stringByAppendingPathComponent:@"hfs2hfsplus"], [NSArray arrayWithObjects:p, c, nil]);
        if ((m = Attach(c))) {
            if (mp) Run(@"/usr/bin/hdiutil", [NSArray arrayWithObjects:@"detach", mp, nil]);
            mp = m;
        }
        unlink([c fileSystemRepresentation]); /* it's there until it is detached */
    }
    [self performSelectorOnMainThread:@selector(attached:)
                           withObject:[NSArray arrayWithObjects:p, mp ? mp : @"", nil]
                        waitUntilDone:NO];
    [pool release];
}

- (void)attached:(NSArray *)a {
    NSString *p = [a objectAtIndex:0], *m = [a objectAtIndex:1];
    busy = NO;
    [backButton setEnabled:YES];
    [nextButton setEnabled:YES];
    if (![m length]) {
        [self
            wrong:p
             text:
                 @"This disc image can\u2019t be opened. If it opens in the Finder, open it there; Setup will find it by itself."];
        [self keep];
        [queue removeAllObjects];
        return;
    }
    [images addObject:m];
    [self examine:m image:p];
}

- (void)keep {
    if (cur == TIGER) [nextButton setEnabled:tigerPath != nil || ClassicRoot()];
}

// Looks at something the user dropped or chose, and takes it or says why it can't be used. img: the image file that
// p is the mounted disk of, or nil.
- (void)examine:(NSString *)p image:(NSString *)img {
    NSString *shown = img ? img : p;
    if (cur == TIGER) {
        NSString *k = CheckTiger(p),
                 *v = [k rangeOfString:@" "].length ? [k substringFromIndex:[k rangeOfString:@" "].location + 1] : @"";
        if ([k hasPrefix:@"disc"] || [k hasPrefix:@"disk"] || [k isEqualToString:@"export"]) {
            [self takeTiger:p kind:k name:img ? [img lastPathComponent] : nil icon:img];
            [self performSelector:@selector(nextInQueue) withObject:nil afterDelay:0];
            return;
        }
        if ([k isEqualToString:@"langs"]) {
            [self takeLanguages:p name:[shown lastPathComponent]];
            [self performSelector:@selector(nextInQueue) withObject:nil afterDelay:0];
            return;
        }
        if ([k isEqualToString:@"cdset"]) {
            if ([queue count] || tigerPath || langPath) {
                [self tigerState];
                [self performSelector:@selector(nextInQueue) withObject:nil afterDelay:0];
                return;
            }
            [zone
                setImage:FileIcon(shown)
                   title:[shown lastPathComponent]
                    text:
                        @"This disc of the Mac OS X Tiger installation CDs does not contain Classic. Classic is on Disc 1 and additional languages are on Disc 2."
                   state:-1];
            [self keep];
            return;
        }
        [queue removeAllObjects];
        [self
            wrong:shown
             text:
                 [k hasPrefix:@"intel"]
                     ? [NSString stringWithFormat:
                               @"This Mac OS X %@ disc came with an Intel Mac. It doesn\u2019t have Classic. Please use a Tiger disc for PowerPC Macs, like the one Apple sold in stores.",
                           v]
                 : [k hasPrefix:@"wrongdisc"]
                     ? [NSString stringWithFormat:@"This is a Mac OS X %@ disc. Setup needs Mac OS X 10.4 Tiger.", v]
                 : [k hasPrefix:@"nodisk"]
                     ? [NSString stringWithFormat:@"The Mac OS X %@ there doesn\u2019t have the Classic of Tiger.", v]
                     : @"This isn\u2019t a Mac OS X 10.4 Tiger disc, a disk with Tiger, or a Tiger export."];
        [self keep];
    } else if (cur == MACOS9)
        [self os9:CheckMacOS9(p) shown:shown];
}

- (void)os9:(NSString *)k shown:(NSString *)shown {
    if ([self good:k]) {
        [self takeMacOS9:k];
        return;
    }
    [self
        wrong:shown
         text:
             [k hasPrefix:@"cd:"]
                 ? @"This is a Mac OS 9 install CD. Only a Mac that starts up from it can install it. Please use a Mac OS 9 installer package, or a System Folder that has been installed."
             : [k hasPrefix:@"old:"] ? [NSString stringWithFormat:@"This is %@. Classic needs Mac OS 9.1 or later.",
                                           [k substringFromIndex:4]]
             : [k hasPrefix:@"sit:"]
                 ? @"Please unpack this archive with StuffIt Expander or The Unarchiver first, then drop what was in it."
                 : @"There is no Mac OS 9 installer package or System Folder in this."];
    [self os9Button];
}

/* ---- installing ---- */
/* sizes for Mac OS 9's disk; s (GB) is chosen, and in the list if it isn\u2019t one of these */
void FillSizes(NSPopUpButton *b, int s) {
    static const int gb[] = {2, 4, 8, 16, 32, 64, 128};
    unsigned i;
    BOOL in = NO;
    for (i = 0; i < 7; i++) {
        if (!in && s <= gb[i]) {
            if (s < gb[i]) {
                [b addItemWithTitle:[NSString stringWithFormat:@"%d GB", s]];
                [[b lastItem] setTag:s];
            }
            in = YES;
        }
        [b addItemWithTitle:[NSString stringWithFormat:@"%d GB", gb[i]]];
        [[b lastItem] setTag:gb[i]];
    }
    if (!in) {
        [b addItemWithTitle:[NSString stringWithFormat:@"%d GB", s]];
        [[b lastItem] setTag:s];
    }
    [b selectItemWithTag:s];
}

NSArray *Mac9Disk(void) /* the disk image that Mac OS 9 is on: file, volume, size and used space in KB; or nil */
{
    NSString *c = ChosenSystemFolder();
    NSArray *a = c ? [Run(@"/bin/sh", [NSArray arrayWithObjects:BIN(@"classic-setup"), @"disk", c, nil])
                         componentsSeparatedByString:@"\n"]
                   : nil;
    return [a count] >= 4 ? a : nil;
}

NSString *ResizeMac9Disk(int gb) /* what went wrong, or nothing */
{
    return [Run(@"/bin/sh", [NSArray arrayWithObjects:BIN(@"classic-setup"), @"resize", ChosenSystemFolder(),
                                [NSString stringWithFormat:@"%d", gb], nil])
        stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

- (void)size:(id)s {
    diskGB = [[s selectedItem] tag];
}

// Page 4: what will be installed from where, and the size of the Mac OS 9 disk.
- (void)pageInstall {
    NSString *t =
        tigerPath
            ? [NSString stringWithFormat:@"From %@%@", tigerName ? tigerName : [tigerPath lastPathComponent],
                  langPath ? [NSString stringWithFormat:@" + %@", langName ? langName : [langPath lastPathComponent]]
                           : @""]
        : langPath ? [NSString stringWithFormat:@"Adding languages from %@",
                         langName ? langName : [langPath lastPathComponent]]
                   : @"Already installed. Behistun\u2019s own parts are put in place again.";
    BOOL use = os9Path && [os9Kind isEqualToString:@"use"];
    NSString *o =
        use       ? [NSString stringWithFormat:@"%@, %@", VersionText(SystemVersion(os9Path)), Where(os9Path)]
        : os9Path ? [NSString stringWithFormat:@"From %@", [os9Path lastPathComponent]]
        : MacOS9Installed()
            ? @"Already on this Mac"
            : @"Skipped. Classic can\u2019t start until this Mac has a System Folder; open Setup again when you have one.";
    CGFloat y = [self head:@"Ready to Install"
                      text:@"Setup will now install Classic. macOS itself will not be modified."];
    y = [self card:@"opticaldisc.fill" title:@"Classic Environment" text:t at:y];
    y = [self card:@"9.square.fill" title:@"Mac OS 9" text:o at:y];
    if (os9Path && !use) {
        NSPopUpButton *b = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(132, y + 4, 100, 26)
                                                       pullsDown:NO] autorelease];
        NSTextField *t;
        [self label:@"Disk size" at:y + 8 size:13 weight:NSFontWeightRegular color:nil];
        FillSizes(b, diskGB ? diskGB : 4);
        [b setTarget:self];
        [b setAction:@selector(size:)];
        [page addSubview:b];
        t = Label(@"It takes up only as much as is on it. File > Mac OS 9 Disk Size changes it later.", 11,
            NSFontWeightRegular, GREY);
        [t setFrame:NSMakeRect(240, y + 10, 350, 16)];
        [page addSubview:t];
        y += 38;
    }
    phase = [self label:@" " at:y + 8 size:13 weight:NSFontWeightMedium color:nil];
}

- (void)pageProgress {
    CGFloat y;
    NSScrollView *v;
    [[[[page subviews] copy] autorelease] makeObjectsPerformSelector:@selector(removeFromSuperview)];
    y = [self head:@"Installing Classic" text:@"This takes a few minutes. You can keep using your Mac."];
    phase = [self label:@"Preparing\u2026" at:y size:13 weight:NSFontWeightMedium color:nil];
    [[phase cell] setLineBreakMode:NSLineBreakByTruncatingTail];
    [phase setFrameSize:NSMakeSize(548, 20)];
    bar = [[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(36, y + 28, 548, 20)] autorelease];
    [bar setIndeterminate:NO];
    [bar setMaxValue:100];
    [page addSubview:bar];
    v = [[[NSScrollView alloc] initWithFrame:NSMakeRect(36, y + 62, 548, 470 - y - 62)] autorelease];
    [v setHasVerticalScroller:YES];
    [v setWantsLayer:YES];
    [[v layer] setCornerRadius:8];
    logView = [[[NSTextView alloc] initWithFrame:[v bounds]] autorelease];
    [logView setEditable:NO];
    [logView setFont:[NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular]];
    [logView setTextColor:GREY];
    [logView setBackgroundColor:[[NSColor labelColor] colorWithAlphaComponent:0.04]];
    [logView setTextContainerInset:NSMakeSize(6, 6)];
    [v setDocumentView:logView];
    [page addSubview:v];
}

/* Classic must not run while its files are replaced: offer to stop it, as the Classic pane does */
- (void)stopAnswer:(NSWindow *)w code:(int)c info:(void *)i {
    if (c != NSAlertDefaultReturn) return;
    busy = YES;
    stopTicks = 0;
    [nextButton setEnabled:NO];
    [backButton setEnabled:NO];
    [phase setStringValue:@"Stopping Classic\u2026 If an application asks to save a document, please answer it."];
    [[NSApp delegate] performSelector:@selector(stop:) withObject:nil afterDelay:0.3];
    [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(stopCheck:) userInfo:nil repeats:YES];
}

- (void)stopCheck:(NSTimer *)t {
    BOOL r = ClassicRunning();
    if (r && ++stopTicks < 270) return;
    [t invalidate];
    busy = NO;
    [nextButton setEnabled:YES];
    [backButton setEnabled:YES];
    [phase setStringValue:@""];
    if (!r) [self install];
}

// Runs classic-setup with what was chosen; output: reads what it says. Asks to stop Classic first if it is running.
- (void)install {
    if (ClassicRunning()) {
        NSBeginAlertSheet(@"Classic is running.", @"Stop Classic", @"Cancel", nil, window, self, NULL,
            @selector(stopAnswer:code:info:), NULL,
            @"Setup has to stop it before it can install. Mac OS 9 applications that are open are asked to quit first and can save their documents.");
        return;
    }
    NSArray *a = [NSArray arrayWithObjects:BIN(@"classic-setup"), @"install", tigerPath ? tigerPath : @"-",
        os9Path && ![os9Kind isEqualToString:@"use"] ? [NSString stringWithFormat:@"%@:%@", os9Kind, os9Path] : @"-",
        [NSString stringWithFormat:@"%d", diskGB ? diskGB : 4], langPath ? langPath : @"-", nil];
    [log release];
    log = [[NSMutableString alloc] init];
    [partial release];
    partial = [[NSMutableString alloc] init];
    [failure release];
    failure = nil;
    finished = NO;
    {
        NSPipe *p = [NSPipe pipe];
        NSTask *t = [[NSTask alloc] init];
        [t setLaunchPath:@"/bin/sh"];
        [t setArguments:a];
        [t setStandardOutput:p];
        [t setStandardInput:[NSFileHandle fileHandleWithNullDevice]];
        [t launch];
        out = [[p fileHandleForReading] retain];
    }
    busy = YES;
    [nextButton setEnabled:NO];
    [backButton setEnabled:NO];
    [self pageProgress];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(output:)
                                                 name:NSFileHandleReadCompletionNotification
                                               object:out];
    [out readInBackgroundAndNotify];
}

- (void)line:(NSString *)l {
    if ([l hasPrefix:@"PROGRESS "]) {
        [bar setDoubleValue:[[l substringFromIndex:9] doubleValue]];
        return;
    }
    [log appendFormat:@"%@\n", [l hasPrefix:@"SAY "] ? [@"==> " stringByAppendingString:[l substringFromIndex:4]] : l];
    [logView setString:log];
    [logView scrollToEndOfDocument:nil];
    if ([l hasPrefix:@"SAY "])
        [phase setStringValue:[[l substringFromIndex:4] stringByAppendingString:@"\u2026"]];
    else if ([l hasPrefix:@"ERROR "]) {
        if (!failure) failure = [[l substringFromIndex:6] copy];
    } else if ([l rangeOfString:@"ERROR: "].length) {
        if (!failure) failure = [[l substringFromIndex:NSMaxRange([l rangeOfString:@"ERROR: "])] copy];
    } else if ([l hasPrefix:@"OS9 "]) {
        [os9Kind release];
        os9Kind = @"use";
        [os9Path release];
        os9Path = [[l substringFromIndex:4] copy];
    } else if ([l isEqualToString:@"DONE"])
        finished = YES;
}

// Something classic-setup has written: takes it line by line. At its end goes to the last page, or says what went
// wrong.
- (void)output:(NSNotification *)n {
    NSData *d = [[n userInfo] objectForKey:NSFileHandleNotificationDataItem];
    NSRange r;
    if ([d length]) {
        NSString *s = [[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease];
        if (!s) s = [[[NSString alloc] initWithData:d encoding:NSMacOSRomanStringEncoding] autorelease];
        [partial appendString:s];
        while ((r = [partial rangeOfString:@"\n"]).length) {
            [self line:[partial substringToIndex:r.location]];
            [partial deleteCharactersInRange:NSMakeRange(0, NSMaxRange(r))];
        }
        [out readInBackgroundAndNotify];
        return;
    }
    [[NSNotificationCenter defaultCenter] removeObserver:self name:NSFileHandleReadCompletionNotification object:out];
    [out release];
    out = nil;
    busy = NO;
    if (finished) { /* on Leopard, the Finder that was restarted opens its window over ours a moment later */
        if (os9Path && [os9Kind isEqualToString:@"use"]) UseSystemFolder(os9Path);
        [self go:DONE];
        [self toFront];
        stopTicks = 0;
        doneAt = CFAbsoluteTimeGetCurrent();
        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(behind:)
                                                     name:NSApplicationDidResignActiveNotification
                                                   object:nil];
        return;
    }
    [nextButton setEnabled:YES];
    [nextButton setTitle:@"Try Again"];
    [backButton setEnabled:YES];
    [phase setStringValue:@"Not finished"];
    NSBeginAlertSheet(@"Behistun Subsystem for Classic could not be installed.", @"OK", @"Show Log", nil, window, self,
        @selector(failed:code:info:), NULL, NULL, @"%@",
        failure ? failure : @"The installation ended unexpectedly. The log has the details.");
}

- (void)behind:(NSNotification *)n {
    if (cur != DONE || CFAbsoluteTimeGetCurrent() - doneAt > 40 || ++stopTicks > 3) return;
    [self performSelector:@selector(toFront) withObject:nil afterDelay:1];
}

- (void)toFront {
    if (cur == DONE && [window isVisible]) {
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
    }
}

- (void)failed:(NSWindow *)w code:(int)c info:(void *)i {
    if (c == NSAlertAlternateReturn) [[NSWorkspace sharedWorkspace] openFile:LOGFILE withApplication:@"Console"];
}

// The last page: how to use Classic, or what it still lacks.
- (void)pageDone {
    BOOL nine = MacOS9Installed();
    NSString *lang = nine ? ClassicLacksLanguage() : nil;
    CGFloat y;
    if (lang)
        y = [self
            head:@"Classic Can\u2019t Start Yet"
            text:
                [NSString stringWithFormat:
                        @"Mac OS 9 is in %@, and Classic doesn\u2019t have its %@ files yet. Click Tiger and use a Mac OS X Tiger installation DVD for PowerPC Macs. An image of the disc will do, and it can be in any language.",
                    lang, lang]];
    else
        y = [self
            head:@"Classic is Ready"
            text:
                nine
                    ? @"Open a Mac OS 9 application and Classic will start automatically. The first time, it will ask you to update the files in the System Folder. Click Update when it does."
                    : @"Classic is installed. It can start as soon as this Mac has a Mac OS 9 System Folder. Open Classic Setup again then."];
    y = [self
         card:@"macwindow"
        title:@"Open Mac OS 9 applications"
         text:
             @"Open them from Behistun Launcher, or in Finder using Open With \u203a Behistun Subsystem for Classic (or Services \u203a Open in Classic). Each application gets its own Dock icon while running."
           at:y];
    y = [self
         card:@"externaldrive.fill"
        title:@"The Mac OS 9 disk"
         text:
             @"Mac OS 9 and its applications live on a separate disk image that you can modify freely. Disk size and other options are able to be configured in the File menu of Behistun Subsystem for Classic."
           at:y];
    y = [self
         card:@"9.square.fill"
        title:@"Classic"
         text:@"Click the 9 button in Behistun Launcher\u2019s toolbar to start or stop Classic, or to return to Setup."
           at:y];
    if (!lang && nine) {
        NSImageView *v = [NSImageView imageViewWithImage:Symbol(@"checkmark.seal.fill")];
        [v setSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:64
                                                                                  weight:NSFontWeightRegular]];
        [v setContentTintColor:[NSColor systemGreenColor]];
        [v setFrame:NSMakeRect(265, y + 8, 90, 90)];
        [page addSubview:v];
    }
    if (lang) {
        [nextButton setTitle:@"Tiger\u2026"];
        [nextButton setAction:@selector(backToTiger:)];
    }
    if (!nine) {
        [nextButton setTitle:@"Mac OS 9\u2026"];
        [nextButton setAction:@selector(backTo9:)];
    }
}

- (void)backTo9:(id)s {
    [self go:MACOS9];
}

- (void)backToTiger:(id)s {
    [tigerPath release];
    tigerPath = nil;
    [langPath release];
    langPath = nil;
    [self go:TIGER];
}

/* at the end: the other subsystem too? Behistun Launcher installs that */
- (void)offer:(BOOL)start {
    NSURL *u = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:LAUNCHER];
    NSString *root = Root();
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL allInstalled =
        root && ClassicRoot() &&
        [fm fileExistsAtPath:[root stringByAppendingPathComponent:@"System/Library/Frameworks/Carbon.framework"]] &&
        [fm fileExistsAtPath:[root stringByAppendingPathComponent:@"Leopard/System/Library/Frameworks/Carbon.framework"]];
    NSAlert *a;
    if (!u || allInstalled) {
        [self finish:start];
        return;
    }
    a = [[[NSAlert alloc] init] autorelease];
    [a setMessageText:@"Would you like to set up additional Behistun subsystems?"];
    [a setInformativeText:@"Choose Yes to return to the subsystem chooser, or No to close Setup."];
    [a addButtonWithTitle:@"Yes"];
    [a addButtonWithTitle:@"No"];
    [a beginSheetModalForWindow:window
              completionHandler:^(NSModalResponse r) {
                if (r == NSAlertFirstButtonReturn) {
                    if ([[NSRunningApplication runningApplicationsWithBundleIdentifier:LAUNCHER] count])
                        [[NSDistributedNotificationCenter defaultCenter]
                            postNotificationName:@"io.github.behistun.launcher.chooser"
                                          object:nil
                                        userInfo:nil
                              deliverImmediately:YES];
                    else
                        [NSTask launchedTaskWithLaunchPath:@"/usr/bin/open"
                                                 arguments:[NSArray arrayWithObjects:@"-b", LAUNCHER, @"--args",
                                                               @"-chooser", nil]];
                    [self finish:NO];
                } else
                    [self finish:start];
              }];
}

- (void)cleanUp {
    NSEnumerator *e = [images objectEnumerator];
    NSString *m;
    while ((m = [e nextObject])) Run(@"/usr/bin/hdiutil", [NSArray arrayWithObjects:@"detach", m, nil]);
    [images removeAllObjects];
}

/* The Classic subsystem goes back to being invisible: only a new process can leave the Dock again */
- (void)finish:(BOOL)start {
    /* (ejecting the disc takes a while) */
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [window setDelegate:nil];
    [window close];
    [CATransaction flush];
    [self cleanUp];
    if (start)
        [NSTask launchedTaskWithLaunchPath:@"/bin/sh"
                                 arguments:[NSArray arrayWithObjects:@"-c", @"sleep 1; exec /usr/bin/open \"$0\"",
                                               THISAPP, nil]];
    [NSApp terminate:nil];
}

- (BOOL)windowShouldClose:(id)w {
    if (busy) {
        NSBeginAlertSheet(@"Classic is still being installed.", @"OK", nil, nil, window, nil, NULL, NULL, NULL,
            @"Please wait until it has finished.");
        return NO;
    }
    [self performSelector:@selector(closeSoon) withObject:nil afterDelay:0];
    return NO;
}

- (BOOL)mayQuit {
    if (busy) {
        [self windowShouldClose:nil];
        return NO;
    }
    [self cleanUp];
    return YES;
}

- (void)closeSoon {
    [self finish:NO];
}

@end
@implementation SetupPage

- (BOOL)isFlipped {
    return YES;
}

@end
