// update.m - GitHub Releases auto-update check, download, SHA-256 verification, and installer launch.
// Checks https://api.github.com/repos/pf67j9nwfh-web/Behistun/releases/latest at most once per day
// at launch (when enabled) or on demand via "Check for Updates…".
#import "update.h"
#import <CommonCrypto/CommonDigest.h>

static NSString *const kBHDefaultRepo     = @"pf67j9nwfh-web/Behistun";
static NSString *const kBHPrefRepo        = @"UpdateRepo";
static NSString *const kBHPrefAutoCheck   = @"CheckForUpdatesAutomatically";
static NSString *const kBHPrefLastCheck   = @"LastUpdateCheck";
static NSString *const kBHPrefSkipVersion = @"UpdateSkipVersion";
static const int64_t   kBHMaxAssetBytes   = 250LL * 1024LL * 1024LL;

// Compare dotted numeric version strings (stripping an optional leading 'v').
static BOOL bhVersionIsNewer(NSString *candidateVersion, NSString *currentVersion) {
    if (!candidateVersion.length) return NO;
    NSString *candidate = [candidateVersion stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString *current = [currentVersion stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if ([candidate hasPrefix:@"v"] || [candidate hasPrefix:@"V"]) candidate = [candidate substringFromIndex:1];
    if ([current hasPrefix:@"v"] || [current hasPrefix:@"V"]) current = [current substringFromIndex:1];

    NSArray<NSString *> *candidateParts = [candidate componentsSeparatedByString:@"."];
    NSArray<NSString *> *currentParts = [current componentsSeparatedByString:@"."];
    NSUInteger segmentCount = MAX(candidateParts.count, currentParts.count);
    for (NSUInteger i = 0; i < segmentCount; i++) {
        int candidateNum = (i < candidateParts.count) ? [candidateParts[i] intValue] : 0;
        int currentNum = (i < currentParts.count) ? [currentParts[i] intValue] : 0;
        if (candidateNum != currentNum) return candidateNum > currentNum;
    }
    return NO;
}

// Format a byte count into a short human-readable string (B, KB, MB).
static NSString *bhFormatByteCount(int64_t bytes) {
    if (bytes >= 1024LL * 1024LL) return [NSString stringWithFormat:@"%.1f MB", bytes / (1024.0 * 1024.0)];
    if (bytes >= 1024LL) return [NSString stringWithFormat:@"%.0f KB", bytes / 1024.0];
    return [NSString stringWithFormat:@"%lld B", bytes];
}

// Compute the lowercase hex SHA-256 digest of a file on disk without loading it all into RAM.
static NSString *bhSHA256ForFile(NSString *filePath) {
    NSInputStream *stream = [NSInputStream inputStreamWithFileAtPath:filePath];
    if (!stream) return nil;
    [stream open];

    CC_SHA256_CTX shaCtx;
    CC_SHA256_Init(&shaCtx);
    uint8_t buffer[32768];
    NSInteger bytesRead = 0;
    while ((bytesRead = [stream read:buffer maxLength:sizeof(buffer)]) > 0) {
        CC_SHA256_Update(&shaCtx, buffer, (CC_LONG)bytesRead);
    }
    [stream close];
    if (bytesRead < 0) return nil;

    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &shaCtx);
    NSMutableString *hexDigest = [NSMutableString stringWithCapacity:CC_SHA256_DIGEST_LENGTH * 2];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) [hexDigest appendFormat:@"%02x", digest[i]];
    return hexDigest;
}

@interface BHUpdater ()
@property (assign) BOOL isChecking;
@property (assign) BOOL downloadCancelled;
@property (strong) NSPanel *progressPanel;
@property (strong) NSProgressIndicator *progressBar;
@property (strong) NSTextField *statusLabel;
@property (strong) NSURLSession *downloadSession;
@property (strong) NSURLSessionDownloadTask *downloadTask;
@property (copy) NSDictionary *activeAsset;
@end

@implementation BHUpdater

+ (instancetype)sharedUpdater {
    static BHUpdater *sharedInstance;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{ sharedInstance = [BHUpdater new]; });
    return sharedInstance;
}

- (NSString *)currentVersion {
    NSString *version = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
    return version.length ? version : @"1.0.1";
}

- (NSString *)repositorySlug {
    NSString *override = [[NSUserDefaults standardUserDefaults] stringForKey:kBHPrefRepo];
    return override.length ? override : kBHDefaultRepo;
}

- (BOOL)autoCheckEnabled {
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    if ([defaults objectForKey:kBHPrefAutoCheck] == nil) return YES;
    return [defaults boolForKey:kBHPrefAutoCheck];
}

- (void)setAutoCheckEnabled:(BOOL)enabled {
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    [defaults setBool:enabled forKey:kBHPrefAutoCheck];
    [defaults synchronize];
}

// ---- Update check flow ----

- (void)checkForUpdatesAtLaunch {
    if (![self autoCheckEnabled]) return;
    NSDate *lastCheck = [[NSUserDefaults standardUserDefaults] objectForKey:kBHPrefLastCheck];
    if ([lastCheck isKindOfClass:[NSDate class]] && [[NSDate date] timeIntervalSinceDate:lastCheck] < 20.0 * 3600.0) return;
    [self startCheckManual:NO];
}

- (void)checkForUpdatesManual:(id)sender {
    (void)sender;
    [self startCheckManual:YES];
}

// Query GitHub's latest release API on a background NSURLSession task.
- (void)startCheckManual:(BOOL)manual {
    if (self.isChecking || self.downloadTask) return;
    self.isChecking = YES;

    NSString *apiURL = [NSString stringWithFormat:@"https://api.github.com/repos/%@/releases/latest", [self repositorySlug]];
    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:apiURL]
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:20.0];
    [request setValue:[@"Behistun/" stringByAppendingString:[self currentVersion]] forHTTPHeaderField:@"User-Agent"];
    [request setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];

    NSURLSessionDataTask *dataTask = [[NSURLSession sharedSession] dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        NSMutableDictionary *result = [NSMutableDictionary dictionary];
        result[@"manual"] = @(manual);
        NSHTTPURLResponse *httpResponse = [response isKindOfClass:[NSHTTPURLResponse class]] ? (NSHTTPURLResponse *)response : nil;

        if (error) {
            result[@"error"] = error.localizedDescription ?: @"The connection failed.";
        } else if (httpResponse.statusCode == 404) {
            result[@"error"] = @"none";
        } else if (httpResponse.statusCode != 200) {
            result[@"error"] = [NSString stringWithFormat:@"GitHub answered with status %ld.", (long)httpResponse.statusCode];
        } else {
            id parsedJSON = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
            if ([parsedJSON isKindOfClass:[NSDictionary class]] && [parsedJSON[@"tag_name"] isKindOfClass:[NSString class]]) {
                result[@"tag"] = parsedJSON[@"tag_name"];
                if ([parsedJSON[@"html_url"] isKindOfClass:[NSString class]]) result[@"url"] = parsedJSON[@"html_url"];
                if ([parsedJSON[@"name"] isKindOfClass:[NSString class]]) result[@"name"] = parsedJSON[@"name"];

                // Select a direct .pkg (preferred) or .pkg.zip installer asset from GitHub.
                NSArray *assets = [parsedJSON[@"assets"] isKindOfClass:[NSArray class]] ? parsedJSON[@"assets"] : nil;
                NSDictionary *selectedAsset = nil;
                for (id entry in assets) {
                    if (![entry isKindOfClass:[NSDictionary class]]) continue;
                    NSString *assetName = [entry[@"name"] isKindOfClass:[NSString class]] ? entry[@"name"] : @"";
                    NSString *downloadURL = [entry[@"browser_download_url"] isKindOfClass:[NSString class]] ? entry[@"browser_download_url"] : @"";
                    int64_t assetSize = [entry[@"size"] longLongValue];
                    NSString *lowerName = assetName.lowercaseString;
                    BOOL isInstaller = [lowerName hasSuffix:@".pkg"] || [lowerName hasSuffix:@".pkg.zip"];
                    if (!isInstaller || ![downloadURL hasPrefix:@"https://github.com/"] || assetSize <= 0 || assetSize >= kBHMaxAssetBytes) continue;

                    NSString *digest = [entry[@"digest"] isKindOfClass:[NSString class]] ? entry[@"digest"] : @"";
                    NSDictionary *candidate = @{ @"name": assetName, @"url": downloadURL, @"digest": digest, @"size": @(assetSize) };
                    if (!selectedAsset || [lowerName hasSuffix:@".pkg"]) selectedAsset = candidate;
                    if ([lowerName hasSuffix:@".pkg"]) break;
                }
                if (selectedAsset) result[@"asset"] = selectedAsset;
            } else {
                result[@"error"] = @"GitHub's answer was not understood.";
            }
        }
        dispatch_async(dispatch_get_main_queue(), ^{ [self handleCheckResult:result]; });
    }];
    [dataTask resume];
}

// Present the update check outcome on the main thread.
- (void)handleCheckResult:(NSDictionary *)result {
    self.isChecking = NO;
    BOOL manual = [result[@"manual"] boolValue];
    NSString *errorText = result[@"error"];
    if (errorText.length) {
        if (manual) {
            NSAlert *alert = [NSAlert new];
            alert.messageText = @"Could not check for updates";
            alert.informativeText = [errorText isEqualToString:@"none"]
                ? @"No release of Behistun has been published on GitHub yet."
                : errorText;
            [alert addButtonWithTitle:@"OK"];
            [alert runModal];
        }
        return;
    }

    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    [defaults setObject:[NSDate date] forKey:kBHPrefLastCheck];
    [defaults synchronize];

    NSString *latestTag = result[@"tag"];
    NSString *installedVersion = [self currentVersion];
    if (!bhVersionIsNewer(latestTag, installedVersion)) {
        if (manual) {
            NSAlert *alert = [NSAlert new];
            alert.messageText = @"Behistun is up to date";
            alert.informativeText = [NSString stringWithFormat:@"You have version %@, the latest release.", installedVersion];
            [alert addButtonWithTitle:@"OK"];
            [alert runModal];
        }
        return;
    }

    if (!manual && [latestTag isEqualToString:[defaults stringForKey:kBHPrefSkipVersion]]) return;

    [NSApp activateIgnoringOtherApps:YES];
    NSString *displayVersion = ([latestTag hasPrefix:@"v"] || [latestTag hasPrefix:@"V"]) ? [latestTag substringFromIndex:1] : latestTag;
    NSDictionary *asset = result[@"asset"];
    BOOL hasDirectInstaller = (asset != nil);

    NSAlert *alert = [NSAlert new];
    alert.messageText = [NSString stringWithFormat:@"Behistun %@ is available", displayVersion];
    alert.informativeText = hasDirectInstaller
        ? [NSString stringWithFormat:@"You have version %@. Would you like to download and install the new version?", installedVersion]
        : [NSString stringWithFormat:@"You have version %@. View the GitHub release page for update notes.", installedVersion];
    [alert addButtonWithTitle:(hasDirectInstaller ? @"Download and Install" : @"Open Download Page")];
    [alert addButtonWithTitle:@"Not Now"];
    [alert addButtonWithTitle:@"Skip This Version"];

    NSModalResponse choice = [alert runModal];
    if (choice == NSAlertThirdButtonReturn) {
        [defaults setObject:latestTag forKey:kBHPrefSkipVersion];
        [defaults synchronize];
        return;
    }
    if (choice != NSAlertFirstButtonReturn) return;

    if (hasDirectInstaller) {
        [self startDownloadForAsset:asset];
    } else {
        NSString *releaseURL = result[@"url"] ?: [NSString stringWithFormat:@"https://github.com/%@/releases/latest", [self repositorySlug]];
        [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:releaseURL]];
    }
}

// ---- Download progress UI and installer verification ----

- (void)showProgressPanelWithStatus:(NSString *)statusText {
    if (!self.progressPanel) {
        NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 420, 114)
                                                    styleMask:NSWindowStyleMaskTitled
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
        panel.title = @"Downloading Behistun Update";
        panel.releasedWhenClosed = NO;
        [panel center];

        NSTextField *label = [NSTextField labelWithString:@""];
        label.frame = NSMakeRect(20, 76, 380, 18);
        label.font = [NSFont systemFontOfSize:12.5];
        label.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [panel.contentView addSubview:label];
        self.statusLabel = label;

        NSProgressIndicator *bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(20, 50, 380, 18)];
        bar.style = NSProgressIndicatorStyleBar;
        bar.indeterminate = YES;
        [panel.contentView addSubview:bar];
        self.progressBar = bar;

        NSButton *cancelButton = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancelDownload:)];
        cancelButton.frame = NSMakeRect(320, 12, 80, 28);
        [panel.contentView addSubview:cancelButton];

        self.progressPanel = panel;
    }
    self.statusLabel.stringValue = statusText ?: @"Downloading…";
    self.progressBar.indeterminate = YES;
    [self.progressBar startAnimation:nil];
    [self.progressPanel makeKeyAndOrderFront:nil];
}

- (void)cancelDownload:(id)sender {
    (void)sender;
    self.downloadCancelled = YES;
    [self.downloadTask cancel];
    self.downloadTask = nil;
    [self.progressBar stopAnimation:nil];
    [self.progressPanel orderOut:nil];
}

- (void)startDownloadForAsset:(NSDictionary *)asset {
    self.downloadCancelled = NO;
    self.activeAsset = asset;
    NSString *fileName = [asset[@"name"] lastPathComponent] ?: @"Behistun.pkg";
    [self showProgressPanelWithStatus:[NSString stringWithFormat:@"Downloading %@…", fileName]];

    if (!self.downloadSession) {
        NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        config.timeoutIntervalForRequest = 60.0;
        self.downloadSession = [NSURLSession sessionWithConfiguration:config delegate:self delegateQueue:nil];
    }
    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:asset[@"url"]]];
    [request setValue:[@"Behistun/" stringByAppendingString:[self currentVersion]] forHTTPHeaderField:@"User-Agent"];
    self.downloadTask = [self.downloadSession downloadTaskWithRequest:request];
    [self.downloadTask resume];
}

// Enforce HTTPS on all GitHub CDN redirects.
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request completionHandler:(void (^)(NSURLRequest *))completionHandler {
    (void)session; (void)task; (void)response;
    completionHandler([[request.URL.scheme lowercaseString] isEqualToString:@"https"] ? request : nil);
}

- (void)URLSession:(NSURLSession *)session downloadTask:(NSURLSessionDownloadTask *)downloadTask didWriteData:(int64_t)bytesWritten totalBytesWritten:(int64_t)totalBytesWritten totalBytesExpectedToWrite:(int64_t)totalBytesExpectedToWrite {
    (void)session; (void)downloadTask; (void)bytesWritten;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self.downloadCancelled) return;
        if (totalBytesExpectedToWrite > 0) {
            self.progressBar.indeterminate = NO;
            self.progressBar.minValue = 0;
            self.progressBar.maxValue = (double)totalBytesExpectedToWrite;
            self.progressBar.doubleValue = (double)totalBytesWritten;
            int percent = (int)((totalBytesWritten * 100.0) / totalBytesExpectedToWrite);
            self.statusLabel.stringValue = [NSString stringWithFormat:@"%@ of %@ (%d%%)", bhFormatByteCount(totalBytesWritten), bhFormatByteCount(totalBytesExpectedToWrite), percent];
        } else {
            self.progressBar.indeterminate = YES;
            self.statusLabel.stringValue = [NSString stringWithFormat:@"%@ downloaded", bhFormatByteCount(totalBytesWritten)];
        }
    });
}

// Verify SHA-256 digest (when provided by GitHub), move into ~/Downloads, unpack .zip if needed, and launch Installer.
- (void)URLSession:(NSURLSession *)session downloadTask:(NSURLSessionDownloadTask *)downloadTask didFinishDownloadingToURL:(NSURL *)tempLocation {
    (void)session; (void)downloadTask;
    if (self.downloadCancelled) return;

    dispatch_async(dispatch_get_main_queue(), ^{
        self.progressBar.indeterminate = YES;
        [self.progressBar startAnimation:nil];
        self.statusLabel.stringValue = @"Checking and preparing the installer…";
    });

    NSString *errorMessage = nil;
    NSString *installerPath = nil;
    NSDictionary *asset = self.activeAsset;
    NSString *expectedDigest = asset[@"digest"];

    if ([expectedDigest isKindOfClass:[NSString class]] && [expectedDigest hasPrefix:@"sha256:"]) {
        NSString *actualHex = bhSHA256ForFile(tempLocation.path);
        NSString *expectedHex = [[expectedDigest substringFromIndex:7] lowercaseString];
        if (!actualHex || ![actualHex isEqualToString:expectedHex]) {
            errorMessage = @"The downloaded file does not match the checksum GitHub lists for it, so it was discarded.";
        }
    }

    if (!errorMessage) {
        NSString *downloadsDir = [NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"];
        NSFileManager *fileManager = [NSFileManager defaultManager];
        [fileManager createDirectoryAtPath:downloadsDir withIntermediateDirectories:YES attributes:nil error:nil];
        NSString *fileName = [asset[@"name"] lastPathComponent] ?: @"Behistun.pkg";
        NSString *savedPath = [downloadsDir stringByAppendingPathComponent:fileName];
        [fileManager removeItemAtPath:savedPath error:nil];

        NSError *moveError = nil;
        if (![fileManager moveItemAtPath:tempLocation.path toPath:savedPath error:&moveError]) {
            errorMessage = moveError.localizedDescription ?: @"The installer could not be saved in Downloads.";
        } else if ([[savedPath.lowercaseString pathExtension] isEqualToString:@"zip"]) {
            NSString *unpackDir = [NSTemporaryDirectory() stringByAppendingPathComponent:
                [NSString stringWithFormat:@"behistun-update-%@", [[NSUUID UUID] UUIDString]]];
            [fileManager createDirectoryAtPath:unpackDir withIntermediateDirectories:YES attributes:nil error:nil];
            NSTask *unpackTask = [NSTask new];
            unpackTask.launchPath = @"/usr/bin/ditto";
            unpackTask.arguments = @[ @"-x", @"-k", savedPath, unpackDir ];
            @try {
                [unpackTask launch];
                [unpackTask waitUntilExit];
                if (unpackTask.terminationStatus != 0) errorMessage = @"The downloaded archive could not be unpacked.";
            } @catch (NSException *exc) {
                (void)exc;
                errorMessage = @"The downloaded archive could not be unpacked.";
            }
            if (!errorMessage) {
                // GitHub renames spaces in asset names to dots (e.g. Behistun.1.0.1.pkg.zip -> "Behistun 1.0.1.pkg"),
                // so locate the unpacked .pkg inside unpackDir instead of deriving its name from the .zip filename.
                NSString *foundPkg = nil;
                NSDirectoryEnumerator *it = [fileManager enumeratorAtPath:unpackDir];
                for (NSString *rel in it) {
                    if ([rel hasPrefix:@"__MACOSX"] || [rel containsString:@"/__MACOSX"]) continue;
                    if ([[rel.lowercaseString pathExtension] isEqualToString:@"pkg"]) {
                        foundPkg = [unpackDir stringByAppendingPathComponent:rel];
                        break;
                    }
                }
                if (foundPkg) {
                    NSString *destPkg = [downloadsDir stringByAppendingPathComponent:foundPkg.lastPathComponent];
                    [fileManager removeItemAtPath:destPkg error:nil];
                    NSError *pkgMoveErr = nil;
                    if ([fileManager moveItemAtPath:foundPkg toPath:destPkg error:&pkgMoveErr]) {
                        installerPath = destPkg;
                        [fileManager removeItemAtPath:savedPath error:nil];
                    } else {
                        errorMessage = pkgMoveErr.localizedDescription ?: @"The unpacked installer could not be moved into Downloads.";
                    }
                } else {
                    errorMessage = @"The unpacked installer package could not be found in the downloaded archive.";
                }
            }
            [fileManager removeItemAtPath:unpackDir error:nil];
        } else {
            installerPath = savedPath;
        }
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        self.downloadTask = nil;
        [self.progressBar stopAnimation:nil];
        [self.progressPanel orderOut:nil];
        if (self.downloadCancelled) return;
        if (errorMessage.length) {
            NSAlert *alert = [NSAlert new];
            alert.messageText = @"The update could not be installed";
            alert.informativeText = errorMessage;
            [alert addButtonWithTitle:@"OK"];
            [alert runModal];
            return;
        }
        if (installerPath.length) {
            [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:installerPath]];
        }
    });
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    (void)session; (void)task;
    if (!error) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        self.downloadTask = nil;
        [self.progressBar stopAnimation:nil];
        [self.progressPanel orderOut:nil];
        if (self.downloadCancelled || error.code == NSURLErrorCancelled) return;
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"The installer was not downloaded";
        alert.informativeText = error.localizedDescription ?: @"The download failed.";
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
    });
}

@end
