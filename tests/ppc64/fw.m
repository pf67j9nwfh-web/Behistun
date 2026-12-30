/* Calls functions of many frameworks and prints the results, to be compared between systems (same.sh). */
#import <Foundation/Foundation.h>
#import <CoreData/CoreData.h>
#import <CoreServices/CoreServices.h>
#import <SystemConfiguration/SystemConfiguration.h>
#import <DiskArbitration/DiskArbitration.h>
#import <Security/Security.h>
#import <IOKit/IOKitLib.h>
#include <sqlite3.h>
#include <CommonCrypto/CommonDigest.h>
#include <zlib.h>
#define P(...)                                                                \
    do {                                                                      \
        printf("%s\n", [[NSString stringWithFormat:__VA_ARGS__] UTF8String]); \
        fflush(stdout);                                                       \
    } while (0)
#define T(name)                     \
    }                               \
    @catch (id e) {                 \
        P(@"%s EXC %@", nm, e);     \
    }                               \
    [pool release];                 \
    pool = [NSAutoreleasePool new]; \
    nm = name;                      \
    @try {
@interface A : NSObject <NSCoding> {
  @public
    NSString *s;
    double d;
    long l;
    NSRect r;
}
@end
@implementation A

- (void)encodeWithCoder:(NSCoder *)c {
    [c encodeObject:s forKey:@"s"];
    [c encodeDouble:d forKey:@"d"];
    [c encodeInteger:l forKey:@"l"];
    [c encodeRect:r forKey:@"r"];
}

- (id)initWithCoder:(NSCoder *)c {
    s = [[c decodeObjectForKey:@"s"] retain];
    d = [c decodeDoubleForKey:@"d"];
    l = [c decodeIntegerForKey:@"l"];
    r = [c decodeRectForKey:@"r"];
    return self;
}

- (long)add:(long)a to:(double)b {
    return a + (long)b;
}

- (void)observeValueForKeyPath:(NSString *)k ofObject:(id)o change:(NSDictionary *)c context:(void *)x {
    P(@"kvo %@ %@", k, [c objectForKey:NSKeyValueChangeNewKey]);
}

- (void)thr:(NSConditionLock *)l2 {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [l2 lockWhenCondition:0];
    [l2 unlockWithCondition:7];
    [p release];
}

@end
static int evs;

static void fse(ConstFSEventStreamRef s, void *x, size_t n, void *p, const FSEventStreamEventFlags f[],
    const FSEventStreamEventId i[]) {
    evs += n;
}

static void da(DADiskRef d, void *x) {
    (*(int *)x)++;
}

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    const char *nm = "start";
    NSString *D = [[NSString stringWithFormat:@"/tmp/fw.%d", getpid()] retain];
    NSFileManager *fm = [NSFileManager defaultManager];
    [fm createDirectoryAtPath:D withIntermediateDirectories:YES attributes:nil error:0];
    @try {
        T("archive") A *a = [A new];
        a->s = @"h\u00e9";
        a->d = 1.0 / 3;
        a->l = -5;
        a->r = NSMakeRect(1, 2, 3.5, 4);
        NSData *d = [NSKeyedArchiver archivedDataWithRootObject:a];
        A *b = [NSKeyedUnarchiver unarchiveObjectWithData:d];
        P(@"archive %@ %.17g %ld %@", b->s, b->d, b->l, NSStringFromRect(b->r));
        d = [NSArchiver
            archivedDataWithRootObject:[NSArray arrayWithObjects:@"x", [NSNumber numberWithLongLong:1LL << 40],
                                           [NSDate dateWithTimeIntervalSinceReferenceDate:5], nil]];
        P(@"typed %@",
            [[[NSUnarchiver unarchiveObjectWithData:d] description] stringByReplacingOccurrencesOfString:@"\n"
                                                                                              withString:@""]);
        T("invoke") A *a = [A new];
        NSInvocation *i = [NSInvocation invocationWithMethodSignature:[a methodSignatureForSelector:@selector(add:
                                                                                                               to:)]];
        long x = 40, r;
        double y = 2.7;
        [i setSelector:@selector(add:to:)];
        [i setTarget:a];
        [i setArgument:&x atIndex:2];
        [i setArgument:&y atIndex:3];
        [i invoke];
        [i getReturnValue:&r];
        P(@"invoke %ld", r);
        T("kvo") NSMutableDictionary *m = [NSMutableDictionary dictionary];
        A *a = [A new];
        [m addObserver:a forKeyPath:@"k" options:NSKeyValueObservingOptionNew context:0];
        [m setValue:@"v" forKey:@"k"];
        [m removeObserver:a forKeyPath:@"k"];
        P(@"kvc %@", [[NSArray arrayWithObjects:@"a", @"bcd", nil] valueForKeyPath:@"@max.length"]);
        T("predicate") NSArray *w = [NSArray arrayWithObjects:@"apple", @"\u00c4pfel", @"banana", nil];
        P(@"pred %@",
            [[w filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"SELF BEGINSWITH[cd] 'a' AND length > %d",
                                                4]] componentsJoinedByString:@","]);
        P(@"expr %@", [[NSExpression expressionWithFormat:@"2 ** 10 + 3"] expressionValueWithObject:nil context:nil]);
        T("dates") NSDateFormatter *f = [[NSDateFormatter new] autorelease];
        [f setFormatterBehavior:NSDateFormatterBehavior10_4];
        [f setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"ja_JP"] autorelease]];
        [f setTimeZone:[NSTimeZone timeZoneWithName:@"America/Chicago"]];
        [f setDateStyle:NSDateFormatterFullStyle];
        [f setTimeStyle:NSDateFormatterShortStyle];
        P(@"date %@", [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:1700000000]]);
        NSCalendar *g = [[[NSCalendar alloc] initWithCalendarIdentifier:NSHebrewCalendar] autorelease];
        [g setTimeZone:[NSTimeZone timeZoneWithName:@"UTC"]];
        NSDateComponents *c = [g components:NSYearCalendarUnit | NSMonthCalendarUnit | NSDayCalendarUnit
                                   fromDate:[NSDate dateWithTimeIntervalSince1970:1700000000]];
        P(@"hebrew %ld %ld %ld", (long)[c year], (long)[c month], (long)[c day]);
        NSNumberFormatter *n = [[NSNumberFormatter new] autorelease];
        [n setFormatterBehavior:NSNumberFormatterBehavior10_4];
        [n setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"de_CH"] autorelease]];
        [n setNumberStyle:NSNumberFormatterSpellOutStyle];
        P(@"spell %@", [n stringFromNumber:[NSNumber numberWithInt:1234]]);
        P(@"decimal %@", [[NSDecimalNumber decimalNumberWithString:@"0.1"]
                             decimalNumberByMultiplyingBy:[NSDecimalNumber decimalNumberWithString:@"3e30"]]);
        T("xml") NSError *e = nil;
        NSXMLDocument *x = [[[NSXMLDocument alloc] initWithXMLString:@"<a><b i='1'>x</b><b i='2'>\u00e9</b></a>"
                                                             options:0
                                                               error:&e] autorelease];
        P(@"xpath %@ xq %@", [[x nodesForXPath:@"//b[@i=2]" error:0] valueForKey:@"stringValue"],
            [[x objectsForXQuery:@"for $b in //b return concat($b,'!')" error:0] componentsJoinedByString:@","]);
        id t = [x objectByApplyingXSLTString:
                @"<xsl:stylesheet version='1.0' xmlns:xsl='http://www.w3.org/1999/XSL/Transform'><xsl:output method='text'/><xsl:template match='/'><xsl:value-of select='count(//b)'/></xsl:template></xsl:stylesheet>"
                                   arguments:nil
                                       error:&e];
        P(@"xslt %@", [[[NSString alloc] initWithData:t encoding:4] autorelease]);
        T("coredata") NSManagedObjectModel *mm = [[NSManagedObjectModel new] autorelease];
        NSEntityDescription *en = [[NSEntityDescription new] autorelease];
        [en setName:@"E"];
        [en setManagedObjectClassName:@"NSManagedObject"];
        NSAttributeDescription *at = [[NSAttributeDescription new] autorelease],
                               *a2 = [[NSAttributeDescription new] autorelease];
        [at setName:@"n"];
        [at setAttributeType:NSInteger64AttributeType];
        [a2 setName:@"s"];
        [a2 setAttributeType:NSStringAttributeType];
        [en setProperties:[NSArray arrayWithObjects:at, a2, nil]];
        [mm setEntities:[NSArray arrayWithObject:en]];
        NSURL *u = [NSURL fileURLWithPath:[D stringByAppendingPathComponent:@"s.db"]];
        int k;
        NSArray *res = nil;
        for (k = 0; k < 2; k++) {
            NSPersistentStoreCoordinator *pc =
                [[[NSPersistentStoreCoordinator alloc] initWithManagedObjectModel:mm] autorelease];
            NSError *e = nil;
            if (![pc addPersistentStoreWithType:NSSQLiteStoreType configuration:nil URL:u options:nil error:&e])
                P(@"store %@", e);
            NSManagedObjectContext *c = [[NSManagedObjectContext new] autorelease];
            [c setPersistentStoreCoordinator:pc];
            int i;
            if (!k) {
                for (i = 0; i < 500; i++) {
                    id o = [NSEntityDescription insertNewObjectForEntityForName:@"E" inManagedObjectContext:c];
                    [o setValue:[NSNumber numberWithLongLong:(1LL << 35) + i] forKey:@"n"];
                    [o setValue:[NSString stringWithFormat:@"s%d", i % 7] forKey:@"s"];
                }
                P(@"save %d", [c save:&e]);
            } else {
                NSFetchRequest *q = [[NSFetchRequest new] autorelease];
                [q setEntity:en];
                [q setPredicate:[NSPredicate predicateWithFormat:@"n > %qi AND s == 's3'", (1LL << 35) + 480]];
                [q setSortDescriptors:[NSArray arrayWithObject:[[[NSSortDescriptor alloc] initWithKey:@"n" ascending:NO]
                                                                   autorelease]]];
                res = [c executeFetchRequest:q error:&e];
                P(@"fetch %@", [[res valueForKey:@"n"] componentsJoinedByString:@","]);
            }
        }
        T("task") NSTask *t = [[NSTask new] autorelease];
        NSPipe *o = [NSPipe pipe], *i = [NSPipe pipe];
        [t setLaunchPath:@"/usr/bin/tr"];
        [t setArguments:[NSArray arrayWithObjects:@"a-z", @"A-Z", nil]];
        [t setStandardOutput:o];
        [t setStandardInput:i];
        [t launch];
        [[i fileHandleForWriting] writeData:[@"task" dataUsingEncoding:4]];
        [[i fileHandleForWriting] closeFile];
        NSData *d = [[o fileHandleForReading] readDataToEndOfFile];
        [t waitUntilExit];
        P(@"task %.4s %d", (char *)[d bytes], [t terminationStatus]);
        T("fm") NSString *f = [D stringByAppendingPathComponent:@"f\u00e9:x"];
        P(@"write %d", [@"abc" writeToFile:f atomically:YES encoding:NSUTF16StringEncoding error:0]);
        NSStringEncoding en = 0;
        NSString *s = [NSString stringWithContentsOfFile:f usedEncoding:&en error:0];
        P(@"read %@ %lx disp %@ size %@", s, (long)en, [fm displayNameAtPath:f],
            [[fm attributesOfItemAtPath:f error:0] objectForKey:NSFileSize]);
        P(@"trash? %d copy %d eq %d", [fm fileExistsAtPath:[@"~/.Trash" stringByExpandingTildeInPath]],
            [fm copyItemAtPath:f toPath:[D stringByAppendingPathComponent:@"g"] error:0],
            [fm contentsEqualAtPath:f andPath:[D stringByAppendingPathComponent:@"g"]]);
        T("alias") NSString *f = [D stringByAppendingPathComponent:@"g"];
        FSRef r, r2;
        AliasHandle al = 0;
        Boolean ch = 0;
        FSPathMakeRef((UInt8 *)[f fileSystemRepresentation], &r, 0);
        OSErr e = FSNewAlias(0, &r, &al);
        [fm moveItemAtPath:f toPath:[D stringByAppendingPathComponent:@"moved"] error:0];
        OSErr e2 = FSResolveAlias(0, al, &r2, &ch);
        UInt8 b[500] = "";
        FSRefMakePath(&r2, b, 500);
        P(@"alias %d %d %d %@", e, e2, ch, [[NSString stringWithUTF8String:(char *)b] lastPathComponent]);
        FSCatalogInfo ci;
        HFSUniStr255 n;
        FSGetCatalogInfo(&r2, kFSCatInfoGettableInfo, &ci, &n, 0, 0);
        P(@"cat %d %lld", n.length, (long long)ci.dataLogicalSize);
        T("ls") LSItemInfoRecord li;
        FSRef r;
        FSPathMakeRef((UInt8 *)"/System/Applications/TextEdit.app", &r, 0);
        OSStatus e = LSCopyItemInfoForRef(&r, kLSRequestAllInfo, &li);
        P(@"ls %d %x", (int)e, (int)(li.flags & (kLSItemInfoIsApplication | kLSItemInfoIsPackage)));
        CFStringRef u = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, CFSTR("jpeg"), 0);
        P(@"uti %@ %d %@", u, UTTypeConformsTo(u, kUTTypeImage), [(id)UTTypeCopyDescription(u) autorelease]);
        T("fsevents") NSArray *ps = [NSArray arrayWithObject:[D stringByResolvingSymlinksInPath]];
        char rp[1024];
        realpath([D UTF8String], rp);
        ps = [NSArray arrayWithObject:[NSString stringWithUTF8String:rp]];
        FSEventStreamRef s = FSEventStreamCreate(0, fse, 0, (CFArrayRef)ps, kFSEventStreamEventIdSinceNow, 0.1, 0);
        FSEventStreamScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        int st = FSEventStreamStart(s);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, .3, 0);
        [@"q" writeToFile:[D stringByAppendingPathComponent:@"ev"] atomically:NO encoding:4 error:0];
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.5, 0);
        P(@"fsevents %d %d", st, evs > 0);
        FSEventStreamStop(s);
        FSEventStreamInvalidate(s);
        T("as") NSDictionary *e = nil;
        NSAppleEventDescriptor *r = [[[[NSAppleScript alloc] initWithSource:
                @"set x to {1, 2, 3}\nset text item delimiters to \"-\"\nreturn (x as text) & (do shell script \"echo sh\")"]
            autorelease] executeAndReturnError:&e];
        P(@"as %@ %@", [r stringValue], [e objectForKey:NSAppleScriptErrorMessage]);
        T("sc") SCDynamicStoreRef s = SCDynamicStoreCreate(0, CFSTR("t"), 0, 0);
        id v = [(id)SCDynamicStoreCopyValue(s, CFSTR("State:/Users/ConsoleUser")) autorelease];
        P(@"sc %d reach", v != nil);
        SCNetworkConnectionFlags fl = 0;
        P(@" %d %x", SCNetworkCheckReachabilityByName("localhost", &fl), (int)fl & 2);
        P(@"host %d", [(id)SCDynamicStoreCopyComputerName(s, 0) length] > 0);
        T("da") DASessionRef s = DASessionCreate(0);
        int n = 0;
        DARegisterDiskAppearedCallback(s, 0, da, &n);
        DASessionScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, 0);
        P(@"disks %d", n > 2);
        T("iokit") io_iterator_t it;
        kern_return_t k = IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching("IOMedia"), &it);
        io_object_t o;
        int n = 0;
        NSNumber *sz = nil;
        while ((o = IOIteratorNext(it))) {
            n++;
            sz = [(id)IORegistryEntryCreateCFProperty(o, CFSTR("Size"), 0, 0) autorelease];
            IOObjectRelease(o);
        }
        P(@"iokit %d %d %d", k, n > 0, [sz longLongValue] > 0);
        T("crypto") unsigned char h[20];
        char hx[41] = "";
        int i;
        CC_SHA1("abc", 3, h);
        for (i = 0; i < 20; i++) sprintf(hx + 2 * i, "%02x", h[i]);
        Bytef z[200], y[200];
        uLongf zl = 200, yl = 200;
        compress(z, &zl, (Bytef *)"aaaaaaaaaaaaaaaaaaaaaa", 22);
        uncompress(y, &yl, z, zl);
        sqlite3 *q;
        sqlite3_open(":memory:", &q);
        sqlite3_stmt *st;
        sqlite3_prepare_v2(q, "select 1<<40, round(2.5), upper('x')", -1, &st, 0);
        sqlite3_step(st);
        P(@"sha %s zlib %d %d sqlite %lld %g %s", hx, (int)zl, (int)yl, (long long)sqlite3_column_int64(st, 0),
            sqlite3_column_double(st, 1), sqlite3_column_text(st, 2));
        T("keychain") SecKeychainRef kc = 0;
        const char *kp = [[D stringByAppendingPathComponent:@"t.keychain"] UTF8String];
        OSStatus e = SecKeychainCreate(kp, 3, "abc", 0, 0, &kc);
        OSStatus e2 = SecKeychainAddGenericPassword(kc, 3, "svc", 3, "acc", 4, "test", 0);
        UInt32 l = 0;
        void *pw = 0;
        OSStatus e3 = SecKeychainFindGenericPassword(kc, 3, "svc", 3, "acc", &l, &pw, 0);
        P(@"keychain %d %d %d %.*s", (int)e, (int)e2, (int)e3, (int)l, pw ? pw : "");
        SecKeychainDelete(kc);
        T("threads") NSConditionLock *l = [[[NSConditionLock alloc] initWithCondition:0] autorelease];
        [NSThread detachNewThreadSelector:@selector(thr:) toTarget:[A new] withObject:l];
        BOOL ok = [l lockWhenCondition:7 beforeDate:[NSDate dateWithTimeIntervalSinceNow:3]];
        if (ok) [l unlock];
        NSOperationQueue *q = [[NSOperationQueue new] autorelease];
        NSMutableArray *a = [NSMutableArray array];
        int i;
        for (i = 0; i < 50; i++) {
            NSInvocationOperation *op = [[[NSInvocationOperation alloc] initWithTarget:@"abc"
                                                                              selector:@selector(uppercaseString)
                                                                                object:nil] autorelease];
            [a addObject:op];
            [q addOperation:op];
        }
        [q waitUntilAllOperationsAreFinished];
        P(@"threads %d %@", ok, [[a lastObject] result]);
        T("text") NSString *s = @"e\u0301 \U0001f600 \u0130stanbul stra\u00dfe";
        P(@"text %d %@ %@ %@ %d", (int)[s length], [s uppercaseString],
            [[s precomposedStringWithCanonicalMapping] substringToIndex:1],
            [s stringByFoldingWithOptions:NSDiacriticInsensitiveSearch | NSCaseInsensitiveSearch locale:nil],
            (int)[@"a10" compare:@"a9" options:NSNumericSearch]);
        NSMutableString *m = [NSMutableString stringWithString:@"\u6771\u4eac"];
        CFStringTransform((CFMutableStringRef)m, 0, kCFStringTransformToLatin, 0);
        P(@"latin %@", m);
        NSScanner *sc = [NSScanner scannerWithString:@"12.5e2 0xff"];
        double d;
        unsigned u;
        [sc scanDouble:&d];
        [sc scanHexInt:&u];
        P(@"scan %g %u md %@", d, u, [@"\u20ac" dataUsingEncoding:NSWindowsCP1252StringEncoding]);
        T("undo") NSUndoManager *u = [[NSUndoManager new] autorelease];
        NSMutableArray *a = [NSMutableArray array];
        [[u prepareWithInvocationTarget:a] addObject:@"undone"];
        [u undo];
        NSUserDefaults *df = [NSUserDefaults standardUserDefaults];
        [df setObject:[NSNumber numberWithLongLong:1LL << 50] forKey:@"bh"];
        [df synchronize];
        P(@"undo %@ defaults %@", [a lastObject], [[NSUserDefaults standardUserDefaults] objectForKey:@"bh"]);
        [df removeObjectForKey:@"bh"];
        [df synchronize];
        NSString *er = nil;
        NSData *pl = [NSPropertyListSerialization
            dataFromPropertyList:[NSArray arrayWithObjects:[NSNumber numberWithDouble:1e300],
                                     [NSData dataWithBytes:"z" length:1], nil]
                          format:NSPropertyListBinaryFormat_v1_0
                errorDescription:&er];
        P(@"plist %d %@", (int)[pl length],
            [[NSPropertyListSerialization propertyListFromData:pl mutabilityOption:0 format:0
                                              errorDescription:&er] objectAtIndex:0]);
        T("md") MDItemRef m = MDItemCreate(0, CFSTR("/System/Applications/TextEdit.app"));
        P(@"md %@", m ? [(id)MDItemCopyAttribute(m, kMDItemContentType) autorelease] : @"none");
        T("proc") long gv = 0;
        Gestalt(gestaltSystemVersion, (SInt32 *)&gv);
        NSProcessInfo *pi = [NSProcessInfo processInfo];
        P(@"proc args %d mem %d cpus %d", (int)[[pi arguments] count], [pi physicalMemory] > 1 << 30,
            (int)[pi activeProcessorCount] > 0);
        T("end")[fm removeItemAtPath:D error:0];
        P(@"end");
    } @catch (id e) { P(@"%s EXC %@", nm, e); }
    return 0;
}
