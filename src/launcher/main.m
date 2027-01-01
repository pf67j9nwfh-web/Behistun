// Behistun Launcher - run, patch and manage PowerPC programs on Apple silicon Macs (Behistun for
// Golden Gate: macOS 11 and later, developed on macOS 27).
//
// The window lists the PowerPC programs found in /Applications, ~/Applications and ~/Downloads, those
// Search This Mac found on any disk, and anything dropped on the window or the Dock icon. Each row
// shows the program's icon, what it is and where, and a badge (Not Patched, Patched, Launcher,
// Universal, Install, Running). The toolbar's filter narrows the list.
// For the selected program (the action bar shows only what applies):
//   Open           run it with Behistun (output goes to ~/Library/Logs/Behistun/<name>.log)
//   Patch          make the app itself start through Behistun on a Finder double-click
//                  (behistun_patch.py keeps the original PowerPC executable and adds a small stub)
//   Unpatch        restore the original executable
//   Make Launcher  a separate launcher app in ~/Applications/Behistun (read-only disks, single-file
//                  Classic Carbon apps; for a Universal app, a "<name> (PowerPC)" launcher)
//   Show Log       the last run's output in Console
// Toolbar: Search This Mac, Add, Run Installer, Preference Panes
// (PowerPC .prefPane bundles, each in its own "Preference Pane" host), Patch All, Settings, Filter.
// Universal apps (PowerPC and Intel code) are listed (File > List Universal Apps turns that off); Patch
// makes them open with a double-click like a PowerPC app, Launcher makes a "(PowerPC)" launcher instead.
// One with 64-bit Intel code, which macOS's Rosetta 2 runs, is listed too, but Patch All leaves it alone.
// Installer packages and screen savers get Install. (Dashboard widgets are not supported: macOS has no Dashboard.)
// A banner above the list says when Behistun is not set up yet (Open Setup).
//
// Behistun Setup (setup.m): the assistant that installs Behistun's Apple files; opens by itself until
// they are in place, and from File > Behistun Setup.
// App Settings (settings.m): environment switches for every app or one, read by the behistun script.
//
// build: src/launcher/build.sh
#include <sys/xattr.h>
#import <Cocoa/Cocoa.h>
#import "update.h"
#import "settings.h"
#import "setup.h"
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

typedef NS_ENUM(NSInteger, RLKind) { RLKindMachO, RLKindCFM, RLKindPackage, RLKindSaver, RLKindTool };

static void clearQuarantine(NSString *p, BOOL always);
@interface RLItem : NSObject
@property(copy) NSString *path, *name, *status;
@property RLKind kind;
@property BOOL patched, running, flat, classic;  // flat: single-file app; classic: Classic Mac OS only
@property BOOL universal;  // Intel + PowerPC: runs natively; Open runs its PowerPC slice
@property BOOL macRuns;  // Universal, and macOS opens it too (64-bit Intel code, with Rosetta 2)
@property BOOL wasUniversal;  // a Universal app patched in place (now runs its PowerPC slice)
@property BOOL readOnly, roKnown;  // on a read-only disk (or not ours to change): nothing to patch
@property(strong) NSImage *icon;
@property(copy) NSString *settingsKey;  // App Settings (settings.m), found on first use
@end
@implementation RLItem
@end

// A disk that Classic can mount by itself when it is needed: a disk image that Classic Setup made, or the disk of the
// chosen System Folder. What is on it stays in the list while it isn't mounted, kept in this file with its icons.
static BOOL rlOnClassicDisk(NSString *p) {
    NSArray *c = p.pathComponents;
    if (c.count < 4 || ![c[1] isEqualToString:@"Volumes"]) return NO;
    NSString *d = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/" kSubsystemClassic];
    if ([[NSFileManager defaultManager] fileExistsAtPath:[NSString stringWithFormat:@"%@/%@.sparseimage", d, c[2]]])
        return YES;
    NSDictionary *f = CFBridgingRelease(CFPreferencesCopyValue(
        CFSTR("SystemFolder"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost));
    NSString *s = [f isKindOfClass:[NSDictionary class]] ? f[@"FullPath"] : nil;
    return [s isKindOfClass:[NSString class]] && [s hasPrefix:[NSString stringWithFormat:@"/Volumes/%@/", c[2]]];
}

static BOOL rlDiskAway(NSString *p) {
    NSArray *c = p.pathComponents;
    return c.count > 3 && [c[1] isEqualToString:@"Volumes"] &&
           ![[NSFileManager defaultManager] fileExistsAtPath:[@"/Volumes" stringByAppendingPathComponent:c[2]]];
}

static NSString *rlAwayFile(void) {
    return
        [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/Behistun/Mac OS 9 Items.plist"];
}

// Keeps the list's entries on Mac OS 9 disk images in a file, icons too, so that they can be listed while the disk
// isn't mounted.
static void rlSaveAway(NSArray *items) {
    NSMutableArray *a = [NSMutableArray array];
    for (RLItem *i in items)
        if (rlOnClassicDisk(i.path)) {
            NSMutableDictionary *d = [@{
                @"path" : i.path,
                @"name" : i.name ?: @"",
                @"status" : i.status ?: @"",
                @"kind" : @(i.kind),
                @"patched" : @(i.patched),
                @"flat" : @(i.flat),
                @"classic" : @(i.classic),
                @"universal" : @(i.universal)
            } mutableCopy];
            NSRect b = NSMakeRect(0, 0, 32, 32);
            CGImageRef g = [i.icon CGImageForProposedRect:&b context:nil hints:nil];
            NSData *png =
                g ? [[[NSBitmapImageRep alloc] initWithCGImage:g] representationUsingType:NSBitmapImageFileTypePNG
                                                                               properties:@{}]
                  : nil;
            if (png) d[@"icon"] = png;
            [a addObject:d];
        }
    [[NSFileManager defaultManager] createDirectoryAtPath:rlAwayFile().stringByDeletingLastPathComponent
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    [a writeToFile:rlAwayFile() atomically:YES];
}

static NSArray *rlLoadAway(void) {  // those whose disk isn't mounted
    NSMutableArray *a = [NSMutableArray array];
    for (NSDictionary *d in [NSArray arrayWithContentsOfFile:rlAwayFile()]) {
        if (!rlDiskAway(d[@"path"]) || !rlOnClassicDisk(d[@"path"])) continue;
        RLItem *i = [RLItem new];
        i.path = d[@"path"];
        i.name = d[@"name"];
        i.status = d[@"status"];
        i.kind = [d[@"kind"] integerValue];
        i.patched = [d[@"patched"] boolValue];
        i.flat = [d[@"flat"] boolValue];
        i.classic = [d[@"classic"] boolValue];
        i.universal = [d[@"universal"] boolValue];
        i.icon = d[@"icon"] ? [[NSImage alloc] initWithData:d[@"icon"]]
                            : [[NSWorkspace sharedWorkspace] iconForFileType:NSFileTypeForHFSTypeCode('APPL')];
        i.icon.size = NSMakeSize(32, 32);
        [a addObject:i];
    }
    return a;
}

#define kSubTag 640  // the menu items for a choice of subsystem

static BOOL rlHasSettings(RLItem *it) {  // apps and tools run through the behistun script
    return it.kind == RLKindMachO || it.kind == RLKindCFM || it.kind == RLKindTool;
}

static NSString *rlSettingsKey(RLItem *it) {
    if (!it.settingsKey) it.settingsKey = RLSettingsKeyForPath(it.path);
    return it.settingsKey;
}

// An app on a read-only disk (an installer CD, a disk image) or that this account cannot change can't
// be patched: its Patch button is hidden (Open and Launcher still work). A single-file Carbon app's
// "patch" is a launcher in ~/Applications/Behistun, so it is never read-only in that sense.
static BOOL rlReadOnly(RLItem *it) {
    if (it.flat || (it.kind != RLKindMachO && it.kind != RLKindCFM)) return NO;
    if (!it.roKnown) {
        NSNumber *ro = nil;
        [[NSURL fileURLWithPath:it.path] getResourceValue:&ro forKey:NSURLVolumeIsReadOnlyKey error:nil];
        NSString *w = [it.path.pathExtension.lowercaseString isEqualToString:@"app"]
                          ? [it.path stringByAppendingPathComponent:@"Contents"]
                          : it.path.stringByDeletingLastPathComponent;
        it.readOnly = ro.boolValue || ![[NSFileManager defaultManager] isWritableFileAtPath:w];
        it.roKnown = YES;
    }
    return it.readOnly;
}

static BOOL rlHasPEF(NSString *f) {  // a PEF container in the first 64 KB, not a Mach-O file (as oah_is_cfm)
    NSFileHandle *h = [NSFileHandle fileHandleForReadingAtPath:f];
    NSData *d = [h readDataOfLength:65536];
    [h closeFile];
    if (d.length < 8) return NO;
    const uint8_t *b = d.bytes;
    uint32_t m = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
    if (m == 0xfeedface || m == 0xcefaedfe || m == 0xcafebabe || m == 0xfeedfacf || m == 0xcffaedfe) return NO;
    return [d rangeOfData:[@"Joy!peff" dataUsingEncoding:NSASCIIStringEncoding]
                  options:0
                    range:NSMakeRange(0, d.length)]
               .location != NSNotFound;
}

// Items taken off the list (File > Remove from List): kept out of later scans and searches until
// added again by hand, or File > Show Removed Items brings them all back.
static NSArray<NSString *> *rlRemoved(void) {
    return [[NSUserDefaults standardUserDefaults] stringArrayForKey:@"RLRemovedItems"] ?: @[];
}

static BOOL rlIsRemoved(NSString *p) {
    return [rlRemoved() containsObject:p];
}

static void rlSetRemoved(NSString *p, BOOL removed) {
    NSMutableArray *a = [rlRemoved() mutableCopy];
    [a removeObject:p];
    if (removed) [a addObject:p];
    [[NSUserDefaults standardUserDefaults] setObject:a forKey:@"RLRemovedItems"];
}

// A Carbon application that Mac OS 9 can run too: a single file of type APPL that uses CarbonLib, or a bundle with a
// program for Mac OS 9 in it (scripts/behistun, oah_classic_part, decides the same way)
static BOOL rlRunsInBoth(NSString *p) {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL dir = NO;
    if (![fm fileExistsAtPath:p isDirectory:&dir]) return NO;
    BOOL (^cfm)(NSString *) =
        ^BOOL(NSString *f) { return [fm attributesOfItemAtPath:f error:nil].fileHFSTypeCode == 'APPL' && rlHasPEF(f); };
    if (!dir) {
        NSData *d = [NSData dataWithContentsOfFile:p options:NSDataReadingMappedAlways error:nil];
        return cfm(p) && [d rangeOfData:[@"CarbonLib" dataUsingEncoding:NSASCIIStringEncoding]
                                options:0
                                  range:NSMakeRange(0, MIN(d.length, 8388608))]
                                 .location != NSNotFound;
    }
    NSString *c = [p stringByAppendingPathComponent:@"Contents"],
             *mc = [c stringByAppendingPathComponent:@"MacOSClassic"];
    for (NSString *n in [fm contentsOfDirectoryAtPath:mc error:nil]) {
        // (a small one only says that the program needs Mac OS X: Adobe CS2)
        NSString *f = [mc stringByAppendingPathComponent:n];
        if ([fm attributesOfItemAtPath:f error:nil].fileSize > 65536 && cfm(f)) return YES;
    }
    NSDictionary *i =
        [NSDictionary dictionaryWithContentsOfFile:[c stringByAppendingPathComponent:@"Info.plist"]]
            ?: [NSDictionary dictionaryWithContentsOfFile:[c stringByAppendingPathComponent:@"Info-macos.plist"]];
    NSString *x = i[@"BehistunOriginalExecutable"] ?: i[@"CFBundleExecutable"] ?: p.lastPathComponent.stringByDeletingPathExtension;
    return [x isKindOfClass:[NSString class]] &&
           cfm([[c stringByAppendingPathComponent:@"MacOS"] stringByAppendingPathComponent:x]);
}

static NSString *RLRoot(void) {
    NSString *r = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"BehistunRoot"];
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *cands =
        @[ r ?: @"", [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Behistun"], @"/Library/Behistun" ];
    for (NSString *c in cands)
        if (c.length && [fm isExecutableFileAtPath:[c stringByAppendingPathComponent:@"ppcx"]] &&
            [fm isExecutableFileAtPath:[c stringByAppendingPathComponent:@"behistun"]])
            return c;
    return nil;
}

// open an app (a launcher, or a patched app) as the Finder would
static void rlOpenApp(NSString *p) {
    [[NSWorkspace sharedWorkspace] openApplicationAtURL:[NSURL fileURLWithPath:p]
                                          configuration:[NSWorkspaceOpenConfiguration configuration]
                                      completionHandler:nil];
}

// a log in Console
static void rlOpenInConsole(NSString *p) {
    NSURL *c = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:@"com.apple.Console"];
    if (c)
        [[NSWorkspace sharedWorkspace] openURLs:@[ [NSURL fileURLWithPath:p] ]
                           withApplicationAtURL:c
                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                              completionHandler:nil];
    else
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:p]];
}

// ---- what kind of program is this? ----
static uint32_t rd32(const uint8_t *p, BOOL be) {
    return be ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3])
              : ((uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]);
}

// 64-bit Intel code runs on this Mac only with macOS's Rosetta 2 (an optional part of macOS, and gone
// from macOS 28)
static BOOL rlIntelRuns(void) {
    static int v = -1;
    if (v < 0)
        v = [[NSFileManager defaultManager] fileExistsAtPath:@"/Library/Apple/usr/libexec/oah/libRosettaRuntime"] ? 1
                                                                                                                  : 0;
    return v == 1;
}

// the PowerPC code in an executable: 1 = 32-bit, 2 = 64-bit, 3 = both, 0 = none (scripts/behistun, oah_archs)
static int exePPC(NSString *exe) {
    NSFileHandle *h = exe ? [NSFileHandle fileHandleForReadingAtPath:exe] : nil;
    NSData *d = [h readDataOfLength:4096];
    [h closeFile];
    if (d.length < 8) return 0;
    const uint8_t *b = d.bytes;
    int r = 0;
#define PPCBIT(cpu) ((cpu) == CPU_TYPE_POWERPC ? 1 : (cpu) == CPU_TYPE_POWERPC64 ? 2 : 0)
    if (rd32(b, YES) == FAT_MAGIC) {
        for (uint32_t i = 0, n = rd32(b + 4, YES); i < n && 8 + 20 * (i + 1) <= d.length; i++)
            r |= PPCBIT(rd32(b + 8 + 20 * i, YES));
        return r;
    }
    if (rd32(b, YES) == MH_MAGIC || rd32(b, YES) == MH_MAGIC_64) return PPCBIT(rd32(b + 4, YES));
    return 0;
}

// 1 = PowerPC only, 2 = CFM/PEF, 3 = Universal with no code this Mac runs natively (PowerPC and i386; or
// PowerPC and x86_64 without Rosetta 2), 0 = runs natively (arm64, or x86_64 with Rosetta 2), 5 = Universal,
// but macOS runs its x86_64 code with Rosetta 2, -1 = not a program / unreadable
static int exeKind(NSString *exe) {
    BOOL dir = NO;
    if (!exe || ![[NSFileManager defaultManager] fileExistsAtPath:exe isDirectory:&dir] || dir) return -1;
    NSFileHandle *h = [NSFileHandle fileHandleForReadingAtPath:exe];
    NSData *d = [h readDataOfLength:4096];
    [h closeFile];
    if (d.length < 8) return -1;
    const uint8_t *b = d.bytes;
    uint32_t m = rd32(b, YES);
    if (m == FAT_MAGIC) {
        uint32_t n = rd32(b + 4, YES), i;
        BOOL ppc = NO, i386 = NO, x64 = NO, arm = NO;
        for (i = 0; i < n && 8 + 20 * (i + 1) <= d.length; i++) {
            uint32_t cpu = rd32(b + 8 + 20 * i, YES);
            if (cpu == CPU_TYPE_POWERPC || cpu == CPU_TYPE_POWERPC64) ppc = YES;
            if (cpu == CPU_TYPE_X86) i386 = YES;
            if (cpu == CPU_TYPE_X86_64) x64 = YES;
            if (cpu == CPU_TYPE_ARM64) arm = YES;
        }
        if (arm) return 0; /* runs natively */
        if (x64 && rlIntelRuns()) return ppc ? 5 : 0;
        return ppc ? ((i386 || x64) ? 3 : 1) : ((i386 || x64) ? 0 : -1);
    }
    if (m == MH_MAGIC || m == MH_MAGIC_64) {  // big-endian header: PowerPC
        uint32_t cpu = rd32(b + 4, YES);
        return (cpu == CPU_TYPE_POWERPC || cpu == CPU_TYPE_POWERPC64) ? 1 : -1;
    }
    if (rd32(b, NO) == MH_MAGIC || rd32(b, NO) == MH_MAGIC_64) return 0;
    if (!memcmp(b, "Joy!peff", 8)) return 2;
    return -1;
}

// An .icns's old-style 32 x 32 icons (ICN#, icl4, icl8: Mac OS 9 colours, a 1-bit mask) can stand in for
// its 32-bit ones at list size. Pages '09's are a black square with the pen (its ICN# mask is the whole
// square). Where the file has a 128-pixel or larger image, only those are kept: they are scaled down.
static NSImage *rlModernIcon(NSImage *im) {
    if (!im) return nil;
    BOOL big = NO;
    for (NSImageRep *r in im.representations)
        if (r.pixelsWide >= 128) big = YES;
    if (!big) return im;
    NSImage *out = [[NSImage alloc] initWithSize:im.size];
    for (NSImageRep *r in im.representations)
        if (r.pixelsWide >= 128) [out addRepresentation:r];
    return out;
}

static BOOL bundleIsPatched(NSString *app) {
    NSFileManager *fm = [NSFileManager defaultManager];
    if ([fm fileExistsAtPath:[app stringByAppendingPathComponent:@"Contents/Resources/behistun-original-executable"]])
        return YES;
    if (![fm fileExistsAtPath:[app stringByAppendingPathComponent:@"Contents/Resources/behistun-original-Info.plist"]])
        return NO;
    // Carbon CFM app: still patched only while its plist names the launcher (an installer run over
    // it - AppleWorks 6.2.9's - rewrites Info-macos.plist; Patch then patches the new copy)
    NSDictionary *pl =
        [NSDictionary dictionaryWithContentsOfFile:[app stringByAppendingPathComponent:@"Contents/Info.plist"]]
            ?: [NSDictionary
                   dictionaryWithContentsOfFile:[app stringByAppendingPathComponent:@"Contents/Info-macos.plist"]];
    return [pl[@"CFBundleExecutable"] isEqual:@"behistun-launch"];
}

// launcher made by mkwrapper.sh: shared (/Applications/Behistun) or this user's; a Universal app's is "<name>
// (PowerPC).app"
static NSString *wrapperForU(NSString *p, BOOL universal) {
    NSString *n = p.lastPathComponent;
    if ([n.pathExtension.lowercaseString isEqualToString:@"app"]) n = n.stringByDeletingPathExtension;
    if (universal) n = [n stringByAppendingString:@" (PowerPC)"];
    n = [n stringByAppendingPathExtension:@"app"];
    NSString *shared = [@"/Applications/Behistun" stringByAppendingPathComponent:n];
    if ([[NSFileManager defaultManager] fileExistsAtPath:shared]) return shared;
    return
        [[NSHomeDirectory() stringByAppendingPathComponent:@"Applications/Behistun"] stringByAppendingPathComponent:n];
}

static NSString *wrapperFor(NSString *p) {
    return wrapperForU(p, NO);
}

static NSString *wrapperOf(RLItem *it) {
    return wrapperForU(it.path, it.universal);
}

// on unless turned off (File > List Universal Apps)
static BOOL rlShowUniversal(void) {
    id v = [[NSUserDefaults standardUserDefaults] objectForKey:@"RLShowUniversal"];
    return v ? [v boolValue] : YES;
}

static NSString *universalStatus(NSString *p) {
    return [[NSFileManager defaultManager] fileExistsAtPath:wrapperForU(p, YES)]
               ? @"Universal, not patched - its PowerPC launcher is in Applications/Behistun"
               : @"Universal, not patched";
}

// Fast check for a Mac OS Classic/Carbon application file (HFS Finder type APPL, via FinderInfo xattr).
static BOOL isClassicAPPL(NSString *p) {
    uint8_t fi[32];
    return getxattr(p.fileSystemRepresentation, "com.apple.FinderInfo", fi, sizeof fi, 0, XATTR_NOFOLLOW) >= 4 &&
           !memcmp(fi, "APPL", 4);
}

// The resource with this type and id in a resource fork, or the first of the type if anyFirst. nil if there is none
// or the fork is damaged.
static NSData *rsrcGet(NSData *rf, const char *type4, int32_t wantId, BOOL anyFirst) {
    if (rf.length < 32) return nil;
    const uint8_t *b = rf.bytes;
    NSUInteger len = rf.length;
    uint32_t dataoff = rd32(b, YES), mapoff = rd32(b + 4, YES), maplen = rd32(b + 12, YES);
    if ((uint64_t)mapoff + maplen > len || maplen < 30) return nil;
    const uint8_t *m = b + mapoff;
    uint16_t tl = (uint16_t)(m[24] << 8 | m[25]);
    if ((uint32_t)tl + 2 > maplen) return nil;
    int ntypes = (m[tl] << 8 | m[tl + 1]) + 1;
    NSData *first = nil;
    for (int i = 0; i < ntypes; i++) {
        const uint8_t *t = m + tl + 2 + i * 8;
        if ((uint32_t)(t - m) + 8 > maplen) break;
        if (memcmp(t, type4, 4)) continue;
        int n = (t[4] << 8 | t[5]) + 1;
        uint16_t ref = (uint16_t)(t[6] << 8 | t[7]);
        for (int k = 0; k < n; k++) {
            const uint8_t *r = m + tl + ref + k * 12;
            if ((uint32_t)(r - m) + 12 > maplen) break;
            int16_t rid = (int16_t)(r[0] << 8 | r[1]);
            uint32_t off = ((uint32_t)r[5] << 16 | (uint32_t)r[6] << 8 | r[7]) + dataoff;
            if ((uint64_t)off + 4 > len) continue;
            uint32_t sz = rd32(b + off, YES);
            if ((uint64_t)off + 4 + sz > len) continue;
            NSData *d = [rf subdataWithRange:NSMakeRange(off + 4, sz)];
            if (rid == wantId) return d;
            if (anyFirst && !first) first = d;
        }
    }
    return first;
}

// The id of a classic application's own icon: its BNDL says which icon goes with the type APPL. 128, the usual one,
// if that can't be told.
static int16_t rsrcAppIconID(NSData *rf) {
    NSData *bndl = rsrcGet(rf, "BNDL", 0, YES);
    if (!bndl || bndl.length < 8) return 128;
    const uint8_t *b = rf.bytes;
    NSUInteger len = rf.length;
    uint32_t dataoff = rd32(b, YES), mapoff = rd32(b + 4, YES), maplen = rd32(b + 12, YES);
    const uint8_t *m = b + mapoff;
    uint16_t tl = (uint16_t)(m[24] << 8 | m[25]);
    int ntypes = (m[tl] << 8 | m[tl + 1]) + 1;
    int32_t local = -1;
    for (int i = 0; i < ntypes && local < 0; i++) {
        const uint8_t *t = m + tl + 2 + i * 8;
        if ((uint32_t)(t - m) + 8 > maplen || memcmp(t, "FREF", 4)) continue;
        int n = (t[4] << 8 | t[5]) + 1;
        uint16_t ref = (uint16_t)(t[6] << 8 | t[7]);
        for (int k = 0; k < n && local < 0; k++) {
            const uint8_t *r = m + tl + ref + k * 12;
            if ((uint32_t)(r - m) + 12 > maplen) break;
            uint32_t off = ((uint32_t)r[5] << 16 | (uint32_t)r[6] << 8 | r[7]) + dataoff;
            if ((uint64_t)off + 10 > len) continue;
            uint32_t sz = rd32(b + off, YES);
            if (sz < 6 || (uint64_t)off + 4 + sz > len) continue;
            const uint8_t *f = b + off + 4;
            if (!memcmp(f, "APPL", 4) || !memcmp(f, "APPD", 4) || !memcmp(f, "APPC", 4))
                local = (int16_t)(f[4] << 8 | f[5]);
        }
    }
    if (local < 0) return 128;
    const uint8_t *p = bndl.bytes, *end = p + bndl.length;
    int nt = (int16_t)(p[6] << 8 | p[7]) + 1;
    p += 8;
    for (int t = 0; t < nt && p + 6 <= end; t++) {
        BOOL isICN = !memcmp(p, "ICN#", 4);
        int cnt = (int16_t)(p[4] << 8 | p[5]) + 1;
        p += 6;
        for (int k = 0; k < cnt && p + 4 <= end; k++, p += 4)
            if (isICN && (int16_t)(p[0] << 8 | p[1]) == local) return (int16_t)(p[2] << 8 | p[3]);
    }
    return 128;
}

static NSData *icnsPart(NSData *fam, const char *want4) {
    if (!fam || fam.length < 16) return nil;
    const uint8_t *p = fam.bytes;
    NSUInteger len = fam.length;
    for (NSUInteger i = 8; i + 8 <= len;) {
        uint32_t n = rd32(p + i + 4, YES);
        if (n < 8 || i + n > len) break;
        if (!memcmp(p + i, want4, 4)) return [fam subdataWithRange:NSMakeRange(i + 8, n - 8)];
        i += n;
    }
    return nil;
}

static void macPal8(uint8_t idx, uint8_t *rgb) {
    static const uint8_t ramp[10] = {238, 221, 187, 170, 136, 119, 85, 68, 34, 17};
    if (idx == 0) {
        rgb[0] = rgb[1] = rgb[2] = 255;
        return;
    }
    if (idx == 255) {
        rgb[0] = rgb[1] = rgb[2] = 0;
        return;
    }
    if (idx < 215) {
        rgb[0] = (uint8_t)(255 - idx / 36 * 51);
        rgb[1] = (uint8_t)(255 - idx / 6 % 6 * 51);
        rgb[2] = (uint8_t)(255 - idx % 6 * 51);
        return;
    }
    int k = (idx - 215) / 10;
    uint8_t v = ramp[(idx - 215) % 10];
    rgb[0] = (k == 0 || k == 3) ? v : 0;
    rgb[1] = (k == 1 || k == 3) ? v : 0;
    rgb[2] = (k >= 2) ? v : 0;
}

// A 32 x 32 image of classic icon resources: ICN# for the mask, and the colors of icl8 or icl4 if there are any.
static NSImage *classicBitmapIcon(NSData *mono, NSData *col8, NSData *col4) {
    static const uint8_t pal4[16] = {0, 5, 11, 35, 211, 180, 210, 174, 185, 200, 144, 170, 247, 250, 253, 255};
    if (!mono || mono.length < 256) return nil;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                    pixelsWide:32
                                                                    pixelsHigh:32
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSCalibratedRGBColorSpace
                                                                   bytesPerRow:128
                                                                  bitsPerPixel:32];
    const uint8_t *mb = mono.bytes, *c8 = (col8 && col8.length >= 1024) ? col8.bytes : NULL,
                  *c4 = (col4 && col4.length >= 512) ? col4.bytes : NULL;
    uint8_t *dst = rep.bitmapData;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            uint8_t *px = dst + (y * 32 + x) * 4;
            if (!((mb[128 + y * 4 + (x >> 3)] >> (7 - (x & 7))) & 1)) {
                px[0] = px[1] = px[2] = px[3] = 0;
                continue;
            }
            if (c8)
                macPal8(c8[y * 32 + x], px);
            else if (c4)
                macPal8(pal4[(c4[y * 16 + (x >> 1)] >> (x & 1 ? 0 : 4)) & 15], px);
            else {
                uint8_t v = ((mb[y * 4 + (x >> 3)] >> (7 - (x & 7))) & 1) ? 0 : 255;
                px[0] = px[1] = px[2] = v;
            }
            px[3] = 255;
        }
    NSImage *img = [[NSImage alloc] initWithSize:NSMakeSize(32, 32)];
    [img addRepresentation:rep];
    return img;
}

// A single-file Carbon or Classic Mac OS app's own icon from its resource fork:
// modern 'icns' (-16455, BNDL/FREF id, or first), or Classic Mac OS 9 'ICN#' + 'icl8'/'icl4'.
static NSImage *rsrcIcon(NSString *p) {
    NSData *rf = [NSData dataWithContentsOfFile:[p stringByAppendingPathComponent:@"..namedfork/rsrc"]];
    if (rf.length < 32) return nil;
    int16_t rid = rsrcAppIconID(rf);
    NSData *fam = rsrcGet(rf, "icns", -16455, NO) ?: rsrcGet(rf, "icns", rid, NO) ?: rsrcGet(rf, "icns", 0, YES);
    if (fam && (icnsPart(fam, "il32") || icnsPart(fam, "ih32") || icnsPart(fam, "it32") || icnsPart(fam, "ic07") ||
                   icnsPart(fam, "ic08") || icnsPart(fam, "ic09") || icnsPart(fam, "ic10"))) {
        NSImage *im = rlModernIcon([[NSImage alloc] initWithData:fam]);
        if (im.representations.count) return im;
    }
    NSData *mono = rsrcGet(rf, "ICN#", rid, NO), *col8 = rsrcGet(rf, "icl8", rid, NO),
           *col4 = rsrcGet(rf, "icl4", rid, NO);
    if (!mono && fam) {
        mono = icnsPart(fam, "ICN#");
        col8 = icnsPart(fam, "icl8");
        col4 = icnsPart(fam, "icl4");
    }
    if (!mono) {
        mono = rsrcGet(rf, "ICN#", 0, YES);
        col8 = rsrcGet(rf, "icl8", 0, YES);
        col4 = rsrcGet(rf, "icl4", 0, YES);
    }
    NSImage *cls = classicBitmapIcon(mono, col8, col4);
    if (cls) return cls;
    if (fam) {
        NSImage *im = rlModernIcon([[NSImage alloc] initWithData:fam]);
        if (im.representations.count) return im;
    }
    return nil;
}

static BOOL isFlatCarbonApp(NSString *p) {  // Office 2004 style: one PEF file of type APPL
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:p error:nil];
    if (![a.fileType isEqualToString:NSFileTypeRegular]) return NO;
    return a.fileHFSTypeCode == 'APPL' || a.fileHFSTypeCode == 'APPC' || a.fileHFSTypeCode == 0;
}

static NSComparisonResult (^rlOrder)(RLItem *, RLItem *) = ^NSComparisonResult(RLItem *a, RLItem *b) {
  BOOL va = [a.path hasPrefix:@"/Volumes/"], vb = [b.path hasPrefix:@"/Volumes/"];  // installer discs last
  if (va != vb) return va ? NSOrderedDescending : NSOrderedAscending;
  return [a.name localizedCaseInsensitiveCompare:b.name];
};

// allowUniversal: list a Universal app too (File > List Universal Apps, added by hand, or Xcode's)
static RLItem *itemForPathU(NSString *p, BOOL allowUniversal) {
    NSString *ext = p.pathExtension.lowercaseString;
    BOOL own = [p hasPrefix:@"/Library/Behistun/"];  // Xcode and the apps that come with it
    RLItem *it = [RLItem new];
    it.path = p;
    it.name = [[NSFileManager defaultManager] displayNameAtPath:p];
    it.icon = [[NSWorkspace sharedWorkspace] iconForFile:p];
    it.icon.size = NSMakeSize(32, 32);
    if ([ext isEqualToString:@"pkg"] || [ext isEqualToString:@"mpkg"]) {
        it.kind = RLKindPackage;
        it.status = @"Installer package";
        return it;
    }
    if ([ext isEqualToString:@"saver"]) {
        NSString *exe = [NSBundle bundleWithPath:p].executablePath;
        if (exe && exeKind(exe) != 1 && exeKind(exe) != 3 && exeKind(exe) != 5) return nil;  // native saver: nothing to do
        it.kind = RLKindSaver;
        it.status = @"PowerPC screen saver";
        return it;
    }
    if ([ext isEqualToString:@"app"]) {
        NSDictionary *info =
            [NSDictionary dictionaryWithContentsOfFile:[p stringByAppendingPathComponent:@"Contents/Info.plist"]]
                ?: [NSDictionary
                       dictionaryWithContentsOfFile:[p stringByAppendingPathComponent:@"Contents/Info-macos.plist"]];
        for (NSString *k in @[ @"LSBackgroundOnly", @"LSUIElement", @"NSUIElement", @"NSBGOnly" ])
            // helpers, daemons (but Xcode's Accessibility Inspector only has no menus)
            if (!(own && [k hasSuffix:@"UIElement"]) && [info[k] respondsToSelector:@selector(boolValue)] && [info[k] boolValue]) return nil;
        // our own (the pane host)
        if ([info[@"CFBundleIdentifier"] isKindOfClass:[NSString class]] &&
            [info[@"CFBundleIdentifier"] hasPrefix:@"io.github.behistun."])
            return nil;
        // the app's own icon: Finder's would carry the "not supported" badge PowerPC apps get on macOS 10.15 and later
        it.icon = [[NSWorkspace sharedWorkspace] iconForFileType:@"com.apple.application-bundle"];
        it.icon.size = NSMakeSize(32, 32);
        NSString *ic = info[@"CFBundleIconFile"];
        if ([ic isKindOfClass:[NSString class]] && ic.length) {
            NSString *f = [[p stringByAppendingPathComponent:@"Contents/Resources"] stringByAppendingPathComponent:ic];
            if (!f.pathExtension.length) f = [f stringByAppendingPathExtension:@"icns"];
            NSImage *im = rlModernIcon([[NSImage alloc] initWithContentsOfFile:f]);
            if (im) {
                im.size = NSMakeSize(32, 32);
                it.icon = im;
            }
        }
        if (bundleIsPatched(p)) {
            it.kind = RLKindMachO;
            it.patched = YES;
            // a Universal app patched in place: its original executable (kept for Unpatch) has an Intel part
            NSString *orig = [p stringByAppendingPathComponent:@"Contents/Resources/behistun-original-executable"];
            it.wasUniversal = [[NSFileManager defaultManager] fileExistsAtPath:orig] && (exeKind(orig) == 3 || exeKind(orig) == 5);
            it.status = it.wasUniversal ? @"Universal, patched" : @"Patched";
            return it;
        }
        NSString *exe = [NSBundle bundleWithPath:p].executablePath;
        if (!exe)  // CFM apps often lack CFBundleExecutable
            exe = [[p stringByAppendingPathComponent:@"Contents/MacOS"]
                stringByAppendingPathComponent:[[p lastPathComponent] stringByDeletingPathExtension]];
        int r = exeKind(exe);
        if (r == 1) {
            it.kind = RLKindMachO;
            it.status = @"PowerPC";
            return it;
        }
        if (r == 2) {
            it.kind = RLKindCFM;
            it.status = @"PowerPC (Carbon CFM)";
            return it;
        }
        if ((r == 3 || r == 5) && allowUniversal) {
            it.kind = RLKindMachO;
            it.universal = YES;
            it.macRuns = r == 5;
            // has a PowerPC launcher
            it.patched = [[NSFileManager defaultManager] fileExistsAtPath:wrapperForU(p, YES)];
            it.status = universalStatus(p);
            return it;
        }
        return nil;
    }
    int r = exeKind(p);
    if (r < 0 && isFlatCarbonApp(p)) {
        // the code fragment placed after other data (VISE installers: the data fork starts with the
        // "SVCT" archive, the PEF container further in, found through the 'cfrg' resource) -
        // AppleWorks 6's "US and Canadian Installer"
        NSData *rf = [NSData dataWithContentsOfFile:[p stringByAppendingPathComponent:@"..namedfork/rsrc"]];
        if (rf.length > 32) {
            const unsigned char *b = rf.bytes;
            uint32_t mapoff = rd32(b + 4, YES), maplen = rd32(b + 12, YES);
            if ((uint64_t)mapoff + maplen <= rf.length && maplen > 30 &&
                [[rf subdataWithRange:NSMakeRange(mapoff, maplen)]
                    rangeOfData:[@"cfrg" dataUsingEncoding:NSASCIIStringEncoding]
                        options:0
                          range:NSMakeRange(0, maplen)]
                        .location != NSNotFound)
                r = 2;
        }
    }
    BOOL m68k = r < 0 && isClassicAPPL(p);  // no PowerPC code: Classic's (68K)
    if (m68k || (r == 2 && isFlatCarbonApp(p))) {
        it.kind = RLKindCFM;
        it.flat = YES;
        it.classic = m68k || !rlRunsInBoth(p);
        {
            NSImage *own = rsrcIcon(p);
            if (!own && it.classic)
                own = [[NSWorkspace sharedWorkspace] iconForFileType:NSFileTypeForHFSTypeCode('APPL')];
            if (own) {
                own.size = NSMakeSize(32, 32);
                it.icon = own;
            }
        }
        if ([[NSFileManager defaultManager] fileExistsAtPath:wrapperFor(p)]) {
            it.patched = YES;
            it.status = @"Launcher in ~/Applications/Behistun";
            NSImage *im = [[NSWorkspace sharedWorkspace] iconForFile:wrapperFor(p)];  // carries the app's own icon
            if (im) {
                im.size = NSMakeSize(32, 32);
                it.icon = im;
            }
        } else
            it.status = m68k ? @"Mac OS 9 (68K)"
                             : (it.classic ? @"Classic Mac OS (PowerPC)" : @"PowerPC (Classic Carbon, single file)");
        return it;
    }
    if (r == 1 || r == 2) {
        it.kind = RLKindTool;
        it.status = @"PowerPC command-line tool";
        return it;
    }
    return nil;
}

static RLItem *itemForPath(NSString *p) {
    return itemForPathU(p, rlShowUniversal());
}

// The subsystems that can run an app or a tool, the one that does by default first (scripts/behistun decides the same
// way)
typedef NS_ENUM(NSInteger, RLSub) { RLSubMacOSX, RLSubLeopard, RLSubClassic };
static NSString *const kSubNames[] = {kSubsystemMacOSX, kSubsystemLeopard, kSubsystemClassic};
static NSString *const kSubMenu[] = {@"Mac OS X 10.6 (32-bit PowerPC)", @"Mac OS X 10.5 (64-bit PowerPC)", @"Classic"};

static BOOL rlHaveSub(RLSub s) {
    return s == RLSubMacOSX ? RLHaveMacOSX() : s == RLSubLeopard ? RLHaveLeopard() : RLHaveClassic();
}

// (exePPC of an app or a tool: 1 32-bit, 2 64-bit, 3 both)
static int rlPPC(RLItem *it) {
    if (it.kind == RLKindCFM) return 1;
    NSString *exe = it.path;
    if ([exe.pathExtension.lowercaseString isEqualToString:@"app"]) {
        // a patched app
        NSString *orig = [exe stringByAppendingPathComponent:@"Contents/Resources/behistun-original-executable"];
        exe = [[NSFileManager defaultManager] fileExistsAtPath:orig] ? orig
                                                                     : [NSBundle bundleWithPath:it.path].executablePath;
    }
    return exePPC(exe) ?: 1;
}

static BOOL rlPrefers32(NSString *path) {
    for (NSString *a in
        [[NSDictionary dictionaryWithContentsOfFile:[path stringByAppendingPathComponent:@"Contents/Info.plist"]]
            objectForKey:@"LSArchitecturePriority"])
        if ([a isEqual:@"ppc"] || [a isEqual:@"ppc64"]) return [a isEqual:@"ppc"];
    return NO;
}

static NSArray<NSNumber *> *rlSubsFor(RLItem *it) {
    // (packages and screen savers: with either)
    if (!rlHasSettings(it)) return @[ @(RLSubMacOSX), @(RLSubLeopard) ];
    if (it.classic) return @[ @(RLSubClassic) ];
    int ppc = rlPPC(it);
    // the first one is where it opens by default: 64-bit code in Leopard's, unless its bundle puts the 32-bit code
    // first (scripts/behistun)
    NSMutableArray *a = [NSMutableArray array];
    if (ppc & 1) [a addObject:@(RLSubMacOSX)];
    [a insertObject:@(RLSubLeopard) atIndex:(ppc & 2) && !rlPrefers32(it.path) ? 0 : a.count];
    if (rlRunsInBoth(it.path)) [a addObject:@(RLSubClassic)];
    return a;
}

static NSArray<NSNumber *> *rlSubsInstalled(RLItem *it) {
    return [rlSubsFor(it) filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSNumber *n,
                                                          NSDictionary *b) { return rlHaveSub(n.integerValue); }]];
}

// An environment that opens a program in this subsystem, whatever its settings (App Settings) say.
static NSDictionary *rlSubEnv(RLSub s) {
    return
        @{@"OAH_USE_CLASSIC" : s == RLSubClassic ? @"1" : @"0", @"OAH_USE_LEOPARD" : s == RLSubLeopard ? @"1" : @"0"};
}

// ---- running things without Terminal ----
static pid_t spawnLogged(NSArray<NSString *> *argv, NSString *log, NSDictionary *extraEnv) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    [[NSFileManager defaultManager] createDirectoryAtPath:[log stringByDeletingLastPathComponent]
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log.fileSystemRepresentation, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    NSMutableDictionary *env = [[[NSProcessInfo processInfo] environment] mutableCopy];
    [env addEntriesFromDictionary:extraEnv ?: @{}];
    NSUInteger n = argv.count, i;
    char **av = calloc(n + 1, sizeof *av), **ev = calloc(env.count + 1, sizeof *ev);
    for (i = 0; i < n; i++) av[i] = strdup(argv[i].fileSystemRepresentation);
    i = 0;
    for (NSString *k in env) ev[i++] = strdup([[NSString stringWithFormat:@"%@=%@", k, env[k]] UTF8String]);
    pid_t pid = 0;
    int e = posix_spawn(&pid, av[0], &fa, &at, av, ev);
    for (i = 0; av[i]; i++) free(av[i]);
    for (i = 0; ev[i]; i++) free(ev[i]);
    free(av);
    free(ev);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    return e ? -1 : pid;
}

/* the Python 2 for Behistun's tools: ROOT/rpython (/usr/bin/python where macOS has it, else Snow
   Leopard's PowerPC Python 2.6 under ppcx - macOS 12.3 and later have no /usr/bin/python) */
static NSString *RLPython(NSString *root) {
    NSString *rp = [root stringByAppendingPathComponent:@"rpython"];
    if (root && [[NSFileManager defaultManager] isExecutableFileAtPath:rp]) return rp;
    return @"/usr/bin/python";
}

static NSString *runCaptureEnv(NSArray<NSString *> *argv, NSDictionary *extraEnv, int *status) {
    NSTask *t = [NSTask new];
    t.launchPath = argv[0];
    t.arguments = [argv subarrayWithRange:NSMakeRange(1, argv.count - 1)];
    if (extraEnv.count) {
        NSMutableDictionary *env = [[[NSProcessInfo processInfo] environment] mutableCopy];
        [env addEntriesFromDictionary:extraEnv];
        t.environment = env;
    }
    NSPipe *p = [NSPipe pipe];
    t.standardOutput = p;
    t.standardError = p;
    [t launch];
    NSData *d = [p.fileHandleForReading readDataToEndOfFile];
    [t waitUntilExit];
    if (status) *status = t.terminationStatus;
    return [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] ?: @"";
}

static NSString *runCapture(NSArray<NSString *> *argv, int *status) {
    return runCaptureEnv(argv, nil, status);
}

// ---- Preference panes (formerly Behistun Preference Pane Viewer) ----
// The list of installed PowerPC panes. A pane opens in its own process: the PowerPC host
// (ROOT/prefpanes/Behistun Preference Pane Host.app, run with behistun) loads it and shows its window
// under the preference pane icon. No pane code is loaded into the Launcher.
@interface RLPanes : NSObject <NSTableViewDataSource, NSTableViewDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTableView *table;
@property(strong) NSTextField *status;
@property(strong) NSButton *openButton;
@property(strong) NSMutableArray<NSString *> *paths;
@property(copy) NSString * (^root)(void);
@end
@implementation RLPanes

static BOOL rlPaneIsPowerPC(NSString *path) {
    return [[[NSBundle bundleWithPath:path] executableArchitectures] containsObject:@(CPU_TYPE_POWERPC)];
}

- (void)refresh:(id)sender {
    if (!self.paths) self.paths = [NSMutableArray array];
    [self.paths removeAllObjects];
    for (NSString *dir in @[
             [NSHomeDirectory() stringByAppendingPathComponent:@"Library/PreferencePanes"], @"/Library/PreferencePanes",
             @"/Network/Library/PreferencePanes",
             [NSHomeDirectory()
                 stringByAppendingPathComponent:@"Library/Application Support/Behistun Subsystem for Classic"]
         ])  // Tiger's Classic pane
        for (NSString *e in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:NULL]) {
            NSString *p = [dir stringByAppendingPathComponent:e];
            if ([e.pathExtension caseInsensitiveCompare:@"prefPane"] == NSOrderedSame && rlPaneIsPowerPC(p))
                [self.paths addObject:p];
        }
    [self.paths sortUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
    [self.table reloadData];
    if (self.paths.count) [self.table selectRowIndexes:[NSIndexSet indexSetWithIndex:0] byExtendingSelection:NO];
    self.openButton.enabled = self.paths.count > 0;
    self.status.stringValue =
        [NSString stringWithFormat:@"%lu PowerPC preference pane%@ found. Use Other… to choose one elsewhere.",
            (unsigned long)self.paths.count, self.paths.count == 1 ? @"" : @"s"];
}

// Opens the window with the list of installed PowerPC preference panes.
- (void)show {
    if (!self.window) {
        NSWindow *w = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(0, 0, 720, 370)
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        w.title = @"Preference Panes";
        w.releasedWhenClosed = NO;
        NSView *cv = w.contentView;
        NSTextField *h = [NSTextField labelWithString:@"Installed PowerPC Preference Panes"];
        h.font = [NSFont boldSystemFontOfSize:18];
        h.frame = NSMakeRect(22, 320, 670, 28);
        [cv addSubview:h];
        NSScrollView *sc = [[NSScrollView alloc] initWithFrame:NSMakeRect(22, 94, 676, 212)];
        sc.hasVerticalScroller = YES;
        sc.borderType = NSBezelBorder;
        NSTableView *t = [[NSTableView alloc] initWithFrame:sc.bounds];
        NSTableColumn *n = [[NSTableColumn alloc] initWithIdentifier:@"name"];
        n.title = @"Preference Pane";
        n.width = 230;
        [t addTableColumn:n];
        NSTableColumn *l = [[NSTableColumn alloc] initWithIdentifier:@"path"];
        l.title = @"Location";
        l.width = 420;
        [t addTableColumn:l];
        t.dataSource = self;
        t.delegate = self;
        t.target = self;
        t.doubleAction = @selector(openSelected:);
        sc.documentView = t;
        [cv addSubview:sc];
        self.table = t;
        self.status = [NSTextField labelWithString:@""];
        self.status.frame = NSMakeRect(22, 65, 676, 20);
        [cv addSubview:self.status];
        NSArray *titles = @[ @"Refresh", @"Other…", @"Open Pane" ];
        SEL acts[] = {@selector(refresh:), @selector(browse:), @selector(openSelected:)};
        /* (12 points between Other… and Open Pane, as in the HIG) */
        CGFloat xs[] = {22, 450, 580};
        for (int i = 0; i < 3; i++) {
            NSButton *b = [NSButton buttonWithTitle:titles[i] target:self action:acts[i]];
            b.frame = NSMakeRect(xs[i], 20, 118, 32);
            [cv addSubview:b];
            if (i == 2) {
                self.openButton = b;
                b.keyEquivalent = @"\r";
            }
        }
        self.window = w;
        [w center];
    }
    [self refresh:nil];
    [self.window makeKeyAndOrderFront:nil];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)v {
    return self.paths.count;
}

- (id)tableView:(NSTableView *)v objectValueForTableColumn:(NSTableColumn *)c row:(NSInteger)row {
    NSString *p = self.paths[row];
    if ([c.identifier isEqualToString:@"path"]) return p;
    NSString *name = [[NSBundle bundleWithPath:p] objectForInfoDictionaryKey:@"CFBundleName"];
    return name ?: p.lastPathComponent.stringByDeletingPathExtension;
}

- (void)tableViewSelectionDidChange:(NSNotification *)n {
    self.openButton.enabled = self.table.selectedRow >= 0;
}

- (void)openSelected:(id)sender {
    NSInteger r = self.table.selectedRow;
    if (r >= 0 && r < (NSInteger)self.paths.count) [self launchPane:self.paths[r]];
}

- (void)browse:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.message = @"Choose a PowerPC preference pane";
    op.allowedFileTypes = @[ @"prefPane" ];
    op.allowsMultipleSelection = NO;
    op.canChooseDirectories = NO;
    op.treatsFilePackagesAsDirectories = NO;
    [op beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse r) {
                 if (r == NSModalResponseOK) [self launchPane:op.URL.path];
               }];
}

- (void)showError:(NSString *)m {
    NSAlert *a = [NSAlert new];
    a.messageText = @"Cannot Open Preference Pane";
    a.informativeText = m;
    [a runModal];
}

// Opens a PowerPC preference pane in Behistun's pane host. Tiger's Classic pane runs on Tiger's files, all others
// on the subsystem for Mac OS X.
- (void)launchPane:(NSString *)path {
    path = path.stringByStandardizingPath.stringByResolvingSymlinksInPath;
    if ([path.pathExtension caseInsensitiveCompare:@"prefPane"] != NSOrderedSame || !rlPaneIsPowerPC(path)) {
        [self showError:@"Choose a .prefPane bundle containing PowerPC code. Intel panes open in System Settings."];
        return;
    }
    NSString *root = self.root ? self.root() : nil;
    if (!root) root = @"/Library/Behistun";
    NSString *launcher = [root stringByAppendingPathComponent:@"behistun"];
    NSString *host = [root stringByAppendingPathComponent:@"prefpanes/Behistun Preference Pane Host.app"];
    NSFileManager *fm = [NSFileManager defaultManager];
    if (![fm isExecutableFileAtPath:launcher] || ![fm fileExistsAtPath:host]) {
        [self showError:
                @"The Behistun runtime or its preference pane host is missing. Install or update Behistun first."];
        return;
    }
    NSString *logs = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/Behistun/PreferencePanes"];
    [fm createDirectoryAtPath:logs withIntermediateDirectories:YES attributes:nil error:NULL];
    NSString *log = [logs stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%@.log",
                                                             path.lastPathComponent.stringByDeletingPathExtension,
                                                             [NSProcessInfo processInfo].globallyUniqueString]];
    [fm createFileAtPath:log contents:nil attributes:nil];
    NSFileHandle *out = [NSFileHandle fileHandleForWritingAtPath:log];
    if (!out) {
        [self showError:@"Cannot create the preference pane log in ~/Library/Logs/Behistun."];
        return;
    }
    // Tiger's Classic pane runs on the Tiger it came from; the others need the subsystem for Mac OS X
    NSString *tiger = [root stringByAppendingPathComponent:@"Classic"];
    BOOL classic = [path.stringByDeletingLastPathComponent.lastPathComponent isEqualToString:kSubsystemClassic] &&
                   [fm fileExistsAtPath:[tiger stringByAppendingPathComponent:@"System"]];
    if (!classic && !RLHaveMacOSX() && !RLHaveLeopard()) {
        [out closeFile];
        [self showError:@"This is a pane for Mac OS X. It needs " kSubsystemMacOSX
                         ", which is not installed. To install it, choose Behistun Setup from the File menu."];
        return;
    }
    NSTask *t = [NSTask new];
    t.launchPath = launcher;
    t.arguments = @[ host, path ];
    NSMutableDictionary *env = [[NSProcessInfo processInfo].environment mutableCopy];
    env[@"BEHISTUN_PREFPANE_ROOT"] = root;
    // panes with background workers: no concurrent commpage rewriting
    if (!env[@"OAH_NO_CPPATCH"]) env[@"OAH_NO_CPPATCH"] = @"1";
    if (classic) {
        // first mount the Mac OS 9 disk images: the pane lists the System Folders on mounted disks
        t.launchPath = @"/bin/sh";
        t.arguments = @[
            @"-c", @"sh \"$0\" disks; exec \"$@\"",
            [root stringByAppendingPathComponent:@"native/" kSubsystemClassic @".app/Contents/Resources/classic-setup"],
            [root stringByAppendingPathComponent:@"ppcx"], [NSBundle bundleWithPath:host].executablePath, path
        ];
        env[@"PPCX_ROOT"] = tiger;
        env[@"OAH_GTB"] = @"1";
    }
    t.environment = env;
    t.standardOutput = out;
    t.standardError = out;
    t.standardInput = [NSFileHandle fileHandleWithNullDevice];
    @try {
        [t launch];
        self.status.stringValue = [NSString stringWithFormat:@"Opening %@…", path.lastPathComponent];
    } @catch (NSException *e) { [self showError:e.reason]; }
    [out closeFile];
}

@end

// ---- Behistun Installation: a package's install as it runs (instead of its log in Console) ----
// Follows the item's log as it grows: mpkg_install.py's "==> (i/n) name" per package and the installer
// shim's -verboseR lines (installer:PHASE / STATUS / %percent) drive the title, the status line and the bar;
// the whole output shows below. When the install ends the window says so (and how), the Dock icon
// bounces once and a sound plays. Show Log on a package item opens one for its last run.
@interface RLInstallWindow : NSObject <NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTextField *titleLabel, *statusLabel;
@property(strong) NSProgressIndicator *bar;
@property(strong) NSTextView *text;
@property(strong) NSButton *closeButton, *finderButton;
@property(strong) NSImageView *badge;
@property(copy) NSString *logPath, *name;
@property(strong) NSTimer *timer;
@property unsigned long long offset;
@property(strong) NSMutableString *partial;
@property NSInteger pkgIndex, pkgCount;
@property double pct;
@property BOOL running, sawSuccess, sawFailure, sawCancel, cancelling;
@property pid_t childPid;
@property(copy) NSString *cancelFile;
@property(copy) void (^onClose)(RLInstallWindow *);
@property(copy) void (^onCancel)(RLInstallWindow *);
@end
@implementation RLInstallWindow

// The Installation window: progress and log of one installation. running: follow the log as it grows; otherwise it
// shows how the last one ended.
- (instancetype)initWithName:(NSString *)name log:(NSString *)log icon:(NSImage *)icon running:(BOOL)running {
    if (!(self = [super init])) return nil;
    self.name = name;
    self.logPath = log;
    self.partial = [NSMutableString string];
    self.running = running;
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 620, 440)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    w.title = @"Behistun Installation";
    w.subtitle = name;
    w.releasedWhenClosed = NO;
    w.delegate = self;
    w.minSize = NSMakeSize(460, 300);
    self.window = w;
    NSImageView *iv = [NSImageView imageViewWithImage:icon ?: [NSImage imageNamed:NSImageNameApplicationIcon]];
    iv.imageScaling = NSImageScaleProportionallyUpOrDown;
    [iv.widthAnchor constraintEqualToConstant:48].active = YES;
    [iv.heightAnchor constraintEqualToConstant:48].active = YES;
    self.badge = iv;
    self.titleLabel =
        [NSTextField labelWithString:running ? [NSString stringWithFormat:@"Installing %@…", name] : name];
    self.titleLabel.font = [NSFont boldSystemFontOfSize:15];
    self.titleLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.statusLabel = [NSTextField
        labelWithString:running ? @"Waiting for password to be entered…" : @"The last installation's log."];
    self.statusLabel.textColor = NSColor.secondaryLabelColor;
    self.statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    NSStackView *labels = [NSStackView stackViewWithViews:@[ self.titleLabel, self.statusLabel ]];
    labels.orientation = NSUserInterfaceLayoutOrientationVertical;
    labels.alignment = NSLayoutAttributeLeading;
    labels.spacing = 4;
    [labels setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *head = [NSStackView stackViewWithViews:@[ iv, labels ]];
    head.alignment = NSLayoutAttributeCenterY;
    head.spacing = 12;
    self.bar = [NSProgressIndicator new];
    self.bar.style = NSProgressIndicatorStyleBar;
    self.bar.minValue = 0;
    self.bar.maxValue = 100;
    self.bar.indeterminate = YES;
    self.bar.hidden = !running;
    if (running) [self.bar startAnimation:nil];
    NSScrollView *sv = [NSTextView scrollableTextView];
    self.text = sv.documentView;
    self.text.editable = NO;
    self.text.richText = NO;
    self.text.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    self.text.textContainerInset = NSMakeSize(4, 4);
    sv.borderType = NSBezelBorder;
    self.finderButton = [NSButton buttonWithTitle:@"Show Log in Finder" target:self action:@selector(showInFinder:)];
    self.closeButton = [NSButton buttonWithTitle:running ? @"Cancel" : @"Close" target:self action:@selector(closeIt:)];
    self.closeButton.keyEquivalent = running ? @"" : @"\r";
    NSView *spring = [NSView new];
    [spring setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *buttons = [NSStackView stackViewWithViews:@[ self.finderButton, spring, self.closeButton ]];
    NSStackView *all = [NSStackView stackViewWithViews:@[ head, self.bar, sv, buttons ]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 12;
    all.edgeInsets = NSEdgeInsetsMake(16, 20, 16, 20);
    all.translatesAutoresizingMaskIntoConstraints = NO;
    [w.contentView addSubview:all];
    [NSLayoutConstraint activateConstraints:@[
        [all.leadingAnchor constraintEqualToAnchor:w.contentView.leadingAnchor],
        [all.trailingAnchor constraintEqualToAnchor:w.contentView.trailingAnchor],
        [all.topAnchor constraintEqualToAnchor:w.contentView.topAnchor],
        [all.bottomAnchor constraintEqualToAnchor:w.contentView.bottomAnchor],
        [self.bar.widthAnchor constraintEqualToAnchor:all.widthAnchor constant:-40],
        [sv.widthAnchor constraintEqualToAnchor:all.widthAnchor constant:-40],
        [buttons.widthAnchor constraintEqualToAnchor:all.widthAnchor constant:-40],
        [head.widthAnchor constraintLessThanOrEqualToAnchor:all.widthAnchor constant:-40],
    ]];
    [sv setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationVertical];
    [w center];
    [self readMore];
    if (!running) {  // (an earlier run's log: how it ended)
        if (self.partial.length) { [self line:self.partial]; }
        self.statusLabel.stringValue = self.sawFailure   ? @"The last installation failed."
                                       : self.sawSuccess ? @"The last installation was successful."
                                       : self.sawCancel  ? @"The last installation was cancelled."
                                                         : @"The last installation's log.";
    }
    if (running)
        self.timer = [NSTimer scheduledTimerWithTimeInterval:0.25
                                                      target:self
                                                    selector:@selector(tick:)
                                                    userInfo:nil
                                                     repeats:YES];
    return self;
}

- (void)show {
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)tick:(NSTimer *)t {
    [self readMore];
}

// Shows what has been added to the log since the last look.
- (void)readMore {
    NSFileHandle *h = [NSFileHandle fileHandleForReadingAtPath:self.logPath];
    if (!h) return;
    @try {
        [h seekToFileOffset:self.offset];
        NSData *d = [h readDataToEndOfFile];
        [h closeFile];
        if (!d.length) return;
        self.offset += d.length;
        NSString *s = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]
                          ?: [[NSString alloc] initWithData:d encoding:NSISOLatin1StringEncoding];
        if (!s) return;
        BOOL atEnd = NSMaxY(self.text.visibleRect) >= NSMaxY(self.text.bounds) - 20;
        [self.partial appendString:s];
        NSArray *lines = [self.partial componentsSeparatedByString:@"\n"];
        NSMutableString *shown = [NSMutableString string];
        for (NSUInteger i = 0; i + 1 < lines.count; i++) {
            [self line:lines[i]];
            // (the percentages drive the bar only)
            if (![lines[i] hasPrefix:@"installer:%"]) [shown appendFormat:@"%@\n", lines[i]];
        }
        [self.partial setString:lines.lastObject];
        if (shown.length) {
            [self.text.textStorage appendAttributedString:[[NSAttributedString alloc]
                                                              initWithString:shown
                                                                  attributes:@{
                                                                      NSFontAttributeName : self.text.font,
                                                                      NSForegroundColorAttributeName : NSColor.textColor
                                                                  }]];
            if (atEnd) [self.text scrollRangeToVisible:NSMakeRange(self.text.string.length, 0)];
        }
    } @catch (NSException *e) {}
}

- (void)setPercent {
    if (!self.running || self.pkgCount <= 0) return;
    double v = ((self.pkgIndex - 1) + self.pct / 100.0) / self.pkgCount * 100.0;
    if (self.bar.indeterminate) {
        [self.bar stopAnimation:nil];
        self.bar.indeterminate = NO;
    }
    if (v > self.bar.doubleValue) self.bar.doubleValue = v;
}

// Takes one line of the log and sets the title, status and progress from it.
- (void)line:(NSString *)l {
    NSString *t = [l stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    NSRegularExpression *pk = [NSRegularExpression regularExpressionWithPattern:@"^==> \\((\\d+)/(\\d+)\\) (.*)$"
                                                                        options:0
                                                                          error:nil];
    NSTextCheckingResult *m = [pk firstMatchInString:t options:0 range:NSMakeRange(0, t.length)];
    if (m) {
        self.pkgIndex = [[t substringWithRange:[m rangeAtIndex:1]] integerValue];
        self.pkgCount = [[t substringWithRange:[m rangeAtIndex:2]] integerValue];
        self.pct = 0;
        self.titleLabel.stringValue = [NSString stringWithFormat:@"Installing %@ (%ld of %ld)…",
            [t substringWithRange:[m rangeAtIndex:3]], (long)self.pkgIndex, (long)self.pkgCount];
        self.statusLabel.stringValue = @"Preparing…";
        [self setPercent];
        return;
    }
    if ([t hasPrefix:@"installer:%"]) {
        double p = [[t substringFromIndex:11] doubleValue];
        if (p > 0.0 && p <= 1.0) p *= 100.0;  // installer-shim emits 0.0..1.0 when run under rpython/ppcx
        self.pct = p;
        [self setPercent];
        NSString *base = self.statusLabel.stringValue;
        NSRange rng = [base rangeOfString:@" (" options:NSBackwardsSearch];
        if (rng.location != NSNotFound && [base hasSuffix:@"%)"]) base = [base substringToIndex:rng.location];
        if (p > 0.0 && base.length) self.statusLabel.stringValue = [NSString stringWithFormat:@"%@ (%.0f%%)", base, p];
        return;
    }
    if ([t hasPrefix:@"installer:STATUS:"]) {
        NSString *s = [t substringFromIndex:17];
        if (s.length) self.statusLabel.stringValue = s;
        return;
    }
    if ([t hasPrefix:@"installer:PHASE:"]) {
        NSString *s = [t substringFromIndex:16];
        if (s.length) self.statusLabel.stringValue = s;
        return;
    }
    if ([t hasSuffix:@"package(s) to install:"]) {
        self.statusLabel.stringValue = @"Starting…";
        return;
    }
    if ([t rangeOfString:@"the install was successful" options:NSCaseInsensitiveSearch].location != NSNotFound)
        self.sawSuccess = YES;
    if ([t hasPrefix:@"Done, with failures"] || [t hasPrefix:@"run as root"] ||
        [t rangeOfString:@"cannot be installed"].location != NSNotFound)
        self.sawFailure = YES;
    if ([t rangeOfString:@"User canceled" options:NSCaseInsensitiveSearch].location != NSNotFound ||
        [t rangeOfString:@"(-128)"].location != NSNotFound)
        self.sawCancel = YES;
}

// The installation has ended: shows how, from its exit status and from what the log said.
- (void)finishedWithStatus:(int)st {
    [self readMore];
    if (self.partial.length) {
        [self line:self.partial];
        if (![self.partial hasPrefix:@"installer:%"])
            [self.text.textStorage
                appendAttributedString:[[NSAttributedString alloc]
                                           initWithString:[self.partial stringByAppendingString:@"\n"]
                                               attributes:@{
                                                   NSFontAttributeName : self.text.font,
                                                   NSForegroundColorAttributeName : NSColor.textColor
                                               }]];
        [self.partial setString:@""];
    }
    [self.timer invalidate];
    self.timer = nil;
    self.running = NO;
    [self.bar stopAnimation:nil];
    BOOL ok = st == 0 && !self.sawFailure;
    NSString *title, *status, *sym;
    if (self.sawCancel && !self.sawSuccess) {
        title = @"Installation cancelled";
        status = @"Nothing was installed.";
        sym = @"xmark.circle.fill";
        self.bar.hidden = YES;
    } else if (ok) {
        title = @"Installation complete";
        status = [NSString stringWithFormat:@"%@ was installed successfully.", self.name];
        sym = @"checkmark.circle.fill";
        self.bar.indeterminate = NO;
        self.bar.doubleValue = 100;
    } else {
        title = @"Installation failed";
        status = @"See the log below for what went wrong.";
        sym = @"exclamationmark.triangle.fill";
    }
    self.titleLabel.stringValue = title;
    self.statusLabel.stringValue = status;
    self.statusLabel.textColor = ok ? NSColor.secondaryLabelColor : NSColor.systemRedColor;
    if (self.sawCancel && !self.sawSuccess) self.statusLabel.textColor = NSColor.secondaryLabelColor;
    NSImage *img = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
    if (img) {
        NSImageSymbolConfiguration *c = [NSImageSymbolConfiguration configurationWithPointSize:40
                                                                                        weight:NSFontWeightRegular];
        if (@available(macOS 12.0, *))
            c = [c configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:
                                                                ok ? NSColor.systemGreenColor
                                                                   : (self.sawCancel ? NSColor.systemGrayColor
                                                                                     : NSColor.systemOrangeColor)]];
        self.badge.image = [img imageWithSymbolConfiguration:c];
    }
    self.window.title = [NSString stringWithFormat:@"Behistun Installation — %@", title];
    self.closeButton.title = @"Close";
    self.closeButton.keyEquivalent = @"\r";
    [self.text.textStorage
        appendAttributedString:[[NSAttributedString alloc]
                                   initWithString:[NSString stringWithFormat:@"\n— %@ —\n", title]
                                       attributes:@{
                                           NSFontAttributeName : [NSFont monospacedSystemFontOfSize:11
                                                                                             weight:NSFontWeightBold],
                                           NSForegroundColorAttributeName : NSColor.textColor
                                       }]];
    [self.text scrollRangeToVisible:NSMakeRange(self.text.string.length, 0)];
    [[NSSound soundNamed:ok ? @"Glass" : @"Basso"] play];
    [NSApp requestUserAttention:NSInformationalRequest];
    [self.window orderFront:nil];
}

- (void)showInFinder:(id)sender {
    [[NSWorkspace sharedWorkspace] selectFile:self.logPath inFileViewerRootedAtPath:@""];
}

- (void)closeIt:(id)sender {
    [self.window performClose:nil];
}

- (BOOL)windowShouldClose:(NSWindow *)sender {
    if (!self.running || self.cancelling) return YES;
    NSAlert *a = [NSAlert new];
    a.messageText = [NSString stringWithFormat:@"Cancel installing %@?", self.name];
    a.informativeText = @"Closing this window will stop the running installer.";
    [a addButtonWithTitle:@"Cancel Installation"];
    [a addButtonWithTitle:@"Continue Installing"];
    [a beginSheetModalForWindow:self.window
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn) return;
                self.cancelling = YES;
                self.sawCancel = YES;
                if (self.onCancel) self.onCancel(self);
                [self.window close];
              }];
    return NO;
}

- (void)windowWillClose:(NSNotification *)n {
    if (self.running && !self.cancelling) return;
    [self.timer invalidate];
    self.timer = nil;
    if (self.onClose) self.onClose(self);
}

@end

@interface RLController : NSObject <NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate,
                              NSToolbarDelegate, NSMenuDelegate>
@property(strong) NSMutableArray<RLItem *> *shown;  // items as listed (the toolbar's filter applied)
@property(weak) NSSearchField *filterField;
@property(strong) NSBox *banner;  // setup not finished
@property(strong) NSImageView *bannerIcon;
@property(strong) NSTextField *bannerText, *emptyTitle, *emptyDetail;
@property(strong) NSButton *bannerButton, *emptyButton;
@property(strong) NSStackView *emptyView;
@property(strong) NSLayoutConstraint *listTop, *listTopBanner;
@property(strong) NSWindow *win;
@property(strong) NSTableView *table;
@property(strong) NSMutableArray<RLItem *> *items;
@property(strong) NSTextField *info;
@property(strong) NSButton *openB, *patchB, *unpatchB, *launcherB, *logB, *searchB, *patchAllB, *panesB, *runOnceB;
@property(strong) NSMutableArray<RLItem *> *transient;  // started with Run Installer…, not listed
@property(strong) NSProgressIndicator *spinner;
@property(strong) NSTextField *searchInfo;
@property BOOL searching;
@property(strong) NSMutableDictionary<NSNumber *, NSString *> *children;  // pid -> path
@property(copy) NSString *root;
@property(strong) NSMutableArray<NSString *> *pendingOpen;
@property(strong) RLPanes *panes;
// package path -> its Behistun Installation window
@property(strong) NSMutableDictionary<NSString *, RLInstallWindow *> *installs;
@end

@implementation RLController

- (void)applicationWillFinishLaunching:(NSNotification *)n {
    self.items = [NSMutableArray array];
    self.transient = [NSMutableArray array];
    self.children = [NSMutableDictionary dictionary];
    self.pendingOpen = [NSMutableArray array];
}

// Builds the main window, fills the list, and opens Setup if Behistun isn't set up yet or an argument asks for it.
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    self.root = RLRoot();
    [self buildMenu];
    // ---- the window: toolbar (find and add programs, filter), status banner, list, action bar ----
    self.win = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 880, 560)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.win.releasedWhenClosed = NO;  // (closed while an app runs, it is still used afterwards)
    self.win.title = @"Behistun Launcher";
    self.win.minSize = NSMakeSize(640, 380);
    self.win.delegate = self;
    self.win.toolbarStyle = NSWindowToolbarStyleUnified;
    NSToolbar *tb = [[NSToolbar alloc] initWithIdentifier:@"BehistunLauncherToolbar"];
    tb.delegate = self;
    tb.displayMode = NSToolbarDisplayModeIconOnly;
    tb.allowsUserCustomization = NO;
    self.win.toolbar = tb;
    NSView *cv = self.win.contentView;
    NSLayoutGuide *safe = cv.safeAreaLayoutGuide;  // below the toolbar

    // banner: shown while Behistun is not set up (refreshBanner)
    self.banner = [NSBox new];
    self.banner.boxType = NSBoxCustom;
    self.banner.borderWidth = 0;
    self.banner.cornerRadius = 10;
    self.banner.contentViewMargins = NSZeroSize;
    self.banner.translatesAutoresizingMaskIntoConstraints = NO;
    self.bannerIcon = [NSImageView new];
    self.bannerIcon.translatesAutoresizingMaskIntoConstraints = NO;
    self.bannerText = [NSTextField wrappingLabelWithString:@""];
    self.bannerText.translatesAutoresizingMaskIntoConstraints = NO;
    self.bannerText.font = [NSFont systemFontOfSize:12.5];
    self.bannerButton = [NSButton buttonWithTitle:@"" target:self action:@selector(bannerAction:)];
    self.bannerButton.translatesAutoresizingMaskIntoConstraints = NO;
    for (NSView *v in @[ self.bannerIcon, self.bannerText, self.bannerButton ]) [self.banner.contentView addSubview:v];
    [cv addSubview:self.banner];

    // the list: one row per program (icon, name, where it is, a status badge)
    NSScrollView *sv = [NSScrollView new];
    sv.translatesAutoresizingMaskIntoConstraints = NO;
    sv.hasVerticalScroller = YES;
    sv.borderType = NSNoBorder;
    sv.drawsBackground = NO;
    self.table = [NSTableView new];
    self.table.style = NSTableViewStyleInset;
    self.table.headerView = nil;
    self.table.rowHeight = 52;
    self.table.intercellSpacing = NSMakeSize(0, 2);
    self.table.allowsMultipleSelection = YES;  // (Remove from List takes several)
    NSTableColumn *c1 = [[NSTableColumn alloc] initWithIdentifier:@"app"];
    c1.resizingMask = NSTableColumnAutoresizingMask;
    [self.table addTableColumn:c1];
    self.table.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    self.table.dataSource = self;
    self.table.delegate = self;
    self.table.target = self;
    self.table.doubleAction = @selector(openItem:);
    [self.table registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    NSMenu *cm = [NSMenu new];
    /* (the main menu's keys, shown here too) */
    {
        unichar dn = NSDownArrowFunctionKey;
        NSMenuItem *m1 = [cm addItemWithTitle:@"Open"
                                       action:@selector(openClicked:)
                                keyEquivalent:[NSString stringWithCharacters:&dn length:1]];
        m1.keyEquivalentModifierMask = NSEventModifierFlagCommand;
        NSMenuItem *m2 = [cm addItemWithTitle:@"Show in Finder" action:@selector(revealClicked:) keyEquivalent:@"r"];
        m2.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
        [cm addItemWithTitle:@"App Settings…" action:@selector(appSettingsClicked:) keyEquivalent:@"e"];
    }
    [cm addItem:[NSMenuItem separatorItem]];
    // (only shown for an app that several of the installed subsystems can run: menuNeedsUpdate)
    [cm addItemWithTitle:@"Open in" action:nil keyEquivalent:@""].tag = kSubTag;
    [cm addItemWithTitle:@"Always Open in" action:nil keyEquivalent:@""].tag = kSubTag;
    NSMenuItem *subSep = [NSMenuItem separatorItem];
    subSep.tag = kSubTag;
    [cm addItem:subSep];
    cm.delegate = self;
    [cm addItemWithTitle:@"Remove from List"
                  action:@selector(removeClicked:)
           keyEquivalent:[NSString stringWithFormat:@"%C", (unichar)NSBackspaceCharacter]];
    self.table.menu = cm;
    sv.documentView = self.table;
    [cv addSubview:sv];

    // shown when the list is empty (or the filter matches nothing)
    self.emptyView = [NSStackView new];
    self.emptyView.orientation = NSUserInterfaceLayoutOrientationVertical;
    self.emptyView.spacing = 10;
    self.emptyView.translatesAutoresizingMaskIntoConstraints = NO;
    NSImageView *ei =
        [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"square.and.arrow.down.on.square"
                                                  accessibilityDescription:nil]];
    ei.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:44 weight:NSFontWeightUltraLight];
    ei.contentTintColor = [NSColor tertiaryLabelColor];
    self.emptyTitle = [NSTextField labelWithString:@"No PowerPC apps yet"];
    self.emptyTitle.font = [NSFont systemFontOfSize:17 weight:NSFontWeightSemibold];
    self.emptyTitle.textColor = [NSColor secondaryLabelColor];
    self.emptyDetail = [NSTextField wrappingLabelWithString:@"Drop PowerPC applications here."];
    self.emptyDetail.alignment = NSTextAlignmentCenter;
    self.emptyDetail.textColor = [NSColor tertiaryLabelColor];
    [self.emptyDetail.widthAnchor constraintLessThanOrEqualToConstant:360].active = YES;
    self.emptyButton = [NSButton buttonWithTitle:@"Search This Mac" target:self action:@selector(searchMac:)];
    for (NSView *v in @[ ei, self.emptyTitle, self.emptyDetail, self.emptyButton ])
        [self.emptyView addArrangedSubview:v];
    [cv addSubview:self.emptyView];

    // action bar: status on the left, what to do with the selection on the right
    NSBox *sep = [NSBox new];
    sep.boxType = NSBoxSeparator;
    sep.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:sep];
    self.spinner = [NSProgressIndicator new];
    self.spinner.style = NSProgressIndicatorStyleSpinning;
    self.spinner.controlSize = NSControlSizeSmall;
    self.spinner.displayedWhenStopped = NO;
    self.spinner.translatesAutoresizingMaskIntoConstraints = NO;
    self.info = [NSTextField labelWithString:@""];
    self.info.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.info.textColor = [NSColor secondaryLabelColor];
    self.info.font = [NSFont systemFontOfSize:11.5];
    self.info.translatesAutoresizingMaskIntoConstraints = NO;
    [self.info setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];
    self.searchInfo = self.info;  // (search progress and item info share the line)
    self.logB = [NSButton buttonWithTitle:@"Show Log" target:self action:@selector(showLog:)];
    self.launcherB = [NSButton buttonWithTitle:@"Make Launcher" target:self action:@selector(makeLauncher:)];
    self.unpatchB = [NSButton buttonWithTitle:@"Unpatch" target:self action:@selector(unpatchItem:)];
    self.patchB = [NSButton buttonWithTitle:@"Patch" target:self action:@selector(patchItem:)];
    self.openB = [NSButton buttonWithTitle:@"Open" target:self action:@selector(openItem:)];
    self.openB.keyEquivalent = @"\r";
    self.patchB.toolTip =
        @"Changes the app so it can be opened like a modern macOS application without using the Behistun Launcher";
    self.logB.toolTip = @"Show what the application printed the last time it ran.";
    NSStackView *acts =
        [NSStackView stackViewWithViews:@[ self.logB, self.launcherB, self.unpatchB, self.patchB, self.openB ]];
    acts.spacing = 8;
    acts.translatesAutoresizingMaskIntoConstraints = NO;
    acts.detachesHiddenViews = YES;
    for (NSView *v in @[ self.spinner, self.info, acts ]) [cv addSubview:v];
    // the toolbar's buttons (made in toolbar:itemForItemIdentifier:) keep the old outlet names
    [NSLayoutConstraint activateConstraints:@[
        [self.banner.topAnchor constraintEqualToAnchor:safe.topAnchor constant:10],
        [self.banner.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:14],
        [self.banner.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-14],
        [self.bannerIcon.leadingAnchor constraintEqualToAnchor:self.banner.leadingAnchor constant:14],
        [self.bannerIcon.centerYAnchor constraintEqualToAnchor:self.banner.centerYAnchor],
        [self.bannerText.leadingAnchor constraintEqualToAnchor:self.bannerIcon.trailingAnchor constant:12],
        [self.bannerText.topAnchor constraintEqualToAnchor:self.banner.topAnchor constant:12],
        [self.bannerText.bottomAnchor constraintEqualToAnchor:self.banner.bottomAnchor constant:-12],
        [self.bannerButton.leadingAnchor constraintGreaterThanOrEqualToAnchor:self.bannerText.trailingAnchor
                                                                     constant:12],
        [self.bannerButton.trailingAnchor constraintEqualToAnchor:self.banner.trailingAnchor constant:-12],
        [self.bannerButton.centerYAnchor constraintEqualToAnchor:self.banner.centerYAnchor],
        [sv.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor],
        [sv.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor],
        [sv.bottomAnchor constraintEqualToAnchor:sep.topAnchor],
        [self.emptyView.centerXAnchor constraintEqualToAnchor:sv.centerXAnchor],
        [self.emptyView.centerYAnchor constraintEqualToAnchor:sv.centerYAnchor],
        [sep.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor],
        [sep.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor],
        [sep.bottomAnchor constraintEqualToAnchor:acts.topAnchor constant:-12],
        [acts.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-16],
        [acts.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-12],
        [self.spinner.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:16],
        [self.spinner.centerYAnchor constraintEqualToAnchor:acts.centerYAnchor],
        [self.info.leadingAnchor constraintEqualToAnchor:self.spinner.trailingAnchor constant:6],
        [self.info.centerYAnchor constraintEqualToAnchor:acts.centerYAnchor],
        [self.info.trailingAnchor constraintLessThanOrEqualToAnchor:acts.leadingAnchor constant:-12],
    ]];
    self.listTop = [sv.topAnchor constraintEqualToAnchor:safe.topAnchor constant:4];
    self.listTopBanner = [sv.topAnchor constraintEqualToAnchor:self.banner.bottomAnchor constant:6];
    self.listTop.active = YES;

    [self.win setContentSize:NSMakeSize(880, 600)];  // room for a long list; the user size is remembered
    [self.win center];
    [self.win setFrameAutosaveName:@"BehistunLauncherMain"];
    // the earlier default has no room for the Classic button
    if (self.win.frame.size.width == 820) {
        NSRect f = self.win.frame;
        f.size.width = 880;
        [self.win setFrame:f display:NO];
    }
    [self.win makeKeyAndOrderFront:nil];
    [[BHUpdater sharedUpdater] checkForUpdatesAtLaunch];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(tableSel:)
                                                 name:NSTableViewSelectionDidChangeNotification
                                               object:self.table];
    [NSTimer scheduledTimerWithTimeInterval:2 target:self selector:@selector(reap:) userInfo:nil repeats:YES];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(settingsChanged:)
                                                 name:RLSettingsChangedNotification
                                               object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(refreshBanner)
                                                 name:NSApplicationDidBecomeActiveNotification
                                               object:nil];
    [[NSWorkspace sharedWorkspace].notificationCenter addObserver:self
                                                         selector:@selector(volumeGone:)
                                                             name:NSWorkspaceDidUnmountNotification
                                                           object:nil];
    [self rescan:nil];
    [self refreshBanner];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(setupInstalled:)
                                                 name:@"RLSetupInstalled"
                                               object:nil];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(openMacOSXSetup:)
                                                            name:@"io.github.behistun.launcher.setup"
                                                          object:nil];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(openSetupChooser:)
                                                            name:@"io.github.behistun.launcher.chooser"
                                                          object:nil];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(openLeopardSetup:)
                                                            name:@"io.github.behistun.launcher.setup64"
                                                          object:nil];
    if ([NSProcessInfo.processInfo.arguments containsObject:@"-chooser"])
        [self openSetupChooser:nil];
    else if ([NSProcessInfo.processInfo.arguments containsObject:@"-setup64"])
        [self openLeopardSetup:nil];
    else if ([NSProcessInfo.processInfo.arguments containsObject:@"-setup"])
        [self openMacOSXSetup:nil];
    else if (RLSetupNeeded())
        [self openSetup:nil];  // first run: the setup assistant
    for (NSString *p in self.pendingOpen) [self openPath:p];
    [self.pendingOpen removeAllObjects];
}

// ---- toolbar ----
static NSToolbarItemIdentifier const kTBSearch = @"search", kTBAdd = @"add", kTBInstaller = @"installer",
                                     kTBPanes = @"panes", kTBPanel = @"panel", kTBClassic = @"classic",
                                     kTBPatchAll = @"patchAll", kTBFilter = @"filter", kTBSettings = @"settings",
                                     kTBMount = @"mount";

// its widgets come with either
static BOOL havePanel(void) {
    return RLHaveMacOSX() || RLHaveLeopard();
}

static BOOL showPanelButtonOn(void) {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    return [ud objectForKey:@"ShowPanelButton"] ? [ud boolForKey:@"ShowPanelButton"] : YES;
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)t {
    NSMutableArray *a = [NSMutableArray arrayWithArray:@[ kTBSearch, kTBAdd, kTBMount, kTBInstaller, kTBPanes ]];
    if (havePanel() && showPanelButtonOn()) [a addObject:kTBPanel];
    if (RLHaveClassic()) [a addObject:kTBClassic];
    [a addObjectsFromArray:@[ NSToolbarFlexibleSpaceItemIdentifier, kTBPatchAll, kTBSettings, kTBFilter ]];
    return a;
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)t {
    return @[
        kTBSearch, kTBAdd, kTBMount, kTBInstaller, kTBPanes, kTBPanel, kTBClassic, NSToolbarFlexibleSpaceItemIdentifier,
        kTBPatchAll, kTBSettings, kTBFilter
    ];
}

- (NSButton *)toolButton:(NSString *)symbol title:(NSString *)title action:(SEL)a tip:(NSString *)tip {
    NSButton *b = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:symbol accessibilityDescription:title]
                                     target:self
                                     action:a];
    b.bezelStyle = NSBezelStyleTexturedRounded;
    b.toolTip = tip;
    if (title) {
        b.title = title;
        b.imagePosition = NSImageLeading;
    }
    return b;
}

// Makes the toolbar's items: the search field, those with only an icon, and buttons with a title.
- (NSToolbarItem *)toolbar:(NSToolbar *)t
        itemForItemIdentifier:(NSToolbarItemIdentifier)ident
    willBeInsertedIntoToolbar:(BOOL)flag {
    if ([ident isEqual:kTBFilter]) {
        NSSearchToolbarItem *s = [[NSSearchToolbarItem alloc] initWithItemIdentifier:ident];
        s.searchField.placeholderString = @"Filter";
        s.searchField.target = self;
        s.searchField.action = @selector(filterChanged:);
        s.searchField.sendsSearchStringImmediately = YES;
        self.filterField = s.searchField;
        return s;
    }
    NSToolbarItem *it = [[NSToolbarItem alloc] initWithItemIdentifier:ident];
    NSButton *b = nil;
    {  // the buttons with only an icon: plain toolbar items (image, action), so they show their tooltip on hover and
        // their name in the toolbar's overflow menu and VoiceOver (a button view inside the item showed no tooltip)
        static NSDictionary *icons;
        NSArray *d;
        if (!icons)
            icons = @{
                kTBAdd : @[
                    @"plus", @"Add", @"addItem:", @"Add a PowerPC application, installer, or screensaver to the list."
                ],
                kTBMount : @[
                    @"opticaldisc", @"Mount Disc Image",
                    @"mountDiscImage:", @"Mount a game or installer disc (.iso, .dmg, .cdr, .toast, .img)"
                ],
                kTBInstaller : @[
                    @"shippingbox", @"Run Installer",
                    @"runOnce:", @"Run a PowerPC installer (or program) once without adding it to the list."
                ],
                kTBPanes :
                    @[ @"switch.2", @"Preference Panes", @"openPaneViewer:", @"PowerPC preference panes on this Mac" ],
                kTBPanel : @[
                    @"gauge.with.dots.needle.67percent", @"Behistun Panel",
                    @"openPanel:", @"Open Behistun Panel (Dashboard Widget Viewer)"
                ],
                kTBClassic : @[ @"9.square", @"Classic", @"openClassic:", @"Open " kSubsystemClassic ],
                kTBSettings :
                    @[ @"slider.horizontal.3", @"Settings", @"allSettings:", @"Settings for all PowerPC apps." ]
            };
        if ((d = icons[ident])) {
            it.image = [NSImage imageWithSystemSymbolName:d[0] accessibilityDescription:d[1]]
                           ?:
                           /* (older macOS: no disc drive symbol) */
                           [NSImage imageWithSystemSymbolName:@"externaldrive" accessibilityDescription:d[1]];
            it.label = d[1];
            it.paletteLabel = d[1];
            it.toolTip = d[3];
            it.target = self;
            it.action = NSSelectorFromString(d[2]);
            it.bordered = YES;
            return it;
        }
    }
    if ([ident isEqual:kTBSearch]) {
        b = self.searchB = [self toolButton:@"magnifyingglass"
                                      title:@"Search This Mac"
                                     action:@selector(searchMac:)
                                        tip:@"Find PowerPC applications and screensavers"];
    } else if ([ident isEqual:kTBAdd]) {
        b = [self toolButton:@"plus"
                       title:nil
                      action:@selector(addItem:)
                         tip:@"Add a PowerPC app, installer, or screen saver to the list."];
    } else if ([ident isEqual:kTBInstaller]) {
        b = self.runOnceB =
            [self toolButton:@"shippingbox"
                       title:nil
                      action:@selector(runOnce:)
                         tip:@"Run a PowerPC installer (or program) once without adding it to the list."];
    } else if ([ident isEqual:kTBPanes]) {
        b = self.panesB = [self toolButton:@"switch.2"
                                     title:nil
                                    action:@selector(openPaneViewer:)
                                       tip:@"PowerPC preference panes on this Mac"];
    } else if ([ident isEqual:kTBPatchAll]) {
        b = self.patchAllB = [self
            toolButton:@"wand.and.stars"
                 title:@"Patch All"
                action:@selector(patchAll:)
                   tip:@"Patch every listed app so that it opens in the normal manner without having to use this launcher."];
    } else if ([ident isEqual:kTBSettings]) {
        b = [self toolButton:@"slider.horizontal.3"
                       title:nil
                      action:@selector(allSettings:)
                         tip:@"Settings for all PowerPC apps."];
    }
    it.view = b;
    it.label = b.toolTip;
    it.toolTip = b.toolTip;
    return it;
}

- (void)filterChanged:(NSSearchField *)f {
    [self reloadList];
}

// ---- the list as shown (the filter applied) ----
// a disc ejected: its apps leave the list (they stayed, with a blank icon, until the next rescan)
- (void)volumeGone:(NSNotification *)n {
    NSString *vol = [n.userInfo[NSWorkspaceVolumeURLKey] path] ?: n.userInfo[@"NSDevicePath"];
    if (!vol.length) return;
    NSString *pre = [vol hasSuffix:@"/"] ? vol : [vol stringByAppendingString:@"/"];
    NSIndexSet *gone = [self.items indexesOfObjectsPassingTest:^BOOL(RLItem *i, NSUInteger k, BOOL *stop) {
      return [i.path hasPrefix:pre] && !i.running && !rlOnClassicDisk(i.path);
    }];
    rlSaveAway(self.items);  // (the others stay: opening one mounts the disk)
    if (!gone.count) return;
    [self.items removeObjectsAtIndexes:gone];
    [self reloadList];
    [self updateButtons];
}

// Shows the items that match the filter and keeps the selection.
- (void)reloadList {
    NSString *q = self.filterField.stringValue;
    NSArray *sel = self.shown ? [self clickedOrSelected] : @[];  // (before the rows change)
    if (q.length) {
        NSMutableArray *a = [NSMutableArray array];
        for (RLItem *i in self.items)
            if ([i.name rangeOfString:q options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch].location !=
                    NSNotFound ||
                [i.path rangeOfString:q options:NSCaseInsensitiveSearch].location != NSNotFound)
                [a addObject:i];
        self.shown = a;
    } else
        self.shown = [self.items mutableCopy];
    [self.table reloadData];
    NSMutableIndexSet *keep = [NSMutableIndexSet indexSet];
    for (RLItem *i in sel) {
        NSUInteger r = [self.shown indexOfObject:i];
        if (r != NSNotFound) [keep addIndex:r];
    }
    [self.table selectRowIndexes:keep byExtendingSelection:NO];
    BOOL empty = self.shown.count == 0;
    self.emptyView.hidden = !empty;
    self.emptyTitle.stringValue = q.length ? @"No matches" : @"No PowerPC apps yet.";
    self.emptyDetail.hidden = self.emptyButton.hidden = q.length > 0;
    self.win.subtitle =
        self.items.count == 1 ? @"1 item" : [NSString stringWithFormat:@"%lu items", (unsigned long)self.items.count];
}

// ---- banner: setup not finished ----
- (void)refreshBanner {
    BOOL show = RLSetupNeeded();
    if (!show) self.root = RLRoot();
    if (show) {
        NSColor *c = [NSColor controlAccentColor];
        self.banner.fillColor = [c colorWithAlphaComponent:0.13];
        self.bannerIcon.image = [NSImage imageWithSystemSymbolName:@"sparkles" accessibilityDescription:nil];
        self.bannerIcon.symbolConfiguration =
            [NSImageSymbolConfiguration configurationWithPointSize:18 weight:NSFontWeightMedium];
        self.bannerIcon.contentTintColor = c;
        self.bannerText.stringValue =
            @"Behistun needs a few files from previous versions of macOS before PowerPC applications can be run. Setup will walk you through it.";
        self.bannerButton.title = @"Open Setup…";
    }
    self.banner.hidden = !show;
    // the subsystems can be set up or removed while this is open
    [self showTool:kTBPanel on:havePanel() && showPanelButtonOn() after:@[ kTBPanes ]];
    [self showTool:kTBClassic on:RLHaveClassic() after:@[ kTBPanes, kTBPanel ]];
    self.listTopBanner.active = NO;
    self.listTop.active = NO;
    (show ? self.listTopBanner : self.listTop).active = YES;
    [self updateButtons];
}

- (void)bannerAction:(id)sender {
    [self openSetup:nil];
}

- (void)openSetupChooser:(id)sender {
    [self openSetup:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)openMacOSXSetup:(id)sender {
    [self openSetup:nil];
    [[RLSetup shared] showMacOSX];
    [NSApp activateIgnoringOtherApps:YES];
}

// (scripts/behistun: a program that needs it)
- (void)openLeopardSetup:(id)sender {
    [self openSetup:nil];
    [[RLSetup shared] showMacOSX:YES];
    [NSApp activateIgnoringOtherApps:YES];
}

// (Setup's window may be hidden, or stay open for another subsystem)
- (void)setupInstalled:(NSNotification *)n {
    [self refreshBanner];
    [self rescan:nil];
}

- (void)openSetup:(id)sender {
    [[RLSetup shared] showWithCompletion:^(BOOL installed) {
      [self refreshBanner];
      if (installed) {
          [self rescan:nil];
          [self.win makeKeyAndOrderFront:nil];
      }
    }];
}

/* a menu item's key equivalent and modifiers (every launcher command has one) */
static NSMenuItem *keyed(NSMenuItem *mi, NSString *key, NSEventModifierFlags mods) {
    mi.keyEquivalent = key;
    mi.keyEquivalentModifierMask = mods;
    return mi;
}

#define CMD NSEventModifierFlagCommand
#define SHIFT NSEventModifierFlagShift
#define OPT NSEventModifierFlagOption
#define CTRL NSEventModifierFlagControl

static NSString *keyChar(unichar c) {
    return [NSString stringWithCharacters:&c length:1];
}

// The menu bar.
- (void)buildMenu {
    NSMenu *mb = [NSMenu new];
    NSMenuItem *appItem = [NSMenuItem new];
    [mb addItem:appItem];
    NSMenu *am = [NSMenu new];
    keyed([am addItemWithTitle:@"About Behistun Launcher" action:@selector(showAbout:) keyEquivalent:@""], @"a",
        CMD | SHIFT);
    [am addItemWithTitle:@"Behistun on GitHub\u2026" action:@selector(openGitHub:) keyEquivalent:@""];
    [am addItemWithTitle:@"View Latest Release on GitHub\u2026" action:@selector(openLatestRelease:) keyEquivalent:@""];
    [am addItemWithTitle:@"Check for Updates\u2026" action:@selector(checkForUpdates:) keyEquivalent:@""];
    NSMenuItem *au = [am addItemWithTitle:@"Check for Updates Automatically"
                                   action:@selector(toggleAutoUpdates:)
                            keyEquivalent:@""];
    au.state = [[BHUpdater sharedUpdater] autoCheckEnabled] ? NSControlStateValueOn : NSControlStateValueOff;
    [am addItem:[NSMenuItem separatorItem]];
    [am addItemWithTitle:@"Settings for All Apps\u2026" action:@selector(allSettings:) keyEquivalent:@","];
    [am addItem:[NSMenuItem separatorItem]];
    [am addItemWithTitle:@"Hide Behistun Launcher" action:@selector(hide:) keyEquivalent:@"h"];
    keyed([am addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@""], @"h",
        CMD | OPT);
    keyed([am addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""], @"h",
        CMD | OPT | SHIFT);
    [am addItem:[NSMenuItem separatorItem]];
    [am addItemWithTitle:@"Quit Behistun Launcher" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = am;
    NSMenuItem *fileItem = [NSMenuItem new];
    [mb addItem:fileItem];
    NSMenu *fm = [[NSMenu alloc] initWithTitle:@"File"];
    [fm addItemWithTitle:@"Add…" action:@selector(addItem:) keyEquivalent:@"o"];
    keyed([fm addItemWithTitle:@"Open" action:@selector(openClicked:) keyEquivalent:@""],
        keyChar(NSDownArrowFunctionKey), CMD);
    keyed(
        [fm addItemWithTitle:@"Show in Finder" action:@selector(revealClicked:) keyEquivalent:@""], @"r", CMD | SHIFT);
    [fm addItemWithTitle:@"Rescan" action:@selector(rescan:) keyEquivalent:@"r"];
    [fm addItemWithTitle:@"Run installer…" action:@selector(runOnce:) keyEquivalent:@"i"];
    [fm addItemWithTitle:@"Mount Disc Image…" action:@selector(mountDiscImage:) keyEquivalent:@"m"]
        .keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    NSMenuItem *rm = [fm addItemWithTitle:@"Remove from list"
                                   action:@selector(removeFromList:)
                            keyEquivalent:[NSString stringWithFormat:@"%C", (unichar)NSBackspaceCharacter]];
    rm.keyEquivalentModifierMask = NSEventModifierFlagCommand;
    keyed([fm addItemWithTitle:@"Show Removed Items" action:@selector(showRemoved:) keyEquivalent:@""],
        keyChar(NSBackspaceCharacter), CMD | SHIFT);
    [fm addItem:[NSMenuItem separatorItem]];
    [fm addItemWithTitle:@"Application Settings\u2026" action:@selector(appSettings:) keyEquivalent:@"e"];
    keyed([fm addItemWithTitle:@"Settings for All Apps\u2026" action:@selector(allSettings:) keyEquivalent:@""], @"e",
        CMD | OPT);
    [fm addItem:[NSMenuItem separatorItem]];
    [fm addItemWithTitle:@"Search This Mac" action:@selector(searchMac:) keyEquivalent:@"f"];
    keyed([fm addItemWithTitle:@"Patch All…" action:@selector(patchAll:) keyEquivalent:@""], @"p", CMD | SHIFT);
    keyed([fm addItemWithTitle:@"Preference Panes…" action:@selector(openPaneViewer:) keyEquivalent:@""], @"p",
        CMD | OPT);
    keyed([fm addItemWithTitle:@"Behistun Panel" action:@selector(openPanel:) keyEquivalent:@""], @"d", CMD | OPT);
    [fm addItemWithTitle:kSubsystemClassic @"…" action:@selector(openClassic:) keyEquivalent:@""];
    NSMenuItem *pb = [fm addItemWithTitle:@"Show Behistun Panel Button"
                                   action:@selector(togglePanelButton:)
                            keyEquivalent:@""];
    pb.state = showPanelButtonOn() ? NSControlStateValueOn : NSControlStateValueOff;
    NSMenuItem *ap = [fm addItemWithTitle:@"Patch New PowerPC Applications Automatically"
                                   action:@selector(toggleAutoPatch:)
                            keyEquivalent:@""];
    keyed(ap, @"a", CMD | OPT);
    ap.state = [self autoPatchOn] ? NSControlStateValueOn : NSControlStateValueOff;
    keyed([fm addItemWithTitle:@"Behistun Setup…" action:@selector(openSetup:) keyEquivalent:@""], @"s", CMD | SHIFT);
    /* (asks first) */
    keyed([fm addItemWithTitle:@"Uninstall Behistun…" action:@selector(uninstallBehistun:) keyEquivalent:@""], @"u",
        CMD | SHIFT | OPT);
    NSMenuItem *su = [fm addItemWithTitle:@"List Universal Apps"
                                   action:@selector(toggleUniversal:)
                            keyEquivalent:@""];
    keyed(su, @"u", CMD | SHIFT);
    su.state = rlShowUniversal() ? NSControlStateValueOn : NSControlStateValueOff;
    NSMenuItem *rt = [fm addItemWithTitle:@"Sharp Text on Retina Displays (Experimental)"
                                   action:@selector(toggleRetina:)
                            keyEquivalent:@""];
    keyed(rt, @"t", CMD | SHIFT);
    rt.state = [[self behistunDefaults] boolForKey:@"Retina"] ? NSControlStateValueOn : NSControlStateValueOff;
    [fm addItem:[NSMenuItem separatorItem]];
    [fm addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    fileItem.submenu = fm;
    NSMenuItem *editItem = [NSMenuItem new];
    [mb addItem:editItem];
    NSMenu *em = [[NSMenu alloc] initWithTitle:@"Edit"];
    [em addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [em addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
    [em addItem:[NSMenuItem separatorItem]];
    [em addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [em addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [em addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [em addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    editItem.submenu = em;
    NSMenuItem *winItem = [NSMenuItem new];
    [mb addItem:winItem];
    NSMenu *wm = [[NSMenu alloc] initWithTitle:@"Window"];
    [wm addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    keyed([wm addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""], @"z", CMD | CTRL);
    [wm addItem:[NSMenuItem separatorItem]];
    keyed([wm addItemWithTitle:@"Bring All to Front" action:@selector(arrangeInFront:) keyEquivalent:@""], @"f",
        CMD | CTRL);
    winItem.submenu = wm;
    [NSApp setWindowsMenu:wm];
    [NSApp setMainMenu:mb];
}

// ---- list ----
- (RLItem *)addPath:(NSString *)p {
    for (RLItem *i in self.items)
        if ([i.path isEqualToString:p]) return i;
    RLItem *it = itemForPathU(p, YES);  // added by hand: a Universal app is listed too
    // so that a double-click in the Finder asks nothing either
    if (it) {
        [self.items addObject:it];
        clearQuarantine(p, NO);
    }
    return it;
}

// Makes the list anew from the usual folders, the items added by hand and those on disks that aren't mounted.
- (void)rescan:(id)sender {
    NSMutableArray *keep = [NSMutableArray array];
    for (RLItem *i in self.items)
        if ([[NSFileManager defaultManager] fileExistsAtPath:i.path]) [keep addObject:i.path];
    [self.items removeAllObjects];
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableArray *dirs = [NSMutableArray arrayWithObjects:@"/Applications",
        [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"],
        [NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"],
        [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Screen Savers"], @"/Library/Screen Savers", nil];
    // Xcode 3 in a subsystem (Setup), and the Java tools that its folder has links to
    NSArray *own = @[ @"/Library/Behistun/Developer/Applications", @"/Library/Behistun/Leopard/Developer/Applications" ];
    if ([fm fileExistsAtPath:own[1]]) own = [own arrayByAddingObject:@"/Library/Behistun/Leopard/usr/share/java/Tools"];
    for (NSString *xc in own)
        if ([fm fileExistsAtPath:xc]) [dirs addObject:xc];
    if (RLHaveClassic()) {
        for (NSString *v in [fm contentsOfDirectoryAtPath:@"/Volumes" error:nil]) {
            NSString *vp = [@"/Volumes" stringByAppendingPathComponent:v];
            NSNumber *local = nil;
            [[NSURL fileURLWithPath:vp] getResourceValue:&local forKey:NSURLVolumeIsLocalKey error:nil];
            if (local && !local.boolValue) continue;
            NSString *a9 = [vp stringByAppendingPathComponent:@"Applications (Mac OS 9)"];
            if ([fm fileExistsAtPath:a9]) [dirs addObject:a9];
        }
    }
    NSSet *exts = [NSSet setWithArray:@[ @"app", @"pkg", @"mpkg", @"saver" ]];
    for (NSString *d in dirs) {
        NSDirectoryEnumerator *en = [fm enumeratorAtURL:[NSURL fileURLWithPath:d]
                             includingPropertiesForKeys:@[ NSURLIsRegularFileKey ]
                                                options:NSDirectoryEnumerationSkipsHiddenFiles
                                           errorHandler:nil];
        for (NSURL *u in en) {
            NSString *ext = u.pathExtension.lowercaseString;
            if ([exts containsObject:ext]) {
                [en skipDescendants];
                if ([u.path containsString:@"/Applications/Behistun/"]) continue;  // our own launcher apps
                BOOL inDownloads = [d hasSuffix:@"Downloads"];
                if (([ext isEqualToString:@"pkg"] || [ext isEqualToString:@"mpkg"]) && !inDownloads) continue;
                if (rlIsRemoved(u.path)) continue;
                RLItem *it = itemForPathU(u.path, [own containsObject:d] || rlShowUniversal());
                if (it) {
                    [self.items addObject:it];
                    if (!it.macRuns) clearQuarantine(u.path, NO);  // (macOS asks about those that it can open itself)
                }
            } else {
                NSNumber *reg = nil;
                [u getResourceValue:&reg forKey:NSURLIsRegularFileKey error:nil];
                if (reg.boolValue && !rlIsRemoved(u.path) &&
                    (isClassicAPPL(u.path) ||
                        (!ext.length && [fm isExecutableFileAtPath:u.path] && exeKind(u.path) == 2))) {
                    RLItem *it = itemForPath(u.path);  // Classic Mac OS or single-file Carbon app
                    if (it && it.kind == RLKindCFM) [self.items addObject:it];
                } else if (!reg.boolValue && en.level >= 3 && ![own containsObject:d])
                    [en skipDescendants];
            }
        }
    }
    for (NSString *p in keep)
        if (!rlIsRemoved(p)) [self addPath:p];
    // items found by an earlier Search This Mac (still present, disk mounted)
    for (NSString *p in [[NSUserDefaults standardUserDefaults] stringArrayForKey:@"RLFoundItems"]) {
        BOOL have = NO;
        for (RLItem *i in self.items)
            if ([i.path isEqualToString:p]) {
                have = YES;
                break;
            }
        if (!have && !rlIsRemoved(p) && [fm fileExistsAtPath:p]) {
            RLItem *it = itemForPath(p);
            if (it) {
                [self.items addObject:it];
                if (!it.macRuns) clearQuarantine(p, NO);
            }
        }
    }
    for (RLItem *a in rlLoadAway())
        if (!rlIsRemoved(a.path)) [self.items addObject:a];
    rlSaveAway(self.items);
    [self.items sortUsingComparator:rlOrder];
    for (NSString *p in self.children.allValues)
        for (RLItem *i in self.items)
            if ([i.path isEqualToString:p]) i.running = YES;
    [self reloadList];
    [self updateButtons];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tv {
    return self.shown.count;
}

// A row of the list: icon, name, place and status badge.
- (NSView *)tableView:(NSTableView *)tv viewForTableColumn:(NSTableColumn *)col row:(NSInteger)row {
    RLItem *it = self.shown[row];
    NSTableCellView *v = [tv makeViewWithIdentifier:@"row" owner:self];
    NSTextField *badge;
    NSView *pill = nil;
    if (!v) {  // icon, name over where it is, a status badge on the right
        v = [[NSTableCellView alloc] initWithFrame:NSMakeRect(0, 0, 600, 52)];
        v.identifier = @"row";
        NSImageView *iv = [NSImageView new];
        iv.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField *t = [NSTextField labelWithString:@""], *sub = [NSTextField labelWithString:@""];
        t.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
        sub.font = [NSFont systemFontOfSize:11];
        sub.textColor = [NSColor secondaryLabelColor];
        sub.identifier = @"sub";
        t.lineBreakMode = NSLineBreakByTruncatingTail;
        sub.lineBreakMode = NSLineBreakByTruncatingMiddle;
        // the badge: a rounded pill with its label centred in it both ways (a label given the pill's height
        // drew its text at the top)
        pill = [NSView new];
        pill.identifier = @"pill";
        pill.wantsLayer = YES;
        pill.layer.cornerRadius = 9;
        pill.layer.masksToBounds = YES;
        badge = [NSTextField labelWithString:@""];
        badge.identifier = @"badge";
        badge.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
        badge.alignment = NSTextAlignmentCenter;
        [pill addSubview:badge];
        for (NSView *x in @[ t, sub, badge, pill ]) x.translatesAutoresizingMaskIntoConstraints = NO;
        [t setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                    forOrientation:NSLayoutConstraintOrientationHorizontal];
        [sub setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                      forOrientation:NSLayoutConstraintOrientationHorizontal];
        [badge setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];
        for (NSView *x in @[ iv, t, sub, pill ]) [v addSubview:x];
        v.imageView = iv;
        v.textField = t;
        [NSLayoutConstraint activateConstraints:@[
            [iv.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:6],
            [iv.centerYAnchor constraintEqualToAnchor:v.centerYAnchor],
            [iv.widthAnchor constraintEqualToConstant:36],
            [iv.heightAnchor constraintEqualToConstant:36],
            [t.leadingAnchor constraintEqualToAnchor:iv.trailingAnchor constant:10],
            [t.bottomAnchor constraintEqualToAnchor:v.centerYAnchor constant:1],
            [sub.leadingAnchor constraintEqualToAnchor:t.leadingAnchor],
            [sub.topAnchor constraintEqualToAnchor:v.centerYAnchor constant:2],
            [pill.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-10],
            [pill.centerYAnchor constraintEqualToAnchor:v.centerYAnchor],
            [pill.heightAnchor constraintEqualToConstant:20],
            [badge.centerXAnchor constraintEqualToAnchor:pill.centerXAnchor],
            [badge.centerYAnchor constraintEqualToAnchor:pill.centerYAnchor],
            [badge.leadingAnchor constraintEqualToAnchor:pill.leadingAnchor constant:9],
            [badge.trailingAnchor constraintEqualToAnchor:pill.trailingAnchor constant:-9],
            [t.trailingAnchor constraintLessThanOrEqualToAnchor:pill.leadingAnchor constant:-10],
            [sub.trailingAnchor constraintLessThanOrEqualToAnchor:pill.leadingAnchor constant:-10],
        ]];
    } else
        for (NSView *x in v.subviews)
            if ([x.identifier isEqual:@"pill"]) {
                pill = x;
                badge = (NSTextField *)x.subviews.firstObject;
            }
    NSTextField *sub = nil;
    for (NSView *x in v.subviews)
        if ([x.identifier isEqual:@"sub"]) sub = (NSTextField *)x;
    v.textField.stringValue =
        (!it.flat && it.name.stringByDeletingPathExtension.length) ? it.name.stringByDeletingPathExtension : it.name;
    v.imageView.image = it.icon;
    v.toolTip = it.path;
    // second line: what it is, its status in words, where it lives
    NSString *kind = it.kind == RLKindPackage          ? @"Installer Package"
                     : it.kind == RLKindSaver          ? @"Screensaver"
                     : it.kind == RLKindCFM            ? (it.classic ? @"Classic Mac OS App"
                                                                     : (it.flat ? @"Classic Carbon App" : @"Carbon App (CFM)"))
                     : it.kind == RLKindTool           ? @"Tool"
                     : it.universal || it.wasUniversal ? @"Universal App"
                                                       : @"PowerPC App";
    NSString *where = [it.path stringByDeletingLastPathComponent];
    NSString *home = NSHomeDirectory();
    if ([where hasPrefix:home]) where = [@"~" stringByAppendingString:[where substringFromIndex:home.length]];
    NSMutableArray *bits = [NSMutableArray arrayWithObject:kind];
    if (!it.patched && rlReadOnly(it)) [bits addObject:@"Read-Only Disk"];
    if (rlHasSettings(it) && RLSettingsExist(rlSettingsKey(it))) [bits addObject:@"Own Settings"];
    [bits addObject:where];
    sub.stringValue = [bits componentsJoinedByString:@"  ·  "];
    // badge
    NSString *b;
    NSColor *c;
    if (it.running) {
        b = @"Running";
        c = [NSColor systemGreenColor];
    } else if (it.kind == RLKindPackage || it.kind == RLKindSaver) {
        b = @"Install";
        c = [NSColor systemGrayColor];
    }
    // a Universal app says whether it is patched: in place (Patched), through a "(PowerPC)" launcher, or not at all
    else if (it.universal) {
        b = it.patched ? @"Not Patched \u00b7 Launcher" : @"Not Patched";
        c = it.patched ? [NSColor systemPurpleColor] : [NSColor systemGrayColor];
    } else if (it.patched && it.flat) {
        b = @"Launcher";
        c = [NSColor systemBlueColor];
    } else if (it.patched) {
        b = @"Patched";
        c = [NSColor systemGreenColor];
    }
    // (for Mac OS 9 only: nothing to patch)
    else if (it.classic) {
        b = @"";
        c = [NSColor systemGrayColor];
    } else {
        b = @"Not Patched";
        c = [NSColor systemGrayColor];
    }
    pill.hidden = !b.length;
    badge.stringValue = b;
    badge.textColor = c;
    pill.layer.backgroundColor = [c colorWithAlphaComponent:0.15].CGColor;
    return v;
}

- (NSDragOperation)tableView:(NSTableView *)tv
                validateDrop:(id<NSDraggingInfo>)info
                 proposedRow:(NSInteger)row
       proposedDropOperation:(NSTableViewDropOperation)op {
    // documents on a program: opened with it
    if (op == NSTableViewDropOn && [self docsIn:info forRow:row]) return NSDragOperationGeneric;
    [tv setDropRow:-1 dropOperation:NSTableViewDropOn];
    return NSDragOperationCopy;
}

// what is dragged, if it is to be opened with the program in that row (and isn't something for the list)
- (NSArray *)docsIn:(id<NSDraggingInfo>)info forRow:(NSInteger)row {
    if (row < 0 || row >= (NSInteger)self.shown.count) return nil;
    RLItem *it = self.shown[row];
    if (it.kind != RLKindMachO && it.kind != RLKindCFM) return nil;
    NSMutableArray *a = [NSMutableArray array];
    for (NSURL *u in [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                            options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}]) {
        if ([@[ @"app", @"pkg", @"mpkg", @"saver", @"prefpane" ] containsObject:u.pathExtension.lowercaseString] ||
            isClassicAPPL(u.path))
            return nil;
        [a addObject:u.path];
    }
    return a.count ? a : nil;
}

- (BOOL)tableView:(NSTableView *)tv
       acceptDrop:(id<NSDraggingInfo>)info
              row:(NSInteger)row
    dropOperation:(NSTableViewDropOperation)op {
    NSArray *urls = [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                           options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    NSArray *docs = op == NSTableViewDropOn ? [self docsIn:info forRow:row] : nil;
    if (docs) {
        [self launchItem:self.shown[row] docs:docs];
        return YES;
    }
    RLItem *last = nil;
    for (NSURL *u in urls) {
        rlSetRemoved(u.path, NO);
        RLItem *i = [self addPath:u.path];
        if (i) last = i;
    }
    [self reloadList];
    if (last && [self.shown indexOfObject:last] != NSNotFound)
        [tv selectRowIndexes:[NSIndexSet indexSetWithIndex:[self.shown indexOfObject:last]] byExtendingSelection:NO];
    else if (urls.count)
        self.info.stringValue = @"Not a PowerPC Application";
    return YES;
}

- (void)tableSel:(NSNotification *)n {
    [self updateButtons];
}

- (RLItem *)sel {
    NSInteger r = self.table.selectedRow;
    return r >= 0 && r < (NSInteger)self.shown.count ? self.shown[r] : nil;
}

// Enables, shows and names the buttons for the selected item.
- (void)updateButtons {
    RLItem *it = [self sel];
    BOOL ok = it && self.root;
    self.openB.enabled = ok;
    self.openB.title = (it.kind == RLKindPackage || it.kind == RLKindSaver) ? @"Install" : @"Open";
    // (a Universal app with only 32-bit Intel code is patched like a PowerPC one: macOS runs no i386 code; one
    //  that has a "(PowerPC)" launcher shows Remove instead)
    self.patchB.enabled = ok && (it.kind == RLKindMachO || it.kind == RLKindCFM) && !it.patched && !it.classic;
    // Patch or Unpatch, whichever applies (neither on a read-only disk, or for an app that macOS opens itself: Open or
    // Make Launcher)
    self.patchB.hidden =
        (it && it.patched) || (it && rlReadOnly(it)) || it.macRuns || it.kind == RLKindPackage || it.kind == RLKindSaver;
    self.unpatchB.hidden = !(it && it.patched);
    self.launcherB.hidden =
        it && (it.patched || it.kind == RLKindPackage || it.kind == RLKindSaver || it.kind == RLKindTool);
    self.patchAllB.enabled = self.root && !self.searching;
    self.searchB.enabled = !self.searching;
    self.unpatchB.enabled = ok && it.patched;
    self.unpatchB.title = it.universal || it.classic ? @"Remove" : @"Unpatch";
    self.unpatchB.toolTip = it.universal ? @"Move this app's PowerPC launcher to the Trash"
                            : it.classic ? @"Move this app's launcher to the Trash"
                                         : nil;
    self.launcherB.toolTip =
        it.universal
            ? @"A Universal app patched with the launcher will always run its PowerPC version, since Behistun does not support 32-bit Intel applications (at the moment)."
            : @"Make a separate launcher app in ~/Applications/Behistun and leave the original app unchanged.";
    self.launcherB.enabled =
        ok && (it.kind == RLKindMachO || it.kind == RLKindCFM) && !it.patched && (!it.flat || it.classic);
    self.logB.enabled = it != nil;
    if (it && !self.searching)
        self.info.stringValue = it.path;
    else if (!self.searching)
        self.info.stringValue = self.root ? @"Select an app to open or add more." : @"Behistun is not set up yet.";
}

// ---- actions ----
- (NSString *)logFor:(RLItem *)it {  // a Universal app's PowerPC runs log as "<name> (PowerPC).log", like its launcher
    // only ".app" goes ("Build-a-lot 3 v1.1" keeps its ".1", as mkwrapper.sh names the log)
    NSString *n = it.name;
    if ([n.pathExtension.lowercaseString isEqualToString:@"app"]) n = n.stringByDeletingPathExtension;
    if (it.universal) n = [n stringByAppendingString:@" (PowerPC)"];
    return [[NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/Behistun"]
        stringByAppendingPathComponent:[n stringByAppendingPathExtension:@"log"]];
}

- (void)fail:(NSString *)msg detail:(NSString *)d {
    NSAlert *a = [NSAlert new];
    a.messageText = msg;
    a.informativeText = d ?: @"";
    [a beginSheetModalForWindow:self.win completionHandler:nil];
}

- (void)openPath:(NSString *)p {
    // dropped on the Dock icon
    if ([self isDiscImage:p]) {
        [self mountDiscImagePath:p];
        return;
    }
    if ([p.pathExtension caseInsensitiveCompare:@"prefPane"] == NSOrderedSame) {
        [[self paneList] launchPane:p];
        return;
    }
    rlSetRemoved(p, NO);
    RLItem *it = [self addPath:p];
    // native only: let the system open it
    if (!it) {
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:p]];
        return;
    }
    [self reloadList];
    [self launchItem:it];
}

// Safari's "downloaded from the Internet" mark (com.apple.quarantine), taken off an item and everything in it
// before it is opened: macOS would otherwise ask "Are you sure you want to open it?" for a program the user
// has already chosen to open here (Build-a-lot 2 from its .dmg). Its wrapper app too, if it has one.
static void clearQuarantine(NSString *p, BOOL always) {  // always: also when the item itself carries no mark
    const char *q = "com.apple.quarantine";
    if (!p.length) return;
    if (!always && getxattr(p.fileSystemRepresentation, q, 0, 0, 0, XATTR_NOFOLLOW) < 0) return;
    removexattr(p.fileSystemRepresentation, q, XATTR_NOFOLLOW);
    BOOL dir = NO;
    if (![[NSFileManager defaultManager] fileExistsAtPath:p isDirectory:&dir] || !dir) return;
    NSDirectoryEnumerator *e =
        [[NSFileManager defaultManager] enumeratorAtURL:[NSURL fileURLWithPath:p]
                             includingPropertiesForKeys:nil
                                                options:0
                                           errorHandler:^BOOL(NSURL *u, NSError *err) { return YES; }];
    for (NSURL *u in e) removexattr(u.fileSystemRepresentation, q, XATTR_NOFOLLOW);
}

- (void)needsMacOSX:(NSString *)name {
    [self needs:RLSubMacOSX name:name];
}

- (void)needs:(RLSub)sub name:(NSString *)name {
    NSAlert *a = [NSAlert new];
    a.messageText = [NSString stringWithFormat:@"“%@” needs %@", name, kSubNames[sub]];
    a.informativeText = [NSString stringWithFormat:
            @"That subsystem is not installed on this Mac. You need a %@ installation disc, or a disc image of one, to install it.",
        sub == RLSubLeopard   ? @"Mac OS X 10.5 Leopard"
        : sub == RLSubClassic ? @"Mac OS X 10.4 Tiger"
                              : @"Mac OS X 10.6 Snow Leopard"];
    [a addButtonWithTitle:@"Open Setup"];
    [a addButtonWithTitle:@"Cancel"];
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn) return;
                [self openSetup:nil];
                if (sub != RLSubClassic) [[RLSetup shared] showMacOSX:sub == RLSubLeopard];
              }];
}

// the item's Mac OS 9 disk, if it isn't mounted
// ponytail: waits for it (a second or two), a thread if disks turn up that take longer
- (void)mountFor:(RLItem *)it {
    int st;
    if (rlDiskAway(it.path))
        runCapture(
            @[
                @"/bin/sh",
                [self.root stringByAppendingPathComponent:@"native/" kSubsystemClassic
                                                          @".app/Contents/Resources/classic-setup"],
                @"mount", it.path
            ],
            &st);
}

- (void)launchItem:(RLItem *)it {
    [self launchItem:it docs:@[]];
}

// Opens an item with documents: a patched app through macOS, a package or screen saver with its installer, anything
// else with the behistun command.
- (void)launchItem:(RLItem *)it docs:(NSArray *)docs {
    if (!self.root) return;
    [self mountFor:it];
    if (!it.classic && !rlSubsInstalled(it).count) {
        [self needs:rlSubsFor(it).firstObject.integerValue name:it.name];
        return;
    }
    clearQuarantine(it.path, YES);
    if (it.patched && (it.flat || it.universal)) clearQuarantine(wrapperOf(it), YES);
    if (it.patched) {
        NSString *a = (it.flat || it.universal) ? wrapperOf(it) : it.path;
        if (!docs.count) {
            rlOpenApp(a);
            return;
        }
        NSMutableArray *u = [NSMutableArray array];
        for (NSString *d in docs) [u addObject:[NSURL fileURLWithPath:d]];
        [[NSWorkspace sharedWorkspace] openURLs:u
                           withApplicationAtURL:[NSURL fileURLWithPath:a]
                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                              completionHandler:nil];
        return;
    }
    NSArray *argv;
    NSString *tools = [self.root stringByAppendingPathComponent:@"tools"];
    switch (it.kind) {
    case RLKindPackage: {
        // A bundle-style package (.pkg or .mpkg folder: iLife '09, iWork '09, Adobe's): macOS 27's
        // Installer refuses them all ("incompatible with this version of macOS"). Snow Leopard's own
        // Installer opens them through Behistun when it is in the 10.6 tree; flat packages still go
        // to this Mac's Installer (ppc_pkg_install.sh wraps their PowerPC-only scripts).
        BOOL isDir = NO;
        if ([[NSFileManager defaultManager] fileExistsAtPath:it.path isDirectory:&isDir] && isDir &&
            [[NSFileManager defaultManager]
                fileExistsAtPath:[tools stringByAppendingPathComponent:@"mpkg_install.py"]]) {
            [self installBundlePackage:it];
            return;
        }
        argv = @[ @"/bin/bash", [tools stringByAppendingPathComponent:@"ppc_pkg_install.sh"], it.path ];
        break;
    }
    case RLKindSaver:
        argv = @[ RLPython(self.root), [tools stringByAppendingPathComponent:@"install_saver.py"], it.path ];
        break;
    default:
        argv = @[ [self.root stringByAppendingPathComponent:@"behistun"], it.path ];
        argv = [argv arrayByAddingObjectsFromArray:docs];
    }
    pid_t pid = spawnLogged(argv, [self logFor:it], @{@"OAH_LAUNCHED_BY" : @"BehistunLauncher"});
    if (pid <= 0) {
        [self fail:@"Could not start Behistun" detail:argv[0]];
        return;
    }
    self.children[@(pid)] = it.path;
    it.running = YES;
    [self reloadList];
}

// A bundle-style package (.pkg/.mpkg folder: iLife '09, iWork '09, Adobe's): macOS 27's Installer
// refuses them all. tools/mpkg_install.py decides the components as Snow Leopard's Installer would
// (the distribution's own scripts) and installs them with the installer shim. The list is shown
// first; then macOS asks for an administrator's password (its own dialog) and the install runs
// as root, its output in the item's log (Show Log).
- (void)installBundlePackage:(RLItem *)it {
    RLInstallWindow *existing = self.installs[it.path];
    if (existing && existing.running) {
        [existing show];
        return;
    }
    NSString *tools = [self.root stringByAppendingPathComponent:@"tools"];
    NSString *py = RLPython(self.root), *tool = [tools stringByAppendingPathComponent:@"mpkg_install.py"];
    int st = 0;
    NSString *plan = runCapture(@[ py, tool, it.path, @"--dry-run" ], &st);
    NSAlert *a = [NSAlert new];
    a.messageText = st == 0 ? [NSString stringWithFormat:@"Install %@?", it.name]
                            : [NSString stringWithFormat:@"%@ cannot be installed", it.name];
    a.informativeText = plan.length > 3000 ? [[plan substringToIndex:3000] stringByAppendingString:@"\n…"] : plan;
    if (st != 0) {
        [a beginSheetModalForWindow:self.win completionHandler:nil];
        return;
    }
    [a addButtonWithTitle:@"Install"];
    [a addButtonWithTitle:@"Cancel"];
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn) return;
                NSString *log = [self logFor:it];
                NSString * (^q)(NSString *) = ^NSString *(
                    NSString *s) {  // single-quoted for sh, then escaped for AppleScript
                  NSString *sh = [NSString stringWithFormat:@"'%@'", [s stringByReplacingOccurrencesOfString:@"'"
                                                                                                  withString:@"'\\''"]];
                  return [[sh stringByReplacingOccurrencesOfString:@"\\" withString:@"\\\\"]
                      stringByReplacingOccurrencesOfString:@"\""
                                                withString:@"\\\""];
                };
                // launchctl asuser: as root, but in this user's session. Started straight from the
                // authorization helper, the first Intel program to run under Rosetta 2 (the packages' perl
                // InstallationCheck, iLife '09) waited forever for its translation: the Rosetta service is
                // the session's.
                NSString *cancelFile = [NSString stringWithFormat:@"%@/.cancel-%@",
                    [log stringByDeletingLastPathComponent], [NSUUID UUID].UUIDString];
                [[NSFileManager defaultManager] removeItemAtPath:cancelFile error:nil];
                // Run the installer in its own background job and watch for cancelFile (created if the user
                // closes the installation window) so the root installer tree stops cleanly without a second prompt.
                NSString *cmd = [NSString stringWithFormat:
                        @"set -m; /bin/launchctl asuser %u %@ %@ %@ >> %@ 2>&1 & P=$!; "
                         "while kill -0 $P 2>/dev/null; do "
                         "if [ -e %@ ]; then "
                         "kill -TERM -$P $P 2>/dev/null; pkill -TERM -P $P 2>/dev/null; sleep 0.5; "
                         "kill -KILL -$P $P 2>/dev/null; pkill -KILL -P $P 2>/dev/null; rm -f %@; exit 130; "
                         "fi; sleep 0.3; "
                         "done; wait $P",
                    getuid(), q(py), q(tool), q(it.path), q(log), q(cancelFile), q(cancelFile)];
                NSString *as = [NSString stringWithFormat:@"do shell script \"%@\" with administrator privileges", cmd];
                pid_t pid = spawnLogged(
                    @[ @"/usr/bin/osascript", @"-e", as ], log, @{@"OAH_LAUNCHED_BY" : @"BehistunLauncher"});
                if (pid <= 0) {
                    [self fail:@"Could not start the installation" detail:it.path];
                    return;
                }
                self.children[@(pid)] = it.path;
                it.running = YES;
                [self reloadList];
                // the progress in a Behistun Installation window (its log as it grows, and the end said there)
                RLInstallWindow *iw = [self installWindowFor:it log:log running:YES];
                iw.childPid = pid;
                iw.cancelFile = cancelFile;
                iw.onCancel = ^(RLInstallWindow *w) {
                  if (w.cancelFile.length)
                      [@"cancel" writeToFile:w.cancelFile atomically:YES encoding:NSUTF8StringEncoding error:nil];
                  if (w.childPid > 0) kill(w.childPid, SIGTERM);
                };
                self.info.stringValue = [NSString stringWithFormat:@"Installing %@…", it.name];
              }];
}

- (RLInstallWindow *)installWindowFor:(RLItem *)it log:(NSString *)log running:(BOOL)running {
    if (!self.installs) self.installs = [NSMutableDictionary dictionary];
    RLInstallWindow *old = self.installs[it.path];
    if (old) {
        old.onClose = nil;
        [old.timer invalidate];
        [old.window orderOut:nil];
    }
    RLInstallWindow *iw = [[RLInstallWindow alloc] initWithName:it.name log:log icon:it.icon running:running];
    __weak RLController *me = self;
    NSString *key = it.path;
    iw.onClose = ^(RLInstallWindow *w) {
      if (me.installs[key] == w) [me.installs removeObjectForKey:key];
    };
    self.installs[key] = iw;
    [iw show];
    return iw;
}

- (void)openItem:(id)sender {
    RLItem *it = [self sel];
    if (it) [self launchItem:it];
}

// Notices which of the programs started from here have ended, and shows how an installation went.
- (void)reap:(NSTimer *)t {
    BOOL changed = NO;
    for (NSNumber *k in self.children.allKeys) {
        int st;
        pid_t r = waitpid(k.intValue, &st, WNOHANG);
        if (r == k.intValue || (r < 0 && errno == ECHILD)) {
            NSString *p = self.children[k];
            [self.children removeObjectForKey:k];
            killpg(k.intValue, SIGTERM);  // anything the app left running in its process group
            NSMutableArray *all = [self.items mutableCopy];
            [all addObjectsFromArray:self.transient];
            for (RLItem *i in all)
                if ([i.path isEqualToString:p]) {
                    i.running = NO;
                    RLInstallWindow *iw = i.kind == RLKindPackage ? self.installs[i.path] : nil;
                    if (iw && iw.running) {  // (a bundle package: its Installation window says how it ended)
                        [iw finishedWithStatus:WIFEXITED(st) ? WEXITSTATUS(st) : 1];
                        self.info.stringValue =
                            [NSString stringWithFormat:@"%@: %@", i.name, iw.titleLabel.stringValue];
                    } else if (i.kind == RLKindSaver || i.kind == RLKindPackage) {
                        NSString *log = [NSString stringWithContentsOfFile:[self logFor:i]
                                                                  encoding:NSUTF8StringEncoding
                                                                     error:nil];
                        NSArray *lines = [log componentsSeparatedByString:@"\n"];
                        NSString *lastLine = @"";
                        for (NSString *l in lines.reverseObjectEnumerator)
                            if (l.length) {
                                lastLine = l;
                                break;
                            }
                        [self fail:(WIFEXITED(st) && WEXITSTATUS(st) == 0) ? @"Installed" : @"Install failed"
                            detail:lastLine];
                    }
                }
            for (RLItem *i in [self.transient copy])
                if ([i.path isEqualToString:p]) [self.transient removeObject:i];
            changed = YES;
        }
    }
    if (changed) {
        [self reloadList];
        if (!self.children.count && !self.win.isVisible) [NSApp terminate:nil];
    }
}

- (NSString *)patchCommandOutput:(RLItem *)it status:(int *)st {
    if (it.flat)  // a single file can't carry a launcher inside it: make one in ~/Applications/Behistun
        return runCapture(@[ @"/bin/bash", [self.root stringByAppendingPathComponent:@"mkwrapper.sh"], it.path ], st);
    return runCapture(
        @[ RLPython(self.root), [self.root stringByAppendingPathComponent:@"behistun_patch.py"], it.path ], st);
}

- (NSString *)patchedStatus:(RLItem *)it {
    return it.flat ? @"Launcher in ~/Applications/Behistun" : it.wasUniversal ? @"Universal, patched" : @"Patched";
}

- (void)patchItem:(id)sender {
    RLItem *it = [self sel];
    if (!it) return;
    [self mountFor:it];
    // (its tools run in it)
    if (!it.flat && !RLHaveMacOSX() && !RLHaveLeopard()) {
        [self needsMacOSX:it.name];
        return;
    }
    int st = 0;
    NSString *out = [self patchCommandOutput:it status:&st];
    if (st) {
        [self fail:@"This app could not be patched"
            detail:
                [out stringByAppendingString:
                        @"\nUse Launcher Instead (Creates a separate launcher app rather than modifying the original)"]];
        return;
    }
    if (it.universal) it.wasUniversal = YES;
    it.patched = YES;
    it.universal = NO;
    it.status = [self patchedStatus:it];
    [self reloadList];
    [self updateButtons];
}

// Unpatch or Remove: restores the application, or moves its separate launcher to the Trash.
- (void)unpatchItem:(id)sender {
    RLItem *it = [self sel];
    if (!it) return;
    if (it.universal) {
        [[NSWorkspace sharedWorkspace] recycleURLs:@[ [NSURL fileURLWithPath:wrapperOf(it)] ]
                                 completionHandler:^(NSDictionary *m, NSError *e) {
                                   dispatch_async(dispatch_get_main_queue(), ^{
                                     it.patched = [[NSFileManager defaultManager] fileExistsAtPath:wrapperOf(it)];
                                     it.status = universalStatus(it.path);
                                     [self reloadList];
                                     [self updateButtons];
                                   });
                                 }];
        return;
    }
    if (it.flat) {
        [[NSWorkspace sharedWorkspace] recycleURLs:@[ [NSURL fileURLWithPath:wrapperFor(it.path)] ]
                                 completionHandler:nil];
        it.patched = NO;
        it.status = @"PowerPC (Classic Carbon)";
        [self reloadList];
        [self updateButtons];
        return;
    }
    int st = 0;
    NSString *out = runCapture(
        @[
            RLPython(self.root), [self.root stringByAppendingPathComponent:@"behistun_patch.py"], @"--unpatch", it.path
        ],
        &st);
    if (st) {
        [self fail:@"The app could not be restored." detail:out];
        return;
    }
    it.patched = NO;
    it.status = it.kind == RLKindCFM ? @"PowerPC (Carbon CFM)" : @"PowerPC";
    // (a Universal app is one again)
    {
        RLItem *n = itemForPathU(it.path, YES);
        if (n) {
            it.universal = n.universal;
            it.wasUniversal = NO;
            it.patched = n.patched;
            it.status = n.status;
        }
    }
    [self reloadList];
    [self updateButtons];
}

// ---- Uninstall Behistun…: the patched apps restored, then ROOT/uninstall.sh as root (one password), then
// the launcher apps folder to the Trash; Behistun Downloads (Apple's packages) and documents stay ----
- (void)uninstallBehistun:(id)sender {
    NSAlert *a = [NSAlert new];
    a.messageText = @"Uninstall Behistun…";
    a.informativeText =
        @"Behistun and its associated files will be removed from this Mac. Apps that have been patched will be restored to their original state. Previously downloaded files will remain in ~/Behistun Downloads.";
    a.alertStyle = NSAlertStyleWarning;
    [a addButtonWithTitle:@"Uninstall"];
    [a addButtonWithTitle:@"Cancel"];
    a.buttons.firstObject.hasDestructiveAction = YES;
    NSPopUpButton *what = nil;
    NSMutableArray<NSNumber *> *subs = [NSMutableArray array];  // what the pop-up menu lists after Everything
    for (NSInteger i = RLSubMacOSX; i <= RLSubClassic; i++)
        if (rlHaveSub(i)) [subs addObject:@(i)];
    if (subs.count > 1) {
        what = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 400, 26) pullsDown:NO];
        [what addItemWithTitle:@"Everything"];
        for (NSNumber *n in subs) [what addItemWithTitle:[@"Only " stringByAppendingString:kSubNames[n.integerValue]]];
        a.accessoryView = what;
    }
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn || !self.root) return;
                // -1: everything
                NSInteger only =
                    what && what.indexOfSelectedItem ? subs[what.indexOfSelectedItem - 1].integerValue : -1;
                NSMutableArray *failed = [NSMutableArray array];
                for (RLItem *it in [self.items copy]) {
                    if ((only >= 0 && (only == RLSubClassic || (only == RLSubMacOSX && RLHaveLeopard()) ||
                                          (only == RLSubLeopard && RLHaveMacOSX()))) ||
                        !(RLHaveMacOSX() || RLHaveLeopard()) || !it.patched || it.universal || it.flat ||
                        !bundleIsPatched(it.path))
                        continue;
                    int st = 0;
                    runCapture(
                        @[
                            RLPython(self.root), [self.root stringByAppendingPathComponent:@"behistun_patch.py"],
                            @"--unpatch", it.path
                        ],
                        &st);
                    if (st) [failed addObject:it.name];
                }
                BOOL shared = [self.root isEqualToString:@"/Library/Behistun"];
                NSString *un = [self.root stringByAppendingPathComponent:@"uninstall.sh"];
                NSString *cmd = shared ? [NSString stringWithFormat:@"/bin/bash '%@' --system --yes", un]
                                       : [NSString stringWithFormat:@"/bin/bash '%@' --root '%@' --yes", un, self.root];
                if (only >= 0)
                    cmd = [cmd
                        stringByAppendingString:@[ @" --only macosx", @" --only leopard", @" --only classic" ][only]];
                NSDictionary *err = nil;
                if (shared)
                    [[[NSAppleScript alloc] initWithSource:
                            [NSString stringWithFormat:
                                    @"do shell script \"%@ > /tmp/BehistunUninstall.log 2>&1\" with prompt \"Behistun Launcher removes Behistun from this Mac.\" with administrator privileges",
                                cmd]] executeAndReturnError:&err];
                else {
                    int st = 0;
                    runCapture(@[ @"/bin/bash", @"-c", cmd ], &st);
                    if (st) err = @{@"status" : @(st)};
                }
                if ([err[NSAppleScriptErrorNumber] integerValue] == -128) return;  // password dialog cancelled
                if (err) {
                    [self fail:@"Behistun could not be uninstalled." detail:@"See /tmp/BehistunUninstall.log."];
                    return;
                }
                if (only >= 0) {
                    [self refreshBanner];
                    [self fail:[kSubNames[only] stringByAppendingString:@" is uninstalled."]
                        detail:
                            only == RLSubClassic
                                ? @"Your Mac OS 9 and its files were kept in Library/Application Support/" kSubsystemClassic
                                   " in your home folder."
                                : nil];
                    return;
                }
                NSString *apps = shared ? @"/Applications/Behistun"
                                        : [NSHomeDirectory() stringByAppendingPathComponent:@"Applications/Behistun"];
                if ([[NSFileManager defaultManager] fileExistsAtPath:apps])
                    [[NSWorkspace sharedWorkspace] recycleURLs:@[ [NSURL fileURLWithPath:apps] ] completionHandler:nil];
                NSAlert *d = [NSAlert new];
                d.messageText = @"Behistun is uninstalled.";
                d.informativeText =
                    failed.count
                        ? [NSString stringWithFormat:
                                  @"These apps could not be restored and still start through Behistun's stub: %@. Reinstall them from their originals.",
                              [failed componentsJoinedByString:@", "]]
                        : @"Behistun Launcher quits now.";
                [d runModal];
                [NSApp terminate:nil];
              }];
}

- (void)makeLauncher:(id)sender {
    RLItem *it = [self sel];
    if (!it) return;
    [self mountFor:it];
    int st = 0;
    NSString *out =
        runCaptureEnv(@[ @"/bin/bash", [self.root stringByAppendingPathComponent:@"mkwrapper.sh"], it.path ],
            it.universal ? @{@"RL_PPC_COPY" : @"1"} : nil, &st);
    if (st) {
        [self fail:@"Could not make a launcher" detail:out];
        return;
    }
    NSString *w = wrapperOf(it);
    if (it.universal || it.flat) {
        it.patched = YES;
        it.status = it.flat ? [self patchedStatus:it] : universalStatus(it.path);
        [self reloadList];
        [self updateButtons];
    }
    [[NSWorkspace sharedWorkspace] selectFile:w inFileViewerRootedAtPath:@""];
}

// ---- Preference panes (the window is RLPanes, above) ----
- (RLPanes *)paneList {
    if (!self.panes) {
        self.panes = [RLPanes new];
        __weak RLController *me = self;
        self.panes.root = ^NSString * { return me.root ?: RLRoot(); };
    }
    return self.panes;
}

- (void)showAbout:(id)sender {
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.alignment = NSTextAlignmentCenter;
    NSAttributedString *credits = [[NSAttributedString alloc]
        initWithString:@"https://github.com/pf67j9nwfh-web/Behistun"
            attributes:@{
                NSLinkAttributeName : [NSURL URLWithString:@"https://github.com/pf67j9nwfh-web/Behistun"],
                NSFontAttributeName : [NSFont systemFontOfSize:11],
                NSParagraphStyleAttributeName : ps
            }];
    [NSApp orderFrontStandardAboutPanelWithOptions:@{NSAboutPanelOptionCredits : credits}];
}

- (void)openGitHub:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://github.com/pf67j9nwfh-web/Behistun"]];
}

- (void)openLatestRelease:(id)sender {
    [[NSWorkspace sharedWorkspace]
        openURL:[NSURL URLWithString:@"https://github.com/pf67j9nwfh-web/Behistun/releases/latest"]];
}

- (void)checkForUpdates:(id)sender {
    [[BHUpdater sharedUpdater] checkForUpdatesManual:sender];
}

- (void)toggleAutoUpdates:(NSMenuItem *)m {
    BOOL on = ![[BHUpdater sharedUpdater] autoCheckEnabled];
    [[BHUpdater sharedUpdater] setAutoCheckEnabled:on];
    m.state = on ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)openPaneViewer:(id)sender {
    [[self paneList] show];
}

- (void)openNative:(NSString *)name {  // one of Behistun's own apps, in ROOT/native
    NSArray<NSString *> *cands = @[
        [self.root ?: @"/Library/Behistun" stringByAppendingFormat:@"/native/%@.app", name],
        [NSString stringWithFormat:@"/Library/Behistun/native/%@.app", name],
        [NSString stringWithFormat:@"/Applications/%@.app", name],
    ];
    for (NSString *p in cands) {
        if ([[NSFileManager defaultManager] fileExistsAtPath:p]) {
            [[NSWorkspace sharedWorkspace] openApplicationAtURL:[NSURL fileURLWithPath:p]
                                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                                              completionHandler:nil];
            return;
        }
    }
    [self fail:[name stringByAppendingString:@" not found"]
        detail:[NSString stringWithFormat:@"Reinstall Behistun to install %@.", name]];
}

- (void)openPanel:(id)sender {
    [self openNative:@"Behistun Panel"];
}

// opens its Setup when there is no Mac OS 9 yet
- (void)openClassic:(id)sender {
    [self openNative:kSubsystemClassic];
}

- (void)togglePanelButton:(NSMenuItem *)m {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    BOOL on = !showPanelButtonOn();
    [ud setBool:on forKey:@"ShowPanelButton"];
    [ud synchronize];
    m.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    [self showTool:kTBPanel on:on after:@[ kTBPanes ]];
}

// puts a toolbar button after the last of those, or takes it away
- (void)showTool:(NSToolbarItemIdentifier)ident on:(BOOL)on after:(NSArray *)before {
    NSToolbar *tb = self.win.toolbar;
    NSArray *ids = [tb.items valueForKey:@"itemIdentifier"];
    NSUInteger idx = ids ? [ids indexOfObject:ident] : NSNotFound, at = 0;
    if (on && ids && idx == NSNotFound) {
        for (NSString *b in before) {
            NSUInteger k = [ids indexOfObject:b];
            if (k != NSNotFound) at = MAX(at, k + 1);
        }
        [tb insertItemWithItemIdentifier:ident atIndex:at];
    } else if (!on && idx != NSNotFound) {
        [tb removeItemAtIndex:idx];
    }
}

- (void)showLog:(id)sender {
    RLItem *it = [self sel];
    if (!it) return;
    NSString *l = [self logFor:it];
    if (![[NSFileManager defaultManager] fileExistsAtPath:l]) {
        [self fail:@"No log yet" detail:@"Open the item once; its output is kept in ~/Library/Logs/Behistun."];
        return;
    }
    if (it.kind == RLKindPackage) {  // a package's install: in its Behistun Installation window
        RLInstallWindow *iw = self.installs[it.path];
        if (iw)
            [iw show];
        else
            [self installWindowFor:it log:l running:NO];
        return;
    }
    rlOpenInConsole(l);
}

// ---- Search This Mac ----
static BOOL rlSkipDir(NSString *path, NSString *root) {
    NSString *h = NSHomeDirectory();
    // the guest tree
    if (root && ([path isEqualToString:root] || [path hasPrefix:[root stringByAppendingString:@"/"]])) return YES;
    NSString *last = path.lastPathComponent;
    if ([last hasPrefix:@"."]) return YES;
    // bundle internals and data stores never hold apps worth listing
    static NSSet *skipExt;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      skipExt = [NSSet setWithArray:@[
          @"framework", @"bundle", @"lproj", @"plugin", @"kext", @"xpc", @"component", @"appex", @"photoslibrary",
          @"photolibrary", @"musiclibrary", @"tvlibrary", @"noindex", @"xcarchive", @"sdk", @"platform", @"dSYM",
          @"nib", @"xib", @"pbproj", @"xcodeproj", @"docset", @"git", @"svn", @"rtfd", @"localized"
      ]];
    });
    if ([skipExt containsObject:path.pathExtension]) return YES;
    if ([last isEqualToString:@"node_modules"] || [last isEqualToString:@"site-packages"]) return YES;
    // this project's own checkout (the importer app in import/sl must stay unmodified)
    if ([last isEqualToString:@"import"] &&
        [[NSFileManager defaultManager] fileExistsAtPath:[path stringByAppendingPathComponent:@"sl/export_from_sl.sh"]])
        return YES;
    for (NSString *x in @[
             [h stringByAppendingPathComponent:@"Library"], [h stringByAppendingPathComponent:@".Trash"],
             [h stringByAppendingPathComponent:@"Applications/Behistun"], @"/Applications/Behistun",
             @"/Library/Behistun", @"/Volumes/Recovery"
         ])
        if ([path isEqualToString:x] || [path hasPrefix:[x stringByAppendingString:@"/"]]) return YES;
    // system folders, on the boot disk and on every other mounted disk
    NSString *rel = path;
    if ([path hasPrefix:@"/Volumes/"]) {
        NSArray *c = path.pathComponents;  // "/", "Volumes", name, ...
        if (c.count <= 3) return NO;
        rel = [@"/"
            stringByAppendingString:[[c subarrayWithRange:NSMakeRange(3, c.count - 3)] componentsJoinedByString:@"/"]];
    }
    static NSSet *sysTop;
    static dispatch_once_t once2;
    dispatch_once(&once2, ^{
      sysTop = [NSSet setWithArray:@[
          @"System", @"System Folder", @"private", @"usr", @"bin", @"sbin", @"dev", @"cores", @"opt", @"etc", @"var",
          @"tmp", @"Network", @".vol", @"Volumes", @"Library", @"sw", @"Developer"
      ]];
    });
    NSArray *rc = rel.pathComponents;  // "/", top, ...
    if (rc.count >= 2 && [sysTop containsObject:rc[1]]) {
        // /Library keeps the place screen savers live
        if ([rc[1] isEqualToString:@"Library"]) {
            if (rc.count == 2) return NO;
            return ![rc[2] isEqualToString:@"Screen Savers"];
        }
        return YES;
    }
    if (rc.count >= 4 && [rc[1] isEqualToString:@"Users"] && [rc[3] isEqualToString:@"Library"]) return YES;
    return NO;
}

// Looks for PowerPC programs on the whole Mac, with Spotlight and then through the folders, in the background, and
// adds those that are new.
- (void)searchMac:(id)sender {
    if (self.searching) return;
    self.searching = YES;
    [self.spinner startAnimation:nil];
    self.searchInfo.stringValue = @"Searching…";
    [self updateButtons];
    NSString *root = self.root;
    NSUInteger before = self.items.count;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      NSMutableOrderedSet *cands = [NSMutableOrderedSet orderedSet];
      __block NSUInteger checked = 0;
      // 1. Spotlight knows the architectures of indexed applications and bundles
      NSTask *t = [NSTask new];
      t.launchPath = @"/usr/bin/mdfind";
      t.arguments =
          @[ @"kMDItemExecutableArchitectures == \"ppc*\" || kMDItemContentType == \"com.apple.application-file\"" ];
      NSPipe *pipe = [NSPipe pipe];
      t.standardOutput = pipe;
      t.standardError = [NSFileHandle fileHandleWithNullDevice];
      @try {
          [t launch];
      } @catch (NSException *e) { t = nil; }
      if (t) {
          NSData *d = [pipe.fileHandleForReading readDataToEndOfFile];
          [t waitUntilExit];
          for (NSString *l in
              [[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] componentsSeparatedByString:@"\n"]) {
              NSString *ext = l.pathExtension.lowercaseString;
              if (([@[ @"app", @"saver", @"wdgt" ] containsObject:ext] || (l.length && !ext.length)) &&
                  !rlSkipDir(l, root))
                  [cands addObject:l];
          }
      }
      // 2. folder scan: finds Classic Carbon (CFM) apps and unindexed disks too
      NSMutableArray *roots = [NSMutableArray arrayWithObjects:@"/Applications", NSHomeDirectory(), nil];
      for (NSString *v in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:@"/Volumes" error:nil]) {
          NSString *vp = [@"/Volumes" stringByAppendingPathComponent:v];
          if ([[[NSFileManager defaultManager] destinationOfSymbolicLinkAtPath:vp error:nil] isEqualToString:@"/"])
              continue;
          // network shares are slow to walk and are not where apps are installed; add them with Add… if needed
          NSNumber *local = nil;
          [[NSURL fileURLWithPath:vp] getResourceValue:&local forKey:NSURLVolumeIsLocalKey error:nil];
          if (local && !local.boolValue) continue;
          [roots addObject:vp];
      }
      NSSet *exts = [NSSet setWithArray:@[ @"app", @"saver", @"wdgt", @"pkg", @"mpkg" ]];
      for (NSString *r in roots) {
          NSDirectoryEnumerator *en = [[NSFileManager defaultManager]
                         enumeratorAtURL:[NSURL fileURLWithPath:r]
              includingPropertiesForKeys:@[
                  NSURLIsDirectoryKey, NSURLIsRegularFileKey, NSURLIsExecutableKey, NSURLFileSizeKey
              ]
                                 options:0
                            errorHandler:^BOOL(NSURL *u, NSError *e) { return YES; }];
          for (NSURL *u in en) {
              NSString *pth = u.path;
              if (rlSkipDir(pth, root) || en.level > 9) {
                  [en skipDescendants];
                  continue;
              }
              NSString *ext = pth.pathExtension.lowercaseString;
              if (![exts containsObject:ext]) {  // Classic Mac OS apps (APPL) and single-file Carbon apps (PEF)
                  NSNumber *reg = nil, *x = nil, *sz = nil;
                  [u getResourceValue:&reg forKey:NSURLIsRegularFileKey error:nil];
                  if (reg.boolValue) {
                      if (isClassicAPPL(pth))
                          [cands addObject:pth];
                      else if (!ext.length) {
                          [u getResourceValue:&x forKey:NSURLIsExecutableKey error:nil];
                          [u getResourceValue:&sz forKey:NSURLFileSizeKey error:nil];
                          if (x.boolValue && sz.longLongValue > 65536 && exeKind(pth) == 2) [cands addObject:pth];
                      }
                  }
              }
              if ([exts containsObject:ext]) {
                  [en skipDescendants];
                  BOOL pkg = [ext isEqualToString:@"pkg"] || [ext isEqualToString:@"mpkg"];
                  if (!pkg) [cands addObject:pth];
              }
              if ((++checked % 2000) == 0)
                  dispatch_async(dispatch_get_main_queue(), ^{
                    self.searchInfo.stringValue =
                        [NSString stringWithFormat:@"Searching… %@", pth.stringByDeletingLastPathComponent];
                  });
          }
      }
      // 3. keep the PowerPC ones, and the Universal ones (listed while List Universal Apps is on)
      NSMutableArray *found = [NSMutableArray array], *universal = [NSMutableArray array];
      NSArray *removed = rlRemoved();
      BOOL showU = rlShowUniversal();
      for (NSString *c in cands) {
          if ([removed containsObject:c]) continue;
          RLItem *it = itemForPathU(c, YES);
          if (!it || it.kind == RLKindTool) continue;
          if (it.universal) {
              [universal addObject:it];
              if (!showU) continue;
          }
          [found addObject:it];
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        NSMutableArray *remember = [NSMutableArray array];
        for (RLItem *it in found) [remember addObject:it.path];
        // (rescan lists them once the menu item is on)
        if (!showU)
            for (RLItem *it in universal) [remember addObject:it.path];
        [[NSUserDefaults standardUserDefaults] setObject:remember forKey:@"RLFoundItems"];
        for (RLItem *it in found) {
            BOOL have = NO;
            for (RLItem *i in self.items)
                if ([i.path isEqualToString:it.path]) {
                    have = YES;
                    break;
                }
            if (!have) [self.items addObject:it];
        }
        [self.items sortUsingComparator:rlOrder];
        self.searching = NO;
        [self.spinner stopAnimation:nil];
        if (showU)
            self.searchInfo.stringValue =
                [NSString stringWithFormat:@"Found %lu PowerPC item(s) and %lu Universal app(s) on this Mac (%lu new).",
                    (unsigned long)(found.count - universal.count), (unsigned long)universal.count,
                    (unsigned long)(self.items.count - before)];
        else
            self.searchInfo.stringValue = [NSString
                stringWithFormat:@"Found %lu PowerPC item(s) on this Mac (%lu new)%@.", (unsigned long)found.count,
                (unsigned long)(self.items.count - before),
                universal.count ? [NSString stringWithFormat:
                                          @" (and %lu Universal app(s), not listed: File > List Universal Apps)",
                                      (unsigned long)universal.count]
                                : @""];
        [self reloadList];
        [self updateButtons];
      });
    });
}

// ---- automatic patching: the com.behistun.autopatch agent (tools/autopatch.py) for this account ----
- (NSString *)autoPatchPlist {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/LaunchAgents/com.behistun.autopatch.plist"];
}

- (BOOL)autoPatchOn {
    return [[NSFileManager defaultManager] fileExistsAtPath:[self autoPatchPlist]];
}

// ---- Retina: PowerPC windows at 2x (the behistun script reads com.behistun Retina and sets PPCX_HIDPI) ----
- (NSUserDefaults *)behistunDefaults {
    return [[NSUserDefaults alloc] initWithSuiteName:@"com.behistun"];
}

- (void)toggleRetina:(NSMenuItem *)sender {
    NSUserDefaults *d = [self behistunDefaults];
    BOOL on = ![d boolForKey:@"Retina"];
    [d setBool:on forKey:@"Retina"];
    [d synchronize];
    sender.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    NSAlert *a = [NSAlert new];
    a.messageText = on ? @"PowerPC apps will draw their windows at Retina resolution"
                       : @"PowerPC apps will draw their windows at standard resolution";
    a.informativeText =
        on ? @"Text and graphics that apps draw with Quartz (most Cocoa ones) will draw themselves at 2x Retina resolution. Apps that use QuickDraw will stay at their standard resolution. This may cause apps to break and look wrong."
           : @"This takes effect the next time each app opens.";
    [a runModal];
}

- (void)toggleUniversal:(NSMenuItem *)sender {
    BOOL on = !rlShowUniversal();
    [[NSUserDefaults standardUserDefaults] setBool:on forKey:@"RLShowUniversal"];
    sender.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    if (!on) {  // hide them again (one added by hand comes back when added again)
        NSMutableArray *keep = [NSMutableArray array];
        for (RLItem *i in self.items)
            if (!i.universal || i.running) [keep addObject:i];
        [self.items setArray:keep];
    }
    [self rescan:nil];
}

// Turns the launch agent on or off that patches new PowerPC applications by itself.
- (void)toggleAutoPatch:(NSMenuItem *)sender {
    NSString *pl = [self autoPatchPlist];
    int st = 0;
    if ([self autoPatchOn]) {
        runCapture(@[ @"/bin/launchctl", @"unload", pl ], &st);
        [[NSFileManager defaultManager] removeItemAtPath:pl error:nil];
        sender.state = NSControlStateValueOff;
        return;
    }
    if (!self.root) {
        NSBeep();
        return;
    }
    if (!RLHaveMacOSX() && !RLHaveLeopard()) {
        [self needsMacOSX:@"Automatic patching"];
        return;
    }
    NSString *tool = [self.root stringByAppendingPathComponent:@"tools/autopatch.py"];
    NSDictionary *d = @{
        @"Label" : @"com.behistun.autopatch",
        @"ProgramArguments" : @[ RLPython(self.root), tool ],
        @"WatchPaths" : @[ @"/Applications", [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"] ],
        @"StartInterval" : @300,
        @"RunAtLoad" : @YES,
        @"ThrottleInterval" : @15,
        @"LowPriorityIO" : @YES,
        @"Nice" : @10
    };
    [[NSFileManager defaultManager] createDirectoryAtPath:[pl stringByDeletingLastPathComponent]
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    [d writeToFile:pl atomically:YES];
    runCapture(@[ @"/bin/launchctl", @"load", pl ], &st);
    sender.state = NSControlStateValueOn;
    NSAlert *a = [NSAlert new];
    a.messageText = @"New PowerPC apps will be patched automatically";
    a.informativeText =
        @"When PowerPC apps appear in /Applications or ~/Applications, Behistun patches them so they can open in the normal manner without having to use the launcher.";
    [a runModal];
}

// Patch All: asks, then patches every listed application that isn't patched yet and isn't on a read-only disk.
- (void)patchAll:(id)sender {
    if (!RLHaveMacOSX() && !RLHaveLeopard()) {
        [self needsMacOSX:@"Patch All"];
        return;
    }
    NSMutableArray *todo = [NSMutableArray array];
    NSUInteger readOnly = 0;
    for (RLItem *i in self.items)
        // (an app that macOS opens itself stays as it is)
        if ((i.kind == RLKindMachO || i.kind == RLKindCFM) && !i.patched && !i.classic && !i.macRuns) {
            NSNumber *ro = nil;  // installer discs and disk images: nothing to change there
            [[NSURL fileURLWithPath:i.path] getResourceValue:&ro forKey:NSURLVolumeIsReadOnlyKey error:nil];
            if (!i.flat &&
                (ro.boolValue || ![[NSFileManager defaultManager]
                                     isWritableFileAtPath:[i.path stringByAppendingPathComponent:@"Contents"]])) {
                readOnly++;
                continue;
            }
            [todo addObject:i];
        }
    if (!todo.count) {
        [self fail:@"Nothing to patch"
            detail:readOnly ? @"Every listed application is patched already or is on a read-only disk."
                            : @"Every listed app is patched already."];
        return;
    }
    NSAlert *a = [NSAlert new];
    a.messageText = readOnly
                        ? [NSString stringWithFormat:@"Patch %lu app(s)? (%lu on read-only disks are left as they are)",
                              (unsigned long)todo.count, (unsigned long)readOnly]
                        : [NSString stringWithFormat:@"Patch %lu app(s)?", (unsigned long)todo.count];
    a.informativeText =
        @"Each app is changed so it can be opened in the normal manner without having to use the launcher. The original executable remains and can be restored.";
    [a addButtonWithTitle:@"Patch"];
    [a addButtonWithTitle:@"Cancel"];
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn) return;
                NSMutableArray *failed = [NSMutableArray array];
                NSUInteger ok = 0;
                for (RLItem *it in todo) {
                    int st = 0;
                    NSString *o = [self patchCommandOutput:it status:&st];
                    if (st) {
                        NSString *why =
                            [[o stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
                                componentsSeparatedByString:@"\n"]
                                    .lastObject
                                ?: @"";
                        if ([why hasPrefix:it.path]) why = [why substringFromIndex:it.path.length];
                        why = [why
                            stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@": "]];
                        [failed
                            addObject:[NSString stringWithFormat:@"%@ \u2014 %@",
                                          it.path.stringByAbbreviatingWithTildeInPath, why.length ? why : @"failed"]];
                        NSLog(@"patch %@ failed (%d): %@", it.path, st, o);
                    } else {
                        if (it.universal) it.wasUniversal = YES;
                        it.patched = YES;
                        it.universal = NO;
                        it.status = [self patchedStatus:it];
                        ok++;
                    }
                }
                [self reloadList];
                [self updateButtons];
                self.searchInfo.stringValue = [NSString stringWithFormat:@"Patched %lu app(s)%@.", (unsigned long)ok,
                    failed.count
                        ? [NSString stringWithFormat:@", %lu could not be changed", (unsigned long)failed.count]
                        : @""];
                if (failed.count)
                    [self fail:@"Some apps could not be patched"
                        detail:
                            [[failed componentsJoinedByString:@"\n"] stringByAppendingString:
                                    @"\n\nThey may be on a read-only disk or owned by another user. Use the launcher instead."]];
              }];
}

// ---- removing items, and programs run once ----
- (NSArray<RLItem *> *)clickedOrSelected {
    NSInteger r = self.table.clickedRow;
    if (r >= 0 && r < (NSInteger)self.shown.count && ![self.table.selectedRowIndexes containsIndex:r])
        return @[ self.shown[r] ];
    NSMutableArray *a = [NSMutableArray array];
    [self.table.selectedRowIndexes enumerateIndexesUsingBlock:^(NSUInteger i, BOOL *stop) {
      if (i < self.shown.count) [a addObject:self.shown[i]];
    }];
    return a;
}

- (void)removeItems:(NSArray<RLItem *> *)its {
    if (!its.count) {
        NSBeep();
        return;
    }
    // (Search This Mac's list keeps it: Show Removed Items brings it back)
    for (RLItem *it in its) {
        rlSetRemoved(it.path, YES);
        [self.items removeObject:it];
    }
    [self.table deselectAll:nil];
    [self reloadList];
    [self updateButtons];
    self.info.stringValue = [NSString stringWithFormat:
            @"Removed %lu item(s) from the list (the app itself is not changed; File > Show Removed Items brings it back).",
        (unsigned long)its.count];
}

// ---- App Settings (settings.m): environment switches for every app or for one ----
- (NSArray<NSDictionary *> *)settingsApps {
    NSMutableArray *a = [NSMutableArray array];
    NSMutableSet *seen = [NSMutableSet set];
    for (RLItem *i in self.items) {
        if (!rlHasSettings(i)) continue;
        NSString *k = rlSettingsKey(i);
        if ([seen containsObject:k]) continue;
        [seen addObject:k];
        NSString *t = i.name;
        if ([t.pathExtension.lowercaseString isEqualToString:@"app"]) t = t.stringByDeletingPathExtension;
        [a addObject:@{@"key" : k, @"title" : t, @"only64" : @(!i.classic && rlPPC(i) == 2)}];
    }
    return a;
}

- (void)showSettingsFor:(RLItem *)it {
    NSString *t = it.name;
    if ([t.pathExtension.lowercaseString isEqualToString:@"app"]) t = t.stringByDeletingPathExtension;
    [[RLSettingsController shared] showForKey:it ? rlSettingsKey(it) : nil title:it ? t : nil apps:[self settingsApps]];
}

- (void)allSettings:(id)sender {
    [self showSettingsFor:nil];
}

- (void)appSettings:(id)sender {
    RLItem *it = [self sel];
    if (it && rlHasSettings(it)) [self showSettingsFor:it];
}

- (void)appSettingsClicked:(id)sender {
    RLItem *it = [self clickedOrSelected].firstObject;
    if (it && rlHasSettings(it)) [self showSettingsFor:it];
}

- (void)settingsChanged:(NSNotification *)n {
    [self reloadList];
}

- (void)removeFromList:(id)sender {
    [self removeItems:[self clickedOrSelected]];
}

- (void)removeClicked:(id)sender {
    [self removeItems:[self clickedOrSelected]];
}

- (void)openClicked:(id)sender {
    RLItem *it = [self clickedOrSelected].firstObject;
    if (it) [self launchItem:it];
}

// Where an app opens as the settings are: All Apps' (own: and the app's own)
static NSInteger rlOpensIn(RLItem *it, BOOL own) {
    NSArray<NSNumber *> *subs = rlSubsInstalled(it);
    NSInteger now = subs.firstObject.integerValue;
    NSString *k = rlSettingsKey(it),
             *leo = (own ? RLSettingsGet(k, @"OAH_USE_LEOPARD") : nil) ?: RLSettingsGet(nil, @"OAH_USE_LEOPARD"),
             *cl = (own ? RLSettingsGet(k, @"OAH_USE_CLASSIC") : nil) ?: RLSettingsGet(nil, @"OAH_USE_CLASSIC");
    if ([leo isEqualToString:@"1"] && [subs containsObject:@(RLSubLeopard)]) now = RLSubLeopard;
    if ([leo isEqualToString:@"0"] && [subs containsObject:@(RLSubMacOSX)]) now = RLSubMacOSX;
    if ([cl isEqualToString:@"1"] && [subs containsObject:@(RLSubClassic)]) now = RLSubClassic;
    return now;
}

// The right-click menu's "Open in" and "Always Open in", for an app that several of the installed subsystems can run
- (void)menuNeedsUpdate:(NSMenu *)m {
    if (m != self.table.menu) return;
    RLItem *it = [self clickedOrSelected].firstObject;
    NSArray<NSNumber *> *subs = it && rlHasSettings(it) ? rlSubsInstalled(it) : @[];
    NSInteger now = subs.count > 1 ? rlOpensIn(it, YES) : 0;
    for (NSMenuItem *mi in m.itemArray) {
        if (mi.tag != kSubTag) continue;
        mi.hidden = subs.count < 2;
        if (mi.separatorItem) continue;
        BOOL always = [mi.title hasPrefix:@"Always"];
        mi.submenu = [NSMenu new];
        for (NSNumber *n in subs) {
            NSMenuItem *x = [mi.submenu
                addItemWithTitle:n.integerValue == RLSubLeopard && !(rlPPC(it) & 2) ? @"Mac OS X 10.5 (32-bit PowerPC)"
                                                                                    : kSubMenu[n.integerValue]
                          action:always ? @selector(alwaysOpenIn:) : @selector(openIn:)
                   keyEquivalent:@""];
            x.target = self;
            x.tag = n.integerValue;
            x.toolTip = kSubNames[n.integerValue];
            x.representedObject = it;
            x.state = always && n.integerValue == now ? NSControlStateValueOn : NSControlStateValueOff;
        }
    }
}

- (void)openIn:(NSMenuItem *)mi {
    RLItem *it = mi.representedObject;
    if (!it || !self.root) return;
    [self mountFor:it];
    clearQuarantine(it.path, YES);
    NSMutableDictionary *env = [rlSubEnv(mi.tag) mutableCopy];
    env[@"OAH_LAUNCHED_BY"] = @"BehistunLauncher";
    if (spawnLogged(@[ [self.root stringByAppendingPathComponent:@"behistun"], it.path ], [self logFor:it], env) <= 0)
        [self fail:@"Could not start Behistun" detail:self.root];
}

- (void)alwaysOpenIn:(NSMenuItem *)mi {
    RLItem *it = mi.representedObject;
    if (!it) return;
    BOOL first = rlOpensIn(it, NO) == mi.tag;  // (there without a setting of its own)
    NSDictionary *e = rlSubEnv(mi.tag);
    for (NSString *n in e) RLSettingsSet(rlSettingsKey(it), it.name, n, first ? nil : e[n]);
}

- (void)revealClicked:(id)sender {
    RLItem *it = [self clickedOrSelected].firstObject;
    if (it) [[NSWorkspace sharedWorkspace] selectFile:it.path inFileViewerRootedAtPath:@""];
}

- (void)showRemoved:(id)sender {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:@"RLRemovedItems"];
    [self rescan:nil];
}

- (BOOL)validateMenuItem:(NSMenuItem *)mi {
    if (mi.action == @selector(removeFromList:)) return self.table.selectedRow >= 0;
    if (mi.action == @selector(removeClicked:) || mi.action == @selector(openClicked:) ||
        mi.action == @selector(revealClicked:))
        return self.table.clickedRow >= 0 || self.table.selectedRow >= 0;
    if (mi.action == @selector(showRemoved:)) return rlRemoved().count > 0;
    if (mi.action == @selector(appSettings:) || mi.action == @selector(appSettingsClicked:)) {
        RLItem *it = mi.action == @selector(appSettings:) ? [self sel] : [self clickedOrSelected].firstObject;
        return it && rlHasSettings(it);
    }
    if (mi.action == @selector(openPanel:) || mi.action == @selector(togglePanelButton:))
        return !(mi.hidden = !havePanel());
    return YES;
}

// Run Installer…: an installer (or any PowerPC program) run once - from a disk image, say - without
// it being added to the list, where it would stay after the disk is gone.
- (void)runOnce:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.allowsMultipleSelection = NO;
    op.canChooseDirectories = NO;
    op.message = @"Choose a PowerPC installer or program to run once without adding it to the list";
    [op beginSheetModalForWindow:self.win
               completionHandler:^(NSModalResponse r) {
                 if (r != NSModalResponseOK || !op.URL) return;
                 NSString *p = op.URL.path;
                 RLItem *it = itemForPathU(p, YES);
                 // native: the system opens it
                 if (!it) {
                     [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:p]];
                     return;
                 }
                 [self.transient addObject:it];
                 [self launchItem:it];
                 self.info.stringValue = [NSString stringWithFormat:@"Running %@ (not added to the list).", it.name];
               }];
}

// Mount Disc Image…: a game or installer disc (.iso, .dmg, .cdr, .toast, .img) attached the way the
// old programs expect a CD: read-only (SimCity 4 wants a locked volume), under its own name in
// /Volumes and visible (the Adobe CS2 installer finds its discs through NSWorkspace's
// mountedLocalVolumePaths, which leaves hidden mounts out). An image that is already attached is
// not attached again: a second copy would come up as "<name> 1", a name the program does not know.
// Hybrid CD images that hdiutil will not mount have their Mac (HFS) part mounted with diskutil.
NSString *rlRun(NSString *tool, NSArray<NSString *> *args, int *status) {
    NSTask *t = [NSTask new];
    NSPipe *out = [NSPipe pipe];
    t.launchPath = tool;
    t.arguments = args;
    t.standardOutput = out;
    t.standardError = [NSPipe pipe];
    t.standardInput = [NSFileHandle fileHandleWithNullDevice];  // hdiutil's "Are you sure?" questions: no
    @try {
        [t launch];
    } @catch (NSException *e) {
        if (status) *status = -1;
        return @"";
    }
    NSData *d = [out.fileHandleForReading readDataToEndOfFile];
    [t waitUntilExit];
    if (status) *status = t.terminationStatus;
    return [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] ?: @"";
}

id rlPlist(NSString *s) {
    NSRange r = [s rangeOfString:@"<?xml"];
    if (r.location == NSNotFound) return nil;
    NSData *d = [[s substringFromIndex:r.location] dataUsingEncoding:NSUTF8StringEncoding];
    return [NSPropertyListSerialization propertyListWithData:d options:0 format:NULL error:NULL];
}

NSArray<NSString *> *rlMountPoints(NSDictionary *img) {  // from hdiutil's system-entities
    NSMutableArray *m = [NSMutableArray array];
    for (NSDictionary *e in img[@"system-entities"])
        if ([e[@"mount-point"] length]) [m addObject:e[@"mount-point"]];
    return m;
}

static NSString *rlMountImage(NSString *path, NSString **err) {  // the mount point(s), joined
    int st = 0;
    NSString *real = [path stringByResolvingSymlinksInPath];
    NSDictionary *info = rlPlist(rlRun(@"/usr/bin/hdiutil", @[ @"info", @"-plist" ], &st));
    for (NSDictionary *img in info[@"images"]) {
        if (![[img[@"image-path"] stringByResolvingSymlinksInPath] isEqualToString:real]) continue;
        NSArray *mp = rlMountPoints(img);
        if (mp.count) return [mp componentsJoinedByString:@", "];
    }
    NSDictionary *r =
        rlPlist(rlRun(@"/usr/bin/hdiutil", @[ @"attach", @"-readonly", @"-noverify", @"-plist", path ], &st));
    NSArray *mp = st == 0 ? rlMountPoints(r) : @[];
    if (mp.count) return [mp componentsJoinedByString:@", "];
    // a hybrid CD image: attach without mounting, mount its HFS partition read-only
    r = rlPlist(
        rlRun(@"/usr/bin/hdiutil", @[ @"attach", @"-readonly", @"-noverify", @"-nomount", @"-plist", path ], &st));
    // (Office 2004's image: one HFS+ volume with no partition map, so no content hint at all)
    NSArray *ents = r[@"system-entities"];
    BOOL anyHint = NO, hfsStd = NO;
    for (NSDictionary *e in ents)
        if ([e[@"content-hint"] length]) anyHint = YES;
    for (NSDictionary *e in ents) {
        NSString *hint = e[@"content-hint"], *dev = e[@"dev-entry"];
        if (!dev) continue;
        if (anyHint && !([hint isEqualToString:@"Apple_HFS"] || [hint isEqualToString:@"Apple_HFSX"])) continue;
        rlRun(@"/usr/sbin/diskutil", @[ @"mount", @"readOnly", dev ], &st);
        if (st == 0) {
            NSDictionary *d = rlPlist(rlRun(@"/usr/sbin/diskutil", @[ @"info", @"-plist", dev ], &st));
            if ([d[@"MountPoint"] length]) return d[@"MountPoint"];
        }
        {  // "Mac OS Standard" (HFS, signature BD, no embedded HFS+): macOS 10.15 and later cannot read it
            unsigned char h[0x80];
            int fd = open(dev.fileSystemRepresentation, O_RDONLY);
            if (fd >= 0 && pread(fd, h, sizeof h, 1024) == (ssize_t)sizeof h && h[0] == 'B' && h[1] == 'D' &&
                !(h[0x7c] == 'H' && h[0x7d] == '+') && !hfsStd)
                hfsStd = YES;
            if (fd >= 0) close(fd);
        }
    }
    for (NSDictionary *e in r[@"system-entities"]) {  // nothing mountable: let the image go again
        NSString *dev = e[@"dev-entry"];
        if (dev.length > 9 && [dev hasPrefix:@"/dev/disk"] &&
            [[dev substringFromIndex:9] rangeOfCharacterFromSet:[[NSCharacterSet decimalDigitCharacterSet] invertedSet]]
                    .location == NSNotFound) {
            rlRun(@"/usr/bin/hdiutil", @[ @"detach", dev ], NULL);
            break;
        }
    }
    if (err)
        *err = hfsStd
                   ? @"The disc uses the old “Mac OS Standard” (HFS) format, which macOS 10.15 and later cannot read. "
                      "Mount its image with File > Mount Disc Image: Behistun converts it to HFS+ (hfs2hfsplus)."
                   : @"macOS could not mount this image (no Mac or ISO file system it can read was found).";
    return nil;
}

// A "Mac OS Standard" (HFS) volume in a raw image - bare, Disk Copy 4.2, or an Apple_HFS partition (a hybrid CD's Mac
// side: macOS mounts only its ISO 9660 side) - which macOS 10.15 and later cannot read. Not an HFS wrapper around HFS+.
static BOOL rlImageHasHFSStd(NSString *path) {
    int fd = open(path.fileSystemRepresentation, O_RDONLY);
    unsigned char b[512], m[0x80];
    BOOL hit = NO;
    if (fd < 0) return NO;
    long long offs[66];
    int n = 0, i;
    // bare; Disk Copy 4.2 (an 0x54-byte header)
    offs[n++] = 0;
    offs[n++] = 0x54;
    if (pread(fd, b, 2, 0) == 2 && b[0] == 'E' && b[1] == 'R')  // Apple partition map: its Apple_HFS partitions
        for (i = 1; i < 64 && n < 66; i++) {
            if (pread(fd, b, 512, 512LL * i) != 512 || b[0] != 'P' || b[1] != 'M') break;
            if (!strncmp((const char *)b + 48, "Apple_HFS", 32))
                offs[n++] = 512LL * ((long long)b[8] << 24 | b[9] << 16 | b[10] << 8 | b[11]);
        }
    for (i = 0; i < n && !hit; i++)
        if (pread(fd, m, sizeof m, offs[i] + 1024) == (ssize_t)sizeof m && m[0] == 'B' && m[1] == 'D' &&
            !(m[0x7c] == 'H' && m[0x7d] == '+'))
            hit = YES;
    close(fd);
    return hit;
}

// its HFS+ copy (ROOT/hfs2hfsplus, src/hfs2hfsplus), made once in ~/Library/Application Support/Behistun/HFS+ Images
static NSString *rlHFSPlusCopy(NSString *root, NSString *path, NSString **err) {
    NSString *dir =
        [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/Behistun/HFS+ Images"];
    NSString *out = [dir stringByAppendingPathComponent:[path.lastPathComponent.stringByDeletingPathExtension
                                                            stringByAppendingString:@" (HFS+).dmg"]];
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil],
                 *b = [[NSFileManager defaultManager] attributesOfItemAtPath:out error:nil];
    if (b && [b.fileModificationDate compare:a.fileModificationDate] != NSOrderedAscending) return out;
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSFileManager defaultManager] removeItemAtPath:out error:nil];
    int st = 0;
    NSString *o = rlRun([root stringByAppendingPathComponent:@"hfs2hfsplus"], @[ path, out ], &st);
    if (st == 0 && [[NSFileManager defaultManager] fileExistsAtPath:out]) return out;
    if (err)
        *err = [NSString stringWithFormat:@"The “Mac OS Standard” (HFS) volume could not be converted to HFS+: %@",
            o.length ? o : @"(no output)"];
    return nil;
}

- (BOOL)isDiscImage:(NSString *)p {
    NSString *x = p.pathExtension.lowercaseString;
    return [@[ @"iso", @"dmg", @"cdr", @"toast", @"img", @"dvdr" ] containsObject:x];
}

// Mounts a disc image read-only and opens it in the Finder. An image in the old HFS format, which macOS can't read,
// is converted to HFS Plus first.
- (void)mountDiscImagePath:(NSString *)p {
    self.info.stringValue = [NSString stringWithFormat:@"Mounting %@…", p.lastPathComponent];
    NSString *root = self.root;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      NSString *err = nil, *mp = nil, *src = p;
      // an HFS ("Mac OS Standard") volume - AppleWorks 6's CD, Bejeweled 2's hybrid CD (its Mac side): macOS cannot
      // read it, so its files go into an HFS+ image of the same volume name, which is mounted instead
      if (root && rlImageHasHFSStd(p)) {
          dispatch_async(dispatch_get_main_queue(), ^{
            self.info.stringValue =
                [NSString stringWithFormat:@"Converting %@ (Mac OS Standard) to HFS+…", p.lastPathComponent];
          });
          src = rlHFSPlusCopy(root, p, &err);
      }
      if (src) mp = rlMountImage(src, &err);
      dispatch_async(dispatch_get_main_queue(), ^{
        if (!mp) {
            self.info.stringValue = [NSString stringWithFormat:@"%@ was not mounted.", p.lastPathComponent];
            NSAlert *a = [NSAlert new];
            a.messageText = [NSString stringWithFormat:@"%@ could not be mounted", p.lastPathComponent];
            a.informativeText = err ?: @"";
            [a beginSheetModalForWindow:self.win completionHandler:nil];
            return;
        }
        self.info.stringValue =
            [NSString stringWithFormat:@"%@ is mounted (read-only) at %@.", p.lastPathComponent, mp];
        for (NSString *v in [mp componentsSeparatedByString:@", "])
            if (v.length) [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:v]];
        // "Name 1": a volume of the same name was mounted already - programs look for "Name"
        NSString *first = [mp componentsSeparatedByString:@", "].firstObject, *nm = first.lastPathComponent;
        NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"^(.*) [0-9]+$"
                                                                            options:0
                                                                              error:NULL];
        NSTextCheckingResult *m = [re firstMatchInString:nm options:0 range:NSMakeRange(0, nm.length)];
        if (m) {
            NSString *base = [nm substringWithRange:[m rangeAtIndex:1]];
            if ([[NSFileManager defaultManager] fileExistsAtPath:[@"/Volumes" stringByAppendingPathComponent:base]]) {
                NSAlert *a = [NSAlert new];
                a.messageText = [NSString stringWithFormat:@"Another disc named “%@” is mounted", base];
                a.informativeText = [NSString stringWithFormat:
                        @"This one came up as “%@”, a name programs looking for the disc will not find. Eject both in the Finder, then mount this image again.",
                    nm];
                [a beginSheetModalForWindow:self.win completionHandler:nil];
            }
        }
      });
    });
}

- (void)mountDiscImage:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.allowsMultipleSelection = YES;
    op.canChooseDirectories = NO;
    op.allowedFileTypes = @[ @"iso", @"dmg", @"cdr", @"toast", @"img", @"dvdr" ];
    op.message = @"Choose disc images to mount as discs (read-only, visible, under their own names)";
    [op beginSheetModalForWindow:self.win
               completionHandler:^(NSModalResponse r) {
                 if (r != NSModalResponseOK) return;
                 for (NSURL *u in op.URLs) [self mountDiscImagePath:u.path];
               }];
}

- (void)addItem:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.allowsMultipleSelection = YES;
    op.canChooseDirectories = NO;
    op.message = @"Choose PowerPC applications, installers, or screensavers";
    [op beginSheetModalForWindow:self.win
               completionHandler:^(NSModalResponse r) {
                 if (r != NSModalResponseOK) return;
                 RLItem *last = nil;
                 for (NSURL *u in op.URLs) {
                     rlSetRemoved(u.path, NO);
                     RLItem *i = [self addPath:u.path];
                     if (i) last = i;
                 }
                 [self reloadList];
                 if (last && [self.shown indexOfObject:last] != NSNotFound)
                     [self.table selectRowIndexes:[NSIndexSet indexSetWithIndex:[self.shown indexOfObject:last]]
                             byExtendingSelection:NO];
                 else
                     self.info.stringValue = @"Nothing PowerPC-only in that selection.";
               }];
}

// Files dropped on the Dock icon / "Open With": run them right away.
- (void)application:(NSApplication *)app openFiles:(NSArray<NSString *> *)files {
    if (!self.win)
        [self.pendingOpen addObjectsFromArray:files];
    else
        for (NSString *f in files) [self openPath:f];
    [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}

// Closing the window keeps the launcher alive only while something it started still runs.
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a {
    return self.children.count == 0;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)a hasVisibleWindows:(BOOL)v {
    [self.win makeKeyAndOrderFront:nil];
    return YES;
}

@end

int main(int argc, const char **argv) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        RLController *c = [RLController new];
        app.delegate = c;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app run];
    }
    return 0;
}
