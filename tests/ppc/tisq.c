/* tisq: Text Input Sources - the current keyboard layout's id class, the list of enabled sources, ASCII-capable
   source, re-selecting the current source (no change), keyboard layout data (UCKeyTranslate of 'a').
   gcc -arch ppc -o tisq tisq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    TISInputSourceRef cur = TISCopyCurrentKeyboardInputSource(), lay = TISCopyCurrentKeyboardLayoutInputSource(),
                      ascii = TISCopyCurrentASCIICapableKeyboardInputSource();
    CFArrayRef all = TISCreateInputSourceList(NULL, false);
    CFStringRef id = cur ? TISGetInputSourceProperty(cur, kTISPropertyInputSourceID) : 0;
    char b[256] = "-";
    if (id) CFStringGetCString(id, b, sizeof b, kCFStringEncodingUTF8);
    printf("current %s layout %s ascii %s sources %s\n",
        id ? (strstr(b, "com.apple.keylayout.") ? "a keylayout" : "other") : "none", lay ? "yes" : "no",
        ascii ? "yes" : "no", all && CFArrayGetCount(all) > 0 ? "some" : "none");
    {
        CFDataRef d = lay ? TISGetInputSourceProperty(lay, kTISPropertyUnicodeKeyLayoutData) : 0;
        UniChar ch[4];
        UniCharCount n = 0;
        UInt32 dead = 0;
        if (d)
            UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(d), 0 /* kVK_ANSI_A */, kUCKeyActionDown, 0,
                LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &n, ch);
        printf("layout data %s key 0 -> %c\n", d ? "yes" : "no", n ? (char)ch[0] : '?');
    }
    printf("reselect current %d\n", cur ? (int)TISSelectInputSource(cur) : -1);
    {
        TISInputSourceRef again = TISCopyCurrentKeyboardInputSource();
        printf(
            "unchanged %d\n", again && cur && CFEqual(TISGetInputSourceProperty(again, kTISPropertyInputSourceID), id));
    }
    return 0;
}
