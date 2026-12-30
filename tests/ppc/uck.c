/* uck: UCKeyTranslate on the U.S. layout - Option-U (a dead key), then U, then Y; prints each result and
   the dead-key state after it. Behistun test (gcc -arch ppc -framework Carbon). */
#include <Carbon/Carbon.h>
#include <stdio.h>

static void one(const UCKeyboardLayout *k, UInt16 code, UInt32 mods, UInt16 action, UInt32 *dead, const char *what) {
    UniChar u[8];
    UniCharCount n = 0, i;
    UInt32 before = *dead;
    OSStatus e = UCKeyTranslate(k, code, action, mods, LMGetKbdType(), 0, dead, 8, &n, u);
    printf("%-10s code %2u mods %02x action %u: err %d, state %08x -> %08x, %u char(s)", what, code, (unsigned)mods,
        action, (int)e, (unsigned)before, (unsigned)*dead, (unsigned)n);
    for (i = 0; i < n; i++) printf(" %04x", u[i]);
    printf("\n");
}

int main(void) {
    TISInputSourceRef s = NULL;
    CFArrayRef all;
    CFDataRef lay = NULL;
    char id[256] = "";
    CFStringRef keys[] = {kTISPropertyInputSourceID};
    CFStringRef vals[] = {CFSTR("com.apple.keylayout.US")};
    CFDictionaryRef q = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    all = TISCreateInputSourceList(q, true);
    if (all && CFArrayGetCount(all)) s = (TISInputSourceRef)CFArrayGetValueAtIndex(all, 0);
    if (s) {
        CFStringRef sid = TISGetInputSourceProperty(s, kTISPropertyInputSourceID);
        if (sid) CFStringGetCString(sid, id, sizeof id, kCFStringEncodingUTF8);
        lay = TISGetInputSourceProperty(s, kTISPropertyUnicodeKeyLayoutData);
    }
    printf("layout %s: %ld bytes\n", id, lay ? (long)CFDataGetLength(lay) : -1L);
    if (!lay) return 1;
    {
        const UCKeyboardLayout *k = (const UCKeyboardLayout *)CFDataGetBytePtr(lay);
        UInt32 dead = 0;
        one(k, 32, optionKey >> 8, kUCKeyActionDown, &dead, "opt-u down");
        one(k, 32, 0, kUCKeyActionDown, &dead, "u down");
        one(k, 16, 0, kUCKeyActionDown, &dead, "y down");
        dead = 0;
        one(k, 14, optionKey >> 8, kUCKeyActionDown, &dead, "opt-e down");
        one(k, 14, 0, kUCKeyActionDown, &dead, "e down");
        one(k, 6, 0, kUCKeyActionDown, &dead, "z down");
        dead = 0;
        one(k, 14, optionKey >> 8, kUCKeyActionDown, &dead, "opt-e down");
        one(k, 6, 0, kUCKeyActionDown, &dead, "z down");
    }
    return 0;
}
