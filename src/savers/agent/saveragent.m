/* behistun-saveragent - the Behistun screen saver agent (the launch agent com.behistun.ppc.saverhelper),
   native: scripts/saverhelper.py ran under Snow Leopard's Python 2.6, which on Apple silicon needs Rosetta 2.

   macOS runs third-party screen savers in legacyScreenSaver, a sandboxed process: a PowerPC saver's host
   started from there would be sandboxed as well and could not run the translator. The native shim saver
   (src/savers/shim) posts a distributed notification instead, and this agent starts the host outside the
   sandbox:

     com.behistun.saver.start  object: token, runner, host app, Original.saver, x, y, w, h, level
                               (separated by U+001F)
                               [, "relay": macOS 14+ - the host's pixels go to the shim through a file
                               next to Original.saver, frame-TOKEN; OAH_FRAME_FILE]
     com.behistun.saver.stop   object: token
     com.behistun.saver.configure  object: token, Original.saver: the saver's options in a window of the host's
                               own; com.behistun.saver.configured (object: token) is posted when it is closed

   Only Behistun's own runner and saver host are started (ROOT/behistun, ROOT/savers/Behistun Saver
   Host.app, ROOT being two levels above this program), and only for an Original.saver inside an installed
   "(PowerPC).saver" shim. A relayed host lives as long as the process that asked for it (the token starts
   with its pid); the others while a screen saver engine runs. Log: ~/Library/Logs/Behistun/ScreenSaver.log */
#import <Foundation/Foundation.h>
#import <CommonCrypto/CommonDigest.h>
#include <signal.h>
#include <spawn.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach-o/dyld.h>
extern char **environ;

static NSString *g_root, *g_runner, *g_hostapp, *g_log;
static NSMutableDictionary<NSString *, NSNumber *> *g_hosts; /* token -> pid (its own process group) */
static NSMutableDictionary<NSString *, NSString *> *g_frames; /* token -> frame relay file */

static pid_t g_options; /* the host that shows a saver's options */

static void logmsg(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);

static void logmsg(NSString *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    NSString *m = [[NSString alloc] initWithFormat:fmt arguments:ap];
    va_end(ap);
    NSDateFormatter *df = [NSDateFormatter new];
    df.dateFormat = @"HH:mm:ss";
    NSString *line = [NSString stringWithFormat:@"%@ [agent] %@\n", [df stringFromDate:[NSDate date]], m];
    [[NSFileManager defaultManager] createDirectoryAtPath:[g_log stringByDeletingLastPathComponent]
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    FILE *f = fopen(g_log.fileSystemRepresentation, "a");
    if (f) {
        fputs(line.UTF8String, f);
        fclose(f);
    }
}

static int alive_pid(pid_t p) {
    return p > 0 && kill(p, 0) == 0;
}

static int reaped(pid_t p, int *st) {
    return waitpid(p, st, WNOHANG) == p;
}

static void stop_host(NSString *token) {
    NSString *f = g_frames[token];
    NSNumber *n = g_hosts[token];
    [g_frames removeObjectForKey:token];
    [g_hosts removeObjectForKey:token];
    if (f) unlink(f.fileSystemRepresentation);
    if (!n) return;
    pid_t p = n.intValue;
    int st, i, gone = 0;
    killpg(p, SIGTERM);
    for (i = 0; i < 20 && !(gone = reaped(p, &st)); i++) usleep(50000);
    if (!gone) {
        killpg(p, SIGKILL);
        waitpid(p, &st, 0);
    }
    logmsg(@"stopped host %d", p);
}

static BOOL valid_saver(NSString *path) {
    NSString *real = [path stringByResolvingSymlinksInPath];
    BOOL isdir = NO;
    if (![real hasSuffix:@"/Contents/Resources/Original.saver"] ||
        ![[NSFileManager defaultManager] fileExistsAtPath:real isDirectory:&isdir] || !isdir)
        return NO;
    for (NSString *c in real.pathComponents)
        if ([c hasSuffix:@" (PowerPC).saver"]) return YES;
    return NO;
}

static BOOL token_pid_alive(NSString *token) {
    int p = [token componentsSeparatedByString:@"-"].firstObject.intValue;
    return p > 0 && kill(p, 0) == 0;
}

static BOOL engine_running(void) {
    NSTask *t = [NSTask new];
    NSPipe *o = [NSPipe pipe];
    t.launchPath = @"/usr/bin/pgrep";
    t.arguments = @[ @"-x", @"ScreenSaverEngine" ];
    t.standardOutput = o;
    @try {
        [t launch];
    } @catch (NSException *e) { return NO; }
    NSData *d = [o.fileHandleForReading readDataToEndOfFile];
    [t waitUntilExit];
    return [[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]
               stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]
               .length > 0;
}

/* in a process group of its own, its output in the log; 0: failed */
static pid_t spawn_host(NSArray<NSString *> *args, NSDictionary<NSString *, NSString *> *env) {
    size_t na = args.count, ne = env.count, i = 0;
    char **av = calloc(na + 1, sizeof *av), **ev = calloc(ne + 1, sizeof *ev);
    for (i = 0; i < na; i++) av[i] = strdup(args[i].fileSystemRepresentation);
    i = 0;
    for (NSString *k in env) ev[i++] = strdup([NSString stringWithFormat:@"%@=%@", k, env[k]].UTF8String);
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    pid_t pid = 0;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, g_log.fileSystemRepresentation, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    int e = posix_spawn(&pid, av[0], &fa, &at, av, ev);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    for (i = 0; i < na; i++) free(av[i]);
    for (i = 0; i < ne; i++) free(ev[i]);
    free(av);
    free(ev);
    if (e) {
        logmsg(@"could not start the host: %s", strerror(e));
        return 0;
    }
    return pid;
}

@interface Agent : NSObject
@end
@implementation Agent

// Starts the host for a saver, after checking what was asked for: any program can post such a notification.
- (void)start:(NSNotification *)note {
    NSString *obj = [note.object isKindOfClass:NSString.class] ? note.object : @"";
    NSArray<NSString *> *parts = [obj componentsSeparatedByString:@"\x1f"];
    BOOL relay = parts.count == 10 && [parts[9] isEqualToString:@"relay"];
    if (parts.count != 9 && !relay) {
        logmsg(@"ignored a request with %lu fields", (unsigned long)parts.count);
        return;
    }
    NSString *token = parts[0], *hostapp = parts[2], *orig = parts[3];
    NSArray<NSString *> *geom = [parts subarrayWithRange:NSMakeRange(4, 5)];
    if (relay &&
        [token rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdefx-"]
                                           invertedSet]]
                .location != NSNotFound) {
        logmsg(@"ignored a request with a bad token");
        return;
    }
    for (NSString *g in geom) {
        NSScanner *s = [NSScanner scannerWithString:g];
        double v;
        if (![s scanDouble:&v] || !s.atEnd) {
            logmsg(@"ignored a request with a bad geometry");
            return;
        }
    }
    /* always our own runner and host, whatever the request named */
    if (![[hostapp stringByResolvingSymlinksInPath] isEqualToString:[g_hostapp stringByResolvingSymlinksInPath]]) {
        logmsg(@"ignored a request for %@", hostapp);
        return;
    }
    if (!valid_saver(orig)) {
        logmsg(@"ignored a request for %@", orig);
        return;
    }
    stop_host(token);
    /* macOS shows the screen saver in a space above every app's windows, whatever their level: the host's window
       goes into a space of its own at absolute level 300 (the screen saver's). OAH_NO_SETFRONT: the engine keeps the
       foreground, so that a preview started from System Settings still ends on a mouse move or key press */
    NSMutableDictionary *env = [NSProcessInfo.processInfo.environment mutableCopy];
    env[@"OAH_WINDOW_SPACE_LEVEL"] = @"300";
    env[@"OAH_NO_SETFRONT"] = @"1";
    NSString *frame = nil;
    /* macOS 14+: loginwindow shows the screen saver above every window; the host sends its pixels to the shim */
    if (relay) {
        frame = [[orig stringByDeletingLastPathComponent]
            stringByAppendingPathComponent:[@"frame-" stringByAppendingString:token]];
        [env removeObjectForKey:@"OAH_WINDOW_SPACE_LEVEL"];
        env[@"OAH_FRAME_FILE"] = frame;
    }
    NSMutableArray<NSString *> *args = [NSMutableArray arrayWithObjects:g_runner, g_hostapp, orig, nil];
    [args addObjectsFromArray:geom];
    pid_t pid = spawn_host(args, env);
    if (!pid) return;
    g_hosts[token] = @(pid);
    if (frame) g_frames[token] = frame;
    logmsg(@"started host %d for %@ at %@", pid, orig, [geom componentsJoinedByString:@" "]);
}

// Opens the options of a saver in the host, and tells the shim when they are closed.
- (void)configure:(NSNotification *)note {
    NSArray<NSString *> *parts =
        [([note.object isKindOfClass:NSString.class] ? note.object : @"") componentsSeparatedByString:@"\x1f"];
    if (parts.count != 2 || !valid_saver(parts[1])) {
        logmsg(@"ignored a request for options");
        return;
    }
    if (g_options) {
        killpg(g_options, SIGTERM);
        int st;
        waitpid(g_options, &st, 0);
    }
    pid_t pid = spawn_host(@[ g_runner, g_hostapp, parts[1], @"configure" ], NSProcessInfo.processInfo.environment);
    if (!pid) return;
    logmsg(@"options of %@ (host %d)", parts[1], pid);
    g_options = pid;
    dispatch_source_t s = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)pid, DISPATCH_PROC_EXIT, dispatch_get_main_queue());
    NSString *token = parts[0];
    dispatch_source_set_event_handler(s, ^{
      int st;
      if (g_options == pid) {
          waitpid(pid, &st, WNOHANG);
          g_options = 0;
      }
      [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"com.behistun.saver.configured"
                                                                     object:token
                                                                   userInfo:nil
                                                         deliverImmediately:YES];
      dispatch_source_cancel(s);
    });
    dispatch_resume(s);
}

- (void)stop:(NSNotification *)note {
    stop_host([note.object isKindOfClass:NSString.class] ? note.object : @"");
}

- (void)tick:(NSTimer *)t {
    int st = 0;
    for (NSString *k in g_hosts.allKeys) {
        pid_t p = g_hosts[k].intValue;
        if (reaped(p, &st) || !alive_pid(p)) {
            [g_hosts removeObjectForKey:k];
            logmsg(@"host %d ended (%d)", p, WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
        }
    }
    for (NSString *k in g_hosts.allKeys)
        if (g_frames[k] && !token_pid_alive(k)) {
            logmsg(@"the saver process of %@ is gone: stopping its host", k);
            stop_host(k);
        }
    NSMutableArray *others = [NSMutableArray array];
    for (NSString *k in g_hosts)
        if (!g_frames[k]) [others addObject:k];
    if (others.count && !engine_running()) {
        logmsg(@"no screen saver engine: stopping %lu host(s)", (unsigned long)others.count);
        for (NSString *k in others) stop_host(k);
    }
}

@end

/* The savers installed from this root each hold a copy of the shim (tools/install_saver.py): one made by an earlier
   version gets the current one, with its own class name, or it would keep that version's faults. Info.plist's
   BehistunShim tells which it has. */
static void refresh_savers(void) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *dir = [@"~/Library/Screen Savers" stringByExpandingTildeInPath];
    NSData *shim = [NSData dataWithContentsOfFile:
            [g_root stringByAppendingPathComponent:@"savers/BehistunSaverShim.saver/Contents/MacOS/BehistunSaverShim"]];
    NSData *mark = [@"BehistunSaverShim_000000000000" dataUsingEncoding:NSUTF8StringEncoding];
    unsigned char h[CC_SHA256_DIGEST_LENGTH];
    NSMutableString *ver = [NSMutableString string];
    if (!shim) return;
    CC_SHA256(shim.bytes, (CC_LONG)shim.length, h);
    for (int i = 0; i < 8; i++) [ver appendFormat:@"%02x", h[i]];
    for (NSString *n in [fm contentsOfDirectoryAtPath:dir error:nil]) {
        if (![n hasSuffix:@" (PowerPC).saver"]) continue;
        NSString *b = [dir stringByAppendingPathComponent:n],
                 *plp = [b stringByAppendingPathComponent:@"Contents/Info.plist"],
                 *exe = [b stringByAppendingPathComponent:@"Contents/MacOS/BehistunSaverShim"];
        NSData *oldpl = [NSData dataWithContentsOfFile:plp], *oldexe = [NSData dataWithContentsOfFile:exe];
        NSMutableDictionary *pl =
            oldpl ? [NSPropertyListSerialization propertyListWithData:oldpl
                                                              options:NSPropertyListMutableContainers
                                                               format:nil
                                                                error:nil]
                  : nil;
        if (!oldexe || ![pl isKindOfClass:NSDictionary.class] || ![pl[@"BehistunRoot"] isKindOfClass:NSString.class] ||
            ![pl[@"NSPrincipalClass"] isKindOfClass:NSString.class])
            continue;
        if (![[pl[@"BehistunRoot"] stringByResolvingSymlinksInPath] isEqualToString:g_root] ||
            [pl[@"BehistunShim"] isEqual:ver])
            continue;
        NSData *cls = [pl[@"NSPrincipalClass"] dataUsingEncoding:NSUTF8StringEncoding];
        if (cls.length != mark.length || ![pl[@"NSPrincipalClass"] hasPrefix:@"BehistunSaverShim_"]) continue;
        NSMutableData *d = [shim mutableCopy];
        NSRange f;
        for (NSUInteger at = 0;
            (f = [d rangeOfData:mark options:0 range:NSMakeRange(at, d.length - at)]).location != NSNotFound;
            at = NSMaxRange(f))
            [d replaceBytesInRange:f withBytes:cls.bytes];
        pl[@"BehistunShim"] = ver;
        NSData *npl = [NSPropertyListSerialization dataWithPropertyList:pl
                                                                 format:NSPropertyListXMLFormat_v1_0
                                                                options:0
                                                                  error:nil];
        BOOL ok = npl && [d writeToFile:exe atomically:YES] && [npl writeToFile:plp atomically:YES] &&
                  [fm setAttributes:@{
                      NSFilePosixPermissions : @0755
                  }
                       ofItemAtPath:exe
                              error:nil];
        if (ok) @try {
                NSTask *t = [NSTask new];
                t.launchPath = @"/usr/bin/codesign";
                t.arguments = @[ @"-f", @"-s", @"-", b ];
                t.standardError = NSFileHandle.fileHandleWithNullDevice;
                [t launch];
                [t waitUntilExit];
                ok = t.terminationStatus == 0;
            } @catch (NSException *e) { ok = NO; }
        if (!ok) {
            [oldexe writeToFile:exe atomically:YES];
            [fm setAttributes:@{NSFilePosixPermissions : @0755} ofItemAtPath:exe error:nil];
            [oldpl writeToFile:plp atomically:YES];
        }
        logmsg(@"%@ %@", ok ? @"brought up to date:" : @"could not bring up to date:", n);
    }
}

// Listens for the shim savers' notifications until it is told to end; --root names another Behistun folder.
int main(int argc, char **argv) {
    @autoreleasepool {
        char self[4096], real[PATH_MAX];
        uint32_t sz = sizeof self;
        if (_NSGetExecutablePath(self, &sz) || !realpath(self, real)) return 1;
        /* ROOT/savers/behistun-saveragent */
        g_root = [[[NSString stringWithUTF8String:real] stringByDeletingLastPathComponent]
            stringByDeletingLastPathComponent];
        if (argc > 2 && !strcmp(argv[1], "--root")) g_root = [NSString stringWithUTF8String:argv[2]];
        g_runner = [g_root stringByAppendingPathComponent:@"behistun"];
        g_hostapp = [g_root stringByAppendingPathComponent:@"savers/Behistun Saver Host.app"];
        g_log = [@"~/Library/Logs/Behistun/ScreenSaver.log" stringByExpandingTildeInPath];
        g_hosts = [NSMutableDictionary dictionary];
        g_frames = [NSMutableDictionary dictionary];
        Agent *a = [Agent new];
        NSDistributedNotificationCenter *c = [NSDistributedNotificationCenter defaultCenter];
        [c addObserver:a
                      selector:@selector(start:)
                          name:@"com.behistun.saver.start"
                        object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [c addObserver:a
                      selector:@selector(stop:)
                          name:@"com.behistun.saver.stop"
                        object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [c addObserver:a
                      selector:@selector(configure:)
                          name:@"com.behistun.saver.configure"
                        object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [NSTimer scheduledTimerWithTimeInterval:2.0 target:a selector:@selector(tick:) userInfo:nil repeats:YES];
        { /* SIGTERM (launchctl stop / unload): the hosts stopped first, on the main queue (the run loop serves it) */
            static dispatch_source_t ds;
            signal(SIGTERM, SIG_IGN);
            ds = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
            dispatch_source_set_event_handler(ds, ^{
              for (NSString *k in g_hosts.allKeys) stop_host(k);
              exit(0);
            });
            dispatch_resume(ds);
        }
        logmsg(@"agent running (pid %d, native)", getpid());
        refresh_savers();
        for (;;) @autoreleasepool {
                [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:5.0]];
            }
    }
}
