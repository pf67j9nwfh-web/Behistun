/* Mac OS 9 System Folders: finding and choosing them. Part of Setup.m, and of the Intel version's preference pane. */
/* ---- Mac OS 9 System Folders on this Mac's disks ----
   Any name, any disk Classic can write to. The Finder file is called Finder in every language; the System file isn't,
   so go by its type. */
static OSType ItemType(NSString *p) {
    FSRef r;
    FSCatalogInfo ci;
    if (FSPathMakeRef((const UInt8 *)[p fileSystemRepresentation], &r, NULL) ||
        FSGetCatalogInfo(&r, kFSCatInfoFinderInfo | kFSCatInfoNodeFlags, &ci, NULL, NULL, NULL) ||
        (ci.nodeFlags & kFSNodeIsDirectoryMask))
        return 0;
    return ((FileInfo *)ci.finderInfo)->fileType;
}

static NSString *SystemFile(NSString *folder) {
    NSEnumerator *e;
    NSString *n;
    if (ItemType([folder stringByAppendingPathComponent:@"Finder"]) != 'FNDR') return nil;
    if (ItemType(n = [folder stringByAppendingPathComponent:@"System"]) == 'zsys') return n;
    for (e = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:folder error:NULL] objectEnumerator];
        (n = [e nextObject]);)
        if (ItemType([folder stringByAppendingPathComponent:n]) == 'zsys')
            return [folder stringByAppendingPathComponent:n];
    return nil;
}

static BOOL Writable(NSString *p) {
    struct statfs f;
    return !statfs([p fileSystemRepresentation], &f) && !(f.f_flags & MNT_RDONLY) && !strcmp(f.f_fstypename, "hfs");
}

/* its version, as in 0x0922, or 0 */
static int SystemVersion(NSString *folder) {
    FSRef r;
    ResFileRefNum f, old = CurResFile();
    Handle h;
    int v = 0;
    NSString *s = SystemFile(folder);
    if (!s || FSPathMakeRef((const UInt8 *)[s fileSystemRepresentation], &r, NULL)) return 0;
    SetResLoad(false);
    f = FSOpenResFile(&r, fsRdPerm);
    SetResLoad(true);
    if (f != -1) {
        UseResFile(f);
        if ((h = Get1Resource('vers', 1)) && GetHandleSize(h) >= 2)
            v = ((NumVersion *)*h)->majorRev << 8 | ((NumVersion *)*h)->minorAndBugRev;
        CloseResFile(f);
    }
    UseResFile(old);
    return v;
}

static NSString *VersionText(int v) {
    return !v       ? @"Mac OS 9"
           : v & 15 ? [NSString stringWithFormat:@"Mac OS %x.%x.%x", v >> 8, (v >> 4) & 15, v & 15]
                    : [NSString stringWithFormat:@"Mac OS %x.%x", v >> 8, (v >> 4) & 15];
}

static NSString *Volume(NSString *p) /* the name of the disk a path is on */
{
    FSRef r;
    FSCatalogInfo ci;
    HFSUniStr255 n;
    if (FSPathMakeRef((const UInt8 *)[p fileSystemRepresentation], &r, NULL) ||
        FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, NULL, NULL, NULL) ||
        FSGetVolumeInfo(ci.volume, 0, NULL, kFSVolInfoNone, NULL, &n, NULL))
        return @"";
    return [NSString stringWithCharacters:n.unicode length:n.length];
}

/* System Folders in p: p itself, or down to depth levels in it */
static void FindSystemFolders(NSString *p, int depth, NSMutableArray *a) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSEnumerator *e;
    NSString *n, *q;
    if (SystemFile(p)) {
        if (![a containsObject:p]) [a addObject:p];
        return;
    }
    if (!depth) return;
    for (e = [[fm contentsOfDirectoryAtPath:p error:NULL] objectEnumerator]; (n = [e nextObject]);) {
        if ([n hasPrefix:@"."] || [[n pathExtension] isEqualToString:@"app"] ||
            [[n pathExtension] isEqualToString:@"pkg"] ||
            ([p isEqualToString:@"/"] &&
                [[NSArray arrayWithObjects:@"net", @"home", @"dev", @"Network", @"Volumes", nil] containsObject:n]))
            continue;
        q = [p stringByAppendingPathComponent:n];
        if ([[[fm fileAttributesAtPath:q traverseLink:NO] fileType] isEqualToString:NSFileTypeDirectory])
            FindSystemFolders(q, depth - 1, a);
    }
}

NSString *ChosenSystemFolder(void) /* as the Classic pane saves it; it may be on a disk that isn't there */
{
    NSDictionary *d = [(id)CFPreferencesCopyValue(CFSTR("SystemFolder"), CFSTR("com.apple.Classic"),
        kCFPreferencesCurrentUser, kCFPreferencesCurrentHost) autorelease];
    NSString *p = [d isKindOfClass:[NSDictionary class]] ? [d objectForKey:@"FullPath"] : nil;
    return [p isKindOfClass:[NSString class]] ? p : nil;
}

NSArray *SystemFolders(void) /* that Classic can use, the chosen one first */
{
    NSMutableArray *a = [NSMutableArray array];
    NSString *v = ChosenSystemFolder();
    int i;
    if (v) FindSystemFolders(v, 0, a);
    FindSystemFolders(@"/System Folder", 0, a);
    FindSystemFolders(@"/", 1, a);
    /* NSWorkspace's list of volumes doesn't have a disk image that has been opened a moment ago */
    {
        struct statfs *m;
        int k, nm = getmntinfo(&m, MNT_NOWAIT);
        for (k = 0; k < nm; k++)
            if ((m[k].f_flags & MNT_LOCAL) && strcmp(m[k].f_mntonname, "/")) {
                v = [[NSFileManager defaultManager] stringWithFileSystemRepresentation:m[k].f_mntonname
                                                                                length:strlen(m[k].f_mntonname)];
                if (![[v lastPathComponent] hasPrefix:@"."] && Writable(v)) FindSystemFolders(v, 1, a);
            }
    }
    for (i = [a count] - 1; i >= 0; i--) {
        int n = SystemVersion([a objectAtIndex:i]);
        if (n && n < 0x0910) [a removeObjectAtIndex:i];
    }
    return a;
}

/* a script, language or region (all below 256). On Intel the Resource Manager turns the bytes round in some types of
 * resources by itself */
static int Small(UInt16 v) {
    v = EndianU16_BtoN(v);
    return v > 255 ? (v >> 8 | (v & 255) << 8) & 0xffff : v;
}

// The language of the Mac OS 9 in this folder, as Tiger's Classic names its .lproj folders; read from the System
// file's script and language numbers. nil if it can't be told.
static NSString *SystemLanguage(NSString *folder) {
    static const struct {
        int n;
        NSString *lproj;
    } l[] = {{0, @"English"}, {1, @"French"}, {2, @"German"}, {3, @"Italian"}, {4, @"Dutch"}, {5, @"sv"},
        {6, @"Spanish"}, {7, @"da"}, {8, @"pt"}, {9, @"no"}, {11, @"Japanese"}, {13, @"fi"}, {19, @"zh_TW"},
        {23, @"ko"}, {33, @"zh_CN"}};

    FSRef r;
    ResFileRefNum f, old = CurResFile();
    Handle h;
    int n = -1, script = -1;
    unsigned i;
    NSString *s = SystemFile(folder);
    if (!s || FSPathMakeRef((const UInt8 *)[s fileSystemRepresentation], &r, NULL)) return nil;
    SetResLoad(false);
    f = FSOpenResFile(&r, fsRdPerm);
    SetResLoad(true);
    if (f != -1) {
        UseResFile(f);
        if ((h = Get1Resource('itlc', 0)) && GetHandleSize(h) >= 2) script = Small(*(UInt16 *)*h);
        if (script >= 0 && (h = Get1Resource('itlb', script)) && GetHandleSize(h) >= 14) n = Small(((UInt16 *)*h)[6]);
        /* Brazil */
        if (script == 0 && n == 0 && (h = Get1Resource('vers', 1)) && GetHandleSize(h) >= 6 &&
            Small(((UInt16 *)*h)[2]) == 71)
            n = 8;
        CloseResFile(f);
    }
    UseResFile(old);
    for (i = 0; i < sizeof l / sizeof *l; i++)
        if (l[i].n == n) return l[i].lproj;
    return nil;
}

static TextEncoding EncodingOfOpen(void) /* of the System file that is the current resource file */
{
    Handle h;
    TextEncoding enc;
    int script = 0, lang = 0;
    if ((h = Get1Resource('itlc', 0)) && GetHandleSize(h) >= 2) script = Small(*(UInt16 *)*h);
    if ((h = Get1Resource('itlb', script)) && GetHandleSize(h) >= 14) lang = Small(((UInt16 *)*h)[6]);
    return UpgradeScriptInfoToTextEncoding(script, lang, kTextRegionDontCare, NULL, &enc) ? script
                                                                                          : GetTextEncodingBase(enc);
}

/* for a Mac OS 9 that isn't in a Roman language: older programs got its file names as "???#1F1", as Classic makes them
 * in the encoding of the Mac's user */
NSString *Mac9UserEncoding(NSString *folder) {
    FSRef r;
    ResFileRefNum f, old = CurResFile();
    NSString *s = SystemFile(folder);
    TextEncoding e;
    if (!s || FSPathMakeRef((const UInt8 *)[s fileSystemRepresentation], &r, NULL)) return nil;
    SetResLoad(false);
    f = FSOpenResFile(&r, fsRdPerm);
    SetResLoad(true);
    if (f == -1) return nil;
    UseResFile(f);
    e = EncodingOfOpen();
    CloseResFile(f);
    UseResFile(old);
    return e == kTextEncodingMacRoman ? nil
                                      : [NSString stringWithFormat:@"0x%X:0x%X:0x%X", getuid(), (unsigned)e,
                                            e == kTextEncodingMacJapanese ? 14 : 0];
}

/* a folder of the System Folder by its type: it has another name in other languages, which the System file's list
 * 'nfd#' has (see tbeshim.c) */
NSString *FolderOfType(NSString *folder, OSType t, NSString *english) {
    FSRef r;
    ResFileRefNum f, old = CurResFile();
    Handle h;
    NSString *s = SystemFile(folder), *name = nil, *en = [folder stringByAppendingPathComponent:english];
    TextEncoding enc;
    if ([[NSFileManager defaultManager] fileExistsAtPath:en] || !s ||
        FSPathMakeRef((const UInt8 *)[s fileSystemRepresentation], &r, NULL))
        return en;
    SetResLoad(false);
    f = FSOpenResFile(&r, fsRdPerm);
    SetResLoad(true);
    if (f == -1) return en;
    UseResFile(f);
    enc = EncodingOfOpen();
    if ((h = Get1Resource('nfd#', 0))) {
        long len = GetHandleSize(h), q = 6;
        unsigned char *b;
        HLock(h);
        b = (unsigned char *)*h;
        while (!name && q + 29 <= len && q + 29 + b[q + 28] <= len) {
            int nl = b[q + 28];
            if (EndianU32_BtoN(*(UInt32 *)(b + q)) == t && nl)
                name = [(id)CFStringCreateWithBytes(NULL, b + q + 29, nl, enc, false) autorelease];
            q += 28 + ((nl + 2) & ~1) + 4;
        }
    }
    CloseResFile(f);
    UseResFile(old);
    return name ? [folder stringByAppendingPathComponent:name] : en;
}

/* Classic updates files in the System Folder with its own of the same language, and doesn't start without them. Its
   number for the language is in the System file's 'itlb'; these are the ones 10.4 has, as its folders are called. */
/* the language of the chosen Mac OS 9, if 10.4 has Classic's files for it, but they aren't here */
NSString *MissingLanguage(NSString *classicStartup) {
    static const struct {
        NSString *lproj, *name;
    } l[] = {{@"sv", @"Swedish"}, {@"da", @"Danish"}, {@"pt", @"Portuguese"}, {@"no", @"Norwegian"},
        {@"fi", @"Finnish"}, {@"zh_TW", @"Traditional Chinese"}, {@"ko", @"Korean"}, {@"zh_CN", @"Simplified Chinese"}};

    NSString *c = ChosenSystemFolder(), *n;
    unsigned i;
    if (!c || !SystemFile(c)) {
        NSArray *a = SystemFolders();
        c = [a count] ? [a objectAtIndex:0] : nil;
    }
    if (!c || !(n = SystemLanguage(c)) ||
        [[NSFileManager defaultManager]
            fileExistsAtPath:[classicStartup stringByAppendingFormat:@"/Contents/Resources/%@.lproj/SystemFiles", n]])
        return nil;
    for (i = 0; i < sizeof l / sizeof *l; i++)
        if ([n isEqualToString:l[i].lproj]) return l[i].name;
    return n;
}

BOOL MacOS9Installed(void) {
    NSString *c = ChosenSystemFolder();
    NSDictionary *d;
    NSData *al;
    Handle h = NULL;
    FSRef r;
    Boolean ch;
    OSStatus e;
    if ((c && SystemFile(c)) || [SystemFolders() count]) return YES;
    /* the chosen one may be on a disk or disk image that its alias can mount (Classic Startup does the same) */
    d = [(id)CFPreferencesCopyValue(CFSTR("SystemFolder"), CFSTR("com.apple.Classic"), kCFPreferencesCurrentUser,
        kCFPreferencesCurrentHost) autorelease];
    al = c ? [d objectForKey:@"AliasRecord"] : nil;
    if (![al isKindOfClass:[NSData class]] || PtrToHand([al bytes], &h, [al length])) return NO;
    e = FSResolveAliasWithMountFlags(NULL, (AliasHandle)h, &r, &ch, 0);
    DisposeHandle(h);
    return e == noErr;
}
#ifndef __ppc__
/* Mac OS X itself uses these two to find folders in the System Folder ("Classic domain"). On Intel, where Apple had no
   Classic, that code of 10.4 crashes as soon as they are there: every program that asks, and Mac OS X's font server
   does half a minute after login. Classic can do without them. */
void ForgetClassicDomain(void) {
    CFStringRef app = CFSTR("com.apple.Classic"), k[2] = {CFSTR("BlessedDirID"), CFSTR("SystemVRefNum")};
    CFPropertyListRef v;
    int i, had = 0;
    for (i = 0; i < 2; i++)
        if ((v = CFPreferencesCopyValue(k[i], app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost))) {
            CFRelease(v);
            CFPreferencesSetValue(k[i], NULL, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
            had = 1;
        }
    if (had) CFPreferencesSynchronize(app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
}
#endif
/* choose a System Folder, exactly as the Classic pane does */
void UseSystemFolder(NSString *p) {
    FSRef r;
    FSCatalogInfo ci;
    AliasHandle al = NULL;
    struct statfs f;
    NSDictionary *d;
    NSNumber *dir, *vol;
    CFStringRef app = CFSTR("com.apple.Classic");
    if (FSPathMakeRef((const UInt8 *)[p fileSystemRepresentation], &r, NULL) ||
        FSGetCatalogInfo(&r, kFSCatInfoNodeID | kFSCatInfoVolume, &ci, NULL, NULL, NULL) || FSNewAlias(NULL, &r, &al) ||
        statfs([p fileSystemRepresentation], &f))
        return;
    dir = [NSNumber numberWithUnsignedInt:ci.nodeID];
    vol = [NSNumber numberWithInt:ci.volume];
    d = [NSDictionary dictionaryWithObjectsAndKeys:[NSData dataWithBytes:*al length:GetHandleSize((Handle)al)],
        @"AliasRecord", p, @"FullPath", [NSString stringWithUTF8String:f.f_mntfromname], @"DeviceName", dir, @"DirID",
        vol, @"VRefNum", nil];
    DisposeHandle((Handle)al);
    CFPreferencesSetValue(
        CFSTR("SystemFolder"), (CFDictionaryRef)d, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
#ifndef __ppc__
    ForgetClassicDomain();
#else
    CFPreferencesSetValue(
        CFSTR("BlessedDirID"), (CFNumberRef)dir, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSetValue(
        CFSTR("SystemVRefNum"), (CFNumberRef)vol, app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
#endif
    CFPreferencesSynchronize(app, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
}

void ChooseSystemFolderIfNone(void) {
    NSArray *a;
    unsigned i;
    if (ChosenSystemFolder() || ![(a = SystemFolders()) count]) return;
    /* rather than a copy beside it */
    for (i = 0; i < [a count]; i++)
        if ([[[a objectAtIndex:i] lastPathComponent] isEqualToString:@"System Folder"]) {
            UseSystemFolder([a objectAtIndex:i]);
            return;
        }
    UseSystemFolder([a objectAtIndex:0]);
}
