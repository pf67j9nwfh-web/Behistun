/* nsq: Foundation and AppKit objects with fixed inputs - string formatting, sorting with descriptors and
   selectors, predicates, key-value coding and observing, keyed archiving, NSScanner, NSDecimalNumber,
   NSAttributedString to RTF and back, NSData base-16. gcc -arch ppc -o nsq nsq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
@interface Obs : NSObject {
  @public
    int hits;
}
@end
@implementation Obs

- (void)observeValueForKeyPath:(NSString *)k ofObject:(id)o change:(NSDictionary *)c context:(void *)x {
    hits++;
    printf("kvo %s %s -> %s\n", [k UTF8String], [[[c objectForKey:NSKeyValueChangeOldKey] description] UTF8String],
        [[[c objectForKey:NSKeyValueChangeNewKey] description] UTF8String]);
}

@end
@interface Item : NSObject {
    NSString *name;
    int qty;
}
@property(copy) NSString *name;
@property int qty;
@end
@implementation Item
@synthesize name, qty;
@end

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    printf("%s\n", [[NSString stringWithFormat:@"%d|%5.2f|%@|%08x|%-6s|%lld|%e", 42, 3.14159, @"obj", 48879, "ab",
                       -1234567890123LL, 6.02e23] UTF8String]);
    NSArray *a = [NSArray arrayWithObjects:@"pear", @"Apple", @"banana", @"apple", @"Éclair", @"zebra", nil];
    printf("sorted %s\n",
        [[[a sortedArrayUsingSelector:@selector(caseInsensitiveCompare:)] componentsJoinedByString:@","] UTF8String]);
    printf("localized %s\n", [[[a sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)]
                                 componentsJoinedByString:@","] UTF8String]);
    NSMutableArray *items = [NSMutableArray array];
    int i;
    const char *nm[] = {"bolt", "nut", "gear", "axle"};
    int q[] = {5, 12, 5, 1};
    for (i = 0; i < 4; i++) {
        Item *it = [[Item new] autorelease];
        it.name = [NSString stringWithUTF8String:nm[i]];
        it.qty = q[i];
        [items addObject:it];
    }
    NSArray *sd = [NSArray arrayWithObjects:[NSSortDescriptor sortDescriptorWithKey:@"qty" ascending:NO],
        [NSSortDescriptor sortDescriptorWithKey:@"name" ascending:YES], nil];
    printf("by qty,name %s\n",
        [[[[items sortedArrayUsingDescriptors:sd] valueForKey:@"name"] componentsJoinedByString:@","] UTF8String]);
    printf("predicate %s\n",
        [[[[items filteredArrayUsingPredicate:
                [NSPredicate predicateWithFormat:@"qty >= 5 AND name BEGINSWITH[c] 'G' OR name CONTAINS 'ut'"]]
            valueForKey:@"name"] componentsJoinedByString:@","] UTF8String]);
    printf("kvc sum %s avg %s max %s\n", [[[items valueForKeyPath:@"@sum.qty"] description] UTF8String],
        [[[items valueForKeyPath:@"@avg.qty"] description] UTF8String],
        [[[items valueForKeyPath:@"@max.name"] description] UTF8String]);
    Obs *o = [[Obs new] autorelease];
    Item *it = [items objectAtIndex:0];
    [it addObserver:o forKeyPath:@"qty" options:NSKeyValueObservingOptionOld | NSKeyValueObservingOptionNew context:0];
    it.qty = 99;
    [it setValue:[NSNumber numberWithInt:7] forKey:@"qty"];
    [it removeObserver:o forKeyPath:@"qty"];
    it.qty = 1;
    printf("kvo hits %d\n", o->hits);
    NSDictionary *d = [NSDictionary dictionaryWithObjectsAndKeys:@"v", @"k", [NSNumber numberWithDouble:2.5], @"n",
        [NSArray arrayWithObjects:@"x", [NSDate dateWithTimeIntervalSinceReferenceDate:0], nil], @"l", nil];
    NSData *ar = [NSKeyedArchiver archivedDataWithRootObject:d];
    printf("archive round trip %s\n", [[NSKeyedUnarchiver unarchiveObjectWithData:ar] isEqual:d] ? "equal" : "differs");
    NSScanner *sc = [NSScanner scannerWithString:@"  x=12, y=-3.75; name: hello world"];
    int x;
    double y;
    NSString *w = nil;
    [sc scanString:@"x=" intoString:nil];
    [sc scanInt:&x];
    [sc scanString:@", y=" intoString:nil];
    [sc scanDouble:&y];
    [sc scanUpToString:@":" intoString:nil];
    [sc scanString:@":" intoString:nil];
    [sc scanUpToString:@"\n" intoString:&w];
    printf("scanner %d %g '%s'\n", x, y, [w UTF8String]);
    NSDecimalNumber *dn = [[NSDecimalNumber decimalNumberWithString:@"0.1"]
        decimalNumberByAdding:[NSDecimalNumber decimalNumberWithString:@"0.2"]];
    printf("decimal %s, divided %s\n", [[dn stringValue] UTF8String],
        [[[NSDecimalNumber decimalNumberWithString:@"1"]
             decimalNumberByDividingBy:[NSDecimalNumber decimalNumberWithString:@"3"]] stringValue]
            .UTF8String);
    NSMutableAttributedString *as =
        [[[NSMutableAttributedString alloc] initWithString:@"Bold and italic text"] autorelease];
    [as addAttribute:NSFontAttributeName value:[NSFont boldSystemFontOfSize:14] range:NSMakeRange(0, 4)];
    [as addAttribute:NSForegroundColorAttributeName value:[NSColor redColor] range:NSMakeRange(9, 6)];
    NSData *rtf = [as RTFFromRange:NSMakeRange(0, [as length]) documentAttributes:[NSDictionary dictionary]];
    NSAttributedString *back = [[[NSAttributedString alloc] initWithRTF:rtf documentAttributes:NULL] autorelease];
    NSFont *f0 = [back attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
    printf("rtf %s, text %s, bold %s, red %s\n", rtf ? "made" : "none",
        [[back string] isEqual:[as string]] ? "same" : "differs",
        ([[NSFontManager sharedFontManager] traitsOfFont:f0] & NSBoldFontMask) ? "yes" : "no",
        [[back attribute:NSForegroundColorAttributeName atIndex:10 effectiveRange:NULL] isEqual:[NSColor redColor]] ||
                [[[back attribute:NSForegroundColorAttributeName atIndex:10
                    effectiveRange:NULL] colorUsingColorSpaceName:NSCalibratedRGBColorSpace] redComponent] > 0.9
            ? "yes"
            : "no");
    printf("data %s\n", [[[@"héllo" dataUsingEncoding:NSUTF8StringEncoding] description] UTF8String]);
    [pool release];
    return 0;
}
