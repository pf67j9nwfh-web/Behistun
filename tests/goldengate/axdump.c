/* axdump PID [DEPTH]: walk an app's accessibility tree (AXChildren, also AXMenuBar) the way VoiceOver and
   inspectors do, and report how many elements, the roles seen, errors, and the time taken.
   clang -o axdump axdump.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static int g_n, g_err, g_maxdepth;
static CFMutableDictionaryRef g_roles;

static void walk(AXUIElementRef e, int depth) {
    CFTypeRef role = NULL, kids = NULL, title = NULL, pos = NULL;
    g_n++;
    if (AXUIElementCopyAttributeValue(e, kAXRoleAttribute, &role)) g_err++;
    if (role) {
        long c = 0;
        CFNumberRef n = CFDictionaryGetValue(g_roles, role);
        if (n) CFNumberGetValue(n, kCFNumberLongType, &c);
        c++;
        n = CFNumberCreate(NULL, kCFNumberLongType, &c);
        CFDictionarySetValue(g_roles, role, n);
        CFRelease(n);
    }
    AXUIElementCopyAttributeValue(e, kAXTitleAttribute, &title);
    AXUIElementCopyAttributeValue(e, kAXPositionAttribute, &pos);
    if (depth < g_maxdepth && !AXUIElementCopyAttributeValue(e, kAXChildrenAttribute, &kids) && kids &&
        CFGetTypeID(kids) == CFArrayGetTypeID()) {
        CFIndex i, n = CFArrayGetCount(kids);
        for (i = 0; i < n && g_n < 5000; i++) walk((AXUIElementRef)CFArrayGetValueAtIndex(kids, i), depth + 1);
    }
    if (kids) CFRelease(kids);
    if (role) CFRelease(role);
    if (title) CFRelease(title);
    if (pos) CFRelease(pos);
}

static void pr(const void *k, const void *v, void *ctx) {
    char b[64];
    long c;
    CFStringGetCString(k, b, sizeof b, kCFStringEncodingUTF8);
    CFNumberGetValue(v, kCFNumberLongType, &c);
    printf(" %s:%ld", b, c);
}

int main(int argc, char **argv) {
    pid_t pid = atoi(argv[1]);
    struct timespec t0, t1;
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    g_maxdepth = argc > 2 ? atoi(argv[2]) : 12;
    g_roles = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    walk(app, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("elements %d, role errors %d, %.2f s (%.1f ms each)\nroles:", g_n, g_err,
        (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9,
        ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / (g_n ? g_n : 1));
    CFDictionaryApplyFunction(g_roles, pr, NULL);
    printf("\n");
    return 0;
}
