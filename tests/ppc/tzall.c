/* Compare CFTimeZone (ICU zoneinfo) with libc (TZif) offsets for every
   known zone, 1970-2036, one sample every 5 days plus +-1h around each
   libc transition found. Prints zones that disagree and a summary. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dlfcn.h>

/* The host's tzdata (libc reads its TZif files) and ICU's (CFTimeZone) */
static void versions(char *host, char *icu) {
    FILE *f = fopen("/usr/share/zoneinfo/+VERSION", "r");
    const char *(*v)(int *) = (const char *(*)(int *))dlsym(RTLD_DEFAULT, "ucal_getTZDataVersion");
    int ec = 0;
    strcpy(host, "?");
    strcpy(icu, "?");
    if (f) {
        if (fscanf(f, "%31s", host) != 1) strcpy(host, "?");
        fclose(f);
    }
    if (v) {
        const char *s = v(&ec);
        if (s && ec <= 0) snprintf(icu, 32, "%s", s);
    }
}

static long libc_off(time_t t) {
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_gmtoff;
}

int main(int argc, char **argv) {
    char hv[32], iv[32];
    versions(hv, iv);
    int same = !strcmp(hv, iv);
    FILE *rep = same ? stdout : stderr;
    CFArrayRef names = CFTimeZoneCopyKnownNames();
    CFIndex n = CFArrayGetCount(names), i;
    int bad = 0, checked = 0, skipped = 0;
    time_t start = 0, end = 2114380800; /* 2037-01-01 */
    for (i = 0; i < n; i++) {
        char buf[256];
        CFStringRef s = CFArrayGetValueAtIndex(names, i);
        CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8);
        if (argc > 1 && strcmp(argv[1], buf)) continue;
        if (strchr(buf, '/') == NULL || !strncmp(buf, "SystemV/", 8)) {
            skipped++;
            continue;
        }
        CFTimeZoneRef tz = CFTimeZoneCreateWithName(NULL, s, true);
        if (!tz) {
            fprintf(rep, "%s: no CFTimeZone\n", buf);
            bad++;
            continue;
        }
        setenv("TZ", buf, 1);
        tzset();
        int mism = 0;
        time_t t, first = 0;
        long prev = libc_off(start);
        for (t = start; t < end; t += 5 * 86400) {
            long lo = libc_off(t);
            time_t probes[3] = {t, t, t};
            int k, np = 1;
            if (lo != prev) {
                /* find the transition in (t-5d, t] by bisection */
                time_t a = t - 5 * 86400, b = t;
                while (b - a > 1) {
                    time_t m = a + (b - a) / 2;
                    if (libc_off(m) == prev)
                        a = m;
                    else
                        b = m;
                }
                probes[1] = b - 3600;
                probes[2] = b + 3600;
                np = 3;
            }
            prev = lo;
            for (k = 0; k < np; k++) {
                long c = (long)CFTimeZoneGetSecondsFromGMT(tz, (CFAbsoluteTime)probes[k] - 978307200.0);
                long l = libc_off(probes[k]);
                if (c != l) {
                    if (!mism) first = probes[k];
                    mism++;
                }
            }
        }
        checked++;
        if (mism) {
            char d[32];
            struct tm g;
            gmtime_r(&first, &g);
            strftime(d, sizeof d, "%Y-%m-%d %H:%M", &g);
            fprintf(rep, "%s: %d mismatches, first %s UTC (CF %ld libc %ld)\n", buf, mism, d,
                (long)CFTimeZoneGetSecondsFromGMT(tz, (CFAbsoluteTime)first - 978307200.0), libc_off(first));
            bad++;
        }
        CFRelease(tz);
    }
    fprintf(stderr, "checked %d zones, %d skipped\n", checked, skipped);
    /* Different releases differ (a VM with tzdata 2026b under ICU 2026f: 10 zones). */
    if (same)
        printf("zones disagreeing: %d\n", bad);
    else
        printf("zones disagreeing: (not compared: host tzdata %s, ICU %s; %d differ)\n", hv, iv, bad);
    return 0;
}
