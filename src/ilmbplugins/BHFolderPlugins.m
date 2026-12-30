/* The media browser's folder sources: Movies (~/Movies), GarageBand (~/Music/GarageBand) and Photo Booth. The
   framework's ILFolderPluginSDK does the work (as for 10.6's own plug-ins); these name the folder, the title and
   the icon. One source per bundle: BH_PLUGIN picks the class built. */
#import "ilmb.h"

#if BH_PLUGIN == 1
@interface BHMoviesFolderPlugin : ILFolderPluginSDK <ILMediaManagerPlugin_MustImplement>
@end
@implementation BHMoviesFolderPlugin
BH_ALLOC

BH_LOADDATA
+ (void)load {
    BHLog(@"loaded %s", class_getName(self));
}

- (NSString *)folder {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Movies"];
}

- (NSString *)uniqueID {
    return @"Movies Folder Plugin";
}

- (unsigned)mediaTypesSupported {
    return BHMediaMovie;
}

- (NSString *)rootMediaGroupTitle {
    return @"Movies";
}

- (NSImage *)rootMediaGroupIcon {
    return BHIcon(@"iLMBMoviesFolderPlugin", BHNames(@"MBiMovieIcon", @"MB-folder"), 16);
}
#elif BH_PLUGIN == 2
@interface BHGarageBandPlugin : ILFolderPluginSDK <ILMediaManagerPlugin_MustImplement>
@end
@implementation BHGarageBandPlugin
BH_ALLOC

BH_LOADDATA
+ (void)load {
    BHLog(@"loaded %s", class_getName(self));
}

- (NSString *)folder {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Music/GarageBand"];
}

- (NSString *)uniqueID {
    return @"GarageBand Folder Plugin";
}

- (unsigned)mediaTypesSupported {
    return BHMediaAudio;
}

- (NSString *)rootMediaGroupTitle {
    return @"GarageBand";
}

- (NSImage *)rootMediaGroupIcon {
    return BHIcon(@"iLMBGarageBandPlugin", BHNames(@"/Applications/GarageBand.app", @"MBGarageBandSong"), 16);
}
#else
@interface BHPhotoBoothPlugin : ILFolderPluginSDK <ILMediaManagerPlugin_MustImplement>
@end
@implementation BHPhotoBoothPlugin
BH_ALLOC

BH_LOADDATA
+ (void)load {
    BHLog(@"loaded %s", class_getName(self));
}

- (NSString *)folder {
    /* (today's Photo Booth keeps its pictures in a library package; 10.6's in a plain folder) */
    NSString *n = [NSHomeDirectory() stringByAppendingPathComponent:@"Pictures/Photo Booth Library/Pictures"];
    BOOL dir;
    if ([[NSFileManager defaultManager] fileExistsAtPath:n isDirectory:&dir] && dir) return n;
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Pictures/Photo Booth"];
}

- (NSString *)uniqueID {
    return @"Photo Booth Folder Plugin";
}

- (unsigned)mediaTypesSupported {
    return BHMediaImage | BHMediaMovie;
}

- (NSString *)rootMediaGroupTitle {
    return @"Photo Booth";
}

- (NSImage *)rootMediaGroupIcon {
    return BHIcon(@"iLMBPhotoBoothPlugin",
        BHNames(@"/System/Applications/Photo Booth.app", @"/Applications/Photo Booth.app", @"MB-folder"), 16);
}
#endif
- (BOOL)canLoadData {
    BOOL dir;
    BOOL r = [[NSFileManager defaultManager] fileExistsAtPath:[self folder] isDirectory:&dir] && dir;
    BHLog(@"%@ canLoadData %d (%@)", [self rootMediaGroupTitle], r, [self folder]);
    return r;
}

- (id)performLoadData {
    static BOOL added; /* (one instance per plug-in) */
    if (!added && [self canLoadData]) {
        added = YES;
        [self addFolderPath:[self folder]];
    }
    id r = [super performLoadData];
    BHLog(@"%@ performLoadData -> %@", [self rootMediaGroupTitle], r);
    return r;
}

@end
