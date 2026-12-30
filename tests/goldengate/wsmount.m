/* wsmount [secs]: prints NSWorkspace did-mount / will-unmount / did-unmount notifications for secs seconds (default 30)
 */
#import <Cocoa/Cocoa.h>
#include <stdlib.h>
@interface W : NSObject
@end
@implementation W

- (void)m:(NSNotification *)n {
    printf("%s %s\n", [[n name] UTF8String], [[[[n userInfo] objectForKey:@"NSDevicePath"] description] UTF8String]);
    fflush(stdout);
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    int secs = argc > 1 ? atoi(argv[1]) : 30, i;
    W *w = [W new];
    NSNotificationCenter *c = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (secs <= 0) secs = 30;
    [c addObserver:w selector:@selector(m:) name:NSWorkspaceDidMountNotification object:nil];
    [c addObserver:w selector:@selector(m:) name:NSWorkspaceDidUnmountNotification object:nil];
    [c addObserver:w selector:@selector(m:) name:NSWorkspaceWillUnmountNotification object:nil];
    printf("watching %d s, %lu volumes\n", secs,
        (unsigned long)[[[NSWorkspace sharedWorkspace] mountedLocalVolumePaths] count]);
    fflush(stdout);
    for (i = 0; i < secs; i++)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:1]];
    printf("done, %lu volumes\n", (unsigned long)[[[NSWorkspace sharedWorkspace] mountedLocalVolumePaths] count]);
    [p release];
    return 0;
}
