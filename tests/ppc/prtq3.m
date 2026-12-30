/* prtq3: Cocoa printing without panels - an NSPrintOperation of an NSTextView (three pages of text) saved as
   PDF (NSPrintSaveJob), page count and text read back with PDFKit; a custom view with knowsPageRange /
   rectForPage printing 4 pages; NSPrintInfo paper and margins; a PDF of a view's area (dataWithPDFInsideRect).
   gcc -arch ppc -O1 -o prtq3 prtq3.m -framework Cocoa -framework Quartz */
#import <Cocoa/Cocoa.h>
#import <Quartz/Quartz.h>
#include <stdio.h>
#include <unistd.h>

@interface Pages : NSView {
  @public
    int drawn;
}
@end
@implementation Pages

- (BOOL)knowsPageRange:(NSRangePointer)r {
    *r = NSMakeRange(1, 4);
    return YES;
}

- (NSRect)rectForPage:(NSInteger)p {
    return NSMakeRect(0, (p - 1) * 100, 200, 100);
}

- (void)drawRect:(NSRect)r {
    drawn++;
    int p = (int)(r.origin.y / 100) + 1;
    [[NSString stringWithFormat:@"page marker %d", p]
           drawAtPoint:NSMakePoint(10, r.origin.y + 40)
        withAttributes:[NSDictionary dictionaryWithObject:[NSFont fontWithName:@"Helvetica" size:12]
                                                   forKey:NSFontAttributeName]];
}

- (BOOL)isFlipped {
    return YES;
}

@end

static NSString *pdfText(NSString *path, int *pages) {
    PDFDocument *d = [[[PDFDocument alloc] initWithURL:[NSURL fileURLWithPath:path]] autorelease];
    *pages = d ? (int)[d pageCount] : -1;
    return d ? [d string] : @"";
}

static NSPrintInfo *info(NSString *path) {
    NSPrintInfo *pi = [[[NSPrintInfo sharedPrintInfo] copy] autorelease];
    [pi setJobDisposition:NSPrintSaveJob];
    [[pi dictionary] setObject:path forKey:NSPrintSavePath];
    [pi setPaperSize:NSMakeSize(612, 792)];
    [pi setTopMargin:36];
    [pi setBottomMargin:36];
    [pi setLeftMargin:36];
    [pi setRightMargin:36];
    [pi setHorizontalPagination:NSFitPagination];
    [pi setVerticalPagination:NSAutoPagination];
    return pi;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSString *p1 = @"/tmp/prtq3-text.pdf", *p2 = @"/tmp/prtq3-pages.pdf";
    int n;
    BOOL ok;
    unlink([p1 fileSystemRepresentation]);
    unlink([p2 fileSystemRepresentation]);
    {
        NSPrintInfo *pi = info(p1);
        printf("paper %.0fx%.0f margins %.0f %.0f, imageable %s\n", [pi paperSize].width, [pi paperSize].height,
            [pi leftMargin], [pi topMargin], NSIsEmptyRect([pi imageablePageBounds]) ? "empty" : "set");
    }

    /* a text view, three pages and more */
    {
        NSTextView *tv = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 540, 100)] autorelease];
        NSMutableString *s = [NSMutableString string];
        int i;
        for (i = 1; i <= 150; i++)
            [s appendFormat:@"Line %d of the printed text, with some words to fill it out.\n", i];
        [tv setString:s];
        [tv setFont:[NSFont fontWithName:@"Times-Roman" size:12]];
        [tv setVerticallyResizable:YES];
        [tv sizeToFit];
        NSPrintOperation *op = [NSPrintOperation printOperationWithView:tv printInfo:info(p1)];
        [op setShowsPrintPanel:NO];
        [op setShowsProgressPanel:NO];
        ok = [op runOperation];
        NSString *t = pdfText(p1, &n);
        printf("text view: run %d, pages %d (%s), first line %d, last line %d\n", ok, n,
            n >= 3 ? "3 or more" : "too few", [t rangeOfString:@"Line 1 of"].location != NSNotFound,
            [t rangeOfString:@"Line 150 of"].location != NSNotFound);
    }

    /* a view that paginates itself */
    {
        Pages *v = [[[Pages alloc] initWithFrame:NSMakeRect(0, 0, 200, 400)] autorelease];
        NSPrintOperation *op = [NSPrintOperation printOperationWithView:v printInfo:info(p2)];
        [op setShowsPrintPanel:NO];
        [op setShowsProgressPanel:NO];
        ok = [op runOperation];
        NSString *t = pdfText(p2, &n);
        printf("custom pages: run %d, pages %d, drawn %s, markers", ok, n,
            v->drawn >= 4 ? "4 or more times" : "too few times");
        for (int i = 1; i <= 4; i++)
            printf(" %d", [t rangeOfString:[NSString stringWithFormat:@"page marker %d", i]].location != NSNotFound);
        printf("\n");
        NSData *d = [v dataWithPDFInsideRect:NSMakeRect(0, 0, 200, 150)];
        PDFDocument *doc = [[[PDFDocument alloc] initWithData:d] autorelease];
        NSRect b = [[doc pageAtIndex:0] boundsForBox:kPDFDisplayBoxMediaBox];
        printf("view PDF: %s, pages %d, box %.0fx%.0f\n", d && [d length] > 100 ? "made" : "none", (int)[doc pageCount],
            b.size.width, b.size.height);
        NSData *eps = [v dataWithEPSInsideRect:NSMakeRect(0, 0, 200, 100)];
        printf("view EPS: %s\n", eps && [eps length] > 10 && !memcmp([eps bytes], "%!PS", 4) ? "%!PS" : "none");
    }
    unlink([p1 fileSystemRepresentation]);
    unlink([p2 fileSystemRepresentation]);
    printf("done\n");
    [pool release];
    return 0;
}
