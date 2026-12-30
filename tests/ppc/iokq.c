/* iokq: IOKit queries apps make - the registry root and platform expert (model, serial-free), power sources,
   matching USB / HID / display / network services (as "some"/"none"), IOHIDManager device set, the main display's
   IODisplayConnect info dictionary, IOPMAssertion create/release. gcc -arch ppc -o iokq iokq.c -framework IOKit
   -framework CoreFoundation -framework ApplicationServices */
#include <IOKit/IOKitLib.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static const char *count(const char *cls) {
    io_iterator_t it;
    io_object_t o;
    int n = 0;
    if (IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(cls), &it)) return "error";
    while ((o = IOIteratorNext(it))) {
        n++;
        IOObjectRelease(o);
    }
    IOObjectRelease(it);
    return n ? "some" : "none";
}

int main(void) {
    io_registry_entry_t root = IORegistryGetRootEntry(kIOMasterPortDefault),
                        pe = IOServiceGetMatchingService(
                            kIOMasterPortDefault, IOServiceMatching("IOPlatformExpertDevice"));
    CFTypeRef model = pe ? IORegistryEntryCreateCFProperty(pe, CFSTR("model"), 0, 0) : 0;
    printf("root %s platform expert %s model %s\n", root ? "yes" : "no", pe ? "yes" : "no", model ? "set" : "none");
    {
        CFNumberRef t = IORegistryEntryCreateCFProperty(root, CFSTR("OSKernelCPUType"), 0, 0),
                    u = IORegistryEntryCreateCFProperty(root, CFSTR("OSKernelCPUSubtype"), 0, 0);
        int a = 0, b = 0;
        CFMutableDictionaryRef d = 0;
        IORegistryEntryCreateCFProperties(root, &d, 0, 0);
        if (t) CFNumberGetValue(t, kCFNumberIntType, &a);
        if (u) CFNumberGetValue(u, kCFNumberIntType, &b);
        printf("kernel cpu %d %d, same in all properties %s\n", a, b,
            d && t && CFDictionaryGetValue(d, CFSTR("OSKernelCPUType")) &&
                    CFEqual(t, CFDictionaryGetValue(d, CFSTR("OSKernelCPUType")))
                ? "yes"
                : "no");
    }
    {
        CFTypeRef ps = IOPSCopyPowerSourcesInfo();
        CFArrayRef l = ps ? IOPSCopyPowerSourcesList(ps) : 0;
        printf("power sources info %s list %s\n", ps ? "yes" : "no", l ? "yes" : "no");
    }
    printf("IOUSBDevice %s IOHIDDevice %s IODisplayConnect %s IONetworkInterface %s IOMedia %s\n", count("IOUSBDevice"),
        count("IOHIDDevice"), count("IODisplayConnect"), count("IONetworkInterface"), count("IOMedia"));
    {
        IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, 0);
        CFSetRef s;
        IOHIDManagerSetDeviceMatching(m, NULL);
        printf("hid manager open %d", IOHIDManagerOpen(m, 0));
        s = IOHIDManagerCopyDevices(m);
        printf(" devices %s\n", s && CFSetGetCount(s) ? "some" : "none");
    }
    {
        io_service_t d = CGDisplayIOServicePort(CGMainDisplayID());
        CFDictionaryRef info = IODisplayCreateInfoDictionary(d, kIODisplayOnlyPreferredName),
                        nm = info ? CFDictionaryGetValue(info, CFSTR(kDisplayProductName)) : 0;
        printf("display service %s\n", d ? "yes" : "no");
        printf("display info %s product name %s vendor %s\n", info ? "yes" : "no",
            nm && CFGetTypeID(nm) == CFDictionaryGetTypeID() && CFDictionaryGetCount(nm) ? "yes" : "no",
            info && CFDictionaryGetValue(info, CFSTR(kDisplayVendorID)) ? "yes" : "no");
    }
    {
        IOPMAssertionID a = 0;
        IOReturn r = IOPMAssertionCreate(kIOPMAssertionTypeNoDisplaySleep, kIOPMAssertionLevelOn, &a);
        printf("pm assertion %d release %d\n", r, a ? IOPMAssertionRelease(a) : -1);
    }
    return 0;
}
