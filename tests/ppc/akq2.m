// akq2: AppKit classes without showing anything (an offscreen window at most): controllers and bindings
// (NSArrayController sort/filter/selection, NSTreeController, a text field bound to the selection),
// NSTableView / NSOutlineView with a data source, controls' value handling (NSSlider, NSStepper, NSDatePicker,
// NSLevelIndicator, NSTokenField, NSPathControl, NSMatrix, NSTabView), NSToolbar, NSAlert set-up, NSAnimation
// run blocking, a CALayer tree rendered into a bitmap. Facts only.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

@interface DS : NSObject {
    NSArray *rows;
    NSDictionary *tree;
}
@end
@implementation DS

- (id)init {
    if ((self = [super init])) {
        rows = [[NSArray alloc] initWithObjects:@"a", @"b", @"c", @"d", nil];
        tree = [[NSDictionary alloc] initWithObjectsAndKeys:[NSArray arrayWithObjects:@"x", @"y", nil], @"root1",
            [NSArray arrayWithObject:@"z"], @"root2", nil];
    }
    return self;
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)t {
    return [rows count];
}

- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)c row:(NSInteger)r {
    return [rows objectAtIndex:r];
}

- (NSInteger)outlineView:(NSOutlineView *)o numberOfChildrenOfItem:(id)item {
    return item ? [[tree objectForKey:item] count] : [tree count];
}

- (id)outlineView:(NSOutlineView *)o child:(NSInteger)i ofItem:(id)item {
    return item ? [[tree objectForKey:item] objectAtIndex:i]
                : [[[tree allKeys] sortedArrayUsingSelector:@selector(compare:)] objectAtIndex:i];
}

- (BOOL)outlineView:(NSOutlineView *)o isItemExpandable:(id)item {
    return [tree objectForKey:item] != nil;
}

- (id)outlineView:(NSOutlineView *)o objectValueForTableColumn:(NSTableColumn *)c byItem:(id)item {
    return item;
}

@end
@interface AD : NSObject <NSAnimationDelegate> {
  @public
    int marks;
}
@end
@implementation AD

- (void)animation:(NSAnimation *)a didReachProgressMark:(NSAnimationProgress)p {
    marks++;
}

@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSMutableArray *people = [NSMutableArray array];
    NSArray *names = [NSArray arrayWithObjects:@"Cy", @"Ann", @"Bea", @"Dan", nil];
    int i;
    for (i = 0; i < 4; i++)
        [people addObject:[NSMutableDictionary dictionaryWithObjectsAndKeys:[names objectAtIndex:i], @"name",
                              [NSNumber numberWithInt:20 + i * 5], @"age", nil]];
    NSArrayController *ac = [[NSArrayController alloc] initWithContent:people];
    [ac setSortDescriptors:[NSArray arrayWithObject:[[[NSSortDescriptor alloc] initWithKey:@"name"
                                                                                 ascending:YES] autorelease]]];
    [ac rearrangeObjects];
    printf("arranged %s\n", [[[[ac arrangedObjects] valueForKey:@"name"] componentsJoinedByString:@","] UTF8String]);
    [ac setFilterPredicate:[NSPredicate predicateWithFormat:@"age > 24"]];
    printf("filtered %s\n", [[[[ac arrangedObjects] valueForKey:@"name"] componentsJoinedByString:@","] UTF8String]);
    [ac setSelectionIndex:1];
    NSTextField *tf = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 22)];
    [tf bind:@"value" toObject:ac withKeyPath:@"selection.name" options:nil];
    printf("bound field '%s'\n", [[tf stringValue] UTF8String]);
    [ac setSelectionIndex:0];
    printf("after selection '%s' selected %lu\n", [[tf stringValue] UTF8String], (unsigned long)[ac selectionIndex]);
    [[ac selection] setValue:@"Bob" forKey:@"name"];
    printf("edited through selection: model has Bob %d\n", [[people valueForKey:@"name"] containsObject:@"Bob"]);
    [ac addObject:[NSMutableDictionary
                      dictionaryWithObjectsAndKeys:@"Eve", @"name", [NSNumber numberWithInt:99], @"age", nil]];
    printf("after add count %lu arranged %lu\n", (unsigned long)[people count],
        (unsigned long)[[ac arrangedObjects] count]);
    NSTreeController *tc = [[NSTreeController alloc] init];
    [tc setChildrenKeyPath:@"kids"];
    [tc setContent:[NSArray arrayWithObject:[NSDictionary dictionaryWithObjectsAndKeys:@"top", @"t",
                                                [NSArray arrayWithObjects:[NSDictionary dictionaryWithObject:@"k1"
                                                                                                      forKey:@"t"],
                                                    nil],
                                                @"kids", nil]]];
    NSTreeNode *tn = [[[tc arrangedObjects] childNodes] objectAtIndex:0];
    printf("tree top children %lu leaf %d\n", (unsigned long)[[tn childNodes] count],
        [[[tn childNodes] objectAtIndex:0] isLeaf]);

    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 400, 300)
                                              styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered
                                                  defer:YES];
    DS *ds = [DS new];
    NSTableView *tv = [[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:@"c"];
    [col setWidth:150];
    [tv addTableColumn:col];
    [tv setDataSource:ds];
    [[w contentView] addSubview:tv];
    [tv reloadData];
    NSRect r2 = [tv rectOfRow:2];
    printf("table rows %ld row 2 y %.0f h %.0f value '%s'\n", (long)[tv numberOfRows], r2.origin.y, r2.size.height,
        [[ds tableView:tv objectValueForTableColumn:col row:2] UTF8String]);
    [tv selectRowIndexes:[NSIndexSet indexSetWithIndex:3] byExtendingSelection:NO];
    printf("table selected %ld\n", (long)[tv selectedRow]);
    NSOutlineView *ov = [[NSOutlineView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    NSTableColumn *oc = [[NSTableColumn alloc] initWithIdentifier:@"o"];
    [ov addTableColumn:oc];
    [ov setOutlineTableColumn:oc];
    [ov setDataSource:(id)ds];
    [[w contentView] addSubview:ov];
    [ov reloadData];
    printf("outline rows %ld", (long)[ov numberOfRows]);
    [ov expandItem:[ov itemAtRow:0]];
    printf(" after expand %ld level of row 1 %ld\n", (long)[ov numberOfRows], (long)[ov levelForRow:1]);

    NSSlider *sl = [[NSSlider alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)];
    [sl setMinValue:0];
    [sl setMaxValue:10];
    [sl setDoubleValue:42];
    [sl setNumberOfTickMarks:5];
    [sl setAllowsTickMarkValuesOnly:YES];
    printf("slider clamped %.1f tick for 3.4 %.1f\n", [sl doubleValue], [sl closestTickMarkValueToValue:3.4]);
    NSStepper *st = [[NSStepper alloc] init];
    [st setMinValue:0];
    [st setMaxValue:5];
    [st setIncrement:2];
    [st setValueWraps:YES];
    [st setDoubleValue:4];
    printf("stepper %.0f wraps %d\n", [st doubleValue], [st valueWraps]);
    NSDatePicker *dp = [[NSDatePicker alloc] init];
    NSDate *dd = [NSDate dateWithTimeIntervalSinceReferenceDate:1e8];
    [dp setMinDate:[NSDate dateWithTimeIntervalSinceReferenceDate:2e8]];
    [dp setDateValue:dd];
    printf("date picker value before min kept %d\n", [[dp dateValue] isEqualToDate:dd]);
    NSLevelIndicator *li = [[NSLevelIndicator alloc] init];
    [li setMaxValue:5];
    [li setWarningValue:3];
    [li setCriticalValue:4];
    [li setDoubleValue:7];
    printf("level %.1f max %.1f\n", [li doubleValue], [li maxValue]);
    NSTokenField *tok = [[NSTokenField alloc] init];
    [tok setStringValue:@"one, two,three"];
    id tv2 = [tok objectValue];
    printf("token field %s count %lu\n", [NSStringFromClass([tv2 class]) UTF8String],
        (unsigned long)([tv2 respondsToSelector:@selector(count)] ? [tv2 count] : 0));
    NSPathControl *pc = [[NSPathControl alloc] init];
    [pc setURL:[NSURL fileURLWithPath:@"/System/Library/Frameworks"]];
    printf("path control cells %lu last '%s'\n", (unsigned long)[[pc pathComponentCells] count],
        [[[[pc pathComponentCells] lastObject] title] UTF8String]);
    NSButtonCell *proto = [[NSButtonCell alloc] init];
    [proto setButtonType:NSRadioButton];
    NSMatrix *mx = [[NSMatrix alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)
                                              mode:NSRadioModeMatrix
                                         prototype:proto
                                      numberOfRows:3
                                   numberOfColumns:2];
    [mx selectCellAtRow:2 column:1];
    printf("matrix cells %lu selected row %ld col %ld\n", (unsigned long)[[mx cells] count], (long)[mx selectedRow],
        (long)[mx selectedColumn]);
    NSTabView *tab = [[NSTabView alloc] init];
    for (i = 0; i < 3; i++) {
        NSTabViewItem *it = [[[NSTabViewItem alloc] initWithIdentifier:[NSNumber numberWithInt:i]] autorelease];
        [it setLabel:[NSString stringWithFormat:@"T%d", i]];
        [tab addTabViewItem:it];
    }
    [tab selectTabViewItemAtIndex:2];
    printf("tabs %ld selected %s\n", (long)[tab numberOfTabViewItems], [[[tab selectedTabViewItem] label] UTF8String]);
    NSToolbar *tb = [[NSToolbar alloc] initWithIdentifier:@"akq"];
    printf("toolbar items %lu visible %d display mode %lu\n", (unsigned long)[[tb items] count], [tb isVisible],
        (unsigned long)[tb displayMode]);
    NSAlert *al = [NSAlert alertWithMessageText:@"Title"
                                  defaultButton:@"OK"
                                alternateButton:@"Cancel"
                                    otherButton:nil
                      informativeTextWithFormat:@"info %d", 5];
    printf("alert buttons %lu message '%s' info '%s' style %lu\n", (unsigned long)[[al buttons] count],
        [[al messageText] UTF8String], [[al informativeText] UTF8String], (unsigned long)[al alertStyle]);

    AD *ad = [AD new];
    NSAnimation *an = [[NSAnimation alloc] initWithDuration:0.3 animationCurve:NSAnimationEaseInOut];
    [an setAnimationBlockingMode:NSAnimationBlocking];
    [an setDelegate:ad];
    [an addProgressMark:0.25];
    [an addProgressMark:0.5];
    [an addProgressMark:0.75];
    [an startAnimation];
    printf("animation marks %d progress %.1f animating %d\n", ad->marks, [an currentProgress], [an isAnimating]);

    CALayer *root = [CALayer layer];
    root.frame = CGRectMake(0, 0, 40, 40);
    CGColorRef red = CGColorCreateGenericRGB(1, 0, 0, 1), blue = CGColorCreateGenericRGB(0, 0, 1, 1);
    root.backgroundColor = red;
    CALayer *sub = [CALayer layer];
    sub.frame = CGRectMake(20, 20, 20, 20);
    sub.backgroundColor = blue;
    [root addSublayer:sub];
    unsigned char px[40 * 40 * 4];
    memset(px, 0, sizeof px);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB);
    CGContextRef ctx = CGBitmapContextCreate(px, 40, 40, 8, 160, cs, kCGImageAlphaPremultipliedLast);
    [root renderInContext:ctx];
    /* (row 35 from the top: y 4 - red; row 5: y 34 - blue) */
    unsigned char *p1 = px + (35 * 40 + 5) * 4, *p2 = px + (5 * 40 + 35) * 4;
    printf("layer render bottom-left %d %d %d top-right %d %d %d\n", p1[0], p1[1], p1[2], p2[0], p2[1], p2[2]);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CGColorRelease(red);
    CGColorRelease(blue);
    [pool release];
    return 0;
}
