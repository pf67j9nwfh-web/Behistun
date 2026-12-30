/* axobs PID SECONDS: list a few attributes of the app's front window and watch its accessibility notifications
   (window moved / resized / created, focus changes, title changes) while something else moves the window.
   clang -o axobs axobs.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>

static void cb(AXObserverRef o, AXUIElementRef e, CFStringRef n, void *ud) {
    char b[128] = "";
    CFStringGetCString(n, b, sizeof b, kCFStringEncodingUTF8);
    CFTypeRef role = NULL;
    char rb[64] = "";
    if (!AXUIElementCopyAttributeValue(e, kAXRoleAttribute, &role) && role) {
        CFStringGetCString(role, rb, sizeof rb, kCFStringEncodingUTF8);
        CFRelease(role);
    }
    printf("notification %s on %s\n", b, rb);
    fflush(stdout);
}

int main(int argc, char **argv) {
    pid_t pid = atoi(argv[1]);
    double secs = argc > 2 ? atof(argv[2]) : 10;
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    AXObserverRef obs;
    AXError e;
    CFStringRef ns[] = {kAXWindowMovedNotification, kAXWindowResizedNotification, kAXWindowCreatedNotification,
        kAXFocusedWindowChangedNotification, kAXFocusedUIElementChangedNotification, kAXTitleChangedNotification,
        kAXMainWindowChangedNotification, kAXUIElementDestroyedNotification, kAXMenuOpenedNotification};
    int i;
    printf("trusted %d\n", AXIsProcessTrusted());
    e = AXObserverCreate(pid, cb, &obs);
    printf("observer %d\n", e);
    for (i = 0; i < (int)(sizeof ns / sizeof ns[0]); i++) {
        char b[96];
        CFStringGetCString(ns[i], b, sizeof b, kCFStringEncodingUTF8);
        e = AXObserverAddNotification(obs, app, ns[i], NULL);
        printf("add %s: %d\n", b, e);
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(obs), kCFRunLoopDefaultMode);
    fflush(stdout);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, false);
    printf("done\n");
    return 0;
}
