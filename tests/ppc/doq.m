// doq: Distributed Objects and distributed notifications (NSConnection over Mach and socket ports,
// NSPortNameServer, proxies, byref/bycopy/oneway, exceptions across a connection, NSDistributedNotificationCenter
// with userInfo). Server runs in a second thread with its own run loop.
#import <Foundation/Foundation.h>
#include <unistd.h>

@protocol DOQ
- (int)add:(int)a to:(int)b;
- (bycopy NSString *)upper:(in bycopy NSString *)s;
- (bycopy NSArray *)reverse:(in bycopy NSArray *)a;
- (oneway void)note:(in bycopy NSString *)s;
- (NSString *)lastNote;
- (double)half:(double)d;
- (void)fail;
- (void)fill:(out int *)p;
- (NSDictionary *)dict;
@end

@interface Srv : NSObject <DOQ> {
    NSString *last;
}
@end
@implementation Srv

- (int)add:(int)a to:(int)b {
    return a + b;
}

- (NSString *)upper:(NSString *)s {
    return [s uppercaseString];
}

- (NSArray *)reverse:(NSArray *)a {
    return [[a reverseObjectEnumerator] allObjects];
}

- (oneway void)note:(NSString *)s {
    [last release];
    last = [s copy];
}

- (NSString *)lastNote {
    return last ? last : @"(none)";
}

- (double)half:(double)d {
    return d / 2;
}

- (void)fail {
    [NSException raise:@"DOQFail" format:@"failed %d", 42];
}

- (void)fill:(int *)p {
    *p = 1234;
}

- (NSDictionary *)dict {
    return [NSDictionary dictionaryWithObjectsAndKeys:@"v", @"k", [NSNumber numberWithInt:7], @"n", nil];
}

@end

static NSString *gName;
static volatile int gReady;
static NSSocketPort *gSock;

@interface Runner : NSObject
@end
@implementation Runner

- (void)serve:(id)unused {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    Srv *s = [Srv new];
    NSConnection *c = [NSConnection new];
    [c setRootObject:s];
    BOOL ok = [c registerName:gName];
    printf("registerName %d\n", ok);
    gSock = [[NSSocketPort alloc] init];
    NSConnection *c2 = [NSConnection connectionWithReceivePort:gSock sendPort:nil];
    [c2 setRootObject:s];
    [c2 retain];
    gReady = 1;
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:20]];
    [pool release];
}

@end

@interface Obs : NSObject {
  @public
    int count;
    NSString *info;
}
@end
@implementation Obs

- (void)got:(NSNotification *)n {
    count++;
    [info release];
    info = [[NSString stringWithFormat:@"%@ obj %@ info %@", [n name], [n object], [[n userInfo] objectForKey:@"x"]]
        retain];
}

@end

static void exercise(id p, const char *how) {
    [p setProtocolForProxy:@protocol(DOQ)];
    printf("%s add %d\n", how, [p add:40 to:2]);
    printf("%s upper %s\n", how, [[p upper:@"héllo"] UTF8String]);
    printf("%s reverse %s\n", how,
        [[[p reverse:[NSArray arrayWithObjects:@"a", @"b", @"c", nil]] componentsJoinedByString:@","] UTF8String]);
    [p note:@"one-way"];
    printf("%s half %.3f\n", how, [p half:5.0]);
    usleep(200000);
    printf("%s lastNote %s\n", how, [[p lastNote] UTF8String]);
    int v = 0;
    [p fill:&v];
    printf("%s out %d\n", how, v);
    NSDictionary *d = [p dict];
    printf("%s dict k=%s n=%d count %u\n", how, [[d objectForKey:@"k"] UTF8String], [[d objectForKey:@"n"] intValue],
        (unsigned)[d count]);
    @try {
        [p fail];
        printf("%s fail: no exception\n", how);
    } @catch (NSException *e) { printf("%s exception %s: %s\n", how, [[e name] UTF8String], [[e reason] UTF8String]); }
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    gName = [[NSString stringWithFormat:@"io.github.behistun.doq.%d", getpid()] retain];
    [NSThread detachNewThreadSelector:@selector(serve:) toTarget:[Runner new] withObject:nil];
    while (!gReady) usleep(10000);

    NSConnection *cc = [NSConnection connectionWithRegisteredName:gName host:nil];
    printf("lookup %s\n", cc ? "ok" : "nil");
    id p = [cc rootProxy];
    printf("proxy class %s\n", [NSStringFromClass([p class]) UTF8String]);
    exercise(p, "mach");
    printf("isProxy %d\n", [p isProxy]);
    NSPort *np = [[NSMachBootstrapServer sharedInstance] portForName:gName];
    printf("bootstrap portForName %s\n", np ? "ok" : "nil");
    printf("missing name %s\n",
        [NSConnection connectionWithRegisteredName:@"io.github.behistun.doq.none" host:nil] ? "found" : "nil");

    NSSocketPort *sp = [[NSSocketPort alloc] initRemoteWithProtocolFamily:[gSock protocolFamily]
                                                               socketType:[gSock socketType]
                                                                 protocol:[gSock protocol]
                                                                  address:[gSock address]];
    NSConnection *sc = [NSConnection connectionWithReceivePort:nil sendPort:sp];
    id q = [sc rootProxy];
    exercise(q, "socket");

    Obs *o = [Obs new];
    NSDistributedNotificationCenter *dc = [NSDistributedNotificationCenter defaultCenter];
    [dc addObserver:o selector:@selector(got:) name:@"io.github.behistun.doq.note" object:nil];
    [dc postNotificationName:@"io.github.behistun.doq.note"
                      object:@"me"
                    userInfo:[NSDictionary dictionaryWithObject:@"y" forKey:@"x"]
          deliverImmediately:YES];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:2]];
    printf("distributed count %d: %s\n", o->count, o->info ? [o->info UTF8String] : "(none)");
    [dc setSuspended:YES];
    [dc postNotificationName:@"io.github.behistun.doq.note" object:@"me" userInfo:nil deliverImmediately:NO];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
    printf("while suspended count %d\n", o->count);
    [dc setSuspended:NO];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:2]];
    printf("after resume count %d\n", o->count);
    [dc removeObserver:o];
    [dc postNotificationName:@"io.github.behistun.doq.note" object:@"me" userInfo:nil deliverImmediately:YES];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
    printf("after remove count %d\n", o->count);
    [cc invalidate];
    printf("invalidated valid %d\n", [cc isValid]);
    [pool release];
    return 0;
}
