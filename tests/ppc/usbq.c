/* usbq - USB devices through IOUSBLib (IOUSBDeviceInterface, IOUSBInterfaceInterface), as drivers of the time that live
   in an application reach them. For every device: what the interface answers against the registry, the device
   descriptor by a control request, by an asynchronous one, the configuration descriptor, its interfaces. The output
   does not depend on the devices; argv[1] = v lists them. gcc -arch ppc usbq.c -framework IOKit -framework
   CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <stdio.h>
#include <string.h>
static int bad, v, done;
static IOReturn ares;
static UInt32 alen;

static void cb(void *ref, IOReturn r, void *n) {
    if (ref != &done) bad++;
    ares = r;
    alen = (UInt32)(unsigned long)n;
    done = 1;
}

static long reg(io_service_t s, CFStringRef k) {
    long x = -1;
    CFNumberRef n = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
    if (n) {
        CFNumberGetValue(n, kCFNumberLongType, &x);
        CFRelease(n);
    }
    return x;
}

int main(int argc, char **argv) {
    io_iterator_t it, ii;
    io_service_t s, t;
    int nd = 0, nreq = 0, nas = 0, nif = 0, ncfg = 0, nopen = 0;
    v = argc > 1;
    if (v) setvbuf(stdout, 0, _IONBF, 0);
    printf("match %#x\n",
        IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOUSBDeviceClassName), &it));
    while ((s = IOIteratorNext(it))) {
        IOCFPlugInInterface **p = NULL;
        IOUSBDeviceInterface197 **d = NULL;
        SInt32 sc;
        IOReturn r;
        UInt16 vid = 0, pid = 0;
        UInt8 cl = 0, nc = 0, sp = 9;
        UInt32 loc = 0;
        UInt8 b[18];
        IOUSBDevRequest q;
        IOUSBConfigurationDescriptorPtr cd = NULL;
        CFRunLoopSourceRef src = NULL;
        IOUSBFindInterfaceRequest fr = {kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare,
            kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare};
        int k, sync;
        const UInt8 *e, *z;
        k = 0;
        if ((r = IOCreatePlugInInterfaceForService(s, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &p, &sc)) ||
            !p) {
            if (v) printf("plug-in %#x\n", r);
            IOObjectRelease(s);
            continue;
        }
        if ((*p)->QueryInterface(p, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID197), (LPVOID *)&d) || !d) {
            printf("no device interface\n");
            bad++;
            continue;
        }
        (*p)->Release(p);
        nd++;
        (*d)->GetDeviceVendor(d, &vid);
        (*d)->GetDeviceProduct(d, &pid);
        (*d)->GetDeviceClass(d, &cl);
        (*d)->GetNumberOfConfigurations(d, &nc);
        (*d)->GetLocationID(d, &loc);
        (*d)->GetDeviceSpeed(d, &sp);
        if (vid != (UInt16)reg(s, CFSTR("idVendor")) || pid != (UInt16)reg(s, CFSTR("idProduct")) ||
            loc != (UInt32)reg(s, CFSTR("locationID")) || sp > 4)
            bad++;
        if (v)
            printf("%04x:%04x class %d, %d configurations, at %08x, speed %d\n", vid, pid, cl, nc, (unsigned)loc, sp);
        /* (a disk or optical drive is left alone: its driver has it) */
        if (!(*d)->GetConfigurationDescriptorPtr(d, 0, &cd) && cd)
            for (e = (const UInt8 *)cd, z = e + USBToHostWord(cd->wTotalLength), k = 0; e < z && e[0]; e += e[0])
                if (e[1] == kUSBInterfaceDesc && e[5] == 8) k = 1;
        if (cd && k) {
            (*d)->Release(d);
            IOObjectRelease(s);
            continue;
        }
        r = (*d)->USBDeviceOpen(d);
        if (!r) nopen++;
        memset(b, 0, sizeof b);
        q.bmRequestType = USBmakebmRequestType(kUSBIn, kUSBStandard, kUSBDevice);
        q.bRequest = kUSBRqGetDescriptor;
        q.wValue = kUSBDeviceDesc << 8;
        q.wIndex = 0;
        q.wLength = 18;
        q.pData = b;
        q.wLenDone = 0;
        r = (*d)->DeviceRequest(d, &q);
        if (v)
            printf("  descriptor %#x, %u bytes, %04x:%04x\n", r, (unsigned)q.wLenDone, b[8] | b[9] << 8,
                b[10] | b[11] << 8);
        sync = !r;
        if (!r) {
            nreq++;
            if (q.wLenDone != 18 || (b[8] | b[9] << 8) != vid || (b[10] | b[11] << 8) != pid) bad++;
        }
        if (!(r = (*d)->CreateDeviceAsyncEventSource(d, &src)) && src) {
            CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
            memset(b, 0, sizeof b);
            q.wLenDone = 0;
            done = 0;
            if (!(r = (*d)->DeviceRequestAsync(d, &q, cb, &done))) {
                for (k = 0; k < 20 && !done; k++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, 1);
                if (!done)
                    bad += sync;
                else if (!ares) {
                    nas++;
                    if (alen != 18 || q.wLenDone != 18 || (b[8] | b[9] << 8) != vid) bad++;
                }
                if (v) printf("  asynchronous: %s %#x, %u bytes\n", done ? "called" : "never", ares, (unsigned)alen);
            } else if (v)
                printf("  asynchronous %#x\n", r);
        } else {
            bad++;
            if (v) printf("  source %#x\n", r);
        }
        cd = NULL;
        if (!(r = (*d)->GetConfigurationDescriptorPtr(d, 0, &cd)) && cd) {
            ncfg++;
            if (cd->bDescriptorType != kUSBConfDesc || USBToHostWord(cd->wTotalLength) < 9) bad++;
            if (v)
                printf(
                    "  configuration: %u bytes, %d interfaces\n", USBToHostWord(cd->wTotalLength), cd->bNumInterfaces);
        }
        if (!(*d)->CreateInterfaceIterator(d, &fr, &ii)) {
            while ((t = IOIteratorNext(ii))) {
                IOUSBInterfaceInterface220 **f = NULL;
                UInt8 fc = 0, fs = 0, num = 99, ne = 0;
                if (!IOCreatePlugInInterfaceForService(
                        t, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &p, &sc) &&
                    p) {
                    (*p)->QueryInterface(p, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID220), (LPVOID *)&f);
                    (*p)->Release(p);
                    if (!f)
                        bad++;
                    else {
                        UInt16 iv = 0;
                        IOUSBDescriptorHeader *h;
                        int n = 0;
                        io_service_t dev = 0;
                        (*f)->GetInterfaceClass(f, &fc);
                        (*f)->GetInterfaceSubClass(f, &fs);
                        (*f)->GetInterfaceNumber(f, &num);
                        (*f)->GetNumEndpoints(f, &ne);
                        (*f)->GetDeviceVendor(f, &iv);
                        (*f)->GetDevice(f, &dev);
                        nif++;
                        if (iv != vid || num != (UInt8)reg(t, CFSTR("bInterfaceNumber")) ||
                            fc != (UInt8)reg(t, CFSTR("bInterfaceClass")) || !dev)
                            bad++;
                        for (h = NULL; n < 50 && (h = (*f)->FindNextAssociatedDescriptor(f, h, kUSBAnyDesc)); n++);
                        if (v)
                            printf("  interface %d: class %d/%d, %d endpoints, %d descriptors\n", num, fc, fs, ne, n);
                        (*f)->Release(f);
                    }
                }
                IOObjectRelease(t);
            }
            IOObjectRelease(ii);
        }
        (*d)->USBDeviceClose(d);
        (*d)->Release(d);
        IOObjectRelease(s);
    }
    printf("%s, requests %s, asynchronous %s, configurations %s, interfaces %s\n", nd ? "devices" : "no devices",
        nreq ? "yes" : "no", nas ? "yes" : "no", ncfg ? "yes" : "no", nif ? "yes" : "no");
    if (v) printf("%d devices, %d opened\n", nd, nopen);
    printf("wrong %d\n", bad);
    return 0;
}
