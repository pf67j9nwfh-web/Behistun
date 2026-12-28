// setup.h - Behistun Setup (setup.m): the assistant that installs what Behistun needs from Apple.
#import <Cocoa/Cocoa.h>

@interface RLSetup : NSObject
+ (instancetype)shared;
/// Shows the assistant; done(YES) when it closes after a successful install.
- (void)showWithCompletion:(void (^)(BOOL installed))done;
/// Goes on with Mac OS X's subsystem, without asking which one. Classic Setup asks for that at its end.
- (void)showMacOSX;
@end

/// what is installed; either subsystem works without the other
BOOL RLSetupNeeded(void);     // neither subsystem is installed
BOOL RLHaveMacOSX(void);      // Behistun Subsystem for 32-bit Mac OS X PowerPC (Snow Leopard's files) is
BOOL RLHaveClassic(void);     // Behistun Subsystem for Classic (Tiger's files) is
#define kSubsystemMacOSX @"Behistun Subsystem for 32-bit Mac OS X PowerPC"
#define kSubsystemClassic @"Behistun Subsystem for Classic"
