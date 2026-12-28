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

CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
void hook_skip(u32);
int unote_on(void) { return !getenv("PPCX_NO_UNOTE"); }

static CFStringRef str(cpu_t *c, u32 g) { return g ? guest_cfstring_native(c, g) : 0; }
/* (timeout f1 with r3/r4 its shadow) flags r5, icon r6, sound r7, localization r8, header r9, message r10,
   then the parameter area: default button 56(r1), alternate 60, other 64, response flags 68 */
static void show(cpu_t *c, int alert) {
    CFStringRef h = str(c, c->gpr[9]), m = str(c, c->gpr[10]), d = str(c, ld32(c->gpr[1] + 56)), a = 0, o = 0;
    CFOptionFlags resp = 0; double t; SInt32 r;
    u64 fb = c->fpr[1]; memcpy(&t, &fb, 8);
    if (alert) { a = str(c, ld32(c->gpr[1] + 60)); o = str(c, ld32(c->gpr[1] + 64)); }
    {   char hb[256] = "", mb[512] = "";
        extern int g_blue;
        if (h) CFStringGetCString(h, hb, sizeof hb, kCFStringEncodingUTF8);
        if (m) CFStringGetCString(m, mb, sizeof mb, kCFStringEncodingUTF8);
        fprintf(stderr, "[unote] %s: \"%s\" \"%s\"\n", alert ? "alert" : "notice", hb, mb);
        if (g_blue && ((strstr(hb, "Classic") && (strstr(hb, "copy") || strstr(hb, "Copying"))) ||
                       (strstr(mb, "Classic") && (strstr(mb, "copy") || strstr(mb, "Copying"))))) {
            CFStringRef extra = CFSTR("\n\nThis is expected behavior with extremely large files or content types not supported by Classic.");
            CFStringRef nm = m ? CFStringCreateWithFormat(0, 0, CFSTR("%@%@"), m, extra) : CFRetain(extra);
            if (m) CFRelease(m);
            m = nm;
        }
    }
    if (alert) {
        r = CFUserNotificationDisplayAlert(t, c->gpr[5] & 3, 0, 0, 0, h, m, d, a, o, &resp);
        if (ld32(c->gpr[1] + 68)) st32(ld32(c->gpr[1] + 68), (u32)resp);
    } else r = CFUserNotificationDisplayNotice(t, c->gpr[5] & 3, 0, 0, 0, h, m, d);
    if (h) CFRelease(h); if (m) CFRelease(m); if (d) CFRelease(d); if (a) CFRelease(a); if (o) CFRelease(o);
    hook_skip((u32)r);
}
void unote_fix_notice(cpu_t *c) { show(c, 0); }
void unote_fix_alert(cpu_t *c) { show(c, 1); }
