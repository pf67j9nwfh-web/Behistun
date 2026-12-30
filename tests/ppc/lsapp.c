/* lsapp.c - PowerPC test for LaunchServices LSFindApplicationForInfo lookup. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static void t(const char *ext) {
    CFStringRef e = CFStringCreateWithCString(NULL, ext, kCFStringEncodingUTF8);
    FSRef r;
    CFURLRef u = NULL;
    OSStatus s = LSGetApplicationForInfo(kLSUnknownType, kLSUnknownCreator, e, kLSRolesAll, &r, &u);
    printf("%s: %d %s\n", ext, (int)s, s ? "" : "found");
    if (u) CFRelease(u);
    CFRelease(e);
}

int main(void) {
    t("xls");
    t("doc");
    t("txt");
    t("rtf");
    t("cwk");
    t("zzqq");
    return 0;
}
