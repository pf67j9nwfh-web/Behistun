/* ctlq: standard controls drawn into bitmaps (cacheDisplayInRect:toBitmapImageRep:) - push button, check box,
   radio, slider, progress bar, text field, popup, segmented control, a table header - with a hash of each picture
   and its count of dark, light and colored pixels. gcc -arch ppc -O1 -o ctlq ctlq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>

static void shot(const char *name, NSView *v) {
    NSRect r = [v bounds];
    NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:r];
    unsigned char *p;
    NSInteger x, y, bpr;
    unsigned long hsh = 5381, dark = 0, light = 0, col = 0;
    [v cacheDisplayInRect:r toBitmapImageRep:b];
    p = [b bitmapData];
    bpr = [b bytesPerRow];
    for (y = 0; y < [b pixelsHigh]; y++)
        for (x = 0; x < [b pixelsWide]; x++) {
            unsigned char *q = p + y * bpr + x * ([b bitsPerPixel] / 8);
            int r0 = q[0], g = q[1], bl = q[2], i;
            for (i = 0; i < 3; i++) hsh = hsh * 33 + q[i];
            if (r0 + g + bl < 200)
                dark++;
            else if (r0 + g + bl > 600)
                light++;
            if (abs(r0 - g) > 30 || abs(g - bl) > 30) col++;
        }
    if (getenv("CTLQ_PNG")) {
        char fn[256];
        snprintf(fn, sizeof fn, "%s/%s.png", getenv("CTLQ_PNG"), name);
        [[b representationUsingType:NSPNGFileType properties:nil] writeToFile:[NSString stringWithUTF8String:fn]
                                                                   atomically:YES];
    }
    printf("%-12s %3ldx%-3ld %08lx dark %4lu light %5lu colored %4lu\n", name, (long)[b pixelsWide],
        (long)[b pixelsHigh], hsh & 0xffffffff, dark, light, col);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSWindow *w;
    NSView *cv;
    [NSApplication sharedApplication];
    w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 400, 400)
                                    styleMask:NSBorderlessWindowMask
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    cv = [w contentView];
    {
        NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(10, 10, 100, 32)] autorelease];
        [b setBezelStyle:NSRoundedBezelStyle];
        [b setTitle:@"Push"];
        [cv addSubview:b];
        shot("push button", b);
    }
    {
        NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(10, 50, 100, 18)] autorelease];
        [b setButtonType:NSSwitchButton];
        [b setTitle:@"Check"];
        [b setState:NSOnState];
        [cv addSubview:b];
        shot("check box", b);
    }
    {
        NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(10, 70, 100, 18)] autorelease];
        [b setButtonType:NSRadioButton];
        [b setTitle:@"Radio"];
        [cv addSubview:b];
        shot("radio", b);
    }
    {
        NSSlider *s = [[[NSSlider alloc] initWithFrame:NSMakeRect(10, 100, 150, 21)] autorelease];
        [s setDoubleValue:0.3];
        [cv addSubview:s];
        shot("slider", s);
    }
    {
        NSProgressIndicator *p = [[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(10, 130, 150, 20)] autorelease];
        [p setIndeterminate:NO];
        [p setDoubleValue:60];
        [cv addSubview:p];
        shot("progress", p);
    }
    {
        NSTextField *t = [[[NSTextField alloc] initWithFrame:NSMakeRect(10, 160, 150, 22)] autorelease];
        [t setStringValue:@"Text 123"];
        [cv addSubview:t];
        shot("text field", t);
    }
    {
        NSPopUpButton *p = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(10, 190, 150, 26)
                                                       pullsDown:NO] autorelease];
        [p addItemsWithTitles:[NSArray arrayWithObjects:@"First", @"Second", nil]];
        [cv addSubview:p];
        shot("popup", p);
    }
    {
        NSSegmentedControl *s = [[[NSSegmentedControl alloc] initWithFrame:NSMakeRect(10, 220, 150, 24)] autorelease];
        [s setSegmentCount:3];
        [s setLabel:@"A" forSegment:0];
        [s setLabel:@"B" forSegment:1];
        [s setLabel:@"C" forSegment:2];
        [s setSelectedSegment:1];
        [cv addSubview:s];
        shot("segmented", s);
    }
    {
        NSTableHeaderView *h = [[[NSTableHeaderView alloc] initWithFrame:NSMakeRect(0, 0, 200, 17)] autorelease];
        NSTableView *t = [[[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)] autorelease];
        NSTableColumn *c = [[[NSTableColumn alloc] initWithIdentifier:@"n"] autorelease];
        [[c headerCell] setStringValue:@"Name"];
        [c setWidth:120];
        [t addTableColumn:c];
        [t setHeaderView:h];
        [h setTableView:t];
        [cv addSubview:h];
        shot("table header", h);
    }
    {
        NSBox *b = [[[NSBox alloc] initWithFrame:NSMakeRect(200, 10, 150, 80)] autorelease];
        [b setTitle:@"Box"];
        [cv addSubview:b];
        shot("box", b);
    }
    printf("done\n");
    [pool release];
    return 0;
}
