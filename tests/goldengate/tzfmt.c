/* Format a fixed instant in zones old and new to ICU 4.0's 2008 data. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>

int main(void)
{
    const char *zones[] = { "America/Chicago", "Europe/Kyiv", "Europe/Kiev",
        "America/Nuuk", "America/Ciudad_Juarez", "Asia/Qostanay",
        "Pacific/Kanton", "America/Sao_Paulo", "Europe/Moscow",
        "Asia/Tehran", "Africa/Casablanca", "Australia/Sydney", "EST", "PST", 0 };
    CFAbsoluteTime t = 1783000000.0 - 978307200.0; /* 2026-07-02 */
    CFLocaleRef loc = CFLocaleCreate(NULL, CFSTR("en_US"));
    int i;
    for (i = 0; zones[i]; i++) {
        CFStringRef n = CFStringCreateWithCString(NULL, zones[i], kCFStringEncodingUTF8);
        CFTimeZoneRef tz = CFTimeZoneCreateWithName(NULL, n, true);
        char out[256] = "(no zone)", nm[128] = "";
        if (tz) {
            CFDateFormatterRef f = CFDateFormatterCreate(NULL, loc, kCFDateFormatterNoStyle, kCFDateFormatterNoStyle);
            CFDateFormatterSetFormat(f, CFSTR("yyyy-MM-dd HH:mm ZZZ"));
            CFDateFormatterSetProperty(f, kCFDateFormatterTimeZone, tz);
            CFStringRef s = CFDateFormatterCreateStringWithAbsoluteTime(NULL, f, t);
            CFStringGetCString(s, out, sizeof out, kCFStringEncodingUTF8);
            CFStringGetCString(CFTimeZoneGetName(tz), nm, sizeof nm, kCFStringEncodingUTF8);
            CFRelease(s); CFRelease(f);
            printf("%s: %s, name %s, dst %d\n", zones[i], out, nm,
                   (int)CFTimeZoneIsDaylightSavingTime(tz, t));
            CFRelease(tz);
        } else
            printf("%s: %s\n", zones[i], out);
        CFRelease(n);
    }
    return 0;
}
