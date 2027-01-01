// setup.m - Behistun Setup: the step-by-step assistant that installs what Behistun needs from Apple.
//
// Behistun runs PowerPC programs with ppcx, its native translator, on Snow Leopard's own system, which
// needs Apple files that are never part of Behistun:
//   1. Snow Leopard: a Mac OS X 10.6 install disc image (.iso / .dmg, or the disc), which the user chooses
//      (the Internet Archive has the retail DVD: a link opens it in Safari) - or an export made on a Mac
//      running Snow Leopard (the Snow Leopard Export Kit)
//   2. with a disc: Apple's 10.6.8 updates, downloaded from Apple or chosen from files the user has
//   3. optionally, Apple's PowerPC Java (downloaded from Apple, or packages the user has)
//   4. optionally, iDVD support: the PowerPC ProKit from a Mac OS X 10.5 Leopard install disc the user chooses
//      (import/leopard/import_prokit.sh; the Internet Archive has the retail 10.5.4 DVD)
// Behistun Subsystem for 64-bit Mac OS X PowerPC goes through the same assistant (rl64) with Leopard's files: a Mac OS
// X 10.5 install disc and Apple's 10.5.8 updates (import/leopard64/import_leopard.sh), and nothing of Snow Leopard's.
// The assistant never needs Terminal: files are dragged in or chosen, Apple's packages are downloaded with
// progress into ~/Behistun Downloads, and the install runs as one script with the administrator password
// asked by macOS: the disc import (/Library/Behistun/Setup/import/dvd/import_from_dvd.sh), then
// /Library/Behistun/Setup/install.sh, then the Java import and the Leopard ProKit. Opened again on a finished install,
// Snow Leopard can be kept as it is (for adding Java or iDVD support, say).
//
// Downloadable packages and web links: Contents/Resources/downloads.json (src/launcher/downloads.json).

#import <Cocoa/Cocoa.h>
#import "setup.h"

// Behistun's installer kit (install.sh, the import scripts, the runtime), which the package puts in
// /Library/Behistun/Setup. To try Setup from a source checkout without touching the system install,
// start the Launcher's executable with BEHISTUN_SETUP_KIT=<the repository> and
// BEHISTUN_SETUP_TEST_ROOT=<an empty folder>: Setup then installs into that folder, as this user,
// without asking for a password.
static NSString *RLEnvString(const char *name) {
    const char *v = getenv(name);
    return v && *v ? @(v) : nil;
}

#define kSetupDir (RLEnvString("BEHISTUN_SETUP_KIT") ?: @"/Library/Behistun/Setup")

/// an export kit the package installed: in /Library/Behistun/Export Kits (packages before December 12:
/// /Applications/Behistun), else the same scripts in the Setup kit
static NSString *rlExportKit(NSString *name, NSString *setupSub) {
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *d in @[ @"/Library/Behistun/Export Kits", @"/Applications/Behistun" ]) {
        NSString *k = [d stringByAppendingPathComponent:name];
        if ([fm fileExistsAtPath:k]) return k;
    }
    return [kSetupDir stringByAppendingPathComponent:setupSub];
}

static NSString *RLTestRoot(void) {
    return RLEnvString("BEHISTUN_SETUP_TEST_ROOT");
}

/// where Setup installs: /Library/Behistun (every user), or the test root
static NSString *RLInstallRoot(void) {
    return RLTestRoot() ?: @"/Library/Behistun";
}

static NSString *RLDownloadsDir(void) {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Behistun Downloads"];
}

static NSString *RLFormatBytes(long long b) {
    return [NSByteCountFormatter stringFromByteCount:b countStyle:NSByteCountFormatterCountStyleFile];
}

static NSDictionary *RLDownloadsInfo(void) {
    static NSDictionary *d;
    if (!d) {
        NSData *j = [NSData dataWithContentsOfFile:[[NSBundle mainBundle] pathForResource:@"downloads" ofType:@"json"]];
        d = j ? [NSJSONSerialization JSONObjectWithData:j options:0 error:nil] : @{};
    }
    return d;
}

static NSURL *RLLink(NSString *key) {
    NSString *s = RLDownloadsInfo()[@"links"][key];
    return s ? [NSURL URLWithString:s] : nil;
}

/// what the assistant installs: the subsystem for 64-bit PowerPC, from a Leopard disc, or the one for 32-bit PowerPC,
/// from Snow Leopard's
static BOOL rl64;
#define kOS (rl64 ? @"Leopard" : @"Snow Leopard")
#define kUpdateGroup (rl64 ? @"leopardupdates" : @"slupdates")

/// the updates a disc needs, in the order they are applied: [{name, size, url}]
static NSArray<NSDictionary *> *RLUpdateFiles(void) {
    return RLDownloadsInfo()[kUpdateGroup][@"files"] ?: @[];
}

static long long RLGroupSize(NSString *group) {
    long long t = 0;
    for (NSDictionary *f in RLDownloadsInfo()[group][@"files"]) t += [f[@"size"] longLongValue];
    return t;
}

// ---- what a dropped file is ---------------------------------------------------------------------------
typedef NS_ENUM(NSInteger, RLSource) { RLSourceNone, RLSourceSLExport, RLSourceSLDisc, RLSourceJava, RLSourceUnknown };

/// a Leopard Export Kit export (Behistun-Leopard-ProKit.zip, or the folder it unzips to)?
static BOOL rlIsLeopardExport(NSString *path, BOOL dir) {
    NSFileManager *fm = [NSFileManager defaultManager];
    if (dir)
        return [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"export-info.txt"]] &&
               [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"ProKit.framework"]];
    if (![path.pathExtension.lowercaseString isEqualToString:@"zip"]) return NO;
    NSTask *t = [NSTask new];
    NSPipe *p = [NSPipe pipe];
    t.launchPath = @"/usr/bin/zipinfo";
    t.arguments = @[ @"-1", path ];
    t.standardOutput = p;
    t.standardError = [NSFileHandle fileHandleWithNullDevice];
    @try {
        [t launch];
    } @catch (NSException *e) { return NO; }
    NSData *d = [p.fileHandleForReading readDataToEndOfFile];
    [t waitUntilExit];
    NSString *s = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] ?: @"";
    for (NSString *l in [s componentsSeparatedByString:@"\n"])
        if ([l isEqualToString:@"export-info.txt"] || [l hasSuffix:@"/export-info.txt"]) return YES;
    return NO;
}

/// does a .tar.gz list one of these names in its first maxLines entries?
static BOOL rlTarHas(NSString *path, NSArray<NSString *> *names, NSUInteger maxLines) {
    NSTask *t = [NSTask new];
    NSPipe *p = [NSPipe pipe];
    t.launchPath = @"/usr/bin/tar";
    t.arguments = @[ @"tzf", path ];
    t.standardOutput = p;
    t.standardError = [NSFileHandle fileHandleWithNullDevice];
    @try {
        [t launch];
    } @catch (NSException *e) { return NO; }
    NSFileHandle *h = p.fileHandleForReading;
    NSMutableData *buf = [NSMutableData data];
    NSUInteger lines = 0;
    BOOL found = NO;
    while (!found) {
        NSData *d = [h availableData];
        if (!d.length) break;
        [buf appendData:d];
        NSString *s = [[NSString alloc] initWithData:buf encoding:NSUTF8StringEncoding] ?: @"";
        NSArray *ls = [s componentsSeparatedByString:@"\n"];
        for (NSUInteger i = 0; i + 1 < ls.count; i++) {
            NSString *l = [ls[i] hasPrefix:@"./"] ? [ls[i] substringFromIndex:2] : ls[i];
            for (NSString *n in names)
                if ([l isEqualToString:n] || [l hasPrefix:[n stringByAppendingString:@"/"]]) {
                    found = YES;
                    break;
                }
            if (found || ++lines > maxLines) break;
        }
        if (lines > maxLines) break;
        buf = [[[ls lastObject] dataUsingEncoding:NSUTF8StringEncoding] mutableCopy];
    }
    if (t.isRunning) [t terminate];
    return found;
}

// (main.m)
NSString *rlRun(NSString *tool, NSArray<NSString *> *args, int *status);
id rlPlist(NSString *s);
NSArray<NSString *> *rlMountPoints(NSDictionary *img);

/// is this mounted disc a Snow Leopard (rl64: Leopard) install disc? (import_from_dvd.sh needs the same two packages;
/// Tiger's and Leopard's discs have them too)
static BOOL rlIsSLDisc(NSString *vol) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *sv = [NSDictionary dictionaryWithContentsOfFile:
            [vol stringByAppendingPathComponent:@"System/Library/CoreServices/SystemVersion.plist"]];
    return [sv[@"ProductVersion"] hasPrefix:rl64 ? @"10.5" : @"10.6"] &&
           [fm fileExistsAtPath:[vol stringByAppendingPathComponent:@"System/Installation/Packages/BaseSystem.pkg"]] &&
           [fm fileExistsAtPath:[vol stringByAppendingPathComponent:@"System/Installation/Packages/Essentials.pkg"]];
}

/// a packed export (.tar.gz) rather than a disc image?
static BOOL rlIsGz(NSString *p) {
    return [@[ @"gz", @"tgz" ] containsObject:p.pathExtension.lowercaseString];
}

/// rlIsSLDisc for a disc image: opened out of sight, read-only, and let go again. Takes a few seconds: not on the main
/// thread
static BOOL rlImageIsSL(NSString *path) {
    int st = 0;
    BOOL ok = NO;
    // an export from a Leopard Mac stands in for the disc
    if (rlIsGz(path)) return rl64 && rlTarHas(path, @[ @"leopard_version.txt" ], 40);
    NSString *real = path.stringByResolvingSymlinksInPath;
    // already open: leave it so
    for (NSDictionary *img in rlPlist(rlRun(@"/usr/bin/hdiutil", @[ @"info", @"-plist" ], &st))[@"images"]) {
        if (![[img[@"image-path"] stringByResolvingSymlinksInPath] isEqualToString:real] || !rlMountPoints(img).count)
            continue;
        for (NSString *m in rlMountPoints(img)) ok |= rlIsSLDisc(m);
        return ok;
    }
    // (-stdinpass: with no input, an encrypted image fails instead of asking for its password)
    NSDictionary *r = rlPlist(rlRun(@"/usr/bin/hdiutil",
        @[
            @"attach", @"-nobrowse", @"-readonly", @"-noverify", @"-noautoopen", @"-stdinpass", @"-mountrandom",
            @"/tmp", @"-plist", path
        ],
        &st));
    for (NSString *m in rlMountPoints(r)) ok |= rlIsSLDisc(m);
    NSString *dev = [r[@"system-entities"] firstObject][@"dev-entry"];
    if (dev) rlRun(@"/usr/bin/hdiutil", @[ @"detach", dev ], &st);
    return ok;
}

/// RLSourceSLDisc for an image (rl64: also for a .tar.gz) goes by its name only: see rlImageIsSL
static RLSource RLClassify(NSString *path) {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL dir = NO;
    if (![fm fileExistsAtPath:path isDirectory:&dir]) return RLSourceNone;
    NSString *n = path.lastPathComponent, *ln = n.lowercaseString, *ext = ln.pathExtension;
    if (dir && [ext isEqualToString:@"app"]) return RLSourceUnknown;
    if (dir) {
        if ([fm fileExistsAtPath:[path stringByAppendingPathComponent:@"sl_version.txt"]] &&
            [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"System/Library/Frameworks/Carbon.framework"]])
            return RLSourceSLExport;
        if (rlIsSLDisc(path)) return RLSourceSLDisc;
        if ([fm fileExistsAtPath:[path stringByAppendingPathComponent:@"Java131and142Release2.tar"]] ||
            [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"JavaForMacOSX10.4Release9.tar"]])
            return RLSourceJava;
        return RLSourceUnknown;
    }
    if ([ln hasSuffix:@".tar.gz"] || [ext isEqualToString:@"tgz"]) {
        if ([ln containsString:@"java"]) return RLSourceJava;
        if (rl64) return RLSourceSLDisc;  // a Leopard export, perhaps: rlImageIsSL
        if ([ln containsString:@"sl-export"] || rlTarHas(path, @[ @"sl_version.txt" ], 400)) return RLSourceSLExport;
        return RLSourceUnknown;
    }
    if ([ln hasPrefix:@"java"] &&
        ([ext isEqualToString:@"tar"] || [ext isEqualToString:@"pkg"] || [ext isEqualToString:@"dmg"]))
        return RLSourceJava;
    if ([@[ @"iso", @"cdr", @"toast", @"dmg" ] containsObject:ext]) return RLSourceSLDisc;
    return RLSourceUnknown;
}

/// open a web page in Safari (the links Setup shows), else in the default browser
static void RLOpenInSafari(NSURL *url) {
    if (!url) return;
    NSURL *safari = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:@"com.apple.Safari"];
    if (safari)
        [[NSWorkspace sharedWorkspace] openURLs:@[ url ]
                           withApplicationAtURL:safari
                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                              completionHandler:nil];
    else
        [[NSWorkspace sharedWorkspace] openURL:url];
}

// ---- downloads from Apple -------------------------------------------------------------------------------
@interface RLDownloader : NSObject <NSURLSessionDownloadDelegate>
@property(copy) void (^progress)(double fraction, NSString *text);
@property(copy) void (^done)(NSString *folder, NSString *error);
@property(strong) NSArray<NSDictionary *> *files;
@property(strong) NSString *folder;
@property(strong) NSURLSession *session;
@property NSUInteger index;
@property long long total, finished;
@property BOOL cancelled;
@property(strong) NSSet<NSString *> *skip;  // names not to download (the user has them elsewhere)
- (void)startGroup:(NSString *)group;
- (void)cancel;
@end
@implementation RLDownloader

- (void)startGroup:(NSString *)group {
    NSDictionary *g = RLDownloadsInfo()[group];
    self.files = g[@"files"];
    self.folder = [RLDownloadsDir() stringByAppendingPathComponent:g[@"folder"]];
    [[NSFileManager defaultManager] createDirectoryAtPath:self.folder
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    self.total = 0;
    for (NSDictionary *f in self.files)
        if (![self.skip containsObject:f[@"name"]]) self.total += [f[@"size"] longLongValue];
    self.finished = 0;
    self.index = 0;
    self.cancelled = NO;
    self.session = [NSURLSession sessionWithConfiguration:[NSURLSessionConfiguration defaultSessionConfiguration]
                                                 delegate:self
                                            delegateQueue:[NSOperationQueue mainQueue]];
    [self next];
}

- (NSString *)pathOf:(NSDictionary *)f {
    return [self.folder stringByAppendingPathComponent:f[@"name"]];
}

- (BOOL)have:(NSDictionary *)f {
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:[self pathOf:f] error:nil];
    return a && [a fileSize] == [f[@"size"] unsignedLongLongValue];
}

- (void)next {
    while (self.index < self.files.count &&
           ([self have:self.files[self.index]] || [self.skip containsObject:self.files[self.index][@"name"]])) {
        // already here
        if (![self.skip containsObject:self.files[self.index][@"name"]])
            self.finished += [self.files[self.index][@"size"] longLongValue];
        self.index++;
    }
    if (self.cancelled) return;
    if (self.index >= self.files.count) {
        [self.session finishTasksAndInvalidate];
        if (self.done) self.done(self.folder, nil);
        return;
    }
    NSDictionary *f = self.files[self.index];
    [[self.session downloadTaskWithURL:[NSURL URLWithString:f[@"url"]]] resume];
}

- (void)URLSession:(NSURLSession *)s
                 downloadTask:(NSURLSessionDownloadTask *)t
                 didWriteData:(int64_t)w
            totalBytesWritten:(int64_t)tw
    totalBytesExpectedToWrite:(int64_t)te {
    if (!self.progress || !self.total) return;
    long long now = self.finished + tw;
    self.progress((double)now / self.total, [NSString stringWithFormat:@"%@ of %@ - %@", RLFormatBytes(now),
                                                RLFormatBytes(self.total), self.files[self.index][@"name"]]);
}

- (void)URLSession:(NSURLSession *)s downloadTask:(NSURLSessionDownloadTask *)t didFinishDownloadingToURL:(NSURL *)loc {
    NSDictionary *f = self.files[self.index];
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:loc.path error:nil];
    if ([a fileSize] != [f[@"size"] unsignedLongLongValue]) return;  // reported in didCompleteWithError
    NSString *dst = [self pathOf:f];
    [[NSFileManager defaultManager] removeItemAtPath:dst error:nil];
    [[NSFileManager defaultManager] moveItemAtPath:loc.path toPath:dst error:nil];
}

- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t didCompleteWithError:(NSError *)e {
    if (self.cancelled) return;
    NSDictionary *f = self.files[self.index];
    if (e || ![self have:f]) {
        [self.session invalidateAndCancel];
        if (self.done)
            self.done(nil,
                e ? [NSString stringWithFormat:@"%@ could not be downloaded: %@", f[@"name"], e.localizedDescription]
                  : [NSString
                        stringWithFormat:@"%@ did not download completely, or Apple's server sent a different file.",
                        f[@"name"]]);
        return;
    }
    self.finished += [f[@"size"] longLongValue];
    self.index++;
    [self next];
}

- (void)cancel {
    self.cancelled = YES;
    [self.session invalidateAndCancel];
}

@end

// ---- a drop target with a dashed outline ------------------------------------------------------------------
@interface RLDropZone : NSView
@property(copy) BOOL (^accept)(NSString *path);
@property(copy) void (^acceptMany)(NSArray<NSString *> *paths);  // set: several files (or folders) at once
@property(strong) NSString *path;
@property(strong) NSImageView *icon;
@property(strong) NSTextField *title, *detail;
@property(strong) NSButton *choose;
@property BOOL highlighted;
- (void)showPath:(NSString *)p detail:(NSString *)d ok:(BOOL)ok;
- (void)reset:(NSString *)title detail:(NSString *)d;
@end
@implementation RLDropZone

- (instancetype)initWithFrame:(NSRect)r {
    if (!(self = [super initWithFrame:r])) return nil;
    [self registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    self.icon = [[NSImageView alloc] initWithFrame:NSMakeRect(18, (r.size.height - 48) / 2, 48, 48)];
    self.icon.autoresizingMask = NSViewMinYMargin | NSViewMaxYMargin;
    [self addSubview:self.icon];
    self.title = [NSTextField labelWithString:@""];
    self.title.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
    self.title.frame = NSMakeRect(78, r.size.height / 2 + 2, r.size.width - 200, 20);
    self.title.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.title.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin;
    [self addSubview:self.title];
    self.detail = [NSTextField wrappingLabelWithString:@""];
    self.detail.font = [NSFont systemFontOfSize:12];
    self.detail.textColor = [NSColor secondaryLabelColor];
    self.detail.frame = NSMakeRect(78, r.size.height / 2 - 36, r.size.width - 200, 36);
    self.detail.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin;
    [self addSubview:self.detail];
    self.choose = [NSButton buttonWithTitle:@"Choose…" target:self action:@selector(chooseFile:)];
    self.choose.frame = NSMakeRect(r.size.width - 110, (r.size.height - 28) / 2, 96, 28);
    self.choose.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin | NSViewMaxYMargin;
    [self addSubview:self.choose];
    return self;
}

- (void)drawRect:(NSRect)r {
    NSRect b = NSInsetRect(self.bounds, 1.5, 1.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:b xRadius:12 yRadius:12];
    [(self.highlighted ? [[NSColor controlAccentColor] colorWithAlphaComponent:0.12]
                       : [[NSColor labelColor] colorWithAlphaComponent:0.035]) setFill];
    [p fill];
    CGFloat dash[] = {6, 4};
    if (!self.path) [p setLineDash:dash count:2 phase:0];
    p.lineWidth = self.highlighted ? 2.5 : 1.5;
    [(self.highlighted ? [NSColor controlAccentColor] : [NSColor tertiaryLabelColor]) setStroke];
    [p stroke];
}

- (void)reset:(NSString *)title detail:(NSString *)d {
    self.path = nil;
    self.title.stringValue = title;
    self.detail.stringValue = d;
    // a long prompt shrinks to fit rather than being cut in the middle (a path keeps 14 pt)
    for (CGFloat fs = 14; fs >= 11; fs -= 0.5) {
        self.title.font = [NSFont systemFontOfSize:fs weight:NSFontWeightSemibold];
        if (self.title.attributedStringValue.size.width <= self.title.frame.size.width - 4) break;
    }
    self.icon.image = [NSImage imageWithSystemSymbolName:@"square.and.arrow.down.on.square"
                                accessibilityDescription:nil];
    self.icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:30 weight:NSFontWeightLight];
    self.icon.contentTintColor = [NSColor secondaryLabelColor];
    self.choose.title = @"Choose…";
    [self setNeedsDisplay:YES];
}

- (void)showPath:(NSString *)p detail:(NSString *)d ok:(BOOL)ok {
    self.path = ok ? p : nil;
    self.title.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
    self.title.stringValue = [[NSFileManager defaultManager] displayNameAtPath:p];
    self.detail.stringValue = d;
    self.icon.symbolConfiguration = nil;
    self.icon.contentTintColor = nil;
    self.icon.image = ok ? [[NSWorkspace sharedWorkspace] iconForFile:p]
                         : [NSImage imageWithSystemSymbolName:@"exclamationmark.triangle.fill"
                                     accessibilityDescription:nil];
    if (!ok) {
        self.icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:30
                                                                                        weight:NSFontWeightRegular];
        self.icon.contentTintColor = [NSColor systemOrangeColor];
    }
    self.choose.title = @"Change…";
    [self setNeedsDisplay:YES];
}

- (NSArray<NSURL *> *)filesIn:(id<NSDraggingInfo>)info {
    return [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}]
               ?: @[];
}

- (NSURL *)fileIn:(id<NSDraggingInfo>)info {
    return [self filesIn:info].firstObject;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    if (![self fileIn:info]) return NSDragOperationNone;
    self.highlighted = YES;
    [self setNeedsDisplay:YES];
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)info {
    self.highlighted = NO;
    [self setNeedsDisplay:YES];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    self.highlighted = NO;
    [self setNeedsDisplay:YES];
    if (self.acceptMany) {
        NSArray *us = [self filesIn:info];
        if (!us.count) return NO;
        self.acceptMany([us valueForKey:@"path"]);
        return YES;
    }
    NSURL *u = [self fileIn:info];
    return u && self.accept ? self.accept(u.path) : NO;
}

- (void)chooseFile:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.canChooseFiles = YES;
    op.canChooseDirectories = YES;
    op.treatsFilePackagesAsDirectories = NO;
    op.directoryURL = [NSURL fileURLWithPath:[NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"]];
    op.prompt = @"Use";
    op.allowsMultipleSelection = self.acceptMany != nil;
    [op beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse r) {
                 if (r != NSModalResponseOK) return;
                 if (self.acceptMany)
                     self.acceptMany([op.URLs valueForKey:@"path"]);
                 else if (op.URL && self.accept)
                     self.accept(op.URL.path);
               }];
}

@end

// ---- the assistant -------------------------------------------------------------------------------------
typedef NS_ENUM(NSInteger, RLStep) {
    RLStepWelcome,
    RLStepSnowLeopard,
    RLStepUpdates,
    RLStepJava,
    RLStepLeopard,
    RLStepXcode,
    RLStepInstall,
    RLStepDone,
    RLStepCount
};

@interface RLSetup () <NSWindowDelegate>
// the assistant; the window before it that asks which subsystem
@property(strong) NSWindow *win, *chooser;
@property(strong) NSView *content, *page, *choices;  // where a page is put: one of the other two
@property(strong) NSMutableArray<NSView *> *stepRows;
@property(strong) NSButton *backB, *nextB;
@property RLStep step;
// in the chooser: 0 the 32-bit subsystem, 1 the 64-bit one, 2 Classic, which has its own Setup
@property NSInteger choice;
@property(strong) NSString *slPath;  // a Snow Leopard export (from a Snow Leopard Mac)
// a disc image being looked into; the one that is a Snow Leopard disc
@property(strong) NSString *checking, *checked;
// or a Snow Leopard install disc (image, or the mounted disc); rl64: a Leopard one
@property(strong) NSString *discPath;
@property(strong) NSMutableDictionary<NSString *, NSString *> *updates;  // update file name -> where it is
@property(strong) NSString *javaPath;
// a Mac OS X 10.5 Leopard install disc, for its PowerPC ProKit (iDVD)
@property(strong) NSString *leopardPath;
@property(strong) NSString *xcodePath;  // Apple's Xcode 3 disk image (or its mounted disc)
@property BOOL wantJava, wantLeopard, wantXcode, installing, installed;
// a chosen file -> the copy the root script reads
@property(strong) NSMutableDictionary<NSString *, NSString *> *staged;
@property(strong) RLDownloader *dl;
@property(strong) NSTimer *poll;
@property(copy) void (^finished)(BOOL);
// per-step widgets the assistant updates
@property(strong) NSTextField *status, *phase;
@property(strong) NSProgressIndicator *bar;
@property(strong) NSTextView *logView, *listView;
@property(strong) RLDropZone *zone;
@end

@implementation RLSetup

+ (instancetype)shared {
    static RLSetup *s;
    if (!s) s = [RLSetup new];
    return s;
}

+ (BOOL)needed {
    return RLSetupNeeded();
}

- (void)showWithCompletion:(void (^)(BOOL))done {
    if (done) self.finished = done;
    // already open: where it was
    if (self.win.isVisible) {
        [self.win makeKeyAndOrderFront:nil];
        return;
    }
    if (self.installing) {
        [self showAssistant];
        return;
    }
    self.choice = !RLHaveMacOSX() ? 0 : !RLHaveLeopard() ? 1 : !RLHaveClassic() ? 2 : 0;
    [self showChooser];
}

- (void)showMacOSX {
    [self showMacOSX:NO];
}

- (void)showMacOSX:(BOOL)sixtyFour {
    if (sixtyFour != rl64 && !self.installing) {  // the other one's disc was chosen last time
        rl64 = sixtyFour;
        self.discPath = self.slPath = self.checked = self.checking = nil;
        self.installed = NO;
        self.updates = nil;
        self.wantXcode = NO;
    }
    [self showAssistant];
}

- (void)showAssistant {  // the assistant for a Mac OS X subsystem
    if (self.win.isVisible) {
        [self.win makeKeyAndOrderFront:nil];
        return;
    }
    [self.chooser orderOut:nil];
    if (!self.win) [self buildWindow];
    // finished before, in this session: a new round (to add Java, for example), not "Installed" again
    if (self.installed && !self.installing) {
        self.installed = self.wantJava = self.wantLeopard = self.wantXcode = NO;
        self.discPath = self.slPath = self.checked = self.checking = nil;
        self.updates = nil;
    }
    if (!self.updates) self.updates = [NSMutableDictionary dictionary];
    self.content = self.page;
    [self goTo:self.installing ? RLStepInstall : RLStepWelcome];
    [self.win center];
    [self.win makeKeyAndOrderFront:nil];
}

static NSTextField *rlLabel(NSString *s, CGFloat size, NSFontWeight w, NSColor *c) {
    NSTextField *t = [NSTextField wrappingLabelWithString:s];
    t.font = [NSFont systemFontOfSize:size weight:w];
    if (c) t.textColor = c;
    t.selectable = NO;
    return t;
}

- (NSWindow *)window:(NSSize)size {
    NSWindow *w = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskFullSizeContentView
                    backing:NSBackingStoreBuffered
                      defer:NO];
    w.title = @"Behistun Setup";
    w.titlebarAppearsTransparent = YES;
    w.titleVisibility = NSWindowTitleHidden;
    w.delegate = self;
    w.releasedWhenClosed = NO;
    return w;
}

// The window's fixed parts: sidebar with the steps, the place for the page, and the two buttons.
- (void)buildWindow {
    self.win = [self window:NSMakeSize(860, 580)];
    NSView *cv = self.win.contentView;

    // the sidebar: the app's icon, the steps, where you are
    NSVisualEffectView *side = [[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, 0, 240, 580)];
    side.material = NSVisualEffectMaterialSidebar;
    side.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    side.autoresizingMask = NSViewHeightSizable;
    [cv addSubview:side];
    NSImageView *logo = [NSImageView imageViewWithImage:[NSApp applicationIconImage]];
    logo.frame = NSMakeRect(24, 458, 64, 64);
    [side addSubview:logo];
    NSTextField *name = rlLabel(@"Behistun Setup", 17, NSFontWeightBold, nil);
    name.frame = NSMakeRect(24, 426, 200, 24);
    [side addSubview:name];
    self.stepRows = [NSMutableArray array];
    for (NSUInteger i = 0; i < RLStepCount; i++) {
        NSView *row = [[NSView alloc] initWithFrame:NSMakeRect(14, 372 - 38 * i, 212, 32)];
        row.wantsLayer = YES;
        row.layer.cornerRadius = 7;
        NSImageView *dot = [[NSImageView alloc] initWithFrame:NSMakeRect(10, 6, 20, 20)];
        dot.identifier = @"dot";
        [row addSubview:dot];
        NSTextField *t = rlLabel(@"", 13, NSFontWeightMedium, nil);
        t.frame = NSMakeRect(38, 7, 170, 18);
        t.identifier = @"title";
        [row addSubview:t];
        [side addSubview:row];
        [self.stepRows addObject:row];
    }

    // the page and its buttons
    self.page = [[NSView alloc] initWithFrame:NSMakeRect(240, 64, 620, 480)];
    [cv addSubview:self.page];
    NSBox *line = [[NSBox alloc] initWithFrame:NSMakeRect(240, 63, 620, 1)];
    line.boxType = NSBoxSeparator;
    [cv addSubview:line];
    self.nextB = [NSButton buttonWithTitle:@"Continue" target:self action:@selector(next:)];
    self.nextB.frame = NSMakeRect(860 - 24 - 120, 16, 120, 32);
    self.nextB.keyEquivalent = @"\r";  // (the default button: accent-coloured while enabled)
    [cv addSubview:self.nextB];
    self.backB = [NSButton buttonWithTitle:@"Go Back" target:self action:@selector(back:)];
    self.backB.frame = NSMakeRect(860 - 24 - 120 - 8 - 110, 16, 110, 32);
    [cv addSubview:self.backB];
}

/// the steps of this assistant, in order (Leopard has its own ProKit; its updates bring Java 5, the Java step the older
/// ones)
- (NSArray<NSNumber *> *)steps {
    return rl64 ? @[ @(RLStepWelcome), @(RLStepSnowLeopard), @(RLStepUpdates), @(RLStepJava), @(RLStepXcode), @(RLStepInstall), @(RLStepDone) ]
                : @[ @(RLStepWelcome), @(RLStepSnowLeopard), @(RLStepUpdates), @(RLStepJava), @(RLStepLeopard), @(RLStepXcode), @(RLStepInstall), @(RLStepDone) ];
}

// Shows in the sidebar which steps there are, which are done and which is the current one.
- (void)updateSidebar {
    NSArray *titles = @[
        @"Welcome", kOS, [kOS stringByAppendingString:@" Updates"], @"PowerPC Java", @"iDVD Support", @"Xcode",
        @"Install", @"Done"
    ];
    NSArray<NSNumber *> *steps = self.steps;
    for (NSUInteger i = 0; i < self.stepRows.count; i++) {
        NSView *row = self.stepRows[i];
        row.hidden = i >= steps.count;
        if (row.hidden) continue;
        RLStep st = steps[i].integerValue;
        NSImageView *dot = nil;
        NSTextField *t = nil;
        for (NSView *v in row.subviews) {
            if ([v.identifier isEqual:@"dot"]) dot = (id)v;
            if ([v.identifier isEqual:@"title"]) t = (id)v;
        }
        BOOL cur = st == self.step, done = st < self.step;
        t.stringValue = titles[st];
        NSString *sym = done  ? @"checkmark.circle.fill"
                        : cur ? [NSString stringWithFormat:@"%lu.circle.fill", (unsigned long)i + 1]
                              : [NSString stringWithFormat:@"%lu.circle", (unsigned long)i + 1];
        dot.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:nil];
        dot.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:15 weight:NSFontWeightMedium];
        dot.contentTintColor = done  ? [NSColor systemGreenColor]
                               : cur ? [NSColor controlAccentColor]
                                     : [NSColor tertiaryLabelColor];
        t.textColor = cur ? [NSColor labelColor] : done ? [NSColor secondaryLabelColor] : [NSColor tertiaryLabelColor];
        t.font = [NSFont systemFontOfSize:13 weight:cur ? NSFontWeightSemibold : NSFontWeightRegular];
        row.layer.backgroundColor =
            cur ? [[NSColor controlAccentColor] colorWithAlphaComponent:0.14].CGColor : NSColor.clearColor.CGColor;
    }
}

// ---- page building blocks ----
- (CGFloat)header:(NSString *)title text:(NSString *)text {
    for (NSView *v in [self.content.subviews copy]) [v removeFromSuperview];
    NSTextField *h = rlLabel(title, 24, NSFontWeightBold, nil);
    h.frame = NSMakeRect(36, 420, 560, 32);
    [self.content addSubview:h];
    NSTextField *b = rlLabel(text, 13, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    NSSize s = [b sizeThatFits:NSMakeSize(548, 400)];
    b.frame = NSMakeRect(36, 410 - s.height, 548, s.height);
    [self.content addSubview:b];
    return 410 - s.height - 18;
}

/// a link that opens a web page in Safari
- (NSButton *)link:(NSString *)title url:(NSURL *)url at:(NSPoint)p {
    NSButton *b = [NSButton buttonWithTitle:title target:self action:@selector(openLink:)];
    b.bordered = NO;
    b.attributedTitle = [[NSAttributedString alloc] initWithString:[title stringByAppendingString:@" ↗"]
                                                        attributes:@{
                                                            NSForegroundColorAttributeName : [NSColor linkColor],
                                                            NSFontAttributeName : [NSFont systemFontOfSize:13]
                                                        }];
    [b sizeToFit];
    b.frame = NSMakeRect(p.x, p.y, b.frame.size.width, 20);
    b.identifier = url.absoluteString;
    b.toolTip = url.absoluteString;
    [self.content addSubview:b];
    return b;
}

- (void)openLink:(NSButton *)b {
    if (b.identifier) RLOpenInSafari([NSURL URLWithString:b.identifier]);
}

// A box with a symbol, a title and a text on the page; y is its top edge.
- (NSView *)card:(NSString *)symbol
           color:(NSColor *)c
           title:(NSString *)title
            text:(NSString *)text
               y:(CGFloat)y
          height:(CGFloat)h {
    NSBox *box = [[NSBox alloc] initWithFrame:NSMakeRect(36, y - h, 548, h)];
    box.boxType = NSBoxCustom;
    box.cornerRadius = 10;
    box.borderWidth = 0;
    box.fillColor = [[NSColor labelColor] colorWithAlphaComponent:0.045];
    box.contentViewMargins = NSZeroSize;
    NSImageView *iv = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:symbol
                                                                accessibilityDescription:nil]];
    iv.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:20 weight:NSFontWeightMedium];
    iv.contentTintColor = c;
    iv.frame = NSMakeRect(14, h - 40, 28, 28);
    [box.contentView addSubview:iv];
    NSTextField *t = rlLabel(title, 13, NSFontWeightSemibold, nil);
    t.frame = NSMakeRect(52, h - 32, 480, 18);
    [box.contentView addSubview:t];
    NSTextField *d = rlLabel(text, 12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    d.frame = NSMakeRect(52, 2, 480, h - 34);  // (two lines in a card of 66)
    [box.contentView addSubview:d];
    [self.content addSubview:box];
    return box;
}

- (void)alert:(NSString *)m text:(NSString *)t {
    NSAlert *a = [NSAlert new];
    a.messageText = m;
    a.informativeText = t ?: @"";
    [a beginSheetModalForWindow:self.chooser.isVisible ? self.chooser : self.win completionHandler:nil];
}

// ---- navigation ----
/// the subsystem is already installed (Setup opened again): it may be kept as it is
- (BOOL)haveInstall {
    return rl64 ? RLHaveLeopard() : RLHaveMacOSX();
}

/// the updates step applies only to an install disc
- (BOOL)needUpdates {
    return self.discPath != nil;
}

- (NSUInteger)updatesFound {
    NSUInteger n = 0;
    for (NSDictionary *f in RLUpdateFiles())
        if (self.updates[f[@"name"]]) n++;
    return n;
}

- (void)goTo:(RLStep)s {
    [self.poll invalidate];
    self.poll = nil;
    self.step = s;
    [self updateSidebar];
    self.backB.hidden = s == RLStepDone || s == RLStepInstall;
    self.nextB.title = @"Continue";
    self.nextB.frame = NSMakeRect(860 - 24 - 120, 16, 120, 32);  // (the last page makes it wider)
    self.nextB.enabled = YES;
    self.nextB.hidden = NO;
    switch (s) {
    case RLStepWelcome: [self pageWelcome]; break;
    case RLStepSnowLeopard: [self pageSnowLeopard]; break;
    case RLStepUpdates: [self pageUpdates]; break;
    case RLStepJava: [self pageJava]; break;
    case RLStepLeopard: [self pageLeopard]; break;
    case RLStepXcode: [self pageXcode]; break;
    case RLStepInstall: [self pageInstall]; break;
    case RLStepDone: [self pageDone]; break;
    default: break;
    }
}

- (RLStep)stepFrom:(NSInteger)d {
    return self.steps[[self.steps indexOfObject:@(self.step)] + d].integerValue;
}

- (void)next:(id)sender {
    if (self.step == RLStepInstall && !self.installing && !self.installed) {
        [self startInstall];
        return;
    }
    if (self.step == RLStepDone) {
        [self offerClassic];
        return;
    }
    if (self.step < RLStepDone) [self goTo:[self stepFrom:1]];
}

- (void)back:(id)sender {
    if (self.installing) return;
    [self.dl cancel];
    if (self.step > RLStepWelcome) {
        [self goTo:[self stepFrom:-1]];
        return;
    }
    [self.win orderOut:nil];
    [self showChooser];
}

- (BOOL)windowShouldClose:(NSWindow *)w {
    if (!self.installing) return YES;
    NSAlert *a = [NSAlert new];
    a.messageText = @"Behistun is still being installed";
    a.informativeText =
        @"Setup will continue working in the background. You will be notified in the launcher when it has completed.";
    [a addButtonWithTitle:@"Hide Setup"];
    [a addButtonWithTitle:@"Keep Open"];
    [a beginSheetModalForWindow:w
              completionHandler:^(NSModalResponse r) {
                if (r == NSAlertFirstButtonReturn) [w orderOut:nil];
              }];
    return NO;
}

- (void)windowWillClose:(NSNotification *)n {
    [self.dl cancel];
    if (self.finished) {
        void (^f)(BOOL) = self.finished;
        self.finished = nil;
        f(self.installed);
    }
}

// ---- which subsystem: a window of its own, before the assistant of the one that is chosen ----
- (void)showChooser {
    if (!self.chooser) {
        self.chooser = [self window:NSMakeSize(620, 614)];
        NSView *cv = self.chooser.contentView;
        self.choices = [[NSView alloc] initWithFrame:NSMakeRect(0, 42, 620, 480)];
        [cv addSubview:self.choices];
        NSImageView *logo = [NSImageView imageViewWithImage:[NSApp applicationIconImage]];
        logo.frame = NSMakeRect(33, 510, 64, 64);
        [cv addSubview:logo];
        NSBox *line = [[NSBox alloc] initWithFrame:NSMakeRect(0, 63, 620, 1)];
        line.boxType = NSBoxSeparator;
        [cv addSubview:line];
        NSButton *go = [NSButton buttonWithTitle:@"Continue" target:self action:@selector(chosen:)],
                 *no = [NSButton buttonWithTitle:@"Cancel" target:self.chooser action:@selector(performClose:)];
        go.frame = NSMakeRect(620 - 36 - 120, 16, 120, 32);
        go.keyEquivalent = @"\r";
        [cv addSubview:go];
        no.frame = NSMakeRect(620 - 36 - 120 - 8 - 110, 16, 110, 32);
        no.keyEquivalent = @"\e";
        [cv addSubview:no];
    }
    [self pageChoose];
    if (!self.chooser.isVisible) [self.chooser center];
    [self.chooser makeKeyAndOrderFront:nil];
}

// The first page: which of the three subsystems to install.
- (void)pageChoose {
    self.content = self.choices;
    CGFloat y = [self
        header:@"What do you want to install?"
          text:
              @"Each subsystem works independently, and all of them can be installed side by side. To add another one later, choose Behistun Setup from the File menu of Behistun Launcher."];
    NSString *titles[3] = {kSubsystemMacOSX, kSubsystemLeopard, kSubsystemClassic};
    BOOL haves[3] = {RLHaveMacOSX(), RLHaveLeopard(), RLHaveClassic()};
    NSString *texts[3] = {
        @"Runs Mac OS X applications made for PowerPC Macs. It needs a Mac OS X 10.6 Snow Leopard installation disc, or a disc image of one, and about 12 GB of free space during installation.",
        @"Runs Mac OS X applications with 64-bit code for the PowerPC G5, and 32-bit ones too. It needs a Mac OS X 10.5 Leopard installation disc, or a disc image of one, and about 10 GB of free space during installation.",
        @"Runs Mac OS 9 applications in the Classic Environment. It needs a Mac OS X 10.4 Tiger installation disc for PowerPC Macs, or a disc image of one, Mac OS 9, and about 3 GB of free space."};
    for (int i = 0; i < 3; i++) {
        BOOL have = haves[i], on = self.choice == i;
        NSString *title = titles[i];
        NSString *shownTitle = have ? [title stringByAppendingString:@"  (Already Set Up)"] : title;
        NSBox *box = (NSBox *)[self card:on ? @"largecircle.fill.circle" : @"circle"
                                   color:on ? [NSColor controlAccentColor] : [NSColor tertiaryLabelColor]
                                   title:shownTitle
                                    text:texts[i]
                                       y:y
                                  height:92];
        if (on) {
            box.borderWidth = 2;
            box.borderColor = [NSColor controlAccentColor];
        }
        NSButton *b = [NSButton buttonWithTitle:@"" target:self action:@selector(choose:)];  // the whole card
        b.frame = box.frame;
        b.transparent = YES;
        b.tag = i;
        b.accessibilityRole = NSAccessibilityRadioButtonRole;
        b.accessibilityLabel = title;
        b.accessibilityValue = @(on);
        [self.content addSubview:b];
        y -= 104;
    }
}

- (void)choose:(NSButton *)b {
    self.choice = b.tag;
    [self pageChoose];
}

- (void)chosen:(id)sender {
    if (self.choice == 2)
        [self openClassicSetup];
    else if (self.choice == 1)
        [self showMacOSX:YES];
    else
        [self confirm32Bit];
}

/// the 64-bit subsystem runs 32-bit programs too: say so before the 32-bit one is set up (No: back to the choice)
- (void)confirm32Bit {
    NSAlert *a = [NSAlert new];
    a.messageText = kSubsystemMacOSX;
    a.informativeText =
        @"Please note that the 64-bit PowerPC Mac OS X subsystem based off of Leopard supports running both 32-bit and 64-bit PowerPC applications due to the mixed architecture nature of many 64-bit apps of the era. The original 32-bit only PowerPC Mac OS X subsystem based off of Snow Leopard has been retained though so existing users don’t have to redo their setups and because some apps may benefit from the newer updates to the libraries Behistun relies upon from Snow Leopard. You can still set up either one individually, or install both simultaneously if desired. You do not have to provide both Leopard and Snow Leopard if you only install one, only what corresponds to each. Would you like to continue?";
    [a addButtonWithTitle:@"Yes"];
    [a addButtonWithTitle:@"No"].keyEquivalent = @"\e";
    [a beginSheetModalForWindow:self.chooser
              completionHandler:^(NSModalResponse r) {
                if (r == NSAlertFirstButtonReturn) [self showMacOSX:NO];
              }];
}

- (void)openClassicSetup {
    NSString *p = [RLInstallRoot() stringByAppendingPathComponent:@"native/" kSubsystemClassic ".app"];
    if (![[NSFileManager defaultManager] fileExistsAtPath:p]) {
        [self alert:kSubsystemClassic @" is missing" text:@"Please reinstall Behistun."];
        return;
    }
    NSWorkspaceOpenConfiguration *c = [NSWorkspaceOpenConfiguration configuration];
    c.arguments = @[ @"-setup" ];
    [[NSWorkspace sharedWorkspace] openApplicationAtURL:[NSURL fileURLWithPath:p]
                                          configuration:c
                                      completionHandler:nil];
    [(self.win.isVisible ? self.win : self.chooser) close];
}

/// at the end: the other subsystem too?
- (void)offerClassic {
    if (RLHaveMacOSX() && RLHaveLeopard() && RLHaveClassic()) {
        [self.win close];
        [self.chooser close];
        return;
    }
    NSAlert *a = [NSAlert new];
    a.messageText = @"Would you like to set up additional Behistun subsystems?";
    a.informativeText = @"Choose Yes to return to the subsystem chooser, or No to close Setup.";
    [a addButtonWithTitle:@"Yes"];
    [a addButtonWithTitle:@"No"];
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                [self.win close];
                if (r == NSAlertFirstButtonReturn)
                    [self showChooser];
                else
                    [self.chooser close];
              }];
}

// ---- 1. welcome ----
- (void)pageWelcome {
    CGFloat y = [self
        header:@"Welcome to Behistun!"
          text:
              @"Behistun runs PowerPC Mac OS X applications on modern macOS with its own PowerPC to Apple Silicon (arm64) translator."];
    NSArray *items = rl64 ? @[
                        @[ @"opticaldisc.fill", @"A Mac OS X 10.5 Leopard installation disc image", @"A disc image (.iso or .dmg) of the Mac OS X 10.5 install DVD, or the physical disc itself." ],
                        @[ @"arrow.down.circle.fill", @"Leopard Updates", [NSString stringWithFormat:@"Behistun Setup can automatically download them for you directly from Apple (%@) or you can provide your own copies.", RLFormatBytes(RLGroupSize(kUpdateGroup))] ],
                        @[ @"plus.circle.fill", @"Extras (Optional)", @"PowerPC Java 1.3.1 and 1.4.2 for older programs, and Apple's Xcode 3 to build PowerPC and Intel programs." ] ]
                    : @[ @[ @"opticaldisc.fill", @"A Mac OS X 10.6 Snow Leopard installation disc image", @"A disc image (.iso or .dmg) of the Mac OS X 10.6 install DVD, or the physical disc itself." ],
                        @[ @"arrow.down.circle.fill", @"Snow Leopard Updates", @"Behistun Setup can automatically download them for you directly from Apple (1.6 GB) or you can provide your own copies." ],
                        @[ @"plus.circle.fill", @"Extras (Optional)", @"PowerPC Java, iDVD support from a Mac OS X 10.5 Leopard installation disc, and Apple's Xcode 3 to build PowerPC and Intel programs." ] ];
    for (NSArray *it in items) {
        [self card:it[0] color:[NSColor controlAccentColor] title:it[1] text:it[2] y:y height:66];
        y -= 74;
    }
    NSTextField *t =
        rlLabel([NSString stringWithFormat:
                        @"This will take 5–30 minutes and about %@ GB of free space during the installation process.",
                    rl64 ? @"10" : @"12"],
            12, NSFontWeightRegular, [NSColor tertiaryLabelColor]);
    t.frame = NSMakeRect(36, y - 18, 548, 18);
    [self.content addSubview:t];
    self.nextB.title = @"Get Started";
}

// ---- 2. Snow Leopard ----
- (void)pageSnowLeopard {
    CGFloat y = [self
        header:kOS
          text:[NSString stringWithFormat:@"Choose your Mac OS X %@ Installation Disc", rl64 ? @"10.5" : @"10.6"]];
    self.zone = [[RLDropZone alloc] initWithFrame:NSMakeRect(36, y - 110, 548, 104)];
    __weak RLSetup *me = self;
    self.zone.accept = ^BOOL(NSString *p) { return [me takeSnowLeopard:p]; };
    [self.content addSubview:self.zone];
    if (self.discPath || self.slPath)
        [self takeSnowLeopard:self.discPath ?: self.slPath];
    else if (self.haveInstall)
        [self.zone reset:[NSString stringWithFormat:@"The %@ packages are now installed.", kOS]
                  detail:@"Please continue to confirm using it."];
    else {
        [self.zone
             reset:[NSString stringWithFormat:@"Drop the %@ installation disc here", kOS]
            detail:[NSString stringWithFormat:@"A .iso or .dmg disc image, the disc itself, or a %@ export", kOS]];
        NSProgressIndicator *sp = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(36, y - 130, 16, 16)];
        sp.style = NSProgressIndicatorStyleSpinning;
        sp.controlSize = NSControlSizeSmall;
        [sp startAnimation:nil];
        NSTextField *sl = rlLabel([NSString stringWithFormat:@"Searching for %@ installation media…", kOS], 12,
            NSFontWeightRegular, [NSColor secondaryLabelColor]);
        sl.frame = NSMakeRect(58, y - 131, 520, 18);
        [self.content addSubview:sp];
        [self.content addSubview:sl];
        BOOL is64 = rl64;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          NSFileManager *fm = [NSFileManager defaultManager];
          NSString *hit = nil;
          for (NSString *v in [fm contentsOfDirectoryAtPath:@"/Volumes" error:nil]) {
              NSString *vp = [@"/Volumes" stringByAppendingPathComponent:v];
              NSNumber *loc = nil;
              [[NSURL fileURLWithPath:vp] getResourceValue:&loc forKey:NSURLVolumeIsLocalKey error:nil];
              if (loc && !loc.boolValue) continue;
              RLSource k = RLClassify(vp);
              if (k == RLSourceSLDisc || (k == RLSourceSLExport && !is64)) {
                  hit = vp;
                  break;
              }
          }
          if (!hit) {
              NSArray *dirs = @[
                  [NSHomeDirectory() stringByAppendingPathComponent:@"Behistun Downloads"],
                  [NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"],
                  [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop"]
              ];
              NSSet *exts = [NSSet setWithArray:@[ @"iso", @"dmg", @"cdr", @"gz", @"tgz" ]];
              for (NSString *d in dirs) {
                  NSMutableArray *names = [NSMutableArray array];  // "Snow" (is64: "Leopard") in the name: first
                  for (NSString *f in [fm contentsOfDirectoryAtPath:d error:nil])
                      if ([exts containsObject:f.pathExtension.lowercaseString])
                          [names insertObject:f
                                      atIndex:[f.lowercaseString containsString:is64 ? @"leopard" : @"snow"]
                                                  ? 0
                                                  : names.count];
                  for (NSString *f in names) {
                      NSString *fp = [d stringByAppendingPathComponent:f];
                      RLSource k = RLClassify(fp);
                      // (the disc is 6 to 8 GB: smaller images are not opened. Any image can still be dropped or
                      // chosen)
                      if (k == RLSourceSLDisc &&
                          ((!rlIsGz(fp) &&
                               [fm attributesOfItemAtPath:fp.stringByResolvingSymlinksInPath error:nil].fileSize <
                                   3000000000ULL) ||
                              !rlImageIsSL(fp)))
                          continue;
                      if (k == RLSourceSLDisc || (k == RLSourceSLExport && !is64)) {
                          hit = fp;
                          break;
                      }
                  }
                  if (hit) break;
              }
          }
          dispatch_async(dispatch_get_main_queue(), ^{
            [sp stopAnimation:nil];
            [sp removeFromSuperview];
            [sl removeFromSuperview];
            if (hit && me && is64 == rl64 && me.step == RLStepSnowLeopard && !me.discPath && !me.slPath &&
                !me.checking) {
                me.checked = hit;
                [me takeSnowLeopard:hit];
            }
          });
        });
    }
    y -= 128;
    NSTextField *h = rlLabel(@"Need a copy of it?", 13, NSFontWeightSemibold, nil);
    h.frame = NSMakeRect(36, y - 18, 548, 18);
    [self.content addSubview:h];
    NSTextField *t = rlLabel(
        [NSString stringWithFormat:
                @"A copy of the %@ installation disc can be found on the Internet Archive or other websites such as the Macintosh Repository.",
            kOS],
        12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    NSSize s = [t sizeThatFits:NSMakeSize(548, 200)];
    t.frame = NSMakeRect(36, y - 24 - s.height, 548, s.height);
    [self.content addSubview:t];
    y -= 34 + s.height;
    [self link:@"Internet Archive" url:RLLink(rl64 ? @"leopardArchive" : @"slArchive") at:NSMakePoint(36, y - 20)];
    self.nextB.enabled = self.discPath || self.slPath || self.haveInstall;
    y -= 52;
    NSTextField *h2 =
        rlLabel([NSString stringWithFormat:@"Have an old Mac running %@?", kOS], 13, NSFontWeightSemibold, nil);
    h2.frame = NSMakeRect(36, y - 18, 548, 18);
    [self.content addSubview:h2];
    NSTextField *t2 = rlLabel(
        rl64
            ? @"Copy the Leopard Export Kit to it and double-click “Export for 64-Bit PowerPC.command” there. Then choose the Behistun-Leopard-export.tar.gz it makes here instead of a disc."
            : @"Copy the Snow Leopard Export Kit to it and double-click “Export from Snow Leopard.command” there. Then choose the Behistun-SL-export.tar.gz it makes here instead of a disc.",
        12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    s = [t2 sizeThatFits:NSMakeSize(548, 200)];
    t2.frame = NSMakeRect(36, y - 24 - s.height, 548, s.height);
    [self.content addSubview:t2];
    y -= 30 + s.height;
    NSButton *kit = [NSButton buttonWithTitle:@"Show Export Kit" target:self action:@selector(showExportKit:)];
    kit.frame = NSMakeRect(32, y - 32, 150, 30);
    [self.content addSubview:kit];
}

// Takes a disc, disc image or export that was dropped or chosen for Snow Leopard (or Leopard, for the 64-bit
// subsystem) if it is the right one, and says so in the drop zone. An image is looked into in the background, and
// this is called again with the result.
- (BOOL)takeSnowLeopard:(NSString *)p {
    RLSource k = RLClassify(p);
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:p error:nil];
    BOOL folder = a.fileType == NSFileTypeDirectory;
    self.checking = nil;
    // an image: look inside, then come back here
    if (k == RLSourceSLDisc && !folder && ![p isEqualToString:self.checked]) {
        self.checking = p;
        self.slPath = nil;
        self.discPath = nil;
        self.nextB.enabled = NO;
        [self.zone reset:p.lastPathComponent
                  detail:rlIsGz(p) ? @"Checking this export…" : @"Checking this disc image…"];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          BOOL ok = rlImageIsSL(p);
          dispatch_async(dispatch_get_main_queue(), ^{
            if (![self.checking isEqualToString:p]) return;  // something else was chosen
            self.checking = nil;
            if (self.step != RLStepSnowLeopard) return;
            if (ok) {
                self.checked = p;
                [self takeSnowLeopard:p];
                return;
            }
            self.nextB.enabled = self.haveInstall;
            [self.zone
                showPath:p
                  detail:rlIsGz(p)
                             ? @"This is not an export made by the Leopard Export Kit for the 64-bit subsystem."
                             : [NSString stringWithFormat:@"No Mac OS X %@ installation disc was found in this image.",
                                   rl64 ? @"10.5 Leopard" : @"10.6 Snow Leopard"]
                      ok:NO];
          });
        });
        return YES;
    }
    if (k == RLSourceSLDisc) {
        self.discPath = p;
        self.slPath = nil;
        [self.zone
            showPath:p
              detail:rlIsGz(p)
                         ? [NSString stringWithFormat:
                                   @"Export from a Leopard Mac, %@ — the next step will install the updates for it.",
                               RLFormatBytes(a.fileSize)]
                         : [NSString stringWithFormat:
                                   @"%@ installation disc%@ — the next step will install the updates for it.", kOS,
                               folder ? @"" : [@" image, " stringByAppendingString:RLFormatBytes(a.fileSize)]]
                  ok:YES];
        self.nextB.enabled = YES;
        return YES;
    }
    if (k == RLSourceSLExport && !rl64) {
        self.slPath = p;
        self.discPath = nil;
        [self.zone
            showPath:p
              detail:[NSString stringWithFormat:@"Snow Leopard export from a Snow Leopard Mac%@ - no updates needed",
                         folder ? @" (folder)" : [@", " stringByAppendingString:RLFormatBytes(a.fileSize)]]
                  ok:YES];
        self.nextB.enabled = YES;
        return YES;
    }
    self.slPath = nil;
    self.discPath = nil;
    self.nextB.enabled = self.haveInstall;
    [self.zone showPath:p
                 detail:rl64 ? @"This is not a Leopard install disc or export."
                             : @"This is not a Snow Leopard install disc or export."
                     ok:NO];
    return NO;
}

- (void)showExportKit:(id)sender {
    NSString *k = rl64 ? rlExportKit(@"Leopard Export Kit", @"import/leopard")
                       : rlExportKit(@"Snow Leopard Export Kit", @"import/sl");
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:k] ]];
}

// ---- 3. Snow Leopard updates (an install disc only) ----
- (void)pageUpdates {
    if (!self.needUpdates) {
        [self header:[kOS stringByAppendingString:@" Updates"]
                text:[NSString stringWithFormat:@"Not needed: your %@ files are already up to date.", kOS]];
        [self card:@"checkmark.circle.fill"
             color:[NSColor systemGreenColor]
             title:@"Nothing to do here."
              text:@"Continue to the next step."
                 y:340
            height:56];
        return;
    }
    CGFloat y = [self
        header:[kOS stringByAppendingString:@" Updates"]
          text:
              [NSString stringWithFormat:
                      @"%@ Behistun is made for %@ version %@ with all its updates, and your files can be updated to it with Apple's free update packages (%lu packages, %@). This setup can automatically download them for you from Apple or you can provide your own.",
                  rlIsGz(self.discPath)
                      ? @"Your Leopard Mac may not have had every update."
                      : [NSString stringWithFormat:@"Your installation disc holds an earlier version of %@.", kOS],
                  kOS, rl64 ? @"10.5.8" : @"10.6.8", (unsigned long)RLUpdateFiles().count,
                  RLFormatBytes(RLGroupSize(kUpdateGroup))]];
    [self scanForUpdates:@[
        [RLDownloadsDir() stringByAppendingPathComponent:RLDownloadsInfo()[kUpdateGroup][@"folder"] ?: @""],
        // (Leopard's Java is there too, if the other subsystem took it)
        [RLDownloadsDir() stringByAppendingPathComponent:RLDownloadsInfo()[@"java"][@"folder"] ?: @""]
    ]];
    self.zone = [[RLDropZone alloc] initWithFrame:NSMakeRect(36, y - 96, 548, 90)];
    __weak RLSetup *me = self;
    self.zone.acceptMany = ^(NSArray<NSString *> *ps) {
      [me scanForUpdates:ps];
      [me showUpdates];
    };
    [self.content addSubview:self.zone];
    NSButton *dl = [NSButton buttonWithTitle:[NSString stringWithFormat:@"Download from Apple (%@)",
                                                 RLFormatBytes(RLGroupSize(kUpdateGroup))]
                                      target:self
                                      action:@selector(downloadUpdates:)];
    dl.frame = NSMakeRect(32, y - 134, 260, 30);
    dl.identifier = @"updDL";
    [self.content addSubview:dl];
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(36, 10, 548, y - 150)];
    sv.hasVerticalScroller = YES;
    sv.borderType = NSNoBorder;
    sv.wantsLayer = YES;
    sv.layer.cornerRadius = 8;
    self.listView = [[NSTextView alloc] initWithFrame:sv.bounds];
    self.listView.editable = NO;
    self.listView.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    self.listView.backgroundColor = [[NSColor labelColor] colorWithAlphaComponent:0.04];
    self.listView.textContainerInset = NSMakeSize(6, 6);
    sv.documentView = self.listView;
    [self.content addSubview:sv];
    [self showUpdates];
}

/// look for the updates in these files and folders (one level down in a folder); a file counts when its size is right
- (void)scanForUpdates:(NSArray<NSString *> *)paths {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableArray *files = [NSMutableArray array];
    for (NSString *p in paths) {
        BOOL dir = NO;
        if (![fm fileExistsAtPath:p isDirectory:&dir]) continue;
        if (!dir) {
            [files addObject:p];
            continue;
        }
        for (NSString *n in [fm contentsOfDirectoryAtPath:p error:nil] ?: @[])
            [files addObject:[p stringByAppendingPathComponent:n]];
    }
    for (NSString *f in files)
        for (NSDictionary *u in RLUpdateFiles())
            if ([f.lastPathComponent isEqualToString:u[@"name"]] &&
                [[fm attributesOfItemAtPath:f error:nil] fileSize] == [u[@"size"] unsignedLongLongValue])
                self.updates[u[@"name"]] = f;
}

- (void)showUpdates {
    NSUInteger n = self.updatesFound, all = RLUpdateFiles().count;
    if (n == all)
        [self.zone showPath:self.updates[RLUpdateFiles().firstObject[@"name"]].stringByDeletingLastPathComponent
                     detail:[NSString stringWithFormat:@"All %lu updates found - ready", (unsigned long)all]
                         ok:YES];
    else
        [self.zone
             reset:n ? [NSString stringWithFormat:@"%lu of %lu updates found", (unsigned long)n, (unsigned long)all]
                     : @"Drop the update packages here or download them"
            detail:@"A folder that holds them or the .pkg files"];
    NSMutableString *s = [NSMutableString string];
    for (NSDictionary *u in RLUpdateFiles())
        [s appendFormat:@"%@  %@  (%@)\n", self.updates[u[@"name"]] ? @"✓" : @"·", u[@"name"],
            RLFormatBytes([u[@"size"] longLongValue])];
    self.listView.string = s;
    for (NSView *v in self.content.subviews)
        if ([v.identifier isEqual:@"updDL"]) v.hidden = n == all;
    self.nextB.enabled = n == all;
}

- (void)downloadUpdates:(id)sender {
    NSMutableSet *have = [NSMutableSet set];
    for (NSString *n in self.updates)
        if (![self.updates[n].stringByDeletingLastPathComponent
                isEqualToString:[RLDownloadsDir()
                                    stringByAppendingPathComponent:RLDownloadsInfo()[kUpdateGroup][@"folder"]]])
            [have addObject:n];
    [self downloadGroup:kUpdateGroup
                   skip:have
                   then:^(NSString *folder) {
                     [self scanForUpdates:@[ folder ]];
                     [self showUpdates];
                   }];
}

// ---- downloading a group with a progress sheet ----
/// download a group of Apple's packages (downloads.json) with a progress sheet; files named in skip (found elsewhere)
/// are left out
- (void)downloadGroup:(NSString *)group skip:(NSSet<NSString *> *)skip then:(void (^)(NSString *folder))then {
    NSDictionary *g = RLDownloadsInfo()[group];
    long long total = 0;
    for (NSDictionary *f in g[@"files"])
        if (![skip containsObject:f[@"name"]]) total += [f[@"size"] longLongValue];
    NSWindow *sheet = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 460, 150)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    NSView *v = sheet.contentView;
    NSTextField *t =
        rlLabel([NSString stringWithFormat:@"Downloading %@ from Apple", g[@"title"]], 13, NSFontWeightSemibold, nil);
    t.frame = NSMakeRect(20, 108, 420, 20);
    [v addSubview:t];
    NSProgressIndicator *bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(20, 80, 420, 20)];
    bar.indeterminate = NO;
    bar.minValue = 0;
    bar.maxValue = 1;
    [v addSubview:bar];
    NSTextField *st = rlLabel([NSString stringWithFormat:@"%@ to ~/Behistun Downloads", RLFormatBytes(total)], 11,
        NSFontWeightRegular, [NSColor secondaryLabelColor]);
    st.frame = NSMakeRect(20, 56, 420, 18);
    st.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [v addSubview:st];
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:nil action:nil];
    cancel.frame = NSMakeRect(350, 12, 90, 30);
    [v addSubview:cancel];
    self.dl = [RLDownloader new];
    RLDownloader *dl = self.dl;
    __weak NSWindow *ws = sheet;
    cancel.target = self;
    cancel.action = @selector(cancelDownload:);
    dl.skip = skip;
    dl.progress = ^(double f, NSString *s) {
      bar.doubleValue = f;
      st.stringValue = s;
    };
    dl.done = ^(NSString *folder, NSString *err) {
      [self.win endSheet:ws];
      if (err) {
          [self alert:@"The download did not finish"
                 text:[err stringByAppendingString:
                              @"\n\nPlease try again later. Files already downloaded have not been deleted."]];
          return;
      }
      then(folder);
    };
    [self.win beginSheet:sheet completionHandler:nil];
    [dl startGroup:group];
}

- (void)cancelDownload:(id)sender {
    [self.dl cancel];
    if (self.win.attachedSheet) [self.win endSheet:self.win.attachedSheet];
}

// ---- 4. PowerPC Java ----
/// Leopard's updates already bring its Java 5: the Java step leaves that package out
static NSSet<NSString *> *rlJavaSkip(void) {
    return rl64 ? [NSSet setWithObject:@"JavaForMacOSX10.5Update10.pkg"] : nil;
}

static long long rlJavaSize(void) {
    long long n = 0;
    for (NSDictionary *f in RLDownloadsInfo()[@"java"][@"files"])
        if (![rlJavaSkip() containsObject:f[@"name"]]) n += [f[@"size"] longLongValue];
    return n;
}

// The page for PowerPC Java, which can be skipped.
- (void)pageJava {
    CGFloat y = [self
        header:@"PowerPC Java"
          text:
              rl64
                  ? @"Java 5 comes with Leopard's updates. Some older PowerPC programs need an earlier version of Java. Behistun can also install the latest versions of PowerPC Java 1.3.1 and 1.4.2 from Apple's update packages."
                  : @"Some PowerPC programs need Java to run correctly. Behistun can install the latest version of PowerPC Java (1.3.1, 1.4.2, and 5) from Apple's update packages."];
    NSButton *on = [NSButton checkboxWithTitle:@"Install PowerPC Java" target:self action:@selector(toggleJava:)];
    on.state = self.wantJava ? NSControlStateValueOn : NSControlStateValueOff;
    on.frame = NSMakeRect(34, y - 24, 300, 22);
    on.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    [self.content addSubview:on];
    self.zone = [[RLDropZone alloc] initWithFrame:NSMakeRect(36, y - 140, 548, 104)];
    __weak RLSetup *me = self;
    self.zone.accept = ^BOOL(NSString *p) { return [me takeJava:p]; };
    [self.content addSubview:self.zone];
    if (!self.javaPath) {
        NSString *d = [RLDownloadsDir() stringByAppendingPathComponent:RLDownloadsInfo()[@"java"][@"folder"] ?: @""];
        if (RLClassify(d) == RLSourceJava) self.javaPath = d;
    }
    if (self.javaPath)
        [self takeJava:self.javaPath];
    else
        [self.zone
             reset:@"Download from Apple or drop Java packages here"
            detail:
                @"Java131and142Release2.tar and JavaForMacOSX10.4Release9.tar (a folder with both), or a Behistun Java archive"];
    NSButton *dl =
        [NSButton buttonWithTitle:[NSString stringWithFormat:@"Download from Apple (%@)", RLFormatBytes(rlJavaSize())]
                           target:self
                           action:@selector(downloadJava:)];
    dl.frame = NSMakeRect(32, y - 176, 240, 30);
    [self.content addSubview:dl];
    self.zone.hidden = dl.hidden = !self.wantJava;
    self.nextB.enabled = !self.wantJava || self.javaPath;
    self.nextB.title = self.wantJava ? @"Continue" : @"Skip Java";
}

- (void)toggleJava:(NSButton *)b {
    self.wantJava = b.state == NSControlStateValueOn;
    [self goTo:RLStepJava];
}

- (BOOL)takeJava:(NSString *)p {
    if (RLClassify(p) == RLSourceJava) {
        self.javaPath = p;
        [self.zone showPath:p detail:@"Java for PowerPC - Ready to Install" ok:YES];
        self.nextB.enabled = YES;
        return YES;
    }
    [self.zone showPath:p detail:@"This does not seem to be one of Apple's PowerPC Java update packages." ok:NO];
    return NO;
}

- (void)downloadJava:(id)sender {
    [self downloadGroup:@"java" skip:rlJavaSkip() then:^(NSString *folder) { [self takeJava:folder]; }];
}

// ---- 5. iDVD support: the PowerPC ProKit from a Leopard disc ----
/// what a Leopard disc added to the install, if anything ("ProKit 4.5 from Mac OS X 10.5.4 (9E25), date")
static NSString *RLLeopardInstalled(void) {
    NSString *m =
        [NSString stringWithContentsOfFile:[RLInstallRoot() stringByAppendingPathComponent:@"leopard-prokit.txt"]
                                  encoding:NSUTF8StringEncoding
                                     error:nil];
    m = [m stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSRange r = [m rangeOfString:@"),"];
    return m.length ? (r.location != NSNotFound ? [m substringToIndex:r.location + 1] : m) : nil;
}

// The page for iDVD support (ProKit from a Leopard disc), which can be skipped.
- (void)pageLeopard {
    NSString *have = self.haveInstall ? RLLeopardInstalled() : nil;
    // a new Snow Leopard replaces the ProKit a Leopard disc added: offer the same disc again
    if (have && self.installsSnowLeopard && !self.leopardPath) {
        NSString *last = [[NSUserDefaults standardUserDefaults] stringForKey:@"SetupLeopardDisc"];
        if (last && [[NSFileManager defaultManager] fileExistsAtPath:last]) {
            self.leopardPath = last;
            self.wantLeopard = YES;
        }
    }
    CGFloat y = [self
        header:@"iDVD Support"
          text:
              @"iDVD needs ProKit to function correctly. Mac OS X Snow Leopard only includes an Intel version of it, so a Mac OS X 10.5 Leopard installation disc is required to get it. Only iDVD needs this."];
    NSButton *on = [NSButton checkboxWithTitle:@"Add iDVD support from a Mac OS X 10.5 Leopard Installation disc."
                                        target:self
                                        action:@selector(toggleLeopard:)];
    on.state = self.wantLeopard ? NSControlStateValueOn : NSControlStateValueOff;
    on.frame = NSMakeRect(34, y - 24, 550, 22);
    on.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    [self.content addSubview:on];
    if (have && !self.wantLeopard) {
        NSTextField *t =
            rlLabel([NSString stringWithFormat:@"Installed: %@. %@", have,
                        self.installsSnowLeopard
                            ? @"Installing Snow Leopard again replaces existing copies. Check the box to add it again."
                            : @"Nothing more to do here."],
                12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
        NSSize sz = [t sizeThatFits:NSMakeSize(548, 100)];
        t.frame = NSMakeRect(36, y - 34 - sz.height, 548, sz.height);
        [self.content addSubview:t];
    }
    self.zone = [[RLDropZone alloc] initWithFrame:NSMakeRect(36, y - 140, 548, 104)];
    __weak RLSetup *me = self;
    self.zone.accept = ^BOOL(NSString *p) { return [me takeLeopard:p]; };
    [self.content addSubview:self.zone];
    if (self.leopardPath)
        [self takeLeopard:self.leopardPath];
    else
        [self.zone
             reset:@"Drop the Mac OS X 10.5 Leopard Installation disc here"
            detail:
                @"A disc image file of the Mac OS X 10.5 Installation DVD (.iso or .dmg), the physical disc, or a Leopard export."];
    NSTextField *t = rlLabel(
        @"The Mac OS X 10.5 installation disc can be found on the Internet Archive or at other sites such as the Macintosh Repository.",
        12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    NSSize ts = [t sizeThatFits:NSMakeSize(548, 100)];
    t.frame = NSMakeRect(36, y - 148 - ts.height, 548, ts.height);
    [self.content addSubview:t];
    y -= ts.height - 18;  // (two lines: the rest moves down)
    NSView *lk = [self link:@"Internet Archive" url:RLLink(@"leopardArchive") at:NSMakePoint(36, y - 192)];
    NSTextField *h2 = rlLabel(@"Have a Mac running Leopard?", 13, NSFontWeightSemibold, nil);
    h2.frame = NSMakeRect(36, y - 240, 548, 18);
    [self.content addSubview:h2];
    NSTextField *t2 = rlLabel(
        @"Copy the Leopard Export Kit to it and double-click “Export from Leopard.command” there. Then choose the Behistun-Leopard-ProKit.zip it makes here instead of a disc.",
        12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    NSSize s2 = [t2 sizeThatFits:NSMakeSize(548, 200)];
    t2.frame = NSMakeRect(36, y - 246 - s2.height, 548, s2.height);
    [self.content addSubview:t2];
    NSButton *kit = [NSButton buttonWithTitle:@"Show Export Kit" target:self action:@selector(showLeopardKit:)];
    kit.frame = NSMakeRect(32, y - 284 - s2.height, 150, 30);
    [self.content addSubview:kit];
    self.zone.hidden = t.hidden = lk.hidden = h2.hidden = t2.hidden = kit.hidden = !self.wantLeopard;
    self.nextB.enabled = !self.wantLeopard || self.leopardPath;
    self.nextB.title = self.wantLeopard ? @"Continue" : @"Skip";
}

- (void)showLeopardKit:(id)sender {
    NSString *k = rlExportKit(@"Leopard Export Kit", @"import/leopard");
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:k] ]];
}

- (void)toggleLeopard:(NSButton *)b {
    self.wantLeopard = b.state == NSControlStateValueOn;
    [self goTo:RLStepLeopard];
}

// Takes a Leopard disc, an image of one or an export for iDVD support, and says in the drop zone whether it can be
// used.
- (BOOL)takeLeopard:(NSString *)p {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL dir = NO;
    [fm fileExistsAtPath:p isDirectory:&dir];
    NSString *ext = p.pathExtension.lowercaseString;
    if (rlIsLeopardExport(p, dir)) {
        self.leopardPath = p;
        [[NSUserDefaults standardUserDefaults] setObject:p forKey:@"SetupLeopardDisc"];
        [self.zone showPath:p detail:@"ProKit Exported From A Leopard Mac - Used During The Installation" ok:YES];
        self.nextB.enabled = YES;
        return YES;
    }
    if (!dir && [ext isEqualToString:@"zip"]) {
        [self.zone showPath:p detail:@"This .zip is not an export made by the Leopard Export Kit." ok:NO];
        self.leopardPath = nil;
        self.nextB.enabled = NO;
        return NO;
    }
    NSDictionary *sv =
        dir ? [NSDictionary dictionaryWithContentsOfFile:
                      [p stringByAppendingPathComponent:@"System/Library/CoreServices/SystemVersion.plist"]]
            : nil;
    BOOL ok = dir ? ([sv[@"ProductVersion"] hasPrefix:@"10.5"] &&
                        [fm fileExistsAtPath:
                                [p stringByAppendingPathComponent:@"System/Installation/Packages/Essentials.pkg"]])
                  : [@[ @"iso", @"cdr", @"toast", @"dmg" ] containsObject:ext];
    if (ok && self.discPath && [p isEqualToString:self.discPath]) {
        [self.zone
            showPath:p
              detail:@"This is a Snow Leopard (10.6) installation disc. iDVD support needs a Leopard (10.5) disc."
                  ok:NO];
        self.leopardPath = nil;
        self.nextB.enabled = NO;
        return NO;
    }
    if (!ok) {
        [self.zone showPath:p
                     detail:@"This is not a Mac OS X 10.5 Leopard installation disc or an export from a Leopard Mac."
                         ok:NO];
        self.leopardPath = nil;
        self.nextB.enabled = NO;
        return NO;
    }
    self.leopardPath = p;
    [[NSUserDefaults standardUserDefaults] setObject:p forKey:@"SetupLeopardDisc"];
    NSDictionary *a = [fm attributesOfItemAtPath:p error:nil];
    [self.zone
        showPath:p
          detail:dir ? @"Leopard Installation Disc - To Acquire The ProKit Framework"
                     : [NSString stringWithFormat:@"Leopard Installation Disc Image, %@ - Used During The Installation",
                           RLFormatBytes(a.fileSize)]
              ok:YES];
    self.nextB.enabled = YES;
    return YES;
}

// ---- Xcode 3, Apple's developer tools of Leopard (import/leopard64/import_xcode.sh) ----
/// the version of the Xcode in the subsystem ("3.1.4"), nil without one
static NSString *RLXcodeInstalled(void) {
    return [NSDictionary
        dictionaryWithContentsOfFile:[RLInstallRoot() stringByAppendingPathComponent:
                                             [rl64 ? @"Leopard/" : @"" stringByAppendingString:
                                                     @"Developer/Applications/Xcode.app/Contents/version.plist"]]]
        [@"CFBundleShortVersionString"];
}

// The page for Xcode 3, which can be skipped.
- (void)pageXcode {
    NSString *have = self.haveInstall ? RLXcodeInstalled() : nil;
    CGFloat y = [self
        header:@"Xcode"
          text:
              [@"Xcode 3 is Apple's developer tools for Mac OS X Leopard. " stringByAppendingString:
                      rl64
                          ? @"It builds programs for PowerPC and Intel Macs, 32-bit and 64-bit, and debugs the PowerPC ones. It is kept inside the subsystem's folder and does not interfere with this Mac's Xcode."
                          : @"It builds programs for PowerPC and Intel Macs, 32-bit and 64-bit, and debugs the 32-bit PowerPC ones. It is kept inside the subsystem's folder and does not interfere with this Mac's Xcode."]];
    NSButton *on = [NSButton checkboxWithTitle:@"Install Xcode 3 from its disk image"
                                        target:self
                                        action:@selector(toggleXcode:)];
    on.state = self.wantXcode ? NSControlStateValueOn : NSControlStateValueOff;
    on.frame = NSMakeRect(34, y - 24, 550, 22);
    on.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    [self.content addSubview:on];
    if (have && !self.wantXcode) {
        NSTextField *t = rlLabel([NSString stringWithFormat:@"Installed: Xcode %@. %@", have,
                                     self.installsSnowLeopard && rl64
                                         ? @"Reinstalling Leopard removes it. Check the box to install it again."
                                         : @"Nothing more to do here."],
            12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
        t.frame = NSMakeRect(36, y - 66, 548, 32);
        [self.content addSubview:t];
    }
    self.zone = [[RLDropZone alloc] initWithFrame:NSMakeRect(36, y - 140, 548, 104)];
    __weak RLSetup *me = self;
    self.zone.accept = ^BOOL(NSString *p) { return [me takeXcode:p]; };
    [self.content addSubview:self.zone];
    if (self.xcodePath)
        [self takeXcode:self.xcodePath];
    else
        [self.zone
             reset:@"Drop the Xcode 3 disk image here"
            detail:
                @"Xcode 3.1.4 for Mac OS X 10.5 (xcode314_2809_developerdvd.dmg). Xcode 3.0 and 3.1 can be used too."];
    NSTextField *t = rlLabel(
        @"Apple keeps its older developer tools at developer.apple.com, for anyone with a free Apple developer account. Installing takes a few minutes and about 6 GB of free space. "
        @"Behistun Launcher lists Xcode and its other apps afterwards, and “/Library/Behistun/behistun-dev” runs its command-line tools in Terminal.",
        12, NSFontWeightRegular, [NSColor secondaryLabelColor]);
    NSSize ts = [t sizeThatFits:NSMakeSize(548, 100)];
    t.frame = NSMakeRect(36, y - 150 - ts.height, 548, ts.height);
    [self.content addSubview:t];
    NSView *lk = [self link:@"Apple Developer Downloads"
                        url:[NSURL URLWithString:@"https://developer.apple.com/download/all/"]
                         at:NSMakePoint(36, y - 178 - ts.height)];
    self.zone.hidden = t.hidden = lk.hidden = !self.wantXcode;
    self.nextB.enabled = !self.wantXcode || self.xcodePath;
    self.nextB.title = self.wantXcode ? @"Continue" : @"Skip";
}

- (void)toggleXcode:(NSButton *)b {
    self.wantXcode = b.state == NSControlStateValueOn;
    [self goTo:RLStepXcode];
}

- (BOOL)takeXcode:(NSString *)p {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL dir = NO, ok = NO;
    [fm fileExistsAtPath:p isDirectory:&dir];
    // (a disc or folder: its packages; an image: by its kind, the import checks what is in it)
    if (dir)
        for (NSString *d in @[ @"Packages", @"Optional Installs/Xcode Tools/Packages", @"Xcode Tools/Packages", @"" ])
            ok |= [fm fileExistsAtPath:[[p stringByAppendingPathComponent:d]
                                           stringByAppendingPathComponent:@"DeveloperTools.pkg"]];
    else
        ok = [@[ @"dmg", @"iso", @"cdr" ] containsObject:p.pathExtension.lowercaseString];
    if (!ok) {
        [self.zone showPath:p detail:@"This is not a disk image of Xcode 3." ok:NO];
        self.xcodePath = nil;
        self.nextB.enabled = NO;
        return NO;
    }
    self.xcodePath = p;
    [self.zone showPath:p
                 detail:dir ? @"Xcode 3 Disc - Ready to Install"
                            : [NSString stringWithFormat:@"Disk Image, %@ - Ready to Install",
                                  RLFormatBytes([fm attributesOfItemAtPath:p error:nil].fileSize)]
                     ok:YES];
    self.nextB.enabled = YES;
    return YES;
}

// ---- 7. install ----
/// what the install will do: replace Snow Leopard (a disc or an export; rl64: Leopard), and/or add Java
- (BOOL)installsSnowLeopard {
    return self.discPath || self.slPath;
}

- (BOOL)installsJava {
    return self.wantJava && self.javaPath;
}

- (BOOL)installsXcode {
    return self.wantXcode && self.xcodePath;
}

- (BOOL)installsLeopard {
    return !rl64 && self.wantLeopard && self.leopardPath;
}

// Shows what will be installed, before the Install button is clicked; while installing, the progress page.
- (void)pageInstall {
    if (self.installing || self.installed) {
        [self showProgressPage];
        return;
    }
    BOOL any = self.installsSnowLeopard || self.installsJava || self.installsLeopard || self.installsXcode;
    CGFloat y = [self
        header:any ? @"Ready to Install" : @"Nothing to Install"
          text:
              any ? @"Setup will install Behistun for every user of this Mac under /Library/Behistun and the launcher in the /Applications folder."
                  : @"No extras were chosen. Go back to choose or close Setup."];
    NSString *sl = self.discPath ? [NSString stringWithFormat:@"%@, with %lu updates", self.discPath.lastPathComponent,
                                       (unsigned long)RLUpdateFiles().count]
                   : self.slPath ? self.slPath.lastPathComponent
                                 : @"Already installed: No changes were made";
    NSArray *xc = @[
        @"hammer.fill", @"Xcode",
        self.installsXcode                                            ? self.xcodePath.lastPathComponent
        : (RLXcodeInstalled() && !(self.installsSnowLeopard && rl64)) ? @"Already Installed"
                                                                      : @"Not now"
    ];
    NSArray *rows = rl64 ? @[ @[ @"opticaldisc.fill", @"Leopard", sl ],
                            @[ @"cup.and.saucer.fill", @"PowerPC Java 1.3.1 and 1.4.2", self.installsJava ? self.javaPath.lastPathComponent : @"Not now" ],
                            xc ]
                  : @[ @[ @"opticaldisc.fill", @"Snow Leopard", sl ],
                       @[ @"cup.and.saucer.fill", @"PowerPC Java", self.installsJava ? self.javaPath.lastPathComponent : @"Not now" ],
                       @[ @"film.fill", @"iDVD Support", self.installsLeopard ? [@"ProKit from " stringByAppendingString:self.leopardPath.lastPathComponent]
                                                                              : (RLLeopardInstalled() && !self.installsSnowLeopard) ? @"Already Installed" : @"Not now" ], xc ];
    for (NSArray *r in rows) {
        [self card:r[0] color:[NSColor controlAccentColor] title:r[1] text:r[2] y:y height:56];
        y -= 64;
    }
    if (self.discPath) {
        NSTextField *t = rlLabel(
            [NSString stringWithFormat:
                    @"Getting %@ ready takes 5–30 minutes and about %@ GB of free space during the installation process.",
                kOS, rl64 ? @"10" : @"12"],
            12, NSFontWeightRegular, [NSColor tertiaryLabelColor]);
        t.frame = NSMakeRect(36, y - 34, 548, 34);
        [self.content addSubview:t];
    }
    self.nextB.title = @"Install";
    self.nextB.enabled = any;
    self.backB.hidden = NO;
}

// The page with the progress bar and the log; the log is read again every 0.7 seconds.
- (void)showProgressPage {
    CGFloat y = [self header:self.installed ? @"Installed" : @"Installing Behistun"
                        text:self.installed  ? @"Everything is installed."
                             : self.discPath ? @"This takes 5-30 minutes. You can keep using your Mac."
                                             : @"This takes 5-30 minutes. You can keep using your Mac."];
    self.phase = rlLabel(@"Starting…", 13, NSFontWeightMedium, nil);
    self.phase.frame = NSMakeRect(36, y - 22, 548, 20);
    self.phase.lineBreakMode = NSLineBreakByTruncatingTail;
    [self.content addSubview:self.phase];
    self.bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(36, y - 50, 548, 20)];
    self.bar.indeterminate = NO;
    self.bar.minValue = 0;
    self.bar.maxValue = 1;
    [self.content addSubview:self.bar];
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(36, 10, 548, y - 70)];
    sv.hasVerticalScroller = YES;
    sv.borderType = NSNoBorder;
    sv.wantsLayer = YES;
    sv.layer.cornerRadius = 8;
    self.logView = [[NSTextView alloc] initWithFrame:sv.bounds];
    self.logView.editable = NO;
    self.logView.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    self.logView.textColor = [NSColor secondaryLabelColor];
    self.logView.backgroundColor = [[NSColor labelColor] colorWithAlphaComponent:0.04];
    self.logView.textContainerInset = NSMakeSize(6, 6);
    sv.documentView = self.logView;
    [self.content addSubview:sv];
    self.nextB.enabled = self.installed;
    self.nextB.title = @"Continue";
    self.backB.hidden = YES;
    [self pollLog];
    if (self.installing)
        self.poll = [NSTimer scheduledTimerWithTimeInterval:0.7
                                                     target:self
                                                   selector:@selector(pollLog)
                                                   userInfo:nil
                                                    repeats:YES];
}

static NSString *rlShellQuote(NSString *s) {
    return [NSString stringWithFormat:@"'%@'", [s stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"]];
}

// (per user: another admin's earlier run leaves its files in /tmp, which this user can't replace)
- (NSString *)logPath {
    return [NSString stringWithFormat:@"/tmp/BehistunSetup.%u.log", (unsigned)getuid()];
}

/// the install as one shell script, run once as root (one password): the disc import, install.sh, Java
- (NSString *)installScript {
    NSString *root = RLInstallRoot();
    NSMutableString *sh =
        [NSMutableString stringWithString:@"#!/bin/bash\nset -o pipefail\nexport PATH=/usr/bin:/bin:/usr/sbin:/sbin\n"];
    // whose session the helper agents load into (install.sh): the script runs as root
    [sh appendFormat:@"export BEHISTUN_CONSOLE_USER=%@\n", rlShellQuote(NSUserName())];
    if (RLTestRoot()) {
        NSString *work = [RLTestRoot().stringByDeletingLastPathComponent
            stringByAppendingPathComponent:@"BehistunSetup-work"];
        [sh appendFormat:@"W=%@\nrm -rf \"$W\"; mkdir -p \"$W\"\ntrap 'rm -rf \"$W\"' EXIT\n", rlShellQuote(work)];
    } else {
        [sh appendString:@"W=$(mktemp -d /private/var/tmp/BehistunSetup.XXXXXX) || exit 1\ntrap 'rm -rf \"$W\"' EXIT\n"];
    }
    NSString *export = [self inputPath:self.slPath];
    BOOL discExport = NO;
    if (self.discPath) {
        // the updates, wherever they were found, as one folder of links
        [sh appendString:@"mkdir -p \"$W/updates\"\n"];
        for (NSDictionary *u in RLUpdateFiles())
            [sh appendFormat:@"ln -s %@ \"$W/updates/\"%@\n",
                rlShellQuote([self inputPath:self.updates[u[@"name"]]] ?: @"/missing"), rlShellQuote(u[@"name"])];
        if (rl64) {  // Leopard's files, then the helper agents that go with them (install.sh)
            NSString *instSh = rlShellQuote([kSetupDir stringByAppendingPathComponent:@"install.sh"]);
            NSString *where =
                RLTestRoot() ? [NSString stringWithFormat:@"--root %@ --no-agents", rlShellQuote(root)] : @"--system";
            if (!RLHaveMacOSX())
                [sh appendFormat:@"[ -x %@ ] || %@ --base %@ --no-apps --no-agents || exit 1\n",
                    rlShellQuote([root stringByAppendingPathComponent:@"native/ppcx64"]), instSh, where];
            [sh appendFormat:@"bash %@ --dvd %@ --updates \"$W/updates\" --work \"$W/dvd\" --root %@ || exit 1\n",
                rlShellQuote([kSetupDir stringByAppendingPathComponent:@"import/leopard64/import_leopard.sh"]),
                rlShellQuote([self inputPath:self.discPath]), rlShellQuote(root)];
            [sh appendFormat:@"%@ %@ %@ --no-apps || exit 1\n", instSh, RLHaveMacOSX() ? @"--update" : @"--base",
                where];
        } else {
            [sh appendFormat:
                    @"bash %@ --dvd %@ --updates \"$W/updates\" --work \"$W/dvd\" \"$W/Behistun-SL-export.tar.gz\" || exit 1\n",
                rlShellQuote([kSetupDir stringByAppendingPathComponent:@"import/dvd/import_from_dvd.sh"]),
                rlShellQuote([self inputPath:self.discPath])];
            discExport = YES;
        }
    }
    if (export || discExport) {
        [sh appendString:@"echo '==> Checking the Snow Leopard files...'\n"];
        NSString *where =
            RLTestRoot() ? [NSString stringWithFormat:@"--root %@ --no-agents", rlShellQuote(root)] : @"--system";
        [sh appendFormat:@"%@ %@ --no-apps %@ || exit 1\n",
            rlShellQuote([kSetupDir stringByAppendingPathComponent:@"install.sh"]), where,
            discExport ? @"\"$W/Behistun-SL-export.tar.gz\"" : rlShellQuote(export)];
    }
    if (self.installsJava) {
        NSString *ja = [root stringByAppendingPathComponent:@"Behistun-Java-PPC.tar.gz"],
                 *src = [self inputPath:self.javaPath];
        BOOL isArchive = [src.lowercaseString hasSuffix:@".tar.gz"] && RLClassify(src) == RLSourceJava &&
                         ![src.lastPathComponent hasPrefix:@"Java"];
        [sh appendString:@"echo '==> Installing PowerPC Java...'\n"];
        if (!isArchive) {
            NSMutableString *srcs = [NSMutableString string];
            BOOL dir = NO;
            [[NSFileManager defaultManager] fileExistsAtPath:src isDirectory:&dir];
            if (dir) {
                for (NSString *n in
                    @[
                        @"JavaForMacOSX10.5Update10.pkg", @"Java131and142Release2.tar", @"JavaForMacOSX10.4Release9.tar"
                    ]) {
                    NSString *p = [src stringByAppendingPathComponent:n];
                    if (![rlJavaSkip() containsObject:n] && [[NSFileManager defaultManager] fileExistsAtPath:p])
                        [srcs appendFormat:@"%@ ", rlShellQuote(p)];
                }
            }
            if (!srcs.length) [srcs appendString:rlShellQuote(src)];
            [sh appendFormat:@"bash %@ -o %@ %@|| exit 1\n",
                rlShellQuote([kSetupDir stringByAppendingPathComponent:@"import/java/import_java_from_media.sh"]),
                rlShellQuote(ja), srcs];
            src = ja;
        }
        [sh appendFormat:@"%@%@ %@ || exit 1\nrm -f %@\n",
            rlShellQuote([root stringByAppendingPathComponent:@"tools/install_java.sh"]), rl64 ? @" --leopard" : @"",
            rlShellQuote(src), rlShellQuote(ja)];
    }
    if (self.installsLeopard)
        [sh appendFormat:@"bash %@ --dvd %@ --root %@ || exit 1\n",
            rlShellQuote([kSetupDir stringByAppendingPathComponent:@"import/leopard/import_prokit.sh"]),
            rlShellQuote([self inputPath:self.leopardPath]), rlShellQuote(root)];
    if (self.installsXcode)
        [sh appendFormat:@"echo '==> Installing Xcode...'\nbash %@ %@ %@ || exit 1\n",
            rlShellQuote([kSetupDir stringByAppendingPathComponent:@"import/leopard64/import_xcode.sh"]),
            rlShellQuote([self inputPath:self.xcodePath]),
            rlShellQuote(rl64 ? [root stringByAppendingPathComponent:@"Leopard"] : root)];
    [sh appendString:@"echo '==> BEHISTUN-SETUP-DONE'\n"];
    return sh;
}

/// The install script runs as root through "do shell script ... with administrator privileges", and macOS's
/// privacy protection keeps that root process out of Desktop, Documents, Downloads, iCloud Drive and removable
/// volumes ("hdiutil: attach failed - Operation not permitted"), even for a file chosen here: it cannot ask
/// for access, and it does not count as Behistun Launcher. So Behistun Launcher, which may read what the person
/// chose, copies each chosen file there to kStageDir first and the script reads the copies. On the same APFS
/// disk a copy is a clone (instant, no space used), even for an 8 GB install disc image.
#define kStageDir ([NSString stringWithFormat:@"/private/var/tmp/BehistunSetup-in.%u", (unsigned)getuid()])

- (NSString *)inputPath:(NSString *)p {
    return p ? (self.staged[p] ?: p) : nil;
}

- (BOOL)stage:(NSString *)p error:(NSString **)why {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL dir = NO;
    if (!p.length || self.staged[p] || ![fm fileExistsAtPath:p isDirectory:&dir]) return YES;
    NSString *src = p.stringByResolvingSymlinksInPath;
    BOOL inHome = [src hasPrefix:[NSHomeDirectory() stringByAppendingString:@"/"]];
    if (!inHome && !([src hasPrefix:@"/Volumes/"] && !dir)) return YES;  // (a mounted disc is read in place)
    NSString *d =
        [kStageDir stringByAppendingPathComponent:[NSString stringWithFormat:@"%lu", (unsigned long)self.staged.count]];
    NSError *e = nil;
    if (![fm createDirectoryAtPath:d
            withIntermediateDirectories:YES
                             attributes:@{NSFilePosixPermissions : @0755}
                                  error:&e] ||
        ![fm copyItemAtPath:src toPath:[d stringByAppendingPathComponent:p.lastPathComponent] error:&e]) {
        if (why)
            *why = [NSString stringWithFormat:@"%@ could not be read: %@", p.lastPathComponent, e.localizedDescription];
        return NO;
    }
    self.staged[p] = [d stringByAppendingPathComponent:p.lastPathComponent];
    return YES;
}

- (BOOL)stageInputs:(NSString **)why {
    self.staged = [NSMutableDictionary dictionary];
    [[NSFileManager defaultManager] removeItemAtPath:kStageDir error:nil];
    NSMutableArray *ps = [NSMutableArray array];
    if (self.discPath) {
        [ps addObject:self.discPath];
        for (NSDictionary *u in RLUpdateFiles())
            if (self.updates[u[@"name"]]) [ps addObject:self.updates[u[@"name"]]];
    } else if (self.slPath)
        [ps addObject:self.slPath];
    if (self.installsJava && self.javaPath) [ps addObject:self.javaPath];
    if (self.installsLeopard) [ps addObject:self.leopardPath];
    if (self.installsXcode) [ps addObject:self.xcodePath];
    for (NSString *p in ps)
        if (![self stage:p error:why]) return NO;
    return YES;
}

// Copies the chosen files to where the administrator can read them and runs the install script with the
// administrator's rights (macOS asks for the password), all in the background.
- (void)startInstall {
    if (![[NSFileManager defaultManager]
            isExecutableFileAtPath:[kSetupDir stringByAppendingPathComponent:@"install.sh"]]) {
        [self alert:@"Behistun's installer files are missing" text:@"Please reinstall Behistun"];
        return;
    }
    NSString *script = [NSTemporaryDirectory() stringByAppendingPathComponent:@"BehistunSetup.sh"];
    [[NSFileManager defaultManager] removeItemAtPath:self.logPath error:nil];
    [@"==> Preparing the files you chose\n" writeToFile:self.logPath
                                             atomically:NO
                                               encoding:NSUTF8StringEncoding
                                                  error:nil];
    NSString *cmd = [NSString stringWithFormat:@"/bin/bash %@ > %@ 2>&1", rlShellQuote(script), rlShellQuote(self.logPath)];
    NSString *as = [NSString stringWithFormat:
            @"do shell script \"%@\" with prompt \"Behistun Setup installs Behistun for every user of this Mac.\" with administrator privileges",
        [[cmd stringByReplacingOccurrencesOfString:@"\\"
                                        withString:@"\\\\"] stringByReplacingOccurrencesOfString:@"\""
                                                                                      withString:@"\\\""]];
    self.installing = YES;
    [self showProgressPage];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      NSDictionary *err = nil;
      NSString *why = nil;
      if (![self stageInputs:&why] || ![self.installScript writeToFile:script
                                                            atomically:YES
                                                              encoding:NSUTF8StringEncoding
                                                                 error:nil]) {
          NSString *line = [NSString stringWithFormat:@"error: %@\n", why ?: @"/tmp is not writable"];
          NSFileHandle *h = [NSFileHandle fileHandleForWritingAtPath:self.logPath];
          [h seekToEndOfFile];
          [h writeData:[line dataUsingEncoding:NSUTF8StringEncoding]];
          [h closeFile];
          dispatch_async(dispatch_get_main_queue(), ^{ [self installEnded:@{NSAppleScriptErrorNumber : @1}]; });
          return;
      }
      if (RLTestRoot()) {  // test install: this user's own folder, no password
          NSTask *t = [NSTask launchedTaskWithLaunchPath:@"/bin/bash" arguments:@[ @"-c", cmd ]];
          [t waitUntilExit];
          if (t.terminationStatus) err = @{NSAppleScriptErrorNumber : @(t.terminationStatus)};
      } else {
          NSAppleScript *s = [[NSAppleScript alloc] initWithSource:as];
          [s executeAndReturnError:&err];
      }
      dispatch_async(dispatch_get_main_queue(), ^{ [self installEnded:err]; });
    });
}

/// progress: the last "==> " line of the log, by its start (the disc import's phases, then install.sh's, then Java's)
static const struct {
    const char *prefix;
    double at;
} kPhases[] = {{"Checking the Leopard updates", 0.01}, {"Unpacking Leopard from the disc", 0.03},
    {"Keeping the Leopard files", 0.80}, {"Leopard files ready", 0.85}, {"Checking the Snow Leopard updates", 0.01},
    {"Opening the Snow Leopard install disc", 0.02}, {"Unpacking Snow Leopard from the disc", 0.03},
    {"Collecting the files Behistun needs", 0.35}, {"Packing the Snow Leopard files", 0.42},
    {"Checking the Snow Leopard files", 0.45}, {"Unpacking the Snow Leopard", 0.55}, {"Applying", 0.70},
    {"Installing the Behistun runtime", 0.80}, {"Installing PowerPC Java", 0.92},
    {"Opening the Leopard install disc", 0.02}, {"Taking ProKit", 0.96}, {"Installing ProKit", 0.98},
    {"Installing Xcode", 0.94}, {"BEHISTUN-SETUP-DONE", 1.0}};

- (void)pollLog {
    NSString *log = [NSString stringWithContentsOfFile:self.logPath encoding:NSUTF8StringEncoding error:nil];
    if (!log) return;
    if (self.logView && ![self.logView.string isEqualToString:log]) {
        self.logView.string = log;
        [self.logView scrollToEndOfDocument:nil];
    }
    __block NSString *last = nil;
    [log enumerateLinesUsingBlock:^(NSString *l, BOOL *stop) {
      if ([l hasPrefix:@"==> "]) last = [l substringFromIndex:4];
    }];
    if (!last) return;
    double at = self.bar.doubleValue;
    for (size_t i = 0; i < sizeof kPhases / sizeof kPhases[0]; i++)
        if ([last hasPrefix:@(kPhases[i].prefix)]) at = MAX(at, kPhases[i].at);
    if (![last isEqualToString:@"BEHISTUN-SETUP-DONE"]) self.phase.stringValue = last;
    self.bar.doubleValue = self.installed ? 1 : MIN(at + 0.001, 0.98);  // creeps forward within a phase
}

// The install script has ended: goes on to the last page, back if the password wasn't given, or shows what failed.
// It has worked only if its last line, BEHISTUN-SETUP-DONE, is in the log.
- (void)installEnded:(NSDictionary *)err {
    [self.poll invalidate];
    self.poll = nil;
    [[NSFileManager defaultManager] removeItemAtPath:kStageDir error:nil];  // (the copies; the originals stay)
    self.installing = NO;
    [self pollLog];
    NSString *log = [NSString stringWithContentsOfFile:self.logPath encoding:NSUTF8StringEncoding error:nil] ?: @"";
    BOOL ok = !err && [log containsString:@"BEHISTUN-SETUP-DONE"];
    if ([err[NSAppleScriptErrorNumber] integerValue] == -128) {  // password dialog cancelled
        [self goTo:RLStepInstall];
        return;
    }
    if (!ok) {
        self.phase.stringValue = @"Setup could not finish";
        self.phase.textColor = [NSColor systemRedColor];
        NSMutableArray *last = [NSMutableArray array];
        [log enumerateLinesUsingBlock:^(NSString *l, BOOL *stop) {
          if ([l hasPrefix:@"error:"] || [l containsString:@"FAILED"]) [last addObject:l];
        }];
        [self alert:@"Behistun could not be installed"
               text:[NSString stringWithFormat:@"%@\n\nThe full log is below and in %@. Please try again.",
                        last.count ? [last componentsJoinedByString:@"\n"] : @"See the log for more details.",
                        self.logPath]];
        self.nextB.title = @"Try Again";
        self.nextB.enabled = YES;
        self.backB.hidden = NO;
        return;
    }
    self.installed = YES;
    [self goTo:RLStepDone];
    [[NSNotificationCenter defaultCenter] postNotificationName:@"RLSetupInstalled" object:nil];
}

// ---- 8. done ----
- (void)pageDone {
    [self header:@"Behistun is Ready" text:@"PowerPC applications can now be opened in the Behistun Launcher."];
    NSImageView *iv = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"checkmark.seal.fill"
                                                                accessibilityDescription:nil]];
    iv.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:96 weight:NSFontWeightRegular];
    iv.contentTintColor = [NSColor systemGreenColor];
    iv.frame = NSMakeRect(250, 150, 120, 120);
    [self.content addSubview:iv];
    self.nextB.title = @"Open Behistun Launcher";
    [self.nextB sizeToFit];
    NSRect f = self.nextB.frame;
    f.size.width = MAX(f.size.width + 24, 120);
    f.size.height = 32;
    f.origin.x = 860 - 24 - f.size.width;
    self.nextB.frame = f;
}

@end

static BOOL rlHave(NSString *part) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *roots = RLTestRoot() ? @[ RLTestRoot() ] : @[
        @"/Library/Behistun", [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Behistun"]
    ];
    for (NSString *r in roots) {
        if ([fm isExecutableFileAtPath:[r stringByAppendingPathComponent:@"ppcx"]] &&
            [fm fileExistsAtPath:[r stringByAppendingPathComponent:part]])
            return YES;
    }
    return NO;
}

BOOL RLHaveMacOSX(void) {
    return rlHave(@"System/Library/Frameworks/Carbon.framework");
}

BOOL RLHaveLeopard(void) {
    return rlHave(@"Leopard/System/Library/Frameworks/Carbon.framework");
}

BOOL RLHaveClassic(void) {
    return rlHave(@"Classic/System/Library/CoreServices/SystemVersion.plist");
}

BOOL RLSetupNeeded(void) {
    return !RLHaveMacOSX() && !RLHaveLeopard() && !RLHaveClassic();
}
