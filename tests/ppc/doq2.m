// doq2: Distributed Objects and distributed notifications between two processes: the parent starts itself
// as a server (NSTask), which vends an object under a name and posts a distributed notification when ready;
// the parent calls it, passes itself byref for a callback, and tells it to quit.
#import <Foundation/Foundation.h>
#include <unistd.h>

@protocol Cli
- (oneway void)hello:(in bycopy NSString *)s;
@end
@protocol Srv2
- (int)pid;
- (bycopy NSString *)echo:(in bycopy NSString *)s;
- (int)callBack:(id)client;
- (oneway void)quit;
@end

@interface Server : NSObject <Srv2> {
  @public
    BOOL done;
}
@end
@implementation Server

- (int)pid {
    return getpid();
}

- (NSString *)echo:(NSString *)s {
    return [@"echo:" stringByAppendingString:s];
}

- (int)callBack:(id)client {
    [client hello:@"from server"];
    return 5;
}

- (oneway void)quit {
    done = YES;
}

@end

@interface Client : NSObject <Cli> {
  @public
    NSString *got;
    int ready;
}
@end
@implementation Client

- (oneway void)hello:(NSString *)s {
    got = [s copy];
}

- (void)ready:(NSNotification *)n {
    ready++;
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    if (argc > 2 && !strcmp(argv[1], "serve")) {
        NSString *name = [NSString stringWithUTF8String:argv[2]];
        Server *s = [Server new];
        NSConnection *c = [NSConnection new];
        [c setRootObject:s];
        if (![c registerName:name]) {
            fprintf(stderr, "server: register failed\n");
            return 1;
        }
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:name
                                                                       object:@"ready"
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
        NSDate *end = [NSDate dateWithTimeIntervalSinceNow:20];
        while (!s->done && [end timeIntervalSinceNow] > 0)
            [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                     beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
        [c invalidate];
        return s->done ? 0 : 2;
    }
    NSString *name = [NSString stringWithFormat:@"io.github.behistun.doq2.%d", getpid()];
    Client *cl = [Client new];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:cl selector:@selector(ready:) name:name object:nil];
    NSString *me = [[NSBundle mainBundle] executablePath];
    if (!me) me = [NSString stringWithUTF8String:argv[0]];
    NSTask *t = [NSTask launchedTaskWithLaunchPath:me arguments:[NSArray arrayWithObjects:@"serve", name, nil]];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:15];
    while (!cl->ready && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    printf("ready notification %d\n", cl->ready);
    NSConnection *cc = nil;
    int i;
    for (i = 0; i < 50 && !cc; i++) {
        cc = [NSConnection connectionWithRegisteredName:name host:nil];
        if (!cc) usleep(100000);
    }
    printf("lookup %s\n", cc ? "ok" : "nil");
    id p = [cc rootProxy];
    [p setProtocolForProxy:@protocol(Srv2)];
    printf("server pid is child %d\n", [p pid] == [t processIdentifier]);
    printf("%s\n", [[p echo:@"ping"] UTF8String]);
    printf("callBack %d\n", [p callBack:cl]);
    end = [NSDate dateWithTimeIntervalSinceNow:3];
    while (!cl->got && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    printf("client got %s\n", cl->got ? [cl->got UTF8String] : "(nothing)");
    [p quit];
    [t waitUntilExit];
    printf("server exit %d\n", [t terminationStatus]);
    printf("lookup after exit %s\n", [NSConnection connectionWithRegisteredName:name host:nil] ? "found" : "nil");
    [pool release];
    return 0;
}
