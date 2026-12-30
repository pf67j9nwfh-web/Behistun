/* tsysq: the Cocoa text system without a window - NSTextStorage / NSLayoutManager / NSTextContainer line
   layout in Lucida Grande, Helvetica, Times and Monaco (lines, used height, glyph counts, hit testing), an
   NSTextView edited through insertText: / replaceCharactersInRange:, word selection, paragraph styles (tabs,
   line spacing, alignment), a list and a table exported as HTML, truncation, and string sizes.
   Lengths are printed to 0.5 point. gcc -arch ppc -O1 -o tsysq tsysq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <math.h>

static double h2(double v) {
    return floor(v * 2 + 0.5) / 2;
}

static NSString *TXT = @"The quick brown fox jumps over the lazy dog. Pack my box with five dozen liquor jugs! "
                       @"Sphinx of black quartz, judge my vow. 1234567890 café naïve über.";

static void layout(NSString *font, CGFloat size, CGFloat width) {
    NSTextStorage *ts =
        [[NSTextStorage alloc] initWithString:TXT
                                   attributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:font size:size]
                                                                          forKey:NSFontAttributeName]];
    NSLayoutManager *lm = [[NSLayoutManager alloc] init];
    NSTextContainer *tc = [[NSTextContainer alloc] initWithContainerSize:NSMakeSize(width, 1e6)];
    [lm addTextContainer:tc];
    [ts addLayoutManager:lm];
    NSUInteger g = [lm numberOfGlyphs], idx = 0;
    int lines = 0;
    NSRange r;
    NSRect first = NSZeroRect;
    while (idx < g) {
        NSRect fr = [lm lineFragmentRectForGlyphAtIndex:idx effectiveRange:&r];
        if (!lines) first = fr;
        lines++;
        idx = NSMaxRange(r);
    }
    NSRect used = [lm usedRectForTextContainer:tc];
    CGFloat frac;
    NSUInteger ci = [lm glyphIndexForPoint:NSMakePoint(60, first.size.height * 1.5)
                           inTextContainer:tc
            fractionOfDistanceThroughGlyph:&frac];
    printf("%-14s %4.1f w%3.0f: glyphs %lu lines %d line height %.1f used %.1f x %.1f, glyph at (60, line 2) %lu\n",
        [font UTF8String], size, width, (unsigned long)g, lines, h2(first.size.height), h2(used.size.width),
        h2(used.size.height), (unsigned long)ci);
    [lm release];
    [tc release];
    [ts release];
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    layout(@"LucidaGrande", 13, 200);
    layout(@"LucidaGrande", 13, 333);
    layout(@"Helvetica", 12, 200);
    layout(@"Helvetica-Bold", 18, 250);
    layout(@"Times-Roman", 14, 200);
    layout(@"Monaco", 10, 200);

    /* an NSTextView, not in a window */
    {
        NSTextView *tv = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 300, 200)];
        [tv setFont:[NSFont fontWithName:@"Helvetica" size:12]];
        [tv insertText:@"Hello world"];
        printf("textview string '%s' selection %lu,%lu\n", [[tv string] UTF8String],
            (unsigned long)[tv selectedRange].location, (unsigned long)[tv selectedRange].length);
        [tv setSelectedRange:NSMakeRange(6, 5)];
        [tv insertText:@"there"];
        [tv setSelectedRange:NSMakeRange(0, 0)];
        [tv insertText:@">> "];
        printf(
            "after edits '%s' selection %lu\n", [[tv string] UTF8String], (unsigned long)[tv selectedRange].location);
        [tv replaceCharactersInRange:NSMakeRange(0, 3) withString:@""];
        printf("replace '%s'\n", [[tv string] UTF8String]);
        NSRange w = [[tv textStorage] doubleClickAtIndex:8];
        printf("word at 8: %lu,%lu '%s', next word from 0: %lu\n", (unsigned long)w.location, (unsigned long)w.length,
            [[[tv string] substringWithRange:w] UTF8String],
            (unsigned long)[[tv textStorage] nextWordFromIndex:0 forward:YES]);
        [tv selectAll:nil];
        [tv setAlignment:NSCenterTextAlignment range:[tv selectedRange]];
        printf("alignment %d, rich %d, editable %d\n", (int)[tv alignment], [tv isRichText], [tv isEditable]);
        NSData *rtf = [tv RTFFromRange:NSMakeRange(0, [[tv string] length])];
        printf("rtf %s, qc in it %d\n", rtf && [rtf length] > 20 ? "made" : "none",
            [[[[NSString alloc] initWithData:rtf encoding:NSASCIIStringEncoding] autorelease] rangeOfString:@"\\qc"]
                    .location != NSNotFound);
        [tv release];
    }

    /* paragraph styles */
    {
        NSMutableParagraphStyle *ps = [[[NSMutableParagraphStyle alloc] init] autorelease];
        [ps setTabStops:[NSArray arrayWithObjects:[[[NSTextTab alloc] initWithType:NSLeftTabStopType
                                                                          location:100] autorelease],
                            [[[NSTextTab alloc] initWithType:NSRightTabStopType location:250] autorelease], nil]];
        [ps setLineSpacing:6];
        [ps setParagraphSpacing:10];
        [ps setFirstLineHeadIndent:20];
        NSDictionary *at = [NSDictionary dictionaryWithObjectsAndKeys:[NSFont fontWithName:@"Helvetica" size:12],
            NSFontAttributeName, ps, NSParagraphStyleAttributeName, nil];
        NSTextStorage *ts = [[NSTextStorage alloc] initWithString:@"a\tb\tc\nsecond paragraph\tx\t12.50\n"
                                                       attributes:at];
        NSLayoutManager *lm = [[NSLayoutManager alloc] init];
        NSTextContainer *tc = [[NSTextContainer alloc] initWithContainerSize:NSMakeSize(400, 1e6)];
        [lm addTextContainer:tc];
        [ts addLayoutManager:lm];
        NSUInteger gb = [lm glyphIndexForCharacterAtIndex:2], gc = [lm glyphIndexForCharacterAtIndex:4];
        NSPoint pa = [lm locationForGlyphAtIndex:0], pb = [lm locationForGlyphAtIndex:gb],
                pc = [lm locationForGlyphAtIndex:gc];
        NSRect l1 = [lm lineFragmentRectForGlyphAtIndex:0 effectiveRange:NULL],
               l2 = [lm lineFragmentRectForGlyphAtIndex:gc + 2 effectiveRange:NULL];
        NSUInteger gp = [lm glyphIndexForCharacterAtIndex:[[ts string] rangeOfString:@"12.50"].location];
        printf(
            "tabs: a at %.1f, b at %.1f, c ends near %.1f; '12.50' starts %.1f; line 1 y %.1f h %.1f, line 2 y %.1f\n",
            h2(pa.x), h2(pb.x), h2(pc.x), h2([lm locationForGlyphAtIndex:gp].x), h2(l1.origin.y), h2(l1.size.height),
            h2(l2.origin.y));
        [lm release];
        [tc release];
        [ts release];
    }

    /* a list and a table to HTML */
    {
        NSTextList *list = [[[NSTextList alloc] initWithMarkerFormat:@"{decimal}." options:0] autorelease];
        NSMutableParagraphStyle *ps = [[[NSMutableParagraphStyle alloc] init] autorelease];
        [ps setTextLists:[NSArray arrayWithObject:list]];
        NSMutableAttributedString *as = [[[NSMutableAttributedString alloc]
            initWithString:@"\t1.\tone\n\t2.\ttwo\n"
                attributes:[NSDictionary dictionaryWithObject:ps forKey:NSParagraphStyleAttributeName]] autorelease];
        NSTextTable *tb = [[[NSTextTable alloc] init] autorelease];
        [tb setNumberOfColumns:2];
        int i;
        for (i = 0; i < 4; i++) {
            NSTextTableBlock *bl = [[[NSTextTableBlock alloc] initWithTable:tb
                                                                startingRow:i / 2
                                                                    rowSpan:1
                                                             startingColumn:i % 2
                                                                 columnSpan:1] autorelease];
            NSMutableParagraphStyle *p2 = [[[NSMutableParagraphStyle alloc] init] autorelease];
            [p2 setTextBlocks:[NSArray arrayWithObject:bl]];
            [as appendAttributedString:[[[NSAttributedString alloc]
                                           initWithString:[NSString stringWithFormat:@"cell%d\n", i]
                                               attributes:[NSDictionary
                                                              dictionaryWithObject:p2
                                                                            forKey:NSParagraphStyleAttributeName]]
                                           autorelease]];
        }
        NSData *html = [as dataFromRange:NSMakeRange(0, [as length])
                      documentAttributes:[NSDictionary dictionaryWithObject:NSHTMLTextDocumentType
                                                                     forKey:NSDocumentTypeDocumentAttribute]
                                   error:NULL];
        NSString *h = [[[NSString alloc] initWithData:html encoding:NSUTF8StringEncoding] autorelease];
        printf("html: <ol> %d, <li> %lu, <table> %d, <td> %lu\n", [h rangeOfString:@"<ol"].location != NSNotFound,
            (unsigned long)[[h componentsSeparatedByString:@"<li"] count] - 1,
            [h rangeOfString:@"<table"].location != NSNotFound,
            (unsigned long)[[h componentsSeparatedByString:@"<td"] count] - 1);
        NSAttributedString *back = [[[NSAttributedString alloc] initWithHTML:html documentAttributes:NULL] autorelease];
        printf("html read back: '%s'\n",
            [[[[back string] componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
                componentsJoinedByString:@" "] UTF8String]);
    }

    /* sizes and truncation */
    {
        NSArray *fonts = [NSArray arrayWithObjects:@"LucidaGrande", @"LucidaGrande-Bold", @"Helvetica", @"Times-Roman",
            @"Courier", @"Monaco", @"Geneva", nil];
        for (NSString *f in fonts) {
            NSFont *ft = [NSFont fontWithName:f size:12];
            NSSize s = [@"Hamburgefonstiv 0123"
                sizeWithAttributes:[NSDictionary dictionaryWithObject:ft forKey:NSFontAttributeName]];
            printf("%-18s %s width %.1f height %.1f ascender %.1f descender %.1f leading %.1f\n", [f UTF8String],
                ft ? "found" : "missing", h2(s.width), h2(s.height), h2([ft ascender]), h2([ft descender]),
                h2([ft leading]));
        }
        NSMutableParagraphStyle *ps = [[[NSMutableParagraphStyle alloc] init] autorelease];
        [ps setLineBreakMode:NSLineBreakByTruncatingMiddle];
        NSDictionary *at = [NSDictionary dictionaryWithObjectsAndKeys:[NSFont fontWithName:@"LucidaGrande" size:13],
            NSFontAttributeName, ps, NSParagraphStyleAttributeName, nil];
        NSImage *im = [[[NSImage alloc] initWithSize:NSMakeSize(120, 20)] autorelease];
        [im lockFocus];
        [TXT drawInRect:NSMakeRect(0, 0, 120, 20) withAttributes:at];
        [im unlockFocus];
        NSRect br = [TXT boundingRectWithSize:NSMakeSize(120, 1000)
                                      options:NSStringDrawingUsesLineFragmentOrigin
                                   attributes:at];
        printf(
            "truncating draw done, bounding (wrapped, 120 wide) %.1f x %.1f\n", h2(br.size.width), h2(br.size.height));
    }
    printf("done\n");
    [pool release];
    return 0;
}
