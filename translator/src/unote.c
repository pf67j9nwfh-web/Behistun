/* unote.c: CFUserNotification for the guest.
   10.6 CoreFoundation shows a user notification by sending its request to the UNCUserNotification
   service, whose port today takes only messages with a kernel reply port: the guest's plain one got
   the process killed (Excel 2004's first alert, CFUserNotificationDisplayNotice). The two one-call
   forms are shown with the native functions instead (the strings converted); for the rest the
   service is not offered (bootstrap look_up: unknown service), so CFUserNotificationCreate fails
   and returns NULL rather than ending the app. PPCX_NO_UNOTE=1 leaves them to the guest. */
#include "ppcx.h"
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>

CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
void hook_skip(ga_t);

int unote_on(void) {
    return !getenv("PPCX_NO_UNOTE");
}

static CFStringRef host_string(cpu_t *c, ga_t g) {
    return g ? guest_cfstring_native(c, g) : 0;
}

/* (timeout f1 with r3/r4 its shadow) flags r5, icon r6, sound r7, localization r8, header r9, message r10,
   then the parameter area: default button 56(r1), alternate 60, other 64, response flags 68; in a 64-bit program the
   timeout shadows r3 alone: flags r4, ... default button r10, alternate 112(r1), other 120, response flags 128 */
#define UA(n)                                                                                         \
    (WSZ == 8      ? (n) < 12 ? ga_of(c->gpr[(n) - 1]) : ldp(ga_of(c->gpr[1]) + 112 + 8 * ((n) - 12)) \
             : (n) < 11 ? ga_of(c->gpr[n])                                                            \
                   : ld32(ga_of(c->gpr[1]) + 56 + 4 * ((n) - 11)))

/* CFUserNotificationDisplayNotice, or with alert ...DisplayAlert, shown by this Mac; the button pressed goes to the
   guest. */
static void show_notice(cpu_t *c, int alert) {
    CFStringRef h = host_string(c, UA(9)), m = host_string(c, UA(10)), d = host_string(c, UA(11)), a = 0, o = 0;
    CFOptionFlags resp = 0;
    double t;
    SInt32 r;
    u64 fb = c->fpr[1];
    memcpy(&t, &fb, 8);
    if (alert) {
        a = host_string(c, UA(12));
        o = host_string(c, UA(13));
    }
    {
        char hb[256] = "", mb[512] = "";
        extern int g_blue;
        if (h) CFStringGetCString(h, hb, sizeof hb, kCFStringEncodingUTF8);
        if (m) CFStringGetCString(m, mb, sizeof mb, kCFStringEncodingUTF8);
        fprintf(stderr, "[unote] %s: \"%s\" \"%s\"\n", alert ? "alert" : "notice", hb, mb);
        if (g_blue && ((strstr(hb, "Classic") && (strstr(hb, "copy") || strstr(hb, "Copying"))) ||
                          (strstr(mb, "Classic") && (strstr(mb, "copy") || strstr(mb, "Copying"))))) {
            CFStringRef extra = CFSTR(
                "\n\nThis is expected behavior with extremely large files or content types not supported by Classic.");
            CFStringRef nm = m ? CFStringCreateWithFormat(0, 0, CFSTR("%@%@"), m, extra) : CFRetain(extra);
            if (m) CFRelease(m);
            m = nm;
        }
    }
    if (alert) {
        r = CFUserNotificationDisplayAlert(t, UA(5) & 3, 0, 0, 0, h, m, d, a, o, &resp);
        if (UA(14)) stl(UA(14), resp);
    } else
        r = CFUserNotificationDisplayNotice(t, UA(5) & 3, 0, 0, 0, h, m, d);
    if (h) CFRelease(h);
    if (m) CFRelease(m);
    if (d) CFRelease(d);
    if (a) CFRelease(a);
    if (o) CFRelease(o);
    hook_skip((u32)r);
}

void unote_fix_notice(cpu_t *c) {
    show_notice(c, 0);
}

void unote_fix_alert(cpu_t *c) {
    show_notice(c, 1);
}
