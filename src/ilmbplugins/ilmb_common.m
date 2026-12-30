/* ilmb_common.m - shared helpers for Behistun's iLife Media Browser (ILMB) plugins:
 * debug logging, JSON IPC with Behistun Media.app, and media object construction. */
#import "ilmb.h"
#include <dlfcn.h>

#include <objc/runtime.h>

void BHLog(NSString *fmt, ...) {
    static int on = -1;
    va_list ap;
    if (on < 0) on = getenv("PPCX_ILMB_DEBUG") != NULL;
    if (!on) return;
    va_start(ap, fmt);
    NSString *s = [[NSString alloc] initWithFormat:fmt arguments:ap];
    va_end(ap);
    fprintf(stderr, "[ilmb] %s\n", [s UTF8String]);
    [s release];
}

id BHAlloc(Class cls, NSZone *z) {
    size_t own = class_getInstanceSize(cls), sup = class_getInstanceSize(class_getSuperclass(cls));
    return NSAllocateObject(cls, (sup > own ? sup - own : 0) + 32, z);
}

NSString *BHConst(const char *sym, NSString *fallback) {
    NSString **p = (NSString **)dlsym(RTLD_DEFAULT, sym);
    return p && *p ? *p : fallback;
}

NSString *BHFileURL(NSString *path) {
    NSString *s = [[NSURL fileURLWithPath:path] absoluteString];
    if ([s hasPrefix:@"file:///"]) s = [@"file://localhost/" stringByAppendingString:[s substringFromIndex:8]];
    return s;
}

NSString *BHPathFromURL(NSString *url) {
    if (![url isKindOfClass:[NSString class]]) return nil;
    if ([url hasPrefix:@"/"]) return url;
    NSURL *u = [NSURL URLWithString:url];
    return [u isFileURL] ? [u path] : nil;
}

/* Icons: today's macOS still has the media browser's own plug-ins (Intel and ARM), with their pictures; a name is
   looked for in that plug-in's folder, then in the framework's resources; a path is a file's or an app's icon. The
   guest sees those plug-in folders as this Mac's: Behistun's root has only its own plug-ins in Plug-Ins. */
NSImage *BHIcon(NSString *plugin, NSArray *names, CGFloat size) {
    static NSMutableDictionary *cache;
    NSString *key = [NSString stringWithFormat:@"%@/%@/%g", plugin, [names componentsJoinedByString:@","], size];
    NSImage *im = nil;
    NSFileManager *fm = [NSFileManager defaultManager];
    @synchronized([NSImage class]) {
        if (!cache) cache = [[NSMutableDictionary alloc] init];
        if ((im = [cache objectForKey:key])) return im;
    }
    NSArray *dirs = [NSArray arrayWithObjects:
            [NSString stringWithFormat:
                    @"/Library/Application Support/iLifeMediaBrowser/Plug-Ins/%@.ilmbplugin/Contents/Resources",
                plugin],
        [[NSBundle bundleForClass:NSClassFromString(@"ILMediaManager")] resourcePath], nil];
    for (NSString *n in names) {
        if ([n hasPrefix:@"/"]) {
            if ([fm fileExistsAtPath:n]) {
                im = [[[NSWorkspace sharedWorkspace] iconForFile:n] copy];
                break;
            }
            continue;
        }
        for (NSString *d in dirs) {
            for (NSString *ext in [NSArray arrayWithObjects:@"tiff", @"tif", @"png", nil]) {
                NSString *p = [d stringByAppendingPathComponent:[n stringByAppendingPathExtension:ext]];
                if ([fm fileExistsAtPath:p] && (im = [[NSImage alloc] initWithContentsOfFile:p])) break;
            }
            if (im) break;
        }
        if (im) break;
    }
    if (!im) return nil;
    [im setScalesWhenResized:YES];
    [im setSize:NSMakeSize(size, size)];
    @synchronized([NSImage class]) {
        [cache setObject:im forKey:key];
    }
    [im release];
    return im;
}

NSString *BHIAppsDatabase(NSString *key) {
    CFPreferencesAppSynchronize(CFSTR("com.apple.iApps"));
    NSArray *a = [(id)CFPreferencesCopyAppValue((CFStringRef)key, CFSTR("com.apple.iApps")) autorelease];
    if (![a isKindOfClass:[NSArray class]]) return nil;
    for (NSString *u in a) {
        NSString *p = BHPathFromURL(u);
        if (p && [[NSFileManager defaultManager] fileExistsAtPath:p]) return p;
    }
    return nil;
}

@interface BHLoader : NSObject
@end
@implementation BHLoader

+ (void)load:(id)m {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    id root = nil;
    @try {
        root = [m performLoadData];
    } @catch (NSException *e) { BHLog(@"%@: performLoadData threw %@", [m rootMediaGroupTitle], e); }
    [self performSelectorOnMainThread:@selector(loaded:)
                           withObject:[NSArray arrayWithObjects:m, root ? root : (id)[NSNull null], nil]
                        waitUntilDone:NO];
    [m release];
    [p release];
}

+ (void)loaded:(NSArray *)a {
    id m = [a objectAtIndex:0], root = [a objectAtIndex:1];
    if (root != [NSNull null]) [m setRootMediaGroup:root];
    [m setLoading:NO];
    if ([m respondsToSelector:@selector(setLoaded)]) [m setLoaded];
    BHLog(@"%@ loaded: %@", [m rootMediaGroupTitle], root);
}

@end

void BHLoad(id m) {
    BHLog(@"%@ loadData", [m rootMediaGroupTitle]);
    if ([m isLoading] || ![m canLoadData]) return;
    [m setLoading:YES];
    [NSThread detachNewThreadSelector:@selector(load:) toTarget:[BHLoader class] withObject:[m retain]];
}
