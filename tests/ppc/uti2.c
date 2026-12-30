/* uti2.c - PowerPC test for LaunchServices UTTypeConformsTo and UTI tag queries. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static void p(const char *what, CFStringRef s) {
    char b[256] = "(null)";
    if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s: %s\n", what, b);
}

static void ost(const char *t) {
    CFStringRef tag = CFStringCreateWithCString(NULL, t, kCFStringEncodingMacRoman);
    CFStringRef u = UTTypeCreatePreferredIdentifierForTag(kUTTagClassOSType, tag, NULL);
    char lbl[64];
    snprintf(lbl, sizeof lbl, "ostype %s", t);
    p(lbl, u);
    if (u) {
        CFStringRef e = UTTypeCopyPreferredTagWithClass(u, kUTTagClassFilenameExtension);
        snprintf(lbl, sizeof lbl, "  ext of %s", t);
        p(lbl, e);
        if (e) CFRelease(e);
        CFRelease(u);
    }
    CFRelease(tag);
}

int main(void) {
    ost("XLS8");
    ost("W8BN");
    ost("SLD8");
    ost("TEXT");
    ost("CWWP");
    return 0;
}
