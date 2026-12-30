/* axfocus: this Mac's system-wide focused application and element, and the front process as HIServices'
   copyFocusedApplication finds it (SkyLight's _SLPSGetFrontProcess(psn, &flag), then GetProcessPID) - a native
   check for ppcx's accessibility server.
   clang -o axfocus axfocus.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <dlfcn.h>

int main(void) {
    AXUIElementRef sys = AXUIElementCreateSystemWide();
    CFTypeRef app = NULL, el = NULL, role = NULL;
    pid_t p = 0;
    AXError e;
    char b[256] = "";
    ProcessSerialNumber psn = {0, 0};
    unsigned char flag = 0;
    int r;
    int (*gfp2)(ProcessSerialNumber *, unsigned char *) =
        (int (*)(ProcessSerialNumber *, unsigned char *))dlsym(RTLD_DEFAULT, "_SLPSGetFrontProcess");
    int (*gfp1)(ProcessSerialNumber *) = (int (*)(ProcessSerialNumber *))dlsym(RTLD_DEFAULT, "SLPSGetFrontProcess");
    OSStatus (*gpid)(const ProcessSerialNumber *, pid_t *) =
        (OSStatus (*)(const ProcessSerialNumber *, pid_t *))dlsym(RTLD_DEFAULT, "GetProcessPID");
    if (gfp2) {
        r = gfp2(&psn, &flag);
        p = -1;
        if (!r && gpid) r = gpid(&psn, &p) ? -2 : 0;
        printf("_SLPSGetFrontProcess (2): psn %u.%u flag %u -> pid %d (%d)\n", (unsigned)psn.highLongOfPSN,
            (unsigned)psn.lowLongOfPSN, flag, (int)p, r);
    }
    if (gfp1) {
        psn.highLongOfPSN = psn.lowLongOfPSN = 0;
        r = gfp1(&psn);
        p = -1;
        if (!r && gpid) gpid(&psn, &p);
        printf("SLPSGetFrontProcess: psn %u.%u -> pid %d (%d)\n", (unsigned)psn.highLongOfPSN,
            (unsigned)psn.lowLongOfPSN, (int)p, r);
    }
    p = 0;
    e = AXUIElementCopyAttributeValue(sys, kAXFocusedApplicationAttribute, &app);
    if (app) AXUIElementGetPid(app, &p);
    printf("focused application: err %d pid %d\n", e, (int)p);
    e = AXUIElementCopyAttributeValue(sys, kAXFocusedUIElementAttribute, &el);
    if (el) AXUIElementCopyAttributeValue(el, kAXRoleAttribute, &role);
    if (role) CFStringGetCString(role, b, sizeof b, kCFStringEncodingUTF8);
    printf("focused element: err %d role %s\n", e, b);
    return 0;
}
