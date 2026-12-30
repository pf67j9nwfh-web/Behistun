// setup.h - Behistun Setup (setup.m): the assistant that installs what Behistun needs from Apple.
#import <Cocoa/Cocoa.h>

@interface RLSetup : NSObject
+ (instancetype)shared;
/// Shows the assistant; done(YES) when it closes after a successful install.
- (void)showWithCompletion:(void (^)(BOOL installed))done;
/// Goes on with Mac OS X's subsystem, without asking which one. Classic Setup asks for that at its end.
- (void)showMacOSX;
/// The same, for one of the two.
- (void)showMacOSX:(BOOL)sixtyFour;
@end

/// what is installed; each subsystem works without the others
BOOL RLSetupNeeded(void);  // no subsystem is installed
BOOL RLHaveMacOSX(void);  // Behistun Subsystem for 32-bit PowerPC Mac OS X (Snow Leopard's files) is
BOOL RLHaveLeopard(void);  // Behistun Subsystem for 64-bit PowerPC Mac OS X (Leopard's files) is
BOOL RLHaveClassic(void);  // Behistun Subsystem for Classic (Tiger's files) is
#define kSubsystemMacOSX @"Behistun Subsystem for 32-bit PowerPC Mac OS X"
#define kSubsystemLeopard @"Behistun Subsystem for 64-bit PowerPC Mac OS X"
#define kSubsystemClassic @"Behistun Subsystem for Classic"
