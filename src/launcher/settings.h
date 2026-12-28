// settings.h - Behistun Launcher's App Settings window (settings.m)
#import <Cocoa/Cocoa.h>
@interface RLSettingsController : NSObject
+ (instancetype)shared;
// key nil: All Apps. apps: the listed apps as { key, title } for the window's popup menu.
- (void)showForKey:(NSString *)key title:(NSString *)title apps:(NSArray<NSDictionary *> *)apps;
@end
#define RLSettingsChangedNotification @"RLSettingsChanged"
NSString *RLSettingsKeyForPath(NSString *path);   // the settings key the behistun script uses for it
NSString *RLSettingsGet(NSString *key, NSString *name);                                   // one variable of an app, nil: not set
void RLSettingsSet(NSString *key, NSString *title, NSString *name, NSString *value);      // nil: take it out
BOOL RLSettingsExist(NSString *key);              // an app's own settings file (key nil: All Apps)
