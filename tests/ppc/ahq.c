/* ahq [app] [go]: Apple Help - register an application's help book (AHRegisterHelpBook), and with "go" open the book
 * (AHGotoPage) - Help Viewer is then asked to show it. */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(int argc, char **argv) {
    const char *app = argc > 1 ? argv[1] : "/Applications/iWork '09/Pages.app";
    FSRef r;
    OSStatus e;
    CFStringRef book = NULL;
    CFBundleRef b;
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)app, strlen(app), true);
    b = u ? CFBundleCreate(0, u) : NULL;
    if (b) book = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleHelpBookName"));
    printf("bundle %d book name %s\n", b != NULL, book ? "some" : "none");
    e = FSPathMakeRef((const UInt8 *)app, &r, NULL);
    printf("FSPathMakeRef %d\n", (int)e);
    e = AHRegisterHelpBook(&r);
    printf("AHRegisterHelpBook %d\n", (int)e);
    if (argc > 2 && book) {
        e = AHGotoPage(book, NULL, NULL);
        printf("AHGotoPage %d\n", (int)e);
    }
    return 0;
}
