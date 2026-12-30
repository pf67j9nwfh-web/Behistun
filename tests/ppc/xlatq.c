/* xlatq: Translation Services (HIServices; Carbon's scrap and drag code use it to offer a flavor in other forms):
   which destination types exist for some source types, and a data translation PICT -> TIFF.
   gcc -arch ppc -O1 -o xlatq xlatq.c -framework ApplicationServices -framework CoreServices */
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>

static void dests(const char *uti) {
    CFStringRef src = CFStringCreateWithCString(NULL, uti, kCFStringEncodingUTF8);
    CFArrayRef srcs = CFArrayCreate(NULL, (const void **)&src, 1, &kCFTypeArrayCallBacks);
    CFArrayRef out = NULL;
    CFDictionaryRef trs = NULL;
    OSStatus e = TranslationCreateWithSourceArray(srcs, kTranslationDataTranslation, &out, &trs);
    CFIndex n = out ? CFArrayGetCount(out) : 0;
    printf("%s: %d, destinations %s\n", uti, (int)e, n > 0 ? "some" : "none");
    if (trs) CFRelease(trs);
    if (out) CFRelease(out);
    CFRelease(srcs);
    CFRelease(src);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    dests("com.apple.traditional-mac-plain-text");
    dests("public.utf16-plain-text");
    dests("com.apple.pict");
    dests("public.tiff");
    dests("public.rtf");
    {
        TranslationRef tr = NULL;
        OSStatus e = TranslationCreate(CFSTR("com.apple.pict"), CFSTR("public.tiff"), kTranslationDataTranslation, &tr);
        printf("PICT -> TIFF translation: %d\n", (int)e);
        if (tr) CFRelease(tr);
    }
    printf("done\n");
    return 0;
}
