// combo: one window for tests/combinations.sh. Says on stdout what it is and what reaches it; NAME X Y [URL] are its
// arguments.
//   Drawn all in one color with a white square. Dragging from it drags the text "drag from NAME"; Command-C copies
//   "copy from NAME".
#import <Cocoa/Cocoa.h>
#include <stdio.h>
static NSString *me;

static void say(NSString *f, ...) {
    va_list a;
    va_start(a, f);
    NSString *s = [[NSString alloc] initWithFormat:f arguments:a];
    va_end(a);
    printf("%s\n", [s UTF8String]);
    fflush(stdout);
    [s release];
}

@interface V : NSView
@end
@implementation V

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)e {
    return YES;
}

- (void)drawRect:(NSRect)r {
    [[NSColor colorWithDeviceRed:0 green:0.5 blue:0.25 alpha:1] set];
    NSRectFill([self bounds]);
    [[NSColor whiteColor] set];
    NSRectFill(NSMakeRect(10, 10, 40, 40));
}

- (void)mouseDown:(NSEvent *)e {
}  // (a click only brings the window to the front)

- (void)mouseDragged:(NSEvent *)e {
    NSPasteboard *p = [NSPasteboard pasteboardWithName:NSDragPboard];
    NSImage *i = [[[NSImage alloc] initWithSize:NSMakeSize(40, 20)] autorelease];
    [i lockFocus];
    [[NSColor redColor] set];
    NSRectFill(NSMakeRect(0, 0, 40, 20));
    [i unlockFocus];
    [p declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [p setString:[@"drag from " stringByAppendingString:me] forType:NSStringPboardType];
    [self dragImage:i
                 at:[self convertPoint:[e locationInWindow] fromView:nil]
             offset:NSZeroSize
              event:e
         pasteboard:p
             source:self
          slideBack:NO];
}

- (NSUInteger)draggingSourceOperationMaskForLocal:(BOOL)l {
    return NSDragOperationCopy;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i {
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)i {
    NSPasteboard *p = [i draggingPasteboard];
    NSArray *f = [p propertyListForType:NSFilenamesPboardType];
    say(@"drop %@", f ? [[f objectAtIndex:0] lastPathComponent] : [p stringForType:NSStringPboardType]);
    return YES;
}

- (void)copy:(id)s {
    NSPasteboard *p = [NSPasteboard generalPasteboard];
    [p declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    say(@"copied %d", [p setString:[@"copy from " stringByAppendingString:me] forType:NSStringPboardType]);
}

- (void)paste:(id)s {
    say(@"paste %@", [[NSPasteboard generalPasteboard] stringForType:NSStringPboardType]);
}

@end
@interface D : NSObject {
  @public
    NSWindow *w;
    V *v;
    NSString *url;
}
@end
@implementation D

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    NSDictionary *s = [NSDictionary dictionaryWithContentsOfFile:@"/System/Library/CoreServices/SystemVersion.plist"];
    say(@"up %@ %d", [s objectForKey:@"ProductVersion"], (int)sizeof(long) * 8);
    NSString *pdf = [NSTemporaryDirectory() stringByAppendingPathComponent:[me stringByAppendingString:@".combo.pdf"]];
    NSMutableDictionary *d = [NSMutableDictionary
        dictionaryWithObjectsAndKeys:NSPrintSaveJob, NSPrintJobDisposition, pdf, NSPrintSavePath, nil];
    NSPrintOperation *o =
        [NSPrintOperation printOperationWithView:v printInfo:[[[NSPrintInfo alloc] initWithDictionary:d] autorelease]];
    [o setShowsPrintPanel:NO];
    [o setShowsProgressPanel:NO];
    BOOL ok = [o runOperation];
    NSData *p = [NSData dataWithContentsOfFile:pdf];
    say(@"print %d %@", ok, [p length] > 500 && !memcmp([p bytes], "%PDF", 4) ? @"pdf" : @"nothing");
    [[NSFileManager defaultManager] removeItemAtPath:pdf error:0];
    NSSound *b = [NSSound soundNamed:@"Tink"];
    [b setVolume:0.05];
    say(@"sound %d", [b play]);
    if (url)
        say(@"network %@", [NSString stringWithContentsOfURL:[NSURL URLWithString:url]
                                                    encoding:NSUTF8StringEncoding
                                                       error:0]);
    say(@"ready");
}

- (BOOL)application:(NSApplication *)a openFile:(NSString *)f {
    say(@"open %@", [f lastPathComponent]);
    return YES;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a {
    return YES;
}

- (void)applicationWillTerminate:(NSNotification *)n {
    say(@"quit");
}

@end

static void add(NSMenu *b, NSString *t, NSString *i, SEL s, NSString *k) {
    NSMenuItem *m = [b addItemWithTitle:t action:0 keyEquivalent:@""];
    NSMenu *u = [[NSMenu alloc] initWithTitle:t];
    [m setSubmenu:u];
    [u addItemWithTitle:i action:s keyEquivalent:k];
}

int main(int c, char **a) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    NSApplication *n = [NSApplication sharedApplication];
    D *d = [D new];
    ProcessSerialNumber s = {0, kCurrentProcess};
    TransformProcessType(&s, kProcessTransformToForegroundApplication);
    me = c > 1 ? [[NSString alloc] initWithUTF8String:a[1]] : @"combo";
    d->url = c > 4 ? [[NSString alloc] initWithUTF8String:a[4]] : nil;
    NSMenu *b = [[NSMenu alloc] initWithTitle:@""];
    add(b, @"combo", @"Quit", @selector(terminate:), @"q");
    add(b, @"Edit", @"Copy", @selector(copy:), @"c");
    [[[b itemAtIndex:1] submenu] addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [n setMainMenu:b];
    d->w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 240, 160)
                                       styleMask:15
                                         backing:NSBackingStoreBuffered
                                           defer:NO];
    [d->w setTitle:me];
    d->v = [[V alloc] initWithFrame:NSMakeRect(0, 0, 240, 160)];
    [d->w setContentView:d->v];
    [d->w makeFirstResponder:d->v];
    [d->v registerForDraggedTypes:[NSArray arrayWithObjects:NSStringPboardType, NSFilenamesPboardType, nil]];
    [d->w setFrameTopLeftPoint:NSMakePoint(c > 2 ? atoi(a[2]) : 300,
                                   NSMaxY([[NSScreen mainScreen] frame]) - (c > 3 ? atoi(a[3]) : 300))];
    [d->w makeKeyAndOrderFront:nil];
    [n setDelegate:(id)d];
    [n activateIgnoringOtherApps:YES];
    [n run];
    [p release];
    return 0;
}
