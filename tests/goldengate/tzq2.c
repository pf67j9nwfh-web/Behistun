/* tzq2: zones whose rules changed after 10.6's tzdata (2011) - CFTimeZone offsets (hours) in 2025:
   Sao Paulo (no DST since 2019: -3 all year), Mexico City (none since 2022: -6), Istanbul (+3 all year since
   2016), Moscow (+3 since 2014), Chicago (-6 / -5). Also localtime_r through TZ for the same. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(void) {
    const char *z[] = {
        "America/Sao_Paulo", "America/Mexico_City", "Europe/Istanbul", "Europe/Moscow", "America/Chicago"};
    int i;
    /* 2025-01-15, 2025-07-15 12:00 UTC */
    CFAbsoluteTime jan = 1736942400.0 - kCFAbsoluteTimeIntervalSince1970,
                   jul = 1752580800.0 - kCFAbsoluteTimeIntervalSince1970;
    for (i = 0; i < 5; i++) {
        CFStringRef n = CFStringCreateWithCString(0, z[i], kCFStringEncodingUTF8);
        CFTimeZoneRef tz = CFTimeZoneCreateWithName(0, n, true);
        struct tm a, b;
        time_t tj = 1736942400, tl = 1752580800;
        char env[64];
        snprintf(env, sizeof env, "TZ=%s", z[i]);
        putenv(env);
        tzset();
        localtime_r(&tj, &a);
        localtime_r(&tl, &b);
        printf("%s: CF jan %+.1f jul %+.1f, libc jan %+.1f jul %+.1f\n", z[i],
            tz ? CFTimeZoneGetSecondsFromGMT(tz, jan) / 3600.0 : 99,
            tz ? CFTimeZoneGetSecondsFromGMT(tz, jul) / 3600.0 : 99, a.tm_gmtoff / 3600.0, b.tm_gmtoff / 3600.0);
        if (tz) CFRelease(tz);
        CFRelease(n);
    }
    return 0;
}
