/* pdfkq: PDFKit - a 2-page PDF with text drawn by AppKit (NSString drawing into a PDF context), read back as a
   PDFDocument: page count, page text, findString, selection, annotations added and written out, outline-free.
   gcc -arch ppc -o pdfkq pdfkq.m -framework Cocoa -framework Quartz */
#import <Cocoa/Cocoa.h>
#import <Quartz/Quartz.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSMutableData *d = [NSMutableData data];
    CGRect mb = CGRectMake(0, 0, 612, 792);
    int i;
    CGDataConsumerRef dc = CGDataConsumerCreateWithCFData((CFMutableDataRef)d);
    CGContextRef pc = CGPDFContextCreate(dc, &mb, NULL);
    [NSApplication sharedApplication];
    for (i = 0; i < 2; i++) {
        CGContextBeginPage(pc, &mb);
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithGraphicsPort:pc flipped:NO]];
        [[NSString stringWithFormat:@"Page %d: The quick brown fox jumps over the lazy dog.", i + 1]
               drawAtPoint:NSMakePoint(72, 700)
            withAttributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Helvetica" size:14]
                                                       forKey:NSFontAttributeName]];
        if (i == 1)
            [@"Needle in a haystack" drawAtPoint:NSMakePoint(72, 600)
                                  withAttributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Times-Roman"
                                                                                                    size:12]
                                                                             forKey:NSFontAttributeName]];
        [NSGraphicsContext restoreGraphicsState];
        CGContextEndPage(pc);
    }
    CGPDFContextClose(pc);
    CGContextRelease(pc);
    {
        PDFDocument *doc = [[PDFDocument alloc] initWithData:d];
        NSArray *found;
        NSString *s;
        printf("pages %lu\n", (unsigned long)[doc pageCount]);
        s = [[doc pageAtIndex:0] string];
        printf("page 1 text %s\n",
            [[s stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] UTF8String]);
        found = [doc findString:@"haystack" withOptions:NSCaseInsensitiveSearch];
        printf("find haystack %lu on page %lu\n", (unsigned long)[found count],
            [found count] ? (unsigned long)[doc indexForPage:[[[found objectAtIndex:0] pages] objectAtIndex:0]] + 1
                          : 0);
        {
            NSRect b = [[doc pageAtIndex:1] boundsForBox:kPDFDisplayBoxMediaBox];
            printf("page 2 box %.0fx%.0f\n", b.size.width, b.size.height);
        }
        {
            PDFAnnotationText *a = [[PDFAnnotationText alloc] initWithBounds:NSMakeRect(100, 100, 20, 20)];
            NSData *out;
            PDFDocument *again;
            [a setContents:@"a note"];
            [[doc pageAtIndex:0] addAnnotation:a];
            out = [doc dataRepresentation];
            again = [[PDFDocument alloc] initWithData:out];
            printf("annotation round trip %lu contents %s\n",
                (unsigned long)[[[again pageAtIndex:0] annotations] count],
                [[(PDFAnnotation *)[[[again pageAtIndex:0] annotations] lastObject] contents] UTF8String]);
        }
        {
            PDFSelection *sel = [[doc pageAtIndex:1] selectionForRange:NSMakeRange(0, 6)];
            printf("selection %s\n", [[sel string] UTF8String]);
        }
    }
    [pool release];
    return 0;
}
