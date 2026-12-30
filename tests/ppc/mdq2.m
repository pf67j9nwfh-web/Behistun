/* mdq2: NSMetadataQuery (asynchronous, notifications on the run loop) and NSMetadataItem. Facts only. */
#import <Foundation/Foundation.h>
#include <stdio.h>
@interface W : NSObject {
  @public
    int gathered, updated, progress;
}
@end
@implementation W

- (void)note:(NSNotification *)n {
    if ([[n name] isEqual:NSMetadataQueryDidFinishGatheringNotification])
        gathered++;
    else if ([[n name] isEqual:NSMetadataQueryDidUpdateNotification])
        updated++;
    else if ([[n name] isEqual:NSMetadataQueryGatheringProgressNotification])
        progress++;
}

@end

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    W *w = [W new];
    NSMetadataQuery *q = [NSMetadataQuery new];
    int i;
    BOOL started;
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:w selector:@selector(note:) name:nil object:q];
    [q setPredicate:[NSPredicate predicateWithFormat:@"kMDItemFSName == 'Finder.app'"]];
    started = [q startQuery];
    printf("startQuery %d\n", started);
    for (i = 0; i < 200 && !w->gathered; i++)
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    [q stopQuery];
    printf("gathered %d, gathering now %d\n", w->gathered > 0, [q isGathering]);
    printf("results %s\n", [q resultCount] > 0 ? "some" : "none");
    if ([q resultCount] > 0) {
        NSMetadataItem *it = [q resultAtIndex:0];
        printf("item class ok %d\n", [it isKindOfClass:[NSMetadataItem class]]);
        printf("path %s\n",
            [[it valueForAttribute:(NSString *)kMDItemPath] hasSuffix:@"Finder.app"] ? "Finder.app" : "other");
        printf("display name %s\n", [it valueForAttribute:(NSString *)kMDItemDisplayName] ? "some" : "none");
        printf("results array %s\n", [[q results] count] > 0 ? "some" : "none");
    }
    [nc removeObserver:w];
    [p release];
    return 0;
}
