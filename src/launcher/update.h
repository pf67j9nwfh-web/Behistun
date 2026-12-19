// update.h - GitHub Releases auto-update check, download, SHA-256 verify, and installer launch
// for Behistun Launcher (modeled on Tiger-Build's updater).
#import <Cocoa/Cocoa.h>

@interface BHUpdater : NSObject <NSURLSessionDownloadDelegate>
+ (instancetype)sharedUpdater;
- (BOOL)autoCheckEnabled;
- (void)setAutoCheckEnabled:(BOOL)enabled;
- (void)checkForUpdatesAtLaunch;
- (void)checkForUpdatesManual:(id)sender;
@end
