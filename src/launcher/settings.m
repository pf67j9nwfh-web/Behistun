// settings.m - Behistun Launcher's App Settings window: the environment switches of ppcx and the
// behistun script (docs/ENVIRONMENT.md) for every app or for one, kept in
//   ~/Library/Application Support/Behistun/Settings/global.env          (All Apps)
//   ~/Library/Application Support/Behistun/Settings/apps/<key>.env      (one app)
// as NAME=value lines, which the behistun script reads at each launch (scripts/behistun,
// oah_settings). <key>: the bundle's CFBundleIdentifier, else its file name ("X.app"); a single-file
// Carbon app's or a tool's file name. "-" in an app's file removes a variable All Apps sets.
// The switches shown come from settings.json in the app's Resources; any other OAH_*, PPCX_* or VC_*
// variable goes under Other Variables.
#import <Cocoa/Cocoa.h>
#import "settings.h"
#import "setup.h"
#include <arpa/inet.h>

static NSString *RLSDir(void) {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/Behistun/Settings"];
}

static NSString *RLSFile(NSString *key) {
    if (!key) return [RLSDir() stringByAppendingPathComponent:@"global.env"];
    return [[RLSDir() stringByAppendingPathComponent:@"apps"]
        stringByAppendingPathComponent:[[key stringByReplacingOccurrencesOfString:@"/" withString:@"_"]
                                           stringByAppendingString:@".env"]];
}

static BOOL RLSValidName(NSString *n) {
    static NSRegularExpression *re;
    if (!re) re = [NSRegularExpression regularExpressionWithPattern:@"^(OAH|PPCX|VC)_[A-Z0-9_]+$" options:0 error:nil];
    return n.length && [re numberOfMatchesInString:n options:0 range:NSMakeRange(0, n.length)] == 1;
}

static BOOL RLSWrite(NSString *key, NSString *title, NSDictionary<NSString *, NSString *> *d);

// NAME=value lines, in file order (later lines win, as in the script)
static NSMutableDictionary<NSString *, NSString *> *RLSRead(NSString *key) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    NSString *s = [NSString stringWithContentsOfFile:RLSFile(key) encoding:NSUTF8StringEncoding error:nil];
    for (NSString *raw in [s componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        NSString *l = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        if ([l hasPrefix:@"export "]) l = [l substringFromIndex:7];
        if (!l.length || [l hasPrefix:@"#"]) continue;
        NSRange eq = [l rangeOfString:@"="];
        if (eq.location == NSNotFound) continue;
        NSString *n = [l substringToIndex:eq.location], *v = [l substringFromIndex:eq.location + 1];
        // (its name before there were more choices than on and off)
        if ([n isEqualToString:@"PPCX_NO_NETWORK"]) {
            n = @"PPCX_NETWORK";
            v = [@[ @"0", @"-", @"" ] containsObject:v] ? @"all" : @"mac";
        }
        if (RLSValidName(n)) d[n] = v;
    }
    if (!key) {  // what Classic's own File > Disable Network Access had set, before it moved here
        CFStringRef c = CFSTR("io.github.behistun.classic");
        if (CFPreferencesGetAppBooleanValue(CFSTR("DisableNetwork"), c, NULL)) {
            if (!d[@"OAH_CLASSIC_NETWORK"]) d[@"OAH_CLASSIC_NETWORK"] = @"none";
            if (RLSWrite(nil, nil, d)) {
                CFPreferencesSetAppValue(CFSTR("DisableNetwork"), NULL, c);
                CFPreferencesAppSynchronize(c);
            }
        }
    }
    return d;
}

static BOOL RLSWrite(NSString *key, NSString *title, NSDictionary<NSString *, NSString *> *d) {
    NSString *f = RLSFile(key);
    if (!d.count) {
        [[NSFileManager defaultManager] removeItemAtPath:f error:nil];
        return YES;
    }
    [[NSFileManager defaultManager] createDirectoryAtPath:f.stringByDeletingLastPathComponent
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    NSMutableString *s = [NSMutableString
        stringWithFormat:@"# Behistun settings for %@ (Behistun Launcher > App Settings).\n"
                          "# NAME=value; \"-\" removes a value All Apps sets. Read by the behistun script at launch.\n",
        key ? title : @"all apps"];
    for (NSString *n in [d.allKeys sortedArrayUsingSelector:@selector(compare:)]) [s appendFormat:@"%@=%@\n", n, d[n]];
    return [s writeToFile:f atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

NSString *RLSettingsKeyForPath(NSString *path) {
    NSString *p = path.stringByResolvingSymlinksInPath;
    NSString *k = nil;
    if ([p.pathExtension.lowercaseString isEqualToString:@"app"]) {
        for (NSString *pl in @[ @"Contents/Info.plist", @"Contents/Info-macos.plist" ]) {
            NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[p stringByAppendingPathComponent:pl]];
            id i = info[@"CFBundleIdentifier"];
            if ([i isKindOfClass:[NSString class]] && [i length]) {
                k = i;
                break;
            }
        }
    }
    if (!k) k = p.lastPathComponent;
    return [k stringByReplacingOccurrencesOfString:@"/" withString:@"_"];
}

// The server names in t, one or more on a line, in lower case and each one once. Lines of a hosts file are fine: their
// addresses, comments and names of this Mac are left out. What can't be a name goes to bad.
NSArray<NSString *> *RLServerNames(NSString *t, NSMutableArray<NSString *> *bad) {
    NSMutableOrderedSet *names = [NSMutableOrderedSet orderedSet];
    NSMutableCharacterSet *sep = [NSMutableCharacterSet whitespaceAndNewlineCharacterSet];
    [sep addCharactersInString:@",;"];
    for (NSString *line in [t componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        NSString *l = [line componentsSeparatedByString:@"#"][0];
        for (NSString *w in [l componentsSeparatedByCharactersInSet:sep]) {
            NSString *n = w.lowercaseString;
            struct in6_addr a;
            if (!n.length || inet_pton(AF_INET, n.UTF8String, &a) == 1 ||
                inet_pton(AF_INET6, [n componentsSeparatedByString:@"%"][0].UTF8String, &a) == 1 ||
                [@[ @"localhost", @"broadcasthost" ] containsObject:n])
                continue;
            if ([n rangeOfString:@"^[a-z0-9_][a-z0-9_-]*([.][a-z0-9_][a-z0-9_-]*)*[.]?$"
                         options:NSRegularExpressionSearch]
                    .location == NSNotFound)
                [bad addObject:w];
            else
                [names addObject:[n hasSuffix:@"."] ? [n substringToIndex:n.length - 1] : n];
        }
    }
    return names.array;
}

BOOL RLSettingsExist(NSString *key) {
    return [[NSFileManager defaultManager] fileExistsAtPath:RLSFile(key)];
}

// ---- the window ----
@interface RLSRow : NSObject
@property(copy) NSString *group;  // a category header when set
@property(strong) NSDictionary *item;  // settings.json entry
@end
@implementation RLSRow
@end

@interface RLSettingsController () <NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate, NSTextViewDelegate,
    NSComboBoxDelegate, NSTextFieldDelegate>
@property(strong) NSWindow *win;
@property(strong) NSPopUpButton *scope;
@property(strong) NSSearchField *search;
@property(strong) NSTableView *table;
@property CGFloat laidWidth;
@property(strong) NSTextView *other;
@property(strong) NSTextField *otherNote, *note;
@property(strong) NSArray *catalog;  // categories
@property(strong) NSMutableArray<RLSRow *> *rows;
@property(strong) NSArray<NSDictionary *> *apps;  // {key, title}
@property(copy) NSString *key, *title;  // nil key: All Apps
@property(strong) NSMutableDictionary<NSString *, NSString *> *values, *globalValues;
@property(strong) NSSet<NSString *> *known;
@end

@implementation RLSettingsController

+ (instancetype)shared {
    static RLSettingsController *c;
    if (!c) c = [RLSettingsController new];
    return c;
}

- (void)loadCatalog {
    NSString *f = [[NSBundle mainBundle] pathForResource:@"settings" ofType:@"json"];
    NSDictionary *d =
        f ? [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:f] options:0 error:nil] : nil;
    self.catalog = [d[@"categories"] isKindOfClass:[NSArray class]] ? d[@"categories"] : @[];
    NSMutableSet *k = [NSMutableSet set];
    for (NSDictionary *c in self.catalog)
        for (NSDictionary *i in c[@"items"]) [k addObject:i[@"name"]];
    self.known = k;
}

// Makes the App Settings window.
- (void)build {
    [self loadCatalog];
    self.win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 760, 620)
                                           styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                     NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                             backing:NSBackingStoreBuffered
                                               defer:NO];
    self.win.title = @"App Settings";
    self.win.minSize = NSMakeSize(620, 460);
    self.win.releasedWhenClosed = NO;
    self.win.delegate = self;
    NSView *cv = self.win.contentView;
    CGFloat W = 760, H = 620;

    NSTextField *l = [NSTextField labelWithString:@"Settings for:"];
    l.frame = NSMakeRect(14, H - 40, 90, 22);
    l.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [cv addSubview:l];
    self.scope = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(100, H - 44, 330, 28) pullsDown:NO];
    self.scope.target = self;
    self.scope.action = @selector(scopeChanged:);
    // (a narrow window: it doesn't go under the search field)
    self.scope.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [cv addSubview:self.scope];
    self.search = [[NSSearchField alloc] initWithFrame:NSMakeRect(W - 234, H - 41, 220, 24)];
    self.search.placeholderString = @"Find a setting";
    self.search.target = self;
    self.search.action = @selector(searchChanged:);
    self.search.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    [cv addSubview:self.search];

    self.note = [NSTextField wrappingLabelWithString:@""];
    self.note.frame = NSMakeRect(14, H - 80, W - 28, 32);
    self.note.textColor = [NSColor secondaryLabelColor];
    self.note.font = [NSFont systemFontOfSize:11];
    self.note.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [cv addSubview:self.note];

    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(12, 182, W - 24, H - 270)];
    sv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    sv.hasVerticalScroller = YES;
    sv.borderType = NSBezelBorder;
    self.table = [[NSTableView alloc] initWithFrame:sv.bounds];
    NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:@"s"];
    c.width = W - 30;
    c.resizingMask = NSTableColumnAutoresizingMask;
    [self.table addTableColumn:c];
    self.table.headerView = nil;
    self.table.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    self.table.selectionHighlightStyle = NSTableViewSelectionHighlightStyleNone;
    self.table.dataSource = self;
    self.table.delegate = self;
    if (@available(macOS 11.0, *)) self.table.style = NSTableViewStylePlain;
    sv.documentView = self.table;
    [cv addSubview:sv];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(resized:)
                                                 name:NSViewFrameDidChangeNotification
                                               object:self.table];

    NSTextField *ol = [NSTextField
        labelWithString:@"Other variables (one NAME=value per line; OAH_, PPCX_ or VC_ names, see ENVIRONMENT.md):"];
    ol.frame = NSMakeRect(14, 154, W - 28, 20);
    ol.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    [cv addSubview:ol];
    NSScrollView *os = [[NSScrollView alloc] initWithFrame:NSMakeRect(12, 72, W - 24, 80)];
    os.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    os.hasVerticalScroller = YES;
    os.borderType = NSBezelBorder;
    self.other = [[NSTextView alloc] initWithFrame:os.bounds];
    self.other.font = [NSFont userFixedPitchFontOfSize:12];
    self.other.automaticQuoteSubstitutionEnabled = NO;
    self.other.automaticDashSubstitutionEnabled = NO;
    self.other.automaticTextReplacementEnabled = NO;
    self.other.automaticSpellingCorrectionEnabled = NO;
    self.other.richText = NO;
    self.other.delegate = self;
    self.other.autoresizingMask = NSViewWidthSizable;
    os.documentView = self.other;
    [cv addSubview:os];
    self.otherNote = [NSTextField labelWithString:@""];
    self.otherNote.frame = NSMakeRect(14, 50, W - 28, 18);
    self.otherNote.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    self.otherNote.textColor = [NSColor systemRedColor];
    self.otherNote.font = [NSFont systemFontOfSize:11];
    [cv addSubview:self.otherNote];

    NSButton *reset = [NSButton buttonWithTitle:@"Reset to Defaults…" target:self action:@selector(resetClicked:)];
    reset.frame = NSMakeRect(12, 12, 170, 32);
    reset.autoresizingMask = NSViewMaxXMargin | NSViewMaxYMargin;
    [cv addSubview:reset];
    NSButton *folder = [NSButton buttonWithTitle:@"Show Settings Files" target:self action:@selector(showFiles:)];
    folder.frame = NSMakeRect(186, 12, 170, 32);
    folder.autoresizingMask = NSViewMaxXMargin | NSViewMaxYMargin;
    [cv addSubview:folder];
    NSButton *done = [NSButton buttonWithTitle:@"Done" target:self.win action:@selector(performClose:)];
    done.frame = NSMakeRect(W - 112, 12, 100, 32);
    done.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
    done.keyEquivalent = @"\033";
    [cv addSubview:done];
    [self.win center];
    [self.win setFrameAutosaveName:@"BehistunAppSettings"];
    [self.table sizeLastColumnToFit];
}

- (void)showForKey:(NSString *)key title:(NSString *)title apps:(NSArray<NSDictionary *> *)apps {
    if (!self.win) [self build];
    self.apps = apps;
    [self saveOther];
    self.key = key;
    self.title = title;
    [self fillScope];
    [self load];
    [self.win makeKeyAndOrderFront:nil];
    [self.win makeFirstResponder:self.search];  // type to find a setting
}

- (void)fillScope {
    [self.scope removeAllItems];
    [self.scope addItemWithTitle:@"All Apps"];
    self.scope.lastItem.representedObject = nil;
    [self.scope.menu addItem:[NSMenuItem separatorItem]];
    NSMutableArray *list = [self.apps mutableCopy];
    BOOL have = NO;
    for (NSDictionary *a in list)
        if ([a[@"key"] isEqualToString:self.key ?: @""]) have = YES;
    if (self.key && !have) [list addObject:@{@"key" : self.key, @"title" : self.title ?: self.key}];
    for (NSDictionary *a in list) {
        NSString *t = a[@"title"];
        if (RLSettingsExist(a[@"key"])) t = [t stringByAppendingString:@"  •"];
        NSMenuItem *mi = [[NSMenuItem alloc] initWithTitle:t action:nil keyEquivalent:@""];
        mi.representedObject = a;
        mi.toolTip = a[@"key"];
        [self.scope.menu addItem:mi];
        if (self.key && [a[@"key"] isEqualToString:self.key]) [self.scope selectItem:mi];
    }
    if (!self.key) [self.scope selectItemAtIndex:0];
}

- (void)scopeChanged:(id)sender {
    [self saveOther];
    NSDictionary *a = self.scope.selectedItem.representedObject;
    self.key = a[@"key"];
    self.title = a[@"title"];
    [self load];
}

- (void)load {
    self.values = RLSRead(self.key);
    self.globalValues = self.key ? RLSRead(nil) : [NSMutableDictionary dictionary];
    self.win.title =
        self.key ? [NSString stringWithFormat:@"App Settings — %@", self.title] : @"App Settings — All Apps";
    self.note.stringValue =
        self.key
            ? [NSString stringWithFormat:
                      @"Settings for %@ only (%@); “As All Apps” follows the All Apps settings. They take effect the next time the app opens.",
                  self.title, self.key]
            : @"Settings for every PowerPC application. Individual settings override global ones. These settings will take effect the next time an app opens.";
    NSMutableString *o = [NSMutableString string];
    for (NSString *n in [self.values.allKeys sortedArrayUsingSelector:@selector(compare:)])
        if (![self.known containsObject:n]) [o appendFormat:@"%@=%@\n", n, self.values[n]];
    self.other.string = o;
    self.otherNote.stringValue = @"";
    [self rebuildRows];
}

- (BOOL)only64 {  // the app has 64-bit PowerPC code only: nothing to choose
    for (NSDictionary *a in self.apps)
        if (self.key && [a[@"key"] isEqualToString:self.key]) return [a[@"only64"] boolValue];
    return NO;
}

// Fills the table with the settings that apply here: to the chosen application or to all, to the installed
// subsystems, and to what is typed in the search field.
- (void)rebuildRows {
    NSString *q = self.search.stringValue.lowercaseString;
    self.rows = [NSMutableArray array];
    for (NSDictionary *c in self.catalog) {
        if ([c[@"scope"] isEqualToString:@"all"] && (self.key || !RLHaveClassic())) continue;  // (Classic's)
        NSMutableArray *its = [NSMutableArray array];
        for (NSDictionary *i in c[@"items"]) {
            if (self.key && [i[@"scope"] isEqualToString:@"all"]) continue;
            // (the choice of a subsystem: where there is one)
            if ([@[ @"OAH_PANEL_LEOPARD", @"OAH_SAVER_LEOPARD" ] containsObject:i[@"name"]] &&
                !(RLHaveLeopard() && RLHaveMacOSX()))
                continue;
            if ([i[@"name"] isEqualToString:@"OAH_USE_CLASSIC"] &&
                !(RLHaveClassic() && (RLHaveMacOSX() || RLHaveLeopard())))
                continue;
            if ([i[@"name"] isEqualToString:@"OAH_USE_LEOPARD"] &&
                (!(RLHaveLeopard() && RLHaveMacOSX()) || [self only64]))
                continue;
            if (q.length) {
                NSString *hay =
                    [NSString stringWithFormat:@"%@ %@ %@", i[@"name"], i[@"title"], i[@"desc"]].lowercaseString;
                if ([hay rangeOfString:q].location == NSNotFound) continue;
            }
            RLSRow *r = [RLSRow new];
            r.item = i;
            [its addObject:r];
        }
        if (!its.count) continue;
        RLSRow *g = [RLSRow new];
        g.group = c[@"title"];
        [self.rows addObject:g];
        [self.rows addObjectsFromArray:its];
    }
    [self.table reloadData];
}

- (void)searchChanged:(id)sender {
    [self rebuildRows];
}

// (it doesn't get narrower by itself: the choices were cut off at the right)
- (void)windowDidResize:(NSNotification *)n {
    [self.table sizeLastColumnToFit];
}

// a new width: the descriptions wrap anew (not the scroll view's change: the table is wider only after it)
- (void)resized:(NSNotification *)n {
    if (self.table.bounds.size.width == self.laidWidth) return;
    self.laidWidth = self.table.bounds.size.width;
    NSResponder *f = self.win.firstResponder;  // (a value being typed is kept)
    if ([f isKindOfClass:[NSView class]] && [(NSView *)f isDescendantOf:self.table]) [self.win makeFirstResponder:nil];
    [self.table reloadData];
}

// ---- table ----
- (NSInteger)numberOfRowsInTableView:(NSTableView *)tv {
    return self.rows.count;
}

- (BOOL)tableView:(NSTableView *)tv isGroupRow:(NSInteger)row {
    return self.rows[row].group != nil;
}

- (CGFloat)descWidth {
    return MAX(200, self.table.bounds.size.width - 264);
}

- (CGFloat)tableView:(NSTableView *)tv heightOfRow:(NSInteger)row {
    RLSRow *r = self.rows[row];
    if (r.group) return 26;
    NSRect b = [r.item[@"desc"] boundingRectWithSize:NSMakeSize([self descWidth], 1e4)
                                             options:NSStringDrawingUsesLineFragmentOrigin
                                          attributes:@{NSFontAttributeName : [NSFont systemFontOfSize:11]}];
    return MAX(58, 30 + ceil(b.size.height) + 14);
}

- (NSString *)stateText:(NSDictionary *)i value:(NSString *)v {
    if (!v) return nil;
    if ([i[@"type"] isEqualToString:@"choice"]) {
        for (NSArray *o in i[@"options"])
            if ([o[0] isEqualToString:v]) return o[1];
        return i[@"options"][0][1];
    }
    if ([i[@"type"] isEqualToString:@"flag"]) {
        if ([v isEqualToString:@"-"] || (i[@"off"] && [v isEqualToString:i[@"off"]])) return @"Off";
        return @"On";
    }
    if ([i[@"type"] isEqualToString:@"names"]) {
        NSUInteger n = RLServerNames(v, nil).count;
        return !n ? @"None" : n == 1 ? @"1 name" : [NSString stringWithFormat:@"%lu names", (unsigned long)n];
    }
    return [v isEqualToString:@"-"] ? @"default" : v;
}

// A row: the title of a group, or a setting with its description and a pop-up menu (on or off), a combo box (a value)
// or a button that opens a list.
- (NSView *)tableView:(NSTableView *)tv viewForTableColumn:(NSTableColumn *)col row:(NSInteger)row {
    RLSRow *r = self.rows[row];
    CGFloat w = tv.bounds.size.width;
    if (r.group) {
        NSTextField *t = [NSTextField labelWithString:r.group];
        t.font = [NSFont boldSystemFontOfSize:13];
        t.frame = NSMakeRect(6, 4, w - 12, 18);
        NSView *v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, 26)];
        [v addSubview:t];
        return v;
    }
    NSDictionary *i = r.item;
    NSString *name = i[@"name"], *cur = self.values[name], *glob = self.globalValues[name];
    CGFloat h = [self tableView:tv heightOfRow:row];
    NSView *v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
    v.autoresizingMask = NSViewWidthSizable;
    NSTextField *t = [NSTextField labelWithString:i[@"title"]];
    t.font = cur ? [NSFont boldSystemFontOfSize:13] : [NSFont systemFontOfSize:13];
    t.frame = NSMakeRect(10, h - 22, [self descWidth], 18);
    t.lineBreakMode = NSLineBreakByTruncatingTail;
    [v addSubview:t];
    NSTextField *d = [NSTextField wrappingLabelWithString:i[@"desc"] ?: @""];
    d.font = [NSFont systemFontOfSize:11];
    d.textColor = [NSColor secondaryLabelColor];
    d.frame = NSMakeRect(10, 4, [self descWidth], h - 28);
    d.selectable = NO;
    [v addSubview:d];
    NSTextField *nm = [NSTextField labelWithString:name];
    nm.font = [NSFont userFixedPitchFontOfSize:10];
    nm.textColor = [NSColor tertiaryLabelColor];
    nm.alignment = NSTextAlignmentRight;
    nm.frame = NSMakeRect(w - 240, h - 48, 222, 14);
    nm.autoresizingMask = NSViewMinXMargin;
    [v addSubview:nm];
    NSRect cf = NSMakeRect(w - 240, h - 28, 222, 24);
    if ([i[@"type"] isEqualToString:@"flag"]) {
        NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:cf pullsDown:NO];
        p.controlSize = NSControlSizeSmall;
        p.font = [NSFont systemFontOfSize:11];
        NSString *gs = [self stateText:i value:glob];
        [p addItemWithTitle:self.key ? [NSString stringWithFormat:@"As All Apps (%@)", gs ?: @"Off"]
                                     : @"Default (Off)"];
        [p addItemWithTitle:@"On"];
        if (self.key) [p addItemWithTitle:@"Off"];
        NSString *st = [self stateText:i value:cur];
        if ([st isEqualToString:@"On"])
            [p selectItemAtIndex:1];
        else if ([st isEqualToString:@"Off"] && self.key)
            [p selectItemAtIndex:2];
        else
            [p selectItemAtIndex:0];
        p.identifier = name;
        p.target = self;
        p.action = @selector(flagChanged:);
        p.autoresizingMask = NSViewMinXMargin;
        [v addSubview:p];
    } else if ([i[@"type"] isEqualToString:@"choice"]) {
        NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:cf pullsDown:NO];
        p.controlSize = NSControlSizeSmall;
        p.font = [NSFont systemFontOfSize:11];
        if (self.key)
            [p addItemWithTitle:[NSString stringWithFormat:@"As All Apps (%@)",
                                    [self stateText:i value:glob] ?: i[@"options"][0][1]]];
        for (NSArray *o in i[@"options"]) {
            [p addItemWithTitle:o[1]];
            p.lastItem.representedObject = o[0];
            if ([o[0] isEqualToString:cur]) [p selectItem:p.lastItem];
        }
        p.identifier = name;
        p.target = self;
        p.action = @selector(choiceChanged:);
        p.autoresizingMask = NSViewMinXMargin;
        [v addSubview:p];
    } else if ([i[@"type"] isEqualToString:@"names"]) {
        NSString *st = [self stateText:i value:cur], *gs = [self stateText:i value:glob] ?: @"None";
        if (!st) st = self.key ? [NSString stringWithFormat:@"As All Apps (%@)", gs] : gs;
        NSButton *b = [NSButton buttonWithTitle:[st stringByAppendingString:@"…"]
                                         target:self
                                         action:@selector(namesClicked:)];
        b.controlSize = NSControlSizeSmall;
        b.font = [NSFont systemFontOfSize:11];
        b.frame = cf;
        b.identifier = name;
        b.accessibilityLabel = [NSString stringWithFormat:@"%@: %@", i[@"title"], st];
        b.autoresizingMask = NSViewMinXMargin;
        [v addSubview:b];
    } else {
        NSComboBox *cb = [[NSComboBox alloc] initWithFrame:cf];
        cb.controlSize = NSControlSizeSmall;
        cb.font = [NSFont systemFontOfSize:11];
        for (id ch in i[@"choices"] ?: @[]) [cb addItemWithObjectValue:[ch description]];
        cb.numberOfVisibleItems = 8;
        NSString *def = i[@"placeholder"] ?: @"";
        cb.placeholderString = (self.key && glob)
                                   ? [NSString stringWithFormat:@"All Apps: %@", [self stateText:i value:glob]]
                                   : [NSString stringWithFormat:@"Default (%@)", def];
        cb.stringValue = cur ?: @"";
        cb.identifier = name;
        cb.target = self;
        cb.action = @selector(valueChanged:);
        cb.delegate = self;
        cb.autoresizingMask = NSViewMinXMargin;
        [v addSubview:cb];
    }
    return v;
}

// ---- edits ----
- (void)save {
    if (!RLSWrite(self.key, self.title, self.values)) {
        NSAlert *a = [NSAlert new];
        a.messageText = @"The settings could not be saved";
        a.informativeText = RLSFile(self.key);
        [a beginSheetModalForWindow:self.win completionHandler:nil];
    }
    NSInteger sel = self.scope.indexOfSelectedItem;
    [self fillScope];
    if (sel >= 0 && sel < self.scope.numberOfItems) [self.scope selectItemAtIndex:sel];
    [[NSNotificationCenter defaultCenter] postNotificationName:RLSettingsChangedNotification object:nil];
}

- (NSDictionary *)itemNamed:(NSString *)n {
    for (NSDictionary *c in self.catalog)
        for (NSDictionary *i in c[@"items"])
            if ([i[@"name"] isEqualToString:n]) return i;
    return nil;
}

- (void)reloadRowFor:(NSString *)name {
    for (NSUInteger k = 0; k < self.rows.count; k++)
        if ([self.rows[k].item[@"name"] isEqualToString:name]) {
            [self.table reloadDataForRowIndexes:[NSIndexSet indexSetWithIndex:k]
                                  columnIndexes:[NSIndexSet indexSetWithIndex:0]];
            break;
        }
}

- (void)flagChanged:(NSPopUpButton *)p {
    NSString *n = p.identifier;
    NSDictionary *i = [self itemNamed:n];
    switch (p.indexOfSelectedItem) {
    case 1: self.values[n] = @"1"; break;
    case 2: self.values[n] = i[@"off"] ?: @"-"; break;
    default: [self.values removeObjectForKey:n];
    }
    [self save];
    [self reloadRowFor:n];
}

- (void)choiceChanged:(NSPopUpButton *)p {  // the first is no setting: as All Apps, or for All Apps the default
    if (p.indexOfSelectedItem > 0)
        self.values[p.identifier] = p.selectedItem.representedObject;
    else
        [self.values removeObjectForKey:p.identifier];
    [self save];
    [self reloadRowFor:p.identifier];
}

- (void)namesClicked:(NSButton *)b {
    NSString *n = b.identifier, *v = self.values[n] ?: self.globalValues[n];
    [self editNames:n text:[RLServerNames(v ?: @"", nil) componentsJoinedByString:@"\n"] bad:nil];
}

// The sheet for a list of server names; again with what was typed when some of it can't be a name.
- (void)editNames:(NSString *)n text:(NSString *)text bad:(NSArray<NSString *> *)bad {
    NSAlert *a = [NSAlert new];
    a.messageText = [self itemNamed:n][@"title"];
    a.informativeText =
        bad.count ? [NSString stringWithFormat:@"Not a server name: %@", [bad componentsJoinedByString:@", "]]
        : self.key
            ? [NSString stringWithFormat:@"One name on each line, or lines of a hosts file. %@ uses this list instead "
                                          "of the one for All Apps.",
                  self.title]
            : @"One name on each line, or lines of a hosts file.";
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 400, 200)];
    sv.hasVerticalScroller = YES;
    sv.borderType = NSBezelBorder;
    NSTextView *tv = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, sv.contentSize.width, sv.contentSize.height)];
    tv.autoresizingMask = NSViewWidthSizable;
    tv.richText = NO;
    tv.allowsUndo = YES;
    tv.font = [NSFont userFixedPitchFontOfSize:12];
    tv.automaticQuoteSubstitutionEnabled = NO;
    tv.automaticDashSubstitutionEnabled = NO;
    tv.automaticTextReplacementEnabled = NO;
    tv.automaticSpellingCorrectionEnabled = NO;
    tv.continuousSpellCheckingEnabled = NO;
    tv.accessibilityLabel = a.messageText;
    tv.string = text;
    sv.documentView = tv;
    a.accessoryView = sv;
    [a addButtonWithTitle:@"Save"];
    [a addButtonWithTitle:@"Cancel"];
    if (self.key && self.values[n]) [a addButtonWithTitle:@"Use All Apps List"];
    a.window.initialFirstResponder = tv;
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r == NSAlertSecondButtonReturn) return;
                NSMutableArray *wrong = [NSMutableArray array];
                NSString *v = [RLServerNames(tv.string, wrong) componentsJoinedByString:@","];
                if (r == NSAlertFirstButtonReturn && wrong.count) {
                    [self editNames:n text:tv.string bad:wrong];
                    return;
                }
                // (an app's own empty list: nothing is blocked for it)
                if (!v.length && self.key && self.globalValues[n]) v = @"-";
                if (r == NSAlertFirstButtonReturn && v.length)
                    self.values[n] = v;
                else
                    [self.values removeObjectForKey:n];
                [self save];
                [self reloadRowFor:n];
              }];
}

- (void)valueChanged:(NSComboBox *)cb {
    NSString *n = cb.identifier;
    NSString *v = [cb.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    v = [[v componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]] componentsJoinedByString:@" "];
    if ([self.values[n] ?: @"" isEqualToString:v]) return;
    if (v.length)
        self.values[n] = v;
    else
        [self.values removeObjectForKey:n];
    [self save];
    [self reloadRowFor:n];
}

- (void)comboBoxSelectionDidChange:(NSNotification *)n {
    NSComboBox *cb = n.object;
    // (stringValue is the new one after this)
    dispatch_async(dispatch_get_main_queue(), ^{ [self valueChanged:cb]; });
}

- (void)controlTextDidEndEditing:(NSNotification *)n {
    if ([n.object isKindOfClass:[NSComboBox class]]) [self valueChanged:n.object];
}

// Other Variables: saved as typed (lines that are not NAME=value with a known prefix are pointed out)
- (void)textDidChange:(NSNotification *)n {
    [self saveOtherQuiet:YES];
}

// everything still being typed, before another app's settings are shown or the window closes: a value in a table field
// is saved when its editing ends, which has to be while self.key is still the app it was typed for
- (void)saveOther {
    [self.win makeFirstResponder:nil];
    [self saveOtherQuiet:NO];
}

// Takes over the lines NAME=value of the text field for other settings, says which can't be used, and saves if
// anything has changed.
- (void)saveOtherQuiet:(BOOL)typing {
    if (!self.values) return;
    NSMutableDictionary *nv = [NSMutableDictionary dictionary];
    for (NSString *k in self.values)
        if ([self.known containsObject:k]) nv[k] = self.values[k];
    NSMutableArray *bad = [NSMutableArray array];
    for (NSString *raw in
        [self.other.string componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        NSString *l = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        if ([l hasPrefix:@"export "]) l = [l substringFromIndex:7];
        if (!l.length || [l hasPrefix:@"#"]) continue;
        NSRange eq = [l rangeOfString:@"="];
        NSString *nm = eq.location == NSNotFound ? l : [l substringToIndex:eq.location];
        if (eq.location == NSNotFound || !RLSValidName(nm)) {
            [bad addObject:nm];
            continue;
        }
        nv[nm] = [l substringFromIndex:eq.location + 1];
    }
    self.otherNote.stringValue =
        bad.count ? [NSString stringWithFormat:@"Not used (needs NAME=value with an OAH_, PPCX_ or VC_ name): %@",
                        [bad componentsJoinedByString:@", "]]
                  : @"";
    if ([nv isEqualToDictionary:self.values]) return;
    BOOL catalogChanged = NO;
    for (NSString *k in self.known)
        if (![nv[k] ?: @"" isEqualToString:self.values[k] ?: @""]) catalogChanged = YES;
    self.values = nv;
    [self save];
    if (catalogChanged) [self.table reloadData];
}

- (void)resetClicked:(id)sender {
    NSAlert *a = [NSAlert new];
    a.messageText = self.key ? [NSString stringWithFormat:@"Remove all settings for %@?", self.title]
                             : @"Remove the settings for all apps?";
    a.informativeText = self.key ? @"The app will use the All Apps settings." : @"Each app's own settings stay.";
    [a addButtonWithTitle:@"Remove"];
    [a addButtonWithTitle:@"Cancel"];
    [a beginSheetModalForWindow:self.win
              completionHandler:^(NSModalResponse r) {
                if (r != NSAlertFirstButtonReturn) return;
                self.values = [NSMutableDictionary dictionary];
                [self save];
                [self load];
              }];
}

- (void)reloadKey:(NSString *)k {
    if (self.win.isVisible && [k isEqualToString:self.key]) [self load];
}

- (void)showFiles:(id)sender {
    NSString *f = RLSFile(self.key);
    if ([[NSFileManager defaultManager] fileExistsAtPath:f])
        [[NSWorkspace sharedWorkspace] selectFile:f inFileViewerRootedAtPath:@""];
    else {
        [[NSFileManager defaultManager] createDirectoryAtPath:RLSDir()
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:RLSDir()]];
    }
}

- (void)windowWillClose:(NSNotification *)n {
    [self saveOther];
}

@end

NSString *RLSettingsGet(NSString *key, NSString *name) {
    return RLSRead(key)[name];
}

void RLSettingsSet(NSString *key, NSString *title, NSString *name, NSString *value) {
    NSMutableDictionary *d = RLSRead(key);
    d[name] = value;
    RLSWrite(key, title, d);
    [[RLSettingsController shared] reloadKey:key];
    [[NSNotificationCenter defaultCenter] postNotificationName:RLSettingsChangedNotification object:nil];
}
