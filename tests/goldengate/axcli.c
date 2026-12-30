/* axcli: this program as an accessibility client of another application (axcli PID; Finder's by default):
   the application element, its windows (title, position, size, settable), its menu bar, the element at a point,
   the system-wide focused application, an action's names. Prints kinds and counts, not the target's own texts
   (except with -v).
   gcc -arch ppc -O1 -o axcli axcli.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int verbose, nnote, goodref = 1;

static void obscb(AXObserverRef ob, AXUIElementRef e, CFStringRef n, void *refcon) {
    (void)ob;
    (void)e;
    if (CFStringCompare(n, kAXMovedNotification, 0) == 0) nnote++;
    if (!refcon || strcmp(refcon, "moved")) goodref = 0;
}

static void pstr(const char *what, CFTypeRef v) {
    char b[256] = "";
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, b, sizeof b, kCFStringEncodingUTF8);
    if (!v)
        printf("  %s: none\n", what);
    else if (CFGetTypeID(v) != CFStringGetTypeID())
        printf("  %s: not a string\n", what);
    else if (verbose || !strncmp(b, "AX", 2))
        printf("  %s: %s\n", what, b);
    else
        printf("  %s: a string (%s)\n", what, b[0] ? "not empty" : "empty");
}

static CFTypeRef attr(AXUIElementRef e, CFStringRef a, AXError *err) {
    CFTypeRef v = NULL;
    AXError x = AXUIElementCopyAttributeValue(e, a, &v);
    if (err) *err = x;
    return x ? NULL : v;
}

int main(int argc, char **argv) {
    pid_t pid = 0, p2 = 0;
    AXUIElementRef app, sys, win = NULL, hit = NULL;
    AXError err;
    CFTypeRef v;
    CFArrayRef names = NULL;
    CFIndex n = 0;
    Boolean settable = 0;
    CGPoint pos = {0, 0};
    CGSize size = {0, 0};
    int k;
    for (k = 1; k < argc; k++)
        if (!strcmp(argv[k], "-v"))
            verbose = 1;
        else
            pid = atoi(argv[k]);
    setvbuf(stdout, 0, _IOLBF, 0);
    if (!pid) {
        ProcessSerialNumber psn = {0, 0};
        while (!GetNextProcess(&psn)) {
            CFStringRef nm = NULL;
            CopyProcessName(&psn, &nm);
            if (nm && CFStringCompare(nm, CFSTR("Finder"), 0) == 0) GetProcessPID(&psn, &pid);
            if (nm) CFRelease(nm);
        }
    }
    printf("AXAPIEnabled %d, AXIsProcessTrusted %d, target %s\n", AXAPIEnabled(), AXIsProcessTrusted(),
        pid ? "found" : "none");
    if (!pid) return 1;
    app = AXUIElementCreateApplication(pid);
    printf("application element %s; pid %s\n", app ? "made" : "NULL",
        !AXUIElementGetPid(app, &p2) && p2 == pid ? "right" : "wrong");
    v = attr(app, kAXRoleAttribute, &err);
    printf("role err %d\n", err);
    pstr("role", v);
    if (v) CFRelease(v);
    v = attr(app, kAXTitleAttribute, &err);
    pstr("title", v);
    if (v) CFRelease(v);
    err = AXUIElementCopyAttributeNames(app, &names);
    printf("attribute names: err %d, %s\n", err, names && CFArrayGetCount(names) > 5 ? "several" : "few");
    if (names) CFRelease(names);
    err = AXUIElementGetAttributeValueCount(app, kAXWindowsAttribute, &n);
    printf("windows: count err %d, %s\n", err, n > 0 ? "some" : "none");
    v = attr(app, kAXWindowsAttribute, &err);
    if (v && CFGetTypeID(v) == CFArrayGetTypeID()) { /* (the first standard window: not Finder's desktop) */
        CFIndex i;
        for (i = 0; !win && i < CFArrayGetCount(v); i++) {
            CFTypeRef r = attr(CFArrayGetValueAtIndex(v, i), kAXRoleAttribute, NULL);
            if (r && CFGetTypeID(r) == CFStringGetTypeID() && CFStringCompare(r, kAXWindowRole, 0) == 0)
                win = (AXUIElementRef)CFRetain(CFArrayGetValueAtIndex(v, i));
            if (r) CFRelease(r);
        }
    }
    printf("windows array: err %d, first %s\n", err, win ? "an element" : "none");
    if (v) CFRelease(v);
    if (win) {
        CFTypeRef pv = attr(win, kAXPositionAttribute, NULL), sv = attr(win, kAXSizeAttribute, NULL);
        v = attr(win, kAXRoleAttribute, NULL);
        pstr("window role", v);
        if (v) CFRelease(v);
        v = attr(win, kAXTitleAttribute, NULL);
        pstr("window title", v);
        if (v) CFRelease(v);
        printf("  position %s, size %s\n", pv && AXValueGetValue(pv, kAXValueCGPointType, &pos) ? "a point" : "none",
            sv && AXValueGetValue(sv, kAXValueCGSizeType, &size) && size.width > 0 ? "a size" : "none");
        err = AXUIElementIsAttributeSettable(win, kAXPositionAttribute, &settable);
        printf("  position settable: err %d, %d\n", err, settable);
        if (pv) {
            err = AXUIElementSetAttributeValue(win, kAXPositionAttribute, pv);
            printf("  position set to itself: err %d\n", err);
        }
        if (pv) { /* an observer: the window moved 10 points and back */
            AXObserverRef ob = NULL;
            CGPoint p2 = pos;
            AXValueRef mv;
            err = AXObserverCreate(pid, obscb, &ob);
            printf("  observer: err %d\n", err);
            if (ob) {
                CFRunLoopAddSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(ob), kCFRunLoopDefaultMode);
                err = AXObserverAddNotification(ob, win, kAXMovedNotification, "moved");
                printf("  AXMoved added: err %d\n", err);
                p2.x += 10;
                mv = AXValueCreate(kAXValueCGPointType, &p2);
                AXUIElementSetAttributeValue(win, kAXPositionAttribute, mv);
                CFRelease(mv);
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
                AXUIElementSetAttributeValue(win, kAXPositionAttribute, pv);
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
                printf("  notifications: %s, refcon %s\n", nnote ? "some" : "none",
                    nnote ? (goodref ? "right" : "wrong") : "-");
                err = AXObserverRemoveNotification(ob, win, kAXMovedNotification);
                printf("  AXMoved removed: err %d\n", err);
                CFRelease(ob);
            }
        }
        names = NULL;
        err = AXUIElementCopyActionNames(win, &names);
        printf("  actions: err %d, %s\n", err, names && CFArrayGetCount(names) ? "some" : "none");
        if (names) CFRelease(names);
        err = AXUIElementCopyElementAtPosition(app, pos.x + size.width / 2, pos.y + 5, &hit);
        printf("  element at the title bar: err %d, %s\n", err, hit ? "found" : "none");
        if (hit) {
            v = attr(hit, kAXRoleAttribute, NULL);
            printf("  its role: %s\n", v && CFGetTypeID(v) == CFStringGetTypeID() ? "a string" : "none");
            if (v) CFRelease(v);
            CFRelease(hit);
        }
        if (pv) CFRelease(pv);
        if (sv) CFRelease(sv);
        CFRelease(win);
    }
    v = attr(app, kAXMenuBarAttribute, &err);
    printf("menu bar: err %d, %s\n", err, v ? "an element" : "none");
    if (v) {
        CFTypeRef ch = attr(v, kAXChildrenAttribute, NULL);
        printf("  menus: %s\n", ch && CFArrayGetCount(ch) > 2 ? "several" : "few");
        if (ch && CFArrayGetCount(ch)) {
            CFTypeRef t = attr(CFArrayGetValueAtIndex(ch, 0), kAXTitleAttribute, NULL);
            pstr("first menu", t);
            if (t) CFRelease(t);
        }
        if (ch) CFRelease(ch);
        CFRelease(v);
    }
    sys = AXUIElementCreateSystemWide();
    v = attr(sys, kAXFocusedApplicationAttribute, &err);
    p2 = 0;
    if (v) AXUIElementGetPid(v, &p2);
    printf("system-wide focused application: err %d, %s\n", err,
        v ? (p2 > 0 ? "an application with a pid" : "an element") : "none");
    if (v) CFRelease(v);
    CFRelease(sys);
    CFRelease(app);
    return 0;
}
