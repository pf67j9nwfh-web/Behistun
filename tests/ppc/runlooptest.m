/* runlooptest: run-loop deliveries in an idle Cocoa app (no user events).
   Logs when a delayed perform, an NSTimer and a performSelectorOnMainThread from another thread
   fire, relative to when they were due, then quits. Build on Snow Leopard:
     gcc -arch ppc -framework Cocoa -o runlooptest runlooptest.m */
#import <Cocoa/Cocoa.h>
#include <sys/time.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static double t0;

@interface T : NSObject {
    int nDelay, nTimer, nMain;
    double due;
    NSWindow *win;
}
@end
@implementation T

- (void)delayed:(id)x {
    double late = now() - due;
    printf("delayed perform %d: %.0f ms late\n", nDelay, late * 1000);
    fflush(stdout);
    if (++nDelay < 5) {
        due = now() + 0.2;
        [self performSelector:@selector(delayed:) withObject:nil afterDelay:0.2];
    } else
        [self startTimer];
}

- (void)startTimer {
    due = now() + 0.1;
    [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(timer:) userInfo:nil repeats:YES];
}

- (void)timer:(NSTimer *)tm {
    double late = now() - due;
    due += 0.1;
    printf("timer %d: %.0f ms late\n", nTimer, late * 1000);
    fflush(stdout);
    if (++nTimer >= 5) {
        [tm invalidate];
        [NSThread detachNewThreadSelector:@selector(bg:) toTarget:self withObject:nil];
    }
}

- (void)bg:(id)x {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    int i;
    for (i = 0; i < 5; i++) {
        usleep(200000);
        [self performSelectorOnMainThread:@selector(onMain:)
                               withObject:[NSNumber numberWithDouble:now()]
                            waitUntilDone:NO];
    }
    [p release];
}

- (void)onMain:(NSNumber *)sent {
    printf("main-thread perform %d: %.0f ms after it was sent\n", nMain, (now() - [sent doubleValue]) * 1000);
    fflush(stdout);
    if (++nMain >= 5) {
        /* a delayed perform with a zero delay, as iWork's canvas uses to redraw */
        due = now();
        [self performSelector:@selector(zero:) withObject:nil afterDelay:0.0];
    }
}

- (void)zero:(id)x {
    printf("zero-delay perform: %.0f ms\n", (now() - due) * 1000);
    printf("total %.1f s\n", now() - t0);
    fflush(stdout);
    [NSApp terminate:nil];
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 200, 100)
                                      styleMask:NSTitledWindowMask
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    [win setTitle:@"runlooptest"];
    [win orderFront:nil];
    due = now() + 0.2;
    [self performSelector:@selector(delayed:) withObject:nil afterDelay:0.2];
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    t0 = now();
    [NSApplication sharedApplication];
    [NSApp setDelegate:[T new]];
    [NSApp run];
    [p release];
    return 0;
}
