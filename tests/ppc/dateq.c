/* dateq: UTC dates through the File Manager and the Carbon date utilities - FSSetCatalogInfo / FSGetCatalogInfo
   content-modified dates in winter and in daylight time against stat, UCConvertUTCDateTimeToCFAbsoluteTime,
   GetDateTime / ConvertLocalTimeToUTC, and the time zone the guest sees (TZ, localtime, CFTimeZone). */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <CoreServices/CoreServices.h>

int main(void) {
    char p[256];
    FILE *f;
    FSRef r;
    FSCatalogInfo ci;
    struct stat st;
    int k;
    /* 2008-01, 2008-07, 2018-01, 2021-04 (since 1904, UTC) */
    UInt32 when[] = {3282000000u, 3300000000u, 3600000000u, 3700000000u};
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(p, sizeof p, "/tmp/dateq.%d", (int)getpid());
    f = fopen(p, "w");
    fputs("d", f);
    fclose(f);
    FSPathMakeRef((const UInt8 *)p, &r, NULL);
    for (k = 0; k < 4; k++) {
        memset(&ci, 0, sizeof ci);
        ci.contentModDate.lowSeconds = when[k];
        FSSetCatalogInfo(&r, kFSCatInfoContentMod, &ci);
        stat(p, &st);
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&r, kFSCatInfoContentMod, &ci, NULL, NULL, NULL);
        printf("set %u: stat offset %ld, read back %u\n", when[k], (long)st.st_mtime - (long)(when[k] - 2082844800u),
            ci.contentModDate.lowSeconds);
    }
    {
        struct timeval tv[2] = {{1217155200, 0}, {1217155200, 0}};
        utimes(p, tv);
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&r, kFSCatInfoContentMod, &ci, NULL, NULL, NULL);
        printf("utimes 1217155200 -> UTCDateTime %u (expect 3300000000)\n", ci.contentModDate.lowSeconds);
    }
    {
        UTCDateTime u = {0, 3300000000u, 0};
        CFAbsoluteTime at = 0;
        UCConvertUTCDateTimeToCFAbsoluteTime(&u, &at);
        printf("UCConvert -> %.0f (expect %.0f)\n", at, 3300000000.0 - 3061152000.0);
    }
    {
        unsigned long secs;
        LocalDateTime ld;
        UTCDateTime ud;
        time_t now = time(0);
        struct tm lt;
        GetDateTime(&secs);
        localtime_r(&now, &lt);
        ld.highSeconds = 0;
        ld.lowSeconds = (UInt32)secs;
        ld.fraction = 0;
        ConvertLocalTimeToUTC(&ld, &ud);
        printf("GetDateTime local minus UTC equals tm_gmtoff %d\n",
            (int)((UInt32)secs - ud.lowSeconds) == (int)lt.tm_gmtoff);
        {
            CFTimeZoneRef z = CFTimeZoneCopySystem();
            char n[64] = "";
            CFStringGetCString(CFTimeZoneGetName(z), n, sizeof n, kCFStringEncodingUTF8);
            printf("zone %s dst now %d offset matches %d\n", n[0] ? "named" : "none",
                CFTimeZoneIsDaylightSavingTime(z, CFAbsoluteTimeGetCurrent()),
                (long)CFTimeZoneGetSecondsFromGMT(z, CFAbsoluteTimeGetCurrent()) == lt.tm_gmtoff);
        }
    }
    unlink(p);
    return 0;
}
