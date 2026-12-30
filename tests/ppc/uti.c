/* uti.c - PowerPC test for LaunchServices UTTypeCreatePreferredIdentifierForTag. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static void show(const char *ext) {
    CFStringRef e = CFStringCreateWithCString(NULL, ext, kCFStringEncodingUTF8);
    CFStringRef u = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, e, NULL);
    char b[256] = "(null)";
    if (u) CFStringGetCString(u, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s -> %s dynamic=%d\n", ext, b, u ? (int)CFStringHasPrefix(u, CFSTR("dyn.")) : -1);
    if (u) CFRelease(u);
    CFRelease(e);
}

int main(void) {
    show("xls");
    show("doc");
    show("ppt");
    show("txt");
    show("cwk");
    show("pages");
    show("rtf");
    return 0;
}
