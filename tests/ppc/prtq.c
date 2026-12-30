/* prtq: the printing system without printing - a session, default page format and print settings, the printer
   list (counted in classes), the current printer, its paper list, page format validation, a PDF "print" to a file
   through PMSessionBeginCGDocumentNoDialog with the destination set to a PDF file.
   gcc -arch ppc -o prtq prtq.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

int main(void) {
    PMPrintSession s;
    PMPageFormat pf;
    PMPrintSettings ps;
    CFArrayRef pl = 0;
    PMPrinter cur = 0;
    OSStatus e;
    Boolean changed = 0;
    e = PMCreateSession(&s);
    printf("session %d\n", (int)e);
    PMCreatePageFormat(&pf);
    PMSessionDefaultPageFormat(s, pf);
    PMCreatePrintSettings(&ps);
    PMSessionDefaultPrintSettings(s, ps);
    printf("validate page format %d\n", (int)PMSessionValidatePageFormat(s, pf, &changed));
    PMServerCreatePrinterList(kPMServerLocal, &pl);
    printf("printers %s\n", pl ? (CFArrayGetCount(pl) ? "some" : "none") : "NULL");
    PMSessionGetCurrentPrinter(s, &cur);
    printf("current printer %s\n", cur ? "yes" : "no");
    {
        PMRect r;
        PMGetAdjustedPaperRect(pf, &r);
        printf("paper %.0fx%.0f class %s\n", r.right - r.left, r.bottom - r.top,
            (r.right - r.left) > 590 ? "letter/a4" : "other");
    }
    {
        char path[64];
        CFURLRef u;
        CGContextRef cg;
        struct stat st;
        snprintf(path, sizeof path, "/tmp/prtq.%d.pdf", (int)getpid());
        u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)path, strlen(path), false);
        e = PMSessionSetDestination(s, ps, kPMDestinationFile, kPMDocumentFormatPDF, u);
        printf("destination file %d\n", (int)e);
        e = PMSessionBeginCGDocumentNoDialog(s, ps, pf);
        printf("begin %d", (int)e);
        if (!e) {
            PMSessionBeginPageNoDialog(s, pf, NULL);
            PMSessionGetCGGraphicsContext(s, &cg);
            CGContextSetRGBFillColor(cg, 0, 0, 1, 1);
            CGContextFillRect(cg, CGRectMake(72, 72, 200, 100));
            printf(" page %d end %d", (int)PMSessionEndPageNoDialog(s), (int)PMSessionEndDocumentNoDialog(s));
        }
        printf("\npdf written %d\n", !stat(path, &st) && st.st_size > 500);
        unlink(path);
    }
    PMRelease(pf);
    PMRelease(ps);
    PMRelease(s);
    return 0;
}
