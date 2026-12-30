/*
 * ClassicDockProxy - gives one running Mac OS 9 application a Dock icon of its own on Mac OS X 10.5, as on 10.4.
 * Behistun Subsystem for Classic.app makes a small bundle per application (name, icon) and runs this inside it with
 *     ClassicDockProxy -classicpsn <hex PSN low word> -path <Mac OS 9 application path>
 * Clicking the icon brings the Mac OS 9 application to the front; Quit in its Dock menu (or Cmd-Q while the proxy
 * is active) asks the application to quit. Documents dropped on the icon open in that application.
 * Started by LaunchServices without -classicpsn (Open With), it hands the application and documents to the Classic
 * subsystem. The proxy exits when the application is gone or Classic stops.
 */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <fcntl.h>
#include <unistd.h>

static NSString *psn, *appPath;
static NSMutableArray *pendingDocs;

static NSString *FifoPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.fifo", (int)getuid()];
}

static NSString *AppsPath(void) {
    return [NSString stringWithFormat:@"/tmp/classic-%d.apps", (int)getuid()];
}

static BOOL Tell(NSString *cmd) {
    int fd = open([FifoPath() fileSystemRepresentation], O_WRONLY | O_NONBLOCK);
    NSData *d;
    BOOL ok;
    if (fd < 0) return NO;
    d = [[cmd stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    ok = write(fd, [d bytes], [d length]) == (ssize_t)[d length];
    close(fd);
    return ok;
}

/* the real Mac OS 9 Finder */
static BOOL IsFinder(void) {
    return [[appPath lastPathComponent] isEqualToString:@"Finder"];
}

static BOOL StillRunning(void) {
    /* the Classic subsystem that started it is gone (a crash, Force Quit): it starts new ones */
    if (getppid() == 1) return NO;
    NSString *s = [NSString stringWithContentsOfFile:AppsPath() encoding:NSMacOSRomanStringEncoding error:NULL];
    NSEnumerator *e = [[s componentsSeparatedByString:@"\n"] objectEnumerator];
    NSString *l;
    while ((l = [e nextObject]))
        if ([l hasPrefix:[psn stringByAppendingString:@"\t"]]) return YES;
    return NO;
}

/* The application's own Mac OS 9 icon. 10.5 Icon Services draws Classic applications with a "not supported"
   badge, so read the icon family from the resource fork: BNDL/FREF -> 'icl8' (8-bit, system palette) + 'ICN#'
   (1-bit + mask), or 'icl4', or just 'ICN#'. */
static BOOL IsAppType(OSType t) {
    return t == 'APPL' || t == 'APPD' || t == 'APPC' || t == 'dfil' || t == 'cdev';
}

static SInt16 IconResID(void) /* desk accessories use negative resource IDs */
{
    Handle bndl = Get1IndResource('BNDL', 1), fref;
    SInt16 i, n, local = -1;
    int rid = 0x10000;
    if (!bndl) return 128;
    n = Count1Resources('FREF');
    for (i = 1; i <= n && local < 0; i++)
        if ((fref = Get1IndResource('FREF', i)) && GetHandleSize(fref) >= 6 && IsAppType(*(OSType *)*fref))
            local = *(SInt16 *)(*fref + 4);
    if (local >= 0) { /* BNDL: sig(4) id(2) ntypes-1(2) { type(4) n-1(2) { local(2) res(2) }* }* */
        unsigned char *p = (unsigned char *)*bndl, *end = p + GetHandleSize(bndl);
        int t, nt = *(SInt16 *)(p + 6) + 1;
        p += 8;
        for (t = 0; t < nt && p + 6 <= end; t++) {
            OSType ty = *(OSType *)p;
            int k, cnt = *(SInt16 *)(p + 4) + 1;
            p += 6;
            for (k = 0; k < cnt && p + 4 <= end; k++, p += 4)
                if (ty == 'ICN#' && *(SInt16 *)p == local) rid = *(SInt16 *)(p + 2);
        }
    }
    return rid != 0x10000 ? (SInt16)rid : 128;
}

/* the system palettes ('clut' 8 and 4), which Color QuickDraw had */
static RGBColor SystemColor(int bits, int i) {
    static const unsigned four[16] = {0xffffff, 0xfcf305, 0xff6402, 0xdd0806, 0xf20884, 0x4600a5, 0x0000d4, 0x02abea,
        0x1fb714, 0x006411, 0x562c05, 0x90713a, 0xc0c0c0, 0x808080, 0x404040, 0};
    static const unsigned char ramp[10] = {0xee, 0xdd, 0xbb, 0xaa, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11};
    int r = 0, g = 0, b = 0;
    if (bits == 4) {
        r = four[i] >> 16;
        g = four[i] >> 8 & 255;
        b = four[i] & 255;
    } else if (i < 215) {
        r = 255 - i / 36 * 51;
        g = 255 - i / 6 % 6 * 51;
        b = 255 - i % 6 * 51;
    } else if (i < 255) {
        int k = (i - 215) / 10, v = ramp[(i - 215) % 10];
        r = k == 0 || k == 3 ? v : 0;
        g = k == 1 || k == 3 ? v : 0;
        b = k >= 2 ? v : 0;
    }
    {
        RGBColor c = {r * 257, g * 257, b * 257};
        return c;
    }
}

/* one icon of an icon family ('icns': type(4) size(4) data ...) */
static Handle FamilyPart(Handle fam, OSType want) {
    Handle h = NULL;
    UInt32 i, n, len = fam ? (UInt32)GetHandleSize(fam) : 0;
    const unsigned char *p = fam ? (const unsigned char *)*fam : NULL;
    for (i = 8; i + 8 <= len; i += n) {
        n = (UInt32)p[i + 4] << 24 | p[i + 5] << 16 | p[i + 6] << 8 | p[i + 7];
        if (n < 8 || n > len - i) break;
        if (((UInt32)p[i] << 24 | p[i + 1] << 16 | p[i + 2] << 8 | p[i + 3]) == want) {
            PtrToHand(p + i + 8, &h, n - 8);
            break;
        }
    }
    return h;
}

// The icon of a Mac OS 9 application at 128 x 128, drawn from its classic resources (ICN#, icl8, icl4, or an icon
// family). nil if it has none.
static NSImage *ClassicIcon(NSString *path) {
    FSRef ref;
    ResFileRefNum rf;
    SInt16 rid, saved = CurResFile();
    Handle mono, col8, col4, fam = NULL;
    NSBitmapImageRep *rep;
    NSImage *img = nil;
    int x, y;
    if (!path || FSPathMakeRef((const UInt8 *)[path fileSystemRepresentation], &ref, NULL)) return nil;
    if ((rf = FSOpenResFile(&ref, fsRdPerm)) == -1) return nil;
    /* its first icon is a printer's; the real one is in System Resources */
    if ([[path lastPathComponent] isEqualToString:@"Finder"]) {
        FSRef sr;
        ResFileRefNum r2 = -1;
        if (!FSPathMakeRef((const UInt8 *)[[[path stringByDeletingLastPathComponent]
                               stringByAppendingPathComponent:@"System Resources"] fileSystemRepresentation],
                &sr, NULL) &&
            (r2 = FSOpenResFile(&sr, fsRdPerm)) != -1) {
            UseResFile(r2);
            if ((fam = Get1Resource('icns', -3828))) DetachResource(fam);
            CloseResFile(r2);
        }
    }
    UseResFile(rf);
    rid = IconResID();
    mono = Get1Resource('ICN#', rid);
    col8 = Get1Resource('icl8', rid);
    col4 = Get1Resource('icl4', rid);
    /* a family with 256 colors at most: today's decoder has other colors for it and no mask */
    if (!fam && !mono && (fam = Get1Resource('icns', rid)) && FamilyPart(fam, 'il32')) fam = NULL;
    if (fam) {
        mono = FamilyPart(fam, 'ICN#');
        col8 = FamilyPart(fam, 'icl8');
        col4 = FamilyPart(fam, 'icl4');
    }
    if (mono && GetHandleSize(mono) >= 256) {
        rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                       pixelsWide:32
                                                       pixelsHigh:32
                                                    bitsPerSample:8
                                                  samplesPerPixel:4
                                                         hasAlpha:YES
                                                         isPlanar:NO
                                                   colorSpaceName:NSCalibratedRGBColorSpace
                                                      bytesPerRow:128
                                                     bitsPerPixel:32] autorelease];
        for (y = 0; y < 32; y++)
            for (x = 0; x < 32; x++) {
                unsigned char *o = [rep bitmapData] + y * 128 + x * 4, *m = (unsigned char *)*mono;
                int bit = 0x80 >> (x & 7), on = m[y * 4 + x / 8] & bit, mask = m[128 + y * 4 + x / 8] & bit;
                RGBColor c = {on ? 0 : 0xffff, on ? 0 : 0xffff, on ? 0 : 0xffff};
                if (col8 && GetHandleSize(col8) >= 1024)
                    c = SystemColor(8, ((unsigned char *)*col8)[y * 32 + x]);
                else if (col4 && GetHandleSize(col4) >= 512) {
                    unsigned char b = ((unsigned char *)*col4)[y * 16 + x / 2];
                    c = SystemColor(4, (x & 1) ? (b & 15) : (b >> 4));
                }
                o[0] = c.red >> 8;
                o[1] = c.green >> 8;
                o[2] = c.blue >> 8;
                o[3] = mask ? 255 : 0;
                if (!mask) o[0] = o[1] = o[2] = 0;
            }
        img = [[[NSImage alloc] initWithSize:NSMakeSize(128, 128)] autorelease];
        [img lockFocus];
        [[NSGraphicsContext currentContext] setImageInterpolation:NSImageInterpolationNone];
        [rep drawInRect:NSMakeRect(0, 0, 128, 128)];
        [img unlockFocus];
    }
    if (!img) {
        Handle h = Get1Resource('icns', rid);
        if (h && (img = [[[NSImage alloc] initWithData:[NSData dataWithBytes:*h length:GetHandleSize(h)]] autorelease]))
            [img setSize:NSMakeSize(128, 128)];
    }
    CloseResFile(rf);
    UseResFile(saved);
    return img;
}

/* Apple Events sent to this proxy (AppleScript "tell application \"SimpleText\"" finds it by name) are relayed to
   the Mac OS 9 application through TruBlueEnvironment ("!aerelay"), and its reply is copied back. */
static OSErr RelayAE(const AppleEvent *ev, AppleEvent *reply, SRefCon rc) {
    char req[128], rep[128];
    Size fl = AESizeOfFlattenedDesc(ev);
    char *buf;
    FILE *f;
    int i;
    OSErr err = errAEEventNotHandled;
    static int seq;
    if (!psn) return errAEEventNotHandled;
    snprintf(req, sizeof req, "/tmp/classic-%d.aereq%d.%d", (int)getuid(), (int)getpid(), seq);
    snprintf(rep, sizeof rep, "/tmp/classic-%d.aerep%d.%d", (int)getuid(), (int)getpid(), seq++);
    unlink(rep);
    if (!(buf = malloc(fl)) || AEFlattenDesc(ev, buf, fl, &fl) || !(f = fopen(req, "wb"))) {
        free(buf);
        return err;
    }
    fwrite(buf, 1, fl, f);
    fclose(f);
    free(buf);
    if (!Tell([NSString stringWithFormat:@"!aerelay %s\t%s\t%@", req, rep, psn])) {
        unlink(req);
        return err;
    }
    for (i = 0; i < 70 && access(rep, F_OK); i++) usleep(100000);
    if ((f = fopen(rep, "rb"))) {
        long len;
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        rewind(f);
        if (len > 0 && (buf = malloc(len))) {
            AEDesc d;
            long n = 0, k;
            if (fread(buf, 1, len, f) == (size_t)len && !AEUnflattenDesc(buf, &d)) {
                err = noErr;
                if (reply && reply->descriptorType != typeNull && !AECountItems(&d, &n))
                    for (k = 1; k <= n; k++) {
                        AEKeyword kw;
                        AEDesc item;
                        if (!AEGetNthDesc(&d, k, typeWildCard, &kw, &item)) {
                            AEPutParamDesc(reply, kw, &item);
                            AEDisposeDesc(&item);
                        }
                    }
                AEDisposeDesc(&d);
            }
            free(buf);
        } else
            err = errAETimeout;
        fclose(f);
    } else
        err = errAETimeout;
    unlink(req);
    unlink(rep);
    return err;
}

static void InstallRelay(void) {
    static const OSType core[] = {
        'getd', 'setd', 'crel', 'clon', 'delo', 'move', 'doex', 'cnte', 'savo', 'clos', 'prnt', 0};
    int i;
    for (i = 0; core[i]; i++) AEInstallEventHandler('core', core[i], NewAEEventHandlerUPP(RelayAE), 0, false);
    AEInstallEventHandler('core', typeWildCard, NewAEEventHandlerUPP(RelayAE), 0, false);
    AEInstallEventHandler(typeWildCard, typeWildCard, NewAEEventHandlerUPP(RelayAE), 0, false);
    AEInstallEventHandler('aevt', 'pdoc', NewAEEventHandlerUPP(RelayAE), 0, false);
}

@interface ProxyDelegate : NSObject {
    BOOL launched;
    int quitWaiting;
}
@end
@implementation ProxyDelegate

- (void)forwardAndQuit:(id)x {
    NSMutableArray *items = [NSMutableArray arrayWithObject:[NSURL fileURLWithPath:appPath]];
    NSEnumerator *e = [pendingDocs objectEnumerator];
    NSString *f;
    LSLaunchURLSpec sp = {0};
    while ((f = [e nextObject])) [items addObject:[NSURL fileURLWithPath:f]];
    if (LSFindApplicationForInfo(kLSUnknownCreator, CFSTR("io.github.behistun.classic"), NULL, NULL, &sp.appURL) ||
        !sp.appURL)
        sp.appURL = (CFURLRef)[[NSURL fileURLWithPath:@"/Applications/Behistun Subsystem for Classic.app"] retain];
    sp.itemURLs = (CFArrayRef)items;
    sp.launchFlags = kLSLaunchDefaults;
    LSOpenFromURLSpec(&sp, NULL);
    [NSApp terminate:nil];
}

static NSImage *tileIcon;
static int tileSets;

/* the Dock can miss an icon set right after launch (several tiles appearing at once stayed generic): set it again a few
 * times */
- (void)check:(NSTimer *)t {
    if (tileIcon && tileSets++ < 6) [NSApp setApplicationIconImage:tileIcon];
    if (!StillRunning()) [NSApp terminate:nil];
}

// Takes the application's icon and appears in the Dock. Started without a PSN (Open With in the Finder), it hands
// its files to Behistun Subsystem for Classic and quits.
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    /* started by LaunchServices (Open With) while the application isn't running: let the Classic subsystem open it */
    if (!psn) {
        [self performSelector:@selector(forwardAndQuit:) withObject:nil afterDelay:1.0];
        return;
    }
    NSImage *icon = ClassicIcon(appPath);
    /* no icon of its own: not the Finder's for it, which is the crossed-out one of a program that can't be opened */
    if (!icon && appPath) {
        icon = [[NSWorkspace sharedWorkspace] iconForFileType:NSFileTypeForHFSTypeCode('APPL')];
        [icon setSize:NSMakeSize(128, 128)];
    }
    if (icon) {
        tileIcon = [icon retain];
        [NSApp setApplicationIconImage:icon];
    }
    { /* and as this stand-in's own icon, for the Force Quit window and the launch animation */
        NSString *b = [[NSBundle mainBundle] bundlePath];
        if (icon && ![[NSFileManager defaultManager] fileExistsAtPath:[b stringByAppendingPathComponent:@"Icon\r"]])
            [[NSWorkspace sharedWorkspace] setIcon:icon forFile:b options:0];
    }
    [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(check:) userInfo:nil repeats:YES];
    InstallRelay();
    launched = YES;
    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(classicHidden:)
                                                            name:@"io.github.behistun.classic.hidden"
                                                          object:psn
                                              suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(classicShown:)
                                                            name:@"io.github.behistun.classic.shown"
                                                          object:psn
                                              suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    /* into the Dock only now (LSUIElement): macOS put the first one started in front for 3 seconds, and the first click
     * on the program was lost */
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if ([NSApp isActive]) Tell([@"!front " stringByAppendingString:psn]); /* hand the front back to Classic */
}

/* hiding: the Dock, "Hide Others" or a script hides or shows us, so do the same with the Mac OS 9 application; when Mac
   OS 9 hides or shows it (its application menu), follow. The other side ignores what is already so. */
- (void)applicationDidHide:(NSNotification *)n {
    if (launched && psn) Tell([@"!hide " stringByAppendingString:psn]);
}

- (void)applicationDidUnhide:(NSNotification *)n {
    if (launched && psn) Tell([@"!show " stringByAppendingString:psn]);
}

- (void)classicHidden:(NSNotification *)n {
    if (![NSApp isHidden]) [NSApp hide:nil];
}

- (void)classicShown:(NSNotification *)n {
    if ([NSApp isHidden]) [NSApp unhideWithoutActivation];
}

/* the Dock icon (or Cmd-Tab) activates us: bring the Mac OS 9 application forward instead */
- (void)applicationDidBecomeActive:(NSNotification *)n {
    if (launched && psn) Tell([@"!front " stringByAppendingString:psn]);
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app
                    hasVisibleWindows:(BOOL)v { /* a click on the Finder's icon also opens a window if it has none, as
                                                   the Mac OS X Finder's does */
    Tell(IsFinder() ? @"!finderdock" : [@"!front " stringByAppendingString:psn]);
    return NO;
}

- (NSMenu *)applicationDockMenu:(NSApplication *)app {
    NSMenu *m;
    if (!psn || !IsFinder()) return nil;
    m = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    [[m addItemWithTitle:@"Open Mac OS 9 Finder Window" action:@selector(finderWindow:)
           keyEquivalent:@""] setTarget:self];
    return m;
}

- (void)finderWindow:(id)s {
    Tell(@"!finderwin");
}

/* documents dropped on the Dock icon (or Open With this application): open them with it in Classic */
- (void)application:(NSApplication *)app openFiles:(NSArray *)files {
    NSEnumerator *e = [files objectEnumerator];
    NSString *f;
    if (!psn) {
        if (!pendingDocs) pendingDocs = [[NSMutableArray alloc] init];
        [pendingDocs addObjectsFromArray:files];
        [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
        return;
    }
    while ((f = [e nextObject])) Tell([NSString stringWithFormat:@"!openwith %@\t%@", appPath, f]);
    if (psn) Tell([@"!front " stringByAppendingString:psn]);
    [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    if (!psn) return NSTerminateNow;
    if (!StillRunning()) return NSTerminateNow;
    /* logging out: the Finder has nothing to save and ends with Classic */
    if (IsFinder() &&
        [[[NSAppleEventManager sharedAppleEventManager] currentAppleEvent] attributeDescriptorForKeyword:'why?'])
        return NSTerminateNow;
    Tell([@"!quit " stringByAppendingString:psn]); /* the application may ask to save; we exit once it is gone */
    if (quitWaiting) return NSTerminateLater;
    /* logging out, restarting or shutting down: loginwindow waits for this answer. "Cancel" would stop the log-out
       every time; answer once the application is gone, so the log-out goes on, or stops when the user cancels the Save
       dialog (loginwindow gives up by itself after a while) */
    if ([[[NSAppleEventManager sharedAppleEventManager] currentAppleEvent] attributeDescriptorForKeyword:'why?']) {
        NSTimer *t = [NSTimer timerWithTimeInterval:0.5
                                             target:self
                                           selector:@selector(quitCheck:)
                                           userInfo:nil
                                            repeats:YES];
        quitWaiting = 1;
        Tell([@"!front " stringByAppendingString:psn]); /* a Save dialog must be seen */
        [[NSRunLoop currentRunLoop] addTimer:t forMode:NSModalPanelRunLoopMode];
        [[NSRunLoop currentRunLoop] addTimer:t forMode:NSDefaultRunLoopMode];
        return NSTerminateLater;
    }
    return NSTerminateCancel;
}

- (void)quitCheck:(NSTimer *)t {
    BOOL gone = !StillRunning();
    if (!gone && ++quitWaiting < 180) return;
    [t invalidate];
    quitWaiting = 0;
    [NSApp replyToApplicationShouldTerminate:gone];
}

@end

/* ClassicDockProxy -icns <Mac OS 9 application> <file.icns>: its icon, for a launcher (Behistun's mkwrapper.sh). Sharp
 * pixels at every size */
static int WriteIcns(NSString *app, NSString *out) {
    static const struct {
        char t[5];
        int n;
    } k[] = {{"ic07", 128}, {"ic08", 256}, {"ic09", 512}};

    NSImage *im;
    NSMutableData *d = [NSMutableData dataWithBytes:"icns\0\0\0\0" length:8];
    UInt32 len;
    int i;
    [NSApplication sharedApplication];
    if (!(im = ClassicIcon(app))) return 1;
    for (i = 0; i < 3; i++) {
        NSBitmapImageRep *r = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                       pixelsWide:k[i].n
                                                                       pixelsHigh:k[i].n
                                                                    bitsPerSample:8
                                                                  samplesPerPixel:4
                                                                         hasAlpha:YES
                                                                         isPlanar:NO
                                                                   colorSpaceName:NSDeviceRGBColorSpace
                                                                      bytesPerRow:0
                                                                     bitsPerPixel:0] autorelease];
        NSData *png;
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:r]];
        [[NSGraphicsContext currentContext] setImageInterpolation:NSImageInterpolationNone];
        [im drawInRect:NSMakeRect(0, 0, k[i].n, k[i].n) fromRect:NSZeroRect operation:NSCompositeCopy fraction:1];
        [NSGraphicsContext restoreGraphicsState];
        png = [r representationUsingType:NSPNGFileType properties:[NSDictionary dictionary]];
        len = CFSwapInt32HostToBig((UInt32)[png length] + 8);
        [d appendBytes:k[i].t length:4];
        [d appendBytes:&len length:4];
        [d appendData:png];
    }
    len = CFSwapInt32HostToBig((UInt32)[d length]);
    [d replaceBytesInRange:NSMakeRange(4, 4) withBytes:&len];
    return [d writeToFile:out atomically:YES] ? 0 : 1;
}

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    if (argc == 4 && !strcmp(argv[1], "-icns"))
        return WriteIcns([NSString stringWithUTF8String:argv[2]], [NSString stringWithUTF8String:argv[3]]);
    NSUserDefaults *args = [NSUserDefaults standardUserDefaults];
    NSMenu *bar, *appm;
    NSMenuItem *it;
    NSString *name;
    psn = [[args stringForKey:@"classicpsn"] retain];
    appPath = [[args stringForKey:@"path"] retain];
    if (!appPath) appPath = [[[[NSBundle mainBundle] infoDictionary] objectForKey:@"ClassicApplicationPath"] retain];
    if (!psn && !appPath) return 1;
    [NSApplication sharedApplication];
    name = [[[NSBundle mainBundle] infoDictionary] objectForKey:@"CFBundleName"];
    if (!name) name = @"Classic";
    bar = [[NSMenu alloc] initWithTitle:@""];
    appm = [[NSMenu alloc] initWithTitle:name];
    it = [bar addItemWithTitle:name action:nil keyEquivalent:@""];
    [it setSubmenu:appm];
    [appm addItemWithTitle:[@"Quit " stringByAppendingString:name] action:@selector(terminate:) keyEquivalent:@"q"];
    [NSApp setMainMenu:bar];
    [NSApp setDelegate:[[ProxyDelegate alloc] init]];
    [NSApp run];
    [pool release];
    return 0;
}
