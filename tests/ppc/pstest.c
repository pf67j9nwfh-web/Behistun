/* pstest.c - power sources (ppcx test) */
#include <CoreFoundation/CoreFoundation.h>n#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#include <stdio.h>

int main(void) {
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    CFArrayRef l = info ? IOPSCopyPowerSourcesList(info) : NULL;
    CFIndex i, n = l ? CFArrayGetCount(l) : -1;
    printf(
        "info %s, %ld source(s), warning level %d\n", info ? "yes" : "no", (long)n, (int)IOPSGetBatteryWarningLevel());
    for (i = 0; i < n; i++) {
        CFDictionaryRef d = IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(l, i));
        char b[256] = "";
        CFStringRef nm = d ? CFDictionaryGetValue(d, CFSTR(kIOPSNameKey)) : NULL;
        if (nm) CFStringGetCString(nm, b, sizeof b, kCFStringEncodingUTF8);
        printf("  %s\n", b);
    }
    {
        CFRunLoopSourceRef s = IOPSNotificationCreateRunLoopSource(NULL, NULL);
        printf("notify source %s\n", s ? "yes" : "no");
    }
    return 0;
}
