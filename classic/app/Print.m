/* "Classic -print <job>": the printer "Classic Paper" of Mac OS 9. <job> is LaserWriter 8's PostScript. It becomes a
   PDF file in /Users/Shared/Classic Paper (pstopdf.c, under Behistun) and is shown in Preview, which can print it on
   any printer of this Mac. */
#import <Cocoa/Cocoa.h>
#import <Quartz/Quartz.h>
#include <sys/stat.h>
NSMutableDictionary *GuestEnvironment(void);
NSString *Translator(void);
#define FOLDER @"/Users/Shared/Classic Paper"

/* the document's name: "%%Title: (SimpleText: Letter)", in the encoding of that Mac OS 9 (its script's number is in
   /tmp; Core Foundation's encodings of the Mac scripts have the same numbers), with \nnn for what isn't ASCII */
static NSString *Title(NSString *head) {
    NSRange r = [head rangeOfString:@"%%Title:"];
    NSMutableData *d = [NSMutableData data];
    NSString *t;
    const char *p;
    int script = 0, l;
    if (r.length) {
        t = [[[[head substringFromIndex:NSMaxRange(r)]
            componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]] objectAtIndex:0]
            stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        if ([t hasPrefix:@"("] && [t hasSuffix:@")"]) t = [t substringWithRange:NSMakeRange(1, [t length] - 2)];
        for (p = [t cStringUsingEncoding:NSISOLatin1StringEncoding]; p && *p; p++) {
            unsigned c = (unsigned char)*p;
            if (c == '\\' && p[1]) {
                if (sscanf(p + 1, "%3o%n", &c, &l) == 1)
                    p += l;
                else
                    c = (unsigned char)*++p;
            }
            unsigned char b = c;
            [d appendBytes:&b length:1];
        }
    }
    sscanf([[NSString stringWithContentsOfFile:[NSString stringWithFormat:@"/tmp/classic-%d.script", (int)getuid()]
                                      encoding:NSISOLatin1StringEncoding
                                         error:NULL] UTF8String]
               ?: "",
        "%d", &script);
    t = [[[NSString alloc] initWithData:d encoding:CFStringConvertEncodingToNSStringEncoding(script)] autorelease];
    if (!t) t = [[[NSString alloc] initWithData:d encoding:NSMacOSRomanStringEncoding] autorelease];
    /* the application */
    r = [t rangeOfString:@"^[A-Z][^:/]{0,30}: +" options:NSRegularExpressionSearch];
    if (r.length) t = [t substringFromIndex:NSMaxRange(r)];
    t = [[t componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/:\r\n\t"]]
        componentsJoinedByString:@"-"];
    t = [t stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@". "]];
    if ([t length] > 80) t = [t substringToIndex:80];
    return [t length] ? t : @"Mac OS 9 document";
}

// Turns one PostScript job of Mac OS 9 into a PDF file with Tiger's pstopdf, and opens it in the Mac's PDF viewer.
// Returns the program's exit status.
int PrintJob(const char *file) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSFileManager *m = [NSFileManager defaultManager];
    NSData *job = [NSData dataWithContentsOfFile:[m stringWithFileSystemRepresentation:file length:strlen(file)]];
    NSString *head,
        *tmp =
            [NSTemporaryDirectory() stringByAppendingPathComponent:[[NSProcessInfo processInfo] globallyUniqueString]],
        *ps = [tmp stringByAppendingString:@".ps"], *pdf = [tmp stringByAppendingString:@".pdf"], *name, *to;
    NSRange r;
    int copies = 1, i, fd = -1, e;
    struct stat s;
    NSMutableDictionary *env = GuestEnvironment();
    NSTask *t = [[NSTask alloc] init];
    PDFDocument *d;
    NSData *out;
    if (!job || !Translator()) {
        NSLog(@"no print job at %s", file);
        return 1;
    }
    head = [[[NSString alloc] initWithData:[job subdataWithRange:NSMakeRange(0, MIN([job length], 65536))]
                                  encoding:NSISOLatin1StringEncoding] autorelease];
    name = Title(head);
    /* a printer makes them; a PDF file has to have them */
    r = [head rangeOfString:@"%RBINumCopies:"];
    if (r.length)
        copies = MAX(1, MIN(100, [[head substringWithRange:NSMakeRange(NSMaxRange(r),
                                                               MIN(12, [head length] - NSMaxRange(r)))] intValue]));
    [job writeToFile:ps atomically:NO];
    /* Classic's */
    for (NSString *k in [env allKeys])
        if ([k hasPrefix:@"XYLD_"] || ([k hasPrefix:@"PPCX_"] && ![k isEqualToString:@"PPCX_ROOT"]) ||
            [k hasPrefix:@"CLASSIC_"])
            [env removeObjectForKey:k];
    [t setEnvironment:env];
    [t setLaunchPath:Translator()];
    [t setArguments:[NSArray arrayWithObjects:[[[NSBundle mainBundle] resourcePath]
                                                  stringByAppendingPathComponent:@"pstopdf"],
                        ps, pdf, nil]];
    [t launch];
    [t waitUntilExit];
    e = [t terminationStatus];
    unlink([ps fileSystemRepresentation]);
    d = [[PDFDocument alloc] initWithURL:[NSURL fileURLWithPath:pdf]];
    if (!d || ![d pageCount]) {
        NSLog(@"\u201c%@\u201d didn't become a PDF file (%d)", name, e);
        unlink([pdf fileSystemRepresentation]);
        return 1;
    }
    if (copies > 1) {
        PDFDocument *one = [[PDFDocument alloc] initWithURL:[NSURL fileURLWithPath:pdf]];
        NSUInteger n = [one pageCount], k;
        for (i = 1; i < copies; i++)
            for (k = 0; k < n; k++) [d insertPage:[[[one pageAtIndex:k] copy] autorelease] atIndex:[d pageCount]];
    }
    out = copies > 1 ? [d dataRepresentation] : [NSData dataWithContentsOfFile:pdf];
    unlink([pdf fileSystemRepresentation]);
    /* everybody's folder, as for a printer; the sheets are only for the user who printed them */
    if (!mkdir([FOLDER fileSystemRepresentation], 01777)) chmod([FOLDER fileSystemRepresentation], 01777);
    if (lstat([FOLDER fileSystemRepresentation], &s) || !S_ISDIR(s.st_mode)) {
        NSLog(@"the folder %@ can't be made", FOLDER);
        return 1;
    }
    for (i = 1; fd < 0 && i < 1000; i++) {
        to = [FOLDER stringByAppendingPathComponent:i > 1 ? [NSString stringWithFormat:@"%@ %d.pdf", name, i]
                                                          : [name stringByAppendingString:@".pdf"]];
        fd = open([to fileSystemRepresentation], O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0 || write(fd, [out bytes], [out length]) != (ssize_t)[out length]) {
        NSLog(@"%@ can't be written", to);
        if (fd >= 0) unlink([to fileSystemRepresentation]);
        return 1;
    }
    close(fd);
    fprintf(stderr, "[print] %s: %lu page(s)\n", [to fileSystemRepresentation], (unsigned long)[d pageCount]);
    if (!getenv("CLASSIC_PRINT_QUIET"))[[NSTask launchedTaskWithLaunchPath:@"/usr/bin/open"
                                                                 arguments:[NSArray arrayWithObject:to]] waitUntilExit]
        ;
    [pool release];
    return 0;
}
