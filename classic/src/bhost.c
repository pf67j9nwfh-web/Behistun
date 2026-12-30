/* The Classic Environment under Behistun: loaded into TruBlueEnvironment beside the shim (tbeshim.c), it stands in for
   what Mac OS X 10.4 on a PowerPC Mac had and Behistun's 10.6 userland has not. ppcx runs Mac OS 9
   itself (translator/src/bluebox.c). */
#include <CoreServices/CoreServices.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <IOKit/IOKitLib.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if_dl.h>
extern void sys_icache_invalidate(void *, size_t);
#define LOG(...) fprintf(stderr, "[bhost] " __VA_ARGS__)
#define INTERPOSE(n, o)                   \
    __attribute__((used)) static struct { \
        const void *a, *b;                \
    } _ip_##o __attribute__((section("__DATA,__interpose"))) = {(const void *)&n, (const void *)&o};

/* root is only needed for kernel features that ppcx has for everyone */
static int my_seteuid(uid_t u) {
    return u && geteuid() != u ? seteuid(u) : 0;
}

static kern_return_t my_wire(host_priv_t h, vm_map_t t, vm_address_t a, vm_size_t n, vm_prot_t p) {
    return 0;
}
INTERPOSE(my_seteuid, seteuid)
INTERPOSE(my_wire, vm_wire)

/* The device tree of a PowerPC Mac, as far as TruBlueEnvironment reads it: with a G3, or with a G4 and AltiVec. */
static int emulates_g4(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("CLASSIC_G4");
        v = e && atoi(e);
    }
    return v;
}

enum { F_CPUS = 0x00f0cc01, F_CPU, F_ROOT, F_ALIAS, F_ENET, F_IT0, F_IT1 };

static io_registry_entry_t my_from_path(mach_port_t m, const io_string_t p) {
    if (!strcmp(p, "IODeviceTree:/cpus")) return F_CPUS;
    if (!strcmp(p, "IODeviceTree:/")) return F_ROOT;
    if (!strcmp(p, "IODeviceTree:/aliases")) return F_ALIAS;
    if (!strcmp(p, "IODeviceTree:/classic-enet")) return F_ENET;
    return IORegistryEntryFromPath(m, p);
}

static int it_pos;

static kern_return_t my_children(io_registry_entry_t e, const io_name_t pl, io_iterator_t *it) {
    if (e != F_CPUS) return IORegistryEntryGetChildIterator(e, pl, it);
    it_pos = 0;
    *it = F_IT0;
    return 0;
}

static io_object_t my_next(io_iterator_t it) {
    return it != F_IT0 ? IOIteratorNext(it) : it_pos++ ? 0 : F_CPU;
}

static kern_return_t my_release(io_object_t o) {
    return o >= F_CPUS && o <= F_IT1 ? 0 : IOObjectRelease(o);
}

static kern_return_t my_name(io_registry_entry_t e, io_name_t n) {
    if (e != F_CPU) return IORegistryEntryGetName(e, n);
    strcpy(n, emulates_g4() ? "PowerPC,G4" : "PowerPC,G3");
    return 0;
}

/* Stands in for IORegistryEntryCreateCFProperty: answers for the entries of the PowerPC Mac made up here
   (processor, model, network card), and asks macOS about all others. */
static CFTypeRef my_prop(io_registry_entry_t e, CFStringRef k, CFAllocatorRef a, IOOptionBits o) {
    static const struct {
        const char *n;
        UInt32 v;
    } cpu[] = {{"cpu-version", 0x00082214}, {"clock-frequency", 1000000000}, {"bus-frequency", 100000000},
        {"timebase-frequency", 1000000000}, {"d-cache-size", 0x8000}, {"i-cache-size", 0x8000},
        {"reservation-granule-size", 32}, {"i-cache-block-size", 32}, {"d-cache-block-size", 32},
        {"i-cache-line-size", 32}, {"d-cache-line-size", 32}, {"i-cache-sets", 128}, {"d-cache-sets", 128},
        {"tlb-size", 128}, {"tlb-sets", 64}, {"dcbz", 32}, {0, 0}};

    char n[64] = "";
    int i;
    if (e < F_CPUS || e > F_IT1) return IORegistryEntryCreateCFProperty(e, k, a, o);
    CFStringGetCString(k, n, sizeof n, kCFStringEncodingUTF8);
    if (e == F_CPU) {
        if (!strcmp(n, "device_type")) return CFDataCreate(0, (UInt8 *)"cpu", 4);
        if (emulates_g4() && !strcmp(n, "altivec")) return CFDataCreate(0, (UInt8 *)"", 0);
        if (emulates_g4() && !strcmp(n, "cpu-version")) {
            UInt32 v = 0x000c0209;
            return CFDataCreate(0, (UInt8 *)&v, 4);
        }
        for (i = 0; cpu[i].n; i++)
            if (!strcmp(n, cpu[i].n)) return CFDataCreate(0, (UInt8 *)&cpu[i].v, 4);
    }
    if (e == F_ROOT && !strcmp(n, "compatible"))
        return CFDataCreate(0, (UInt8 *)"PowerBook5,8\0MacRISC\0MacRISC2\0Power Macintosh", 46);
    if (e == F_ALIAS && !strcmp(n, "enet")) return CFDataCreate(0, (UInt8 *)"/classic-enet", 14);
    if (e == F_ENET && !strcmp(n, "local-mac-address")) {
        struct ifaddrs *l, *p;
        UInt8 mac[6] = {2, 0, 0, 0, 0, 1};
        if (!getifaddrs(&l)) {
            for (p = l; p; p = p->ifa_next)
                if (!strcmp(p->ifa_name, "en0") && p->ifa_addr && p->ifa_addr->sa_family == AF_LINK)
                    memcpy(mac, LLADDR((struct sockaddr_dl *)p->ifa_addr), 6);
            freeifaddrs(l);
        }
        return CFDataCreate(0, mac, 6);
    }
    return 0;
}
INTERPOSE(my_from_path, IORegistryEntryFromPath)
INTERPOSE(my_children, IORegistryEntryGetChildIterator)
INTERPOSE(my_next, IOIteratorNext)
INTERPOSE(my_release, IOObjectRelease)
INTERPOSE(my_name, IORegistryEntryGetName)
INTERPOSE(my_prop, IORegistryEntryCreateCFProperty)

#include "sysfolder.h"

/* for the shim, which also asks for this name to know that Mac OS X is 10.6 without its Classic: 1 and the part of a
   picture that has changed since the last time, or 0. r: where to look (left, top, right, bottom; bytes and rows), and
   the answer */
__attribute__((visibility("default"))) int classic_picture_diff(
    void *base, UInt32 rowbytes, UInt32 width, UInt32 height, UInt32 *r) {
    /* as many as tbeshim.c's CL_NDISP */
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

    static struct {
        char *base, *was;
        UInt32 rb, w, h;
    } s[16];

    static int turn;
    UInt32 y, x0 = ~0U, x1 = 0, y0 = ~0U, y1 = 0;
    int i;
    if (r[2] > width) r[2] = width;
    if (r[3] > height) r[3] = height;
    if (r[0] >= r[2] || r[1] >= r[3]) return 0;
    pthread_mutex_lock(&m);
    for (i = 0; i < 16 && s[i].base != base; i++);
    if (i == 16 || s[i].rb != rowbytes || s[i].w != width || s[i].h != height) { /* a new picture: all of it */
        if (i == 16) i = turn++ & 15;
        free(s[i].was);
        s[i].base = 0;
        s[i].was = malloc(width * height);
        if (!s[i].was) {
            pthread_mutex_unlock(&m);
            return 1;
        }
        s[i].base = base;
        s[i].rb = rowbytes;
        s[i].w = width;
        s[i].h = height;
        for (y = 0; y < height; y++) memcpy(s[i].was + y * width, (char *)base + y * rowbytes, width);
        r[0] = r[1] = 0;
        r[2] = width;
        r[3] = height;
        pthread_mutex_unlock(&m);
        return 1;
    }
    for (y = r[1]; y < r[3]; y++) {
        char *a = (char *)base + y * rowbytes, *b = s[i].was + y * width;
        UInt32 l = r[0], e = r[2];
        if (!memcmp(a + l, b + l, e - l)) continue;
        while (l < e && a[l] == b[l]) l++;
        while (e > l && a[e - 1] == b[e - 1]) e--;
        memcpy(b + l, a + l, e - l); /* what is drawn meanwhile is found the next time */
        if (l < x0) x0 = l;
        if (e > x1) x1 = e;
        if (y0 == ~0U) y0 = y;
        y1 = y + 1;
    }
    pthread_mutex_unlock(&m);
    if (!y1) return 0;
    r[0] = x0;
    r[1] = y0;
    r[2] = x1;
    r[3] = y1;
    return 1;
}

__attribute__((constructor)) static void init(void) {
    kern_return_t e;
    if (*(UInt32 *)0x5e00aaac != 0x38006005) return; /* not TruBlueEnvironment */
    if ((e = vm_protect(mach_task_self(), 0x5e002000, 0x80000, 0, 7))) {
        LOG("vm_protect: %x\n", e);
        exit(1);
    }
    /* no Classic Startup window yet: "Update" the System Folder without asking */
    *(UInt32 *)0x5e015294 = 0x38000001;
    sys_icache_invalidate((void *)0x5e015294, 4);
    system_folder();
    unsetenv("DYLD_INSERT_LIBRARIES"); /* not for the Mac OS X programs that Mac OS 9 opens */
}

/* found by name (tbepatch.py makes these imports dynamic): gone in 10.6 */
__attribute__((visibility("default"))) long _FSSetBlueBoxVolume(long v) {
    return 0;
}

__attribute__((visibility("default"))) long CPLAddPrinterToClassic(long a, long b, long c, long d) {
    void *pc = dlopen(
        "/System/Library/Frameworks/ApplicationServices.framework/Frameworks/PrintCore.framework/PrintCore", RTLD_LAZY);
    void (*ch)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "classic_choose_driver");
    long (*o)(long, long, long, long) = pc ? (long (*)(long, long, long, long))dlsym(pc, "CPLAddPrinterToClassic") : 0,
                                (*f)(long) = (long (*)(long))dlsym(RTLD_DEFAULT, "classic_add_printer"), r;
    if (o == CPLAddPrinterToClassic) o = 0;
    r = o ? o(a, b, c, d) : f ? f(a) : -1;
    if (o) LOG("Mac OS 9 has a printer of Mac OS X (%ld)\n", r);
    if (ch) ch();
    return r;
}
