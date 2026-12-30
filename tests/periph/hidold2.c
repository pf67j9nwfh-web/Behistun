/* hidold2.c - the old IOHIDLib interfaces on whatever HID device there is (not only a keyboard): open,
   every input element's value, a queue on them with a run loop source and a callout, the removal and
   interrupt report callbacks set, getNextEvent, close. For machines without a keyboard device (a VM).
   Build: gcc -arch ppc -mmacosx-version-min=10.4 -o hidold2 hidold2.c -framework IOKit -framework CoreFoundation */
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static int ok_all = 1;

static void res(const char *n, int ok, const char *s) {
    printf("RESULT %s %s %s\n", n, ok ? "PASS" : "FAIL", s);
    fflush(stdout);
    if (!ok) ok_all = 0;
}

static long dnum(CFDictionaryRef d, const char *k) {
    long v = -1;
    CFStringRef s = CFStringCreateWithCString(NULL, k, kCFStringEncodingUTF8);
    CFTypeRef n = CFDictionaryGetValue(d, s);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)n, kCFNumberLongType, &v);
    CFRelease(s);
    return v;
}

static void removed(void *t, IOReturn r, void *rc, void *s) {
    (void)t;
    (void)r;
    (void)rc;
    (void)s;
    printf("  removed\n");
}

static int g_callouts;

static void callout(void *t, IOReturn r, void *rc, void *s) {
    (void)r;
    (void)s;
    if (t == (void *)0x1111 && rc == (void *)0x2222) g_callouts++;
}

static void report(void *t, IOReturn r, void *rc, void *s, UInt32 n) {
    (void)t;
    (void)r;
    (void)rc;
    (void)s;
    (void)n;
}

int main(void) {
    io_iterator_t it = 0;
    io_service_t s;
    char b[256];
    IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey), &it);
    if (!(s = IOIteratorNext(it))) {
        res("device", 0, "no HID device");
        return 1;
    }
    {
        IOCFPlugInInterface **p = NULL;
        SInt32 score = 0;
        IOHIDDeviceInterface122 **d = NULL;
        CFArrayRef els = NULL;
        CFIndex i;
        IOReturn e = IOCreatePlugInInterfaceForService(
                     s, kIOHIDDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &p, &score),
                 oe, re, ie;
        int nin = 0, nget = 0, nadd = 0;
        IOHIDQueueInterface **q;
        CFRunLoopSourceRef src = NULL;
        static char rbuf[64];
        IOHIDElementCookie first = 0;
        if (e || !p || (*p)->QueryInterface(p, CFUUIDGetUUIDBytes(kIOHIDDeviceInterfaceID122), (LPVOID *)&d) || !d) {
            res("device", 0, "no interface");
            return 1;
        }
        (*p)->Release(p);
        oe = (*d)->open(d, 0);
        re = (*d)->setRemovalCallback(d, removed, NULL, NULL);
        ie = (*d)->setInterruptReportHandlerCallback(d, rbuf, sizeof rbuf, report, NULL, NULL);
        (*d)->copyMatchingElements(d, NULL, &els);
        q = (*d)->allocQueue(d);
        if (q) (*q)->create(q, 0, 32);
        for (i = 0; els && i < CFArrayGetCount(els); i++) {
            CFDictionaryRef el = (CFDictionaryRef)CFArrayGetValueAtIndex(els, i);
            long t = dnum(el, kIOHIDElementTypeKey), ck = dnum(el, kIOHIDElementCookieKey);
            IOHIDEventStruct ev;
            if (t != kIOHIDElementTypeInput_Misc && t != kIOHIDElementTypeInput_Button &&
                t != kIOHIDElementTypeInput_Axis)
                continue;
            nin++;
            memset(&ev, 0xee, sizeof ev);
            if (!(*d)->getElementValue(d, (IOHIDElementCookie)ck, &ev) && ev.elementCookie == (IOHIDElementCookie)ck)
                nget++;
            if (q && !(*q)->addElement(q, (IOHIDElementCookie)ck, 0)) {
                nadd++;
                if (!first) first = (IOHIDElementCookie)ck;
            }
        }
        snprintf(b, sizeof b, "open 0x%x, removal 0x%x, report handler 0x%x, %d input elements, %d values, %d queued",
            oe, re, ie, nin, nget, nadd);
        res("device", !oe && !re && nin > 0 && nget == nin, b);
        if (q) {
            IOReturn se, ce, ne;
            AbsoluteTime z = {0, 0};
            IOHIDEventStruct ev;
            IOHIDCallbackFunction gcb = NULL;
            void *gt = NULL, *gr = NULL;
            se = (*q)->createAsyncEventSource(q, &src);
            if (src) CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
            ce = (*q)->setEventCallout(q, callout, (void *)0x1111, (void *)0x2222);
            (*q)->getEventCallout(q, &gcb, &gt, &gr);
            (*q)->start(q);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
            ne = (*q)->getNextEvent(q, &ev, z, 0);
            snprintf(b, sizeof b,
                "source 0x%x %s, callout 0x%x (back %d), has first %d, next 0x%x (underrun when idle), callouts %d", se,
                src ? "yes" : "no", ce, gcb == callout && gt == (void *)0x1111 && gr == (void *)0x2222,
                first ? (*q)->hasElement(q, first) : -1, ne, g_callouts);
            res("queue",
                !se && src && !ce && gcb == callout && (!first || (*q)->hasElement(q, first)) &&
                    (ne == kIOReturnUnderrun || ne == 0),
                b);
            (*q)->stop(q);
            if (src) CFRunLoopRemoveSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
            (*q)->dispose(q);
            (*q)->Release(q);
        } else
            res("queue", 0, "allocQueue failed");
        if (els) CFRelease(els);
        (*d)->close(d);
        (*d)->Release(d);
    }
    IOObjectRelease(s);
    return ok_all ? 0 : 1;
}
