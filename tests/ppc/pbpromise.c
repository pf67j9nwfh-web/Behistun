/* pbpromise: Pasteboard Manager promises (a keeper, data put over a promise, a second reference). */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static OSStatus keeper(PasteboardRef pb, PasteboardItemID id, CFStringRef fl, void *ctx) {
    char b[128];
    CFStringGetCString(fl, b, 128, kCFStringEncodingUTF8);
    printf("keeper asked for %s\n", b);
    return 0;
}

static void rd(PasteboardRef p, const char *what, CFStringRef fl) {
    CFDataRef d = 0;
    PasteboardFlavorFlags f = 0;
    OSStatus e;
    PasteboardSynchronize(p);
    PasteboardGetItemFlavorFlags(p, (PasteboardItemID)1, fl, &f);
    e = PasteboardCopyItemFlavorData(p, (PasteboardItemID)1, fl, &d);
    printf("%s: flags %lx copy -> %d len %ld\n", what, (unsigned long)f, (int)e, d ? (long)CFDataGetLength(d) : -1L);
}

int main(void) {
    PasteboardRef pb, pb2;
    CFDataRef d;
    OSStatus e;
    setvbuf(stdout, 0, _IONBF, 0);
    PasteboardCreate(CFSTR("com.behistun.promtest2"), &pb);
    PasteboardSetPromiseKeeper(pb, keeper, 0);
    PasteboardClear(pb);
    e = PasteboardPutItemFlavor(pb, (PasteboardItemID)1, CFSTR("com.test.a"), 0, 0);
    printf("promise a -> %d\n", (int)e);
    e = PasteboardPutItemFlavor(pb, (PasteboardItemID)1, CFSTR("com.test.b"), 0, 0);
    printf("promise b -> %d\n", (int)e);
    d = CFDataCreate(0, (const UInt8 *)"AAAA", 4);
    e = PasteboardPutItemFlavor(pb, (PasteboardItemID)1, CFSTR("com.test.a"), d, 0);
    printf("data a -> %d\n", (int)e);
    CFRelease(d);
    rd(pb, "same ref a", CFSTR("com.test.a"));
    PasteboardCreate(CFSTR("com.behistun.promtest2"), &pb2);
    rd(pb2, "2nd ref a", CFSTR("com.test.a"));
    rd(pb2, "2nd ref b", CFSTR("com.test.b"));
    return 0;
}
