// scrq: in-process scripting and runtime facilities: NSAppleScript compile/execute (arithmetic, strings, lists,
// records, handlers with arguments, errors), Apple events sent to this process itself (AEInstallEventHandler,
// AESend with kAEWaitReply, reply parameters), key-value observing and coding, NSFileWrapper round trip,
// dlopen/dlsym of a system library, CFBundle function lookup. Facts only.
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <dlfcn.h>

static void run(NSString *src) {
    NSDictionary *err = nil;
    NSAppleScript *s = [[NSAppleScript alloc] initWithSource:src];
    BOOL ok = [s compileAndReturnError:&err];
    NSAppleEventDescriptor *r = ok ? [s executeAndReturnError:&err] : nil;
    if (r)
        printf("script ok type '%.4s' string %s int %d items %ld\n",
            (char *)&(OSType){CFSwapInt32HostToBig([r descriptorType])},
            [r stringValue] ? [[r stringValue] UTF8String] : "(null)", (int)[r int32Value], (long)[r numberOfItems]);
    else
        printf("script compiled %d error %d %s\n", ok, [[err objectForKey:NSAppleScriptErrorNumber] intValue],
            [[err objectForKey:NSAppleScriptErrorMessage] UTF8String]);
    [s release];
}

static OSErr handler(const AppleEvent *ev, AppleEvent *reply, SRefCon refcon) {
    SInt32 v = 0;
    DescType t;
    Size sz;
    AEGetParamPtr(ev, keyDirectObject, typeSInt32, &t, &v, sizeof v, &sz);
    v = v * 2 + (SInt32)(long)refcon;
    AEPutParamPtr(reply, keyDirectObject, typeSInt32, &v, sizeof v);
    AEPutParamPtr(reply, 'note', typeUTF8Text, "handled", 7);
    return noErr;
}

@interface Person : NSObject {
    NSString *name;
    int age;
}
@property(copy) NSString *name;
@property int age;
@end
@implementation Person
@synthesize name, age;
@end
@interface Watcher : NSObject {
  @public
    int changes;
    NSString *last;
}
@end
@implementation Watcher

- (void)observeValueForKeyPath:(NSString *)kp ofObject:(id)o change:(NSDictionary *)ch context:(void *)ctx {
    changes++;
    [last release];
    last = [[NSString stringWithFormat:@"%@ old %@ new %@", kp, [ch objectForKey:NSKeyValueChangeOldKey],
        [ch objectForKey:NSKeyValueChangeNewKey]] retain];
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    run(@"return 6 * 7");
    run(@"return \"abc\" & \"déf\"");
    run(@"return {1, 2, 3}");
    run(@"set r to {a:1, b:\"two\"}\nreturn b of r");
    run(@"on twice(x)\nreturn x * 2\nend twice\nreturn twice(21)");
    run(@"return (text 2 thru 4 of \"abcdef\") as string");
    run(@"return 1 / 0");
    run(@"return \"x\" +");
    run(@"set s to 0\nrepeat with i from 1 to 100\nset s to s + i\nend repeat\nreturn s");
    run(@"return (current date) is not missing value");
    run(@"return ASCII character 65");
    run(@"return offset of \"c\" in \"abcd\"");

    OSErr e = AEInstallEventHandler('Bhst', 'Dbl ', NewAEEventHandlerUPP(handler), (SRefCon)1, false);
    printf("AEInstallEventHandler %d\n", e);
    ProcessSerialNumber psn = {0, kCurrentProcess};
    AEAddressDesc addr;
    AppleEvent ev, reply;
    AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &addr);
    AECreateAppleEvent('Bhst', 'Dbl ', &addr, kAutoGenerateReturnID, kAnyTransactionID, &ev);
    SInt32 in = 20;
    AEPutParamPtr(&ev, keyDirectObject, typeSInt32, &in, sizeof in);
    e = AESend(&ev, &reply, kAEWaitReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    SInt32 out = 0;
    DescType t;
    Size sz = 0;
    char note[32] = "";
    AEGetParamPtr(&reply, keyDirectObject, typeSInt32, &t, &out, sizeof out, &sz);
    AEGetParamPtr(&reply, 'note', typeUTF8Text, &t, note, sizeof note - 1, &sz);
    note[sz] = 0;
    printf("AESend to self %d reply %d note %s\n", e, (int)out, note);
    AEEventHandlerUPP h = 0;
    SRefCon rc = 0;
    printf("AEGetEventHandler %d refcon %ld\n", AEGetEventHandler('Bhst', 'Dbl ', &h, &rc, false), (long)rc);
    printf("AERemoveEventHandler %d\n", AERemoveEventHandler('Bhst', 'Dbl ', h, false));
    e = AESend(&ev, &reply, kAEWaitReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    SInt32 aerr = 0;
    AEGetParamPtr(&reply, keyErrorNumber, typeSInt32, &t, &aerr, sizeof aerr, &sz);
    printf("AESend unhandled %d errn %d\n", e, (int)aerr);

    Person *p = [Person new];
    Watcher *w = [Watcher new];
    [p addObserver:w
        forKeyPath:@"name"
           options:NSKeyValueObservingOptionNew | NSKeyValueObservingOptionOld
           context:NULL];
    [p setName:@"Ann"];
    [p setValue:@"Bea" forKey:@"name"];
    printf("KVO changes %d last %s\n", w->changes, [w->last UTF8String]);
    [p removeObserver:w forKeyPath:@"name"];
    [p setName:@"Cy"];
    printf("KVO after remove %d\n", w->changes);
    [p setValue:[NSNumber numberWithInt:30] forKey:@"age"];
    printf("KVC age %d valueForKey %s\n", [p age], [[[p valueForKey:@"age"] description] UTF8String]);
    NSArray *people = [NSArray arrayWithObjects:p, [[Person new] autorelease], nil];
    [[people objectAtIndex:1] setAge:10];
    printf("KVC @sum %s @max %s\n", [[[people valueForKeyPath:@"@sum.age"] description] UTF8String],
        [[[people valueForKeyPath:@"@max.age"] description] UTF8String]);
    @try {
        [p valueForKey:@"nokey"];
        printf("undefined key: none\n");
    } @catch (NSException *x) { printf("undefined key %s\n", [[x name] UTF8String]); }

    NSString *dir = [NSString stringWithFormat:@"/tmp/scrq-%d.pkg", getpid()];
    NSFileWrapper *fw = [[NSFileWrapper alloc] initDirectoryWithFileWrappers:[NSDictionary dictionary]];
    [fw addRegularFileWithContents:[@"one" dataUsingEncoding:NSUTF8StringEncoding] preferredFilename:@"a.txt"];
    NSFileWrapper *sub = [[NSFileWrapper alloc] initDirectoryWithFileWrappers:[NSDictionary dictionary]];
    [sub setPreferredFilename:@"sub"];
    [sub addRegularFileWithContents:[@"two" dataUsingEncoding:NSUTF8StringEncoding] preferredFilename:@"b.txt"];
    [fw addFileWrapper:sub];
    BOOL wr = [fw writeToFile:dir atomically:YES updateFilenames:YES];
    NSFileWrapper *rd = [[NSFileWrapper alloc] initWithPath:dir];
    NSFileWrapper *rb = [[[rd fileWrappers] objectForKey:@"sub"] fileWrappers]
                            ? [[[[rd fileWrappers] objectForKey:@"sub"] fileWrappers] objectForKey:@"b.txt"]
                            : nil;
    printf("NSFileWrapper write %d dir %d entries %lu b.txt '%s' serialized %d\n", wr, [rd isDirectory],
        (unsigned long)[[rd fileWrappers] count],
        rb ? [[[[NSString alloc] initWithData:[rb regularFileContents]
                                     encoding:NSUTF8StringEncoding] autorelease] UTF8String]
           : "",
        [[fw serializedRepresentation] length] > 0);
    [[NSFileManager defaultManager] removeItemAtPath:dir error:nil];

    void *z = dlopen("/usr/lib/libz.dylib", RTLD_LAZY);
    const char *(*zv)(void) = z ? dlsym(z, "zlibVersion") : 0;
    printf("dlopen libz %d zlibVersion %s missing sym %d\n", z != 0, zv ? zv() : "-",
        z ? dlsym(z, "no_such_symbol") != 0 : -1);
    printf("dlopen missing %d error %d\n", dlopen("/usr/lib/libnothere.dylib", RTLD_LAZY) != 0, dlerror() != 0);
    Dl_info di;
    printf("dladdr %d\n", dladdr((void *)printf, &di) && strstr(di.dli_fname, "libSystem") != 0);
    CFBundleRef cfb = CFBundleGetBundleWithIdentifier(CFSTR("com.apple.CoreFoundation"));
    void *fp = cfb ? CFBundleGetFunctionPointerForName(cfb, CFSTR("CFStringGetLength")) : 0;
    printf("CFBundle function pointer %d same %d\n", fp != 0, fp == (void *)CFStringGetLength);
    [pool release];
    return 0;
}
