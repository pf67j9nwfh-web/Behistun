// fndq: Foundation classes not covered elsewhere: NSOperationQueue (concurrency limit, dependencies,
// NSInvocationOperation, cancel, waitUntilAllOperationsAreFinished), NSConditionLock producer/consumer,
// NSCalendar arithmetic across a DST change in a fixed zone, NSIndexSet, NSHashTable / NSMapTable / NSPointerArray,
// NSCache, NSValueTransformer, NSPipe + NSFileHandle (readToEndOfFile and readInBackgroundAndNotify), NSStream to
// memory and a file, NSHost for localhost, NSXMLDocument XSLT and XQuery. Facts only.
#import <Foundation/Foundation.h>
#include <unistd.h>

static NSInteger gRunning, gMax;
static NSLock *gLock;
static NSMutableArray *gOrder;
@interface Work : NSOperation {
    int tag;
}
- (id)initWithTag:(int)t;
@end
@implementation Work

- (id)initWithTag:(int)t {
    if ((self = [super init])) tag = t;
    return self;
}

- (void)main {
    [gLock lock];
    gRunning++;
    if (gRunning > gMax) gMax = gRunning;
    [gLock unlock];
    usleep(20000);
    [gLock lock];
    gRunning--;
    [gOrder addObject:[NSNumber numberWithInt:tag]];
    [gLock unlock];
}

@end
@interface Helper : NSObject {
  @public
    NSConditionLock *cl;
    int consumed;
    NSMutableString *bg;
    BOOL bgdone;
}
@end
@implementation Helper

- (void)inv:(NSNumber *)n {
    [gLock lock];
    [gOrder addObject:n];
    [gLock unlock];
}

- (void)produce:(id)x {
    int i;
    for (i = 0; i < 5; i++) {
        [cl lockWhenCondition:0];
        [cl unlockWithCondition:1];
    }
}

- (void)read:(NSNotification *)n {
    NSData *d = [[n userInfo] objectForKey:NSFileHandleNotificationDataItem];
    if ([d length]) {
        [bg appendString:[[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease]];
        [[n object] readInBackgroundAndNotify];
    } else
        bgdone = YES;
}

@end
@interface Upper : NSValueTransformer
@end
@implementation Upper

+ (Class)transformedValueClass {
    return [NSString class];
}

+ (BOOL)allowsReverseTransformation {
    return YES;
}

- (id)transformedValue:(id)v {
    return [v uppercaseString];
}

- (id)reverseTransformedValue:(id)v {
    return [v lowercaseString];
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    gLock = [NSLock new];
    gOrder = [NSMutableArray new];
    NSOperationQueue *q = [NSOperationQueue new];
    [q setMaxConcurrentOperationCount:2];
    Work *w[6];
    int i;
    for (i = 0; i < 6; i++) w[i] = [[Work alloc] initWithTag:i];
    [w[0] addDependency:w[5]];
    [w[3] cancel];
    for (i = 0; i < 6; i++) [q addOperation:w[i]];
    [q waitUntilAllOperationsAreFinished];
    printf("operations ran %lu max concurrent %ld 5 before 0 %d cancelled finished %d\n", (unsigned long)[gOrder count],
        (long)gMax,
        [gOrder indexOfObject:[NSNumber numberWithInt:5]] < [gOrder indexOfObject:[NSNumber numberWithInt:0]],
        [w[3] isFinished]);
    Helper *h = [Helper new];
    [gOrder removeAllObjects];
    NSInvocationOperation *io = [[NSInvocationOperation alloc] initWithTarget:h
                                                                     selector:@selector(inv:)
                                                                       object:[NSNumber numberWithInt:42]];
    [q addOperation:io];
    [q waitUntilAllOperationsAreFinished];
    printf("invocation operation %s\n", [[[gOrder lastObject] description] UTF8String]);
    printf("queue count %lu suspended %d\n", (unsigned long)[q operationCount], [q isSuspended]);

    h->cl = [[NSConditionLock alloc] initWithCondition:0];
    [NSThread detachNewThreadSelector:@selector(produce:) toTarget:h withObject:nil];
    for (i = 0; i < 5; i++) {
        [h->cl lockWhenCondition:1];
        h->consumed++;
        [h->cl unlockWithCondition:0];
    }
    printf("condition lock consumed %d\n", h->consumed);

    NSCalendar *cal = [[NSCalendar alloc] initWithCalendarIdentifier:NSGregorianCalendar];
    [cal setTimeZone:[NSTimeZone timeZoneWithName:@"America/New_York"]];
    NSDateComponents *dc = [[NSDateComponents new] autorelease];
    [dc setYear:2009];
    [dc setMonth:3];
    [dc setDay:7];
    [dc setHour:12];
    NSDate *d = [cal dateFromComponents:dc];
    NSDateComponents *one = [[NSDateComponents new] autorelease];
    [one setDay:1];
    NSDate *d2 = [cal dateByAddingComponents:one toDate:d options:0];
    printf("add a day across DST: %.0f hours\n", [d2 timeIntervalSinceDate:d] / 3600);
    NSDateComponents *c2 = [cal components:NSWeekdayCalendarUnit | NSWeekCalendarUnit | NSHourCalendarUnit fromDate:d2];
    printf("weekday %ld week %ld hour %ld\n", (long)[c2 weekday], (long)[c2 week], (long)[c2 hour]);
    NSRange r = [cal rangeOfUnit:NSDayCalendarUnit
                          inUnit:NSMonthCalendarUnit
                         forDate:[cal dateFromComponents:({
                             NSDateComponents *x = [[NSDateComponents new] autorelease];
                             [x setYear:2008];
                             [x setMonth:2];
                             [x setDay:1];
                             x;
                         })]];
    printf("days in Feb 2008 %lu first weekday %lu\n", (unsigned long)r.length, (unsigned long)[cal firstWeekday]);
    NSDateComponents *diff = [cal components:NSDayCalendarUnit | NSHourCalendarUnit
                                    fromDate:d
                                      toDate:[d dateByAddingTimeInterval:100000]
                                     options:0];
    printf("difference %ld days %ld hours\n", (long)[diff day], (long)[diff hour]);

    NSMutableIndexSet *is = [NSMutableIndexSet indexSetWithIndexesInRange:NSMakeRange(2, 5)];
    [is addIndex:20];
    [is removeIndex:4];
    [is shiftIndexesStartingAtIndex:10 by:5];
    NSUInteger buf[10];
    NSUInteger n = [is getIndexes:buf maxCount:10 inIndexRange:NULL];
    printf("index set count %lu first %lu last %lu contains 4 %d n %lu idx3 %lu\n", (unsigned long)[is count],
        (unsigned long)[is firstIndex], (unsigned long)[is lastIndex], [is containsIndex:4], (unsigned long)n,
        (unsigned long)buf[2]);
    NSHashTable *ht = [NSHashTable hashTableWithOptions:NSPointerFunctionsCopyIn];
    NSMutableString *ms = [NSMutableString stringWithString:@"x"];
    [ht addObject:ms];
    [ms appendString:@"y"];
    printf("hash table count %lu has copy %d\n", (unsigned long)[ht count], [ht containsObject:@"x"]);
    NSMapTable *mt = [NSMapTable mapTableWithStrongToStrongObjects];
    [mt setObject:@"v" forKey:@"k"];
    printf("map table %s count %lu\n", [[mt objectForKey:@"k"] UTF8String], (unsigned long)[mt count]);
    NSPointerArray *pa =
        [NSPointerArray pointerArrayWithOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsOpaquePersonality];
    [pa addPointer:(void *)1];
    [pa addPointer:NULL];
    [pa addPointer:(void *)3];
    [pa compact];
    printf("pointer array count %lu second %ld\n", (unsigned long)[pa count], (long)[pa pointerAtIndex:1]);
    NSCache *cache = [[NSCache alloc] init];
    [cache setCountLimit:2];
    [cache setObject:@"a" forKey:@"1"];
    [cache setObject:@"b" forKey:@"2"];
    [cache setObject:@"c" forKey:@"3"];
    printf("cache has 3 %d limit %lu\n", [cache objectForKey:@"3"] != nil, (unsigned long)[cache countLimit]);
    [NSValueTransformer setValueTransformer:[[Upper new] autorelease] forName:@"Upper"];
    NSValueTransformer *vt = [NSValueTransformer valueTransformerForName:@"Upper"];
    printf("transformer %s back %s negate %s names some %d\n", [[vt transformedValue:@"abc"] UTF8String],
        [[vt reverseTransformedValue:@"XY"] UTF8String],
        [[[[NSValueTransformer valueTransformerForName:NSNegateBooleanTransformerName]
            transformedValue:[NSNumber numberWithBool:YES]] description] UTF8String],
        [[NSValueTransformer valueTransformerNames] count] > 3);

    NSPipe *pipe = [NSPipe pipe];
    [[pipe fileHandleForWriting] writeData:[@"pipe data\n" dataUsingEncoding:NSUTF8StringEncoding]];
    [[pipe fileHandleForWriting] closeFile];
    NSData *pd = [[pipe fileHandleForReading] readDataToEndOfFile];
    printf("pipe read %lu bytes\n", (unsigned long)[pd length]);
    NSPipe *p2 = [NSPipe pipe];
    h->bg = [NSMutableString new];
    [[NSNotificationCenter defaultCenter] addObserver:h
                                             selector:@selector(read:)
                                                 name:NSFileHandleReadCompletionNotification
                                               object:[p2 fileHandleForReading]];
    [[p2 fileHandleForReading] readInBackgroundAndNotify];
    [[p2 fileHandleForWriting] writeData:[@"one " dataUsingEncoding:NSUTF8StringEncoding]];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.3]];
    [[p2 fileHandleForWriting] writeData:[@"two" dataUsingEncoding:NSUTF8StringEncoding]];
    [[p2 fileHandleForWriting] closeFile];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:5];
    while (!h->bgdone && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    printf("background read '%s' done %d\n", [h->bg UTF8String], h->bgdone);
    NSFileHandle *nullh = [NSFileHandle fileHandleWithNullDevice];
    printf("null device read %lu\n", (unsigned long)[[nullh readDataToEndOfFile] length]);

    NSOutputStream *os = [NSOutputStream outputStreamToMemory];
    [os open];
    const uint8_t bytes[] = "stream!";
    NSInteger wr = [os write:bytes maxLength:7];
    NSData *sd = [os propertyForKey:NSStreamDataWrittenToMemoryStreamKey];
    [os close];
    NSInputStream *is2 = [NSInputStream inputStreamWithData:sd];
    [is2 open];
    uint8_t rb[16] = {0};
    NSInteger rd = [is2 read:rb maxLength:sizeof rb - 1];
    printf("streams wrote %ld read %ld '%s' status %lu\n", (long)wr, (long)rd, rb, (unsigned long)[is2 streamStatus]);
    [is2 close];
    NSString *sp = [NSString stringWithFormat:@"/tmp/fndq-%d.txt", getpid()];
    NSOutputStream *fs = [NSOutputStream outputStreamToFileAtPath:sp append:NO];
    [fs open];
    [fs write:bytes maxLength:7];
    [fs close];
    NSInputStream *fi = [NSInputStream inputStreamWithFileAtPath:sp];
    [fi open];
    memset(rb, 0, sizeof rb);
    printf(
        "file stream read %ld hasBytes after %d\n", (long)[fi read:rb maxLength:sizeof rb - 1], [fi hasBytesAvailable]);
    [fi close];
    unlink([sp fileSystemRepresentation]);

    NSHost *lh = [NSHost hostWithName:@"localhost"];
    printf("NSHost localhost has 127.0.0.1 %d current names some %d\n", [[lh addresses] containsObject:@"127.0.0.1"],
        [[[NSHost currentHost] names] count] > 0);

    NSError *err = nil;
    NSXMLDocument *doc = [[NSXMLDocument alloc] initWithXMLString:@"<l><i n=\"2\">b</i><i n=\"1\">a</i></l>"
                                                          options:0
                                                            error:&err];
    NSString *xsl =
        @"<xsl:stylesheet version=\"1.0\" xmlns:xsl=\"http://www.w3.org/1999/XSL/Transform\"><xsl:output method=\"text\"/>"
         "<xsl:template match=\"/\"><xsl:for-each select=\"l/i\"><xsl:sort select=\"@n\"/><xsl:value-of select=\".\"/>,</xsl:for-each></xsl:template></xsl:stylesheet>";
    id out = [doc objectByApplyingXSLTString:xsl arguments:nil error:&err];
    NSString *os2 = [out isKindOfClass:[NSData class]]
                        ? [[[NSString alloc] initWithData:out encoding:NSUTF8StringEncoding] autorelease]
                        : [out description];
    printf("XSLT '%s'\n", [os2 UTF8String]);
    NSArray *xq = [doc objectsForXQuery:@"for $i in /l/i order by $i/@n descending return string($i)" error:&err];
    printf("XQuery %s\n", [[xq componentsJoinedByString:@","] UTF8String]);
    NSArray *xp = [doc nodesForXPath:@"//i[@n='2']" error:&err];
    printf("XPath %lu %s\n", (unsigned long)[xp count], [[[xp lastObject] stringValue] UTF8String]);
    [pool release];
    return 0;
}
