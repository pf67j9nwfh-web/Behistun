// mbspy.c: a dylib that logs how AppKit publishes its menu bar on this macOS (SLSTransactionSetMenuBars,
// SLSTransactionSetMenuBarCompanionWindow, SLSSetMenuBars), with the arguments that look like CF objects.
// clang -dynamiclib -o mbspy.dylib mbspy.c -framework CoreFoundation -F/System/Library/PrivateFrameworks -framework
// SkyLight DYLD_INSERT_LIBRARIES=./mbspy.dylib ./winapp
#include <CoreFoundation/CoreFoundation.h>
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdint.h>
extern int SLSSetMenuBars(int, CFArrayRef, CFDictionaryRef, uint32_t);
extern int SLSTransactionSetMenuBars(void *, void *, void *, void *, void *);
extern int SLSTransactionSetMenuBarCompanionWindow(void *, void *, void *, void *);
extern int SLSGetWindowTags(int, uint32_t, uint64_t *, int);

static void show(const char *what, void *p) {
    if (p && malloc_zone_from_ptr(p)) {
        fprintf(stderr, "[mbspy]   %s %p:\n", what, p);
        CFShow((CFTypeRef)p);
    } else
        fprintf(stderr, "[mbspy]   %s %p (not a heap object)\n", what, p);
}

static int my_SLSSetMenuBars(int cid, CFArrayRef bars, CFDictionaryRef props, uint32_t disp) {
    fprintf(stderr, "[mbspy] SLSSetMenuBars(cid %d, display %u)\n", cid, disp);
    show("bars", (void *)bars);
    show("props", (void *)props);
    return SLSSetMenuBars(cid, bars, props, disp);
}

static int my_SLSTransactionSetMenuBars(void *t, void *a, void *b, void *c, void *d) {
    fprintf(stderr, "[mbspy] SLSTransactionSetMenuBars(%p, %p, %p, %p, %p)\n", t, a, b, c, d);
    show("arg1", a);
    show("arg2", b);
    show("arg3", c);
    return SLSTransactionSetMenuBars(t, a, b, c, d);
}

static int my_SLSTransactionSetMenuBarCompanionWindow(void *t, void *a, void *b, void *c) {
    fprintf(stderr, "[mbspy] SLSTransactionSetMenuBarCompanionWindow(%p, %p, %p, %p)\n", t, a, b, c);
    return SLSTransactionSetMenuBarCompanionWindow(t, a, b, c);
}

__attribute__((constructor)) static void hello(void) {
    fprintf(stderr, "[mbspy] loaded\n");
}

__attribute__((used)) static struct {
    const void *rep, *orig;
} interposers[] __attribute__((section("__DATA,__interpose"))) = {
    {(const void *)my_SLSSetMenuBars, (const void *)SLSSetMenuBars},
    {(const void *)my_SLSTransactionSetMenuBars, (const void *)SLSTransactionSetMenuBars},
    {(const void *)my_SLSTransactionSetMenuBarCompanionWindow, (const void *)SLSTransactionSetMenuBarCompanionWindow},
};
