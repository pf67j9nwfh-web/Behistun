/* iTunes in the media browser: iTunes' library XML (iTunesRecentDatabases: Behistun Media's from Music, or Music's
   own with "Share Library XML") as 10.6's iTunes plug-in showed it - iTunes (every track), then the playlists:
   Music, Movies, TV Shows, Podcasts, Audiobooks, Purchased, the user's (folders with theirs). Types, IDs and
   attributes as that plug-in gave them for the same XML (dumped on the Snow Leopard Mac). */
#import "ilmb.h"

@interface BHiTunesPlugin : ILiTunesMediaManager <ILMediaManagerPlugin_MustImplement>
@end

static NSString *const kSrc = @"com.apple.iTunes";
extern NSString *ILMediaObjectDurationKey, *ILMediaObjectArtistKey, *ILMediaObjectAlbumKey, *ILMediaObjectGenreKey,
    *ILMediaObjectKindKey, *ILMediaObjectTrackNumberKey, *ILMediaObjectBitRateKey, *ILMediaObjectSampleRateKey;

static NSString *playlistType(NSDictionary *p) {
    int dk = [[p objectForKey:@"Distinguished Kind"] intValue];
    if ([[p objectForKey:@"Folder"] boolValue]) return ITT(FolderPlaylist);
    if (dk == 4 || [[p objectForKey:@"Music"] boolValue]) return ITT(MusicPlaylist);
    if (dk == 2 || [[p objectForKey:@"Movies"] boolValue]) return ITT(MoviesPlaylist);
    if (dk == 3 || [[p objectForKey:@"TV Shows"] boolValue]) return ITT(TVShowsPlaylist);
    if (dk == 10 || [[p objectForKey:@"Podcasts"] boolValue]) return ITT(PodcastPlaylist);
    if (dk == 5 || [[p objectForKey:@"Audiobooks"] boolValue]) return ITT(AudioBooksPlaylist);
    if (dk == 19 || [[p objectForKey:@"Purchased Music"] boolValue]) return ITT(PurchasedPlaylist);
    if (dk == 31 || [[p objectForKey:@"iTunesU"] boolValue]) return ITT(iTunesUPlaylist);
    if ([p objectForKey:@"Genius Track ID"]) return ITT(SavedGeniusPlaylist);
    if ([p objectForKey:@"Smart Info"]) return ITT(SmartPlaylist);
    return ITT(Playlist);
}

static NSArray *iconNames(NSString *t) {
    if ([t hasSuffix:@".MusicPlaylist"]) return BHNames(@"MBiTunesMusicPlaylist_10", @"music", @"MBiTunesSong");
    if ([t hasSuffix:@".MoviesPlaylist"])
        return BHNames(@"MBiTunesMoviesPlaylist_10", @"MBiTunesMovie", @"MBMovieClip");
    if ([t hasSuffix:@".TVShowsPlaylist"]) return BHNames(@"MBiTunesTVShowsPlaylist_10", @"MBMovieClip");
    if ([t hasSuffix:@".PodcastPlaylist"]) return BHNames(@"podcasts_10", @"MBiTunesPodcastsPlaylist");
    if ([t hasSuffix:@".AudioBooksPlaylist"]) return BHNames(@"audiobooks_10");
    if ([t hasSuffix:@".PurchasedPlaylist"]) return BHNames(@"purchased_10", @"MBiTunesPurchasedPlaylist");
    if ([t hasSuffix:@".iTunesUPlaylist"]) return BHNames(@"iTunesU_10");
    if ([t hasSuffix:@".FolderPlaylist"]) return BHNames(@"iTunes9_Folder", @"MB-folder");
    if ([t hasSuffix:@".SmartPlaylist"]) return BHNames(@"smartplaylist_10", @"MBiTunesSmartPlaylist");
    if ([t hasSuffix:@"GeniusPlaylist"]) return BHNames(@"geniusplaylist_10", @"MBGeniusPlaylist_10");
    return BHNames(@"playlist_10", @"MBiTunesPlaylist");
}

@implementation BHiTunesPlugin
BH_ALLOC

BH_LOADDATA
+ (void)load {
    BHLog(@"loaded %s", class_getName(self));
}

- (NSString *)uniqueID {
    return @"iTunes Media Manager";
}

- (NSString *)dBasePath {
    NSString *p = BHIAppsDatabase(@"iTunesRecentDatabases");
    return p ? p : @"";
}

- (BOOL)canLoadData {
    BOOL r = [[NSFileManager defaultManager] fileExistsAtPath:[self dBasePath]];
    BHLog(@"%s canLoadData %d (%@)", "iTunes", r, [self dBasePath]);
    return r;
}

- (unsigned)mediaTypesSupported {
    return BHMediaAudio | BHMediaMovie;
}

- (unsigned)displayMediaTypesForBrowserType:(unsigned)t {
    switch (t) {
    case 0: return BHMediaAudio | BHMediaMovie;
    case 2: return BHMediaMovie;
    case 3: return 7;
    }
    return 0;
}

- (NSString *)rootMediaGroupTitle {
    return @"iTunes";
}

- (NSImage *)rootMediaGroupIcon {
    return BHIcon(@"iLMBiTunesPlugin",
        BHNames(@"MBiTunesAppIcon", @"/Applications/iTunes.app", @"/System/Applications/Music.app"), 16);
}

- (NSImage *)iconForMediaGroupTypeIdentifier:(NSString *)t {
    if ([t hasSuffix:@".RootGroup"]) return [self rootMediaGroupIcon];
    return BHIcon(@"iLMBiTunesPlugin", iconNames(t), 16);
}

static ILMediaGroup *makeGroup(BHiTunesPlugin *self, NSString *type, NSString *gid, NSString *name, NSString *parent,
    NSArray *items, NSDictionary *objs, NSDictionary *attrs) {
    ILMediaGroup *g = [[[NSClassFromString(@"ILMediaGroup") alloc] initWithTypeIdentifier:type] autorelease];
    NSMutableArray *mo = [NSMutableArray array];
    for (NSDictionary *it in items) {
        ILMediaObject *o = [objs objectForKey:[[it objectForKey:@"Track ID"] description]];
        if (o) [mo addObject:o];
    }
    [g setID:gid];
    [g setName:name];
    if (parent) [g setParentID:parent];
    if (attrs) [g setAttributes:attrs];
    [g setMediaObjects:mo];
    [g setIcon:[self iconForMediaGroupTypeIdentifier:type]];
    return g;
}

// Reads iTunes' library file and returns the tree of its playlists, nil if it can't be read. Only tracks that are
// files on this Mac.
- (id)performLoadData {
    NSString *path = [self dBasePath];
    BHLog(@"%s performLoadData %@", "iTunes", path);
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:path];
    if (!d) return nil;
    NSDictionary *fa = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:NULL];
    if ([fa fileModificationDate]) [self setModificationDate:[fa fileModificationDate]];
    Class OC = NSClassFromString(@"ILMediaObject");
    NSDictionary *tracks = [d objectForKey:@"Tracks"];
    NSMutableDictionary *objs = [NSMutableDictionary dictionaryWithCapacity:[tracks count]];
    for (NSString *key in tracks) {
        NSDictionary *t = [tracks objectForKey:key];
        if (![t isKindOfClass:[NSDictionary class]]) continue;
        NSString *loc = [t objectForKey:@"Location"], *p = BHPathFromURL(loc);
        if (!p || ([t objectForKey:@"Track Type"] && ![[t objectForKey:@"Track Type"] isEqual:@"File"])) continue;
        BOOL video = [[t objectForKey:@"Has Video"] boolValue] || [[t objectForKey:@"Movie"] boolValue] ||
                     [[t objectForKey:@"TV Show"] boolValue] || [[t objectForKey:@"Music Video"] boolValue];
        NSString *name = [t objectForKey:@"Name"];
        if (![name length]) name = [[p lastPathComponent] stringByDeletingPathExtension];
        ILMediaObject *o = [[[OC alloc] initWithMediaType:video ? BHMediaMovie : BHMediaAudio name:name] autorelease];
        [o setID:[[t objectForKey:@"Track ID"] description]];
        [o setPath:p];
        if ([NSURL URLWithString:loc]) [o setURL:[NSURL URLWithString:loc]];
        if ([t objectForKey:@"Date Modified"]) [o setModificationDate:[t objectForKey:@"Date Modified"]];
        [o setMediaSourceType:256];
        [o setSourcePluginIdentifier:kSrc];
        [o setSourceProperties:t];
        if ([t objectForKey:@"Total Time"])
            [o setAttribute:[NSNumber numberWithDouble:[[t objectForKey:@"Total Time"] doubleValue] / 1000.0]
                     forKey:ILMediaObjectDurationKey];
        if ([t objectForKey:@"Artist"]) [o setAttribute:[t objectForKey:@"Artist"] forKey:ILMediaObjectArtistKey];
        if ([t objectForKey:@"Album"]) [o setAttribute:[t objectForKey:@"Album"] forKey:ILMediaObjectAlbumKey];
        if ([t objectForKey:@"Genre"]) [o setAttribute:[t objectForKey:@"Genre"] forKey:ILMediaObjectGenreKey];
        if ([t objectForKey:@"Kind"]) [o setAttribute:[t objectForKey:@"Kind"] forKey:ILMediaObjectKindKey];
        if ([t objectForKey:@"Track Number"])
            [o setAttribute:[t objectForKey:@"Track Number"] forKey:ILMediaObjectTrackNumberKey];
        if ([t objectForKey:@"Bit Rate"]) [o setAttribute:[t objectForKey:@"Bit Rate"] forKey:ILMediaObjectBitRateKey];
        if ([t objectForKey:@"Sample Rate"])
            [o setAttribute:[t objectForKey:@"Sample Rate"] forKey:ILMediaObjectSampleRateKey];
        [objs setObject:o forKey:[[t objectForKey:@"Track ID"] description]];
    }
    NSArray *pls = [d objectForKey:@"Playlists"];
    NSDictionary *master = nil;
    for (NSDictionary *p in pls)
        if ([[p objectForKey:@"Master"] boolValue]) {
            master = p;
            break;
        }
    NSArray *all = [master objectForKey:@"Playlist Items"];
    if (!all) {
        NSMutableArray *a = [NSMutableArray array];
        for (NSString *k in [[objs allKeys] sortedArrayUsingSelector:@selector(compare:)])
            [a addObject:[NSDictionary dictionaryWithObject:k forKey:@"Track ID"]];
        all = a;
    }
    /* the built-in lists first, in iTunes' order, then the user's (a folder's in it) */
    NSArray *order = [NSArray arrayWithObjects:ITT(MusicPlaylist), ITT(MoviesPlaylist), ITT(TVShowsPlaylist),
        ITT(PodcastPlaylist), ITT(AudioBooksPlaylist), ITT(iTunesUPlaylist), ITT(PurchasedPlaylist), nil];
    NSMutableArray *top = [NSMutableArray array], *user = [NSMutableArray array];
    NSMutableDictionary *byId = [NSMutableDictionary dictionary];
    for (NSString *want in order)
        for (NSDictionary *p in pls) {
            if ([[p objectForKey:@"Master"] boolValue] || ![playlistType(p) isEqual:want]) continue;
            if (![[p objectForKey:@"Playlist Items"] count]) continue;
            [top addObject:makeGroup(self, want, [p objectForKey:@"Playlist Persistent ID"], [p objectForKey:@"Name"],
                               nil, [p objectForKey:@"Playlist Items"], objs, p)];
        }
    for (NSDictionary *p in pls) {
        NSString *t = playlistType(p);
        if ([[p objectForKey:@"Master"] boolValue] || [order containsObject:t]) continue;
        if ([p objectForKey:@"Visible"] && ![[p objectForKey:@"Visible"] boolValue]) continue;
        NSString *pid = [p objectForKey:@"Playlist Persistent ID"];
        if (!pid) pid = [[p objectForKey:@"Playlist ID"] description];
        ILMediaGroup *g = makeGroup(self, t, pid, [p objectForKey:@"Name"] ? [p objectForKey:@"Name"] : @"",
            [p objectForKey:@"Parent Persistent ID"], [p objectForKey:@"Playlist Items"], objs, p);
        [byId setObject:g forKey:pid];
        [user addObject:p];
    }
    for (NSDictionary *p in user) {
        NSString *pid = [p objectForKey:@"Playlist Persistent ID"];
        if (!pid) pid = [[p objectForKey:@"Playlist ID"] description];
        ILMediaGroup *g = [byId objectForKey:pid],
                     *pg = [p objectForKey:@"Parent Persistent ID"]
                               ? [byId objectForKey:[p objectForKey:@"Parent Persistent ID"]]
                               : nil;
        if (pg) {
            NSArray *cg = [pg childGroups];
            [pg setChildGroups:cg ? [cg arrayByAddingObject:g] : [NSArray arrayWithObject:g]];
        } else
            [top addObject:g];
    }
    ILMediaGroup *root = makeGroup(self, ITT(RootGroup), @"iTunes", @"iTunes", nil, all, objs, master);
    [root setChildGroups:top];
    BHLog(@"%s: %lu objects, %lu top groups", "iTunes", (unsigned long)[objs count], (unsigned long)[top count]);
    return root;
}

@end
