/* Behistun Media - the Photos and Music libraries for PowerPC apps' media browsers.

   10.6's iLifeMediaBrowser (iWork '09, iLife '09, and others) shows iPhoto's library from its AlbumData.xml and
   iTunes' from its "iTunes Music Library.xml", both found through ~/Library/Preferences/com.apple.iApps.plist
   (iPhotoRecentDatabases, iTunesRecentDatabases). Today's Photos and Music write neither. This helper reads them
   with PhotoKit and iTunesLibrary (with its own Photos and Media & Apple Music permissions) and writes:

     ~/Library/Caches/Behistun/Media/Photos/AlbumData.xml          iPhoto '09's format (albums, events by day)
     ~/Library/Caches/Behistun/Media/Music/iTunes Music Library.xml iTunes 9's format (tracks with files, playlists)
     ~/Library/Application Support/Behistun/iApps/com.apple.iApps.plist   (ppcx shows PowerPC apps this file in
                                                                    place of ~/Library/Preferences' own)

   Photos' pictures are not copied ahead of time: the XML names Photos/Thumbs/<id>.jpg and Photos/Masters/<id>.jpg
   (or .mov), and ppcx asks this helper for one when a PowerPC app opens it and it is not there yet (a JPEG, at most
   MaxPixelSize pixels on the long side, turned upright; an H.264 QuickTime movie). Music's tracks are its own files.

   Usage:  Behistun Media --serve   (ppcx: open -g -j -a ... --args --serve) sync, then answer requests on
                                    ~/Library/Caches/Behistun/Media/.helper.sock until idle for 10 minutes
           Behistun Media --sync    sync once and exit (for testing)
           requests on the socket, one line each: "sync", "thumb <id>", "master <id>"; answer "ok" or "err <why>". */
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <Photos/Photos.h>
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <iTunesLibrary/iTunesLibrary.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/xattr.h>

static NSString *gCache, *gPhotos, *gMusic, *gIApps, *gSock;
static dispatch_queue_t gWork; /* syncs, one at a time */
static dispatch_queue_t gReq; /* thumbnails and masters */
static volatile int64_t gLast; /* last activity, seconds */
static volatile int gBusy;

static void logf_(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);

static void logf_(NSString *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    NSString *s = [[NSString alloc] initWithFormat:fmt arguments:ap];
    va_end(ap);
    fprintf(stderr, "Behistun Media: %s\n", s.UTF8String);
    NSString *lp = [gCache stringByAppendingPathComponent:@"helper.log"];
    NSFileHandle *h = [NSFileHandle fileHandleForWritingAtPath:lp];
    if (!h) {
        [[NSFileManager defaultManager] createFileAtPath:lp contents:nil attributes:nil];
        h = [NSFileHandle fileHandleForWritingAtPath:lp];
    }
    [h seekToEndOfFile];
    [h writeData:[[NSString stringWithFormat:@"%@ %@\n", [NSDate date], s] dataUsingEncoding:NSUTF8StringEncoding]];
    [h closeFile];
}

static void touch(void) {
    gLast = (int64_t)time(NULL);
}

static NSString *fileURLString(NSString *path, BOOL dir) {
    /* iPhoto's and iTunes' form: file://localhost/... */
    NSString *s = [[NSURL fileURLWithPath:path isDirectory:dir] absoluteString];
    if ([s hasPrefix:@"file:///"]) s = [@"file://localhost/" stringByAppendingString:[s substringFromIndex:8]];
    return s;
}

static BOOL writePlist(id obj, NSString *path) {
    NSError *e = nil;
    NSData *d = [NSPropertyListSerialization dataWithPropertyList:obj
                                                           format:NSPropertyListXMLFormat_v1_0
                                                          options:0
                                                            error:&e];
    if (!d) {
        logf_(@"%@: %@", path, e);
        return NO;
    }
    [[NSFileManager defaultManager] createDirectoryAtPath:[path stringByDeletingLastPathComponent]
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    return [d writeToFile:path options:NSDataWritingAtomic error:&e];
}

/* ---------------- Photos ---------------- */
static BOOL photosAllowed(void) {
    PHAuthorizationStatus s = [PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite];
    if (s == PHAuthorizationStatusNotDetermined) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [PHPhotoLibrary
            requestAuthorizationForAccessLevel:PHAccessLevelReadWrite
                                       handler:^(PHAuthorizationStatus st) { dispatch_semaphore_signal(sem); }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 600 * NSEC_PER_SEC));
        s = [PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite];
    }
    return s == PHAuthorizationStatusAuthorized || s == PHAuthorizationStatusLimited;
}

static NSString *assetKey(PHAsset *a) { /* the UUID part of the local identifier */
    NSString *li = a.localIdentifier;
    NSRange r = [li rangeOfString:@"/"];
    return r.location == NSNotFound ? li : [li substringToIndex:r.location];
}

static PHAsset *assetFor(NSString *uuid) {
    PHFetchOptions *o = [PHFetchOptions new];
    o.includeHiddenAssets = YES;
    PHFetchResult *r = [PHAsset fetchAssetsWithLocalIdentifiers:@[ [uuid stringByAppendingString:@"/L0/001"] ]
                                                        options:o];
    if (!r.count) r = [PHAsset fetchAssetsWithLocalIdentifiers:@[ uuid ] options:o];
    return r.firstObject;
}

static NSDictionary *albumDict(
    NSInteger aid, NSString *name, NSString *type, NSString *guid, NSArray *keys, BOOL master) {
    NSMutableDictionary *d = [@{
        @"AlbumId" : @(aid),
        @"AlbumName" : name,
        @"KeyList" : keys ?: @[],
        @"PhotoCount" : @(keys.count),
        @"GUID" : guid,
        @"PlayMusic" : @"YES",
        @"RepeatSlideShow" : @"YES",
        @"SecondsPerSlide" : @3,
        @"SlideShowUseTitles" : @NO,
        @"TransitionDirection" : @0,
        @"TransitionName" : @"Default",
        @"TransitionSpeed" : @1.0,
        @"PanAndZoom" : @"YES",
        @"Style" : @"Classic",
        @"ShuffleSlides" : @NO
    } mutableCopy];
    if (master)
        d[@"Master"] = @YES;
    else if (type)
        d[@"Album Type"] = type;
    return d;
}

static void addAlbums(
    PHCollectionList *list, NSDictionary *keyOf, NSMutableArray *albums, NSInteger *nextId, NSString *prefix) {
    PHFetchResult *cols = list ? [PHCollection fetchCollectionsInCollectionList:list options:nil]
                               : [PHCollectionList fetchTopLevelUserCollectionsWithOptions:nil];
    for (PHCollection *c in cols) {
        NSString *title = c.localizedTitle ?: @"Untitled";
        /* a folder: its albums, named "Folder - Album" (flattened) */
        if ([c isKindOfClass:[PHCollectionList class]]) {
            addAlbums((PHCollectionList *)c, keyOf, albums, nextId,
                prefix ? [NSString stringWithFormat:@"%@ - %@", prefix, title] : title);
            continue;
        }
        if (![c isKindOfClass:[PHAssetCollection class]]) continue;
        NSMutableArray *keys = [NSMutableArray array];
        for (PHAsset *a in [PHAsset fetchAssetsInAssetCollection:(PHAssetCollection *)c options:nil]) {
            NSString *k = keyOf[a.localIdentifier];
            if (k) [keys addObject:k];
        }
        NSString *name = prefix ? [NSString stringWithFormat:@"%@ - %@", prefix, title] : title;
        NSString *guid = [[c.localIdentifier componentsSeparatedByString:@"/"] firstObject];
        [albums addObject:albumDict((*nextId)++, name, @"Regular", guid, keys, NO)];
    }
}

// Writes the newest pictures and videos of Photos (5000 unless set otherwise) and its albums as an iPhoto
// AlbumData.xml. The pictures themselves are made when a program asks for them.
static BOOL syncPhotos(void) {
    if (!photosAllowed()) {
        logf_(@"no access to Photos");
        return NO;
    }
    NSFileManager *fm = [NSFileManager defaultManager];
    [fm createDirectoryAtPath:[gPhotos stringByAppendingPathComponent:@"Thumbs"]
        withIntermediateDirectories:YES
                         attributes:nil
                              error:nil];
    [fm createDirectoryAtPath:[gPhotos stringByAppendingPathComponent:@"Masters"]
        withIntermediateDirectories:YES
                         attributes:nil
                              error:nil];
    NSInteger maxPhotos = [[NSUserDefaults standardUserDefaults] objectForKey:@"MaxPhotos"]
                              ? [[NSUserDefaults standardUserDefaults] integerForKey:@"MaxPhotos"]
                              : 5000;
    PHFetchOptions *o = [PHFetchOptions new];
    o.sortDescriptors = @[ [NSSortDescriptor sortDescriptorWithKey:@"creationDate" ascending:NO] ];
    o.predicate = [NSPredicate
        predicateWithFormat:@"mediaType == %d || mediaType == %d", PHAssetMediaTypeImage, PHAssetMediaTypeVideo];
    if (maxPhotos > 0) o.fetchLimit = (NSUInteger)maxPhotos;
    PHFetchResult *all = [PHAsset fetchAssetsWithOptions:o];
    NSMutableDictionary *images = [NSMutableDictionary dictionary], *keyOf = [NSMutableDictionary dictionary];
    NSMutableArray *allKeys = [NSMutableArray array], *recent = [NSMutableArray array], *favs = [NSMutableArray array],
                   *rolls = [NSMutableArray array];
    NSDateFormatter *df = [NSDateFormatter new];
    df.locale = [NSLocale localeWithLocaleIdentifier:@"en_US"];
    df.dateFormat = @"MMM d, yyyy";
    NSCalendar *cal = [NSCalendar currentCalendar];
    NSDate *yearAgo = [NSDate dateWithTimeIntervalSinceNow:-365 * 86400.0];
    NSMutableDictionary *roll = nil;
    NSDate *rollDay = nil;
    NSInteger rollId = 0, n = 0;
    for (PHAsset *a in all) {
        NSString *key = [NSString stringWithFormat:@"%ld", (long)++n], *uuid = assetKey(a);
        BOOL movie = a.mediaType == PHAssetMediaTypeVideo;
        NSDate *cd = a.creationDate ?: [NSDate date], *md = a.modificationDate ?: cd;
        NSDate *day = [cal startOfDayForDate:cd];
        if (!rollDay || ![day isEqualToDate:rollDay]) {
            rollDay = day;
            roll = [@{
                @"RollID" : @(++rollId),
                @"RollName" : [df stringFromDate:cd],
                @"RollDateAsTimerInterval" : @(cd.timeIntervalSinceReferenceDate),
                @"KeyPhotoKey" : key,
                @"KeyList" : [NSMutableArray array]
            } mutableCopy];
            [rolls addObject:roll];
        }
        [roll[@"KeyList"] addObject:key];
        /* Avoid [PHAssetResource assetResourcesForAsset:a] here: it performs a synchronous XPC + SQLite
           round-trip per asset (minutes on large libraries). KVC "filename" reads the in-memory property. */
        NSString *fname = nil;
        @try {
            fname = [a valueForKey:@"filename"];
        } @catch (NSException *e) { fname = nil; }
        NSString *cap = fname ? [fname stringByDeletingPathExtension] : [df stringFromDate:cd];
        images[key] = @{
            @"Caption" : cap,
            @"Comment" : @"",
            @"GUID" : uuid,
            @"Roll" : @(rollId),
            @"Rating" : @0,
            @"MediaType" : movie ? @"Movie" : @"Image",
            @"ImageType" : movie ? @"MOV" : @"JPEG",
            @"ImagePath" : [gPhotos stringByAppendingFormat:@"/Masters/%@.%@", uuid, movie ? @"mov" : @"jpg"],
            @"ThumbPath" : [gPhotos stringByAppendingFormat:@"/Thumbs/%@.jpg", uuid],
            @"DateAsTimerInterval" : @(cd.timeIntervalSinceReferenceDate),
            @"ModDateAsTimerInterval" : @(md.timeIntervalSinceReferenceDate),
            @"MetaModDateAsTimerInterval" : @(md.timeIntervalSinceReferenceDate),
            @"Aspect Ratio" : @(a.pixelHeight ? (double)a.pixelWidth / a.pixelHeight : 1.0)
        };
        keyOf[a.localIdentifier] = key;
        [allKeys addObject:key];
        if ([cd compare:yearAgo] == NSOrderedDescending) [recent addObject:key];
        if (a.favorite) [favs addObject:key];
    }
    for (NSMutableDictionary *r in rolls) r[@"PhotoCount"] = @([r[@"KeyList"] count]);
    NSMutableArray *albums = [NSMutableArray array];
    [albums addObject:albumDict(1, @"Photos", nil, @"allPhotosAlbum", allKeys, YES)];
    if (rolls.count)
        [albums addObject:albumDict(2, @"Last Import", @"Special Roll", @"lastImportAlbum",
                              [rolls.firstObject[@"KeyList"] copy], NO)];
    [albums addObject:albumDict(2147483643, @"Last 12 Months", @"Special Month", @"lastNMonthsAlbum", recent, NO)];
    NSInteger nextId = 10;
    if (favs.count) [albums addObject:albumDict(nextId++, @"Favorites", @"Regular", @"favoritesAlbum", favs, NO)];
    addAlbums(nil, keyOf, albums, &nextId, nil);
    NSDictionary *doc = @{
        @"Application Version" : @"8.1.2",
        @"Archive Path" : gPhotos,
        @"ArchiveId" : @"0",
        @"Major Version" : @2,
        @"Minor Version" : @0,
        @"List of Albums" : albums,
        @"List of Rolls" : rolls,
        @"List of Keywords" : @{},
        @"List of Faces" : @{},
        @"Master Image List" : images
    };
    BOOL ok = writePlist(doc, [gPhotos stringByAppendingPathComponent:@"AlbumData.xml"]);
    logf_(@"Photos: %ld items, %lu albums, %lu events%@", (long)n, (unsigned long)albums.count,
        (unsigned long)rolls.count, ok ? @"" : @" (not written)");
    return ok;
}

static NSInteger maxPixels(void) {
    NSInteger m = [[NSUserDefaults standardUserDefaults] integerForKey:@"MaxPixelSize"];
    return m > 0 ? m : 4096;
}

static BOOL writeJPEG(CGImageRef img, NSDictionary *props, NSString *dest, double q) {
    NSString *tmp = [dest stringByAppendingFormat:@".tmp%d", getpid()];
    CGImageDestinationRef d =
        CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:tmp], CFSTR("public.jpeg"), 1, NULL);
    if (!d) return NO;
    NSMutableDictionary *p = props ? [props mutableCopy] : [NSMutableDictionary dictionary];
    p[(id)kCGImageDestinationLossyCompressionQuality] = @(q);
    p[(id)kCGImagePropertyOrientation] = @1; /* (turned upright already) */
    [p removeObjectForKey:(id)kCGImagePropertyPixelWidth];
    [p removeObjectForKey:(id)kCGImagePropertyPixelHeight];
    NSMutableDictionary *tiff = [p[(id)kCGImagePropertyTIFFDictionary] mutableCopy];
    if (tiff) {
        tiff[(id)kCGImagePropertyTIFFOrientation] = @1;
        p[(id)kCGImagePropertyTIFFDictionary] = tiff;
    }
    CGImageDestinationAddImage(d, img, (__bridge CFDictionaryRef)p);
    BOOL ok = CGImageDestinationFinalize(d);
    CFRelease(d);
    if (ok) ok = rename(tmp.fileSystemRepresentation, dest.fileSystemRepresentation) == 0;
    if (!ok) unlink(tmp.fileSystemRepresentation);
    return ok;
}

static NSString *makeThumb(NSString *uuid) {
    PHAsset *a = assetFor(uuid);
    if (!a) return @"no such item";
    PHImageRequestOptions *o = [PHImageRequestOptions new];
    o.synchronous = YES;
    o.networkAccessAllowed = YES;
    o.deliveryMode = PHImageRequestOptionsDeliveryModeHighQualityFormat;
    o.resizeMode = PHImageRequestOptionsResizeModeExact;
    __block NSImage *im = nil;
    [[PHImageManager defaultManager] requestImageForAsset:a
                                               targetSize:CGSizeMake(360, 360)
                                              contentMode:PHImageContentModeAspectFit
                                                  options:o
                                            resultHandler:^(NSImage *r, NSDictionary *info) {
                                              if (r) im = r;
                                            }];
    CGImageRef cg = [im CGImageForProposedRect:NULL context:nil hints:nil];
    if (!cg) return @"no image";
    return writeJPEG(cg, nil, [gPhotos stringByAppendingFormat:@"/Thumbs/%@.jpg", uuid], 0.8) ? nil : @"write failed";
}

// Writes a photo as a JPEG file, no larger than maxPixels(). Waits up to 20 seconds for iCloud. nil, or what went
// wrong.
static NSString *makeMasterPhoto(PHAsset *a, NSString *dest) {
    PHImageRequestOptions *o = [PHImageRequestOptions new];
    o.synchronous = NO;
    o.networkAccessAllowed = YES;
    o.version = PHImageRequestOptionsVersionCurrent;
    o.deliveryMode = PHImageRequestOptionsDeliveryModeHighQualityFormat;
    __block NSData *data = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    PHImageRequestID rid = [[PHImageManager defaultManager]
        requestImageDataAndOrientationForAsset:a
                                       options:o
                                 resultHandler:^(
                                     NSData *d, NSString *uti, CGImagePropertyOrientation orient, NSDictionary *info) {
                                   data = d;
                                   dispatch_semaphore_signal(sem);
                                 }];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC))) {
        [[PHImageManager defaultManager] cancelImageRequest:rid];
        return @"timed out fetching image";
    }
    if (!data) return @"no image data";
    CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
    if (!src) return @"unreadable image";
    NSDictionary *props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
    NSInteger w = [props[(id)kCGImagePropertyPixelWidth] integerValue],
              h = [props[(id)kCGImagePropertyPixelHeight] integerValue];
    NSInteger m = MIN(MAX(w, h), maxPixels());
    if (m <= 0) m = maxPixels();
    NSDictionary *opt = @{
        (id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
        (id)kCGImageSourceCreateThumbnailWithTransform : @YES,
        (id)kCGImageSourceThumbnailMaxPixelSize : @(m)
    };
    CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opt);
    NSString *err = nil;
    if (!img)
        err = @"no image";
    else {
        if (!writeJPEG(img, props, dest, 0.9)) err = @"write failed";
        CGImageRelease(img);
    }
    CFRelease(src);
    return err;
}

// Writes a video as a QuickTime movie of at most 1280 x 720. nil, or what went wrong.
static NSString *makeMasterMovie(PHAsset *a, NSString *dest) {
    PHVideoRequestOptions *o = [PHVideoRequestOptions new];
    o.networkAccessAllowed = YES;
    o.version = PHVideoRequestOptionsVersionCurrent;
    o.deliveryMode = PHVideoRequestOptionsDeliveryModeHighQualityFormat;
    __block AVAssetExportSession *ses = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    PHImageRequestID rid =
        [[PHImageManager defaultManager] requestExportSessionForVideo:a
                                                              options:o
                                                         exportPreset:AVAssetExportPreset1280x720
                                                        resultHandler:^(AVAssetExportSession *s, NSDictionary *info) {
                                                          ses = s;
                                                          dispatch_semaphore_signal(sem);
                                                        }];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 25 * NSEC_PER_SEC))) {
        [[PHImageManager defaultManager] cancelImageRequest:rid];
        return @"timed out fetching video";
    }
    if (!ses) return @"no export session";
    NSString *tmp = [dest stringByAppendingFormat:@".tmp%d.mov", getpid()];
    unlink(tmp.fileSystemRepresentation);
    ses.outputURL = [NSURL fileURLWithPath:tmp];
    ses.outputFileType = AVFileTypeQuickTimeMovie;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [ses exportAsynchronouslyWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC))) {
        [ses cancelExport];
        unlink(tmp.fileSystemRepresentation);
        return @"timed out exporting video";
    }
    if (ses.status != AVAssetExportSessionStatusCompleted) {
        unlink(tmp.fileSystemRepresentation);
        return [NSString stringWithFormat:@"export failed: %@", ses.error.localizedDescription];
    }
    return rename(tmp.fileSystemRepresentation, dest.fileSystemRepresentation) ? @"rename failed" : nil;
}

static NSString *makeMaster(NSString *uuid) {
    PHAsset *a = assetFor(uuid);
    if (!a) return @"no such item";
    BOOL movie = a.mediaType == PHAssetMediaTypeVideo;
    NSString *dest = [gPhotos stringByAppendingFormat:@"/Masters/%@.%@", uuid, movie ? @"mov" : @"jpg"];
    struct stat st;
    /* (ppcx's stand-in - the thumbnail, with the com.behistun.standin attribute - which a PowerPC app may hold an
       FSRef to, by its file ID: exported to a temporary file, then copied into it rather than renamed over it) */
    BOOL standin = !stat(dest.fileSystemRepresentation, &st) &&
                   getxattr(dest.fileSystemRepresentation, "com.behistun.standin", NULL, 0, 0, 0) >= 0;
    if (!standin && !stat(dest.fileSystemRepresentation, &st) && st.st_size > 0) return nil;
    NSString *out = standin ? [dest stringByAppendingFormat:@".x%d.%@", getpid(), movie ? @"mov" : @"jpg"] : dest;
    NSString *err = movie ? makeMasterMovie(a, out) : makeMasterPhoto(a, out);
    if (!err && standin) {
        NSData *d = [NSData dataWithContentsOfFile:out];
        int fd = open(dest.fileSystemRepresentation, O_WRONLY | O_TRUNC);
        if (!d || fd < 0 || write(fd, d.bytes, d.length) != (ssize_t)d.length) err = @"could not fill the stand-in";
        if (fd >= 0) {
            if (!err) fremovexattr(fd, "com.behistun.standin", 0);
            close(fd);
        }
        unlink(out.fileSystemRepresentation);
    }
    return err;
}

/* ---------------- Music ---------------- */
static NSString *pid16(NSNumber *n) {
    return [NSString stringWithFormat:@"%016llX", n.unsignedLongLongValue];
}

// Writes the songs and playlists of Music as an "iTunes Music Library.xml"; only songs whose files are on this Mac.
static BOOL syncMusic(void) {
    NSError *e = nil;
    ITLibrary *lib = [ITLibrary libraryWithAPIVersion:@"1.0" error:&e];
    if (!lib) {
        logf_(@"no access to Music: %@", e.localizedDescription);
        return NO;
    }
    NSMutableDictionary *tracks = [NSMutableDictionary dictionary], *tid = [NSMutableDictionary dictionary];
    NSInteger n = 0;
    for (ITLibMediaItem *it in lib.allMediaItems) {
        if (!it.location || it.locationType != ITLibMediaItemLocationTypeFile || it.cloud) continue;
        if (![[NSFileManager defaultManager] fileExistsAtPath:it.location.path]) continue;
        NSInteger k = ++n;
        NSMutableDictionary *t = [@{
            @"Track ID" : @(k),
            @"Name" : it.title ?: it.location.lastPathComponent.stringByDeletingPathExtension,
            @"Kind" : it.kind ?: @"",
            @"Size" : @(it.fileSize),
            @"Total Time" : @(it.totalTime),
            @"Persistent ID" : pid16(it.persistentID),
            @"Track Type" : @"File",
            @"Location" : fileURLString(it.location.path, NO),
            @"File Folder Count" : @(-1),
            @"Library Folder Count" : @(-1)
        } mutableCopy];
        if (it.artist.name) t[@"Artist"] = it.artist.name;
        if (it.album.albumArtist) t[@"Album Artist"] = it.album.albumArtist;
        if (it.album.title) t[@"Album"] = it.album.title;
        if (it.composer.length) t[@"Composer"] = it.composer;
        if (it.genre.length) t[@"Genre"] = it.genre;
        if (it.trackNumber) t[@"Track Number"] = @(it.trackNumber);
        if (it.album.trackCount) t[@"Track Count"] = @(it.album.trackCount);
        if (it.album.discNumber) t[@"Disc Number"] = @(it.album.discNumber);
        if (it.album.discCount) t[@"Disc Count"] = @(it.album.discCount);
        if (it.year) t[@"Year"] = @(it.year);
        if (it.bitrate) t[@"Bit Rate"] = @(it.bitrate);
        if (it.sampleRate) t[@"Sample Rate"] = @(it.sampleRate);
        if (it.playCount) t[@"Play Count"] = @(it.playCount);
        if (it.addedDate) t[@"Date Added"] = it.addedDate;
        if (it.modifiedDate) t[@"Date Modified"] = it.modifiedDate;
        switch (it.mediaKind) {
        case ITLibMediaItemMediaKindMovie:
        case ITLibMediaItemMediaKindHomeVideo:
            t[@"Movie"] = @YES;
            t[@"Has Video"] = @YES;
            break;
        case ITLibMediaItemMediaKindTVShow:
            t[@"TV Show"] = @YES;
            t[@"Has Video"] = @YES;
            break;
        case ITLibMediaItemMediaKindMusicVideo:
            t[@"Music Video"] = @YES;
            t[@"Has Video"] = @YES;
            break;
        case ITLibMediaItemMediaKindPodcast: t[@"Podcast"] = @YES; break;
        default: break;
        }
        tracks[[NSString stringWithFormat:@"%ld", (long)k]] = t;
        tid[it.persistentID] = @(k);
    }
    NSMutableArray *pls = [NSMutableArray array];
    NSInteger plid = 1000;
    NSMutableArray *allItems = [NSMutableArray array];
    for (NSInteger k = 1; k <= n; k++) [allItems addObject:@{@"Track ID" : @(k)}];
    [pls addObject:@{
        @"Name" : @"Library",
        @"Master" : @YES,
        @"Playlist ID" : @(plid++),
        @"Playlist Persistent ID" : @"0000000000000001",
        @"Visible" : @NO,
        @"All Items" : @YES,
        @"Playlist Items" : allItems
    }];
    for (ITLibPlaylist *p in lib.allPlaylists) {
        if (p.master) continue;
        NSMutableDictionary *d = [@{
            @"Name" : p.name ?: @"Untitled",
            @"Playlist ID" : @(plid++),
            @"Playlist Persistent ID" : pid16(p.persistentID),
            @"All Items" : @YES
        } mutableCopy];
        switch (p.distinguishedKind) {
        case ITLibDistinguishedPlaylistKindNone: break;
        case ITLibDistinguishedPlaylistKindMusic:
            d[@"Distinguished Kind"] = @4;
            d[@"Music"] = @YES;
            break;
        case ITLibDistinguishedPlaylistKindMovies:
            d[@"Distinguished Kind"] = @2;
            d[@"Movies"] = @YES;
            break;
        case ITLibDistinguishedPlaylistKindTVShows:
            d[@"Distinguished Kind"] = @3;
            d[@"TV Shows"] = @YES;
            break;
        case ITLibDistinguishedPlaylistKindPodcasts:
            d[@"Distinguished Kind"] = @10;
            d[@"Podcasts"] = @YES;
            break;
        case ITLibDistinguishedPlaylistKindAudiobooks:
            d[@"Distinguished Kind"] = @5;
            d[@"Audiobooks"] = @YES;
            break;
        default: continue; /* (today's other built-in lists: not in iTunes 9) */
        }
        if (!p.distinguishedKind && !p.visible) continue;
        if (p.parentID) d[@"Parent Persistent ID"] = pid16(p.parentID);
        if (p.kind == ITLibPlaylistKindFolder) d[@"Folder"] = @YES;
        NSMutableArray *items = [NSMutableArray array];
        for (ITLibMediaItem *it in p.items) {
            NSNumber *k = tid[it.persistentID];
            if (k) [items addObject:@{@"Track ID" : k}];
        }
        if (p.kind != ITLibPlaylistKindFolder || items.count) d[@"Playlist Items"] = items;
        /* (an empty Movies or Podcasts list, as iTunes 9 left out) */
        if (p.distinguishedKind && !items.count) continue;
        [pls addObject:d];
    }
    NSString *folder =
        lib.mediaFolderLocation.path ?: [NSHomeDirectory() stringByAppendingPathComponent:@"Music/Music/Media"];
    NSDictionary *doc = @{
        @"Major Version" : @1,
        @"Minor Version" : @1,
        @"Date" : [NSDate date],
        @"Application Version" : @"9.2.1",
        @"Features" : @5,
        @"Show Content Ratings" : @YES,
        @"Music Folder" : fileURLString(folder, YES),
        @"Library Persistent ID" : @"B5A1D1E5C0FFEE01",
        @"Tracks" : tracks,
        @"Playlists" : pls
    };
    BOOL ok = writePlist(doc, [gMusic stringByAppendingPathComponent:@"iTunes Music Library.xml"]);
    logf_(@"Music: %ld tracks with files, %lu playlists%@", (long)n, (unsigned long)pls.count,
        ok ? @"" : @" (not written)");
    return ok;
}

/* ---------------- com.apple.iApps for PowerPC apps ---------------- */
static NSInteger albumDataCount(NSString *url) {
    NSString *p = [NSURL URLWithString:url].path;
    if (!p) return 0;
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:p];
    return [d[@"Master Image List"] count];
}

// Tells PowerPC programs where the two libraries are, in the file com.apple.iApps they look them up in.
static void writeIApps(BOOL photos, BOOL music) {
    NSMutableDictionary *d =
        [[NSDictionary dictionaryWithContentsOfFile:gIApps] mutableCopy] ?: [NSMutableDictionary dictionary];
    NSString *ourP = fileURLString([gPhotos stringByAppendingPathComponent:@"AlbumData.xml"], NO);
    NSString *ourM = fileURLString([gMusic stringByAppendingPathComponent:@"iTunes Music Library.xml"], NO);
    if (photos) {
        /* An iPhoto library of the PowerPC iPhoto's own (iPhoto '09 records it here) with pictures in it comes first,
           as it would on the PowerPC Mac; Photos' after it. */
        NSMutableArray *l = [NSMutableArray array], *cand = [NSMutableArray array];
        if ([d[@"iPhotoRecentDatabases"] isKindOfClass:[NSArray class]])
            [cand addObjectsFromArray:d[@"iPhotoRecentDatabases"]];
        /* (and what a PowerPC iPhoto recorded before Behistun showed it this file: today's Photos writes none) */
        CFPropertyListRef hv = CFPreferencesCopyAppValue(CFSTR("iPhotoRecentDatabases"), CFSTR("com.apple.iApps"));
        if (hv && CFGetTypeID(hv) == CFArrayGetTypeID()) [cand addObjectsFromArray:(__bridge NSArray *)hv];
        if (hv) CFRelease(hv);
        for (NSString *u in cand)
            if ([u isKindOfClass:[NSString class]] && ![u isEqual:ourP] && albumDataCount(u) > 0) {
                [l addObject:u];
                break;
            }
        [l addObject:ourP];
        d[@"iPhotoRecentDatabases"] = l;
    }
    if (music)
        d[@"iTunesRecentDatabases"] = @[ ourM ];
    else { /* Music's own XML, if "Share Library XML with other applications" is on */
        CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("iTunesRecentDatabases"), CFSTR("com.apple.iApps"));
        if (v && CFGetTypeID(v) == CFArrayGetTypeID())
            d[@"iTunesRecentDatabases"] = CFBridgingRelease(v);
        else if (v)
            CFRelease(v);
    }
    if (!d[@"iPhotoAutoImportPath"]) d[@"iPhotoAutoImportPath"] = @"~/Pictures/iPhoto Library/Auto Import";
    writePlist(d, gIApps);
}

static void doSync(void) {
    gBusy++;
    @autoreleasepool {
        BOOL p = syncPhotos(), m = syncMusic();
        writeIApps(p, m);
    }
    gBusy--;
    touch();
}

static void warmThumbs(void) {
    /* thumbnails ahead of time, newest first (requests are answered in between) */
    @autoreleasepool {
        if ([PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite] !=
            PHAuthorizationStatusAuthorized)
            return;
        NSInteger maxT = [[NSUserDefaults standardUserDefaults] integerForKey:@"ThumbAhead"];
        if (maxT <= 0) maxT = 500;
        PHFetchOptions *o = [PHFetchOptions new];
        o.sortDescriptors = @[ [NSSortDescriptor sortDescriptorWithKey:@"creationDate" ascending:NO] ];
        o.fetchLimit = (NSUInteger)maxT;
        NSInteger made = 0;
        for (PHAsset *a in [PHAsset fetchAssetsWithOptions:o]) {
            NSString *u = assetKey(a), *p = [gPhotos stringByAppendingFormat:@"/Thumbs/%@.jpg", u];
            if ([[NSFileManager defaultManager] fileExistsAtPath:p]) continue;
            @autoreleasepool {
                if (!makeThumb(u)) made++;
            }
        }
        if (made) logf_(@"%ld thumbnails made ahead", (long)made);
    }
}

/* the newest pictures (MasterAhead, 50 unless set; at most 5 movies) exported ahead too, so that the ones most likely
   used are there when a PowerPC app reaches for them (others are exported when it does) */
static void warmMasters(void) {
    @autoreleasepool {
        if ([PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite] !=
            PHAuthorizationStatusAuthorized)
            return;
        NSInteger max = [[NSUserDefaults standardUserDefaults] integerForKey:@"MasterAhead"];
        if (max <= 0) max = 50;
        PHFetchOptions *o = [PHFetchOptions new];
        o.sortDescriptors = @[ [NSSortDescriptor sortDescriptorWithKey:@"creationDate" ascending:NO] ];
        o.fetchLimit = (NSUInteger)max;
        NSInteger made = 0, movies = 0;
        for (PHAsset *a in [PHAsset fetchAssetsWithOptions:o]) {
            if (a.mediaType == PHAssetMediaTypeVideo && ++movies > 5) continue;
            @autoreleasepool {
                NSString *u = assetKey(a);
                if (!makeMaster(u)) made++;
            }
        }
        logf_(@"%ld pictures ready ahead", (long)made);
    }
}

/* ---------------- requests ---------------- */
static NSString *answer(NSString *line) {
    touch();
    NSArray *w = [line componentsSeparatedByString:@" "];
    NSString *cmd = w.firstObject, *arg = w.count > 1 ? w[1] : nil;
    if ([cmd isEqual:@"sync"]) {
        static int64_t lastSync = 0;
        int64_t now = (int64_t)time(NULL);
        if (now - lastSync >= 300) {
            lastSync = now;
            dispatch_async(gWork, ^{ doSync(); });
        }
        return @"ok";
    }
    if ([cmd isEqual:@"ping"]) return @"ok";
    if (!arg.length || [arg containsString:@"/"] || [arg hasPrefix:@"."]) return @"err bad request";
    NSString *err;
    gBusy++;
    @autoreleasepool {
        err = [cmd isEqual:@"thumb"] ? makeThumb(arg) : [cmd isEqual:@"master"] ? makeMaster(arg) : @"unknown request";
    }
    gBusy--;
    touch();
    if (err) logf_(@"%@ %@: %@", cmd, arg, err);
    return err ? [@"err " stringByAppendingString:err] : @"ok";
}

static void serveClient(int fd) {
    char buf[512];
    size_t o = 0;
    ssize_t k;
    while (o < sizeof buf - 1 && (k = read(fd, buf + o, sizeof buf - 1 - o)) > 0) {
        o += (size_t)k;
        if (memchr(buf, '\n', o)) break;
    }
    buf[o] = 0;
    char *nl = strchr(buf, '\n');
    if (nl) *nl = 0;
    NSString *r = [answer([NSString stringWithUTF8String:buf] ?: @"") stringByAppendingString:@"\n"];
    const char *s = r.UTF8String;
    (void)!write(fd, s, strlen(s));
    close(fd);
}

static int sockConnect(void) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    strlcpy(a.sun_path, gSock.fileSystemRepresentation, sizeof a.sun_path);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

// Runs as the helper: answers requests on a socket, four at a time, and quits after ten minutes without one. If a
// helper is running already, asks that one to look for changes and exits.
static void serve(void) {
    int fd = sockConnect();
    /* (already running) */
    if (fd >= 0) {
        (void)!write(fd, "sync\n", 5);
        char b[64];
        (void)!read(fd, b, sizeof b);
        close(fd);
        exit(0);
    }
    unlink(gSock.fileSystemRepresentation);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    strlcpy(a.sun_path, gSock.fileSystemRepresentation, sizeof a.sun_path);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 32)) {
        logf_(@"socket: %s", strerror(errno));
        exit(1);
    }
    chmod(gSock.fileSystemRepresentation, 0600);
    touch();
    dispatch_async(gWork, ^{
      doSync();
      warmThumbs();
      warmMasters();
    });
    dispatch_queue_t q = dispatch_queue_create("requests", DISPATCH_QUEUE_CONCURRENT);
    dispatch_semaphore_t lim = dispatch_semaphore_create(4);
    [NSThread detachNewThreadWithBlock:^{
      for (;;) {
          int c = accept(s, NULL, NULL);
          if (c < 0) continue;
          dispatch_semaphore_wait(lim, DISPATCH_TIME_FOREVER);
          dispatch_async(q, ^{
            serveClient(c);
            dispatch_semaphore_signal(lim);
          });
      }
    }];
    dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(
        t, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC), 30 * NSEC_PER_SEC, 5 * NSEC_PER_SEC);
    dispatch_source_set_event_handler(t, ^{
      NSInteger idle = [[NSUserDefaults standardUserDefaults] integerForKey:@"IdleSeconds"];
      if (idle <= 0) idle = 600;
      if (!gBusy && time(NULL) - gLast > idle) {
          unlink(gSock.fileSystemRepresentation);
          logf_(@"idle, quitting");
          exit(0);
      }
    });
    dispatch_resume(t);
}

// Without arguments it is the helper; --sync writes the libraries once; --thumb and --master make one picture and
// print the answer.
int main(int argc, const char **argv) {
    @autoreleasepool {
        NSString *home = NSHomeDirectory();
        gCache = [home stringByAppendingPathComponent:@"Library/Caches/Behistun/Media"];
        gPhotos = [gCache stringByAppendingPathComponent:@"Photos"];
        gMusic = [gCache stringByAppendingPathComponent:@"Music"];
        gIApps =
            [home stringByAppendingPathComponent:@"Library/Application Support/Behistun/iApps/com.apple.iApps.plist"];
        gSock = [gCache stringByAppendingPathComponent:@".helper.sock"];
        [[NSFileManager defaultManager] createDirectoryAtPath:gCache
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        gWork = dispatch_queue_create("sync", DISPATCH_QUEUE_SERIAL);
        gReq = dispatch_queue_create("req", DISPATCH_QUEUE_CONCURRENT);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        BOOL once = NO;
        NSString *req = nil, *reqArg = nil;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--sync"))
                once = YES;
            else if ((!strcmp(argv[i], "--thumb") || !strcmp(argv[i], "--master")) && i + 1 < argc) {
                req = [NSString stringWithUTF8String:argv[i] + 2];
                reqArg = [NSString stringWithUTF8String:argv[++i]];
            }
        }
        if (req) {
            dispatch_async(gWork, ^{
              NSString *r = answer([NSString stringWithFormat:@"%@ %@", req, reqArg]);
              printf("%s\n", r.UTF8String);
              exit([r isEqual:@"ok"] ? 0 : 1);
            });
        } else if (once)
            dispatch_async(gWork, ^{
              doSync();
              exit(0);
            });
        else
            serve();
    }
    CFRunLoopRun();
    return 0;
}
