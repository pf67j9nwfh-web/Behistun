/* prefq: preferences kept across processes - one process writes an app domain's values (string, number, array,
   dict, data) and quits without an explicit synchronize in one domain and with one in another; a second process
   (this program run again) reads them back; then they are removed. Also the user's global domain (read only)
   and the host's `defaults` seeing a value. gcc -arch ppc -O1 -o prefq prefq.c -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define D1 CFSTR("org.behistun.prefq1")
#define D2 CFSTR("org.behistun.prefq2")

static void put(CFStringRef dom, int sync) {
    int n = 42;
    CFNumberRef num = CFNumberCreate(0, kCFNumberIntType, &n);
    CFStringRef v[2] = {CFSTR("a"), CFSTR("b")};
    CFArrayRef arr = CFArrayCreate(0, (const void **)v, 2, &kCFTypeArrayCallBacks);
    CFDataRef data = CFDataCreate(0, (const UInt8 *)"\x01\x02\x03", 3);
    CFPreferencesSetAppValue(CFSTR("s"), CFSTR("café"), dom);
    CFPreferencesSetAppValue(CFSTR("n"), num, dom);
    CFPreferencesSetAppValue(CFSTR("arr"), arr, dom);
    CFPreferencesSetAppValue(CFSTR("data"), data, dom);
    if (sync) CFPreferencesAppSynchronize(dom);
    CFRelease(num);
    CFRelease(arr);
    CFRelease(data);
}

static void get(CFStringRef dom, const char *what) {
    CFPropertyListRef s = CFPreferencesCopyAppValue(CFSTR("s"), dom), n = CFPreferencesCopyAppValue(CFSTR("n"), dom),
                      a = CFPreferencesCopyAppValue(CFSTR("arr"), dom),
                      d = CFPreferencesCopyAppValue(CFSTR("data"), dom);
    int nv = 0;
    if (n) CFNumberGetValue(n, kCFNumberIntType, &nv);
    printf("%s: string %s, number %d, array %ld, data %ld\n", what, s && CFEqual(s, CFSTR("café")) ? "ok" : "missing",
        nv, a ? (long)CFArrayGetCount(a) : -1L, d ? (long)CFDataGetLength(d) : -1L);
    if (s) CFRelease(s);
    if (n) CFRelease(n);
    if (a) CFRelease(a);
    if (d) CFRelease(d);
}

int main(int argc, char **argv) {
    char cmd[512];
    if (argc > 1 && !strcmp(argv[1], "write")) {
        put(D1, 1);
        put(D2, 0);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "read")) {
        get(D1, "synchronized");
        get(D2, "not synchronized");
        return 0;
    }
    snprintf(cmd, sizeof cmd, "'%s' write", argv[0]);
    system(cmd);
    sleep(1);
    snprintf(cmd, sizeof cmd, "'%s' read", argv[0]);
    fflush(stdout);
    system(cmd);
    printf("defaults sees it: ");
    fflush(stdout);
    system("defaults read org.behistun.prefq1 n 2>/dev/null || echo no");
    {
        CFPropertyListRef l = CFPreferencesCopyAppValue(CFSTR("AppleLocale"), kCFPreferencesAnyApplication);
        printf("global AppleLocale: %s\n", l ? "present" : "absent");
        if (l) CFRelease(l);
    }
    CFPreferencesSetAppValue(CFSTR("s"), NULL, D1);
    CFPreferencesSetAppValue(CFSTR("n"), NULL, D1);
    CFPreferencesSetAppValue(CFSTR("arr"), NULL, D1);
    CFPreferencesSetAppValue(CFSTR("data"), NULL, D1);
    CFPreferencesAppSynchronize(D1);
    CFPreferencesSetAppValue(CFSTR("s"), NULL, D2);
    CFPreferencesSetAppValue(CFSTR("n"), NULL, D2);
    CFPreferencesSetAppValue(CFSTR("arr"), NULL, D2);
    CFPreferencesSetAppValue(CFSTR("data"), NULL, D2);
    CFPreferencesAppSynchronize(D2);
    system("defaults delete org.behistun.prefq1 >/dev/null 2>&1; defaults delete org.behistun.prefq2 >/dev/null 2>&1");
    return 0;
}
