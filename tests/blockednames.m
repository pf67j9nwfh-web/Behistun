// blockednames.m - App Settings' list of blocked server names (src/launcher/settings.m): what is taken from pasted
// text, and its sheet for all apps and for one. Settings go to a folder of its own; the windows stay off the screen.
// clang -fobjc-arc -framework Cocoa -o /tmp/blockednames tests/blockednames.m && CFFIXED_USER_HOME=$(mktemp -d)
//     /tmp/blockednames src/launcher/settings.json [PICTURE.png]
#include "../src/launcher/settings.m"

BOOL RLHaveMacOSX(void) {
    return YES;
}

BOOL RLHaveLeopard(void) {
    return YES;
}

BOOL RLHaveClassic(void) {
    return YES;
}

static int failed;
static RLSettingsController *S;
static NSString *const N = @"OAH_BLOCKED_NAMES";

static void check(NSString *what, NSString *got, NSString *want) {
    BOOL ok = got == want || [got isEqualToString:want];
    if (!ok) failed = 1;
    printf("%s %s\n", ok ? "ok" : "FAILED", what.UTF8String);
    if (!ok) printf("  got: %s\n", got.debugDescription.UTF8String);
}

static void names(NSString *what, NSString *t, NSString *want, NSString *wantBad) {
    NSMutableArray *bad = [NSMutableArray array];
    check(what, [RLServerNames(t, bad) componentsJoinedByString:@","], want);
    check([what stringByAppendingString:@", refused"], [bad componentsJoinedByString:@","], wantBad);
}

static void turn(double s) {
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:s]];
}

static id find(NSView *v, Class c, NSString *title) {
    if ([v isKindOfClass:c] && (!title || [[(NSButton *)v title] isEqualToString:title])) return v;
    for (NSView *w in v.subviews) {
        id r = find(w, c, title);
        if (r) return r;
    }
    return nil;
}

static NSButton *row(void) {  // the button of the setting
    for (NSUInteger k = 0; k < S.rows.count; k++)
        if ([S.rows[k].item[@"name"] isEqualToString:N])
            return find([S tableView:S.table viewForTableColumn:nil row:k], [NSButton class], nil);
    return nil;
}

static void picture(NSWindow *w, NSString *f) {
    NSView *v = w.contentView;
    NSBitmapImageRep *r = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:r];
    [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:f atomically:YES];
}

static NSWindow *sheet(void) {
    if (!S.win.attachedSheet) {
        [S namesClicked:row()];
        turn(.3);
    }
    return S.win.attachedSheet;
}

static void enter(NSString *text, NSString *button) {
    NSWindow *w = sheet();
    if (text) [(NSTextView *)find(w.contentView, [NSTextView class], nil) setString:text];
    [(NSButton *)find(w.contentView, [NSButton class], button) performClick:nil];
    turn(.5);
}

int main(int c, char **v) {
    @autoreleasepool {
        NSString *json = @(v[1]);
        names(@"hosts lines",
            @"##\n# Host Database\n127.0.0.1\tlocalhost\n255.255.255.255 broadcasthost\r\n::1 localhost\n"
             "fe80::1%lo0 localhost\n127.0.0.1   A.example.com  b.example.com # old\n0.0.0.0 a.example.com\n",
            @"a.example.com,b.example.com", @"");
        names(@"bare names", @"one.example.com\n two.example.com., three-3_x.example.com;host",
            @"one.example.com,two.example.com,three-3_x.example.com,host", @"");
        names(@"others", @"http://example.com/ *.example.com ok.example.com a..b", @"ok.example.com",
            @"http://example.com/,*.example.com,a..b");
        names(@"nothing", @" \n", @"", @"");

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        S = [RLSettingsController shared];
        [S build];
        S.catalog = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:json] options:0
                                                      error:nil][@"categories"];
        NSMutableSet *k = [NSMutableSet set];
        for (NSDictionary *g in S.catalog)
            for (NSDictionary *i in g[@"items"]) [k addObject:i[@"name"]];
        S.known = k;
        [S.win setFrameOrigin:NSMakePoint(-20000, -20000)];
        S.apps = @[ @{@"key" : @"com.example.old", @"title" : @"Old App"} ];
        S.search.stringValue = @"block";
        [S.win orderBack:nil];
        [S fillScope];
        [S load];
        check(@"nothing set", row().title, @"None…");
        enter(@"127.0.0.1   a.example.com\n127.0.0.1   b.example.com", @"Save");
        check(@"all apps: saved", RLSettingsGet(nil, N), @"a.example.com,b.example.com");
        check(@"all apps: button", row().title, @"2 names…");
        if (c > 2) {
            [S.table reloadData];
            turn(.2);
            picture(S.win, @(v[2]));
            picture(sheet(), [@(v[2]) stringByAppendingString:@".sheet.png"]);
            enter(nil, @"Cancel");
        }
        enter(@"x.example.com", @"Cancel");
        check(@"cancel", RLSettingsGet(nil, N), @"a.example.com,b.example.com");
        enter(@"c.example.com\nhttp://no", @"Save");
        check(@"not a name: asks again", [find(S.win.attachedSheet.contentView, [NSTextView class], nil) string],
            @"c.example.com\nhttp://no");
        check(@"not a name: nothing saved", RLSettingsGet(nil, N), @"a.example.com,b.example.com");
        enter(@"c.example.com", @"Save");
        check(@"corrected", RLSettingsGet(nil, N), @"c.example.com");
        {  // Return in the text is a new line, not Save
            NSWindow *w = sheet();
            NSTextView *t = find(w.contentView, [NSTextView class], nil);
            [w makeFirstResponder:t];
            t.selectedRange = NSMakeRange(t.string.length, 0);
            for (NSNumber *y in @[ @(NSEventTypeKeyDown), @(NSEventTypeKeyUp) ])
                [NSApp sendEvent:[NSEvent keyEventWithType:y.unsignedIntegerValue
                                                        location:NSZeroPoint
                                                   modifierFlags:0
                                                       timestamp:0
                                                    windowNumber:w.windowNumber
                                                         context:nil
                                                      characters:@"\r"
                                     charactersIgnoringModifiers:@"\r"
                                                       isARepeat:NO
                                                         keyCode:36]];
            turn(.3);
            check(@"Return", S.win.attachedSheet ? t.string : @"(closed)", @"c.example.com\n");
            enter(nil, @"Cancel");
        }
        S.key = @"com.example.old";
        S.title = @"Old App";
        [S load];
        check(@"one app: as all", row().title, @"As All Apps (1 name)…");
        enter(@"", @"Save");
        check(@"one app: none of its own", RLSettingsGet(S.key, N), @"-");
        check(@"one app: button", row().title, @"None…");
        enter(@"d.example.com", @"Save");
        check(@"one app: its own", RLSettingsGet(S.key, N), @"d.example.com");
        check(@"all apps: untouched", RLSettingsGet(nil, N), @"c.example.com");
        enter(nil, @"Use All Apps List");
        check(@"one app: as all again", RLSettingsGet(S.key, N), nil);
        S.key = nil;
        [S load];
        enter(@"", @"Save");
        check(@"all apps: emptied", RLSettingsGet(nil, N), nil);
    }
    return failed;
}
