/* PowerPC test app for the menus (Cocoa): a delegate's menu made when opened, validation, alternates, pictures, styled
   titles, a view in an item (10.5 and later), a line that counts while open, a pop-up button, a context menu. Log:
   $MENULOG */
#import <Cocoa/Cocoa.h>

static void tl(NSString *f, ...) {
    const char *p = getenv("MENULOG");
    FILE *o = fopen(p ? p : "/tmp/menutest.log", "a");
    va_list a;
    va_start(a, f);
    NSString *s = [[[NSString alloc] initWithFormat:f arguments:a] autorelease];
    va_end(a);
    if (o) {
        fprintf(o, "%s\n", [s UTF8String]);
        fclose(o);
    }
}

@interface T : NSObject {
    NSMenuItem *count;
    int n, opened;
    NSPopUpButton *pop;
}
@end
@implementation T

- (void)pick:(NSMenuItem *)i {
    tl(@"action %@", [i title]);
}

- (void)popped:(NSPopUpButton *)b {
    tl(@"pop-up %@", [b titleOfSelectedItem]);
}

- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if ([[i title] isEqual:@"Every other time"]) return opened & 1;
    return YES;
}

- (void)menuNeedsUpdate:(NSMenu *)m {
    int k;
    opened++;
    while ([m numberOfItems]) [m removeItemAtIndex:0];
    for (k = 0; k < 3; k++)
        [[m addItemWithTitle:[NSString stringWithFormat:@"Opening %d, line %d", opened, k + 1]
                      action:@selector(pick:)
               keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Every other time" action:@selector(pick:) keyEquivalent:@""] setTarget:self];
    tl(@"needs update %d", opened);
}

- (void)tick:(NSTimer *)t {
    [count setTitle:[NSString stringWithFormat:@"Count %d", ++n]];
}

- (void)slid:(NSSlider *)s {
    tl(@"slider %.0f", [s floatValue]);
}

- (NSMenu *)add:(NSString *)t to:(NSMenu *)mm {
    NSMenuItem *i = [mm addItemWithTitle:t action:0 keyEquivalent:@""];
    NSMenu *m = [[[NSMenu alloc] initWithTitle:t] autorelease];
    [i setSubmenu:m];
    return m;
}

- (void)applicationDidFinishLaunching:(NSNotification *)x {
    NSMenu *mm = [[NSMenu alloc] initWithTitle:@"Main"], *m;
    NSMenuItem *i;
    NSWindow *w;
    int k;
    m = [self add:@"Cocoa" to:mm];
    [m addItemWithTitle:@"About Cocoa Menus" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [m addItem:[NSMenuItem separatorItem]];
    [m addItemWithTitle:@"Hide" action:@selector(hide:) keyEquivalent:@"h"];
    [m addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    m = [self add:@"Items" to:mm];
    i = [m addItemWithTitle:@"Plain" action:@selector(pick:) keyEquivalent:@"1"];
    [i setTarget:self];
    i = [m addItemWithTitle:@"Close" action:@selector(pick:) keyEquivalent:@"w"];
    [i setTarget:self];
    i = [m addItemWithTitle:@"Close All" action:@selector(pick:) keyEquivalent:@"w"];
    [i setTarget:self];
    [i setKeyEquivalentModifierMask:NSCommandKeyMask | NSAlternateKeyMask];
    [i setAlternate:YES];
    i = [m addItemWithTitle:@"On" action:@selector(pick:) keyEquivalent:@""];
    [i setTarget:self];
    [i setState:NSOnState];
    i = [m addItemWithTitle:@"Mixed" action:@selector(pick:) keyEquivalent:@""];
    [i setTarget:self];
    [i setState:NSMixedState];
    i = [m addItemWithTitle:@"Picture" action:@selector(pick:) keyEquivalent:@""];
    [i setTarget:self];
    {
        NSImage *im = [[[NSImage imageNamed:@"NSApplicationIcon"] copy] autorelease];
        [im setSize:NSMakeSize(16, 16)];
        [i setImage:im];
    }
    i = [m addItemWithTitle:@"Styled" action:@selector(pick:) keyEquivalent:@""];
    [i setTarget:self];
    [i setAttributedTitle:[[[NSAttributedString alloc]
                              initWithString:@"Styled in Times, red"
                                  attributes:[NSDictionary dictionaryWithObjectsAndKeys:[NSFont fontWithName:@"Times"
                                                                                                        size:20],
                                                 NSFontAttributeName, [NSColor redColor],
                                                 NSForegroundColorAttributeName, nil]] autorelease]];
    i = [m addItemWithTitle:@"Down arrow key"
                     action:@selector(pick:)
              keyEquivalent:[NSString stringWithFormat:@"%C", (unichar)NSDownArrowFunctionKey]];
    [i setTarget:self];
    i = [m addItemWithTitle:@"Shift Command A" action:@selector(pick:) keyEquivalent:@"A"];
    [i setTarget:self];
    {
        NSMenu *s = [self add:@"More" to:m];
        i = [s addItemWithTitle:@"Deep" action:@selector(pick:) keyEquivalent:@""];
        [i setTarget:self];
    }
    m = [self add:@"Delegate" to:mm];
    [m setDelegate:(id)self];
    m = [self add:@"Live" to:mm];
    count = [m addItemWithTitle:@"Count 0" action:@selector(pick:) keyEquivalent:@""];
    [count setTarget:self];
    m = [self add:@"View" to:mm];
    i = [m addItemWithTitle:@"Slider" action:0 keyEquivalent:@""];
    {
        NSSlider *s = [[[NSSlider alloc] initWithFrame:NSMakeRect(20, 2, 160, 22)] autorelease];
        NSView *v = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 200, 26)] autorelease];
        [s setMaxValue:100];
        [s setTarget:self];
        [s setAction:@selector(slid:)];
        [v addSubview:s];
        if ([i respondsToSelector:@selector(setView:)]) [i setView:v];
    }
    i = [m addItemWithTitle:@"Under the slider" action:@selector(pick:) keyEquivalent:@""];
    [i setTarget:self];
    m = [self add:@"Edit" to:mm];
    [m addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [m addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [m addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [NSApp setMainMenu:mm];
    w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 300, 420, 200)
                                    styleMask:NSTitledWindowMask | NSClosableWindowMask
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    [w setTitle:@"Cocoa Menus"];
    pop = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(20, 140, 180, 26) pullsDown:NO];
    for (k = 1; k < 8; k++) [pop addItemWithTitle:[NSString stringWithFormat:@"Choice %d", k]];
    [pop selectItemAtIndex:3];
    [pop setTarget:self];
    [pop setAction:@selector(popped:)];
    [[w contentView] addSubview:pop];
    m = [[NSMenu alloc] initWithTitle:@"c"];
    [[m addItemWithTitle:@"Context A" action:@selector(pick:) keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Context B" action:@selector(pick:) keyEquivalent:@""] setTarget:self];
    [[w contentView] setMenu:m];
    [w makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [[NSRunLoop currentRunLoop] addTimer:[NSTimer timerWithTimeInterval:0.5
                                                                 target:self
                                                               selector:@selector(tick:)
                                                               userInfo:nil
                                                                repeats:YES]
                                 forMode:NSRunLoopCommonModes];
    tl(@"ready cocoa");
}

@end

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    [NSApp setDelegate:(id)[T new]];
    [NSApp run];
    [p release];
    return 0;
}
