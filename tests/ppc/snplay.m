/* snplay: an NSSound plays to its end (delegate's sound:didFinishPlaying:), isPlaying while it does. */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
@interface D : NSObject {
  @public
    int done, ok;
}
@end
@implementation D

- (void)sound:(NSSound *)s didFinishPlaying:(BOOL)f {
    done = 1;
    ok = f;
}

@end

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    NSSound *s = [[NSSound alloc] initWithContentsOfFile:@"/System/Library/Sounds/Tink.aiff" byReference:YES];
    D *d = [D new];
    int i, wasplaying = 0;
    NSDate *t0 = [NSDate date];
    printf("loaded %d\n", s != nil);
    [s setDelegate:d];
    printf("play %d\n", [s play]);
    for (i = 0; i < 100 && !d->done; i++) {
        if ([s isPlaying]) wasplaying = 1;
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    }
    printf("was playing %d, finished %d (ok %d), in time %d\n", wasplaying, d->done, d->ok,
        -[t0 timeIntervalSinceNow] < 4.0);
    [p release];
    return 0;
}
