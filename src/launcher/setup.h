// setup.h - Behistun Setup (setup.m): the assistant that installs what Behistun needs from Apple.
#import <Cocoa/Cocoa.h>

@interface RLSetup : NSObject
+ (instancetype)shared;
/// Shows the assistant; done(YES) when it closes after a successful install.
- (void)showWithCompletion:(void (^)(BOOL installed))done;
@end

/// YES while Behistun's Apple files (Snow Leopard's system) or ppcx are missing.
BOOL RLSetupNeeded(void);
