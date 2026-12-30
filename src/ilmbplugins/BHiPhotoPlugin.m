/* iPhoto in the media browser: iPhoto's AlbumData.xml (iPhoto '09's own, or Behistun Media's from Photos) as the
   groups the 10.6 iPhoto plug-ins made - iPhoto, Events (one per roll), Photos, Last Import, Last 12 Months,
   Flagged, then the albums (folders with theirs). Types, IDs and attributes as 10.6's iPhoto 9 plug-in gave them
   (dumped on the Snow Leopard Mac). */
#import "ilmb.h"
#include <objc/message.h>

@interface BHiPhotoPlugin : ILiPhotoMediaManager <ILMediaManagerPlugin_MustImplement>
@end

static NSString *const kSrc = @"com.apple.iPhoto";

static NSArray *iconNames(NSString *t) {
    if ([t hasSuffix:@".EventsFolder"]) return BHNames(@"Moments", @"MB-folder");
    if ([t hasSuffix:@".RollAlbum"]) return BHNames(@"Moment", @"MB-folder");
    if ([t hasSuffix:@".LibraryAlbum"]) return BHNames(@"PhotosGroup", @"MB-folder");
    if ([t hasSuffix:@".SpecialAlbum"]) return BHNames(@"lastImportGroup", @"MB-folder");
    if ([t hasSuffix:@".MonthAlbum"]) return BHNames(@"Year", @"MB-folder");
    if ([t hasSuffix:@".FlaggedAlbum"]) return BHNames(@"Favorites", @"MBFlag");
    if ([t hasSuffix:@".SmartAlbum"]) return BHNames(@"SmartAlbum", @"MB-folder");
    if ([t hasSuffix:@".FolderAlbum"]) return BHNames(@"Folder", @"MB-folder");
    if ([t hasSuffix:@".FacesAlbum"]) return BHNames(@"Faces", @"MB-folder");
    if ([t hasSuffix:@".PlacesAlbum"]) return BHNames(@"Places", @"MB-folder");
    return BHNames(@"Album", @"MB-folder");
}

static unsigned groupType(id g) {
    unsigned (*f)(id, SEL) = (unsigned (*)(id, SEL))objc_msgSend;
    return [g respondsToSelector:@selector(type)] ? f(g, @selector(type)) : 0;
}

@implementation BHiPhotoPlugin
BH_ALLOC

BH_LOADDATA
+ (void)load {
    BHLog(@"loaded %s", class_getName(self));
}

- (NSString *)uniqueID {
    return @"iPhoto Media Manager";
}

- (NSString *)dBasePath {
    NSString *p = BHIAppsDatabase(@"iPhotoRecentDatabases");
    return p ? p : @"";
}

- (BOOL)canLoadData {
    BOOL r = [[NSFileManager defaultManager] fileExistsAtPath:[self dBasePath]];
    BHLog(@"%s canLoadData %d (%@)", "iPhoto", r, [self dBasePath]);
    return r;
}

- (unsigned)mediaTypesSupported {
    return BHMediaAudio | BHMediaImage | BHMediaMovie;
}

- (unsigned)displayMediaTypesForBrowserType:(unsigned)t {
    switch (t) {
    case 0: return BHMediaAudio;
    case 1: return BHMediaImage | BHMediaMovie;
    case 2: return BHMediaMovie;
    case 3: return 7;
    }
    return 0;
}

- (NSString *)rootMediaGroupTitle {
    return @"iPhoto";
}

- (NSImage *)rootMediaGroupIcon {
    return BHIcon(@"iLMBPhotosPlugin",
        BHNames(@"/Applications/iPhoto.app", @"/System/Applications/Photos.app", @"/Applications/Photos.app",
            @"PhotosGroup"),
        16);
}

- (NSImage *)iconForMediaGroupTypeIdentifier:(NSString *)t {
    if ([t hasSuffix:@".RootGroup"]) return [self rootMediaGroupIcon];
    return BHIcon(@"iLMBPhotosPlugin", iconNames(t), 18);
}

- (BOOL)shouldDisplayChildGroupsForMediaGroup:(id)g {
    NSString *t = [g typeIdentifier];
    return !([t hasSuffix:@".EventsFolder"] || [t hasSuffix:@".RollAlbum"]);
}

- (BOOL)mediaGroupSupportsSkimming:(id)g {
    return [[g typeIdentifier] hasSuffix:@".EventsFolder"];
}

// An album for the media browser, with the photos named by keys and the attributes iPhoto's own plug-in gives.
static ILMediaGroup *makeGroup(BHiPhotoPlugin *self, NSString *type, NSString *gid, NSString *name, NSString *parent,
    NSArray *keys, NSDictionary *objs, NSDictionary *extra) {
    ILMediaGroup *g = [[[NSClassFromString(@"ILMediaGroup") alloc] initWithTypeIdentifier:type] autorelease];
    NSMutableArray *ids = [NSMutableArray array], *mo = [NSMutableArray array];
    for (id k in keys) {
        ILMediaObject *o = [objs objectForKey:[k description]];
        if (o) {
            [mo addObject:o];
            [ids addObject:[(id)o valueForKey:@"ID"]];
        }
    }
    NSMutableDictionary *a = [NSMutableDictionary dictionaryWithObjectsAndKeys:gid, @"AlbumId", name, @"AlbumName", ids,
        @"KeyList", [NSNumber numberWithUnsignedInt:(unsigned)[mo count]], @"PhotoCount", nil];
    if (parent) [a setObject:parent forKey:@"Parent"];
    if ([ids count]) [a setObject:[ids objectAtIndex:0] forKey:@"KeyPhotoKey"];
    if (extra) [a addEntriesFromDictionary:extra];
    unsigned ty = groupType(g);
    /* (the root's is 200) */
    if (ty) [a setObject:[NSNumber numberWithUnsignedInt:ty > 200 ? ty - 200 : ty] forKey:@"Album Type"];
    [g setID:gid];
    [g setName:name];
    if (parent) [g setParentID:parent];
    [g setAttributes:a];
    [g setMediaObjects:mo];
    [g setIcon:[self iconForMediaGroupTypeIdentifier:type]];
    return g;
}

// Reads iPhoto's AlbumData.xml and returns the tree of its events and albums, nil if it can't be read.
- (id)performLoadData {
    NSString *path = [self dBasePath];
    BHLog(@"%s performLoadData %@", "iPhoto", path);
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:path];
    if (!d) return nil;
    NSDictionary *fa = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:NULL];
    if ([fa fileModificationDate]) [self setModificationDate:[fa fileModificationDate]];
    Class OC = NSClassFromString(@"ILMediaObject");
    NSDictionary *images = [d objectForKey:@"Master Image List"];
    NSMutableDictionary *objs = [NSMutableDictionary dictionaryWithCapacity:[images count]];
    for (NSString *key in images) {
        NSDictionary *im = [images objectForKey:key];
        if (![im isKindOfClass:[NSDictionary class]]) continue;
        BOOL movie = [[im objectForKey:@"MediaType"] isEqual:@"Movie"];
        NSString *ip = [im objectForKey:@"ImagePath"], *tp = [im objectForKey:@"ThumbPath"];
        NSString *name = [im objectForKey:@"Caption"];
        if (![name length]) name = [[ip lastPathComponent] stringByDeletingPathExtension];
        NSString *oid = [im objectForKey:@"GUID"];
        if (![oid length]) oid = key;
        ILMediaObject *o = [[[OC alloc] initWithMediaType:movie ? BHMediaMovie : BHMediaImage
                                                     name:name ? name : @""] autorelease];
        [o setID:oid];
        if (ip) {
            [o setPath:ip];
            [o setURL:[NSURL URLWithString:BHFileURL(ip)]];
        }
        if (tp) [o setThumbnailPath:tp];
        id md = [im objectForKey:@"ModDateAsTimerInterval"];
        if (md) [o setModificationDate:[NSDate dateWithTimeIntervalSinceReferenceDate:[md doubleValue]]];
        [o setMediaSourceType:257];
        [o setSourcePluginIdentifier:kSrc];
        NSMutableDictionary *sp = [[im mutableCopy] autorelease];
        [sp setObject:oid forKey:@"ID"];
        [sp setObject:name ? name : @"" forKey:@"Name"];
        if (ip && ![sp objectForKey:@"OriginalPath"]) [sp setObject:ip forKey:@"OriginalPath"];
        if (![sp objectForKey:@"Flagged"]) [sp setObject:[NSNumber numberWithBool:NO] forKey:@"Flagged"];
        if (![sp objectForKey:@"Hidden"]) [sp setObject:[NSNumber numberWithBool:NO] forKey:@"Hidden"];
        [o setSourceProperties:sp];
        [objs setObject:o forKey:key];
    }
    NSArray *albums = [d objectForKey:@"List of Albums"], *rolls = [d objectForKey:@"List of Rolls"];
    NSArray *allKeys = nil;
    for (NSDictionary *a in albums)
        if ([[a objectForKey:@"Master"] boolValue]) {
            allKeys = [a objectForKey:@"KeyList"];
            break;
        }
    if (!allKeys) allKeys = [[images allKeys] sortedArrayUsingSelector:@selector(compare:)];

    NSMutableArray *top = [NSMutableArray array];
    if ([rolls count]) {
        NSMutableArray *ev = [NSMutableArray array], *evKeys = [NSMutableArray array];
        for (NSDictionary *r in rolls) {
            NSString *rid = [NSString stringWithFormat:@"Roll-%@", [r objectForKey:@"RollID"]];
            NSString *rn = [r objectForKey:@"RollName"];
            NSMutableDictionary *x = [NSMutableDictionary dictionary];
            for (NSString *k in [NSArray arrayWithObjects:@"RollID", @"RollName", @"RollDateAsTimerInterval", nil])
                if ([r objectForKey:k]) [x setObject:[r objectForKey:k] forKey:k];
            ILMediaGroup *g = makeGroup(
                self, IPT(RollAlbum), rid, rn ? rn : rid, @"AllProjectsItem", [r objectForKey:@"KeyList"], objs, x);
            id kp = [objs objectForKey:[[r objectForKey:@"KeyPhotoKey"] description]];
            if (kp) {
                NSMutableDictionary *aa = [[[g valueForKey:@"attributes"] mutableCopy] autorelease];
                [aa setObject:[kp valueForKey:@"ID"] forKey:@"KeyPhotoKey"];
                [g setAttributes:aa];
            }
            [ev addObject:g];
            [evKeys addObjectsFromArray:[r objectForKey:@"KeyList"]];
        }
        ILMediaGroup *events =
            makeGroup(self, IPT(EventsFolder), @"AllProjectsItem", @"Events", @"LibraryFolder", evKeys, objs, nil);
        [events setChildGroups:ev];
        [top addObject:events];
    }
    /* the special albums first, in iPhoto's order, then the user's */
    NSArray *order = [NSArray arrayWithObjects:@"Master", @"Special Roll", @"Special Month", @"Flagged", nil];
    NSMutableDictionary *byId = [NSMutableDictionary dictionary];
    NSMutableArray *userTop = [NSMutableArray array];
    for (NSString *want in order) {
        for (NSDictionary *a in albums) {
            BOOL master = [[a objectForKey:@"Master"] boolValue];
            NSString *at = [a objectForKey:@"Album Type"];
            if (!(master ? [want isEqual:@"Master"] : [want isEqual:at])) continue;
            NSString *type = master                          ? IPT(LibraryAlbum)
                             : [at isEqual:@"Special Roll"]  ? IPT(SpecialAlbum)
                             : [at isEqual:@"Special Month"] ? IPT(MonthAlbum)
                                                             : IPT(FlaggedAlbum);
            NSString *gid = master                     ? @"allPhotosAlbum"
                            : [a objectForKey:@"GUID"] ? [a objectForKey:@"GUID"]
                                                       : [[a objectForKey:@"AlbumId"] description];
            [top addObject:makeGroup(self, type, gid, master ? @"Photos" : [a objectForKey:@"AlbumName"],
                               master ? @"LibraryFolder" : @"iPhoto", [a objectForKey:@"KeyList"], objs, nil)];
        }
    }
    for (NSDictionary *a in albums) {
        NSString *at = [a objectForKey:@"Album Type"];
        if ([[a objectForKey:@"Master"] boolValue] || [order containsObject:at] || [at hasPrefix:@"Special"] ||
            [at isEqual:@"Book"] || [at isEqual:@"Slideshow"])
            continue;
        NSString *type = [at isEqual:@"Smart"]    ? IPT(SmartAlbum)
                         : [at isEqual:@"Folder"] ? IPT(FolderAlbum)
                                                  : IPT(Album);
        NSString *aid = [[a objectForKey:@"AlbumId"] description];
        id par = [a objectForKey:@"Parent"];
        ILMediaGroup *g =
            makeGroup(self, type, aid, [a objectForKey:@"AlbumName"] ? [a objectForKey:@"AlbumName"] : aid,
                par ? [par description] : @"iPhoto", [a objectForKey:@"KeyList"], objs, nil);
        [byId setObject:g forKey:aid];
        if (!par) [userTop addObject:g];
    }
    for (NSDictionary *a in albums) { /* (an album in a folder: the folder's child) */
        id par = [a objectForKey:@"Parent"];
        ILMediaGroup *g = [byId objectForKey:[[a objectForKey:@"AlbumId"] description]],
                     *pg = par ? [byId objectForKey:[par description]] : nil;
        if (!g || !par) continue;
        if (pg) {
            NSArray *cg = [pg childGroups];
            [pg setChildGroups:cg ? [cg arrayByAddingObject:g] : [NSArray arrayWithObject:g]];
        } else
            [userTop addObject:g];
    }
    [top addObjectsFromArray:userTop];
    ILMediaGroup *root = makeGroup(self, IPT(RootGroup), @"iPhoto", @"iPhoto", nil, allKeys, objs, nil);
    [root setChildGroups:top];
    BHLog(@"%s: %lu objects, %lu top groups", "iPhoto", (unsigned long)[objs count], (unsigned long)[top count]);
    return root;
}

@end
