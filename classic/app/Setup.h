/* Classic Setup: the assistant that installs the Classic subsystem from Tiger's and Mac OS 9's discs (Setup.m). */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
@class SetupBackground, SetupCard;
@interface SetupPage : NSView {
}
@end
@interface SetupController : NSObject {
    NSWindow *window;
    SetupBackground *back;
    NSView *page;
    SetupCard *zone;
    NSButton *nextButton, *backButton;
    NSProgressIndicator *bar;
    NSTextField *phase;
    NSTextView *logView;
    int cur, stopTicks;
    CFAbsoluteTime doneAt;
    BOOL busy, finished, scanning, scanAgain;
    NSProgressIndicator *scanSpin;
    NSTextField *scanLabel;
    int diskGB;
    NSPopUpButton *popup;
    NSString *tigerPath, *tigerKind, *tigerName, *tigerIcon, *langPath, *langName, *os9Path, *os9Kind, *failure;
    NSMutableArray *images, *found, *queue;
    NSMutableString *log, *partial;
    NSFileHandle *out;
}
+ (SetupController *)shared;
- (void)show;
- (BOOL)isOpen;
- (BOOL)mayQuit;
- (void)go:(int)n;
- (void)pageWelcome;
- (void)pageTiger;
- (void)pageMacOS9;
- (void)pageInstall;
- (void)pageDone;
- (void)tigerState;
- (void)os9State;
- (void)choose:(NSString *)p;
- (void)examine:(NSString *)p image:(NSString *)img;
- (void)keep;
- (void)scan;
- (void)takeTiger:(NSString *)p kind:(NSString *)k name:(NSString *)n icon:(NSString *)i;
- (void)takeMacOS9:(NSString *)k;
- (void)chooseAll:(NSArray *)f;
- (void)nextInQueue;
- (void)found:(NSString *)p kind:(NSString *)k;
- (void)takeLanguages:(NSString *)p name:(NSString *)n;
- (BOOL)good:(NSString *)k;
- (void)os9Button;
- (void)os9:(NSString *)k shown:(NSString *)shown;
- (void)install;
- (void)finish:(BOOL)start;
- (void)cleanUp;
@end
BOOL ClassicInstalled(void); /* Apple's Classic, patched by the Classic subsystem, is there */
BOOL MacOS9Installed(void); /* a System Folder that Classic can use, on any disk */
NSArray *SystemFolders(void);
/* a folder in a System Folder, by its name there */
NSString *FolderOfType(NSString *folder, OSType t, NSString *english);
/* the language of Mac OS 9, if Classic's files for it aren't installed, although Tiger has them */
NSString *ClassicLacksLanguage(void);
void UseSystemFolder(NSString *p);
void ChooseSystemFolderIfNone(void);
BOOL ClassicRunning(void);
NSString *Support(void); /* ~/Library/Application Support/Behistun Subsystem for Classic */
void MountMacOS9(void);
NSString *Run(NSString *tool, NSArray *args); /* output of a short command */
void ForgetClassicDomain(void);
NSString *Root(void); /* the folder Behistun is in, or nil */
NSString *ClassicRoot(void);
NSMutableDictionary *GuestEnvironment(void);
NSString *ChosenSystemFolder(void);
NSString *Mac9UserEncoding(NSString *folder);
void FillSizes(NSPopUpButton *b, int s);
NSArray *Mac9Disk(void);
NSString *ResizeMac9Disk(int gb);
