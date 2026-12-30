/* qtkq: QTKit, as Cocoa apps use QuickTime on 10.5/10.6 - a writable QTMovie built from NSImages
   (addImage:forDuration:withAttributes:, JPEG and PNG), attributes, frameImageAtTime:, currentTime and
   stepping, writeToFile: (flattened), a QTMovie from that file and from data, its tracks and media, the
   QTMovieView-free export to an image sequence not used. Files in /tmp, removed at the end.
   gcc -arch ppc -O1 -o qtkq qtkq.m -framework QTKit -framework Cocoa */
#import <Cocoa/Cocoa.h>
#import <QTKit/QTKit.h>
#include <stdio.h>
#include <unistd.h>

static NSImage *frame(int i) {
    NSImage *im = [[[NSImage alloc] initWithSize:NSMakeSize(64, 48)] autorelease];
    [im lockFocus];
    [[NSColor colorWithCalibratedRed:i / 10.0 green:0.5 blue:1 - i / 10.0 alpha:1] set];
    NSRectFill(NSMakeRect(0, 0, 64, 48));
    [[NSColor whiteColor] set];
    NSRectFill(NSMakeRect(i * 5, 18, 8, 20));
    [im unlockFocus];
    return im;
}

static void px(NSImage *im, int x, int y, const char *what) {
    NSBitmapImageRep *r = [[[NSBitmapImageRep alloc] initWithData:[im TIFFRepresentation]] autorelease];
    NSColor *c = [[r colorAtX:x y:y] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
    printf("%s %dx%d at (%d,%d) ~%d,%d,%d (/8)\n", what, (int)[r pixelsWide], (int)[r pixelsHigh], x, y,
        (int)([c redComponent] * 8 + 0.5), (int)([c greenComponent] * 8 + 0.5), (int)([c blueComponent] * 8 + 0.5));
}

static const char *ts(QTTime t) {
    static char b[64];
    snprintf(b, sizeof b, "%lld/%ld", t.timeValue, t.timeScale);
    return b;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSString *tmp = @"/tmp/qtkq-tmp.mov", *out = @"/tmp/qtkq.mov";
    NSError *err = nil;
    int i;
    unlink([tmp fileSystemRepresentation]);
    unlink([out fileSystemRepresentation]);
    printf("QTKit version %s\n", [QTMovie class] ? "present" : "missing");
    QTMovie *m = [[QTMovie alloc] initToWritableFile:tmp error:&err];
    printf("writable movie %d err %ld\n", m != nil, (long)[err code]);
    if (!m) return 1;
    [m setAttribute:[NSNumber numberWithBool:YES] forKey:QTMovieEditableAttribute];
    for (i = 0; i < 10; i++) {
        NSString *codec = i < 5 ? @"jpeg" : @"png ";
        [m addImage:frame(i)
               forDuration:QTMakeTime(1, 10)
            withAttributes:[NSDictionary dictionaryWithObjectsAndKeys:codec, QTAddImageCodecType,
                               [NSNumber numberWithLong:codecHighQuality], QTAddImageCodecQuality, nil]];
    }
    printf("duration %s\n", ts([m duration]));
    printf("tracks %d\n", (int)[[m tracks] count]);
    {
        QTTrack *t = [[m tracks] objectAtIndex:0];
        QTMedia *md = [t media];
        printf("track type %s, media type %s, samples %ld\n",
            [[t attributeForKey:QTTrackMediaTypeAttribute] UTF8String],
            [[md attributeForKey:QTMediaTypeAttribute] UTF8String],
            [[md attributeForKey:QTMediaSampleCountAttribute] longValue]);
        NSSize s = [[m attributeForKey:QTMovieNaturalSizeAttribute] sizeValue];
        printf("natural size %.0fx%.0f\n", s.width, s.height);
    }
    px([m frameImageAtTime:QTMakeTime(25, 100)], 4, 4, "frame 2");
    px([m frameImageAtTime:QTMakeTime(85, 100)], 4, 4, "frame 8");
    px([m frameImageAtTime:QTMakeTime(85, 100)], 44, 24, "frame 8 bar");
    [m setCurrentTime:QTMakeTime(0, 10)];
    [m stepForward];
    [m stepForward];
    printf("after two steps %s\n", ts([m currentTime]));
    [m gotoEnd];
    printf("at end %s\n", ts([m currentTime]));
    {
        BOOL ok = [m writeToFile:out
                  withAttributes:[NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                             forKey:QTMovieFlatten]];
        printf("writeToFile flattened %d\n", ok);
    }
    [m release];
    {
        QTMovie *m2 = [QTMovie movieWithFile:out error:&err];
        printf("reopen %d err %ld duration %s tracks %d\n", m2 != nil, (long)[err code], ts([m2 duration]),
            (int)[[m2 tracks] count]);
        printf(
            "file name attribute %s\n", [[[m2 attributeForKey:QTMovieFileNameAttribute] lastPathComponent] UTF8String]);
        printf("has video %d has audio %d\n", [[m2 attributeForKey:QTMovieHasVideoAttribute] boolValue],
            [[m2 attributeForKey:QTMovieHasAudioAttribute] boolValue]);
        NSData *d = [NSData dataWithContentsOfFile:out];
        QTMovie *m3 = [QTMovie movieWithData:d error:&err];
        printf("from data %d duration %s\n", m3 != nil, ts([m3 duration]));
        px([m3 frameImageAtTime:QTMakeTime(25, 100)], 4, 4, "data frame 2");
        NSImage *poster = [m2 posterImage];
        printf("poster %s\n", poster ? "image" : "none");
        /* a selection, deleted */
        [m2 setAttribute:[NSNumber numberWithBool:YES] forKey:QTMovieEditableAttribute];
        [m2 deleteSegment:QTMakeTimeRange(QTMakeTime(0, 10), QTMakeTime(3, 10))];
        printf("after deleting 0.3 s: %s\n", ts([m2 duration]));
    }
    unlink([tmp fileSystemRepresentation]);
    unlink([out fileSystemRepresentation]);
    printf("done\n");
    [pool release];
    return 0;
}
