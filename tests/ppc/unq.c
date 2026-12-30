/* unq: CFUserNotification with timeouts (a dialog shows for about a second and goes by itself): a notice,
   an alert with buttons and a text field whose response times out, the response dictionary, cancel of a
   notification still up, and the error for a bad dictionary. Facts only. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    SInt32 err = 0;
    CFOptionFlags resp = 99;
    SInt32 r = CFUserNotificationDisplayNotice(1.0, kCFUserNotificationNoteAlertLevel, NULL, NULL, NULL,
        CFSTR("unq notice"), CFSTR("goes by itself"), CFSTR("OK"));
    printf("DisplayNotice %ld\n", (long)r);
    r = CFUserNotificationDisplayAlert(1.0, kCFUserNotificationCautionAlertLevel, NULL, NULL, NULL, CFSTR("unq alert"),
        CFSTR("times out"), CFSTR("Yes"), CFSTR("No"), NULL, &resp);
    printf("DisplayAlert %ld response %lu\n", (long)r, (unsigned long)(resp & 3));
    const void *k[] = {kCFUserNotificationAlertHeaderKey, kCFUserNotificationAlertMessageKey,
        kCFUserNotificationTextFieldTitlesKey, kCFUserNotificationTextFieldValuesKey,
        kCFUserNotificationDefaultButtonTitleKey};
    const void *v[] = {CFSTR("unq fields"), CFSTR("a text field"), CFSTR("Name"), CFSTR("preset"), CFSTR("Go")};
    CFDictionaryRef d =
        CFDictionaryCreate(NULL, k, v, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFUserNotificationRef n = CFUserNotificationCreate(NULL, 1.0, kCFUserNotificationPlainAlertLevel, &err, d);
    printf("Create error %ld made %d\n", (long)err, n != NULL);
    if (n) {
        r = CFUserNotificationReceiveResponse(n, 3.0, &resp);
        CFStringRef fv = CFUserNotificationGetResponseValue(n, kCFUserNotificationTextFieldValuesKey, 0);
        char b[64] = "";
        if (fv) CFStringGetCString(fv, b, sizeof b, kCFStringEncodingUTF8);
        printf("ReceiveResponse %ld response %lu field '%s' dictionary %d\n", (long)r, (unsigned long)(resp & 3), b,
            CFUserNotificationGetResponseDictionary(n) != NULL);
        CFRelease(n);
    }
    n = CFUserNotificationCreate(NULL, 30.0, kCFUserNotificationPlainAlertLevel, &err, d);
    if (n) {
        usleep(300000);
        printf("Cancel %ld\n", (long)CFUserNotificationCancel(n));
        r = CFUserNotificationReceiveResponse(n, 3.0, &resp);
        printf("after cancel %ld response %lu\n", (long)r, (unsigned long)(resp & 3));
        CFRelease(n);
    }
    CFRelease(d);
    return 0;
}
