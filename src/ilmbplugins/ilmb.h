/* ilmb.h - the parts of 10.6's private iLifeMediaBrowser.framework (2.5.5) that Behistun's PowerPC media browser
   plug-ins use. Signatures are the framework's own (its Objective-C type encodings); nothing of Apple's is copied.

   10.6.8's media browser keeps every source (iPhoto, iTunes, Movies, GarageBand...) in plug-ins in
   /Library/Application Support/iLifeMediaBrowser/Plug-Ins, and Apple built them for Intel only: in a PowerPC
   process none loads, and iWork '09's Media browser had no sources at all. These are PowerPC plug-ins of our own
   with the same sources, reading iPhoto's AlbumData.xml and iTunes' library XML (Behistun Media writes both from
   today's Photos and Music). */
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#include <objc/runtime.h>
#include <unistd.h>

/* media types (a mask): ILMediaObject's mediaType and the managers' mediaTypesSupported */
enum { BHMediaAudio = 1, BHMediaImage = 2, BHMediaMovie = 4 };

@interface ILMediaObject : NSObject
- (id)initWithMediaType:(unsigned)type name:(NSString *)name;
- (void)setID:(NSString *)i;
- (void)setName:(NSString *)n;
- (void)setPath:(NSString *)p;
- (void)setURL:(NSURL *)u;
- (void)setIcon:(NSImage *)i;
- (void)setThumbnailPath:(NSString *)p;
- (void)setModificationDate:(NSDate *)d;
- (void)setMediaSourceType:(unsigned)t;
- (void)setSourceProperties:(NSDictionary *)d;
- (void)setSourcePluginIdentifier:(NSString *)s;
- (void)setAttribute:(id)v forKey:(NSString *)k;
- (unsigned)mediaType;
@end

@interface ILMediaGroup : NSObject
- (id)initWithTypeIdentifier:(NSString *)t;
- (void)setID:(NSString *)i;
- (void)setName:(NSString *)n;
- (void)setIcon:(NSImage *)i;
- (void)setURL:(NSURL *)u;
- (void)setPath:(NSString *)p;
- (void)setParentID:(NSString *)p;
- (void)setAttributes:(NSDictionary *)a;
- (void)setChildGroups:(NSArray *)c;
- (void)setMediaObjects:(NSArray *)m;
- (void)setModificationDate:(NSDate *)d;
- (void)setSourcePluginIdentifier:(NSString *)s;
- (NSString *)typeIdentifier;
- (NSArray *)childGroups;
@end

/* the plug-in manager uses only classes that adopt this (10.6's own plug-ins all do) */
@protocol ILMediaManagerPlugin_MustImplement
@end

@interface ILMediaManager : NSObject
- (NSString *)pluginIdentifier;
- (NSBundle *)pluginBundle;
- (id)performLoadData;
- (void)setModificationDate:(NSDate *)d;
- (BOOL)canLoadData;
- (NSString *)rootMediaGroupTitle;
@end
@interface ILiPhotoMediaManager : ILMediaManager
@end
@interface ILiTunesMediaManager : ILMediaManager
@end
@interface ILFolderPluginSDK : ILMediaManager
- (void)addFolderPath:(NSString *)p;
- (void)addFolderPaths:(NSArray *)p;
@end

/* shared helpers (ilmb_common.m) */
NSString *BHFileURL(NSString *path); /* file://localhost/... as iPhoto and iTunes wrote them */
NSString *BHPathFromURL(NSString *url);
NSImage *BHIcon(NSString *plugin, NSArray *names, CGFloat size); /* from today's macOS media browser plug-ins */
NSString *BHIAppsDatabase(NSString *key); /* first existing file of com.apple.iApps' <key> */
/* The framework tells group types apart by its own constant strings (pointers, not text): a type is the
   framework's ILiPhoto...TypeIdentifier / ILiTunes...TypeIdentifier when it has one (else its type number is 0). */
NSString *BHConst(const char *sym, NSString *fallback);
#define IPT(n) BHConst("ILiPhoto" #n "TypeIdentifier", @"com.apple.iPhoto." #n)
#define ITT(n) BHConst("ILiTunes" #n "TypeIdentifier", @"com.apple.iTunes." #n)
/* PowerPC Objective-C is the 1.0 runtime, whose instance variables are fragile: a subclass's size is fixed when it
   is compiled, from the superclass as declared here (without the framework's instance variables). An instance is
   made as large as the framework's own superclass is at run time instead (and these classes have no variables of
   their own): built from the declarations alone, a plug-in was too small for ILMediaManager's variables, and Pages
   crashed loading the plug-ins. */
id BHAlloc(Class cls, NSZone *z);
#define BH_ALLOC                       \
    +(id)allocWithZone : (NSZone *)z { \
        return BHAlloc(self, z);       \
    }
/* PPCX_ILMB_DEBUG=1: what the plug-ins are asked, on stderr */
void BHLog(NSString *fmt, ...);
/* -loadData: in the framework's PowerPC code ILMediaManager's loading is left out (-loadData and -_performLoadData
   are empty: 10.6's media browser loads on Intel only); the plug-ins do what the Intel code does - -performLoadData on
   a thread of its own, then the root group set on the main thread, with -loading on meanwhile (the browser's spinner
   and "Loading..." follow it). */
@interface NSObject (BHLoad)
- (void)setRootMediaGroup:(id)g;
- (void)setLoading:(BOOL)b;
- (void)setLoaded;
- (BOOL)isLoading;
@end
void BHLoad(id manager);
#define BH_LOADDATA   \
    -(void)loadData { \
        BHLoad(self); \
    }
#define BHNames(...) [NSArray arrayWithObjects:__VA_ARGS__, nil]
