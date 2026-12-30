/* lsext.c - PowerPC test for LaunchServices file-extension to application lookup. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static void t(const char *s) {
    CFStringRef cs = CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
    UniChar u[256];
    CFIndex n = CFStringGetLength(cs);
    CFStringGetCharacters(cs, CFRangeMake(0, n), u);
    UniCharCount start = 999;
    OSStatus e = LSGetExtensionInfo(n, u, &start);
    CFStringRef ext = NULL;
    LSCopyKindStringForTypeInfo(kLSUnknownType, kLSUnknownCreator, CFSTR("xls"), &ext);
    printf("%s: err %d start %lu\n", s, (int)e, (unsigned long)start);
    CFRelease(cs);
    if (ext) CFRelease(ext);
}

int main(void) {
    t("t2.xls");
    t("Workbook1.xls");
    t("noext");
    t("a.b.doc");
    t("x.cwk");
    t("archive.tar.gz");
    return 0;
}
