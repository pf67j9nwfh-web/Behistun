/* cftzq: CFTimeZone of the system zone and of named zones over the years (CoreFoundation's own reading of
   zoneinfo, which CarbonCore's date conversions use) */
#include <stdio.h>
#include <CoreFoundation/CoreFoundation.h>

int main(void) {
    const char *zones[] = {"DEFAULT", "SYSTEM", "America/Chicago", "Europe/Berlin", "America/Sao_Paulo", "Asia/Tokyo"};
    double t[] = {1201867200, 1217155200, 1531000000, 1720000000, 1900000000};
    int z, k;
    for (z = 0; z < 6; z++) {
        CFTimeZoneRef tz;
        char n[64] = "";
        if (z == 0)
            tz = CFTimeZoneCopyDefault();
        else if (z == 1)
            tz = CFTimeZoneCopySystem();
        else {
            CFStringRef s = CFStringCreateWithCString(0, zones[z], kCFStringEncodingUTF8);
            tz = CFTimeZoneCreateWithName(0, s, true);
            CFRelease(s);
        }
        if (tz) CFStringGetCString(CFTimeZoneGetName(tz), n, sizeof n, kCFStringEncodingUTF8);
        printf("%-18s %-18s", zones[z], n);
        for (k = 0; tz && k < 5; k++) {
            CFAbsoluteTime at = t[k] - kCFAbsoluteTimeIntervalSince1970;
            printf(" %+.1f%s", CFTimeZoneGetSecondsFromGMT(tz, at) / 3600.0,
                CFTimeZoneIsDaylightSavingTime(tz, at) ? "d" : "");
        }
        if (tz) {
            CFAbsoluteTime nx =
                CFTimeZoneGetNextDaylightSavingTimeTransition(tz, 1201867200 - kCFAbsoluteTimeIntervalSince1970);
            printf(" next %.0f", nx ? nx + kCFAbsoluteTimeIntervalSince1970 : 0);
        }
        printf("\n");
    }
    return 0;
}
