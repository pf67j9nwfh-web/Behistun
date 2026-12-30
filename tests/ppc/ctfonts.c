/* ctfonts.c: which fonts the font registry resolves by PostScript name (CTFontCreateWithName gives
   a fallback, LastResort or Lucida Grande, for a name it does not know). Run under Snow Leopard's
   Rosetta and under Behistun (the font folders: XTYPE_FONTS_ROOT on macOS 11 and later).
   gcc -arch ppc -o ctfonts ctfonts.c -framework ApplicationServices      (ctfonts [SECS]) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv) {
    static const char *names[] = {"Helvetica", "Times-Roman", "LucidaGrande", "Monaco", "ArialMT", "TimesNewRomanPSMT",
        "Georgia", "Verdana", "CourierNewPSMT", "MarkerFelt-Thin", "MarkerFelt-Wide", "TrebuchetMS", "Tahoma",
        "Baskerville", "Futura-Medium", "Optima-Regular", "Papyrus", "Zapfino", 0};
    int i;
    if (argc > 1 && !strcmp(argv[1], "list")) { /* ctfonts list: every PostScript name the registry has */
        CFArrayRef a = CTFontManagerCopyAvailablePostScriptNames();
        for (i = 0; a && i < CFArrayGetCount(a); i++) {
            char b[256];
            CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(a, i), b, sizeof b, kCFStringEncodingUTF8);
            printf("%s\n", b);
        }
        return 0;
    }
    /* ctfonts wait: seconds until ArialMT (a /Library/Fonts font) resolves */
    if (argc > 1 && !strcmp(argv[1], "wait")) {
        time_t t0 = time(0);
        for (;;) {
            CTFontRef f = CTFontCreateWithName(CFSTR("ArialMT"), 12, 0);
            CFStringRef got = f ? CTFontCopyPostScriptName(f) : 0;
            int ok = got && CFStringCompare(got, CFSTR("ArialMT"), 0) == 0;
            if (got) CFRelease(got);
            if (f) CFRelease(f);
            if (ok || time(0) - t0 > 300) {
                printf("ArialMT %s after %d s\n", ok ? "found" : "NOT found", (int)(time(0) - t0));
                return !ok;
            }
            sleep(2);
        }
    }
    /* ctfonts SECS: ask once first, wait, then ask again (a registry that indexes in the background) */
    if (argc > 1) {
        CTFontRef f = CTFontCreateWithName(CFSTR("Helvetica"), 12, 0);
        if (f) CFRelease(f);
        sleep(atoi(argv[1]));
    }
    for (i = 0; names[i]; i++) {
        CFStringRef n = CFStringCreateWithCString(0, names[i], kCFStringEncodingUTF8);
        CTFontRef f = CTFontCreateWithName(n, 12, 0);
        CFStringRef got = f ? CTFontCopyPostScriptName(f) : 0;
        char b[256] = "-";
        if (got) CFStringGetCString(got, b, sizeof b, kCFStringEncodingUTF8);
        printf("%-20s %s%s\n", names[i], CFStringCompare(n, got ? got : CFSTR(""), 0) ? "MISSING -> " : "ok ",
            CFStringCompare(n, got ? got : CFSTR(""), 0) ? b : "");
        if (got) CFRelease(got);
        if (f) CFRelease(f);
        CFRelease(n);
    }
    return 0;
}
