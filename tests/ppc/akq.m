/* akq: AppKit without windows - RTF / RTFD / DOC / HTML round trips of an attributed string, NSLayoutManager line
   and glyph counts for fixed text in Helvetica and Times, NSBezierPath bounds, NSImage drawing into a bitmap rep
   (checksum), NSColor colour-space conversion, NSPasteboard of a private name.
   Reference: Rosetta from a non-GUI (System bootstrap) session, which reaches no pasteboard server, with the
   pasteboard line set to what a logged-in 10.6 app reads back. The Helvetica x-height is the host font file's.
   gcc -arch ppc -o akq akq.m -framework AppKit -lz */
#import <AppKit/AppKit.h>
#include <zlib.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSFont *hel = [NSFont fontWithName:@"Helvetica" size:12], *tim = [NSFont fontWithName:@"Times-Roman" size:14];
    NSMutableAttributedString *as = [[NSMutableAttributedString alloc] initWithString:
            @"Bold heading\nThe quick brown fox jumps over the lazy dog, twice: the quick brown fox jumps over the lazy dog.\nCafé — naïve résumé."];
    [as addAttribute:NSFontAttributeName value:hel range:NSMakeRange(0, [as length])];
    [as addAttribute:NSFontAttributeName
               value:[NSFont fontWithName:@"Helvetica-Bold" size:18]
               range:NSMakeRange(0, 12)];
    [as addAttribute:NSForegroundColorAttributeName value:[NSColor redColor] range:NSMakeRange(4, 8)];
    {
        NSDictionary *da = [NSDictionary dictionaryWithObject:NSRTFTextDocumentType
                                                       forKey:NSDocumentTypeDocumentAttribute];
        NSData *rtf = [as dataFromRange:NSMakeRange(0, [as length]) documentAttributes:da error:0];
        NSAttributedString *back = [[NSAttributedString alloc] initWithData:rtf
                                                                    options:nil
                                                         documentAttributes:0
                                                                      error:0];
        printf("rtf %s roundtrip-string %d font %s\n", rtf ? "data" : "nil", [[back string] isEqual:[as string]],
            [[[back attribute:NSFontAttributeName atIndex:0 effectiveRange:0] fontName] UTF8String]);
    }
    {
        NSDictionary *da = [NSDictionary dictionaryWithObject:NSDocFormatTextDocumentType
                                                       forKey:NSDocumentTypeDocumentAttribute];
        NSData *d = [as dataFromRange:NSMakeRange(0, [as length]) documentAttributes:da error:0];
        NSAttributedString *back =
            d ? [[NSAttributedString alloc] initWithData:d options:nil documentAttributes:0 error:0] : nil;
        printf("doc %s roundtrip-string %d\n", d ? "data" : "nil", [[back string] isEqual:[as string]]);
    }
    {
        NSDictionary *da = [NSDictionary dictionaryWithObject:NSHTMLTextDocumentType
                                                       forKey:NSDocumentTypeDocumentAttribute];
        NSData *d = [as dataFromRange:NSMakeRange(0, [as length]) documentAttributes:da error:0];
        NSAttributedString *back = d ? [[NSAttributedString alloc] initWithHTML:d documentAttributes:0] : nil;
        NSString *s = [[back string] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        printf("html %s roundtrip-string %d\n", d ? "data" : "nil", [s isEqual:[as string]]);
    }
    {
        NSTextStorage *ts = [[NSTextStorage alloc] initWithAttributedString:as];
        NSLayoutManager *lm = [NSLayoutManager new];
        NSTextContainer *tc = [[NSTextContainer alloc] initWithContainerSize:NSMakeSize(200, 1e6)];
        unsigned lines = 0, idx = 0;
        NSRect used;
        [lm addTextContainer:tc];
        [ts addLayoutManager:lm];
        [tc setLineFragmentPadding:0];
        while (idx < [lm numberOfGlyphs]) {
            NSRange r;
            [lm lineFragmentRectForGlyphAtIndex:idx effectiveRange:&r];
            idx = NSMaxRange(r);
            lines++;
        }
        used = [lm usedRectForTextContainer:tc];
        printf("layout glyphs %lu lines %u used %.0fx%.0f\n", (unsigned long)[lm numberOfGlyphs], lines,
            used.size.width, used.size.height);
    }
    {
        NSSize s1 = [@"Hello, World" sizeWithAttributes:[NSDictionary dictionaryWithObject:tim
                                                                                    forKey:NSFontAttributeName]];
        printf("times size %.2fx%.2f ascender %.2f\n", s1.width, s1.height, [tim ascender]);
        printf("helvetica xheight %.2f\n", [hel xHeight]);
    }
    {
        NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(10, 20, 100, 50)];
        [p appendBezierPathWithArcWithCenter:NSMakePoint(0, 0) radius:30 startAngle:0 endAngle:90];
        NSRect b = [p bounds];
        printf("bezier bounds %.1f %.1f %.1f %.1f elements %ld\n", b.origin.x, b.origin.y, b.size.width, b.size.height,
            (long)[p elementCount]);
    }
    {
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:0
                                                                        pixelsWide:64
                                                                        pixelsHigh:48
                                                                     bitsPerSample:8
                                                                   samplesPerPixel:4
                                                                          hasAlpha:YES
                                                                          isPlanar:NO
                                                                    colorSpaceName:NSDeviceRGBColorSpace
                                                                       bytesPerRow:64 * 4
                                                                      bitsPerPixel:32];
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
        [[NSColor colorWithDeviceRed:0.2 green:0.4 blue:0.8 alpha:1] set];
        NSRectFill(NSMakeRect(0, 0, 64, 48));
        [[NSColor colorWithDeviceRed:1 green:1 blue:0 alpha:0.5] set];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(8, 6, 40, 30)] fill];
        [NSGraphicsContext restoreGraphicsState];
        printf("bitmap rep crc %08lx\n", crc32(0, [rep bitmapData], 64 * 48 * 4));
    }
    {
        NSColor *c = [[NSColor colorWithCalibratedRed:0.5 green:0.25 blue:1
                                                alpha:1] colorUsingColorSpaceName:NSCalibratedWhiteColorSpace];
        printf("calibrated white %.4f hsb %.4f\n", [c whiteComponent],
            [[NSColor colorWithCalibratedRed:0.5 green:0.25 blue:1 alpha:1] hueComponent]);
    }
    {
        NSPasteboard *pb = [NSPasteboard pasteboardWithName:@"akq-probe"];
        [pb declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
        [pb setString:@"pasteboard text" forType:NSStringPboardType];
        printf("pasteboard %s\n", [[pb stringForType:NSStringPboardType] UTF8String]);
        [pb releaseGlobally];
    }
    [pool release];
    return 0;
}
