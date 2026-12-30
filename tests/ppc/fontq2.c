/* Suitcase fonts an installer puts in /Library/Fonts (iWork's): found by PostScript name? */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(void) {
    const char *names[] = {"Palatino-Roman", "BankGothic-Light", "SnellRoundhand", "BodoniOrnamentsITCTT", "Jazz LET",
        "SavoyeLetPlain", "MonaLisaSolidITCTT", "Didot", 0};
    int i;
    for (i = 0; names[i]; i++) {
        CFStringRef n = CFStringCreateWithCString(NULL, names[i], kCFStringEncodingUTF8);
        ATSFontRef f = ATSFontFindFromPostScriptName(n, kATSOptionFlagsDefault);
        CTFontRef ct = CTFontCreateWithName(n, 12, NULL);
        CFStringRef ps = ct ? CTFontCopyPostScriptName(ct) : NULL;
        char b[128] = "";
        if (ps) CFStringGetCString(ps, b, sizeof b, kCFStringEncodingUTF8);
        printf("%-22s ATS %s, CoreText %s\n", names[i], f ? "found" : "missing",
            !strcmp(b, names[i]) ? "same" : "substituted");
        if (ps) CFRelease(ps);
        if (ct) CFRelease(ct);
        CFRelease(n);
    }
    return 0;
}
