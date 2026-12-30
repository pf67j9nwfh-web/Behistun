/* ipc.m: programs of the two Mac OS X subsystems talk to each other (ipc.sh): Distributed Objects, distributed
 * notifications, CFMessagePort, shared memory, semaphores */
#import <Foundation/Foundation.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <semaphore.h>
#include <notify.h>
#include <fcntl.h>
@protocol P
- (bycopy NSString *)hi:(bycopy NSString *)s num:(double)d;
- (oneway void)bye;
@end
@interface S : NSObject <P> {
  @public
    int notes;
    BOOL done;
}
@end
@implementation S

- (bycopy NSString *)hi:(bycopy NSString *)s num:(double)d {
    return [NSString stringWithFormat:@"%@/%d/%.2f", s, (int)sizeof(long) * 8, d];
}

- (oneway void)bye {
    done = YES;
}

- (void)n:(NSNotification *)n {
    notes++;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"bh.ipc.pong"
                                                                   object:[[n userInfo] objectForKey:@"k"]];
}

- (void)p:(NSNotification *)n {
    if ([[n object] isEqual:@"v\u00e9"]) notes++;
}

@end

static CFDataRef cb(CFMessagePortRef p, SInt32 i, CFDataRef d, void *x) {
    SInt32 v = CFSwapInt32HostToBig(i * 2 + (d ? CFDataGetLength(d) : 0));
    if (d && CFDataGetLength(d) > 100000) {
        CFMutableDataRef m = CFDataCreateMutable(0, 0);
        CFDataSetLength(m, 70000);
        CFDataReplaceBytes(m, CFRangeMake(0, 4), (UInt8 *)&v, 4);
        return m;
    }
    return CFDataCreate(0, (UInt8 *)&v, 4);
}

int main(int c, char **v) {
    NSAutoreleasePool *a = [NSAutoreleasePool new];
    S *s = [[S new] autorelease];
    NSRunLoop *r = [NSRunLoop currentRunLoop];
    NSDistributedNotificationCenter *dc = [NSDistributedNotificationCenter defaultCenter];
    if (!strcmp(v[1], "serve")) {
        NSConnection *cn = [NSConnection defaultConnection];
        [cn setRootObject:s];
        printf("register %d\n", [cn registerName:@"bh.ipc.do"]);
        [dc addObserver:s
                      selector:@selector(n:)
                          name:@"bh.ipc.ping"
                        object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        CFMessagePortRef mp = CFMessagePortCreateLocal(0, CFSTR("bh.ipc.mp"), cb, 0, 0);
        if (mp)
            CFRunLoopAddSource(
                CFRunLoopGetCurrent(), CFMessagePortCreateRunLoopSource(0, mp, 0), kCFRunLoopCommonModes);
        int fd = shm_open("/bh.ipc", O_CREAT | O_RDWR, 0600);
        ftruncate(fd, 4096);
        int *m = mmap(0, 4096, 3, MAP_SHARED, fd, 0);
        m[0] = 0x01020304;
        sem_t *sem = sem_open("/bh.ipcs", O_CREAT, 0600, 0);
        int id = shmget(0x6268, 4096, IPC_CREAT | 0600);
        double *d = shmat(id, 0, 0);
        d[0] = 3.25;
        fflush(stdout);
        NSDate *e = [NSDate dateWithTimeIntervalSinceNow:20];
        while (!s->done && [e timeIntervalSinceNow] > 0)
            [r runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:.2]];
        printf("server: done %d notes %d shm %x sem %d sysv %.2f\n", s->done, s->notes, m[1], sem_trywait(sem), d[1]);
        shm_unlink("/bh.ipc");
        sem_unlink("/bh.ipcs");
        shmctl(id, IPC_RMID, 0);
        return 0;
    }
    id<P> o = (id)[NSConnection rootProxyForConnectionWithRegisteredName:@"bh.ipc.do" host:nil];
    [(id)o setProtocolForProxy:@protocol(P)];
    printf("DO: %s\n", [[o hi:@"h\u00e9" num:1.5] UTF8String]);
    fflush(stdout);
    [dc addObserver:s
                  selector:@selector(p:)
                      name:@"bh.ipc.pong"
                    object:nil
        suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [dc postNotificationName:@"bh.ipc.ping"
                      object:nil
                    userInfo:[NSDictionary dictionaryWithObject:@"v\u00e9" forKey:@"k"]
          deliverImmediately:YES];
    NSDate *e = [NSDate dateWithTimeIntervalSinceNow:3];
    while (!s->notes && [e timeIntervalSinceNow] > 0)
        [r runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:.2]];
    printf("notes %d\n", s->notes);
    CFMessagePortRef mp = CFMessagePortCreateRemote(0, CFSTR("bh.ipc.mp"));
    CFDataRef out = 0;
    SInt32 st =
        mp ? CFMessagePortSendRequest(mp, 21, CFDataCreate(0, (UInt8 *)"abc", 3), 2, 2, kCFRunLoopDefaultMode, &out)
           : -99;
    printf("port %d %d\n", (int)st, out ? (int)CFSwapInt32BigToHost(*(SInt32 *)CFDataGetBytePtr(out)) : -1);
    {
        UInt8 *big = calloc(1, 100001);
        out = 0;
        st =
            mp ? CFMessagePortSendRequest(mp, 5, CFDataCreate(0, big, 100001), 2, 2, kCFRunLoopDefaultMode, &out) : -99;
        printf("big %d %d %d\n", (int)st, out ? (int)CFDataGetLength(out) : -1,
            out ? (int)CFSwapInt32BigToHost(*(SInt32 *)CFDataGetBytePtr(out)) : -1);
        st = CFMessagePortSendRequest(mp, 7, 0, 2, 2, kCFRunLoopDefaultMode, &out);
        printf("empty %d %d\n", (int)st, st ? -1 : (int)CFSwapInt32BigToHost(*(SInt32 *)CFDataGetBytePtr(out)));
    }
    int fd = shm_open("/bh.ipc", O_RDWR, 0600);
    int *m = mmap(0, 4096, 3, MAP_SHARED, fd, 0);
    printf("shm %x\n", m[0]);
    m[1] = 0xbeef;
    sem_post(sem_open("/bh.ipcs", 0));
    double *d = shmat(shmget(0x6268, 4096, 0600), 0, 0);
    printf("sysv %.2f\n", d[0]);
    d[1] = 6.5;
    [o bye];
    [a release];
    return 0;
}
