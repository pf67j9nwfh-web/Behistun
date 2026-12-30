/* nsxq: Foundation's XML and text conversions - NSXMLDocument (parse, XPath, XQuery, XSLT, canonical output),
   NSAttributedString from RTF and from HTML (fonts, bold, links), back to RTF and plain text, NSPredicate on an
   array, NSExpression arithmetic, NSScanner, NSNumberFormatter spell-out, NSPropertyListSerialization round trip.
   gcc -arch ppc -O1 -o nsxq nsxq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#define P(...) printf(__VA_ARGS__)

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSError *e = nil;
    [NSApplication sharedApplication];
    {
        NSString *x =
            @"<lib><book id=\"1\" year=\"1999\"><t>Alpha</t><p>12.5</p></book><book id=\"2\" year=\"2005\"><t>Beta</t><p>7</p></book>"
             "<book id=\"3\" year=\"2010\"><t>Gamma</t><p>20</p></book></lib>";
        NSXMLDocument *d = [[[NSXMLDocument alloc] initWithXMLString:x options:0 error:&e] autorelease];
        NSArray *n = [d nodesForXPath:@"//book[@year > 2000]/t" error:&e];
        NSUInteger i;
        P("xml parsed %d, root %s, books %lu\n", d != nil, [[[d rootElement] name] UTF8String],
            (unsigned long)[[[d rootElement] elementsForName:@"book"] count]);
        P("xpath:");
        for (i = 0; i < [n count]; i++) P(" %s", [[[n objectAtIndex:i] stringValue] UTF8String]);
        P("\n");
        n = [d objectsForXQuery:@"for $b in //book where $b/p > 10 order by $b/t descending return string($b/t)"
                      constants:nil
                          error:&e];
        P("xquery:");
        for (i = 0; i < [n count]; i++) P(" %s", [[[n objectAtIndex:i] description] UTF8String]);
        P(" (error %s)\n", e ? "set" : "none");
        e = nil;
        {
            NSString *xsl =
                @"<xsl:stylesheet version=\"1.0\" xmlns:xsl=\"http://www.w3.org/1999/XSL/Transform\"><xsl:output method=\"text\"/>"
                 "<xsl:template match=\"/\"><xsl:for-each select=\"//book\"><xsl:sort select=\"p\" data-type=\"number\"/>"
                 "<xsl:value-of select=\"t\"/>=<xsl:value-of select=\"p\"/>;</xsl:for-each></xsl:template></xsl:stylesheet>";
            id r = [d objectByApplyingXSLTString:xsl arguments:nil error:&e];
            NSString *s = [r isKindOfClass:[NSData class]]
                              ? [[[NSString alloc] initWithData:r encoding:NSUTF8StringEncoding] autorelease]
                              : [r description];
            P("xslt: %s (error %s)\n", s ? [s UTF8String] : "(nil)", e ? "set" : "none");
        }
        [[d rootElement] addChild:[NSXMLElement elementWithName:@"note" stringValue:@"a < b & c"]];
        P("output: %s\n", [[d XMLStringWithOptions:NSXMLNodePreserveEmptyElements] UTF8String]);
    }
    {
        NSString *rtf =
            @"{\\rtf1\\ansi{\\fonttbl\\f0\\fswiss Helvetica;}\\f0\\fs24 Plain {\\b Bold} {\\i Italic} \\u233? end.}";
        NSAttributedString *a = [[[NSAttributedString alloc] initWithRTF:[rtf dataUsingEncoding:NSASCIIStringEncoding]
                                                      documentAttributes:NULL] autorelease];
        NSRange r;
        NSFont *f;
        P("rtf string: %s (length %lu)\n", [[a string] UTF8String], (unsigned long)[a length]);
        f = [a attribute:NSFontAttributeName atIndex:7 effectiveRange:&r];
        P("rtf bold run: %lu+%lu, traits bold %d\n", (unsigned long)r.location, (unsigned long)r.length,
            ([[NSFontManager sharedFontManager] traitsOfFont:f] & NSBoldFontMask) != 0);
        f = [a attribute:NSFontAttributeName atIndex:12 effectiveRange:&r];
        P("rtf italic: traits italic %d, size %.0f\n",
            ([[NSFontManager sharedFontManager] traitsOfFont:f] & NSItalicFontMask) != 0, [f pointSize]);
        {
            NSData *out = [a RTFFromRange:NSMakeRange(0, [a length]) documentAttributes:nil];
            NSAttributedString *b = [[[NSAttributedString alloc] initWithRTF:out documentAttributes:NULL] autorelease];
            P("rtf round trip equal text %d\n", [[b string] isEqualToString:[a string]]);
        }
    }
    {
        NSString *html =
            @"<html><body><p>Hello <b>bold</b> and <a href=\"http://example.com/x\">a link</a>.</p><ul><li>one</li><li>two</li></ul></body></html>";
        NSAttributedString *a = [[[NSAttributedString alloc] initWithHTML:[html dataUsingEncoding:NSUTF8StringEncoding]
                                                       documentAttributes:NULL] autorelease];
        NSRange r;
        id link;
        NSString *s = [a string];
        NSUInteger k = [s rangeOfString:@"a link"].location;
        P("html text: %s\n",
            [[[s componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
                componentsJoinedByString:@"|"] UTF8String]);
        link = k != NSNotFound ? [a attribute:NSLinkAttributeName atIndex:k effectiveRange:&r] : nil;
        P("html link: %s, run %lu\n", link ? [[link description] UTF8String] : "(none)", (unsigned long)r.length);
    }
    {
        NSArray *arr = [NSArray arrayWithObjects:@"apple", @"Banana", @"cherry", @"avocado", @"date", nil];
        NSArray *f = [arr
            filteredArrayUsingPredicate:[NSPredicate
                                            predicateWithFormat:@"SELF BEGINSWITH[c] 'a' OR SELF MATCHES '.*rr.*'"]];
        P("predicate: %s\n", [[f componentsJoinedByString:@","] UTF8String]);
        P("expression: %s\n", [[[[NSExpression expressionWithFormat:@"(3 + 4) * 2 ** 3 - sqrt(16)"]
                                  expressionValueWithObject:nil
                                                    context:nil] description] UTF8String]);
        P("predicate format: %s\n", [[[NSPredicate predicateWithFormat:@"age > %d AND name IN %@", 30,
                                        [NSArray arrayWithObjects:@"a", @"b", nil]] predicateFormat] UTF8String]);
    }
    {
        NSScanner *s = [NSScanner scannerWithString:@"  42 apples, 3.75 kg; hex 0x1F"];
        int i;
        double d;
        unsigned h;
        NSString *w;
        [s scanInt:&i];
        [s scanUpToString:@"," intoString:&w];
        [s scanString:@"," intoString:NULL];
        [s scanDouble:&d];
        [s scanUpToString:@"0x" intoString:NULL];
        [s scanHexInt:&h];
        P("scanner: %d '%s' %.2f %u\n", i, [w UTF8String], d, h);
    }
    {
        NSNumberFormatter *f = [[[NSNumberFormatter alloc] init] autorelease];
        [f setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease]];
        [f setNumberStyle:NSNumberFormatterSpellOutStyle];
        P("spell out: %s\n", [[f stringFromNumber:[NSNumber numberWithInt:1234]] UTF8String]);
        [f setNumberStyle:NSNumberFormatterCurrencyStyle];
        P("currency: %s\n", [[f stringFromNumber:[NSNumber numberWithDouble:-1234.5]] UTF8String]);
        [f setNumberStyle:NSNumberFormatterPercentStyle];
        P("percent: %s\n", [[f stringFromNumber:[NSNumber numberWithDouble:0.256]] UTF8String]);
    }
    {
        NSDictionary *pl = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInt:7], @"n",
            [NSArray arrayWithObjects:@"x", [NSDate dateWithTimeIntervalSince1970:1e9], nil], @"a",
            [@"bytes" dataUsingEncoding:NSUTF8StringEncoding], @"d", nil];
        NSString *err = nil;
        NSData *b = [NSPropertyListSerialization dataFromPropertyList:pl
                                                               format:NSPropertyListBinaryFormat_v1_0
                                                     errorDescription:&err];
        id back = [NSPropertyListSerialization propertyListFromData:b
                                                   mutabilityOption:0
                                                             format:NULL
                                                   errorDescription:&err];
        NSData *x = [NSPropertyListSerialization dataFromPropertyList:pl
                                                               format:NSPropertyListXMLFormat_v1_0
                                                     errorDescription:&err];
        P("plist: binary %lu bytes, round trip equal %d, xml %lu bytes\n", (unsigned long)[b length], [back isEqual:pl],
            (unsigned long)[x length]);
    }
    P("done\n");
    [pool release];
    return 0;
}
