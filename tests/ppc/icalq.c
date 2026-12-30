/* icalq: Image Capture's device list with no camera or scanner attached, as iPhoto asks for it: the list object,
   its property dictionary (keys), its child count, its first child (none), event notifications (both APIs),
   a property by type; synchronous calls, then ICAGetDeviceList with a completion routine. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stddef.h>

static int g_done;
static OSErr g_err;
static int g_hasobj;

static void cb(ICAHeader *h) {
    (void)h;
}

static void done(ICAHeader *h) {
    g_done++;
    g_err = h->err;
    g_hasobj = ((ICAGetDeviceListPB *)h)->object != 0;
}

int main(void) {
    ICAGetDeviceListPB pb;
    OSErr e;
    setvbuf(stdout, 0, _IONBF, 0);
    printf(
        "layout: list.object %ld; dict.object %ld theDict %ld; count.count %ld; nth.index %ld child %ld info %ld; reg.events %ld proc %ld opts %ld; type.type %ld prop %ld\n",
        (long)offsetof(ICAGetDeviceListPB, object), (long)offsetof(ICACopyObjectPropertyDictionaryPB, object),
        (long)offsetof(ICACopyObjectPropertyDictionaryPB, theDict), (long)offsetof(ICAGetChildCountPB, count),
        (long)offsetof(ICAGetNthChildPB, index), (long)offsetof(ICAGetNthChildPB, childObject),
        (long)offsetof(ICAGetNthChildPB, childInfo),
        (long)offsetof(ICARegisterForEventNotificationPB, eventsOfInterest),
        (long)offsetof(ICARegisterForEventNotificationPB, notificationProc),
        (long)offsetof(ICARegisterForEventNotificationPB, options),
        (long)offsetof(ICAGetPropertyByTypePB, propertyType), (long)offsetof(ICAGetPropertyByTypePB, property));
    memset(&pb, 0, sizeof pb);
    e = ICAGetDeviceList(&pb, 0);
    printf("ICAGetDeviceList %d, header err %d, object %s\n", e, pb.header.err, pb.object ? "yes" : "no");
    if (e) return 0;
    {
        ICACopyObjectPropertyDictionaryPB dp;
        CFDictionaryRef d = 0;
        memset(&dp, 0, sizeof dp);
        dp.object = pb.object;
        dp.theDict = &d;
        e = ICACopyObjectPropertyDictionary(&dp, 0);
        printf("property dictionary %d, header err %d, %s\n", e, dp.header.err, d ? "got" : "none");
        if (d) {
            CFIndex n = CFDictionaryGetCount(d), i;
            const void *k[32], *v[32];
            CFDictionaryGetKeysAndValues(d, k, v);
            printf("  %ld keys\n", (long)n);
            for (i = 0; i < n && i < 32; i++) {
                char kb[128] = "?";
                CFStringGetCString(k[i], kb, sizeof kb, kCFStringEncodingUTF8);
                if (CFGetTypeID(v[i]) == CFArrayGetTypeID())
                    printf("  %s: array of %ld\n", kb, (long)CFArrayGetCount(v[i]));
                else if (CFGetTypeID(v[i]) == CFNumberGetTypeID()) {
                    long long x = 0;
                    CFNumberGetValue(v[i], kCFNumberLongLongType, &x);
                    printf("  %s: number %s\n", kb, x ? "nonzero" : "0");
                } else if (CFGetTypeID(v[i]) == CFStringGetTypeID()) {
                    char vb[128] = "?";
                    CFStringGetCString(v[i], vb, sizeof vb, kCFStringEncodingUTF8);
                    printf("  %s: string %s\n", kb, vb);
                } else
                    printf(
                        "  %s: type %ld\n", kb, (long)CFGetTypeID(v[i]) == (long)CFDictionaryGetTypeID() ? -1L : -2L);
            }
            CFRelease(d);
        }
    }
    {
        ICAGetChildCountPB cp;
        memset(&cp, 0, sizeof cp);
        cp.object = pb.object;
        cp.count = 77;
        e = ICAGetChildCount(&cp, 0);
        printf("child count %d, header err %d, count %lu\n", e, cp.header.err, (unsigned long)cp.count);
    }
    {
        ICAGetNthChildPB np;
        memset(&np, 0, sizeof np);
        np.parentObject = pb.object;
        np.index = 0;
        e = ICAGetNthChild(&np, 0);
        printf("first child %d, header err %d, child %s\n", e, np.header.err, np.childObject ? "yes" : "no");
    }
    {
        ICARegisterForEventNotificationPB rp;
        CFStringRef evs[2] = {kICANotificationTypeDeviceAdded, kICANotificationTypeDeviceRemoved};
        CFArrayRef ev = CFArrayCreate(0, (const void **)evs, 2, &kCFTypeArrayCallBacks);
        memset(&rp, 0, sizeof rp);
        rp.objectOfInterest = pb.object;
        rp.eventsOfInterest = ev;
        rp.notificationProc = (ICANotification)cb;
        e = ICARegisterForEventNotification(&rp, 0);
        printf("register (10.5 API) %d, header err %d\n", e, rp.header.err);
        CFRelease(ev);
    }
    {
        ICARegisterEventNotificationPB op;
        memset(&op, 0, sizeof op);
        op.object = pb.object;
        op.notifyType = kICAEventDeviceAdded;
        op.notifyProc = (ICACompletion)cb;
        e = ICARegisterEventNotification(&op, 0);
        printf("register (old API) %d, header err %d\n", e, op.header.err);
    }
    {
        ICAGetPropertyByTypePB tp;
        memset(&tp, 0, sizeof tp);
        tp.object = pb.object;
        tp.propertyType = 'ifil';
        e = ICAGetPropertyByType(&tp, 0);
        printf("property by type %d, header err %d, property %s\n", e, tp.header.err, tp.property ? "yes" : "no");
    }
    {
        ICAGetDeviceListPB ap;
        memset(&ap, 0, sizeof ap);
        e = ICAGetDeviceList(&ap, (ICACompletion)done);
        printf("async ICAGetDeviceList %d, completed at once %d\n", e, g_done);
        {
            int i;
            for (i = 0; i < 50 && !g_done; i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, true);
        }
        printf("async completion %d, err %d, object %s\n", g_done, g_err, g_hasobj ? "yes" : "no");
    }
    return 0;
}
