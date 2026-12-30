/* cocoaq: Foundation and AppKit data APIs - NSUserDefaults, NSFileManager, NSTask, NSXMLParser and NSXMLDocument,
   NSKeyedArchiver, NSPropertyListSerialization, NSAttributedString RTF/HTML round trips, NSScanner, formatters,
   NSPredicate, NSSortDescriptor, KVC/KVO, NSURL, string encodings, NSDistributedNotificationCenter, NSImage
   TIFF/PNG round trip, NSColor conversions. Deterministic output. */
#import <Cocoa/Cocoa.h>
@interface Obs : NSObject {
  @public
    int n;
}
@end
@implementation Obs

- (void)observeValueForKeyPath:(NSString *)k ofObject:(id)o change:(NSDictionary *)c context:(void *)x {
    n++;
    printf("  kvo %s %s -> %s\n", [k UTF8String], [[[c objectForKey:NSKeyValueChangeOldKey] description] UTF8String],
        [[[c objectForKey:NSKeyValueChangeNewKey] description] UTF8String]);
}

- (void)dn:(NSNotification *)note {
    n++;
    printf("  distributed %s object %s\n", [[note name] UTF8String], [[note object] UTF8String]);
}

@end
@interface Person : NSObject {
    NSString *name;
    int age;
}
@end
@implementation Person

- (id)initWithName:(NSString *)n age:(int)a {
    if ((self = [super init])) {
        name = [n copy];
        age = a;
    }
    return self;
}

- (NSString *)name {
    return name;
}

- (void)setName:(NSString *)n {
    [name autorelease];
    name = [n copy];
}

- (int)age {
    return age;
}

- (void)setAge:(int)a {
    age = a;
}

- (void)encodeWithCoder:(NSCoder *)c {
    [c encodeObject:name forKey:@"n"];
    [c encodeInt:age forKey:@"a"];
}

- (id)initWithCoder:(NSCoder *)c {
    return [self initWithName:[c decodeObjectForKey:@"n"] age:[c decodeIntForKey:@"a"]];
}

@end

static void p(const char *l, id o) {
    printf("%s %s\n", l, [[o description] UTF8String]);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSError *err = nil;
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dir =
        [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"cocoaq.%d", getpid()]];
    [NSApplication sharedApplication];
    {
        NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
        [d setObject:@"v1" forKey:@"cocoaqKey"];
        [d setInteger:7 forKey:@"cocoaqInt"];
        printf("defaults sync %d", [d synchronize]);
        printf(" read %s %ld", [[d stringForKey:@"cocoaqKey"] UTF8String], (long)[d integerForKey:@"cocoaqInt"]);
        [d removeObjectForKey:@"cocoaqKey"];
        [d removeObjectForKey:@"cocoaqInt"];
        [d synchronize];
        printf(" removed %d\n", [d objectForKey:@"cocoaqKey"] == nil);
        [d registerDefaults:[NSDictionary dictionaryWithObject:@"reg" forKey:@"cocoaqReg"]];
        p("registered default", [d stringForKey:@"cocoaqReg"]);
    }
    {
        printf("mkdir %d", [fm createDirectoryAtPath:[dir stringByAppendingPathComponent:@"a/b"]
                               withIntermediateDirectories:YES
                                                attributes:nil
                                                     error:&err]);
        NSString *f = [dir stringByAppendingPathComponent:@"a/f.txt"];
        printf(" write %d", [@"héllo" writeToFile:f atomically:YES encoding:NSUTF8StringEncoding error:&err]);
        printf(" read '%s'", [[NSString stringWithContentsOfFile:f encoding:NSUTF8StringEncoding
                                                           error:&err] UTF8String]);
        printf(" copy %d move %d",
            [fm copyItemAtPath:f toPath:[dir stringByAppendingPathComponent:@"c.txt"] error:&err],
            [fm moveItemAtPath:[dir stringByAppendingPathComponent:@"c.txt"]
                        toPath:[dir stringByAppendingPathComponent:@"a/b/d.txt"]
                         error:&err]);
        printf(" size %llu", [[fm attributesOfItemAtPath:f error:&err] fileSize]);
        p(" subpaths", [[fm subpathsOfDirectoryAtPath:dir error:&err] sortedArrayUsingSelector:@selector(compare:)]);
        printf("setAttributes posix %d -> %o",
            [fm setAttributes:[NSDictionary dictionaryWithObject:[NSNumber numberWithShort:0600]
                                                          forKey:NSFilePosixPermissions]
                 ofItemAtPath:f
                        error:&err],
            [[[fm attributesOfItemAtPath:f error:&err] objectForKey:NSFilePosixPermissions] intValue]);
        printf(" symlink %d dest ok %d",
            [fm createSymbolicLinkAtPath:[dir stringByAppendingPathComponent:@"ln"] withDestinationPath:f error:&err],
            [[fm destinationOfSymbolicLinkAtPath:[dir stringByAppendingPathComponent:@"ln"] error:&err] isEqual:f]);
        printf(" displayName %s\n", [[fm displayNameAtPath:@"/Applications"] UTF8String]);
    }
    {
        NSTask *t = [[NSTask alloc] init];
        NSPipe *pp = [NSPipe pipe];
        [t setLaunchPath:@"/bin/echo"];
        [t setArguments:[NSArray arrayWithObjects:@"task", @"out", nil]];
        [t setStandardOutput:pp];
        [t launch];
        [t waitUntilExit];
        printf("NSTask status %d out '%s'\n", [t terminationStatus],
            [[[[NSString alloc] initWithData:[[pp fileHandleForReading] readDataToEndOfFile]
                                    encoding:NSUTF8StringEncoding] autorelease] UTF8String]);
    }
    {
        NSData *x = [@"<r a='1'><i>one</i><i>two &amp; three</i></r>" dataUsingEncoding:NSUTF8StringEncoding];
        NSXMLDocument *doc = [[NSXMLDocument alloc] initWithData:x options:0 error:&err];
        NSArray *n = [doc nodesForXPath:@"//i" error:&err];
        printf("NSXMLDocument %lu nodes, second '%s', attr %s", (unsigned long)[n count],
            [[[n objectAtIndex:1] stringValue] UTF8String],
            [[[[doc rootElement] attributeForName:@"a"] stringValue] UTF8String]);
        printf(" xml '%s'\n", [[doc XMLString] UTF8String]);
    }
    {
        Person *a = [[Person alloc] initWithName:@"Ann" age:30];
        NSData *d = [NSKeyedArchiver
            archivedDataWithRootObject:[NSArray arrayWithObjects:a, @"s", [NSNumber numberWithDouble:1.5], nil]];
        NSArray *b = [NSKeyedUnarchiver unarchiveObjectWithData:d];
        printf("keyed archive %s %d, %s\n", [[[b objectAtIndex:0] name] UTF8String], [[b objectAtIndex:0] age],
            [[b objectAtIndex:1] UTF8String]);
        NSData *old = [NSArchiver archivedDataWithRootObject:@"old archiver"];
        p("NSArchiver", [NSUnarchiver unarchiveObjectWithData:old]);
        NSString *es = nil;
        NSData *pl = [NSPropertyListSerialization
            dataFromPropertyList:[NSDictionary dictionaryWithObject:[NSDate dateWithTimeIntervalSinceReferenceDate:1e8]
                                                             forKey:@"d"]
                          format:NSPropertyListXMLFormat_v1_0
                errorDescription:&es];
        printf("plist has date %d\n", [[[[NSString alloc] initWithData:pl encoding:NSUTF8StringEncoding] autorelease]
                                          rangeOfString:@"2004-03-03T09:46:40Z"]
                                              .location != NSNotFound);
    }
    {
        NSMutableAttributedString *as = [[NSMutableAttributedString alloc]
            initWithString:@"Bold and italic é"
                attributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Helvetica" size:12]
                                                       forKey:NSFontAttributeName]];
        [as addAttribute:NSFontAttributeName
                   value:[NSFont fontWithName:@"Helvetica-Bold" size:12]
                   range:NSMakeRange(0, 4)];
        NSData *rtf = [as RTFFromRange:NSMakeRange(0, [as length]) documentAttributes:[NSDictionary dictionary]];
        NSAttributedString *back = [[NSAttributedString alloc] initWithRTF:rtf documentAttributes:NULL];
        printf("RTF round trip text same %d, bold run font %s\n", [[back string] isEqual:[as string]],
            [[[back attribute:NSFontAttributeName atIndex:1 effectiveRange:NULL] fontName] UTF8String]);
        NSData *html = [@"<p>a <b>b</b></p>" dataUsingEncoding:NSUTF8StringEncoding];
        NSAttributedString *h = [[NSAttributedString alloc] initWithHTML:html documentAttributes:NULL];
        printf("HTML import '%s' bold %d\n",
            [[[h string] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] UTF8String],
            ([[NSFontManager sharedFontManager] traitsOfFont:[h attribute:NSFontAttributeName
                                                                        atIndex:2
                                                                 effectiveRange:NULL]] &
                NSBoldFontMask) != 0);
    }
    {
        NSScanner *s = [NSScanner scannerWithString:@"x=12, y=3.5e2 name: bob"];
        int i = 0;
        double dd = 0;
        NSString *w = nil;
        [s scanString:@"x=" intoString:NULL];
        [s scanInt:&i];
        [s scanString:@", y=" intoString:NULL];
        [s scanDouble:&dd];
        [s scanUpToString:@":" intoString:NULL];
        [s scanString:@":" intoString:NULL];
        [s scanCharactersFromSet:[NSCharacterSet letterCharacterSet] intoString:&w];
        printf("scanner %d %g %s\n", i, dd, [w UTF8String]);
    }
    {
        NSNumberFormatter *nf = [[NSNumberFormatter alloc] init];
        [nf setFormatterBehavior:NSNumberFormatterBehavior10_4];
        [nf setNumberStyle:NSNumberFormatterPercentStyle];
        [nf setLocale:[[NSLocale alloc] initWithLocaleIdentifier:@"fr_FR"]];
        p("fr percent", [nf stringFromNumber:[NSNumber numberWithDouble:0.256]]);
        NSDateFormatter *df = [[NSDateFormatter alloc] init];
        [df setFormatterBehavior:NSDateFormatterBehavior10_4];
        [df setDateFormat:@"yyyy-MM-dd'T'HH:mm:ssZ"];
        [df setTimeZone:[NSTimeZone timeZoneWithName:@"UTC"]];
        p("date", [df stringFromDate:[NSDate dateWithTimeIntervalSince1970:1234567890]]);
        p("parsed", [NSNumber numberWithDouble:[[df dateFromString:@"2001-01-01T00:00:00+0000"]
                                                   timeIntervalSinceReferenceDate]]);
    }
    {
        NSArray *people = [NSArray arrayWithObjects:[[Person alloc] initWithName:@"Zed" age:20],
            [[Person alloc] initWithName:@"Amy" age:40], [[Person alloc] initWithName:@"Bob" age:30], nil];
        NSArray *f = [people filteredArrayUsingPredicate:
                [NSPredicate predicateWithFormat:@"age > 25 AND name BEGINSWITH[c] 'a' OR name LIKE 'B*'"]];
        p("predicate", [f valueForKey:@"name"]);
        p("sorted",
            [[people sortedArrayUsingDescriptors:[NSArray arrayWithObject:[[NSSortDescriptor alloc] initWithKey:@"name"
                                                                                                      ascending:YES]]]
                valueForKey:@"name"]);
        p("kvc avg", [people valueForKeyPath:@"@avg.age"]);
        p("kvc max", [people valueForKeyPath:@"@max.age"]);
        {
            Obs *o = [Obs new];
            Person *x = [people objectAtIndex:0];
            [x addObserver:o
                forKeyPath:@"age"
                   options:NSKeyValueObservingOptionOld | NSKeyValueObservingOptionNew
                   context:NULL];
            [x setAge:21];
            [x setValue:[NSNumber numberWithInt:22] forKey:@"age"];
            [x removeObserver:o forKeyPath:@"age"];
            printf("kvo count %d\n", o->n);
        }
    }
    {
        NSURL *u = [NSURL URLWithString:@"http://user:pw@example.com:8080/a/b%20c.html?q=1&r=2#frag"];
        printf("url host %s port %d path '%s' query %s fragment %s user %s\n", [[u host] UTF8String],
            [[u port] intValue], [[u path] UTF8String], [[u query] UTF8String], [[u fragment] UTF8String],
            [[u user] UTF8String]);
        p("relative", [[NSURL URLWithString:@"../x/y.png" relativeToURL:u] absoluteString]);
        p("fileURL", [[NSURL fileURLWithPath:@"/tmp/a b"] absoluteString]);
        p("escape", [@"a b&c/é" stringByAddingPercentEscapesUsingEncoding:NSUTF8StringEncoding]);
    }
    {
        NSString *s = @"Ångström 日本";
        NSData *mr = [s dataUsingEncoding:NSMacOSRomanStringEncoding allowLossyConversion:YES],
               *sj = [s dataUsingEncoding:NSShiftJISStringEncoding allowLossyConversion:YES];
        printf("encodings macroman %lu sjis %lu utf16 %lu", (unsigned long)[mr length], (unsigned long)[sj length],
            (unsigned long)[[s dataUsingEncoding:NSUnicodeStringEncoding] length]);
        p(" decomposed", [NSNumber numberWithUnsignedInteger:[[s decomposedStringWithCanonicalMapping] length]]);
        p("capitalized", [@"hello wORLD" capitalizedString]);
    }
    {
        Obs *o = [Obs new];
        NSDistributedNotificationCenter *dc = [NSDistributedNotificationCenter defaultCenter];
        [dc addObserver:o selector:@selector(dn:) name:@"io.github.behistun.cocoaq" object:nil];
        [dc postNotificationName:@"io.github.behistun.cocoaq" object:@"me" userInfo:nil deliverImmediately:YES];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.0]];
        printf("distributed received %d\n", o->n);
    }
    {
        NSImage *im = [[NSImage alloc] initWithSize:NSMakeSize(8, 8)];
        [im lockFocus];
        [[NSColor colorWithCalibratedRed:1 green:0 blue:0 alpha:1] set];
        NSRectFill(NSMakeRect(0, 0, 8, 8));
        [im unlockFocus];
        NSBitmapImageRep *r = [NSBitmapImageRep imageRepWithData:[im TIFFRepresentation]];
        NSData *png = [r representationUsingType:NSPNGFileType properties:nil];
        NSBitmapImageRep *r2 = [NSBitmapImageRep imageRepWithData:png];
        NSColor *c = [[r2 colorAtX:3 y:3] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        printf("image png %s %ldx%ld pixel r%.2f g%.2f b%.2f\n", [png length] > 50 ? "ok" : "small",
            (long)[r2 pixelsWide], (long)[r2 pixelsHigh], [c redComponent], [c greenComponent], [c blueComponent]);
        NSColor *hsb = [NSColor colorWithCalibratedHue:0.5 saturation:1 brightness:1 alpha:1];
        printf("hsb->rgb %.2f %.2f %.2f\n", [hsb redComponent], [hsb greenComponent], [hsb blueComponent]);
    }
    [fm removeItemAtPath:dir error:&err];
    [pool release];
    return 0;
}
