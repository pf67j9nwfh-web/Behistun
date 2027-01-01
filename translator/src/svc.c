/* svc.c - system services for the PowerPC apps, answered by this Mac's own (ppcx's port of liboah's
   oah_sc.h, oah_kc.h and the double-click time fix in oah_gtrace.h).

   10.6's PowerPC frameworks talk to daemons in 10.6's protocols, which this Mac's no longer speak:
     - SystemConfiguration: SCDynamicStoreCreate returned NULL and every store call failed with
       kSCStatusNoStoreServer, so apps saw no computer name, no network state, no console user.
       The store calls are answered with the native ones; the store handed to the guest is a proxy.
       Notification keys are accepted, run loop sources never fire (changes are not delivered).
     - Security: SecKeychainCopyDefault answered errSecNoDefaultKeychain (-25307) and nothing could
       be kept or found. The keychain calls apps use (default / open / create / lock / unlock /
       status / path, generic and internet passwords, item content and attributes, searches) are
       answered with the native ones. Item data is read and written by native/behistun-kc, a
       helper with a stable signature (what the items trust: ppcx's own changes with every build).
     - HIToolbox GetDblTime (and IOKit NXClickTime) answered 0: the 10.6 HID system's shared
       parameters do not exist here. Apps that time double clicks themselves (Entourage's message
       list) never saw one. Answered from the user's double-click setting.
   Keychain, item, search and store references handed to the guest are small guest CFData objects
   mapped to the native objects (the guest may retain and release them; ours are kept for the life
   of the process so that one is never reused). Data handed out is in guest malloc memory, freed by
   SecKeychainItemFreeContent / FreeAttributesAndData as usual.
   PPCX_NO_SCSTORE / PPCX_NO_KEYCHAIN / PPCX_NO_DBLTIMEFIX turn them off; PPCX_SCLOG / PPCX_KCLOG log. */
#include <pwd.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "ppcx.h"
#include <copyfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <Security/Security.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <CoreServices/CoreServices.h>
#include <dirent.h>
#include <sys/mount.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#include <time.h>
#include <sys/sysctl.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <dispatch/dispatch.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <ImageIO/ImageIO.h>
#include <AudioToolbox/AudioToolbox.h>

CFDictionaryRef SCDynamicStoreCopyDHCPInfo(SCDynamicStoreRef, CFStringRef); /* (not in every SDK's umbrella) */
#define P(a) ((a) ? GPTR(a) : NULL)

/* ---- guest helpers ---- */
static ga_t g_call(cpu_t *c, const char *lib, const char *sym, u32 *cache, int n, ga_t a0, ga_t a1, ga_t a2, ga_t a3) {
    ga_t a[4] = {a0, a1, a2, a3};
    if (!*cache) *cache = guest_sym(lib, sym);
    return *cache ? guest_call(c, *cache, n, a) : 0;
}

#define CF(sym, n, a0, a1, a2, a3)                                     \
    ({                                                                 \
        static u32 f_;                                                 \
        g_call(c, "CoreFoundation", "_" #sym, &f_, n, a0, a1, a2, a3); \
    })

static ga_t g_malloc(cpu_t *c, u32 n) {
    static u32 f;
    return g_call(c, "libSystem.B.dylib", "_malloc", &f, 1, gint(n ? n : 1), 0, 0, 0);
}

static void g_free(cpu_t *c, ga_t p) {
    static u32 f;
    if (p) g_call(c, "libSystem.B.dylib", "_free", &f, 1, p, 0, 0, 0);
}

static ga_t g_copy(cpu_t *c, const void *d, u32 n) { /* native bytes into guest malloc memory */
    ga_t p = g_malloc(c, n);
    if (p && n && d) memcpy(GPTR(p), d, n);
    return p;
}

static ga_t gcfdata(cpu_t *c, const void *d, u32 n) {
    u32 m = guest_scratch_mark();
    ga_t b = n ? g_copy(c, d, n) : 0, r;
    r = CF(CFDataCreate, 3, 0, b, gint(n), 0);
    g_free(c, b);
    guest_scratch_release(m);
    return r;
}

/* a native property list as a new guest one (through its XML) */
static ga_t gplist(cpu_t *c, CFTypeRef o) {
    CFDataRef x;
    ga_t d, r = 0;
    if (!o) return 0;
    if (CFGetTypeID(o) == CFStringGetTypeID()) return guest_cf_from_native(c, o);
    if (!(x = CFPropertyListCreateData(NULL, o, kCFPropertyListXMLFormat_v1_0, 0, NULL))) return 0;
    if ((d = gcfdata(c, CFDataGetBytePtr(x), (u32)CFDataGetLength(x)))) {
        r = CF(CFPropertyListCreateFromXMLData, 4, 0, d, 0, 0);
        guest_cf_release(c, d);
    }
    CFRelease(x);
    return r;
}

/* a guest property list as a native one (NULL for NULL) */
static CFPropertyListRef nplist(cpu_t *c, ga_t g) {
    ga_t d, p, n;
    CFPropertyListRef r = NULL;
    if (!g) return NULL;
    if (CF(CFGetTypeID, 1, g, 0, 0, 0) == CF(CFStringGetTypeID, 0, 0, 0, 0, 0)) return guest_cfstring_native(c, g);
    if (!(d = CF(CFPropertyListCreateXMLData, 2, 0, g, 0, 0))) return NULL;
    p = CF(CFDataGetBytePtr, 1, d, 0, 0, 0);
    n = CF(CFDataGetLength, 1, d, 0, 0, 0);
    if (p && n && mem_mapped(p, n)) {
        CFDataRef x = CFDataCreate(NULL, GPTR(p), n);
        if (x) {
            r = CFPropertyListCreateWithData(NULL, x, kCFPropertyListImmutable, NULL, NULL);
            CFRelease(x);
        }
    }
    guest_cf_release(c, d);
    return r;
}

static CFStringRef native_cfstring(cpu_t *c, ga_t g) {
    return g ? guest_cfstring_native(c, g) : NULL;
}

/* ---- guest proxies for native objects ---- */
static CFMutableDictionaryRef g_native_to_guest, g_guest_to_native;
static u32 g_serial = 0x4b430000u;
static pthread_mutex_t g_proxy_lock = PTHREAD_MUTEX_INITIALIZER;

static void px_init(void) {
    if (!g_native_to_guest) {
        CFDictionaryKeyCallBacks kcb = kCFTypeDictionaryKeyCallBacks;
        /* by identity */
        kcb.equal = NULL;
        kcb.hash = NULL;
        g_native_to_guest = CFDictionaryCreateMutable(NULL, 0, &kcb, NULL);
        g_guest_to_native = CFDictionaryCreateMutable(NULL, 0, NULL, &kCFTypeDictionaryValueCallBacks);
    }
}

static ga_t px_wrap(cpu_t *c, CFTypeRef n) {
    const void *v;
    u32 b[2];
    ga_t g;
    if (!n) return 0;
    pthread_mutex_lock(&g_proxy_lock);
    px_init();
    if (CFDictionaryGetValueIfPresent(g_native_to_guest, n, &v)) {
        pthread_mutex_unlock(&g_proxy_lock);
        return ga_of((uintptr_t)v);
    }
    b[0] = __builtin_bswap32(++g_serial);
    b[1] = __builtin_bswap32(0x6b637278);
    pthread_mutex_unlock(&g_proxy_lock);
    if (!(g = gcfdata(c, b, 8))) return 0;
    CF(CFRetain, 1, g, 0, 0, 0); /* ours: a released proxy is never reused */
    pthread_mutex_lock(&g_proxy_lock);
    if (CFDictionaryGetValueIfPresent(g_native_to_guest, n, &v))
        g = ga_of((uintptr_t)v);
    else {
        CFDictionarySetValue(g_native_to_guest, n, (const void *)(uintptr_t)g);
        CFDictionarySetValue(g_guest_to_native, (const void *)(uintptr_t)g, n);
    }
    pthread_mutex_unlock(&g_proxy_lock);
    return g;
}

static ga_t px_wrap_own(cpu_t *c, CFTypeRef n) { /* a Create / Copy result: with the caller's own retain */
    ga_t g = px_wrap(c, n);
    if (g) CF(CFRetain, 1, g, 0, 0, 0);
    return g;
}

static CFTypeRef px_unwrap(ga_t g) {
    CFTypeRef n = NULL;
    if (!g) return NULL;
    pthread_mutex_lock(&g_proxy_lock);
    if (g_guest_to_native) n = CFDictionaryGetValue(g_guest_to_native, (const void *)(uintptr_t)g);
    pthread_mutex_unlock(&g_proxy_lock);
    return n;
}

static void px_drop(ga_t g) {
    CFTypeRef n;
    pthread_mutex_lock(&g_proxy_lock);
    if (g_guest_to_native && (n = CFDictionaryGetValue(g_guest_to_native, (const void *)(uintptr_t)g))) {
        CFRetain(n);
        CFDictionaryRemoveValue(g_native_to_guest, n);
        CFDictionaryRemoveValue(g_guest_to_native, (const void *)(uintptr_t)g);
        pthread_mutex_unlock(&g_proxy_lock);
        CFRelease(n);
        return;
    }
    pthread_mutex_unlock(&g_proxy_lock);
}

static void px_rewrap(ga_t g, CFTypeRef n) {
    pthread_mutex_lock(&g_proxy_lock);
    px_init();
    CFDictionarySetValue(g_native_to_guest, n, (const void *)(uintptr_t)g);
    CFDictionarySetValue(g_guest_to_native, (const void *)(uintptr_t)g, n);
    pthread_mutex_unlock(&g_proxy_lock);
}

/* ---- double-click time ---- */
static double dbl_seconds(void) {
    static double s, at;
    double now = CFAbsoluteTimeGetCurrent();
    if (!s || now - at > 5) {
        CFPropertyListRef v =
            CFPreferencesCopyAppValue(CFSTR("com.apple.mouse.doubleClickThreshold"), kCFPreferencesAnyApplication);
        double d = 0.5;
        if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)v, kCFNumberDoubleType, &d);
        if (v) CFRelease(v);
        if (d < 0.1 || d > 5) d = 0.5;
        s = d;
        at = now;
    }
    return s;
}

int svc_dbl_on(void) {
    return !getenv("PPCX_NO_DBLTIMEFIX");
}

/* UInt32 GetDblTime(void), ticks */
void svc_fix_dbltime(cpu_t *c) {
    (void)c;
    hook_skip((u32)(dbl_seconds() * 60.0 + 0.5));
}

void svc_fix_nxclicktime(cpu_t *c) { /* double NXClickTime(NXEventHandle), seconds */
    double d = dbl_seconds();
    u64 u;
    memcpy(&u, &d, 8);
    c->fpr[1] = u;
    hook_skip(c->gpr[3]);
}

/* ---- SCDynamicStore ---- */
static int sc_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_SCLOG") ? 1 : 0;
    return v;
}

int svc_sc_on(void) {
    return !getenv("PPCX_NO_SCSTORE");
}

static SCDynamicStoreRef sc_store(ga_t g) {
    static SCDynamicStoreRef def;
    CFTypeRef n = px_unwrap(g);
    if (n && CFGetTypeID(n) == SCDynamicStoreGetTypeID()) return (SCDynamicStoreRef)n;
    if (!def) def = SCDynamicStoreCreate(NULL, CFSTR("ppcx"), NULL, NULL);
    return def;
}

static ga_t sc_dummy_source(cpu_t *c) { /* a guest run loop source that never fires */
    static u32 ctx;
    if (!ctx && !(ctx = (u32)mem_alloc(0, 0x1000, MEM_LOW))) return 0; /* CFRunLoopSourceContext, all zero */
    return CF(CFRunLoopSourceCreate, 3, 0, 0, ctx, 0);
}

enum {
    SC_CREATE,
    SC_CREATEOPT,
    SC_VALUE,
    SC_MULTIPLE,
    SC_KEYLIST,
    SC_COMPUTER,
    SC_LOCALHOST,
    SC_CONSOLE,
    SC_NOTIFYKEYS,
    SC_SOURCE,
    SC_ADDVALUE,
    SC_ADDTEMP,
    SC_SETVALUE,
    SC_REMOVE,
    SC_NOTIFYVALUE,
    SC_TOUCH,
    SC_SETMULTI,
    SC_NOTIFIED,
    SC_PROXIES,
    SC_LOCATION,
    SC_DHCP,
    SC_ACCEPT,
    SC_REFUSE,
    SC_TYPEID,
    SC_NOTIFYFD,
    SC_N
};

static const char *const g_sc_name[SC_N] = {"Create", "CreateWithOptions", "CopyValue", "CopyMultiple", "CopyKeyList",
    "CopyComputerName", "CopyLocalHostName", "CopyConsoleUser", "SetNotificationKeys", "CreateRunLoopSource",
    "AddValue", "AddTemporaryValue", "SetValue", "RemoveValue", "NotifyValue", "TouchValue", "SetMultiple",
    "CopyNotifiedKeys", "CopyProxies", "CopyLocation", "CopyDHCPInfo", "(accepted)", "(refused)", "GetTypeID",
    "NotifyFileDescriptor"};

/* One SCDynamicStore function (which: SC_...), answered from this Mac's store. */
static void sc_call(cpu_t *c, int which) {
    ga_t R[8], r = 0;
    int i;
    CFStringRef s = NULL;
    CFPropertyListRef v = NULL;
    for (i = 3; i < 8; i++) R[i] = ga_of(c->gpr[i]);
    switch (which) {
    case SC_CREATE:
    case SC_CREATEOPT: { /* (alloc, name, [options,] callout, context) */
        SCDynamicStoreRef st;
        s = native_cfstring(c, R[4]);
        st = SCDynamicStoreCreate(NULL, s ? s : CFSTR("PowerPC app"), NULL, NULL);
        r = st ? px_wrap_own(c, st) : 0;
        if (st) CFRelease(st);
        break;
    }
    case SC_VALUE:
        if ((s = native_cfstring(c, R[4])) && (v = SCDynamicStoreCopyValue(sc_store(R[3]), s))) r = gplist(c, v);
        break;
    case SC_MULTIPLE: {
        CFPropertyListRef k = nplist(c, R[4]), p = nplist(c, R[5]);
        if ((v = SCDynamicStoreCopyMultiple(sc_store(R[3]), (CFArrayRef)k, (CFArrayRef)p))) r = gplist(c, v);
        if (k) CFRelease(k);
        if (p) CFRelease(p);
        break;
    }
    case SC_KEYLIST:
        if ((s = native_cfstring(c, R[4])) && (v = SCDynamicStoreCopyKeyList(sc_store(R[3]), s))) r = gplist(c, v);
        break;
    case SC_COMPUTER: {
        CFStringEncoding enc = 0;
        v = SCDynamicStoreCopyComputerName(sc_store(R[3]), &enc);
        if (R[4] && mem_mapped(R[4], 4)) st32(R[4], enc);
        r = gplist(c, v);
        break;
    }
    case SC_LOCALHOST:
        v = SCDynamicStoreCopyLocalHostName(sc_store(R[3]));
        r = gplist(c, v);
        break;
    case SC_CONSOLE: {
        uid_t u = 0;
        gid_t gg = 0;
        v = SCDynamicStoreCopyConsoleUser(sc_store(R[3]), &u, &gg);
        if (R[4] && mem_mapped(R[4], 4)) st32(R[4], (u32)u);
        if (R[5] && mem_mapped(R[5], 4)) st32(R[5], (u32)gg);
        r = gplist(c, v);
        break;
    }
    /* accepted; nothing is delivered */
    case SC_NOTIFYKEYS:
    case SC_ACCEPT: r = 1; break;
    /* notification ports, signals, waits */
    case SC_REFUSE: r = 0; break;
    /* (store, identifier, int *fd): accepted like the keys - the read end of
       a pipe that is never written. Refused, Open Transport's StartSCNotification
       printed SCErrorString(0), "Success!", on the app's stdout. PPCX_NO_SCNOTIFYFD=1:
       refused, as before. */
    case SC_NOTIFYFD: {
        int pf[2];
        if (getenv("PPCX_NO_SCNOTIFYFD") || !R[5] || !mem_mapped(R[5], 4) || pipe(pf)) break;
        fcntl(pf[0], F_SETFD, FD_CLOEXEC);
        fcntl(pf[1], F_SETFD, FD_CLOEXEC);
        /* (the write end stays open: the read end never sees end of file) */
        st32(R[5], (u32)pf[0]);
        r = 1;
        break;
    }
    case SC_SOURCE: r = sc_dummy_source(c); break;
    case SC_ADDVALUE:
    case SC_ADDTEMP:
    case SC_SETVALUE: {
        SCDynamicStoreRef st = sc_store(R[3]);
        s = native_cfstring(c, R[4]);
        v = nplist(c, R[5]);
        if (s && v)
            r = which == SC_ADDVALUE  ? SCDynamicStoreAddValue(st, s, v)
                : which == SC_ADDTEMP ? SCDynamicStoreAddTemporaryValue(st, s, v)
                                      : SCDynamicStoreSetValue(st, s, v);
        break;
    }
    case SC_REMOVE:
    case SC_NOTIFYVALUE:
    case SC_TOUCH:
        if ((s = native_cfstring(c, R[4])))
            r = which == SC_REMOVE ? SCDynamicStoreRemoveValue(sc_store(R[3]), s)
                                   : SCDynamicStoreNotifyValue(sc_store(R[3]), s);
        break;
    case SC_SETMULTI: {
        CFPropertyListRef a = nplist(c, R[4]), b = nplist(c, R[5]), d = nplist(c, R[6]);
        r = SCDynamicStoreSetMultiple(sc_store(R[3]), (CFDictionaryRef)a, (CFArrayRef)b, (CFArrayRef)d);
        if (a) CFRelease(a);
        if (b) CFRelease(b);
        if (d) CFRelease(d);
        break;
    }
    case SC_NOTIFIED:
        v = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        r = gplist(c, v);
        break;
    case SC_PROXIES:
        v = SCDynamicStoreCopyProxies(sc_store(R[3]));
        r = gplist(c, v);
        break;
    case SC_LOCATION:
        v = SCDynamicStoreCopyLocation(sc_store(R[3]));
        r = gplist(c, v);
        break;
    case SC_DHCP:
        s = native_cfstring(c, R[4]);
        v = SCDynamicStoreCopyDHCPInfo(sc_store(R[3]), s);
        r = gplist(c, v);
        break;
    case SC_TYPEID: r = CF(CFDataGetTypeID, 0, 0, 0, 0, 0); break;
    }
    if (s) CFRelease(s);
    if (v) CFRelease(v);
    if (sc_log()) fprintf(stderr, "[scstore] SCDynamicStore%s -> %08llx\n", g_sc_name[which], (u64)r);
    hook_skip(r);
}

#define SCFIX(n)                \
    void svc_sc_##n(cpu_t *c) { \
        sc_call(c, SC_##n);     \
    }

SCFIX(CREATE)

SCFIX(CREATEOPT)

SCFIX(VALUE)
SCFIX(MULTIPLE)
SCFIX(KEYLIST)
SCFIX(COMPUTER)
SCFIX(LOCALHOST)
SCFIX(CONSOLE)
SCFIX(NOTIFYKEYS)
SCFIX(SOURCE)
SCFIX(ADDVALUE)
SCFIX(ADDTEMP)
SCFIX(SETVALUE)
SCFIX(REMOVE)
SCFIX(NOTIFYVALUE)
SCFIX(TOUCH)
SCFIX(SETMULTI)
SCFIX(NOTIFIED)
SCFIX(PROXIES)
SCFIX(LOCATION)
SCFIX(DHCP)
SCFIX(ACCEPT)
SCFIX(REFUSE)
SCFIX(TYPEID)
SCFIX(NOTIFYFD)

/* ---- keychain ---- */
static int kc_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_KCLOG") ? 1 : 0;
    return v;
}

int svc_kc_on(void) {
    return !getenv("PPCX_NO_KEYCHAIN");
}

#define ADF(n) c->gpr[(n) - (WSZ == 8)] /* argument register n (as in a 32-bit call) after one double argument */

static ga_t guest_read_ptr(ga_t a) {
    return (a && mem_mapped(a, WSZ)) ? ldp(a) : 0;
}

static void putp(ga_t a, ga_t v) {
    if (a && mem_mapped(a, WSZ)) stp(a, v);
}

static u32 guest_read_u32(ga_t a) {
    return (a && mem_mapped(a, 4)) ? ld32(a) : 0;
}

static void guest_write_u32(ga_t a, u32 v) {
    if (a && mem_mapped(a, 4)) st32(a, v);
}

static ga_t arg_word(cpu_t *c, const ga_t *R, int k) {
    return k < 8 ? R[3 + k] : guest_read_ptr(ga_of(c->gpr[1]) + 6 * WSZ + WSZ * (u32)k);
}

#define ATSZ O64(12, 16)

static int numattr(UInt32 tag) { /* 4-byte attributes that are integers: byte-swapped */
    return tag == 'port' || tag == 'ptcl' || tag == 'atyp' || tag == 'crtr' || tag == 'type' || tag == 'invi' ||
           tag == 'nega' || tag == 'cusi' || tag == 'scrp';
}

/* a keychain-or-array argument: NULL (the search list), a keychain of ours, or a guest CFArray of them */
static CFTypeRef kc_kcarg(cpu_t *c, ga_t g, int *bad) {
    CFTypeRef n;
    u32 cnt, i;
    CFMutableArrayRef arr;
    *bad = 0;
    if (!g) return NULL;
    if ((n = px_unwrap(g))) return CFRetain(n);
    if (CF(CFGetTypeID, 1, g, 0, 0, 0) != CF(CFArrayGetTypeID, 0, 0, 0, 0, 0)) {
        *bad = 1;
        return NULL;
    }
    cnt = CF(CFArrayGetCount, 1, g, 0, 0, 0);
    arr = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (i = 0; i < cnt && i < 64; i++)
        if ((n = px_unwrap(CF(CFArrayGetValueAtIndex, 2, g, i, 0, 0)))) CFArrayAppendValue(arr, n);
    return arr;
}

/* a guest attribute list {count, attr*}, attr = {tag, length, data*}, as native (data read in place) */
static SecKeychainAttributeList *attrs_in(ga_t g) {
    u32 cnt;
    ga_t ap;
    u32 i;
    SecKeychainAttributeList *l;
    if (!g || !mem_mapped(g, 2 * WSZ)) return NULL;
    cnt = ld32(g);
    ap = ldp(g + WSZ);
    if (cnt > 64 || (cnt && !mem_mapped(ap, cnt * ATSZ))) return NULL;
    l = calloc(1, sizeof *l + cnt * (sizeof(SecKeychainAttribute) + 4));
    l->count = cnt;
    l->attr = (SecKeychainAttribute *)(l + 1);
    for (i = 0; i < cnt; i++) {
        UInt32 *num = (UInt32 *)(l->attr + cnt) + i, d = ldp(ap + ATSZ * i + 8);
        l->attr[i].tag = ld32(ap + ATSZ * i);
        l->attr[i].length = ld32(ap + ATSZ * i + 4);
        l->attr[i].data = (d && mem_mapped(d, l->attr[i].length ? l->attr[i].length : 1)) ? GPTR(d) : NULL;
        if (l->attr[i].length == 4 && numattr(l->attr[i].tag) && l->attr[i].data) {
            *num = ld32(d);
            l->attr[i].data = num;
        }
    }
    return l;
}

static ga_t attr_val(cpu_t *c, const SecKeychainAttribute *a) { /* a value in guest memory (integers big-endian) */
    ga_t v = g_copy(c, a->data, a->length);
    if (a->length == 4 && v && a->data && numattr(a->tag)) st32(v, *(UInt32 *)a->data);
    return a->data ? v : (g_free(c, v), 0);
}

static ga_t attrs_out(cpu_t *c, SecKeychainAttributeList *l) {
    ga_t gl, ga;
    u32 i;
    if (!l) return 0;
    gl = g_malloc(c, 2 * WSZ);
    ga = g_malloc(c, l->count ? l->count * ATSZ : ATSZ);
    st32(gl, l->count);
    stp(gl + WSZ, ga);
    for (i = 0; i < l->count; i++) {
        st32(ga + ATSZ * i, l->attr[i].tag);
        st32(ga + ATSZ * i + 4, l->attr[i].length);
        stp(ga + ATSZ * i + 8, attr_val(c, &l->attr[i]));
    }
    return gl;
}

static void attrs_free_out(cpu_t *c, ga_t g) {
    u32 cnt;
    ga_t ap;
    u32 i;
    if (!g || !mem_mapped(g, 2 * WSZ)) return;
    cnt = ld32(g);
    ap = ldp(g + WSZ);
    for (i = 0; i < cnt && i < 256; i++) g_free(c, guest_read_ptr(ap + ATSZ * i + 8));
    g_free(c, ap);
    g_free(c, g);
}

static SecKeychainAttributeInfo *info_in(ga_t g) {
    u32 cnt;
    ga_t tp, fp;
    u32 i;
    SecKeychainAttributeInfo *n;
    if (!g || !mem_mapped(g, 3 * WSZ)) return NULL;
    cnt = ld32(g);
    tp = ldp(g + WSZ);
    fp = ldp(g + 2 * WSZ);
    if (cnt > 64) return NULL;
    n = calloc(1, sizeof *n + 2 * cnt * sizeof(UInt32));
    n->count = cnt;
    n->tag = (UInt32 *)(n + 1);
    n->format = n->tag + cnt;
    for (i = 0; i < cnt; i++) {
        n->tag[i] = guest_read_u32(tp + 4 * i);
        n->format[i] = fp ? guest_read_u32(fp + 4 * i) : 0;
    }
    return n;
}

/* item data through native/behistun-kc (the protocol of liboah's oah_kc.h) */
typedef struct {
    unsigned char *p;
    size_t n, cap;
} kcbuf;

static void kb_put(kcbuf *b, const void *d, size_t n) {
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        b->p = realloc(b->p, b->cap);
    }
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void kb_u32(kcbuf *b, UInt32 v) {
    kb_put(b, &v, 4);
}

static void kb_keychain(kcbuf *b, CFTypeRef k) {
    char buf[1024];
    UInt32 n = sizeof buf - 1;
    if (SecKeychainGetPath((SecKeychainRef)k, &n, buf)) n = 0;
    kb_u32(b, n);
    kb_put(b, buf, n);
}

/* Runs behistun-kc for one item operation (op) of the keychain: the item class, keychains, attributes and data go
   to it, *out gets its answer. 1: it ran, and *st is the result. */
static int kc_helper(UInt32 op, SecItemClass cls, CFTypeRef kcs, const SecKeychainAttributeList *l, const void *d,
    UInt32 dl, int hasdata, void **out, UInt32 *outlen, OSStatus *st) {
    static char path[1100];
    static int ok = -1;
    kcbuf b = {0, 0, 0};
    int in[2], outp[2], status;
    pid_t pid;
    UInt32 i, h[2];
    posix_spawn_file_actions_t fa;
    char *argv[2], *envp[3], home[1100];
    if (out) *out = NULL;
    if (outlen) *outlen = 0;
    if (ok < 0) {
        const char *root = getenv("PPCX_KCHELPER_ROOT") ? getenv("PPCX_KCHELPER_ROOT") : "/Library/Behistun";
        snprintf(path, sizeof path, "%s/native/behistun-kc", root);
        ok = access(path, X_OK) == 0 && !getenv("PPCX_KC_NOHELPER");
    }
    if (!ok) return 0;
    kb_u32(&b, op);
    kb_u32(&b, (UInt32)cls);
    if (!kcs)
        kb_u32(&b, 0);
    else if (CFGetTypeID(kcs) == CFArrayGetTypeID()) {
        CFIndex n = CFArrayGetCount((CFArrayRef)kcs), k;
        kb_u32(&b, (UInt32)n);
        for (k = 0; k < n; k++) kb_keychain(&b, CFArrayGetValueAtIndex((CFArrayRef)kcs, k));
    } else {
        kb_u32(&b, 1);
        kb_keychain(&b, kcs);
    }
    kb_u32(&b, l ? l->count : 0);
    for (i = 0; l && i < l->count; i++) {
        kb_u32(&b, l->attr[i].tag);
        kb_u32(&b, l->attr[i].data ? l->attr[i].length : 0);
        if (l->attr[i].data) kb_put(&b, l->attr[i].data, l->attr[i].length);
    }
    kb_u32(&b, hasdata ? dl : 0xffffffffu);
    if (hasdata && dl) kb_put(&b, d, dl);
    if (pipe(in)) {
        free(b.p);
        return 0;
    }
    if (pipe(outp)) {
        close(in[0]);
        close(in[1]);
        free(b.p);
        return 0;
    }
    /* not into a program started meanwhile by another thread (the helper would wait for its end of file), and no
     * SIGPIPE if the helper is gone */
    for (i = 0; i < 2; i++) {
        fcntl(in[i], F_SETFD, FD_CLOEXEC);
        fcntl(outp[i], F_SETFD, FD_CLOEXEC);
    }
    fcntl(in[1], F_SETNOSIGPIPE, 1);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
    argv[0] = path;
    argv[1] = NULL;
    snprintf(home, sizeof home, "HOME=%s", getenv("HOME") ? getenv("HOME") : "/");
    envp[0] = home;
    envp[1] = (char *)"PATH=/usr/bin:/bin";
    envp[2] = NULL;
    status = posix_spawn(&pid, path, &fa, NULL, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    close(in[0]);
    close(outp[1]);
    if (status) {
        close(in[1]);
        close(outp[0]);
        free(b.p);
        return 0;
    }
    {
        size_t o = 0;
        while (o < b.n) {
            ssize_t k = write(in[1], b.p + o, b.n - o);
            if (k <= 0) break;
            o += (size_t)k;
        }
    }
    close(in[1]);
    free(b.p);
    {
        size_t o = 0;
        char *q = (char *)h;
        while (o < 8) {
            ssize_t k = read(outp[0], q + o, 8 - o);
            if (k <= 0) break;
            o += (size_t)k;
        }
        if (o < 8) {
            h[0] = (UInt32)errSecInteractionNotAllowed;
            h[1] = 0;
        }
    }
    if (h[1] && h[1] < (64u << 20)) {
        void *p = malloc(h[1]);
        size_t o = 0;
        while (p && o < h[1]) {
            ssize_t k = read(outp[0], (char *)p + o, h[1] - o);
            if (k <= 0) break;
            o += (size_t)k;
        }
        if (p && o == h[1] && out) {
            *out = p;
            if (outlen) *outlen = h[1];
        } else
            free(p);
    }
    close(outp[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    *st = (OSStatus)h[0];
    if (kc_log()) fprintf(stderr, "[keychain] helper %c -> %d (%u bytes)\n", (int)op, (int)*st, (unsigned)h[1]);
    return 1;
}

/* the attributes that find an item again */
static SecKeychainAttributeList *kc_itemkey(SecKeychainItemRef it, SecItemClass *cls, SecKeychainRef *kc) {
    static UInt32 gtags[] = {kSecServiceItemAttr, kSecAccountItemAttr};
    static UInt32 itags[] = {kSecServerItemAttr, kSecSecurityDomainItemAttr, kSecAccountItemAttr, kSecPathItemAttr,
        kSecPortItemAttr, kSecProtocolItemAttr, kSecAuthenticationTypeItemAttr};
    static UInt32 fmt[8];
    SecKeychainAttributeInfo info;
    SecKeychainAttributeList *l = NULL;
    *cls = 0;
    *kc = NULL;
    if (!it || SecKeychainItemCopyContent(it, cls, NULL, NULL, NULL)) return NULL;
    if (*cls == kSecGenericPasswordItemClass) {
        info.count = 2;
        info.tag = gtags;
    } else if (*cls == kSecInternetPasswordItemClass) {
        info.count = 7;
        info.tag = itags;
    } else
        return NULL;
    info.format = fmt;
    if (SecKeychainItemCopyAttributesAndData(it, &info, NULL, &l, NULL, NULL)) return NULL;
    {
        UInt32 i, j = 0;
        for (i = 0; i < l->count; i++)
            if (l->attr[i].length && l->attr[i].data) l->attr[j++] = l->attr[i];
        l->count = j;
    }
    SecKeychainItemCopyKeychain(it, kc);
    return l;
}

static int kc_item_data(SecKeychainItemRef it, void **d, UInt32 *len, OSStatus *e) {
    SecItemClass cls;
    SecKeychainRef kc;
    SecKeychainAttributeList *l = kc_itemkey(it, &cls, &kc);
    int r;
    if (!l) {
        if (kc) CFRelease(kc);
        return 0;
    }
    r = kc_helper('R', cls, kc, l, NULL, 0, 0, d, len, e);
    SecKeychainItemFreeAttributesAndData(l, NULL);
    if (kc) CFRelease(kc);
    return r;
}

static int kc_item_setdata(ga_t g, SecKeychainItemRef it, const void *d, UInt32 len, OSStatus *e) {
    SecItemClass cls;
    SecKeychainRef kc;
    SecKeychainAttributeList *l = kc_itemkey(it, &cls, &kc);
    int r;
    if (!l) {
        if (kc) CFRelease(kc);
        return 0;
    }
    r = kc_helper('W', cls, kc, l, d, len, 1, NULL, NULL, e);
    if (r && !*e) { /* the item changed in another process is stale here: found again */
        SecKeychainSearchRef s = NULL;
        SecKeychainItemRef ni = NULL;
        px_drop(g);
        if (!SecKeychainSearchCreateFromAttributes(kc, cls, l, &s) && !SecKeychainSearchCopyNext(s, &ni) && ni) {
            px_rewrap(g, ni);
            CFRelease(ni);
        }
        if (s) CFRelease(s);
    }
    SecKeychainItemFreeAttributesAndData(l, NULL);
    if (kc) CFRelease(kc);
    return r;
}

static int kc_add(SecItemClass cls, SecKeychainRef kc, SecKeychainAttributeList *l, const void *d, UInt32 len,
    SecKeychainItemRef *it, OSStatus *e) {
    if (!kc_helper('A', cls, kc, l, d, len, 1, NULL, NULL, e)) return 0;
    if (!*e && it) {
        SecKeychainSearchRef s = NULL;
        OSStatus e2;
        CFTypeRef ks = kc;
        if (!kc) {
            SecKeychainRef dk = NULL;
            if (!SecKeychainCopyDefault(&dk)) ks = dk;
        }
        e2 = SecKeychainSearchCreateFromAttributes(ks, cls, l, &s);
        if (!e2) e2 = SecKeychainSearchCopyNext(s, it);
        if (e2) *it = NULL;
        if (s) CFRelease(s);
        if (!kc && ks) CFRelease(ks);
    }
    return 1;
}

static void set_kc_attr(SecKeychainAttribute *a, UInt32 tag, UInt32 len, const void *d) {
    a->tag = tag;
    a->length = len;
    a->data = (void *)d;
}

/* found data handed to the guest (d: native malloc memory or NULL, freed here) */
static ga_t kc_gdata(cpu_t *c, void *d, UInt32 len) {
    ga_t g = g_copy(c, d, len);
    free(d);
    return g;
}

enum {
    KC_COPYDEFAULT,
    KC_OPEN,
    KC_CREATE,
    KC_DELETE,
    KC_UNLOCK,
    KC_LOCK,
    KC_STATUS,
    KC_PATH,
    KC_ADDGEN,
    KC_FINDGEN,
    KC_ADDINET,
    KC_FINDINET,
    KC_FREECONTENT,
    KC_MODIFY,
    KC_ITEMDELETE,
    KC_COPYCONTENT,
    KC_COPYATTRDATA,
    KC_FREEATTRDATA,
    KC_SEARCHCREATE,
    KC_SEARCHNEXT,
    KC_SETUI,
    KC_GETUI,
    KC_ITEMKEYCHAIN,
    KC_ITEMCREATE,
    KC_SEARCHLIST,
    KC_N
};

static const char *const g_kc_name[KC_N] = {"CopyDefault", "Open", "Create", "Delete", "Unlock", "Lock", "GetStatus",
    "GetPath", "AddGenericPassword", "FindGenericPassword", "AddInternetPassword", "FindInternetPassword",
    "ItemFreeContent", "ItemModifyAttributesAndData", "ItemDelete", "ItemCopyContent", "ItemCopyAttributesAndData",
    "ItemFreeAttributesAndData", "SearchCreateFromAttributes", "SearchCopyNext", "SetUserInteractionAllowed",
    "GetUserInteractionAllowed", "ItemCopyKeychain", "ItemCreateFromContent", "CopySearchList"};

/* One Keychain function (which: KC_...), made with this Mac's Security. */
static void kc_call(cpu_t *c, int which) {
    OSStatus e = 0;
    ga_t R[11];
    int i;
    for (i = 3; i < 11; i++) R[i] = ga_of(c->gpr[i]);
    switch (which) {
    case KC_COPYDEFAULT: {
        SecKeychainRef k = NULL;
        e = SecKeychainCopyDefault(&k);
        putp(R[3], e ? 0 : px_wrap_own(c, k));
        if (k) CFRelease(k);
        break;
    }
    case KC_OPEN: {
        SecKeychainRef k = NULL;
        e = (R[3] && mem_mapped(R[3], 1)) ? SecKeychainOpen(GPTR(R[3]), &k) : errSecParam;
        putp(R[4], e ? 0 : px_wrap_own(c, k));
        if (k) CFRelease(k);
        break;
    }
    /* (path, pwLen, pw, prompt, initialAccess, out) */
    case KC_CREATE: {
        SecKeychainRef k = NULL;
        e = SecKeychainCreate(P(R[3]), R[4], P(R[5]), (Boolean)(R[6] & 0xff), NULL, &k);
        putp(R[8], e ? 0 : px_wrap_own(c, k));
        if (k) CFRelease(k);
        break;
    }
    case KC_DELETE:
    case KC_LOCK: {
        CFTypeRef k = px_unwrap(R[3]);
        if (!k && R[3]) {
            e = errSecInvalidKeychain;
            break;
        }
        e = which == KC_DELETE ? SecKeychainDelete((SecKeychainRef)k) : SecKeychainLock((SecKeychainRef)k);
        break;
    }
    case KC_UNLOCK:
        e = SecKeychainUnlock((SecKeychainRef)px_unwrap(R[3]), R[4], P(R[5]), (Boolean)(R[6] & 0xff));
        break;
    case KC_STATUS: {
        SecKeychainStatus s = 0;
        e = SecKeychainGetStatus((SecKeychainRef)px_unwrap(R[3]), &s);
        guest_write_u32(R[4], s);
        break;
    }
    case KC_PATH: {
        char buf[1024];
        UInt32 n = sizeof buf, cap = guest_read_u32(R[4]);
        e = SecKeychainGetPath((SecKeychainRef)px_unwrap(R[3]), &n, buf);
        if (!e) {
            if (n + 1 > cap)
                e = errSecBufferTooSmall;
            else if (R[5] && mem_mapped(R[5], n + 1)) {
                memcpy(GPTR(R[5]), buf, n);
                st8(R[5] + n, 0);
            }
            guest_write_u32(R[4], n);
        }
        break;
    }
    /* (kc, svcLen, svc, accLen, acc, pwLen, pw, out) */
    case KC_ADDGEN: {
        SecKeychainItemRef it = NULL;
        SecKeychainAttribute at[2];
        SecKeychainAttributeList l = {0, at};
        SecKeychainRef k = (SecKeychainRef)px_unwrap(R[3]);
        if (R[4]) set_kc_attr(&at[l.count++], kSecServiceItemAttr, R[4], P(R[5]));
        if (R[6]) set_kc_attr(&at[l.count++], kSecAccountItemAttr, R[6], P(R[7]));
        if (!kc_add(kSecGenericPasswordItemClass, k, &l, P(R[9]), R[8], R[10] ? &it : NULL, &e))
            e = SecKeychainAddGenericPassword(k, R[4], P(R[5]), R[6], P(R[7]), R[8], P(R[9]), R[10] ? &it : NULL);
        if (R[10]) putp(R[10], e ? 0 : px_wrap_own(c, it));
        if (it) CFRelease(it);
        break;
    }
    case KC_FINDGEN: {
        SecKeychainItemRef it = NULL;
        UInt32 len = 0;
        void *d = NULL;
        int bad;
        CFTypeRef ks = kc_kcarg(c, R[3], &bad);
        ga_t plen = R[8], pdata = R[9], pit = R[10]; /* (kcs, svcLen, svc, accLen, acc, *pwLen, **pw, *item) */
        if (bad) {
            e = errSecParam;
            break;
        }
        e = SecKeychainFindGenericPassword(ks, R[4], P(R[5]), R[6], P(R[7]), NULL, NULL, &it);
        if (!e && (plen || pdata) && !kc_item_data(it, &d, &len, &e)) {
            void *nd = NULL;
            if (it) CFRelease(it);
            it = NULL;
            e = SecKeychainFindGenericPassword(
                ks, R[4], P(R[5]), R[6], P(R[7]), plen ? &len : NULL, pdata ? &nd : NULL, &it);
            if (nd) {
                d = malloc(len ? len : 1);
                memcpy(d, nd, len);
                SecKeychainItemFreeContent(NULL, nd);
            }
        }
        if (!e) {
            if (plen) guest_write_u32(plen, len);
            if (pdata) {
                putp(pdata, kc_gdata(c, d, len));
                d = NULL;
            }
            if (pit) putp(pit, px_wrap_own(c, it));
        }
        free(d);
        if (it) CFRelease(it);
        if (ks) CFRelease(ks);
        break;
    }
    case KC_ADDINET:
    case KC_FINDINET: {
        /* Add: (kc, serverLen, server, domLen, dom, accLen, acc, pathLen, path, port, protocol, auth, pwLen, pw, *item)
           Find: (kcs, serverLen, server, domLen, dom, accLen, acc, pathLen, path, port, protocol, auth, *pwLen, **pw,
           *item) */
        ga_t A[15];
        int k, bad = 0;
        SecKeychainItemRef it = NULL;
        CFTypeRef ks;
        for (k = 0; k < 15; k++) A[k] = arg_word(c, R, k);
        if (which == KC_ADDINET) {
            SecKeychainAttribute at[7];
            SecKeychainAttributeList l = {0, at};
            UInt32 port = (UInt16)A[9], ptcl = A[10], auth = A[11];
            SecKeychainRef kc = (SecKeychainRef)px_unwrap(A[0]);
            if (A[1]) set_kc_attr(&at[l.count++], kSecServerItemAttr, A[1], P(A[2]));
            if (A[3]) set_kc_attr(&at[l.count++], kSecSecurityDomainItemAttr, A[3], P(A[4]));
            if (A[5]) set_kc_attr(&at[l.count++], kSecAccountItemAttr, A[5], P(A[6]));
            if (A[7]) set_kc_attr(&at[l.count++], kSecPathItemAttr, A[7], P(A[8]));
            set_kc_attr(&at[l.count++], kSecPortItemAttr, 4, &port);
            set_kc_attr(&at[l.count++], kSecProtocolItemAttr, 4, &ptcl);
            set_kc_attr(&at[l.count++], kSecAuthenticationTypeItemAttr, 4, &auth);
            if (!kc_add(kSecInternetPasswordItemClass, kc, &l, P(A[13]), A[12], A[14] ? &it : NULL, &e))
                e = SecKeychainAddInternetPassword(kc, A[1], P(A[2]), A[3], P(A[4]), A[5], P(A[6]), A[7], P(A[8]),
                    (UInt16)A[9], A[10], A[11], A[12], P(A[13]), A[14] ? &it : NULL);
            if (A[14]) putp(A[14], e ? 0 : px_wrap_own(c, it));
        } else {
            UInt32 len = 0;
            void *d = NULL;
            ks = kc_kcarg(c, A[0], &bad);
            if (bad) {
                e = errSecParam;
                break;
            }
            e = SecKeychainFindInternetPassword(ks, A[1], P(A[2]), A[3], P(A[4]), A[5], P(A[6]), A[7], P(A[8]),
                (UInt16)A[9], A[10], A[11], NULL, NULL, &it);
            if (!e && (A[12] || A[13]) && !kc_item_data(it, &d, &len, &e)) {
                void *nd = NULL;
                if (it) CFRelease(it);
                it = NULL;
                e = SecKeychainFindInternetPassword(ks, A[1], P(A[2]), A[3], P(A[4]), A[5], P(A[6]), A[7], P(A[8]),
                    (UInt16)A[9], A[10], A[11], A[12] ? &len : NULL, A[13] ? &nd : NULL, &it);
                if (nd) {
                    d = malloc(len ? len : 1);
                    memcpy(d, nd, len);
                    SecKeychainItemFreeContent(NULL, nd);
                }
            }
            if (!e) {
                if (A[12]) guest_write_u32(A[12], len);
                if (A[13]) {
                    putp(A[13], kc_gdata(c, d, len));
                    d = NULL;
                }
                if (A[14]) putp(A[14], px_wrap_own(c, it));
            }
            free(d);
            if (ks) CFRelease(ks);
        }
        if (it) CFRelease(it);
        break;
    }
    case KC_FREECONTENT:
    case KC_FREEATTRDATA: /* (attrList, data): both ours */
        /* the guest's own list: only our values */
        if (R[3]) {
            if (which == KC_FREEATTRDATA)
                attrs_free_out(c, R[3]);
            else {
                u32 cnt = guest_read_u32(R[3]);
                ga_t ap = guest_read_ptr(R[3] + WSZ);
                for (i = 0; i < (int)cnt && i < 256; i++) {
                    g_free(c, guest_read_ptr(ap + ATSZ * (u32)i + 8));
                    putp(ap + ATSZ * (u32)i + 8, 0);
                }
            }
        }
        if (R[4]) g_free(c, R[4]);
        break;
    /* (item, attrList, len, data) */
    case KC_MODIFY: {
        SecKeychainAttributeList *l = attrs_in(R[4]);
        SecKeychainItemRef it = (SecKeychainItemRef)px_unwrap(R[3]);
        if (R[6] && it) {
            e = l ? SecKeychainItemModifyAttributesAndData(it, l, 0, NULL) : 0;
            if (!e && !kc_item_setdata(R[3], it, GPTR(R[6]), R[5], &e))
                e = SecKeychainItemModifyAttributesAndData(it, NULL, R[5], GPTR(R[6]));
        } else
            e = SecKeychainItemModifyAttributesAndData(it, l, R[5], P(R[6]));
        free(l);
        break;
    }
    case KC_ITEMDELETE: {
        CFTypeRef it = px_unwrap(R[3]);
        e = it ? SecKeychainItemDelete((SecKeychainItemRef)it) : errSecInvalidItemRef;
        break;
    }
    case KC_COPYCONTENT: { /* (item, *itemClass, attrList in/out, *len, **data) */
        SecItemClass cls = 0;
        UInt32 len = 0;
        void *d = NULL, *hd = NULL;
        int viah = 0;
        SecKeychainAttributeList *l = attrs_in(R[5]);
        SecKeychainItemRef it = (SecKeychainItemRef)px_unwrap(R[3]);
        if (l) {
            UInt32 k;
            for (k = 0; k < l->count; k++) {
                l->attr[k].length = 0;
                l->attr[k].data = NULL;
            }
        }
        if ((R[6] || R[7]) && it && kc_item_data(it, &hd, &len, &e)) {
            viah = 1;
            if (e) {
                free(l);
                break;
            }
        }
        e = SecKeychainItemCopyContent(
            it, R[4] ? &cls : NULL, l, (R[6] && !viah) ? &len : NULL, (R[7] && !viah) ? &d : NULL);
        if (!e) {
            if (R[4]) guest_write_u32(R[4], cls);
            if (R[6]) guest_write_u32(R[6], len);
            if (R[7]) {
                if (viah) {
                    putp(R[7], kc_gdata(c, hd, len));
                    hd = NULL;
                } else
                    putp(R[7], g_copy(c, d, len));
            }
            if (l) {
                ga_t ap = guest_read_ptr(R[5] + WSZ);
                UInt32 k;
                for (k = 0; k < l->count; k++) {
                    guest_write_u32(ap + ATSZ * k + 4, l->attr[k].length);
                    putp(ap + ATSZ * k + 8, attr_val(c, &l->attr[k]));
                }
            }
        }
        if (d || l) SecKeychainItemFreeContent(l, d);
        free(l);
        free(hd);
        break;
    }
    case KC_COPYATTRDATA: { /* (item, info, *itemClass, **attrList, *len, **data) */
        SecItemClass cls = 0;
        UInt32 len = 0;
        void *d = NULL, *hd = NULL;
        int viah = 0;
        SecKeychainAttributeList *l = NULL;
        SecKeychainAttributeInfo *info = info_in(R[4]);
        SecKeychainItemRef it = (SecKeychainItemRef)px_unwrap(R[3]);
        if ((R[7] || R[8]) && it && kc_item_data(it, &hd, &len, &e)) {
            viah = 1;
            if (e) {
                free(info);
                break;
            }
        }
        e = SecKeychainItemCopyAttributesAndData(
            it, info, R[5] ? &cls : NULL, R[6] ? &l : NULL, (R[7] && !viah) ? &len : NULL, (R[8] && !viah) ? &d : NULL);
        if (!e) {
            if (R[5]) guest_write_u32(R[5], cls);
            if (R[6]) putp(R[6], attrs_out(c, l));
            if (R[7]) guest_write_u32(R[7], len);
            if (R[8]) {
                if (viah) {
                    putp(R[8], kc_gdata(c, hd, len));
                    hd = NULL;
                } else
                    putp(R[8], g_copy(c, d, len));
            }
        }
        if (l || d) SecKeychainItemFreeAttributesAndData(l, d);
        free(info);
        free(hd);
        break;
    }
    case KC_SEARCHCREATE: { /* (kcs, itemClass, attrList, *search) */
        int bad;
        CFTypeRef ks = kc_kcarg(c, R[3], &bad);
        SecKeychainAttributeList *l = attrs_in(R[5]);
        SecKeychainSearchRef s = NULL;
        if (bad) {
            e = errSecParam;
            free(l);
            break;
        }
        e = SecKeychainSearchCreateFromAttributes(ks, R[4], l, &s);
        putp(R[6], e ? 0 : px_wrap_own(c, s));
        if (s) CFRelease(s);
        if (ks) CFRelease(ks);
        free(l);
        break;
    }
    case KC_SEARCHNEXT: {
        SecKeychainItemRef it = NULL;
        e = SecKeychainSearchCopyNext((SecKeychainSearchRef)px_unwrap(R[3]), &it);
        putp(R[4], e ? 0 : px_wrap_own(c, it));
        if (it) CFRelease(it);
        break;
    }
    case KC_SEARCHLIST: { /* (CFArrayRef *): a guest array of keychain proxies */
        static u32 fcb;
        CFArrayRef l = NULL;
        ga_t g = 0;
        u32 v, m = guest_scratch_mark();
        CFIndex n, k;
        if (!fcb) fcb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks");
        e = SecKeychainCopySearchList(&l);
        if (!e && l && fcb) {
            n = CFArrayGetCount(l);
            if ((v = guest_scratch((u32)(n ? n : 1) * WSZ))) {
                for (k = 0; k < n; k++) stp(v + WSZ * (u32)k, px_wrap(c, CFArrayGetValueAtIndex(l, k)));
                g = CF(CFArrayCreate, 4, 0, v, gint((u32)n), fcb);
            }
        }
        guest_scratch_release(m);
        if (l) CFRelease(l);
        putp(R[3], g);
        if (!e && !g) e = errSecAllocate;
        break;
    }
    case KC_SETUI: e = SecKeychainSetUserInteractionAllowed((Boolean)(R[3] & 0xff)); break;
    case KC_GETUI: {
        Boolean b = 0;
        e = SecKeychainGetUserInteractionAllowed(&b);
        if (R[3] && mem_mapped(R[3], 1)) st8(R[3], b);
        break;
    }
    case KC_ITEMKEYCHAIN: {
        SecKeychainRef k = NULL;
        e = SecKeychainItemCopyKeychain((SecKeychainItemRef)px_unwrap(R[3]), &k);
        putp(R[4], e ? 0 : px_wrap_own(c, k));
        if (k) CFRelease(k);
        break;
    }
    case KC_ITEMCREATE: { /* (itemClass, attrList, len, data, kc, initialAccess, *item) */
        SecKeychainAttributeList *l = attrs_in(R[4]);
        SecKeychainItemRef it = NULL;
        if (R[8] || !kc_add(R[3], (SecKeychainRef)px_unwrap(R[7]), l, P(R[6]), R[5], R[9] ? &it : NULL, &e))
            e = SecKeychainItemCreateFromContent(
                R[3], l, R[5], P(R[6]), (SecKeychainRef)px_unwrap(R[7]), NULL, R[9] ? &it : NULL);
        if (R[9]) putp(R[9], e ? 0 : px_wrap_own(c, it));
        if (it) CFRelease(it);
        free(l);
        break;
    }
    }
    if (kc_log()) fprintf(stderr, "[keychain] SecKeychain%s -> %d\n", g_kc_name[which], (int)e);
    hook_skip((u32)e);
}

#define KCFIX(n)                \
    void svc_kc_##n(cpu_t *c) { \
        kc_call(c, KC_##n);     \
    }

KCFIX(COPYDEFAULT)

KCFIX(OPEN)

KCFIX(CREATE)
KCFIX(DELETE)
KCFIX(UNLOCK)
KCFIX(LOCK)
KCFIX(STATUS)
KCFIX(PATH)
KCFIX(ADDGEN)
KCFIX(FINDGEN)
KCFIX(ADDINET)
KCFIX(FINDINET)
KCFIX(FREECONTENT)
KCFIX(MODIFY)
KCFIX(ITEMDELETE)
KCFIX(COPYCONTENT)
KCFIX(COPYATTRDATA)
KCFIX(FREEATTRDATA)
KCFIX(SEARCHCREATE)
KCFIX(SEARCHNEXT)
KCFIX(SETUI)
KCFIX(GETUI)
KCFIX(ITEMKEYCHAIN)
KCFIX(ITEMCREATE)
KCFIX(SEARCHLIST)

/* SecKeychainAddCallback / RemoveCallback: noErr, nothing registered. The keychain is this Mac's (above), so
   10.6's change notifications from its securityd never come; registering for them built a SecurityServer
   notification port that failed and crashed in its CFAutoPort teardown (CFNetwork adds a callback when it
   sets up credential storage: Mactracker in a new user's account, SIGBUS at CoreFoundation+0x479c0) */
void svc_kc_ADDCALLBACK(cpu_t *c) {
    (void)c;
    if (kc_log()) fprintf(stderr, "[keychain] SecKeychainAddCallback -> 0 (not registered)\n");
    hook_skip(0);
}

void svc_kc_REMOVECALLBACK(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

/* 10.6 Security calls that take a keychain, item or search but are not answered natively (above) ran the guest's
   own code on our proxy - a guest CFData, not a SecCFObject - and crashed in its dynamic_cast (SecKeyCreatePair on a
   keychain from SecKeychainCreate: SIGBUS in libstdc++'s __dynamic_cast). Given one of ours, or an array holding
   one, they now return errSecUnimplemented (-4); with the guest's own objects they run as before.
   SecKeychainItemModifyContent has the arguments of ModifyAttributesAndData and is answered the same way. */
static int kc_foreign(cpu_t *c, ga_t g) {
    u32 n, i;
    if (!g) return 0;
    if (px_unwrap(g)) return 1;
    if (!mem_mapped(g, 8) || CF(CFGetTypeID, 1, g, 0, 0, 0) != CF(CFArrayGetTypeID, 0, 0, 0, 0, 0)) return 0;
    n = CF(CFArrayGetCount, 1, g, 0, 0, 0);
    for (i = 0; i < n && i < 64; i++)
        if (px_unwrap(CF(CFArrayGetValueAtIndex, 2, g, i, 0, 0))) return 1;
    return 0;
}

static void kc_guard(cpu_t *c, const char *name, unsigned mask) {
    int k;
    for (k = 0; k < 8; k++)
        if ((mask & (1u << k)) && kc_foreign(c, ga_of(c->gpr[3 + k]))) {
            if (kc_log())
                fprintf(stderr, "[keychain] %s given this Mac's keychain object (argument %d) -> -4, not answered\n",
                    name, k + 1);
            hook_skip((u32)-4);
            return;
        }
}

void svc_kcg_SecKeychainSetDefault(cpu_t *c) {
    kc_guard(c, "SecKeychainSetDefault", 0x1);
}

void svc_kcg_SecKeychainSetSettings(cpu_t *c) {
    kc_guard(c, "SecKeychainSetSettings", 0x1);
}

void svc_kcg_SecKeychainCopySettings(cpu_t *c) {
    kc_guard(c, "SecKeychainCopySettings", 0x1);
}

void svc_kcg_SecKeychainCopyAccess(cpu_t *c) {
    kc_guard(c, "SecKeychainCopyAccess", 0x1);
}

void svc_kcg_SecKeychainSetAccess(cpu_t *c) {
    kc_guard(c, "SecKeychainSetAccess", 0x1);
}

void svc_kcg_SecKeychainGetCSPHandle(cpu_t *c) {
    kc_guard(c, "SecKeychainGetCSPHandle", 0x1);
}

void svc_kcg_SecKeychainGetDLDBHandle(cpu_t *c) {
    kc_guard(c, "SecKeychainGetDLDBHandle", 0x1);
}

void svc_kcg_SecKeychainSetSearchList(cpu_t *c) {
    kc_guard(c, "SecKeychainSetSearchList", 0x1);
}

void svc_kcg_SecKeychainChangePassword(cpu_t *c) {
    kc_guard(c, "SecKeychainChangePassword", 0x1);
}

void svc_kcg_SecKeychainAttributeInfoForItemID(cpu_t *c) {
    kc_guard(c, "SecKeychainAttributeInfoForItemID", 0x1);
}

void svc_kcg_SecKeychainItemCopyAccess(cpu_t *c) {
    kc_guard(c, "SecKeychainItemCopyAccess", 0x1);
}

void svc_kcg_SecKeychainItemSetAccess(cpu_t *c) {
    kc_guard(c, "SecKeychainItemSetAccess", 0x1);
}

void svc_kcg_SecKeychainItemGetUniqueRecordID(cpu_t *c) {
    kc_guard(c, "SecKeychainItemGetUniqueRecordID", 0x1);
}

void svc_kcg_SecKeychainItemGetDLDBHandle(cpu_t *c) {
    kc_guard(c, "SecKeychainItemGetDLDBHandle", 0x1);
}

void svc_kcg_SecKeychainItemCreatePersistentReference(cpu_t *c) {
    kc_guard(c, "SecKeychainItemCreatePersistentReference", 0x1);
}

void svc_kcg_SecKeychainItemCreateCopy(cpu_t *c) {
    kc_guard(c, "SecKeychainItemCreateCopy", 0x3);
}

void svc_kcg_SecKeychainItemExport(cpu_t *c) {
    kc_guard(c, "SecKeychainItemExport", 0x1);
}

void svc_kcg_SecKeychainItemImport(cpu_t *c) {
    kc_guard(c, "SecKeychainItemImport", 0x40);
}

void svc_kcg_SecKeyCreatePair(cpu_t *c) {
    kc_guard(c, "SecKeyCreatePair", 0x1);
}

void svc_kcg_SecKeyGenerate(cpu_t *c) {
    kc_guard(c, "SecKeyGenerate", 0x1);
}

void svc_kcg_SecIdentitySearchCreate(cpu_t *c) {
    kc_guard(c, "SecIdentitySearchCreate", 0x1);
}

void svc_kcg_SecIdentityCreateWithCertificate(cpu_t *c) {
    kc_guard(c, "SecIdentityCreateWithCertificate", 0x1);
}

void svc_kcg_SecCertificateAddToKeychain(cpu_t *c) {
    kc_guard(c, "SecCertificateAddToKeychain", 0x2);
}

void svc_kcg_SecCertificateFindByIssuerAndSN(cpu_t *c) {
    kc_guard(c, "SecCertificateFindByIssuerAndSN", 0x1);
}

void svc_kcg_SecCertificateFindByEmail(cpu_t *c) {
    kc_guard(c, "SecCertificateFindByEmail", 0x1);
}

void svc_kcg_SecCertificateFindBySubjectKeyID(cpu_t *c) {
    kc_guard(c, "SecCertificateFindBySubjectKeyID", 0x1);
}

void svc_kcg_SecTrustSetKeychains(cpu_t *c) {
    kc_guard(c, "SecTrustSetKeychains", 0x2);
}

/* ---- any native CF value as a guest one: property list types plus URLs and UUIDs ---- */
static ga_t gcf_any(cpu_t *c, CFTypeRef o);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);

/* The native CF value o as a guest one; 0: a type that isn't handled. */
static ga_t gcf_any(cpu_t *c, CFTypeRef o) {
    CFTypeID t;
    ga_t r = 0;
    if (!o) return 0;
    t = CFGetTypeID(o);
    if (t == CFArrayGetTypeID()) {
        static u32 acb;
        CFIndex i, n = CFArrayGetCount(o);
        if (!acb) acb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks");
        if (!(r = CF(CFArrayCreateMutable, 3, 0, 0, acb, 0))) return 0;
        for (i = 0; i < n; i++) {
            ga_t v = gcf_any(c, CFArrayGetValueAtIndex(o, i));
            if (v) {
                CF(CFArrayAppendValue, 2, r, v, 0, 0);
                guest_cf_release(c, v);
            }
        }
    } else if (t == CFDictionaryGetTypeID()) {
        static u32 kcb, vcb;
        CFIndex i, n = CFDictionaryGetCount(o);
        const void **k = malloc((size_t)n * 2 * sizeof(void *) + 1), **v = k + n;
        if (!kcb) {
            kcb = guest_sym("CoreFoundation", "_kCFTypeDictionaryKeyCallBacks");
            vcb = guest_sym("CoreFoundation", "_kCFTypeDictionaryValueCallBacks");
        }
        CFDictionaryGetKeysAndValues(o, k, v);
        if ((r = CF(CFDictionaryCreateMutable, 4, 0, 0, kcb, vcb)))
            for (i = 0; i < n; i++) {
                ga_t gk = gcf_any(c, k[i]), gv = gk ? gcf_any(c, v[i]) : 0;
                if (gk && gv) CF(CFDictionarySetValue, 3, r, gk, gv, 0);
                guest_cf_release(c, gk);
                guest_cf_release(c, gv);
            }
        free(k);
    } else if (t == CFDataGetTypeID())
        r = gcfdata(c, CFDataGetBytePtr(o), (u32)CFDataGetLength(o));
    else if (t == CFURLGetTypeID()) {
        ga_t s = guest_cf_from_native(c, CFURLGetString(o));
        if (s) {
            r = CF(CFURLCreateWithString, 3, 0, s, 0, 0);
            guest_cf_release(c, s);
        }
    } else if (t == CFUUIDGetTypeID()) {
        CFStringRef us = CFUUIDCreateString(NULL, o);
        ga_t s = us ? guest_cf_from_native(c, us) : 0;
        if (us) CFRelease(us);
        if (s) {
            r = CF(CFUUIDCreateFromString, 2, 0, s, 0, 0);
            guest_cf_release(c, s);
        }
    } else
        r = guest_cf_from_native(c, o); /* strings, numbers, booleans (others: none) */
    return r;
}

/* ---- DiskArbitration ----
   The 10.6 guest framework talks to diskarbitrationd in a protocol this Mac's does not answer:
   DASessionCreate returned NULL (NSWorkspace then reported every volume as not writable; Adobe
   CS2's installer found no volume to install on). The guest gets stand-ins (liboah's scheme): a
   session and disks are guest CFStrings (so retain and release work on them), and the calls that
   read a disk are answered from this Mac's DiskArbitration. Disk-appeared callbacks report the disks
   there are, from the run loop the session is scheduled on (a guest run loop source whose perform
   callout is the hooked DAApprovalSessionUnscheduleFromRunLoop); idle callbacks follow. Disks that
   arrive, go or change later: da_ev_... below. Mount and eject approval callbacks are accepted and
   never fire.
   PPCX_NO_DAFIX=1 turns it off. */

int svc_da_on(void) {
    return !getenv("PPCX_NO_DAFIX");
}

static struct {
    ga_t tok, gname;
    char name[64];
} g_da_tok[256];

static u32 g_da_ntok;
static pthread_mutex_t g_da_mx = PTHREAD_MUTEX_INITIALIZER;

static ga_t da_token(cpu_t *c, const char *name) {
    ga_t t = guest_cf_str(c, name);
    u32 i;
    if (!t) return 0;
    pthread_mutex_lock(&g_da_mx);
    /* a released string's address again: the old one's disk is not meant (it could be ejected) */
    for (i = 0; i < 256; i++)
        if (g_da_tok[i].tok == t) g_da_tok[i].tok = 0;
    i = g_da_ntok++ % 256;
    g_da_tok[i].tok = t;
    g_da_tok[i].gname = 0;
    snprintf(g_da_tok[i].name, sizeof g_da_tok[i].name, "%s", name);
    pthread_mutex_unlock(&g_da_mx);
    return t;
}

/* where the partition starts in "disk1s7"; NULL: none, or no disk's name */
static char *da_part(char *bsd) {
    return strncmp(bsd, "disk", 4) ? NULL : strchr(bsd + 4, 's');
}

static int da_slot(ga_t t) {
    u32 i;
    if (!t) return -1;
    for (i = 0; i < 256 && i < g_da_ntok; i++)
        if (g_da_tok[i].tok == t) return (int)i;
    return -1;
}

static const char *da_name(ga_t t) {
    int i = da_slot(t);
    return i < 0 ? NULL : g_da_tok[i].name;
}

void svc_da_noop(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void svc_da_session(cpu_t *c) {
    hook_skip(da_token(c, "<DASession>"));
}

static struct {
    ga_t sess, cb, ctx;
    int done;
    CFDictionaryRef match;
} g_da_app[16], g_da_idle[16];

static int da_matches(CFDictionaryRef match, const char *bsd);
static void da_ev_setup(cpu_t *c, ga_t sess);
static int da_ev_callout(cpu_t *c);
static CFDictionaryRef da_gone(const char *bsd);
static void da_ev_unreg(cpu_t *c, ga_t sess, ga_t cb);
static ga_t g_da_sched[16];

static struct {
    ga_t sess, rl, mode;
} g_da_srl[16];

static struct {
    ga_t sess, rl, src;
    double t;
} g_da_pend[16];

static int da_is_sched(ga_t s) {
    int i;
    for (i = 0; i < 16; i++)
        if (g_da_sched[i] == s) return 1;
    return 0;
}

static int da_namecmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Calls the guest's disk-appeared callbacks of a DiskArbitration session, once for each disk there is, then the
   idle callbacks. */
static void da_deliver(cpu_t *c, ga_t sess) {
    char *names[256];
    int nn = 0, i, k;
    for (k = 0; k < 16; k++) {
        ga_t cb, ctx;
        pthread_mutex_lock(&g_da_mx);
        if (!g_da_app[k].cb || g_da_app[k].sess != sess || g_da_app[k].done) {
            pthread_mutex_unlock(&g_da_mx);
            continue;
        }
        g_da_app[k].done = 1;
        cb = g_da_app[k].cb;
        ctx = g_da_app[k].ctx;
        CFDictionaryRef mt = g_da_app[k].match;
        pthread_mutex_unlock(&g_da_mx);
        if (!nn) {
            DIR *d = opendir("/dev");
            struct dirent *e;
            while (d && (e = readdir(d)) && nn < 256) { /* diskN, diskNsM, diskNsMsK */
                const char *n = e->d_name + 4;
                int ok = !strncmp(e->d_name, "disk", 4) && *n >= '0' && *n <= '9';
                while (ok && *n >= '0' && *n <= '9') n++;
                while (ok && *n == 's') {
                    n++;
                    ok = *n >= '0' && *n <= '9';
                    while (ok && *n >= '0' && *n <= '9') n++;
                }
                if (ok && !*n) names[nn++] = strdup(e->d_name);
            }
            if (d) closedir(d);
            qsort(names, nn, sizeof *names, da_namecmp);
        }
        for (i = 0; i < nn; i++) {
            ga_t a[2];
            if (mt && !da_matches(mt, names[i])) continue;
            a[0] = da_token(c, names[i]);
            a[1] = ctx;
            if (a[0]) guest_call(c, cb, 2, a);
        }
        TR(1, "[da] %d disk(s) reported to the appeared callback %08llx\n", nn, (u64)cb);
    }
    for (i = 0; i < nn; i++) free(names[i]);
    for (k = 0; k < 16; k++) {
        ga_t cb, a[1];
        pthread_mutex_lock(&g_da_mx);
        if (!g_da_idle[k].cb || g_da_idle[k].sess != sess || g_da_idle[k].done) {
            pthread_mutex_unlock(&g_da_mx);
            continue;
        }
        g_da_idle[k].done = 1;
        cb = g_da_idle[k].cb;
        a[0] = g_da_idle[k].ctx;
        pthread_mutex_unlock(&g_da_mx);
        guest_call(c, cb, 1, a);
    }
}

#define DA_MAGIC 0xda5e0000u

static double da_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static ga_t da_wake(cpu_t *c, ga_t rl, ga_t mode, int k) { /* a source on rl whose perform is our hooked function */
    static u32 tramp, common;
    ga_t m = mode, src;
    u32 ctx, mk = guest_scratch_mark();
    if (!tramp) tramp = guest_sym("DiskArbitration", "_DAApprovalSessionUnscheduleFromRunLoop");
    if (!common) common = guest_sym("CoreFoundation", "_kCFRunLoopCommonModes");
    if (!m && common) m = ldp(common);
    if (!tramp || !m || !(ctx = guest_scratch(10 * WSZ))) {
        guest_scratch_release(mk);
        return 0;
    }
    stp(ctx + WSZ, DA_MAGIC | (u32)k);
    stp(ctx + 9 * WSZ, tramp);
    src = CF(CFRunLoopSourceCreate, 3, 0, 0, ctx, 0);
    guest_scratch_release(mk);
    if (!src) return 0;
    CF(CFRunLoopAddSource, 3, rl, src, m, 0);
    CF(CFRunLoopSourceSignal, 1, src, 0, 0, 0);
    CF(CFRunLoopWakeUp, 1, rl, 0, 0, 0);
    return src;
}

static void da_defer(cpu_t *c, ga_t sess, ga_t rl, ga_t mode) {
    int k;
    if (!rl || getenv("PPCX_DA_SYNC")) {
        da_deliver(c, sess);
        return;
    }
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16 && g_da_pend[k].sess && !(g_da_pend[k].sess == sess && g_da_pend[k].rl == rl); k++);
    /* already owed */
    if (k < 16 && g_da_pend[k].sess) {
        pthread_mutex_unlock(&g_da_mx);
        return;
    }
    if (k < 16) {
        g_da_pend[k].sess = sess;
        g_da_pend[k].rl = rl;
        g_da_pend[k].src = 0;
        g_da_pend[k].t = da_now();
    }
    pthread_mutex_unlock(&g_da_mx);
    if (k == 16) {
        da_deliver(c, sess);
        return;
    }
    g_da_pend[k].src = da_wake(c, rl, mode, k);
}

static void da_src_done(cpu_t *c, ga_t src) {
    if (src) {
        CF(CFRunLoopSourceInvalidate, 1, src, 0, 0, 0);
        guest_cf_release(c, src);
    }
}

void svc_da_tramp(cpu_t *c) { /* the wake source's perform (info), or the real no-op call */
    u32 info = c->gpr[3], k = info & 0xffffu;
    ga_t sess, src;
    if (da_ev_callout(c)) {
        hook_skip(0);
        return;
    }
    if ((info & ~(reg_t)0xffffu) != DA_MAGIC || k >= 16) {
        hook_skip(0);
        return;
    }
    pthread_mutex_lock(&g_da_mx);
    sess = g_da_pend[k].sess;
    src = g_da_pend[k].src;
    g_da_pend[k].sess = g_da_pend[k].rl = g_da_pend[k].src = 0;
    pthread_mutex_unlock(&g_da_mx);
    if (sess) da_deliver(c, sess);
    da_src_done(c, src);
    hook_skip(0);
}

/* CFRunLoopRunSpecific(rl, ...): callbacks owed to a run loop that has not run for half a second
   (10.6's Installer scheduled its session on one it never ran) are delivered from whichever runs */
void svc_da_runspecific(cpu_t *c) {
    ga_t rl = ga_of(c->gpr[3]), sv[8];
    int k, i;
    for (k = 0; k < 16 && !g_da_pend[k].sess; k++);
    if (k == 16) return;
    for (i = 0; i < 8; i++) sv[i] = ga_of(c->gpr[3 + i]);
    for (;;) {
        ga_t sess = 0, src = 0;
        double now = da_now();
        pthread_mutex_lock(&g_da_mx);
        for (k = 0; k < 16; k++)
            if (g_da_pend[k].sess && (g_da_pend[k].rl == rl || now - g_da_pend[k].t > 0.5)) {
                sess = g_da_pend[k].sess;
                break;
            }
        if (sess) {
            src = g_da_pend[k].src;
            g_da_pend[k].sess = g_da_pend[k].rl = g_da_pend[k].src = 0;
        }
        pthread_mutex_unlock(&g_da_mx);
        if (!sess) break;
        da_src_done(c, src);
        da_deliver(c, sess);
    }
    for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
}

/* DASessionScheduleWithRunLoop(session, rl, mode) / SetDispatchQueue(session, q) */
static void da_sched_any(cpu_t *c, int isrl) {
    ga_t sess = ga_of(c->gpr[3]), rl = ga_of(c->gpr[4]), mode = ga_of(c->gpr[5]);
    int k;
    if (!rl) {
        hook_skip(0);
        return;
    }
    pthread_mutex_lock(&g_da_mx);
    if (!da_is_sched(sess))
        for (k = 0; k < 16; k++)
            if (!g_da_sched[k]) {
                g_da_sched[k] = sess;
                break;
            }
    if (isrl) {
        for (k = 0; k < 16 && g_da_srl[k].sess && g_da_srl[k].sess != sess; k++);
        if (k < 16) {
            g_da_srl[k].sess = sess;
            g_da_srl[k].rl = rl;
            g_da_srl[k].mode = mode;
        }
    }
    pthread_mutex_unlock(&g_da_mx);
    da_defer(c, sess, isrl ? rl : 0, isrl ? mode : 0);
    da_ev_setup(c, sess);
    hook_skip(0);
}

void svc_da_sched(cpu_t *c) {
    da_sched_any(c, 1);
}

static void da_appr_setup(cpu_t *c);
static void da_appr_noteq(ga_t sess, ga_t q);

/* (the queue is retained, as 10.6's DA did: coreservicesd releases its own reference right after - the
   approval request then went to a freed queue, SIGBUS in dispatch_async_f) */
void svc_da_setq(cpu_t *c) {
    ga_t sess = ga_of(c->gpr[3]), q = ga_of(c->gpr[4]);
    da_sched_any(c, 0);
    if (!getenv("PPCX_NO_DAAPPROVAL") && q) {
        static u32 fret;
        reg_t sv[8];
        ga_t a[1] = {q};
        int i;
        if (!fret) fret = guest_sym("libSystem.B.dylib", "_dispatch_retain");
        for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
        if (fret) {
            guest_call(c, fret, 1, a);
            da_appr_noteq(sess, q);
        }
        da_appr_setup(c);
        for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
    }
}

static void da_reg_then(cpu_t *c, ga_t sess) {
    int k;
    ga_t rl = 0, mode = 0;
    if (!da_is_sched(sess)) return;
    for (k = 0; k < 16; k++)
        if (g_da_srl[k].sess == sess) {
            rl = g_da_srl[k].rl;
            mode = g_da_srl[k].mode;
        }
    da_defer(c, sess, rl, mode);
}

/* DARegisterDiskAppearedCallback(session, match, callback, context) */
void svc_da_regapp(cpu_t *c) {
    ga_t sess = ga_of(c->gpr[3]), cb = ga_of(c->gpr[5]), ctx = ga_of(c->gpr[6]);
    int k;
    CFPropertyListRef mt = c->gpr[4] ? nplist(c, ga_of(c->gpr[4])) : NULL;
    if (mt && CFGetTypeID(mt) != CFDictionaryGetTypeID()) {
        CFRelease(mt);
        mt = NULL;
    }
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16 && g_da_app[k].cb; k++);
    if (k < 16) {
        g_da_app[k].match = mt;
        g_da_app[k].sess = sess;
        g_da_app[k].cb = cb;
        g_da_app[k].ctx = ctx;
        g_da_app[k].done = 0;
    }
    pthread_mutex_unlock(&g_da_mx);
    da_reg_then(c, sess);
    da_ev_setup(c, sess);
    hook_skip(0);
}

void svc_da_regidle(cpu_t *c) { /* DARegisterIdleCallback(session, callback, context) */
    ga_t sess = ga_of(c->gpr[3]), cb = ga_of(c->gpr[4]), ctx = ga_of(c->gpr[5]);
    int k;
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16 && g_da_idle[k].cb; k++);
    if (k < 16) {
        g_da_idle[k].sess = sess;
        g_da_idle[k].cb = cb;
        g_da_idle[k].ctx = ctx;
        g_da_idle[k].done = 0;
    }
    pthread_mutex_unlock(&g_da_mx);
    da_reg_then(c, sess);
    hook_skip(0);
}

void svc_da_unreg(cpu_t *c) { /* DAUnregisterCallback(session, callback, context) */
    int k;
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16; k++) {
        if (g_da_app[k].sess == ga_of(c->gpr[3]) && g_da_app[k].cb == ga_of(c->gpr[4])) g_da_app[k].cb = 0;
        if (g_da_idle[k].sess == ga_of(c->gpr[3]) && g_da_idle[k].cb == ga_of(c->gpr[4])) g_da_idle[k].cb = 0;
    }
    pthread_mutex_unlock(&g_da_mx);
    da_ev_unreg(c, ga_of(c->gpr[3]), ga_of(c->gpr[4]));
    hook_skip(0);
}

void svc_da_disk(cpu_t *c) { /* DADiskCreateFromBSDName(alloc, session, name) */
    char nm[64];
    ga_t a = ga_of(c->gpr[5]);
    u32 i;
    if (!a || !mem_mapped(a, 1)) {
        hook_skip(0);
        return;
    }
    for (i = 0; i < sizeof nm - 1 && mem_mapped(a + i, 1) && ld8(a + i); i++) nm[i] = (char)ld8(a + i);
    nm[i] = 0;
    hook_skip(da_token(c, strncmp(nm, "/dev/", 5) ? nm : nm + 5));
}

void svc_da_iomedia(cpu_t *c) { /* DADiskCreateFromIOMedia(alloc, session, io_service_t) */
    static CFTypeRef (*prop)(mach_port_t, CFStringRef, CFAllocatorRef, uint32_t);
    CFTypeRef v;
    char nm[64] = "";
    if (!c->gpr[5]) {
        hook_skip(0);
        return;
    }
    if (!prop) *(void **)&prop = dlsym(RTLD_DEFAULT, "IORegistryEntryCreateCFProperty");
    v = prop ? prop((mach_port_t)c->gpr[5], CFSTR("BSD Name"), NULL, 0) : NULL;
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, nm, sizeof nm, kCFStringEncodingUTF8);
    if (v) CFRelease(v);
    hook_skip(nm[0] ? da_token(c, nm) : 0);
}

void svc_da_volpath(cpu_t *c) { /* DADiskCreateFromVolumePath(alloc, session, CFURLRef) */
    ga_t url = ga_of(c->gpr[5]);
    u32 m = guest_scratch_mark(), buf = guest_scratch(1024);
    ga_t t = 0;
    struct statfs sf;
    char path[1024];
    path[0] = 0;
    if (url && buf && (CF(CFURLGetFileSystemRepresentation, 4, url, 1, buf, 1024) & 0xff)) {
        mem_copyin(path, buf, 1023);
        path[1023] = 0;
    }
    guest_scratch_release(m);
    if (path[0] && !statfs(path, &sf) && !strncmp(sf.f_mntfromname, "/dev/", 5)) t = da_token(c, sf.f_mntfromname + 5);
    if (getenv("PPCX_DALOG")) fprintf(stderr, "[da] DADiskCreateFromVolumePath(%s) -> %08llx\n", path, (u64)t);
    hook_skip(t);
}

static void *da_native(const char *name) { /* +1 native DADisk, or NULL */
    static void *(*sess)(CFAllocatorRef), *(*mk)(CFAllocatorRef, void *, const char *), *session;
    if (!sess) {
        void *h = dlopen("/System/Library/Frameworks/DiskArbitration.framework/DiskArbitration", RTLD_LAZY);
        if (!h) return NULL;
        *(void **)&sess = dlsym(h, "DASessionCreate");
        *(void **)&mk = dlsym(h, "DADiskCreateFromBSDName");
        if (!sess || !mk) {
            sess = NULL;
            return NULL;
        }
    }
    if (!session) session = sess(NULL);
    return session && name && name[0] != '<' ? mk(NULL, session, name) : NULL;
}

void svc_da_desc(cpu_t *c) { /* DADiskCopyDescription(disk) */
    static CFDictionaryRef (*descf)(void *);
    const char *nm = da_name(ga_of(c->gpr[3]));
    void *disk;
    CFDictionaryRef dsc;
    ga_t g = 0;
    if (!nm) {
        hook_skip(0);
        return;
    }
    if ((disk = da_native(nm))) {
        if (!descf) *(void **)&descf = dlsym(RTLD_DEFAULT, "DADiskCopyDescription"); /* (after da_native's dlopen) */
        if (descf && (dsc = descf(disk))) {
            CFMutableDictionaryRef md = CFDictionaryCreateMutableCopy(NULL, 0, dsc);
            static char rootdev[64];
            static int rinit;
            CFStringRef vk;
            if (!rinit) {
                struct statfs rs;
                rinit = 1;
                if (!statfs("/", &rs) && !strncmp(rs.f_mntfromname, "/dev/", 5) &&
                    !access("/System/Volumes/Data", F_OK))
                    snprintf(rootdev, sizeof rootdev, "%s", rs.f_mntfromname + 5);
            }
            /* the sealed system volume is written through its Data volume: writable, as statfs and
               FSGetVolumeInfo say (NSWorkspace, installers); APFS as Mac OS Extended, a kind 10.6 knows */
            if (rootdev[0] && !strcmp(nm, rootdev) && !getenv("PPCX_ROOT_LOCKED"))
                CFDictionarySetValue(md, CFSTR("DAMediaWritable"), kCFBooleanTrue);
            vk = CFDictionaryGetValue(md, CFSTR("DAVolumeKind"));
            if (vk && CFGetTypeID(vk) == CFStringGetTypeID() && CFEqual(vk, CFSTR("apfs")) &&
                !getenv("PPCX_NO_APFS_HPLUS")) {
                CFDictionarySetValue(md, CFSTR("DAVolumeKind"), CFSTR("hfs"));
                CFDictionarySetValue(md, CFSTR("DAVolumeType"), CFSTR("Mac OS Extended (Journaled)"));
            }
            /* as in fstype_10_6 (sys.c) */
            if (vk && guest_tiger() && CFEqual(vk, CFSTR("exfat")))
                CFDictionarySetValue(md, CFSTR("DAVolumeKind"), CFSTR("msdos"));
            g = gcf_any(c, md);
            CFRelease(md);
            CFRelease(dsc);
        }
        CFRelease(disk);
    }
    /* (one that went away: as it was) */
    if (!g && (dsc = da_gone(nm))) {
        g = gcf_any(c, dsc);
        CFRelease(dsc);
    }
    if (getenv("PPCX_DALOG")) fprintf(stderr, "[da] DADiskCopyDescription(%s) -> %08llx\n", nm, (u64)g);
    hook_skip(g);
}

/* DADiskUnmount(disk, options, callback, context) and DADiskEject(disk, options, callback, context): carried
   out with this Mac's diskutil, then the callback is called (dissenter NULL, or a guest DADissenter with
   kDAReturnBusy when diskutil failed). They were accepted and their callback never came: AppleWorks 6's
   installer, quitting, ejects its disc (PBUnmountVol -> FSEjectVolumeSync, which runs its run loop until the
   callback) and waited for ever with no window. PPCX_NO_DAEJECT=1: as before (accepted, nothing done). */
extern char **environ;

static int da_diskutil3(const char *verb, const char *o1, const char *o2, const char *bsd, const char *last) {
    char dev[80];
    pid_t pid;
    int st = -1, k = 0;
    char *argv[8] = {"/usr/sbin/diskutil", (char *)verb};
    k = 2;
    if (o1) argv[k++] = (char *)o1;
    if (o2) argv[k++] = (char *)o2;
    argv[k++] = dev;
    if (last) argv[k++] = (char *)last;
    posix_spawn_file_actions_t fa;
    snprintf(dev, sizeof dev, "/dev/%s", bsd);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    if (posix_spawn(&pid, argv[0], &fa, NULL, argv, environ) == 0) {
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
    }
    posix_spawn_file_actions_destroy(&fa);
    TR(1, "[da] diskutil %s %s -> %d\n", verb, dev, st);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

static int da_diskutil(const char *verb, const char *bsd) {
    return da_diskutil3(verb, 0, 0, bsd, 0);
}

/* DADiskMount[WithArguments](disk, CFURLRef path, options, callback, context, CFStringRef arguments[]), DADiskRename
   (disk, name, options, callback, context) and DADiskClaim(disk, options, release, its context, callback, context):
   the callback never came, and a program waiting for it hung. Mounting and renaming go through diskutil too (its
   mount refuses a mount point it may not use); a claim is granted without telling this Mac.
   PPCX_NO_DAMOUNT=1: as before (accepted, nothing done). */
static void da_finish(cpu_t *c, ga_t disk, int err, ga_t cb, ga_t ctx) {
    ga_t dis = 0;
    if (err) {
        u32 f = guest_sym("DiskArbitration", "_DADissenterCreate");
        if (f) {
            ga_t a[3] = {0, 0xF8DA0001u /* kDAReturnError */, 0};
            dis = guest_call(c, f, 3, a);
        }
    }
    if (cb) {
        ga_t a[3] = {disk, dis, ctx};
        guest_call(c, cb, 3, a);
    }
    hook_skip(0);
}

/* DADiskMount (args: ...WithArguments): diskutil mounts the disk, and the guest's callback gets the result. */
static void da_mount(cpu_t *c, int args) {
    ga_t disk = ga_of(c->gpr[3]), url = ga_of(c->gpr[4]);
    u32 opts = c->gpr[5];
    ga_t cb = ga_of(c->gpr[6]), ctx = ga_of(c->gpr[7]), av = args ? ga_of(c->gpr[8]) : 0;
    int err, ro = 0, k;
    const char *bsd = da_name(disk);
    char whole[64], path[1024] = "";
    if (getenv("PPCX_NO_DAMOUNT") || !bsd) {
        hook_skip(0);
        return;
    }
    for (k = 0; av && k < 16 && mem_mapped(av + WSZ * (u32)k, WSZ) && ldp(av + WSZ * (u32)k); k++) {
        CFStringRef s = guest_cfstring_native(c, ldp(av + WSZ * (u32)k));
        if (s) {
            if (CFStringFind(s, CFSTR("rdonly"), 0).location != kCFNotFound) ro = 1;
            CFRelease(s);
        }
    }
    if (url) {
        u32 m = guest_scratch_mark(), b = guest_scratch(1024);
        if (b && (CF(CFURLGetFileSystemRepresentation, 4, url, 1, b, 1024) & 0xff)) {
            mem_copyin(path, b, 1023);
            path[1023] = 0;
        }
        guest_scratch_release(m);
    }
    snprintf(whole, sizeof whole, "%s", bsd);
    /* kDADiskMountOptionWhole */
    if (opts & 1) {
        char *s = da_part(whole);
        if (s) *s = 0;
    }
    if (!da_part(whole))
        err = da_diskutil("mountDisk", whole);
    else if (path[0]) {
        char o[1100];
        snprintf(o, sizeof o, "-mountPoint=%s", path);
        err = da_diskutil3("mount", ro ? "readOnly" : 0, o, whole, 0);
    } else
        err = da_diskutil3("mount", ro ? "readOnly" : 0, 0, whole, 0);
    da_finish(c, disk, err, cb, ctx);
}

void svc_da_mount(cpu_t *c) {
    da_mount(c, 0);
}

void svc_da_mountargs(cpu_t *c) {
    da_mount(c, 1);
}

void svc_da_rename(cpu_t *c) {
    ga_t disk = ga_of(c->gpr[3]), cb = ga_of(c->gpr[6]), ctx = ga_of(c->gpr[7]);
    const char *bsd = da_name(disk);
    char nm[512] = "";
    int err = -1;
    CFStringRef s = c->gpr[4] ? guest_cfstring_native(c, ga_of(c->gpr[4])) : NULL;
    if (getenv("PPCX_NO_DAMOUNT") || !bsd) {
        if (s) CFRelease(s);
        hook_skip(0);
        return;
    }
    if (s && CFStringGetCString(s, nm, sizeof nm, kCFStringEncodingUTF8) && nm[0])
        err = da_diskutil3("rename", 0, 0, bsd, nm);
    if (s) CFRelease(s);
    da_finish(c, disk, err, cb, ctx);
}

void svc_da_claim(cpu_t *c) {
    if (getenv("PPCX_NO_DAMOUNT")) {
        hook_skip(0);
        return;
    }
    da_finish(c, ga_of(c->gpr[3]), 0, ga_of(c->gpr[7]), ga_of(c->gpr[8]));
}

void svc_da_copymedia(cpu_t *c) { /* DADiskCopyIOMedia(disk) -> io_service_t */
    const char *n = da_name(ga_of(c->gpr[3]));
    CFMutableDictionaryRef d = n && n[0] != '<' ? IOBSDNameMatching(MACH_PORT_NULL, 0, n) : NULL;
    hook_skip(d ? IOServiceGetMatchingService(MACH_PORT_NULL, d) : 0);
}

/* DADiskUnmount and DADiskEject. */
static void da_unmount_eject(cpu_t *c, int eject) {
    ga_t disk = ga_of(c->gpr[3]);
    u32 opts = c->gpr[4];
    ga_t cb = ga_of(c->gpr[5]), ctx = ga_of(c->gpr[6]), dis = 0;
    const char *bsd = da_name(disk);
    char whole[64];
    int err;
    if (getenv("PPCX_NO_DAEJECT") || !bsd) {
        hook_skip(0);
        return;
    }
    snprintf(whole, sizeof whole, "%s", bsd);
    /* kDADiskUnmountOptionWhole */
    {
        char *s = da_part(whole);
        if (s && (eject || (opts & 1))) *s = 0;
    }
    if (eject)
        err = da_diskutil("eject", whole);
    else if (opts & 1)
        err = da_diskutil("unmountDisk", whole);
    else
        err = da_diskutil(da_part(whole) ? "unmount" : "unmountDisk", bsd);
    if (err) {
        u32 f = guest_sym("DiskArbitration", "_DADissenterCreate");
        if (f) {
            ga_t a[3] = {0, 0xF8DA0002u /* kDAReturnBusy */, 0};
            dis = guest_call(c, f, 3, a);
        }
    }
    if (cb) {
        ga_t a[3] = {disk, dis, ctx};
        guest_call(c, cb, 3, a);
    }
    hook_skip(0);
}

void svc_da_unmount(cpu_t *c) {
    da_unmount_eject(c, 0);
}

void svc_da_eject(cpu_t *c) {
    da_unmount_eject(c, 1);
}

/* DADiskGetBSDName(disk): a pointer that lives as long as the process */
void svc_da_bsdname(cpu_t *c) {
    int i = da_slot(ga_of(c->gpr[3]));
    if (i < 0 || g_da_tok[i].name[0] == '<') {
        hook_skip(0);
        return;
    }
    if (!g_da_tok[i].gname) g_da_tok[i].gname = g_copy(c, g_da_tok[i].name, (u32)strlen(g_da_tok[i].name) + 1);
    hook_skip(g_da_tok[i].gname);
}

void svc_da_whole(cpu_t *c) { /* DADiskCopyWholeDisk(disk): "disk1s7" -> "disk1" */
    const char *nm = da_name(ga_of(c->gpr[3]));
    char w[64], *p;
    if (!nm || nm[0] == '<') {
        hook_skip(0);
        return;
    }
    snprintf(w, sizeof w, "%s", nm);
    if ((p = da_part(w))) *p = 0;
    hook_skip(da_token(c, w));
}

/* ---- DiskArbitration: disks that arrive, go, or change (a volume mounted, unmounted, renamed) ----
   Only the disks there were at the start were reported. A native session on a thread of ours hears of the rest; each
   event is kept, and a message to a port of ours wakes the guest's session on its run loop (a guest CFMachPort whose
   callout is the hooked DAApprovalSessionUnscheduleFromRunLoop), where the registered callbacks are called, the
   registration's match and watch lists applied. A session with a dispatch queue is served on the main run loop.
   Not coreservicesd: svc_mntnotify tells it of mounts. PPCX_NO_DAEVENTS=1: as before. Test: tests/ppc/daq. */
#define DA_EMAGIC 0xda5b0000u
#define DA_NEV 256

/* kind 1 appeared, 2 disappeared, 3 changed */
static struct {
    int kind;
    char bsd[64];
    CFDictionaryRef desc;
    CFArrayRef keys;
} g_dae[DA_NEV];

static u32 g_dae_n;

static struct {
    ga_t sess, cb, ctx;
    int kind;
    CFDictionaryRef match;
    CFArrayRef watch;
} g_da_ereg[32];

static struct {
    ga_t sess, mp;
    u32 seen;
    mach_port_t port;
} g_da_es[16];

static int g_da_eidle;

static int da_ev_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *b = strrchr(g_exe_path, '/');
        v = !getenv("PPCX_NO_DAEVENTS") && strcmp(b ? b + 1 : g_exe_path, "coreservicesd");
    }
    return v;
}

static CFDictionaryRef da_desc_native(const char *bsd) {
    static CFDictionaryRef (*descf)(void *);
    void *d = da_native(bsd);
    CFDictionaryRef r = NULL;
    if (!d) return NULL;
    if (!descf) *(void **)&descf = dlsym(RTLD_DEFAULT, "DADiskCopyDescription");
    if (descf) r = descf(d);
    CFRelease(d);
    return r;
}

static CFDictionaryRef da_gone(const char *bsd) { /* +1: a disk's description when it went */
    CFDictionaryRef r = NULL;
    u32 i;
    pthread_mutex_lock(&g_da_mx);
    for (i = g_dae_n; i > 0 && i + DA_NEV > g_dae_n && !r; i--)
        if (g_dae[(i - 1) % DA_NEV].kind == 2 && !strcmp(g_dae[(i - 1) % DA_NEV].bsd, bsd))
            r = g_dae[(i - 1) % DA_NEV].desc;
    if (r) CFRetain(r);
    pthread_mutex_unlock(&g_da_mx);
    return r;
}

static void da_match_one(const void *k, const void *v, void *x) {
    void **a = x;
    const void *h = CFDictionaryGetValue(a[0], k);
    if (!h || !CFEqual(h, v)) *(int *)a[1] = 0;
}

static int da_matches_d(CFDictionaryRef m, CFDictionaryRef d) {
    int ok = 1;
    void *a[2] = {(void *)d, &ok};
    if (!m) return 1;
    if (!d) return 0;
    CFDictionaryApplyFunction(m, da_match_one, a);
    return ok;
}

static int da_matches(CFDictionaryRef m, const char *bsd) {
    CFDictionaryRef d;
    int r;
    if (!da_ev_on()) return 1;
    d = da_desc_native(bsd);
    r = da_matches_d(m, d);
    if (d) CFRelease(d);
    return r;
}

static void da_ev_push(int kind, void *disk, CFArrayRef keys) { /* on our thread */
    static const char *(*bsdf)(void *);
    static CFDictionaryRef (*descf)(void *);
    const char *n;
    int k;
    u32 i;
    CFDictionaryRef d;
    if (!bsdf) {
        *(void **)&bsdf = dlsym(RTLD_DEFAULT, "DADiskGetBSDName");
        *(void **)&descf = dlsym(RTLD_DEFAULT, "DADiskCopyDescription");
    }
    if (!g_da_eidle || !bsdf || !descf || !(n = bsdf(disk))) return;
    d = descf(disk);
    pthread_mutex_lock(&g_da_mx);
    /* (its volume is forgotten by now: as last heard) */
    if (kind == 2 && !(d && CFDictionaryContainsKey(d, CFSTR("DAVolumeName"))))
        for (i = g_dae_n; i > 0 && i + DA_NEV > g_dae_n; i--)
            if (g_dae[(i - 1) % DA_NEV].desc && !strcmp(g_dae[(i - 1) % DA_NEV].bsd, n)) {
                if (d) CFRelease(d);
                d = CFRetain(g_dae[(i - 1) % DA_NEV].desc);
                break;
            }
    i = g_dae_n++ % DA_NEV;
    if (g_dae[i].desc) CFRelease(g_dae[i].desc);
    if (g_dae[i].keys) CFRelease(g_dae[i].keys);
    g_dae[i].kind = kind;
    snprintf(g_dae[i].bsd, sizeof g_dae[i].bsd, "%s", n);
    g_dae[i].desc = d;
    g_dae[i].keys = keys ? CFRetain(keys) : NULL;
    for (k = 0; k < 16; k++)
        if (g_da_es[k].port) {
            mach_msg_header_t h;
            memset(&h, 0, sizeof h);
            /* 'DAEV' */
            h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
            h.msgh_size = sizeof h;
            h.msgh_remote_port = g_da_es[k].port;
            h.msgh_id = 0x44414556;
            mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        }
    pthread_mutex_unlock(&g_da_mx);
    if (getenv("PPCX_DALOG"))
        fprintf(stderr, "[da] %s %s\n", n, kind == 1 ? "appeared" : kind == 2 ? "disappeared" : "changed");
}

static void da_ev_app(void *d, void *x) {
    (void)x;
    da_ev_push(1, d, NULL);
}

static void da_ev_dis(void *d, void *x) {
    (void)x;
    da_ev_push(2, d, NULL);
}

static void da_ev_chg(void *d, CFArrayRef k, void *x) {
    (void)x;
    da_ev_push(3, d, k);
}

static void da_ev_idle(void *x) {
    if (!g_da_eidle) {
        g_da_eidle = 1;
        dispatch_semaphore_signal(x);
    }
}

static void *da_ev_thread(void *x) {
    void *h = dlopen("/System/Library/Frameworks/DiskArbitration.framework/DiskArbitration", RTLD_LAZY), *s;
    void *(*mk)(CFAllocatorRef);
    void (*app)(void *, CFDictionaryRef, void (*)(void *, void *), void *),
        (*dis)(void *, CFDictionaryRef, void (*)(void *, void *), void *);
    void (*chg)(void *, CFDictionaryRef, CFArrayRef, void (*)(void *, CFArrayRef, void *), void *),
        (*idle)(void *, void (*)(void *), void *), (*sch)(void *, CFRunLoopRef, CFStringRef);
    if (!h) return NULL;
    *(void **)&mk = dlsym(h, "DASessionCreate");
    *(void **)&app = dlsym(h, "DARegisterDiskAppearedCallback");
    *(void **)&dis = dlsym(h, "DARegisterDiskDisappearedCallback");
    *(void **)&chg = dlsym(h, "DARegisterDiskDescriptionChangedCallback");
    *(void **)&idle = dlsym(h, "DARegisterIdleCallback");
    *(void **)&sch = dlsym(h, "DASessionScheduleWithRunLoop");
    if (!mk || !app || !dis || !chg || !idle || !sch || !(s = mk(NULL))) return NULL;
    app(s, NULL, da_ev_app, NULL);
    dis(s, NULL, da_ev_dis, NULL);
    chg(s, NULL, NULL, da_ev_chg, NULL);
    idle(s, da_ev_idle, x);
    sch(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    CFRunLoopRun();
    return NULL;
}

/* a session both scheduled and with a callback: its port, and our thread */
static void da_ev_setup(cpu_t *c, ga_t sess) {
    static u32 fmp, tramp;
    static int thr;
    int k, i, want = 0;
    ga_t rl = 0, mode = 0;
    u32 mk, ctx;
    ga_t src, a[5];
    mach_port_t p = 0;
    if (!da_ev_on() || !sess || !da_is_sched(sess)) return;
    for (k = 0; k < 16; k++) {
        if (g_da_app[k].cb && g_da_app[k].sess == sess) want = 1;
        if (g_da_es[k].sess == sess) return;
    }
    for (k = 0; k < 32; k++)
        if (g_da_ereg[k].cb && g_da_ereg[k].sess == sess) want = 1;
    for (i = 0; i < 16 && g_da_es[i].sess; i++);
    if (!want || i == 16) return;
    for (k = 0; k < 16; k++)
        if (g_da_srl[k].sess == sess) {
            rl = g_da_srl[k].rl;
            mode = g_da_srl[k].mode;
        }
    if (!rl) {
        u32 cm = guest_sym("CoreFoundation", "_kCFRunLoopCommonModes");
        rl = CF(CFRunLoopGetMain, 0, 0, 0, 0, 0);
        mode = cm ? ldp(cm) : 0;
    }
    if (!fmp) fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
    if (!tramp) tramp = guest_sym("DiskArbitration", "_DAApprovalSessionUnscheduleFromRunLoop");
    if (!rl || !mode || !fmp || !tramp ||
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS)
        return;
    /* (what is there now is heard first: only what comes after is told) */
    if (!thr) {
        pthread_t t;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        thr = 1;
        if (!pthread_create(&t, NULL, da_ev_thread, sem)) {
            pthread_detach(t);
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        }
    }
    mk = guest_scratch_mark();
    ctx = guest_scratch(5 * WSZ);
    stp(ctx + WSZ, DA_EMAGIC | (u32)i);
    a[0] = 0;
    a[1] = p;
    a[2] = tramp;
    a[3] = ctx;
    a[4] = 0;
    g_da_es[i].mp = guest_call(c, fmp, 5, a);
    guest_scratch_release(mk);
    if (!g_da_es[i].mp) return;
    if ((src = CF(CFMachPortCreateRunLoopSource, 3, 0, g_da_es[i].mp, 0, 0)))
        CF(CFRunLoopAddSource, 3, rl, src, mode, 0);
    pthread_mutex_lock(&g_da_mx);
    g_da_es[i].seen = g_dae_n;
    g_da_es[i].sess = sess;
    g_da_es[i].port = p;
    pthread_mutex_unlock(&g_da_mx);
}

static void da_ev_reg(cpu_t *c, int kind, ga_t match, ga_t watch, ga_t cb, ga_t ctx) {
    ga_t sess = ga_of(c->gpr[3]);
    int k;
    CFPropertyListRef m = match ? nplist(c, match) : NULL, w = watch ? nplist(c, watch) : NULL;
    if (m && CFGetTypeID(m) != CFDictionaryGetTypeID()) {
        CFRelease(m);
        m = NULL;
    }
    if (w && CFGetTypeID(w) != CFArrayGetTypeID()) {
        CFRelease(w);
        w = NULL;
    }
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 32 && g_da_ereg[k].cb; k++);
    if (k < 32) {
        g_da_ereg[k].sess = sess;
        g_da_ereg[k].cb = cb;
        g_da_ereg[k].ctx = ctx;
        g_da_ereg[k].kind = kind;
        g_da_ereg[k].match = m;
        g_da_ereg[k].watch = w;
    }
    pthread_mutex_unlock(&g_da_mx);
    da_ev_setup(c, sess);
    hook_skip(0);
}

/* (session, match, callback, context) */
void svc_da_regdis(cpu_t *c) {
    da_ev_reg(c, 2, ga_of(c->gpr[4]), 0, ga_of(c->gpr[5]), ga_of(c->gpr[6]));
}

/* (session, match, watch, callback, context) */
void svc_da_regchg(cpu_t *c) {
    da_ev_reg(c, 3, ga_of(c->gpr[4]), ga_of(c->gpr[5]), ga_of(c->gpr[6]), ga_of(c->gpr[7]));
}

static void da_ev_unreg(cpu_t *c, ga_t sess, ga_t cb) {
    int k;
    (void)c;
    for (k = 0; k < 32; k++)
        if (g_da_ereg[k].cb == cb && g_da_ereg[k].sess == sess) g_da_ereg[k].cb = 0;
}

/* DASessionUnscheduleFromRunLoop(session, rl, mode): its address may be another's later */
void svc_da_unsched(cpu_t *c) {
    ga_t sess = ga_of(c->gpr[3]), mp = 0;
    int k;
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16; k++) {
        /* (its port goes with the guest's CFMachPort) */
        if (sess && g_da_es[k].sess == sess) {
            mp = g_da_es[k].mp;
            memset(&g_da_es[k], 0, sizeof g_da_es[k]);
        }
        if (da_ev_on() && g_da_sched[k] == sess) g_da_sched[k] = 0;
        if (da_ev_on() && g_da_srl[k].sess == sess) g_da_srl[k].sess = 0;
    }
    pthread_mutex_unlock(&g_da_mx);
    if (mp) CF(CFMachPortInvalidate, 1, mp, 0, 0, 0);
    hook_skip(0);
}

static int da_ev_callout(cpu_t *c) { /* (CFMachPortRef port, msg, size, info) */
    u32 info = c->gpr[6], i = info & 0xffffu;
    int k;
    if ((info & ~(reg_t)0xffffu) != DA_EMAGIC || i >= 16 || !g_da_es[i].mp || g_da_es[i].mp != ga_of(c->gpr[3]))
        return 0;
    for (;;) {
        int kind;
        char bsd[64];
        CFDictionaryRef d;
        CFArrayRef keys;
        ga_t sess = g_da_es[i].sess;
        u32 e;
        pthread_mutex_lock(&g_da_mx);
        if (!sess || g_da_es[i].seen >= g_dae_n) {
            pthread_mutex_unlock(&g_da_mx);
            break;
        }
        if (g_dae_n - g_da_es[i].seen > DA_NEV) g_da_es[i].seen = g_dae_n - DA_NEV;
        e = g_da_es[i].seen++ % DA_NEV;
        kind = g_dae[e].kind;
        snprintf(bsd, sizeof bsd, "%s", g_dae[e].bsd);
        if ((d = g_dae[e].desc)) CFRetain(d);
        if ((keys = g_dae[e].keys)) CFRetain(keys);
        pthread_mutex_unlock(&g_da_mx);
        if (kind == 1) {
            for (k = 0; k < 16; k++)
                if (g_da_app[k].cb && g_da_app[k].sess == sess && g_da_app[k].done &&
                    da_matches_d(g_da_app[k].match, d)) {
                    ga_t a[2];
                    a[0] = da_token(c, bsd);
                    a[1] = g_da_app[k].ctx;
                    if (a[0]) guest_call(c, g_da_app[k].cb, 2, a);
                }
        } else
            for (k = 0; k < 32; k++)
                if (g_da_ereg[k].cb && g_da_ereg[k].kind == kind && g_da_ereg[k].sess == sess &&
                    da_matches_d(g_da_ereg[k].match, d)) {
                    ga_t a[3];
                    int hit = !g_da_ereg[k].watch;
                    CFIndex j;
                    for (j = 0; !hit && keys && j < CFArrayGetCount(g_da_ereg[k].watch); j++)
                        hit = CFArrayContainsValue(
                            keys, CFRangeMake(0, CFArrayGetCount(keys)), CFArrayGetValueAtIndex(g_da_ereg[k].watch, j));
                    if (kind == 3 && !hit) continue;
                    a[0] = da_token(c, bsd);
                    a[1] = kind == 3 ? (keys ? gcf_any(c, keys) : 0) : g_da_ereg[k].ctx;
                    a[2] = g_da_ereg[k].ctx;
                    if (a[0]) guest_call(c, g_da_ereg[k].cb, kind == 3 ? 3 : 2, a);
                }
        if (d) CFRelease(d);
        if (keys) CFRelease(keys);
    }
    return 1;
}

/* ---- Authorization Services ----
   The 10.6 Security asks securityd for authorizations over MIG; authorization lives in authd now
   (XPC) and AuthorizationCreate failed with errAuthorizationInvalidSet-like 1, so nothing could get
   admin rights (Adobe CS2's installer: "AuthorizationCreate failed"). The calls go to this Mac's
   Security: AuthorizationRefs are small numbers into a table, item sets are converted (16-byte
   big-endian AuthorizationItem {name, valueLength, value, flags}) and sets coming back are guest
   copies freed by AuthorizationFreeItemSet. AuthorizationExecuteWithPrivileges runs a PowerPC tool
   through Behistun's launcher (real uid 0 too, as bash drops an effective-only one), and the pipe
   becomes a guest FILE. PPCX_NO_AUTH=1 leaves it to the guest; PPCX_AUTHLOG=1 logs. */

int svc_auth_on(void) {
    return !getenv("PPCX_NO_AUTH");
}

static int auth_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_AUTHLOG") ? 1 : 0;
    return v;
}

#define AUTH_N 256
static AuthorizationRef g_auth[AUTH_N];
static pthread_mutex_t g_auth_mx = PTHREAD_MUTEX_INITIALIZER;

static u32 auth_put(AuthorizationRef r) {
    u32 i;
    if (!r) return 0;
    pthread_mutex_lock(&g_auth_mx);
    for (i = 1; i < AUTH_N && g_auth[i]; i++);
    if (i < AUTH_N) g_auth[i] = r;
    pthread_mutex_unlock(&g_auth_mx);
    return i < AUTH_N ? 0xa0700000u | i : 0;
}

static AuthorizationRef auth_get(ga_t g) {
    return (g & ~(ga_t)0xfffffu) == 0xa0700000u && (g & 0xfffff) < AUTH_N ? g_auth[g & 0xfffff] : NULL;
}

/* a guest set as native (items in it[], at most 32; pointers into guest memory) */
static AuthorizationItemSet *aset_in(ga_t g, AuthorizationItemSet *s, AuthorizationItem *it) {
    u32 n;
    ga_t gi;
    u32 i;
    if (!g || !mem_mapped(g, 2 * WSZ)) return NULL;
    n = ld32(g);
    gi = ldp(g + WSZ);
    if (n > 32) n = 32;
    if (!gi || !mem_mapped(gi, n * 4 * WSZ)) n = 0;
    for (i = 0; i < n; i++) {
        ga_t w = gi + 4 * WSZ * i, nm = ldp(w), v = ldp(w + 2 * WSZ);
        it[i].name = nm ? GPTR(nm) : NULL;
        it[i].valueLength = (u32)ldl(w + WSZ);
        it[i].value = v ? GPTR(v) : NULL;
        it[i].flags = ld32(w + 3 * WSZ);
    }
    s->count = n;
    s->items = it;
    return s;
}

/* a native set as a guest copy (one guest malloc block), the native one freed */
static ga_t aset_out(cpu_t *c, AuthorizationItemSet *s) {
    u32 need;
    ga_t g, p;
    u32 i;
    if (!s) return 0;
    need = 2 * WSZ + 4 * WSZ * (s->count ? s->count : 1);
    for (i = 0; i < s->count; i++)
        need += (u32)(s->items[i].name ? strlen(s->items[i].name) + 1 : 0) + (u32)s->items[i].valueLength + 8;
    if (!(g = g_malloc(c, need))) {
        AuthorizationFreeItemSet(s);
        return 0;
    }
    memset(GPTR(g), 0, need);
    st32(g, s->count);
    stp(g + WSZ, g + 2 * WSZ);
    p = g + 2 * WSZ + 4 * WSZ * (s->count ? s->count : 1);
    for (i = 0; i < s->count; i++) {
        ga_t w = g + 2 * WSZ + 4 * WSZ * i;
        if (s->items[i].name) {
            u32 n = (u32)strlen(s->items[i].name) + 1;
            memcpy(GPTR(p), s->items[i].name, n);
            stp(w, p);
            p += n;
        }
        stl(w + WSZ, (ga_t)(s->items[i].valueLength));
        if (s->items[i].value) {
            memcpy(GPTR(p), s->items[i].value, s->items[i].valueLength);
            stp(w + 2 * WSZ, p);
            p += (u32)s->items[i].valueLength;
        }
        st32(w + 3 * WSZ, s->items[i].flags);
        p = (p + 3) & ~(ga_t)3u;
    }
    AuthorizationFreeItemSet(s);
    return g;
}

/* Is the program at p a PowerPC one (Mach-O without a slice for this Mac, or CFM)? */
static int auth_is_ppc(const char *p) {
    unsigned char h[8];
    int fd = open(p, O_RDONLY), r = 0;
    if (fd < 0) return 0;
    if (read(fd, h, 8) == 8) {
        u32 m = (u32)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3], ct = (u32)h[4] << 24 | h[5] << 16 | h[6] << 8 | h[7];
        if ((m | 1) == 0xfeedfacf && (ct & 0xffffff) == 18) /* (32 or 64 bits) */
            r = 1;
        else if (!memcmp(h, "Joy!peff", 8))
            r = 1;
        else if (m == 0xcafebabe) {
            u32 i, fa[5], ppc = 0, x86 = 0, arm = 0;
            for (i = 0; i < ct && i < 8; i++) {
                u32 cpu;
                if (read(fd, fa, 20) != 20) break;
                cpu = __builtin_bswap32(fa[0]);
                if ((cpu & 0xffffff) == 18)
                    ppc = 1;
                else if (cpu == 0x01000007) /* (i386 is none: this macOS runs no 32-bit code) */
                    x86 = 1;
                else if (cpu == 0x0100000c)
                    arm = 1;
            }
            r = ppc && !x86 && !arm;
        }
    }
    close(fd);
    return r;
}

typedef OSStatus (*aewp_t)(AuthorizationRef, const char *, AuthorizationFlags, char *const *, FILE **);

/* One Authorization Services function, made with this Mac's Security. */
static void auth_call(cpu_t *c, int which) {
    ga_t R[11];
    int i;
    OSStatus e = errAuthorizationInternal;
    AuthorizationItemSet rs, es;
    AuthorizationItem ri[32], ei[32];
    for (i = 3; i < 11; i++) R[i] = ga_of(c->gpr[i]);
    switch (which) {
    case 0: { /* Create(rights, environment, flags, AuthorizationRef *) */
        AuthorizationRef r = NULL;
        e = AuthorizationCreate(aset_in(R[3], &rs, ri), aset_in(R[4], &es, ei), R[5], R[6] ? &r : NULL);
        if (R[6]) {
            u32 g = e ? 0 : auth_put(r);
            if (!e && !g) {
                AuthorizationFree(r, 0);
                e = errAuthorizationInternal;
            }
            putp(R[6], g);
        }
        break;
    }
    case 1: { /* Free(ref, flags) */
        AuthorizationRef r = auth_get(R[3]);
        if (!r) {
            e = errAuthorizationInvalidRef;
            break;
        }
        e = AuthorizationFree(r, R[4]);
        pthread_mutex_lock(&g_auth_mx);
        g_auth[R[3] & 0xfffff] = NULL;
        pthread_mutex_unlock(&g_auth_mx);
        break;
    }
    case 2: { /* CopyRights(ref, rights, environment, flags, AuthorizationRights **) */
        AuthorizationRights *out = NULL;
        AuthorizationRef r = auth_get(R[3]);
        if (!r) {
            e = errAuthorizationInvalidRef;
            break;
        }
        e = AuthorizationCopyRights(r, aset_in(R[4], &rs, ri), aset_in(R[5], &es, ei), R[6], R[7] ? &out : NULL);
        if (R[7])
            putp(R[7], e ? 0 : aset_out(c, out));
        else if (out)
            AuthorizationFreeItemSet(out);
        break;
    }
    case 3: { /* CopyInfo(ref, tag, AuthorizationItemSet **) */
        AuthorizationItemSet *out = NULL;
        AuthorizationRef r = auth_get(R[3]);
        if (!r) {
            e = errAuthorizationInvalidRef;
            break;
        }
        e = AuthorizationCopyInfo(r, P(R[4]), &out);
        if (R[5])
            putp(R[5], e ? 0 : aset_out(c, out));
        else if (out)
            AuthorizationFreeItemSet(out);
        break;
    }
    /* FreeItemSet: our copy */
    case 4:
        g_free(c, R[3]);
        e = 0;
        break;
    case 5: { /* MakeExternalForm(ref, AuthorizationExternalForm *): 32 opaque bytes */
        AuthorizationRef r = auth_get(R[3]);
        AuthorizationExternalForm x;
        if (!r) {
            e = errAuthorizationInvalidRef;
            break;
        }
        if (!(e = AuthorizationMakeExternalForm(r, &x)) && R[4] && mem_mapped(R[4], sizeof x))
            memcpy(GPTR(R[4]), &x, sizeof x);
        break;
    }
    case 6: { /* CreateFromExternalForm(form, AuthorizationRef *) */
        AuthorizationExternalForm x;
        AuthorizationRef r = NULL;
        if (!R[3] || !mem_mapped(R[3], sizeof x)) {
            e = errAuthorizationInvalidPointer;
            break;
        }
        memcpy(&x, GPTR(R[3]), sizeof x);
        e = AuthorizationCreateFromExternalForm(&x, &r);
        putp(R[4], e ? 0 : auth_put(r));
        break;
    }
    case 7: { /* ExecuteWithPrivileges(ref, tool, options, char *const *args, FILE **pipe) */
        static aewp_t aewp;
        AuthorizationRef r = auth_get(R[3]);
        char tool[1024] = "", *argv[72], logp[1200];
        const char *run;
        u32 k = 0;
        ga_t ga = R[6];
        u32 n;
        FILE *pipe = NULL;
        if (!aewp) *(void **)&aewp = dlsym(RTLD_DEFAULT, "AuthorizationExecuteWithPrivileges");
        if (R[4] && mem_mapped(R[4], 1)) {
            for (n = 0; n < sizeof tool - 1 && ld8(R[4] + n); n++) tool[n] = (char)ld8(R[4] + n);
            tool[n] = 0;
        }
        run = tool;
        if (tool[0] && auth_is_ppc(tool)) {
            const char *h = getenv("HOME"), *bn = strrchr(tool, '/');
            snprintf(logp, sizeof logp, "%s/Library/Logs/Behistun/%s (admin).log", h ? h : "/tmp", bn ? bn + 1 : tool);
            argv[k++] = "-e";
            /* (the helper's 077 made Adobe CS2's new folders root-only) */
            argv[k++] = "($<, $>) = (0, 0); umask 022;"
                        " delete @ENV{qw(OAH_GUEST_EXE CFProcessPath PPCX_GUEST_CFPP IFS CDPATH ENV BASH_ENV)};"
                        " $ENV{PATH} = '/usr/bin:/bin:/usr/sbin:/sbin';"
                        " @ARGV = map { /\\A(.*)\\z/s ? $1 : $_ } @ARGV;"
                        " my $log = shift @ARGV; open(STDERR, '>>', $log); exec { $ARGV[0] } @ARGV or exit 127;";
            argv[k++] = logp;
            /* in this user's GUI session (launchctl asuser): the authorization helper's child is outside it, and a
               PowerPC program with windows got its clicks and keys late or not at all (Adobe CS2's installer, which
               relaunches itself as root: rows and buttons vanished, the Quit button stayed pressed).
               PPCX_AUTH_NOASUSER=1: started directly, as before */
            static char uidb[16];
            /* skip launchctl asuser when already root: asuser 0 moves the child out of the caller's GUI/bootstrap
             * session and breaks CFMessagePort (e.g. Adobe SelfHealing MoverTool) */
            if (!getenv("PPCX_AUTH_NOASUSER") && getuid() != 0) {
                snprintf(uidb, sizeof uidb, "%u", (unsigned)getuid());
                argv[k++] = "/bin/launchctl";
                argv[k++] = "asuser";
                argv[k++] = uidb;
            }
            argv[k++] = "/Library/Behistun/behistun";
            argv[k++] = tool;
            run = "/usr/bin/perl";
        }
        for (i = 0; ga && k < 70; i++) {
            ga_t a = guest_read_ptr(ga + WSZ * i);
            if (!a || !mem_mapped(a, 1)) break;
            argv[k++] = GPTR(a);
        }
        argv[k] = NULL;
        if (!r || !aewp) {
            e = !r ? errAuthorizationInvalidRef : errAuthorizationInternal;
        } else
            e = aewp(r, run, R[5], argv, R[7] ? &pipe : NULL);
        fprintf(stderr, "[auth] AuthorizationExecuteWithPrivileges(%s) -> %d\n", tool, (int)e);
        if (R[7]) {
            ga_t gfp = 0;
            if (!e && pipe) {
                int fd = dup(fileno(pipe));
                u32 m = guest_scratch_mark();
                fclose(pipe);
                if (fd >= 0) {
                    static u32 f;
                    gfp = g_call(c, "libSystem.B.dylib", "_fdopen", &f, 2, (u32)fd, guest_strdup("r+"), 0, 0);
                }
                guest_scratch_release(m);
            }
            putp(R[7], gfp);
        }
        break;
    }
    }
    if (auth_log()) fprintf(stderr, "[auth] call %d -> %d\n", which, (int)e);
    hook_skip((u32)e);
}

void svc_auth_create(cpu_t *c) {
    auth_call(c, 0);
}

void svc_auth_free(cpu_t *c) {
    auth_call(c, 1);
}

void svc_auth_copyrights(cpu_t *c) {
    auth_call(c, 2);
}

void svc_auth_copyinfo(cpu_t *c) {
    auth_call(c, 3);
}

void svc_auth_freeset(cpu_t *c) {
    auth_call(c, 4);
}

void svc_auth_mkext(cpu_t *c) {
    auth_call(c, 5);
}

void svc_auth_fromext(cpu_t *c) {
    auth_call(c, 6);
}

void svc_auth_exec(cpu_t *c) {
    auth_call(c, 7);
}

/* ---- QuickDraw print jobs (application/pictwps; liboah's oah_prt.h) ----
   A Carbon app that prints with QuickDraw (AppleWorks 6) has the 10.6 printing system spool "pictwps"
   data (QuickDraw PICTs behind an 'rbDG' 00 01 header), which 10.6's cupsd turned into PostScript with
   its PowerPC pictwpstops filter. Today's CUPS knows neither, and the job reached the printer as raw
   data. The guest's cupsPrintFiles2 is hooked: each pictwps file is turned into PostScript by Snow
   Leopard's own pictwpstops (ROOT/usr/libexec/cups/filter/pictwpstops) run under Behistun with the
   queue's PPD, and the PostScript is printed instead; the temporary files go when the call returns.
   PPCX_NO_PICTWPS=1 turns it off. */

int svc_prt_on(void) {
    return !getenv("PPCX_NO_PICTWPS");
}

static char g_prt_files[16][1100], g_prt_ppd[1100];
static int g_prt_n;
static u32 g_prt_arr; /* guest array of the converted names */

static int prt_is_pictwps(const char *f) {
    unsigned char h[6];
    int fd = open(f, O_RDONLY), n;
    if (fd < 0) return 0;
    n = (int)read(fd, h, sizeof h);
    close(fd);
    return n == 6 && !memcmp(h, "rbDG\0\1", 6);
}

static const char *prt_ppd(const char *printer) {
    static void *lib;
    static const char *(*getppd)(const char *);
    if (!lib) lib = dlopen("/usr/lib/libcups.2.dylib", RTLD_LAZY);
    if (lib && !getppd) *(void **)&getppd = dlsym(lib, "cupsGetPPD");
    return getppd && printer ? getppd(printer) : NULL;
}

static void shell_quote(const char *s, char *o, size_t n) { /* single-quoted shell text */
    size_t k = 0;
    for (; *s && k + 5 < n; s++) {
        if (*s == '\'') {
            o[k++] = '\'';
            o[k++] = '\\';
            o[k++] = '\'';
        }
        o[k++] = *s;
    }
    o[k] = 0;
}

/* Converts a QuickDraw print job (PICT) into PostScript with 10.6's own filter pictwpstops. 0: out is written. */
static int prt_convert(const char *in, const char *out, const char *ppd, const char *title) {
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    char cmd[8192], filt[1100], t[256], qin[1500], qout[1500], qppd[1500];
    int st = -1, i;
    pid_t p;
    snprintf(filt, sizeof filt, "%s/usr/libexec/cups/filter/pictwpstops", root);
    if (access(filt, X_OK)) {
        fprintf(stderr, "[print] %s missing: QuickDraw print job left as is\n", filt);
        return -1;
    }
    for (i = 0; title && title[i] && i < (int)sizeof t - 1; i++) t[i] = title[i] == '\'' ? ' ' : title[i];
    t[title ? i : 0] = 0;
    shell_quote(in, qin, sizeof qin);
    shell_quote(out, qout, sizeof qout);
    shell_quote(ppd ? ppd : "", qppd, sizeof qppd);
    snprintf(cmd, sizeof cmd,
        "cd '%s' && unset OAH_GUEST_EXE CFProcessPath PPCX_GUEST_CFPP OAH_RLAUNCH OAH_RLAUNCH_CHILD OAH_TRANSLATE_LINK "
        "OAH_OPEN_DOCS OAH_PRINT_DOCS OAH_RLAUNCH_FWDPID; PPD='%s' exec ./behistun '%s' 1 \"$USER\" '%s' 1 '' '%s' > '%s' 2>/dev/null",
        root, qppd, filt, t, qin, qout);
    p = fork();
    if (p == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    if (p < 0) return -1;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR);
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static void gstr_in(ga_t a, char *b, size_t n) {
    size_t i;
    for (i = 0; a && i + 1 < n && mem_mapped(a + ga_of(i), 1) && ld8(a + ga_of(i)); i++) b[i] = (char)ld8(a + ga_of(i));
    b[a ? i : 0] = 0;
}

/* cupsPrintFiles2(http, name, num_files, const char **files, title, num_options, options) */
void svc_prt_files(cpu_t *c) {
    char name[256], title[256];
    u32 nf = c->gpr[5];
    ga_t files = ga_of(c->gpr[6]);
    u32 i, conv = 0;
    const char *ppd = NULL;
    g_prt_n = 0;
    g_prt_ppd[0] = 0;
    if (!files || !nf || nf > 16 || !mem_mapped(files, nf * WSZ)) return;
    gstr_in(ga_of(c->gpr[4]), name, sizeof name);
    gstr_in(ga_of(c->gpr[7]), title, sizeof title);
    for (i = 0; i < nf; i++) {
        char f[1100], out[1100];
        g_prt_files[i][0] = 0;
        gstr_in(ldp(files + WSZ * i), f, sizeof f);
        if (!f[0] || !prt_is_pictwps(f)) continue;
        if (!ppd && !(ppd = prt_ppd(name)))
            fprintf(stderr, "[print] no PPD for \"%s\"; converting without one\n", name);
        if (ppd && !g_prt_ppd[0]) snprintf(g_prt_ppd, sizeof g_prt_ppd, "%s", ppd);
        snprintf(out, sizeof out, "%s/behistun-pictwps-%d-%u.ps", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp",
            (int)getpid(), i);
        if (prt_convert(f, out, g_prt_ppd[0] ? g_prt_ppd : NULL, title)) {
            fprintf(stderr, "[print] pictwpstops failed for %s: sent as is\n", f);
            unlink(out);
            continue;
        }
        snprintf(g_prt_files[i], sizeof g_prt_files[i], "%s", out);
        conv++;
        fprintf(stderr,
            "[print] QuickDraw job (pictwps) for \"%s\" converted to PostScript by Snow Leopard's pictwpstops\n", name);
    }
    if (conv) { /* a guest array with the converted names (in guest memory) in their places */
        if (!g_prt_arr) g_prt_arr = (u32)mem_alloc(0, 0x10000, MEM_LOW);
        if (!g_prt_arr) return;
        for (i = 0; i < nf; i++) {
            u32 s = g_prt_arr + 0x80 + i * 0x400;
            if (g_prt_files[i][0]) {
                mem_copyout(s, g_prt_files[i], strlen(g_prt_files[i]) + 1);
                stp(g_prt_arr + WSZ * i, s);
            } else
                stp(g_prt_arr + WSZ * i, ldp(files + WSZ * i));
        }
        g_prt_n = (int)nf;
        c->gpr[6] = g_prt_arr;
    }
}

void svc_prt_files_ret(cpu_t *c, ga_t a0) {
    int i;
    (void)c;
    (void)a0;
    for (i = 0; i < g_prt_n && i < 16; i++)
        if (g_prt_files[i][0]) {
            unlink(g_prt_files[i]);
            g_prt_files[i][0] = 0;
        }
    if (g_prt_ppd[0]) {
        unlink(g_prt_ppd);
        g_prt_ppd[0] = 0;
    }
    g_prt_n = 0;
}

/* ---- power sources ----
   10.6's IOKit read the power sources from configd's store in its own format, which is not there
   today: a MacBook's battery was not listed and battery meters saw a desktop. The calls are answered
   with this Mac's: the info blob and power-source refs are proxies, descriptions are guest copies
   kept per distinct value (Get returns an unowned dictionary). Changes are not delivered.
   PPCX_NO_POWERSOURCES=1 leaves it to the guest. */

int svc_ps_on(void) {
    return !getenv("PPCX_NO_POWERSOURCES");
}

/* The guest's copy of dictionary v, kept here because the caller doesn't own what it gets; one for each distinct
   value. */
static ga_t ps_unowned(cpu_t *c, CFTypeRef v) {
    static struct {
        CFTypeRef n;
        ga_t g;
    } k[64];

    static int nk, next;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    ga_t g;
    int i;
    if (!v) return 0;
    pthread_mutex_lock(&mu);
    for (i = 0; i < nk; i++)
        if (CFEqual(k[i].n, v)) {
            g = k[i].g;
            pthread_mutex_unlock(&mu);
            return g;
        }
    pthread_mutex_unlock(&mu);
    if (!(g = gcf_any(c, v))) return 0;
    pthread_mutex_lock(&mu);
    if (nk < 64)
        i = nk++;
    else {
        i = next++ % 64;
        CFRelease(k[i].n);
    }
    k[i].n = CFRetain(v);
    k[i].g = g;
    pthread_mutex_unlock(&mu);
    return g;
}

void svc_ps_info(cpu_t *c) {
    CFTypeRef i = IOPSCopyPowerSourcesInfo();
    ga_t r = i ? px_wrap_own(c, i) : 0;
    if (i) CFRelease(i);
    hook_skip(r);
}

void svc_ps_list(cpu_t *c) {
    static u32 fcb;
    CFTypeRef i = px_unwrap(ga_of(c->gpr[3]));
    CFArrayRef l = i ? IOPSCopyPowerSourcesList(i) : NULL;
    ga_t r = 0;
    u32 v, m = guest_scratch_mark();
    CFIndex n, k;
    if (!fcb) fcb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks");
    if (l && fcb) {
        n = CFArrayGetCount(l);
        if ((v = guest_scratch((u32)(n ? n : 1) * WSZ))) {
            for (k = 0; k < n; k++) stp(v + WSZ * (u32)k, px_wrap(c, CFArrayGetValueAtIndex(l, k)));
            r = CF(CFArrayCreate, 4, 0, v, gint((u32)n), fcb);
        }
    }
    guest_scratch_release(m);
    if (l) CFRelease(l);
    hook_skip(r);
}

void svc_ps_descr(cpu_t *c) {
    CFTypeRef i = px_unwrap(ga_of(c->gpr[3])), ps = px_unwrap(ga_of(c->gpr[4]));
    hook_skip(ps_unowned(c, i && ps ? IOPSGetPowerSourceDescription(i, ps) : NULL));
}

void svc_ps_providing(cpu_t *c) {
    CFTypeRef i = px_unwrap(ga_of(c->gpr[3]));
    hook_skip(ps_unowned(c, i ? IOPSGetProvidingPowerSourceType(i) : NULL));
}

void svc_ps_warning(cpu_t *c) {
    (void)c;
    hook_skip((u32)IOPSGetBatteryWarningLevel());
}

void svc_ps_adapter(cpu_t *c) {
    CFDictionaryRef d = IOPSCopyExternalPowerAdapterDetails();
    ga_t r = d ? gcf_any(c, d) : 0;
    if (d) CFRelease(d);
    hook_skip(r);
}

void svc_ps_notify(cpu_t *c) {
    hook_skip(sc_dummy_source(c));
}

/* the private calls on the info blob: the guest's would read our proxy */
void svc_ps_null(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

/* ---- Help menus (liboah's help fix) ----
   10.6's Help framework hands help books to Help Viewer, which this Mac no longer has:
   AHGotoApplicationHelp / AHGotoMainTOC / AHGotoPage failed (-10790), "Help isn't available".
   When they fail, the app's help book (Info.plist CFBundleHelpBookFolder; else a "... Help" folder in
   its Resources) opens in the default browser: as one page made by ROOT/helpbook.py, else at its main
   page. A page or anchor asked for (AHGotoPage, AHLookupAnchor) is opened there.
   PPCX_NO_HELPFIX=1 turns it off; PPCX_HELP_DRYRUN=1 logs the page instead of opening it. */

int svc_help_on(void) {
    return !getenv("PPCX_NO_HELPFIX");
}

static char g_help_path[512], g_help_anchor[256];

static void help_cfstr(cpu_t *c, ga_t s, char *out, size_t n) {
    CFStringRef ns;
    out[0] = 0;
    if (s < 0x1000 || CF(CFGetTypeID, 1, s, 0, 0, 0) != CF(CFStringGetTypeID, 0, 0, 0, 0, 0)) return;
    if ((ns = guest_cfstring_native(c, s))) {
        if (!CFStringGetCString(ns, out, (CFIndex)n, kCFStringEncodingUTF8)) out[0] = 0;
        CFRelease(ns);
    }
}

static void help_args(cpu_t *c, int page_at, int anchor_at) {
    reg_t sv[8];
    int k;
    for (k = 0; k < 8; k++) sv[k] = c->gpr[3 + k];
    g_help_path[0] = g_help_anchor[0] = 0;
    if (page_at) help_cfstr(c, ga_of(sv[page_at - 3]), g_help_path, sizeof g_help_path);
    if (anchor_at) help_cfstr(c, ga_of(sv[anchor_at - 3]), g_help_anchor, sizeof g_help_anchor);
    for (k = 0; k < 8; k++) c->gpr[3 + k] = sv[k];
}

void svc_help_clear(cpu_t *c) {
    (void)c;
    g_help_path[0] = g_help_anchor[0] = 0;
}

void svc_help_gotopage(cpu_t *c) { /* AHGotoPage(book, path, anchor) */
    char p0[512], a0[256];
    snprintf(p0, sizeof p0, "%s", g_help_path);
    snprintf(a0, sizeof a0, "%s", g_help_anchor);
    help_args(c, 4, 5);
    if (!g_help_path[0] && !g_help_anchor[0]) {
        snprintf(g_help_path, sizeof g_help_path, "%s", p0);
        snprintf(g_help_anchor, sizeof g_help_anchor, "%s", a0);
    }
}

/* AHLookupAnchor(book, anchor) */
void svc_help_lookup(cpu_t *c) {
    help_args(c, 0, 4);
}

/* The first page of a help book's folder: one marked as its title page (AppleTitle), else index.html, else any. 1:
   in out. */
static int help_mainpage(const char *dir, char *out, size_t n) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char first[1100] = "", p[1100];
    int found = 0;
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        size_t L = strlen(e->d_name);
        if (L < 5 || (strcasecmp(e->d_name + L - 4, ".htm") && strcasecmp(e->d_name + L - 5, ".html"))) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (!first[0] || !strcasecmp(e->d_name, "index.html")) snprintf(first, sizeof first, "%s", p);
        {
            int fd = open(p, O_RDONLY);
            char b[4096];
            ssize_t k;
            if (fd < 0) continue;
            k = read(fd, b, sizeof b - 1);
            close(fd);
            if (k > 0) {
                b[k] = 0;
                if (strcasestr(b, "AppleTitle")) {
                    snprintf(out, n, "%s", p);
                    found = 1;
                }
            }
        }
    }
    closedir(d);
    if (!found && first[0]) {
        snprintf(out, n, "%s", first);
        found = 1;
    }
    return found;
}

static void help_page(const char *dir, char *page, size_t n) {
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    char py[1100], cache[1300], cmd[4400], q1[1400], q2[1400], qr[1200];
    struct stat hs;
    FILE *f;
    unsigned h = 2166136261u;
    const char *s;
    for (s = dir; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    snprintf(py, sizeof py, "%s/helpbook.py", root);
    snprintf(
        cache, sizeof cache, "%s/Library/Caches/Behistun/HelpBooks/%08x", getenv("HOME") ? getenv("HOME") : "/tmp", h);
    page[0] = 0;
    if (!stat(py, &hs)) {
        shell_quote(dir, q1, sizeof q1);
        shell_quote(cache, q2, sizeof q2);
        shell_quote(root, qr, sizeof qr);
        snprintf(
            cmd, sizeof cmd, "rm -rf '%s' && '%s/rpython' '%s/helpbook.py' '%s' '%s' 2>/dev/null", q2, qr, qr, q1, q2);
        if ((f = popen(cmd, "r"))) {
            if (fgets(page, (int)n, f)) page[strcspn(page, "\n")] = 0;
            pclose(f);
        }
    }
    if (!page[0]) help_mainpage(dir, page, n);
}

/* After AHGotoApplicationHelp, AHGotoPage or AHLookupAnchor failed: opens the app's help book in the browser, at
   the page or anchor asked for. */
void svc_help_ret(cpu_t *c, ga_t a0) {
    static time_t last;
    const char *exe = getenv("OAH_GUEST_EXE") && *getenv("OAH_GUEST_EXE") ? getenv("OAH_GUEST_EXE") : g_exe_path;
    char app[1100], *k, page[3000] = "", dir[1300] = "";
    CFURLRef u;
    CFBundleRef b;
    (void)a0;
    if ((int)c->gpr[3] == 0 || !exe) return;
    /* AHGotoApplicationHelp's own AHGotoPage did it */
    if (time(0) - last < 3 && !g_help_path[0] && !g_help_anchor[0]) {
        c->gpr[3] = 0;
        return;
    }
    snprintf(app, sizeof app, "%s", exe);
    if (!(k = strrstr(app, ".app/Contents/MacOS/"))) return;
    k[4] = 0;
    if (!(u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)app, (CFIndex)strlen(app), true))) return;
    b = CFBundleCreate(0, u);
    CFRelease(u);
    if (b) {
        CFStringRef folder = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleHelpBookFolder"));
        CFURLRef fu;
        if (folder && CFGetTypeID(folder) == CFStringGetTypeID() &&
            (fu = CFBundleCopyResourceURL(b, folder, NULL, NULL))) {
            if (!CFURLGetFileSystemRepresentation(fu, true, (UInt8 *)dir, sizeof dir)) dir[0] = 0;
            CFRelease(fu);
        }
        CFRelease(b);
    }
    if (!dir[0]) { /* no CFBundleHelpBookFolder (a CFM app's 'plst'): a "... Help" folder in Resources */
        const char *sub[] = {"/Contents/Resources", "/Contents/Resources/English.lproj", 0};
        int s;
        for (s = 0; sub[s] && !dir[0]; s++) {
            char rd[1200];
            DIR *d;
            struct dirent *e;
            snprintf(rd, sizeof rd, "%s%s", app, sub[s]);
            if (!(d = opendir(rd))) continue;
            while ((e = readdir(d)) && !dir[0]) {
                size_t L = strlen(e->d_name);
                if (L > 5 && !strcasecmp(e->d_name + L - 4, "Help")) snprintf(dir, sizeof dir, "%s/%s", rd, e->d_name);
            }
            closedir(d);
        }
    }
    if (dir[0]) help_page(dir, page, sizeof page);
    if (!page[0]) {
        fprintf(stderr, "[help] no help book found for %s\n", app);
        return;
    }
    {
        size_t L = strlen(page);
        int onepage = L > 10 && !strcmp(page + L - 10, "/book.html");
        char frag[600] = "";
        if (g_help_anchor[0])
            snprintf(frag, sizeof frag, "%s", g_help_anchor);
        else if (g_help_path[0] && onepage)
            snprintf(frag, sizeof frag, "bhp:%s", g_help_path);
        else if (g_help_path[0] && g_help_path[0] != '/' && !strstr(g_help_path, "..")) {
            char pp[1600];
            struct stat ps;
            snprintf(pp, sizeof pp, "%s/%s", dir, g_help_path);
            if (!stat(pp, &ps)) snprintf(page, sizeof page, "%s", pp);
        }
        if (onepage) { /* the fragment goes in target.js beside the book (open drops a file URL's #) */
            char tj[3100];
            FILE *tf;
            const char *s;
            snprintf(tj, sizeof tj, "%.*starget.js", (int)(L - 9), page);
            if ((tf = fopen(tj, "w"))) {
                fputs("var bhTarget = \"", tf);
                for (s = frag; *s; s++) {
                    if (*s == '"' || *s == '\\') fputc('\\', tf);
                    if ((unsigned char)*s >= 0x20) fputc(*s, tf);
                }
                fputs("\";\n", tf);
                fclose(tf);
            }
        }
        g_help_path[0] = g_help_anchor[0] = 0;
    }
    if (getenv("PPCX_HELP_DRYRUN")) {
        fprintf(stderr, "[help] would open %s\n", page);
        c->gpr[3] = 0;
        last = time(0);
        return;
    }
    {
        pid_t pid;
        int st = -1;
        char *argv[] = {"/usr/bin/open", page, 0}, **env = env_without_identity();
        if (posix_spawn(&pid, "/usr/bin/open", NULL, NULL, argv, env) == 0)
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
        free(env);
        st = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        fprintf(stderr, "[help] Help Viewer is gone: opened %s in the browser -> %d\n", page, st);
        if (st == 0) {
            c->gpr[3] = 0;
            last = time(0);
        }
    }
}

/* ---- SCDynamicStoreCopyConsoleInformation (liboah): libATSServer's RunningInUserMode looks for our euid
   in the console sessions before it registers the user's font folder ---- */
void svc_sc_CONSOLEINFO(cpu_t *c) {
    static CFArrayRef (*ci)(void *);
    CFArrayRef a;
    if (!ci) {
        void *h = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_LAZY);
        if (h) *(void **)&ci = dlsym(h, "SCDynamicStoreCopyConsoleInformation");
    }
    if (!ci || !(a = ci(NULL))) {
        hook_skip(0);
        return;
    }
    hook_skip(gcf_any(c, a));
    CFRelease(a);
}

/* ---- application and document icons (liboah's icon fix) ----
   IconServices takes a bundle's icon from its Launch Services record, and the guest's Launch Services
   has no record of the apps: every .app got the generic application icon (open panels, save sheets,
   alerts) and documents the generic document icon. When GetIconRefFromFileInfo answers with a generic
   icon for a bundle whose Info.plist names an icon file, that .icns is registered with the guest's
   RegisterIconRefFromFSRef (creator 'Bhic') and returned instead; a document whose extension is one
   of the running app's document types gets that type's icon. Before the process's first GetIconRef,
   the app's own icon is registered under its signature (TextWrangler's save sheet asks for it by
   creator). A canned search (Finder's CannedSearches: the save panel sidebar's Search For items) got the
   generic folder icon so: its bundle's own icon is registered the same way. PPCX_NO_ICONFIX=1 turns it off. */
const char *sys_path(const char *g, char *buf, size_t size);

int svc_icon_on(void) {
    return !getenv("PPCX_NO_ICONFIX");
}

static int canned_icns(const char *b, char *ip, size_t n) { /* a canned search's .icns (the one in its Resources) */
    char d[1300];
    DIR *dir;
    struct dirent *e;
    int k = 0;
    snprintf(d, sizeof d, "%s/Resources", b);
    if (!(dir = opendir(d))) return 0;
    while ((e = readdir(dir))) {
        size_t l = strlen(e->d_name);
        if (l > 5 && !strcasecmp(e->d_name + l - 5, ".icns")) {
            snprintf(ip, n, "%s/%s", d, e->d_name);
            k++;
        }
    }
    closedir(dir);
    return k == 1;
}

static int bundle_icns(const char *app, char *ip, size_t n, u32 *sig, u32 *type) {
    CFURLRef u;
    CFBundleRef b;
    CFTypeRef f;
    UInt32 t = 0, s = 0;
    ip[0] = 0;
    if (!(u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)app, (CFIndex)strlen(app), true))) return 0;
    b = CFBundleCreate(NULL, u);
    CFRelease(u);
    if (!b) return 0;
    f = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleIconFile"));
    if (f && CFGetTypeID(f) == CFStringGetTypeID()) {
        CFURLRef iu = CFBundleCopyResourceURL(b, f, CFStringHasSuffix(f, CFSTR(".icns")) ? NULL : CFSTR("icns"), NULL);
        if (!iu) iu = CFBundleCopyResourceURL(b, f, NULL, NULL);
        if (iu) {
            if (!CFURLGetFileSystemRepresentation(iu, true, (UInt8 *)ip, (CFIndex)n)) ip[0] = 0;
            CFRelease(iu);
        }
    }
    CFBundleGetPackageInfo(b, &t, &s);
    if (sig) *sig = s;
    if (type) *type = t;
    CFRelease(b);
    return ip[0] != 0;
}

static ga_t icon_register(cpu_t *c, const char *icns, u32 creator, u32 type) { /* the IconRef, or 0 */
    static u32 mk, reg;
    u32 m = guest_scratch_mark(), fsr = guest_scratch(80), out = guest_scratch(8);
    ga_t a[4], r = 0;
    if (!mk) {
        mk = guest_sym("CarbonCore", "_FSPathMakeRef");
        reg = guest_sym("LaunchServices", "_RegisterIconRefFromFSRef");
    }
    if (mk && reg && fsr && out) {
        a[0] = guest_strdup(icns);
        a[1] = fsr;
        a[2] = 0;
        if (a[0] && !guest_call(c, mk, 3, a)) {
            a[0] = creator;
            a[1] = type;
            a[2] = fsr;
            a[3] = out;
            if (!guest_call(c, reg, 4, a)) r = ldp(out);
        }
    }
    guest_scratch_release(m);
    return r;
}

static int app_bundle_of(const char *exe, char *out, size_t n) { /* the .app of an executable path (host) */
    char rp[PATH_MAX], *m;
    if (!exe || !realpath(exe, rp) || !(m = strrstr(rp, ".app/Contents/MacOS/"))) return 0;
    m[4] = 0;
    snprintf(out, n, "%s", rp);
    return 1;
}

static const char *own_exe(void) {
    const char *e = getenv("PPCX_GUEST_CFPP");
    if (!e || !*e) e = getenv("CFProcessPath");
    if (!e || !*e) e = getenv("OAH_GUEST_EXE");
    return e && *e ? e : g_exe_path;
}

void svc_icon_geticonref(cpu_t *c) {
    static int done;
    char app[PATH_MAX], ip[1300];
    u32 sig = 0, type = 0;
    ga_t sv[8];
    int k;
    if (done) return;
    done = 1;
    if (!app_bundle_of(own_exe(), app, sizeof app) || !bundle_icns(app, ip, sizeof ip, &sig, &type) || !sig ||
        sig == 0x3f3f3f3f)
        return;
    for (k = 0; k < 8; k++) sv[k] = ga_of(c->gpr[3 + k]);
    icon_register(c, ip, sig, 0x4150504c);
    if (type && type != 0x4150504c) icon_register(c, ip, sig, type);
    for (k = 0; k < 8; k++) c->gpr[3 + k] = sv[k];
}

static __thread ga_t t_icon_ref, t_icon_out;

/* GetIconRefFromFileInfo(ref, ..., outIconRef r9, ...) */
void svc_icon_fileinfo(cpu_t *c) {
    t_icon_ref = ga_of(c->gpr[3]);
    t_icon_out = ga_of(c->gpr[9]);
}

#define DOCICON_MAX 128

static struct {
    char ext[24];
    char icns[600];
    ga_t ref;
} g_docicon[DOCICON_MAX];

static int g_docicon_n = -1;

/* Reads the document types of the running app: extension and icon file, for svc_icon_ret. */
static void docicons_load(void) {
    char app[PATH_MAX];
    CFURLRef u;
    CFBundleRef b;
    CFArrayRef types;
    CFIndex i, j;
    g_docicon_n = 0;
    if (getenv("PPCX_NO_DOCICONFIX") || !app_bundle_of(own_exe(), app, sizeof app)) return;
    if (!(u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)app, (CFIndex)strlen(app), true))) return;
    b = CFBundleCreate(NULL, u);
    CFRelease(u);
    if (!b) return;
    types = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleDocumentTypes"));
    if (types && CFGetTypeID(types) == CFArrayGetTypeID())
        for (i = 0; i < CFArrayGetCount(types); i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(types, i);
            CFStringRef f;
            CFArrayRef ex;
            CFURLRef iu;
            char ip[600];
            if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
            f = CFDictionaryGetValue(d, CFSTR("CFBundleTypeIconFile"));
            ex = CFDictionaryGetValue(d, CFSTR("CFBundleTypeExtensions"));
            if (!f || CFGetTypeID(f) != CFStringGetTypeID() || !ex || CFGetTypeID(ex) != CFArrayGetTypeID()) continue;
            iu = CFBundleCopyResourceURL(b, f, CFStringHasSuffix(f, CFSTR(".icns")) ? NULL : CFSTR("icns"), NULL);
            if (!iu) iu = CFBundleCopyResourceURL(b, f, NULL, NULL);
            if (!iu) continue;
            if (!CFURLGetFileSystemRepresentation(iu, true, (UInt8 *)ip, sizeof ip)) ip[0] = 0;
            CFRelease(iu);
            if (!ip[0]) continue;
            for (j = 0; j < CFArrayGetCount(ex) && g_docicon_n < DOCICON_MAX; j++) {
                CFStringRef e = CFArrayGetValueAtIndex(ex, j);
                char es[24];
                if (!e || CFGetTypeID(e) != CFStringGetTypeID() ||
                    !CFStringGetCString(e, es, sizeof es, kCFStringEncodingUTF8) || !es[0] || !strcmp(es, "*"))
                    continue;
                snprintf(g_docicon[g_docicon_n].ext, sizeof g_docicon[0].ext, "%s", es);
                snprintf(g_docicon[g_docicon_n].icns, sizeof g_docicon[0].icns, "%s", ip);
                g_docicon[g_docicon_n++].ref = 0;
            }
        }
    CFRelease(b);
}

/* After GetIconRefFromFileInfo gave the generic application, document or folder icon: the application's own
   instead, that for the document's extension, or that of a saved search. */
void svc_icon_ret(cpu_t *c, ga_t a0) {
    static u32 mkpath, getref, relref, acq;
    static ga_t generic, genericdoc, genericfold;
    ga_t ref = t_icon_ref, out = t_icon_out, cur, a[4];
    u32 m, pb, h = 2166136261u;
    ga_t newic;
    char gp[1100], hp[1300], ip[1300];
    const char *s;
    size_t L;
    (void)a0;
    t_icon_ref = t_icon_out = 0;
    if (c->gpr[3] != 0 || !ref || !out || !mem_mapped(out, 4)) return;
    if (!mkpath) {
        mkpath = guest_sym("CarbonCore", "_FSRefMakePath");
        getref = guest_sym("LaunchServices", "_GetIconRef");
        relref = guest_sym("LaunchServices", "_ReleaseIconRef");
        acq = guest_sym("LaunchServices", "_AcquireIconRef");
    }
    if (!mkpath || !getref || !relref) return;
    m = guest_scratch_mark();
    if (!generic || !genericdoc || !genericfold) {
        u32 gb = guest_scratch(8);
        /* kOnSystemDisk, 'macs', 'APPL' */
        a[0] = (u32)(int)(short)-32768;
        a[1] = 0x6d616373;
        a[2] = 0x4150504c;
        a[3] = gb;
        if (!generic && !guest_call(c, getref, 4, a)) generic = ldp(gb);
        /* 'docu' */
        a[0] = (u32)(int)(short)-32768;
        a[1] = 0x6d616373;
        a[2] = 0x646f6375;
        a[3] = gb;
        if (!genericdoc && !guest_call(c, getref, 4, a)) genericdoc = ldp(gb);
        /* 'fldr' */
        a[0] = (u32)(int)(short)-32768;
        a[1] = 0x6d616373;
        a[2] = 0x666c6472;
        a[3] = gb;
        if (!genericfold && !guest_call(c, getref, 4, a)) genericfold = ldp(gb);
    }
    cur = ldp(out);
    if (!generic || (cur != generic && (!genericdoc || cur != genericdoc) && (!genericfold || cur != genericfold))) {
        guest_scratch_release(m);
        c->gpr[3] = 0;
        return;
    }
    pb = guest_scratch(1100);
    a[0] = ref;
    a[1] = pb;
    a[2] = 1099;
    if (!pb || guest_call(c, mkpath, 3, a)) {
        guest_scratch_release(m);
        c->gpr[3] = 0;
        return;
    }
    mem_copyin(gp, pb, sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    guest_scratch_release(m);
    sys_path(gp, hp, sizeof hp); /* (this Mac's path, for its bundle) */
    L = strlen(hp);
    if (cur == genericdoc) {
        const char *dot = strrchr(hp, '.');
        int k;
        if (g_docicon_n < 0) docicons_load();
        if (!dot || strchr(dot, '/')) {
            c->gpr[3] = 0;
            return;
        }
        for (k = 0; k < g_docicon_n; k++)
            if (!strcasecmp(dot + 1, g_docicon[k].ext)) break;
        if (k == g_docicon_n) {
            c->gpr[3] = 0;
            return;
        }
        if (!g_docicon[k].ref) {
            for (s = g_docicon[k].icns; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
            g_docicon[k].ref = icon_register(c, g_docicon[k].icns, 0x42686963, h | 0x20202020u);
            if (!g_docicon[k].ref) g_docicon[k].ref = 1;
        }
        if (g_docicon[k].ref != 1 && acq) {
            a[0] = g_docicon[k].ref;
            guest_call(c, acq, 1, a);
            a[0] = cur;
            guest_call(c, relref, 1, a);
            stp(out, g_docicon[k].ref);
        }
        c->gpr[3] = 0;
        return;
    }
    if ((cur == genericfold ? (L < 14 || strcasecmp(hp + L - 13, ".cannedSearch"))
                            : (L < 5 || strcasecmp(hp + L - 4, ".app"))) ||
        (!bundle_icns(hp, ip, sizeof ip, NULL, NULL) && (cur != genericfold || !canned_icns(hp, ip, sizeof ip)))) {
        c->gpr[3] = 0;
        return;
    }
    for (s = ip; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    if ((newic = icon_register(c, ip, 0x42686963, h | 0x20202020u))) { /* 'Bhic' */
        a[0] = cur;
        guest_call(c, relref, 1, a);
        stp(out, newic);
    }
    c->gpr[3] = 0;
}

/* ---- volume icons in the open and save panels' sidebar: LSSharedFileListItemCopyIconRef gave every disk (the startup
   disk, disk images) 10.6's file server icon - its Launch Services has no Disk Arbitration description of today's
   volumes and takes them for network ones. An item that is the root of a local file system gets the hard disk
   icon instead (the removable media icon when the volume is ejectable). PPCX_NO_VOLICONFIX=1: as before. ---- */
static __thread ga_t t_sfl_item;

int svc_volicon_on(void) {
    return !getenv("PPCX_NO_VOLICONFIX");
}

/* KextManagerCreateURLForBundleIdentifier: the guest IOKit asks kextd over MIG, which this Mac has not, and
   got NULL. IconServices finds a volume's icon so (DiskArbitration's media icon: a kext id and an .icns in
   it): every disk - the startup disk, disk images - was drawn as a folder wherever its own icon was asked
   for (NSWorkspace iconForFile:, the Open window once Macintosh HD was selected). The answer is a copy of
   this Mac's kext's Info.plist and .icns resources in ~/Library/Caches/ppcx/kexts (the root's
   /System/Library/Extensions hides this Mac's). PPCX_NO_KEXTURLFIX=1: NULL, as before. */

int svc_kexturl_on(void) {
    return !getenv("PPCX_NO_KEXTURLFIX");
}

static int kext_copy(const char *src, const char *dst) { /* Info.plist and Resources/ *.icns; 0 when there */
    char s[1200], d[1200];
    DIR *dir;
    struct dirent *e;
    struct stat st;
    snprintf(d, sizeof d, "%s/Contents/Info.plist", dst);
    if (!stat(d, &st)) return 0;
    snprintf(d, sizeof d, "%s/Contents/Resources", dst);
    {
        char *p, tmp[1200];
        snprintf(tmp, sizeof tmp, "%s", d);
        for (p = tmp + 1; *p; p++)
            if (*p == '/') {
                *p = 0;
                mkdir(tmp, 0755);
                *p = '/';
            }
        mkdir(tmp, 0755);
    }
    snprintf(s, sizeof s, "%s/Contents/Resources", src);
    if ((dir = opendir(s))) {
        while ((e = readdir(dir))) {
            size_t l = strlen(e->d_name);
            if (l < 6 || strcmp(e->d_name + l - 5, ".icns")) continue;
            snprintf(s, sizeof s, "%s/Contents/Resources/%s", src, e->d_name);
            snprintf(d, sizeof d, "%s/Contents/Resources/%s", dst, e->d_name);
            copyfile(s, d, 0, COPYFILE_DATA);
        }
        closedir(dir);
    }
    snprintf(s, sizeof s, "%s/Contents/Info.plist", src);
    snprintf(d, sizeof d, "%s/Contents/Info.plist", dst);
    return copyfile(s, d, 0, COPYFILE_DATA) ? -1 : 0;
}

/* KextManagerCreateURLForBundleIdentifier(allocator, CFStringRef id) */
void svc_kexturl(cpu_t *c) {
    static CFURLRef (*km)(CFAllocatorRef, CFStringRef);
    CFStringRef id = c->gpr[4] ? guest_cfstring_native(c, ga_of(c->gpr[4])) : NULL;
    CFURLRef u = NULL;
    char hp[1024] = "", cp[1200] = "", ids[200] = "";
    ga_t g = 0;
    const char *h = getenv("HOME");
    if (!km) *(void **)&km = dlsym(RTLD_DEFAULT, "KextManagerCreateURLForBundleIdentifier");
    if (id) CFStringGetCString(id, ids, sizeof ids, kCFStringEncodingUTF8);
    if (id && km && (u = km(NULL, id)) && CFURLGetFileSystemRepresentation(u, true, (UInt8 *)hp, sizeof hp) && h) {
        const char *b = strrchr(hp, '/');
        snprintf(cp, sizeof cp, "%s/Library/Caches/ppcx/kexts/%s", h, b ? b + 1 : hp);
        if (!kext_copy(hp, cp)) {
            CFURLRef cu = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)cp, (CFIndex)strlen(cp), true);
            if (cu) {
                g = gcf_any(c, cu);
                CFRelease(cu);
            }
        }
    }
    if (getenv("PPCX_VOLICON_LOG"))
        fprintf(stderr, "[icon] kext %s: %s -> %s (%08llx)\n", ids, hp[0] ? hp : "(none)", cp, (u64)g);
    if (u) CFRelease(u);
    if (id) CFRelease(id);
    hook_skip(g);
}

/* A sidebar favorite whose icon the snapshot did not bring (the item's IconRef, +0x18, is NULL): Behistun's
   coreservicesd agent makes the favorites list and gave Desktop, the home folder and Applications none, and
   LSSharedFileListItemCopyIconRef then answered with the generic document icon - the save panel's sidebar
   showed them as documents once it was shown again. The item is resolved here and its icon taken from the
   file, as 10.6's snapshot from the preferences does (LSSharedFileListMakeSnapshotFromPrefs). Also under
   PPCX_NO_VOLICONFIX. */
static __thread int t_sfl_noicon;

void svc_sfl_icon(cpu_t *c) {
    ga_t it = ga_of(c->gpr[3]);
    t_sfl_item = it;
    t_sfl_noicon = WSZ == 4 && it && mem_mapped(it + 0x18, 4) && !ld32(it + 0x18);
}

/* The icon of a sidebar item (above) from its file; cur if there is none. */
static ga_t sfl_icon_from_file(cpu_t *c, ga_t item, ga_t cur) {
    static u32 resolve, getref, relref, fileinfo;
    static ga_t gdoc;
    u32 m, fsr, out;
    ga_t a[8], ic;
    if (!resolve) {
        resolve = guest_sym("LaunchServices", "_LSSharedFileListItemResolve");
        getref = guest_sym("LaunchServices", "_GetIconRef");
        relref = guest_sym("LaunchServices", "_ReleaseIconRef");
        fileinfo = guest_sym("LaunchServices", "_GetIconRefFromFileInfo");
    }
    if (!resolve || !getref || !relref || !fileinfo) return cur;
    m = guest_scratch_mark();
    fsr = guest_scratch(80);
    out = guest_scratch(16);
    if (!fsr || !out) {
        guest_scratch_release(m);
        return cur;
    }
    if (!gdoc) { /* kGenericDocumentIcon ('docu'; the shared one stays) */
        a[0] = (u32)(int)(short)-32768;
        a[1] = 0x6d616373;
        a[2] = 0x646f6375;
        a[3] = out;
        if (!guest_call(c, getref, 4, a)) {
            gdoc = ldp(out);
            a[0] = gdoc;
            guest_call(c, relref, 1, a);
        }
    }
    if (!gdoc || cur != gdoc) {
        guest_scratch_release(m);
        return cur;
    }
    /* kLSSharedFileListNoUserInteraction | ...DoNotMountVolumes */
    a[0] = item;
    a[1] = 3;
    a[2] = 0;
    a[3] = fsr;
    if (guest_call(c, resolve, 4, a)) {
        guest_scratch_release(m);
        return cur;
    }
    stp(out, 0);
    a[0] = fsr;
    a[1] = 0;
    a[2] = 0;
    a[3] = 0;
    a[4] = 0;
    a[5] = 0;
    a[6] = out;
    a[7] = out + 8;
    if (!guest_call(c, fileinfo, 8, a) && (ic = ldp(out)) && ic != cur) {
        if (getenv("PPCX_VOLICON_LOG"))
            fprintf(stderr, "[icon] sidebar item without an icon: %08llx from its file\n", (u64)ic);
        a[0] = cur;
        guest_call(c, relref, 1, a);
        cur = ic;
    }
    guest_scratch_release(m);
    return cur;
}

/* After LSSharedFileListItemCopyIconRef: a local volume that 10.6 shows as a file server gets the icon of a hard
   disk or of an external disk. */
void svc_sfl_icon_ret(cpu_t *c, ga_t a0) {
    static u32 resolve, mkpath, getref, relref;
    static ga_t srvr;
    ga_t item = t_sfl_item, cur = ga_of(c->gpr[3]);
    u32 m, fsr, pb;
    ga_t a[4], ic;
    char gp[1100], hp[1300];
    struct statfs sf;
    int fixed;
    (void)a0;
    t_sfl_item = 0;
    if (!item || !cur) return;
    if (t_sfl_noicon) {
        t_sfl_noicon = 0;
        c->gpr[3] = cur = sfl_icon_from_file(c, item, cur);
    }
    if (!resolve) {
        resolve = guest_sym("LaunchServices", "_LSSharedFileListItemResolve");
        mkpath = guest_sym("CarbonCore", "_FSRefMakePath");
        getref = guest_sym("LaunchServices", "_GetIconRef");
        relref = guest_sym("LaunchServices", "_ReleaseIconRef");
    }
    if (!resolve || !mkpath || !getref || !relref) return;
    m = guest_scratch_mark();
    if (!srvr) { /* kGenericFileServerIcon ('srvr') */
        u32 gb = guest_scratch(8);
        a[0] = (u32)(int)(short)-32768;
        a[1] = 0x6d616373;
        a[2] = 0x73727672;
        a[3] = gb;
        /* (the shared one stays) */
        if (gb && !guest_call(c, getref, 4, a)) {
            srvr = ldp(gb);
            a[0] = srvr;
            guest_call(c, relref, 1, a);
        }
    }
    fsr = guest_scratch(80);
    pb = guest_scratch(1100);
    if (!srvr || cur != srvr || !fsr || !pb) {
        guest_scratch_release(m);
        c->gpr[3] = cur;
        return;
    }
    /* kLSSharedFileListNoUserInteraction | ...DoNotMountVolumes */
    a[0] = item;
    a[1] = 3;
    a[2] = 0;
    a[3] = fsr;
    if ((ic = guest_call(c, resolve, 4, a))) {
        if (getenv("PPCX_VOLICON_LOG")) fprintf(stderr, "[icon] sidebar item: resolve %d\n", (int)ic);
        guest_scratch_release(m);
        c->gpr[3] = cur;
        return;
    }
    a[0] = fsr;
    a[1] = pb;
    a[2] = 1099;
    if (guest_call(c, mkpath, 3, a)) {
        guest_scratch_release(m);
        c->gpr[3] = cur;
        return;
    }
    mem_copyin(gp, pb, sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    sys_path(gp, hp, sizeof hp);
    if (statfs(hp, &sf) || !(sf.f_flags & MNT_LOCAL) || (strcmp(sf.f_mntonname, hp) && strcmp(gp, "/"))) {
        if (getenv("PPCX_VOLICON_LOG"))
            fprintf(stderr, "[icon] sidebar item %s (%s): not a local volume's root\n", gp, hp);
        guest_scratch_release(m);
        c->gpr[3] = cur;
        return;
    }
    fixed = !strcmp(gp, "/") || !strcmp(sf.f_mntonname, "/") || !strcmp(sf.f_mntonname, "/System/Volumes/Data") ||
            !(sf.f_flags & MNT_REMOVABLE);
    { /* (CoreTypes takes 'hdsk' and 'rmov' from IOStorageFamily.kext, which the root has not: this Mac's, registered)
       */
        static ga_t reg[2];
        if (!reg[fixed]) { /* (a copy in the user's cache: the root's /System/Library/Extensions hides this Mac's) */
            const char *nm = fixed ? "Internal.icns" : "External.icns", *h = getenv("HOME");
            char src[300], dst[600];
            struct stat st;
            snprintf(src, sizeof src, "/System/Library/Extensions/IOStorageFamily.kext/Contents/Resources/%s", nm);
            snprintf(dst, sizeof dst, "%s/Library/Caches/ppcx", h ? h : "/tmp");
            mkdir(dst, 0755);
            snprintf(dst, sizeof dst, "%s/Library/Caches/ppcx/%s", h ? h : "/tmp", nm);
            if (stat(dst, &st)) copyfile(src, dst, 0, COPYFILE_DATA);
            /* 'Bhic' 'BhHD' / 'BhEX' */
            reg[fixed] = icon_register(c, dst, 0x42686963, fixed ? 0x42684844 : 0x42684558);
            if (getenv("PPCX_VOLICON_LOG")) fprintf(stderr, "[icon] %s registered: %08llx\n", dst, (u64)reg[fixed]);
        }
        if (reg[fixed]) {
            u32 gb = guest_scratch(8);
            a[0] = (u32)(int)(short)-32768;
            a[1] = 0x42686963;
            a[2] = fixed ? 0x42684844 : 0x42684558;
            a[3] = gb;
            if (gb && !guest_call(c, getref, 4, a) && (ic = ldp(gb))) {
                a[0] = cur;
                guest_call(c, relref, 1, a);
                cur = ic;
            }
        }
    }
    if (getenv("PPCX_VOLICON_LOG"))
        fprintf(
            stderr, "[icon] sidebar volume %s (%s): %s icon\n", gp, sf.f_mntonname, fixed ? "hard disk" : "removable");
    guest_scratch_release(m);
    c->gpr[3] = cur;
}

/* ---- documents and URLs to this Mac's apps ----
   The guest's Launch Services knows no application of this Mac: LSOpenCFURLRef, LSOpenFSRef and
   LSOpenFromURLSpec of a document or URL failed with kLSApplicationNotFoundErr (-10814), so a link in
   a Word document or a "show in browser" did nothing (under Rosetta too). When the guest's call fails
   so, the item goes to this Mac's Launch Services (file URLs as this Mac's paths). PowerPC applications
   are still started by ls.c. PPCX_NO_NATIVEOPEN=1 turns it off. */
int svc_open_on(void) {
    return !getenv("PPCX_NO_NATIVEOPEN");
}

static int open_failed(u32 r) {
    int e = (int)r;
    return e == -10814 || e == -10827 || e == -10810 || e == -10822 || e == -10660;
}

/* a guest CFURL as a native one (file URLs mapped to this Mac's paths) */
static CFURLRef native_url(cpu_t *c, ga_t gu) {
    ga_t gs;
    u32 m;
    CFStringRef s;
    CFURLRef u = NULL;
    if (!gu) return NULL;
    if (!(gs = CF(CFURLGetString, 1, gu, 0, 0, 0)) || !(s = guest_cfstring_native(c, gs))) return NULL;
    u = CFURLCreateWithString(NULL, s, NULL);
    CFRelease(s);
    {
        CFStringRef sch = u ? CFURLCopyScheme(u) : NULL;
        /* (no scheme: relative to a base, as CFBundleCopyExecutableURL's) */
        int file = u && (!sch || CFStringCompare(sch, CFSTR("file"), kCFCompareCaseInsensitive) == kCFCompareEqualTo);
        if (sch) CFRelease(sch);
        if (!file) return u;
    }
    {
        char gp[PATH_MAX], hp[PATH_MAX];
        m = guest_scratch_mark();
        {
            u32 buf = guest_scratch(PATH_MAX);
            if (buf && (CF(CFURLGetFileSystemRepresentation, 4, gu, 1, buf, PATH_MAX) & 0xff)) {
                mem_copyin(gp, buf, sizeof gp - 1);
                gp[sizeof gp - 1] = 0;
                sys_path(gp, hp, sizeof hp);
                CFRelease(u);
                u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), false);
            }
        }
        guest_scratch_release(m);
    }
    return u;
}

static void ahreg(CFURLRef u);

/* a help: URL (Cocoa's Help menu makes its own: help:openbook="Numbers '09 Help"): this Mac's Help is told of
   the application's own book first, once (from g_exe_path: .../X.app/Contents/MacOS/X). PPCX_NO_AHREG=1: not. */
static void help_url_reg(CFURLRef u) {
    static int done;
    CFStringRef sc;
    char app[1024];
    char *m;
    if (done || !u || getenv("PPCX_NO_AHREG") || !(sc = CFURLCopyScheme(u))) return;
    if (CFStringCompare(sc, CFSTR("help"), kCFCompareCaseInsensitive) == kCFCompareEqualTo &&
        (m = strstr(strcpy(app, g_exe_path), ".app/Contents/MacOS/"))) {
        CFURLRef au;
        m[4] = 0;
        done = 1;
        if ((au = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)app, (CFIndex)strlen(app), true))) {
            ahreg(au);
            CFRelease(au);
        }
    }
    CFRelease(sc);
}

/* Opens a URL with this Mac's Launch Services. An OSStatus. */
static int native_open(CFURLRef u) {
    OSStatus e;
    help_url_reg(u);
    /* (never an application in the root - 10.6's own, some of them Intel-only (AddressBookSync): this Mac would
       start their Intel code under Rosetta. Documents there open as before.) */
    if (u) {
        char b[1200] = "";
        const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
        size_t rl = strlen(root);
        if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b) && rl > 1 && !strncmp(b, root, rl) &&
            (!strncmp(b + rl, "/System/", 8) || !strncmp(b + rl, "/Library/", 9) || !strncmp(b + rl, "/usr/", 5)) &&
            strlen(b) > 4 && (!strcmp(b + strlen(b) - 4, ".app") || strstr(b, ".app/")) &&
            !getenv("PPCX_ROOT_NATIVE")) {
            if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] not opened on this Mac (10.6's own): %s\n", b);
            return -10814;
        }
    }
    /* A bundle package (a .pkg / .mpkg folder) goes to Behistun Launcher, which installs it (mpkg_install.py and the
       installer shim, after macOS's administrator dialog): this Mac's Installer refuses them ("Legacy Installer
       Package ... incompatible with this version of macOS"). Halo's 2.0.4 updater opens its own "Update (US).pkg"
       this way. (rhost had this as OAH_NO_PKGLAUNCHER; ppcx had lost it.) PPCX_NO_PKGLAUNCHER=1: this Mac's. */
    if (u && !getenv("PPCX_NO_PKGLAUNCHER")) {
        char b[1200] = "";
        struct stat st;
        size_t l;
        if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b) && (l = strlen(b)) > 4 &&
            (!strcasecmp(b + l - 4, ".pkg") || (l > 5 && !strcasecmp(b + l - 5, ".mpkg"))) && !stat(b, &st) &&
            S_ISDIR(st.st_mode)) {
            pid_t pid;
            int r, stt = 0;
            char *argv[5] = {"/usr/bin/open", "-b", "io.github.behistun.launcher", b, 0},
                 **env = env_without_identity();
            r = posix_spawn(&pid, argv[0], NULL, NULL, argv, env);
            free(env);
            if (!r) {
                waitpid(pid, &stt, 0);
                r = WIFEXITED(stt) ? WEXITSTATUS(stt) : -1;
            }
            fprintf(stderr, "[ls] bundle package to Behistun Launcher: %s -> %d\n", b, r);
            if (!r) return 0;
        }
    }
    /* A page of an application's help book (a search result from the Help menu: 10.6 opened the .htm file in Help
       Viewer): this Mac's Help cannot show a page by its file ("The selected content is currently unavailable"),
       so it goes to the default web browser, which shows it with its pictures and links. PPCX_NO_HELPPAGE=1: not. */
    if (u && !getenv("PPCX_NO_HELPPAGE")) {
        char b[1200] = "";
        size_t l;
        if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b) && (l = strlen(b)) > 5 &&
            strstr(b, ".app/Contents/Resources/") &&
            (!strcasecmp(b + l - 4, ".htm") || !strcasecmp(b + l - 5, ".html")) &&
            (strstr(b, " Help/") || strstr(b, ".help/") || strstr(b, "Help.help") || strstr(b, "/Help/"))) {
            CFURLRef web = CFURLCreateWithString(NULL, CFSTR("http://example.com/"), NULL),
                     br = web ? LSCopyDefaultApplicationURLForURL(web, kLSRolesViewer, NULL) : NULL;
            if (br) {
                /* (10.6's help: URLs name the page as help:///path: a file URL of that path) */
                CFURLRef fu = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)b, (CFIndex)l, false);
                LSLaunchURLSpec sp;
                CFArrayRef items = CFArrayCreate(NULL, (const void **)(fu ? &fu : &u), 1, &kCFTypeArrayCallBacks);
                memset(&sp, 0, sizeof sp);
                sp.appURL = br;
                sp.itemURLs = items;
                sp.launchFlags = kLSLaunchDefaults;
                e = LSOpenFromURLSpec(&sp, NULL);
                fprintf(stderr, "[help] help page opened in the web browser: %s -> %d\n", b, (int)e);
                CFRelease(items);
                CFRelease(br);
                CFRelease(web);
                if (fu) CFRelease(fu);
                if (!e) return 0;
            } else if (web)
                CFRelease(web);
        }
    }
    /* (a PowerPC application, or a Behistun wrapper of one: started under the translator - this Mac cannot) */
    if (u) {
        char b[1200] = "";
        int ls_is_ppc_app(const char *), ls_open_ppc_path(const char *);
        if (CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b) && strstr(b, ".app") && ls_is_ppc_app(b) &&
            ls_open_ppc_path(b)) {
            if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] opened under the translator: %s\n", b);
            return 0;
        }
    }
    e = u ? LSOpenCFURLRef(u, NULL) : -50;
    if (getenv("PPCX_LSTRACE")) {
        char b[1200] = "";
        if (u) CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b);
        if (!b[0] && u) CFStringGetCString(CFURLGetString(u), b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[ls] opened on this Mac: %s -> %d\n", b[0] ? b : "(url)", (int)e);
    }
    return (int)e;
}

/* the calls nest (LSOpenCFURLRef may call LSOpenFromURLSpec): each return takes its own call's arguments - its first
   is the result logger's a0, its second from this per-thread stack. One pair for all three had the outer return
   read the inner call's LSLaunchURLSpec as a CFURL: Word 2004 crashed in CFURLGetString after a click with the
   Command key in a Formatting Palette field (MLTE's URL click). */
static __thread struct {
    u32 a0;
    ga_t a1;
} t_open[16];

static __thread int t_open_n;

void svc_open_url_fix(cpu_t *c) {
    if (t_open_n < 16) {
        t_open[t_open_n].a0 = c->gpr[3];
        t_open[t_open_n].a1 = ga_of(c->gpr[4]);
    }
    t_open_n++;
}

static ga_t open_pop(u32 a0) { /* the second argument of the call whose first was a0 */
    ga_t a1 = 0;
    if (t_open_n > 0) {
        t_open_n--;
        if (t_open_n < 16 && t_open[t_open_n].a0 == a0) a1 = t_open[t_open_n].a1;
    }
    return a1;
}

void svc_open_url_ret(cpu_t *c, ga_t a0) { /* LSOpenCFURLRef(url, CFURLRef *outLaunched) */
    ga_t gu = a0, out = open_pop(a0);
    CFURLRef u;
    int e;
    if (!open_failed(c->gpr[3]) || !(u = native_url(c, gu))) return;
    e = native_open(u);
    CFRelease(u);
    if (!e) {
        if (out && mem_mapped(out, WSZ)) stp(out, 0);
        c->gpr[3] = 0;
    }
}

void svc_open_fsref_ret(cpu_t *c, ga_t a0) { /* LSOpenFSRef(const FSRef *, FSRef *outLaunched) */
    static u32 mkpath;
    ga_t ref = a0, out = open_pop(a0);
    u32 m, pb;
    char gp[PATH_MAX], hp[PATH_MAX];
    CFURLRef u;
    int e;
    if (!open_failed(c->gpr[3]) || !ref) return;
    if (!mkpath) mkpath = guest_sym("CarbonCore", "_FSRefMakePath");
    m = guest_scratch_mark();
    pb = guest_scratch(PATH_MAX);
    {
        ga_t a[3] = {ref, pb, PATH_MAX - 1};
        if (!mkpath || !pb || guest_call(c, mkpath, 3, a)) {
            guest_scratch_release(m);
            c->gpr[3] = (u32)-10814;
            return;
        }
    }
    mem_copyin(gp, pb, sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    guest_scratch_release(m);
    sys_path(gp, hp, sizeof hp);
    u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), false);
    e = native_open(u);
    if (u) CFRelease(u);
    c->gpr[3] = e ? (u32)-10814 : 0;
    if (!e && out && mem_mapped(out, 80)) memset(GPTR(out), 0, 80);
}

/* LSGetApplicationForInfo(type, creator, extension, roles, FSRef *outApp, CFURLRef *outAppURL),
   LSGetApplicationForURL(url, roles, outApp, outAppURL) and LSGetApplicationForItem(const FSRef *, roles, outApp,
   outAppURL): the guest's Launch Services knows no application, so every one said kLSApplicationNotFoundErr.
   NSSavePanel asks LSGetApplicationForInfo whether a name's extension is known: Excel 2004's Save As then
   selected the whole name ("Workbook1.xls") instead of "Workbook1", and a typed name lost its ".xls". When
   the guest's call fails so, this Mac's Launch Services answers; the app comes back as a guest FSRef and
   CFURL of its path. PPCX_NO_LSAPPFOR=1: as before. tests/ppc/lsapp. */
static __thread struct {
    ga_t a0, r[6];
    int kind;
} t_lsa[16];

static __thread int t_lsa_n;

static void lsa_push(cpu_t *c, int kind) {
    if (t_lsa_n < 16) {
        int i;
        t_lsa[t_lsa_n].a0 = ga_of(c->gpr[3]);
        t_lsa[t_lsa_n].kind = kind;
        for (i = 0; i < 6; i++) t_lsa[t_lsa_n].r[i] = ga_of(c->gpr[3 + i]);
    }
    t_lsa_n++;
}

void svc_lsappinfo_fix(cpu_t *c) {
    lsa_push(c, 0);
}

void svc_lsappurl_fix(cpu_t *c) {
    lsa_push(c, 1);
}

void svc_lsappitem_fix(cpu_t *c) {
    lsa_push(c, 2);
}

int svc_lsappfor_on(void) {
    return !getenv("PPCX_NO_LSAPPFOR");
}

static CFURLRef lsa_guest_fsref_url(cpu_t *c, ga_t ref) { /* a guest FSRef as a native file URL (this Mac's path) */
    static u32 mkpath;
    u32 m, pb;
    char gp[PATH_MAX], hp[PATH_MAX];
    if (!ref) return NULL;
    if (!mkpath) mkpath = guest_sym("CarbonCore", "_FSRefMakePath");
    m = guest_scratch_mark();
    pb = guest_scratch(PATH_MAX);
    {
        ga_t a[3] = {ref, pb, PATH_MAX - 1};
        if (!mkpath || !pb || guest_call(c, mkpath, 3, a)) {
            guest_scratch_release(m);
            return NULL;
        }
    }
    mem_copyin(gp, pb, sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    guest_scratch_release(m);
    sys_path(gp, hp, sizeof hp);
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), false);
}

/* This Mac often has no application for an old document type (only PowerPC apps claim .xls, .cwk ... and
   macOS leaves them out). The running app itself, when its own document types claim the extension or the
   file type: Excel 2004 for .xls, AppleWorks for .cwk - what 10.6 answered with them registered. */
static int lsa_self_claims(cpu_t *c, u32 type, ga_t gext, ga_t outref, ga_t outurl) {
    /* (the document types alone: the whole info dictionary holds a CFURL, CFBundleInfoPlistURL, and is no
       property list - it did not come across) */
    ga_t mb = CF(CFBundleGetMainBundle, 0, 0, 0, 0, 0), gd, gu, key;
    CFArrayRef docs = NULL;
    CFStringRef ext = NULL;
    int hit = 0;
    CFIndex i, j;
    if (!mb || !(key = guest_cf_str(c, "CFBundleDocumentTypes"))) return 0;
    gd = CF(CFBundleGetValueForInfoDictionaryKey, 2, mb, key, 0, 0);
    guest_cf_release(c, key);
    if (gd) docs = nplist(c, gd);
    if (getenv("PPCX_LSTRACE"))
        fprintf(stderr, "[ls]   the app's document types: %ld\n",
            docs && CFGetTypeID(docs) == CFArrayGetTypeID() ? (long)CFArrayGetCount(docs) : -1L);
    if (!docs) return 0;
    if (gext) ext = guest_cfstring_native(c, gext);
    for (i = 0; !hit && docs && CFGetTypeID(docs) == CFArrayGetTypeID() && i < CFArrayGetCount(docs); i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(docs, i);
        CFArrayRef a;
        if (CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
        if (ext && (a = CFDictionaryGetValue(d, CFSTR("CFBundleTypeExtensions"))) &&
            CFGetTypeID(a) == CFArrayGetTypeID())
            for (j = 0; j < CFArrayGetCount(a); j++) {
                CFStringRef x = CFArrayGetValueAtIndex(a, j);
                if (CFGetTypeID(x) == CFStringGetTypeID() &&
                    CFStringCompare(x, ext, kCFCompareCaseInsensitive) == kCFCompareEqualTo)
                    hit = 1;
            }
        if (type && type != '****' && (a = CFDictionaryGetValue(d, CFSTR("CFBundleTypeOSTypes"))) &&
            CFGetTypeID(a) == CFArrayGetTypeID())
            for (j = 0; j < CFArrayGetCount(a); j++) {
                CFStringRef x = CFArrayGetValueAtIndex(a, j);
                char b[8] = "";
                if (CFGetTypeID(x) == CFStringGetTypeID() &&
                    CFStringGetCString(x, b, sizeof b, kCFStringEncodingMacRoman) && strlen(b) == 4 &&
                    (u32)((u8)b[0] << 24 | (u8)b[1] << 16 | (u8)b[2] << 8 | (u8)b[3]) == type)
                    hit = 1;
            }
    }
    if (ext) CFRelease(ext);
    CFRelease(docs);
    if (!hit || !(gu = CF(CFBundleCopyBundleURL, 1, mb, 0, 0, 0))) return 0;
    if (outref && !(CF(CFURLGetFSRef, 2, gu, outref, 0, 0) & 0xff)) {
        guest_cf_release(c, gu);
        return 0;
    }
    if (outurl)
        stp(outurl, gu);
    else
        guest_cf_release(c, gu);
    if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] application for (info): the app itself claims it\n");
    return 1;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* After LSGetApplicationForItem, ...ForInfo or ...ForURL found nothing: this Mac's answer, or the running app
   itself if it claims the type. */
void svc_lsappfor_ret(cpu_t *c, ga_t a0) {
    static u32 mkref;
    ga_t r[6] = {0}, outref, outurl;
    int kind = -1, i;
    CFURLRef app = NULL;
    OSStatus e = -10814;
    char hp[PATH_MAX];
    if (t_lsa_n > 0) {
        t_lsa_n--;
        if (t_lsa_n < 16 && t_lsa[t_lsa_n].a0 == a0) {
            kind = t_lsa[t_lsa_n].kind;
            for (i = 0; i < 6; i++) r[i] = t_lsa[t_lsa_n].r[i];
        }
    }
    if (kind < 0 || (int)c->gpr[3] != -10814) return;
    if (kind == 0) {
        CFStringRef ext = r[2] ? guest_cfstring_native(c, r[2]) : NULL;
        e = LSGetApplicationForInfo((OSType)r[0], (OSType)r[1], ext, (LSRolesMask)r[3], NULL, &app);
        if (ext) CFRelease(ext);
        outref = r[4];
        outurl = r[5];
    } else {
        CFURLRef item = kind == 1 ? native_url(c, r[0]) : lsa_guest_fsref_url(c, r[0]);
        if (item) {
            e = LSGetApplicationForURL(item, (LSRolesMask)r[1], NULL, &app);
            CFRelease(item);
        }
        outref = r[2];
        outurl = r[3];
    }
    if (getenv("PPCX_LSTRACE")) {
        char xb[64] = "";
        if (kind == 0 && r[2]) {
            CFStringRef x = guest_cfstring_native(c, r[2]);
            if (x) {
                CFStringGetCString(x, xb, sizeof xb, kCFStringEncodingUTF8);
                CFRelease(x);
            }
        }
        fprintf(stderr, "[ls] application for (kind %d, type %08llx ext \"%s\") on this Mac -> %d\n", kind, (u64)r[0],
            xb, (int)e);
    }
    if (e && kind == 0 && lsa_self_claims(c, r[0], r[2], outref, outurl)) {
        c->gpr[3] = 0;
        return;
    }
    if (e || !app || !CFURLGetFileSystemRepresentation(app, true, (UInt8 *)hp, sizeof hp)) {
        if (app) CFRelease(app);
        return;
    }
    CFRelease(app);
    {
        u32 m = guest_scratch_mark(), gp = guest_scratch((u32)strlen(hp) + 1);
        if (!gp) {
            guest_scratch_release(m);
            return;
        }
        mem_copyout(gp, hp, (u32)strlen(hp) + 1);
        if (outref) {
            ga_t a[3] = {gp, outref, 0};
            if (!mkref) mkref = guest_sym("CarbonCore", "_FSPathMakeRef");
            if (!mkref || guest_call(c, mkref, 3, a)) {
                guest_scratch_release(m);
                return;
            }
        }
        if (outurl) stp(outurl, CF(CFURLCreateFromFileSystemRepresentation, 4, 0, gp, (u32)strlen(hp), 1));
        guest_scratch_release(m);
    }
    c->gpr[3] = 0;
}

#pragma clang diagnostic pop

/* an application's own executable (X.app/Contents/MacOS/Y); cut: p becomes the application */
static int exe_of_app(char *p, int cut) {
    struct stat st;
    char *m = strstr(p, ".app/Contents/MacOS/");
    if (!m || strchr(m + 20, '/') || stat(p, &st) || !S_ISREG(st.st_mode)) return 0;
    if (cut) m[4] = 0;
    return 1;
}

/* LSOpenFromURLSpec with an application named ({appURL, itemURLs, passThru, launchFlags, refCon}): NSWorkspace's
   launchAppWithBundleIdentifier: and openFile:withApplication: come this way, and the guest's Launch Services
   said kLSNoExecutableErr (-10827) for every app of this Mac. An app outside the root that is not PowerPC is
   opened by this Mac's Launch Services with the items and the flags; a running one asked to open nothing with
   kLSLaunchDontSwitch is left as it is (this Mac's would send it a reopen event: a new Finder window). Returns the
   result, or 1: not done here. */

static int urlspec_app(cpu_t *c, ga_t spec, ga_t out) {
    CFURLRef app = native_url(c, ldp(spec));
    ga_t items = ldp(spec + WSZ);
    u32 flags = ld32(spec + 3 * WSZ), n = 0, i;
    char ap[PATH_MAX];
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    CFMutableArrayRef its;
    LSLaunchURLSpec ns;
    OSStatus e;
    struct stat st;
    if (!app || getenv("PPCX_NO_URLSPECAPP")) {
        if (app) CFRelease(app);
        return 1;
    }
    if (!CFURLGetFileSystemRepresentation(app, true, (UInt8 *)ap, sizeof ap)) {
        CFRelease(app);
        return 1;
    }
    if (!strncmp(ap, root, strlen(root)) && ap[strlen(root)] == 0x2f && !stat(ap + strlen(root), &st)) {
        memmove(ap, ap + strlen(root), strlen(ap + strlen(root)) + 1);
        CFRelease(app);
        app = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)ap, (CFIndex)strlen(ap), true);
        if (!app) return 1;
    }
    if (!strncmp(ap, root, strlen(root)) || stat(ap, &st)) {
        CFRelease(app);
        return 1;
    }
    if (exe_of_app(ap, 1)) { /* (svc_open_urlspec_fix) */
        CFRelease(app);
        app = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)ap, (CFIndex)strlen(ap), true);
        if (!app) return 1;
    }
    {
        CFBundleRef b = CFBundleCreate(NULL, app);
        CFURLRef xu = b ? CFBundleCopyExecutableURL(b) : NULL;
        char xp[PATH_MAX];
        int ppc = 0;
        if (xu && CFURLGetFileSystemRepresentation(xu, true, (UInt8 *)xp, sizeof xp)) {
            CFArrayRef archs = CFBundleCopyExecutableArchitectures(b);
            CFIndex k;
            ppc = (archs && CFArrayGetCount(archs)) ? 1 : 0;
            for (k = 0; archs && k < CFArrayGetCount(archs); k++) {
                int a = 0;
                CFNumberGetValue(CFArrayGetValueAtIndex(archs, k), kCFNumberIntType, &a);
                /* (i386: runs nowhere now - iWeb 3 is ppc + i386) */
                if (a != kCFBundleExecutableArchitecturePPC && a != kCFBundleExecutableArchitecturePPC64 &&
                    a != kCFBundleExecutableArchitectureI386)
                    ppc = 0;
            }
            if (archs && CFArrayGetCount(archs) && ppc) {
                int has = 0;
                for (k = 0; k < CFArrayGetCount(archs); k++) {
                    int a = 0;
                    CFNumberGetValue(CFArrayGetValueAtIndex(archs, k), kCFNumberIntType, &a);
                    if (a == kCFBundleExecutableArchitecturePPC || a == kCFBundleExecutableArchitecturePPC64) has = 1;
                }
                ppc = has;
            }
            if (archs) CFRelease(archs);
        }
        if (xu) CFRelease(xu);
        if (b) CFRelease(b);
        /* PowerPC: started under the translator when no documents go with it (iWork's Send to iWeb: the
           guest's Launch Services failed it); with documents, the guest's way */
        if (ppc) {
            int ls_open_ppc_path_wait(const char *, double);
            if (items) n = CF(CFArrayGetCount, 1, items, 0, 0, 0);
            if (!n && ls_open_ppc_path_wait(ap, 40)) {
                if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] open %s: PowerPC, started or running here\n", ap);
                CFRelease(app);
                if (out && mem_mapped(out, WSZ)) stp(out, 0);
                return 0;
            }
            CFRelease(app);
            return 1;
        }
    }
    if (items) n = CF(CFArrayGetCount, 1, items, 0, 0, 0);
    if (!n && (flags & 0x200 /* kLSLaunchDontSwitch */)) {
        /* running? (by its executable, as ls.c does) */
        CFBundleRef b = CFBundleCreate(NULL, app);
        CFURLRef xu = b ? CFBundleCopyExecutableURL(b) : NULL;
        char xp[PATH_MAX];
        int run = 0;
        if (xu && CFURLGetFileSystemRepresentation(xu, true, (UInt8 *)xp, sizeof xp)) {
            int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, (int)getuid()};
            size_t len = 0;
            struct kinfo_proc *kp;
            if (!sysctl(mib, 4, 0, &len, 0, 0) && (kp = malloc(len + 4096))) {
                len += 4096;
                if (!sysctl(mib, 4, kp, &len, 0, 0)) {
                    size_t k2;
                    for (k2 = 0; k2 < len / sizeof *kp && !run; k2++) {
                        char pb[PATH_MAX];
                        int m2[3] = {CTL_KERN, KERN_PROCARGS2, kp[k2].kp_proc.p_pid};
                        size_t bl = sizeof pb;
                        if (!sysctl(m2, 3, pb, &bl, 0, 0) && bl > 4 && !strcmp(pb + 4, xp)) run = 1;
                    }
                }
                free(kp);
            }
        }
        if (xu) CFRelease(xu);
        if (b) CFRelease(b);
        if (run) {
            if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] open %s: running, left as it is\n", ap);
            CFRelease(app);
            if (out && mem_mapped(out, WSZ)) stp(out, 0);
            return 0;
        }
    }
    its = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (i = 0; i < n && i < 256; i++) {
        CFURLRef u = native_url(c, CF(CFArrayGetValueAtIndex, 2, items, i, 0, 0));
        if (u) {
            CFArrayAppendValue(its, u);
            CFRelease(u);
        }
    }
    memset(&ns, 0, sizeof ns);
    ns.appURL = app;
    ns.itemURLs = CFArrayGetCount(its) ? its : NULL;
    ns.launchFlags = (LSLaunchFlags)flags;
    e = LSOpenFromURLSpec(&ns, NULL);
    if (getenv("PPCX_LSTRACE"))
        fprintf(stderr, "[ls] open %s with %ld items on this Mac (flags %#x) -> %d\n", ap, (long)CFArrayGetCount(its),
            flags, (int)e);
    CFRelease(its);
    CFRelease(app);
    if (!e && out && mem_mapped(out, WSZ)) stp(out, 0);
    return (int)e;
}

/* LSOpenFromURLSpec(const LSLaunchURLSpec *{appURL, itemURLs, ...}, CFURLRef *out) */
/* An application's own executable as the application to open stands for the application on 10.6. The guest's Launch
   Services said it was done and started nothing: Office 2008 starts its database daemon so, and its Setup Assistant
   and Entourage crashed without it. */
void svc_open_urlspec_fix(cpu_t *c) {
    ga_t spec = ga_of(c->gpr[3]);
    CFURLRef u = spec && mem_mapped(spec, 5 * WSZ) && ldp(spec) ? native_url(c, ldp(spec)) : NULL;
    char p[PATH_MAX];
    if (u) {
        int x = CFURLGetFileSystemRepresentation(u, true, (UInt8 *)p, sizeof p) && exe_of_app(p, 0), e;
        CFRelease(u);
        if (x && (e = urlspec_app(c, spec, ga_of(c->gpr[4]))) != 1) {
            hook_skip((reg_t)e);
            return;
        }
    }
    svc_open_url_fix(c);
}

void svc_open_urlspec_ret(cpu_t *c, ga_t a0) {
    ga_t spec = a0, out = open_pop(a0), items;
    u32 n, i;
    int ok = 1;
    if (open_failed(c->gpr[3]) && spec && mem_mapped(spec, 5 * WSZ) && ldp(spec)) {
        int e = urlspec_app(c, spec, out);
        if (e != 1) {
            c->gpr[3] = (u32)e;
            return;
        }
    }
    /* (an app named: left as it is) */
    if (!open_failed(c->gpr[3]) || !spec || !mem_mapped(spec, 5 * WSZ) || ldp(spec) || !(items = ldp(spec + WSZ)))
        return;
    n = CF(CFArrayGetCount, 1, items, 0, 0, 0);
    for (i = 0; i < n && i < 64; i++) {
        CFURLRef u = native_url(c, CF(CFArrayGetValueAtIndex, 2, items, i, 0, 0));
        if (!u || native_open(u)) ok = 0;
        if (u) CFRelease(u);
    }
    if (ok && n) {
        if (out && mem_mapped(out, WSZ)) stp(out, 0);
        c->gpr[3] = 0;
    } else
        c->gpr[3] = (u32)-10814;
}

/* Edit > Special Characters (LaunchAppleCharacterPalette): the 10.6 call selects the Character
   Palette input method in the user's ByHost com.apple.HIToolbox preferences - shared with this Mac -
   and asks for a palette server that cannot start here. The input method then stayed selected, and
   each menu the guest opened asked the input-method launcher to start it (a CFMessagePort request
   this Mac's service answers in a format the 10.6 CFMessagePort drops): TextWrangler's menus stopped
   taking clicks. The call is a no-op now, as under Rosetta (this Mac's Character Viewer only serves
   native text views; TISSelectInputSource from here opens nothing). -[IMKClient
   _launch:fromBundle:throughPort:] fails at once (a selection left from before). liboah's fixes.
   PPCX_NO_CHARPALFIX=1 keeps both guest calls; PPCX_CHARPALLOG=1 logs. */
int svc_charpal_on(void) {
    return !getenv("PPCX_NO_CHARPALFIX");
}

/* (Now - textin.c - this Mac's Character Viewer reaches the app through an input context of ppcx's: Special
   Characters opens it, on the main thread. PPCX_NO_TEXTIN=1: the message as before.) */
static void charpal_open(void *a) {
    id app;
    (void)a;
    app = ((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("NSApplication"), sel_registerName("sharedApplication"));
    if (app) ((void (*)(id, SEL, id))objc_msgSend)(app, sel_registerName("orderFrontCharacterPalette:"), (id)0);
}

void svc_charpal_fix(cpu_t *c) {
    int textin_on(void);
    (void)c;
    if (textin_on()) {
        if (pthread_main_np())
            charpal_open(0);
        else
            dispatch_async_f(dispatch_get_main_queue(), 0, charpal_open);
    } else
        fprintf(stderr, "ppcx: Special Characters: the Snow Leopard character palette is not available\n");
    hook_skip(0);
}

void svc_imk_fix(cpu_t *c) {
    static int logged;
    (void)c;
    if (!logged++ && getenv("PPCX_CHARPALLOG")) fprintf(stderr, "[charpal] input method launch request refused\n");
    hook_skip((u32)-2); /* kCFMessagePortReceiveTimeout */
}

/* ---- IOKit matching and properties (liboah's): Snow Leopard's IOKit sends the matching dictionary as XML
   (io_service_get_matching_services, MIG 2804) and reads properties with old calls; macOS 27's kernel answers
   kIOReturnUnsupported, so a PowerPC program saw no USB device, serial port or HID device (tests/periph
   usb_list, serial: 0 where Rosetta found 1). The dictionary is rebuilt natively and this Mac's IOKit asked; the
   service and iterator ports are in this task, which is the guest's. Each call consumes the guest dictionary, as
   the original does. Devices plugged in later are not announced. PPCX_NO_IOMATCH=1 leaves the guest's calls;
   PPCX_IOKLOG=1 logs. ---- */

int svc_iok_on(void) {
    return !getenv("PPCX_NO_IOMATCH");
}

static int iok_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_IOKLOG") ? 1 : 0;
    return v;
}

CFPropertyListRef svc_guest_plist(cpu_t *c, ga_t g) {
    return nplist(c, g);
}

static CFDictionaryRef iok_dict(cpu_t *c, ga_t g) {
    CFPropertyListRef d = nplist(c, g);
    if (d && CFGetTypeID(d) != CFDictionaryGetTypeID()) {
        CFRelease(d);
        d = NULL;
    }
    return (CFDictionaryRef)d;
}

/* A disc image stands in for a CD: games look for their disc by matching
   IOCDMedia (Zoo Tycoon 2, Halo), and a Mac without an optical drive has none - "insert the CD" with the disc
   image mounted. When no IOCDMedia exists, the match asks for read-only, ejectable whole IOMedia instead (a
   disc image attached read-only). An image that is one HFS volume without a partition map has no descendant
   IOMedia; IORegistryEntryCreateIterator on it gives an iterator over the disc itself (svc_iok_regiter), as a
   CD's partition would. PPCX_NO_CDIMAGE=1: as asked. */
static int g_cdimg_on;

/* The matching dictionary nd, or the one for a disc image in its place (above). */
static CFDictionaryRef iok_cd_as_image(CFDictionaryRef nd) {
    CFTypeRef cl = CFDictionaryGetValue(nd, CFSTR(kIOProviderClassKey));
    CFMutableDictionaryRef m, pm;
    io_iterator_t it = 0;
    io_object_t o;
    if (getenv("PPCX_NO_CDIMAGE") || !cl || CFGetTypeID(cl) != CFStringGetTypeID()) return nd;
    if (!CFEqual(cl, CFSTR("IOCDMedia")) && !CFEqual(cl, CFSTR("IODVDMedia"))) return nd;
    if (IOServiceGetMatchingServices(MACH_PORT_NULL, CFDictionaryCreateCopy(NULL, nd), &it) == KERN_SUCCESS && it) {
        o = IOIteratorNext(it);
        IOObjectRelease(it);
        /* a real drive with a disc: as asked */
        if (o) {
            IOObjectRelease(o);
            return nd;
        }
    }
    m = CFDictionaryCreateMutableCopy(NULL, 0, nd);
    pm = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(m, CFSTR(kIOProviderClassKey), CFSTR("IOMedia"));
    CFDictionarySetValue(pm, CFSTR("Whole"), kCFBooleanTrue);
    CFDictionarySetValue(pm, CFSTR("Writable"), kCFBooleanFalse);
    CFDictionarySetValue(pm, CFSTR("Ejectable"), kCFBooleanTrue);
    CFDictionarySetValue(m, CFSTR(kIOPropertyMatchKey), pm);
    CFRelease(pm);
    CFRelease(nd);
    if (!g_cdimg_on++ || iok_log())
        fprintf(stderr, "ppcx: no optical drive: IOCDMedia matched as read-only disc images\n");
    return m;
}

static int iok_bool(io_object_t e, CFStringRef k) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(e, k, NULL, 0);
    int r = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
    if (v) CFRelease(v);
    return r;
}

/* IORegistryEntryCreateIterator(entry, plane, options, io_iterator_t *) */
void svc_iok_regiter(cpu_t *c) {
    io_object_t e = c->gpr[3];
    ga_t out = ga_of(c->gpr[6]);
    char plane[64] = "", bsd[64];
    CFTypeRef b;
    CFMutableDictionaryRef m;
    io_iterator_t it = 0;
    kern_return_t kr;
    if (!g_cdimg_on || !e || !out || !mem_mapped(out, 4)) return;
    if (c->gpr[4] && mem_mapped(c->gpr[4], 1)) {
        mem_copyin(plane, c->gpr[4], sizeof plane - 1);
        plane[sizeof plane - 1] = 0;
    }
    if (!IOObjectConformsTo(e, "IOMedia") || !iok_bool(e, CFSTR("Whole")) || !iok_bool(e, CFSTR("Leaf")) ||
        iok_bool(e, CFSTR("Writable"))) {
        /* any other walk while the disc is looked for: natively */
        kr = IORegistryEntryCreateIterator(e, plane, c->gpr[5], &it);
        st32(out, kr ? 0 : it);
        hook_skip((u32)kr);
        return;
    }
    b = IORegistryEntryCreateCFProperty(e, CFSTR("BSD Name"), NULL, 0);
    if (!b || CFGetTypeID(b) != CFStringGetTypeID() ||
        !CFStringGetCString((CFStringRef)b, bsd, sizeof bsd, kCFStringEncodingUTF8)) {
        if (b) CFRelease(b);
        return;
    }
    CFRelease(b);
    if (!(m = IOBSDNameMatching(MACH_PORT_NULL, 0, bsd))) return;
    if (IOServiceGetMatchingServices(MACH_PORT_NULL, m, &it) || !it) return;
    st32(out, it);
    if (iok_log())
        fprintf(stderr, "[iokit] disc image %s has no partitions: its own IOMedia stands for the CD's\n", bsd);
    hook_skip(0);
}

/* IOServiceGetMatchingServices(master, matching, io_iterator_t *) */
void svc_iok_services(cpu_t *c) {
    ga_t gd = ga_of(c->gpr[4]), out = ga_of(c->gpr[5]);
    io_iterator_t it = 0;
    kern_return_t kr;
    CFDictionaryRef nd = iok_dict(c, gd);
    if (!nd) return;
    if (iok_log()) {
        CFStringRef ds = CFCopyDescription(nd);
        char b[600] = "";
        if (ds) {
            CFStringGetCString(ds, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(ds);
        }
        fprintf(stderr, "[iokit] matching %s\n", b);
    }
    nd = iok_cd_as_image(nd);
    kr = IOServiceGetMatchingServices(MACH_PORT_NULL, nd, &it); /* consumes nd */
    guest_cf_release(c, gd);
    if (out && mem_mapped(out, 4)) st32(out, kr ? 0 : it);
    if (iok_log()) fprintf(stderr, "[iokit] IOServiceGetMatchingServices natively -> %#x, iterator %#x\n", kr, it);
    hook_skip((u32)kr);
}

/* IOServiceGetMatchingService(master, matching) -> io_service_t */
void svc_iok_service(cpu_t *c) {
    ga_t gd = ga_of(c->gpr[4]);
    io_service_t s;
    CFDictionaryRef nd = iok_dict(c, gd);
    if (!nd) return;
    nd = iok_cd_as_image(nd);
    s = IOServiceGetMatchingService(MACH_PORT_NULL, nd); /* consumes nd */
    guest_cf_release(c, gd);
    if (iok_log()) fprintf(stderr, "[iokit] IOServiceGetMatchingService natively -> %#x\n", s);
    hook_skip(s);
}

/* IOBSDNameMatching(master, options, const char *name) -> dict */
void svc_iok_bsdname(cpu_t *c) {
    ga_t n = (ga_t)c->gpr[5], g;
    char b[128];
    CFMutableDictionaryRef d;
    if (!n || !mem_mapped(n, 1)) return;
    mem_copyin(b, n, sizeof b - 1);
    b[sizeof b - 1] = 0;
    if (!(d = IOBSDNameMatching(MACH_PORT_NULL, 0, b))) return;
    g = gplist(c, d);
    CFRelease(d);
    if (iok_log()) fprintf(stderr, "[iokit] IOBSDNameMatching(%s) -> guest %08llx\n", b, (u64)g);
    if (g) hook_skip(g);
}

/* The registry root names the kernel's processor. 10.6 looks it up in its own table, which has no arm64:
   OSKextGetRunning- KernelArchitecture was then NULL, and System Profiler's report on the system crashed. The kernel
   is 10.6's for Intel Macs, as in kern.version; earlier systems have no such property. */
static int iok_kernel_cpu(CFStringRef k, CFTypeRef *v) {
    int n = CFEqual(k, CFSTR("OSKernelCPUType")) ? 7 : CFEqual(k, CFSTR("OSKernelCPUSubtype")) ? 3 : 0;
    if (!n) return 0;
    *v = guest_leopard() || guest_tiger() ? NULL : CFNumberCreate(NULL, kCFNumberIntType, &n);
    return 1;
}

/* IORegistryEntryCreateCFProperties(entry, CFMutableDictionaryRef *, alloc, opts) */
void svc_iok_props(cpu_t *c) {
    u32 e = c->gpr[3];
    ga_t out = ga_of(c->gpr[4]), g = 0;
    CFMutableDictionaryRef d = NULL;
    kern_return_t kr;
    if (!out || !mem_mapped(out, 4)) return;
    kr = IORegistryEntryCreateCFProperties(e, &d, NULL, 0);
    if (!kr && d) {
        CFStringRef ks[] = {CFSTR("OSKernelCPUType"), CFSTR("OSKernelCPUSubtype")};
        CFTypeRef v;
        for (int i = 0; i < 2; i++)
            if (CFDictionaryContainsKey(d, ks[i])) {
                iok_kernel_cpu(ks[i], &v);
                if (v) {
                    CFDictionarySetValue(d, ks[i], v);
                    CFRelease(v);
                } else
                    CFDictionaryRemoveValue(d, ks[i]);
            }
        g = gplist(c, d);
        CFRelease(d);
    }
    if (g) {
        ga_t mc = CF(CFDictionaryCreateMutableCopy, 3, 0, 0, g, 0);
        if (mc) {
            guest_cf_release(c, g);
            g = mc;
        }
    }
    if (!kr && !g) kr = kIOReturnNoMemory;
    stp(out, g);
    if (iok_log())
        fprintf(stderr, "[iokit] IORegistryEntryCreateCFProperties(%#x) -> %#x, guest %08llx\n", e, kr, (u64)g);
    hook_skip((u32)kr);
}

/* IORegistryEntryCreateCFProperty(entry, key, alloc, opts) -> CFTypeRef */
void svc_iok_prop(cpu_t *c) {
    u32 e = c->gpr[3];
    ga_t gk = ga_of(c->gpr[4]), g = 0;
    CFStringRef k;
    CFTypeRef v;
    if (!e || !gk || !(k = guest_cfstring_native(c, gk))) return;
    if (!iok_kernel_cpu(k, &v)) v = IORegistryEntryCreateCFProperty(e, k, NULL, 0);
    if (v) {
        g = gplist(c, v);
        CFRelease(v);
    }
    if (iok_log()) {
        char kb[64] = "?";
        CFStringGetCString(k, kb, sizeof kb, kCFStringEncodingUTF8);
        fprintf(stderr, "[iokit] IORegistryEntryCreateCFProperty(%#x, %s) -> guest %08llx\n", e, kb, (u64)g);
    }
    CFRelease(k);
    hook_skip(g);
}

int ion_match(cpu_t *c, ga_t gport, const char *type, CFDictionaryRef dict, reg_t fn, reg_t ref, io_iterator_t *it,
    kern_return_t *kr);

/* IOServiceAddMatchingNotification(port, type, matching, cb, refcon, io_iterator_t *) */
void svc_iok_addnotif(cpu_t *c) {
    ga_t tp = ga_of(c->gpr[4]), gd = ga_of(c->gpr[5]), out = ga_of(c->gpr[8]);
    char type[64] = "";
    CFDictionaryRef nd;
    io_iterator_t it = 0;
    kern_return_t kr;
    if (tp && mem_mapped(tp, 1)) {
        mem_copyin(type, tp, sizeof type - 1);
        type[sizeof type - 1] = 0;
    }
    if (type[0] && (nd = iok_dict(c, gd))) { /* natively, later arrivals and removals too (ionote.c) */
        if (ion_match(c, ga_of(c->gpr[3]), type, nd, c->gpr[6], c->gpr[7], &it, &kr)) {
            guest_cf_release(c, gd);
            if (out && mem_mapped(out, 4)) st32(out, kr ? 0 : it);
            if (iok_log())
                fprintf(stderr, "[iokit] IOServiceAddMatchingNotification(%s) natively -> %#x, iterator %#x\n", type,
                    kr, it);
            hook_skip((u32)kr);
            return;
        }
        CFRelease(nd);
    }
    if (!strcmp(type, "IOServiceFirstMatch") || !strcmp(type, "IOServiceMatched") ||
        !strcmp(type, "IOServicePublish") || !strcmp(type, "IOServiceFirstPublish")) {
        if (!(nd = iok_dict(c, gd))) return;
    } else { /* terminations and the like: an iterator over nothing */
        CFMutableDictionaryRef m =
            CFDictionaryCreateMutable(0, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(m, CFSTR(kIOProviderClassKey), CFSTR("PpcxNoSuchClass"));
        nd = m;
    }
    kr = IOServiceGetMatchingServices(MACH_PORT_NULL, nd, &it); /* consumes nd */
    guest_cf_release(c, gd);
    if (out && mem_mapped(out, 4)) st32(out, kr ? 0 : it);
    if (iok_log()) fprintf(stderr, "[iokit] IOServiceAddMatchingNotification(%s) -> %#x, iterator %#x\n", type, kr, it);
    hook_skip((u32)kr);
}

/* ---- HID: 10.6's IOHIDManager / IOHIDDevice reach a device through IOHIDLib's
   user client, which cannot work here: PowerPC programs saw no HID device (tests/periph hid: 0 devices where
   Rosetta found 1). The calls are answered by this Mac's IOHID: managers, devices, elements and queues are
   guest proxies (px_wrap); values are guest CFData objects carrying the value (the guest owns and frees them).
   A manager's device-matching callback is called for each device when the manager is open and scheduled (from
   that call); input-value and removal callbacks are accepted and not called yet - games read their pads with
   IOHIDDeviceGetValue or a queue. PPCX_NO_HID=1 leaves HID to the guest; PPCX_HIDLOG=1 logs. ---- */

int svc_hid_on(void) {
    return !getenv("PPCX_NO_HID");
}

static int hid_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_HIDLOG") ? 1 : 0;
    return v;
}

#define HLOG(...)                                    \
    do {                                             \
        if (hid_log()) fprintf(stderr, __VA_ARGS__); \
    } while (0)
#define HV_MAGIC 0x48494456u /* 'HIDV' */

/* a guest value: magic, element proxy, integer, time stamp (2 words), physical and calibrated scaled
   values (2 doubles), length, bytes */
static ga_t hid_gvalue(cpu_t *c, IOHIDValueRef v) {
    u8 b[64 + 256];
    u32 n, len;
    uint64_t ts;
    double p, k;
    CFIndex l;
    if (!v) return 0;
    l = IOHIDValueGetLength(v);
    len = l > 0 && l <= 256 ? (u32)l : 0;
    ts = IOHIDValueGetTimeStamp(v);
    p = IOHIDValueGetScaledValue(v, kIOHIDValueScaleTypePhysical);
    k = IOHIDValueGetScaledValue(v, kIOHIDValueScaleTypeCalibrated);
#define W(o, x)                    \
    do {                           \
        u32 y_ = (u32)(x);         \
        b[o] = (u8)(y_ >> 24);     \
        b[o + 1] = (u8)(y_ >> 16); \
        b[o + 2] = (u8)(y_ >> 8);  \
        b[o + 3] = (u8)y_;         \
    } while (0)
    W(0, HV_MAGIC);
    W(4, px_wrap(c, IOHIDValueGetElement(v)));
    W(8, (u32)IOHIDValueGetIntegerValue(v));
    W(12, (u32)(ts >> 32));
    W(16, (u32)ts);
    {
        uint64_t q;
        memcpy(&q, &p, 8);
        W(20, (u32)(q >> 32));
        W(24, (u32)q);
        memcpy(&q, &k, 8);
        W(28, (u32)(q >> 32));
        W(32, (u32)q);
    }
    W(36, len);
    if (len) memcpy(b + 40, IOHIDValueGetBytePtr(v), len);
#undef W
    n = 40 + len;
    return gcfdata(c, b, n);
}

/* a guest value's words (10 of them); *ptr: its bytes */
static int hid_value_words(cpu_t *c, ga_t g, u32 *w, ga_t *ptr) {
    ga_t p;
    if (!g || CF(CFGetTypeID, 1, g, 0, 0, 0) != CF(CFDataGetTypeID, 0, 0, 0, 0, 0) ||
        CF(CFDataGetLength, 1, g, 0, 0, 0) < 40)
        return 0;
    p = CF(CFDataGetBytePtr, 1, g, 0, 0, 0);
    if (!p || !mem_mapped(p, 40) || ld32(p) != HV_MAGIC) return 0;
    {
        int k;
        for (k = 0; k < 10; k++) w[k] = ld32(p + 4 * k);
    }
    if (ptr) *ptr = p + 40;
    return 1;
}

static IOHIDValueRef hid_nvalue(cpu_t *c, ga_t g) { /* a new native value from a guest one */
    u32 w[10];
    ga_t bp;
    IOHIDElementRef e;
    if (!hid_value_words(c, g, w, &bp) || !(e = (IOHIDElementRef)px_unwrap(w[1]))) return NULL;
    if (w[9]) return IOHIDValueCreateWithBytes(NULL, e, ((uint64_t)w[3] << 32) | w[4], GPTR(bp), (CFIndex)w[9]);
    return IOHIDValueCreateWithIntegerValue(NULL, e, ((uint64_t)w[3] << 32) | w[4], (CFIndex)(s32)w[2]);
}

static ga_t hid_garray(cpu_t *c, CFArrayRef a) { /* native objects as a new guest CFArray of proxies */
    static u32 cb;
    ga_t r;
    CFIndex i, n = a ? CFArrayGetCount(a) : 0;
    if (!cb) cb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks");
    if (!a || !(r = CF(CFArrayCreateMutable, 3, 0, 0, cb, 0))) return 0;
    for (i = 0; i < n; i++) {
        ga_t p = px_wrap(c, CFArrayGetValueAtIndex(a, i));
        if (p) CF(CFArrayAppendValue, 2, r, p, 0, 0);
    }
    return r;
}

static CFDictionaryRef hid_ndict(cpu_t *c, ga_t g) {
    CFPropertyListRef d = nplist(c, g);
    if (d && CFGetTypeID(d) != CFDictionaryGetTypeID() && CFGetTypeID(d) != CFArrayGetTypeID()) {
        CFRelease(d);
        d = NULL;
    }
    return (CFDictionaryRef)d;
}

/* (hidold.c) */
CFPropertyListRef svc_nplist(cpu_t *c, ga_t g) {
    return nplist(c, g);
}

/* managers: what the device-matching callback needs */
#define HMG 16

static struct {
    ga_t g, cb, ctx;
    u32 rcb, rctx;
    int open, sched, natcb;
    CFMutableSetRef seen;
} g_hid_managers[HMG];

static int hm_slot(ga_t g) {
    int i;
    for (i = 0; i < HMG; i++)
        if (g_hid_managers[i].g == g) return i;
    for (i = 0; i < HMG; i++)
        if (!g_hid_managers[i].g) {
            g_hid_managers[i].g = g;
            return i;
        }
    return -1;
}

/* the guest's device-matching callback, once for each device (main thread) */
static void hm_match_one(cpu_t *c, int i, IOHIDDeviceRef d) {
    ga_t a[4];
    if (!g_hid_managers[i].seen) g_hid_managers[i].seen = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    if (!g_hid_managers[i].seen || CFSetContainsValue(g_hid_managers[i].seen, d)) return;
    CFSetAddValue(g_hid_managers[i].seen, d);
    a[0] = g_hid_managers[i].ctx;
    a[1] = 0;
    a[2] = g_hid_managers[i].g;
    a[3] = px_wrap(c, d);
    HLOG("[hid] device matched: callback %08llx\n", (u64)(g_hid_managers[i].cb));
    guest_call(c, g_hid_managers[i].cb, 4, a);
}

static void hid_native_match(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d);

static void hm_announce(cpu_t *c, int i) {
    IOHIDManagerRef m;
    CFSetRef s;
    CFIndex n, k;
    const void **v;
    if (i < 0 || !g_hid_managers[i].cb || !g_hid_managers[i].open || !g_hid_managers[i].sched ||
        !(m = (IOHIDManagerRef)px_unwrap(g_hid_managers[i].g)))
        return;
    /* devices plugged in later: the native callback queues them */
    if (!g_hid_managers[i].natcb) {
        g_hid_managers[i].natcb = 1;
        if (!getenv("PPCX_HID_NOHOTPLUG"))
            IOHIDManagerRegisterDeviceMatchingCallback(m, hid_native_match, (void *)(intptr_t)i);
    }
    if (!(s = IOHIDManagerCopyDevices(m))) return;
    n = CFSetGetCount(s);
    v = calloc((size_t)n + 1, sizeof *v);
    if (v) {
        CFSetGetValues(s, v);
        for (k = 0; k < n; k++) hm_match_one(c, i, (IOHIDDeviceRef)v[k]);
        free(v);
    }
    CFRelease(s);
}

#define NOBJ(T, r) ((T)px_unwrap(c->gpr[r]))

void svc_hid_mgr_create(cpu_t *c) {
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, c->gpr[4]);
    ga_t g = m ? px_wrap_own(c, m) : 0;
    if (m) CFRelease(m);
    HLOG("[hid] IOHIDManagerCreate -> %08llx\n", (u64)g);
    hook_skip(g);
}

/* SetDeviceMatching(m, dict) / SetDeviceMatchingMultiple(m, array) */
void svc_hid_mgr_match(cpu_t *c) {
    IOHIDManagerRef m = NOBJ(IOHIDManagerRef, 3);
    CFTypeRef d;
    if (!m) return;
    d = c->gpr[4] ? hid_ndict(c, ga_of(c->gpr[4])) : NULL;
    if (d && CFGetTypeID(d) == CFArrayGetTypeID())
        IOHIDManagerSetDeviceMatchingMultiple(m, (CFArrayRef)d);
    else
        IOHIDManagerSetDeviceMatching(m, (CFDictionaryRef)d);
    if (d) CFRelease(d);
    hook_skip(0);
}

void svc_hid_mgr_open(cpu_t *c) {
    IOHIDManagerRef m = NOBJ(IOHIDManagerRef, 3);
    IOReturn r;
    int i;
    if (!m) return;
    r = IOHIDManagerOpen(m, c->gpr[4]);
    HLOG("[hid] IOHIDManagerOpen -> %#x\n", r);
    i = hm_slot(ga_of(c->gpr[3]));
    if (i >= 0) g_hid_managers[i].open = 1;
    hm_announce(c, i);
    hook_skip((u32)r);
}

void svc_hid_mgr_close(cpu_t *c) {
    IOHIDManagerRef m = NOBJ(IOHIDManagerRef, 3);
    int i;
    if (!m) return;
    i = hm_slot(ga_of(c->gpr[3]));
    if (i >= 0) g_hid_managers[i].open = 0;
    hook_skip((u32)IOHIDManagerClose(m, c->gpr[4]));
}

/* IOHIDManagerCopyDevices: a set of the guest's stand-ins for the devices. */
void svc_hid_mgr_copydevices(cpu_t *c) {
    static u32 cb;
    IOHIDManagerRef m = NOBJ(IOHIDManagerRef, 3);
    CFSetRef s;
    CFIndex n, k;
    const void **v;
    ga_t r = 0;
    u32 m2, arr;
    if (!m) return;
    if (!cb) cb = guest_sym("CoreFoundation", "_kCFTypeSetCallBacks");
    if ((s = IOHIDManagerCopyDevices(m))) {
        n = CFSetGetCount(s);
        v = calloc((size_t)n + 1, sizeof *v);
        if (v && n) {
            CFSetGetValues(s, v);
            m2 = guest_scratch_mark();
            arr = guest_scratch(WSZ * (u32)n);
            for (k = 0; k < n; k++) stp(arr + WSZ * (u32)k, px_wrap(c, v[k]));
            r = CF(CFSetCreate, 4, 0, arr, gint((u32)n), cb);
            guest_scratch_release(m2);
        }
        free(v);
        CFRelease(s);
    }
    HLOG("[hid] IOHIDManagerCopyDevices -> %08llx\n", (u64)r);
    hook_skip(r);
}

void svc_hid_mgr_regmatch(cpu_t *c) {
    int i;
    if (!px_unwrap(ga_of(c->gpr[3]))) return;
    i = hm_slot(ga_of(c->gpr[3]));
    if (i >= 0) {
        g_hid_managers[i].cb = ga_of(c->gpr[4]);
        g_hid_managers[i].ctx = ga_of(c->gpr[5]);
    }
    hm_announce(c, i);
    hook_skip(0);
}

void svc_hid_mgr_sched(cpu_t *c) {
    int i;
    IOHIDManagerRef m = NOBJ(IOHIDManagerRef, 3);
    if (!m) return;
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
    i = hm_slot(ga_of(c->gpr[3]));
    if (i >= 0) g_hid_managers[i].sched = 1;
    hm_announce(c, i);
    hook_skip(0);
}

/* callbacks registered, (un)scheduling, input matching: accepted */
void svc_hid_accept(cpu_t *c) {
    if (!px_unwrap(ga_of(c->gpr[3]))) return;
    hook_skip(0);
}

/* IOHIDManager/DeviceGetProperty(o, key) (a Get: the guest object stays ours) */
void svc_hid_getprop(cpu_t *c) {
    CFTypeRef o = px_unwrap(ga_of(c->gpr[3])), v = NULL;
    CFStringRef k;
    ga_t g = 0;
    if (!o || !(k = guest_cfstring_native(c, ga_of(c->gpr[4])))) return;
    if (CFGetTypeID(o) == IOHIDDeviceGetTypeID())
        v = IOHIDDeviceGetProperty((IOHIDDeviceRef)o, k);
    else if (CFGetTypeID(o) == IOHIDManagerGetTypeID())
        v = IOHIDManagerGetProperty((IOHIDManagerRef)o, k);
    else if (CFGetTypeID(o) == IOHIDElementGetTypeID())
        v = IOHIDElementGetProperty((IOHIDElementRef)o, k);
    if (v) g = ps_unowned(c, v);
    CFRelease(k);
    hook_skip(g);
}

void svc_hid_dev_conforms(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    if (!d) return;
    hook_skip(IOHIDDeviceConformsTo(d, c->gpr[4], c->gpr[5]) ? 1 : 0);
}

void svc_hid_dev_open(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    IOReturn r;
    if (!d) return;
    r = IOHIDDeviceOpen(d, c->gpr[4]);
    HLOG("[hid] IOHIDDeviceOpen -> %#x\n", r);
    hook_skip((u32)r);
}

void svc_hid_dev_close(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    if (!d) return;
    hook_skip((u32)IOHIDDeviceClose(d, c->gpr[4]));
}

void svc_hid_dev_elements(cpu_t *c) { /* CopyMatchingElements(dev, matching, options) */
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    CFDictionaryRef m;
    CFArrayRef a;
    ga_t g;
    if (!d) return;
    m = c->gpr[4] ? hid_ndict(c, ga_of(c->gpr[4])) : NULL;
    a = IOHIDDeviceCopyMatchingElements(d, m, c->gpr[5]);
    if (m) CFRelease(m);
    g = hid_garray(c, a);
    HLOG("[hid] IOHIDDeviceCopyMatchingElements -> %ld elements\n", a ? (long)CFArrayGetCount(a) : -1L);
    if (a) CFRelease(a);
    hook_skip(g);
}

void svc_hid_dev_getvalue(cpu_t *c) { /* GetValue(dev, element, IOHIDValueRef *) */
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 4);
    IOHIDValueRef v = NULL;
    IOReturn r;
    ga_t out = ga_of(c->gpr[5]);
    if (!d || !e) return;
    r = IOHIDDeviceGetValue(d, e, &v);
    /* (a Get: the element's value, ours, until its next one - games ask many times a second) */
    if (out && mem_mapped(out, WSZ)) {
        /* element -> guest value */
        static CFMutableDictionaryRef last;
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
        ga_t g = !r && v ? hid_gvalue(c, v) : 0, old = 0;
        if (g) {
            pthread_mutex_lock(&mu);
            if (!last) last = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, NULL);
            old = ga_of((uintptr_t)CFDictionaryGetValue(last, e));
            CFDictionarySetValue(last, e, (const void *)(uintptr_t)g);
            pthread_mutex_unlock(&mu);
        }
        stp(out, g);
        guest_cf_release(c, old);
    }
    hook_skip((u32)r);
}

void svc_hid_dev_setvalue(cpu_t *c) { /* SetValue(dev, element, value) */
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    IOHIDValueRef v;
    IOReturn r;
    if (!d) return;
    v = hid_nvalue(c, ga_of(c->gpr[5]));
    r = v ? IOHIDDeviceSetValue(d, NOBJ(IOHIDElementRef, 4), v) : kIOReturnBadArgument;
    if (v) CFRelease(v);
    hook_skip((u32)r);
}

void svc_hid_dev_service(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    if (!d) return;
    hook_skip(IOHIDDeviceGetService(d));
}

/* elements */
void svc_hid_el_device(cpu_t *c) {
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 3);
    if (!e) return;
    hook_skip(px_wrap(c, IOHIDElementGetDevice(e)));
}

void svc_hid_el_parent(cpu_t *c) {
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 3);
    IOHIDElementRef p;
    if (!e) return;
    p = IOHIDElementGetParent(e);
    hook_skip(p ? px_wrap(c, p) : 0);
}

void svc_hid_el_children(cpu_t *c) {
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 3);
    CFArrayRef a;
    ga_t g;
    if (!e) return;
    a = IOHIDElementGetChildren(e);
    g = hid_garray(c, a);
    hook_skip(g);
}

void svc_hid_el_name(cpu_t *c) {
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 3);
    CFStringRef s;
    if (!e) return;
    s = IOHIDElementGetName(e);
    hook_skip(ps_unowned(c, s));
}

#define HEL_INT(nm, call)                             \
    void svc_hid_el_##nm(cpu_t *c) {                  \
        IOHIDElementRef e = NOBJ(IOHIDElementRef, 3); \
        if (!e) return;                               \
        hook_skip((u32)(call));                       \
    }

HEL_INT(type, IOHIDElementGetType(e))

HEL_INT(usage, IOHIDElementGetUsage(e))

HEL_INT(usagepage, IOHIDElementGetUsagePage(e))
HEL_INT(cookie, IOHIDElementGetCookie(e))
HEL_INT(lmin, IOHIDElementGetLogicalMin(e))
HEL_INT(lmax, IOHIDElementGetLogicalMax(e))
HEL_INT(pmin, IOHIDElementGetPhysicalMin(e))
HEL_INT(pmax, IOHIDElementGetPhysicalMax(e))
HEL_INT(reportid, IOHIDElementGetReportID(e))
HEL_INT(reportsize, IOHIDElementGetReportSize(e))
HEL_INT(reportcount, IOHIDElementGetReportCount(e))
HEL_INT(unit, IOHIDElementGetUnit(e))
HEL_INT(unitexp, IOHIDElementGetUnitExponent(e))
HEL_INT(collection, IOHIDElementGetCollectionType(e))
HEL_INT(isarray, IOHIDElementIsArray(e))
HEL_INT(isrelative, IOHIDElementIsRelative(e))
HEL_INT(isvirtual, IOHIDElementIsVirtual(e))
HEL_INT(iswrapping, IOHIDElementIsWrapping(e))
HEL_INT(isnonlinear, IOHIDElementIsNonLinear(e))
HEL_INT(hasnull, IOHIDElementHasNullState(e))
HEL_INT(haspreferred, IOHIDElementHasPreferredState(e))

void svc_hid_el_dupindex(cpu_t *c) {
    if (!px_unwrap(ga_of(c->gpr[3]))) return;
    hook_skip(0);
}

/* values */
void svc_hid_val_element(cpu_t *c) {
    u32 w[10];
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, NULL)) return;
    hook_skip(w[1]);
}

void svc_hid_val_int(cpu_t *c) {
    u32 w[10];
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, NULL)) return;
    hook_skip64(WSZ == 8 ? (u64)(s64)(s32)w[2] : (u64)w[2] << 32);
}

void svc_hid_val_ts(cpu_t *c) {
    u32 w[10];
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, NULL)) return;
    hook_skip64((u64)w[3] << 32 | w[4]);
}

void svc_hid_val_len(cpu_t *c) {
    u32 w[10];
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, NULL)) return;
    hook_skip(w[9]);
}

void svc_hid_val_bytes(cpu_t *c) {
    u32 w[10];
    ga_t p;
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, &p)) return;
    hook_skip(w[9] ? p : 0);
}

void svc_hid_val_scaled(cpu_t *c) { /* GetScaledValue(value, type): physical 0, calibrated 1 (f1) */
    u32 w[10];
    if (!hid_value_words(c, ga_of(c->gpr[3]), w, NULL)) return;
    c->fpr[1] = c->gpr[4] == kIOHIDValueScaleTypeCalibrated ? ((u64)w[7] << 32 | w[8]) : ((u64)w[5] << 32 | w[6]);
    hook_skip(c->gpr[3]);
}

/* CreateWithIntegerValue(alloc, element, uint64 ts (r5:r6), CFIndex value (r7)) */
void svc_hid_val_createint(cpu_t *c) {
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 4);
    IOHIDValueRef v;
    ga_t g;
    if (!e) return;
    v = IOHIDValueCreateWithIntegerValue(NULL, e,
        WSZ == 8 ? (uint64_t)c->gpr[5] : ((uint64_t)c->gpr[5] << 32) | (u32)c->gpr[6],
        WSZ == 8 ? (CFIndex)c->gpr[6] : (CFIndex)(s32)c->gpr[7]);
    g = hid_gvalue(c, v);
    if (v) CFRelease(v);
    hook_skip(g);
}

/* queues */
void svc_hid_q_create(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 4);
    IOHIDQueueRef q;
    ga_t g;
    if (!d) return;
    q = IOHIDQueueCreate(NULL, d, (CFIndex)c->gpr[5], c->gpr[6]);
    g = q ? px_wrap_own(c, q) : 0;
    if (q) CFRelease(q);
    hook_skip(g);
}

void svc_hid_q_add(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 4);
    if (!q || !e) return;
    IOHIDQueueAddElement(q, e);
    hook_skip(0);
}

void svc_hid_q_remove(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 4);
    if (!q || !e) return;
    IOHIDQueueRemoveElement(q, e);
    hook_skip(0);
}

void svc_hid_q_contains(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    IOHIDElementRef e = NOBJ(IOHIDElementRef, 4);
    if (!q || !e) return;
    hook_skip(IOHIDQueueContainsElement(q, e) ? 1 : 0);
}

void svc_hid_q_start(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    if (!q) return;
    IOHIDQueueStart(q);
    hook_skip(0);
}

void svc_hid_q_stop(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    if (!q) return;
    IOHIDQueueStop(q);
    hook_skip(0);
}

void svc_hid_q_depth(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    if (!q) return;
    hook_skip(ga_of(IOHIDQueueGetDepth(q)));
}

void svc_hid_q_device(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    if (!q) return;
    hook_skip(px_wrap(c, IOHIDQueueGetDevice(q)));
}

static __thread int t_qnext0;

/* CopyNextValue(q) / CopyNextValueWithTimeout(q, double timeout (f1)) */
void svc_hid_q_next(cpu_t *c) {
    IOHIDQueueRef q = NOBJ(IOHIDQueueRef, 3);
    IOHIDValueRef v;
    double t;
    ga_t g;
    if (!q) return;
    memcpy(&t, &c->fpr[1], 8);
    v = IOHIDQueueCopyNextValueWithTimeout(q, t_qnext0 ? 0 : t > 0 && t < 5 ? t : 0);
    g = hid_gvalue(c, v);
    if (v) CFRelease(v);
    hook_skip(g);
}

void svc_hid_q_next0(cpu_t *c) {
    t_qnext0 = 1;
    svc_hid_q_next(c);
    t_qnext0 = 0;
}

/* input values: this Mac's callbacks (on the main run loop's passes, cgs_mainrl_drain) queue them; they are
   delivered on the guest's main thread from its next CFRunLoopRunSpecific (the guest's event loop is poked) */
/* what the native callbacks owe the guest, delivered by its main thread (CFRunLoopRunSpecific, below):
   kind 0 an input value, 1 a removal (a manager's: with the device; a device's own: without), 2 a device
   matched after the manager's first announcement (plugged in later) */
typedef struct hidev {
    struct hidev *next;
    ga_t cb, ctx, sender;
    IOHIDValueRef v;
    int kind, mgr;
    IOHIDDeviceRef dev;
    /* (kind 3: a guest call, hidold.c) */
    ga_t args[8];
    int nargs;
    ga_t gbuf, blen;
    void *hbuf;
} hidev;

static hidev *g_hid_queue, **g_hid_queue_tail = &g_hid_queue;
static pthread_mutex_t g_hid_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_hid_queue_len;
#define HCB 32

static struct {
    ga_t cb, ctx, sender;
} g_hid_callbacks[HCB];

/* removal callbacks */
static struct {
    ga_t cb, ctx, sender;
} g_hid_removal_callbacks[HCB];

static void hq_put(hidev *e) {
    extern void cgs_poke_guest(void);
    pthread_mutex_lock(&g_hid_queue_lock);
    *g_hid_queue_tail = e;
    g_hid_queue_tail = &e->next;
    g_hid_queue_len++;
    pthread_mutex_unlock(&g_hid_queue_lock);
    cgs_poke_guest();
}

static void hid_native_cb(void *ctx, IOReturn r, void *sender, IOHIDValueRef v) {
    int k = (int)(intptr_t)ctx;
    hidev *e;
    (void)r;
    (void)sender;
    if (k < 0 || k >= HCB || !g_hid_callbacks[k].cb || !v || g_hid_queue_len > 4096 || !(e = calloc(1, sizeof *e)))
        return;
    e->cb = g_hid_callbacks[k].cb;
    e->ctx = g_hid_callbacks[k].ctx;
    e->sender = g_hid_callbacks[k].sender;
    e->v = (IOHIDValueRef)CFRetain(v);
    hq_put(e);
}

static void hid_native_rm_mgr(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d) { /* a manager's device went */
    int k = (int)(intptr_t)ctx;
    hidev *e;
    (void)r;
    (void)sender;
    HLOG("[hid] device removed (manager slot %d)\n", k);
    if (k < 0 || k >= HCB || !g_hid_removal_callbacks[k].cb || !d || !(e = calloc(1, sizeof *e))) return;
    e->kind = 1;
    e->cb = g_hid_removal_callbacks[k].cb;
    e->ctx = g_hid_removal_callbacks[k].ctx;
    e->sender = g_hid_removal_callbacks[k].sender;
    e->dev = (IOHIDDeviceRef)CFRetain(d);
    hq_put(e);
}

static void hid_native_rm_dev(void *ctx, IOReturn r, void *sender) { /* this device went */
    int k = (int)(intptr_t)ctx;
    hidev *e;
    (void)r;
    (void)sender;
    HLOG("[hid] device removed (slot %d)\n", k);
    if (k < 0 || k >= HCB || !g_hid_removal_callbacks[k].cb || !(e = calloc(1, sizeof *e))) return;
    e->kind = 1;
    e->cb = g_hid_removal_callbacks[k].cb;
    e->ctx = g_hid_removal_callbacks[k].ctx;
    e->sender = g_hid_removal_callbacks[k].sender;
    hq_put(e);
}

static void hid_native_match(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d) {
    int i = (int)(intptr_t)ctx;
    hidev *e;
    (void)r;
    (void)sender;
    if (i < 0 || i >= HMG || !d || !(e = calloc(1, sizeof *e))) return;
    e->kind = 2;
    e->mgr = i;
    e->dev = (IOHIDDeviceRef)CFRetain(d);
    hq_put(e);
}

/* a guest function to call from the guest's main thread (its run loop), with hbuf's len bytes copied to
   gbuf first: callbacks of the old HID interfaces (hidold.c), from this Mac's run loop */
void hid_queue_guest_call(u32 fn, int n, const ga_t *args, ga_t gbuf, const void *hbuf, ga_t len) {
    hidev *e;
    int k;
    if (!fn || n > 8 || g_hid_queue_len > 4096 || !(e = calloc(1, sizeof *e))) return;
    e->kind = 3;
    e->cb = fn;
    e->nargs = n;
    for (k = 0; k < n; k++) e->args[k] = args[k];
    if (gbuf && hbuf && len && (e->hbuf = malloc(len))) {
        memcpy(e->hbuf, hbuf, len);
        e->gbuf = gbuf;
        e->blen = len;
    }
    hq_put(e);
}

static int hrm_slot(ga_t sender) {
    int k;
    for (k = 0; k < HCB; k++)
        if (g_hid_removal_callbacks[k].sender == sender) return k;
    for (k = 0; k < HCB; k++)
        if (!g_hid_removal_callbacks[k].sender) return k;
    return -1;
}

void svc_hid_regremoval(cpu_t *c) { /* IOHIDManager/DeviceRegisterRemovalCallback(o, cb, ctx) */
    CFTypeRef o = px_unwrap(ga_of(c->gpr[3]));
    int k;
    if (!o) return;
    if ((k = hrm_slot(ga_of(c->gpr[3]))) < 0) {
        hook_skip(0);
        return;
    }
    g_hid_removal_callbacks[k].sender = ga_of(c->gpr[3]);
    g_hid_removal_callbacks[k].cb = ga_of(c->gpr[4]);
    g_hid_removal_callbacks[k].ctx = ga_of(c->gpr[5]);
    if (CFGetTypeID(o) == IOHIDManagerGetTypeID())
        IOHIDManagerRegisterDeviceRemovalCallback(
            (IOHIDManagerRef)o, c->gpr[4] ? hid_native_rm_mgr : NULL, (void *)(intptr_t)k);
    else if (CFGetTypeID(o) == IOHIDDeviceGetTypeID())
        IOHIDDeviceRegisterRemovalCallback(
            (IOHIDDeviceRef)o, c->gpr[4] ? hid_native_rm_dev : NULL, (void *)(intptr_t)k);
    HLOG("[hid] removal callback %08llx registered (slot %d)\n", (u64)c->gpr[4], k);
    hook_skip(0);
}

static int hcb_slot(ga_t sender) {
    int k;
    for (k = 0; k < HCB; k++)
        if (g_hid_callbacks[k].sender == sender) return k;
    for (k = 0; k < HCB; k++)
        if (!g_hid_callbacks[k].sender) return k;
    return -1;
}

void svc_hid_regvalue(cpu_t *c) { /* IOHIDManager/DeviceRegisterInputValueCallback(o, cb, ctx) */
    CFTypeRef o = px_unwrap(ga_of(c->gpr[3]));
    int k;
    if (!o) return;
    if ((k = hcb_slot(ga_of(c->gpr[3]))) < 0) {
        hook_skip(0);
        return;
    }
    g_hid_callbacks[k].sender = ga_of(c->gpr[3]);
    g_hid_callbacks[k].cb = ga_of(c->gpr[4]);
    g_hid_callbacks[k].ctx = ga_of(c->gpr[5]);
    if (CFGetTypeID(o) == IOHIDManagerGetTypeID())
        IOHIDManagerRegisterInputValueCallback(
            (IOHIDManagerRef)o, c->gpr[4] ? hid_native_cb : NULL, (void *)(intptr_t)k);
    else if (CFGetTypeID(o) == IOHIDDeviceGetTypeID())
        IOHIDDeviceRegisterInputValueCallback((IOHIDDeviceRef)o, c->gpr[4] ? hid_native_cb : NULL, (void *)(intptr_t)k);
    HLOG("[hid] input value callback %08llx registered (slot %d)\n", (u64)c->gpr[4], k);
    hook_skip(0);
}

void svc_hid_dev_sched(cpu_t *c) {
    IOHIDDeviceRef d = NOBJ(IOHIDDeviceRef, 3);
    if (!d) return;
    IOHIDDeviceScheduleWithRunLoop(d, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
    hook_skip(0);
}

/* CFRunLoopRunSpecific: the guest's main thread delivers what is owed */
void svc_hid_runspecific(cpu_t *c) {
    reg_t sv[8];
    int i;
    hidev *e;
    if (!g_hid_queue || !pthread_main_np()) return;
    for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
    for (;;) {
        ga_t gv, a[4];
        pthread_mutex_lock(&g_hid_queue_lock);
        e = g_hid_queue;
        if (e) {
            g_hid_queue = e->next;
            if (!g_hid_queue) g_hid_queue_tail = &g_hid_queue;
            g_hid_queue_len--;
        }
        pthread_mutex_unlock(&g_hid_queue_lock);
        if (!e) break;
        if (e->kind == 0) {
            if ((gv = hid_gvalue(c, e->v))) {
                a[0] = e->ctx;
                a[1] = 0;
                a[2] = e->sender;
                a[3] = gv;
                guest_call(c, e->cb, 4, a);
                guest_cf_release(c, gv);
            }
        } else if (e->kind == 1) {
            a[0] = e->ctx;
            a[1] = 0;
            a[2] = e->sender;
            a[3] = e->dev ? px_wrap(c, e->dev) : 0;
            /* (back again: announced again) */
            if (e->dev) {
                int m;
                for (m = 0; m < HMG; m++)
                    if (g_hid_managers[m].seen) CFSetRemoveValue(g_hid_managers[m].seen, e->dev);
            }
            guest_call(c, e->cb, e->dev ? 4 : 3, a);
        } else if (e->kind == 2 && g_hid_managers[e->mgr].cb && g_hid_managers[e->mgr].open)
            hm_match_one(c, e->mgr, e->dev);
        else if (e->kind == 3) {
            if (e->hbuf && mem_mapped(e->gbuf, e->blen)) mem_copyout(e->gbuf, e->hbuf, e->blen);
            guest_call(c, e->cb, e->nargs, e->args);
        }
        free(e->hbuf);
        if (e->v) CFRelease(e->v);
        if (e->dev) CFRelease(e->dev);
        free(e);
    }
    for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
}

/* IOObjectConformsTo / IOObjectGetClass: 10.6's MIG forms said "no" for everything here (CarbonCore's walk from
   a volume up to its media never found the IOMedia, so a disc image was no removable disc) */
void svc_iok_conforms(cpu_t *c) { /* IOObjectConformsTo(object, const char *className) */
    char cl[128];
    if (!c->gpr[3] || !c->gpr[4] || !mem_mapped(c->gpr[4], 1)) return;
    mem_copyin(cl, c->gpr[4], sizeof cl - 1);
    cl[sizeof cl - 1] = 0;
    hook_skip(IOObjectConformsTo(c->gpr[3], cl) ? 1 : 0);
}

void svc_iok_getclass(cpu_t *c) { /* IOObjectGetClass(object, io_name_t className) */
    io_name_t n;
    kern_return_t kr;
    if (!c->gpr[3] || !c->gpr[4] || !mem_mapped(c->gpr[4], sizeof n)) return;
    kr = IOObjectGetClass(c->gpr[3], n);
    if (!kr) mem_copyout(c->gpr[4], n, (u32)strlen(n) + 1);
    hook_skip((u32)kr);
}

/* ---- Display Manager (liboah's): mode lists and small display IDs. The 10.6 QD builds DMNewDisplayModeList
   from window-server display information this process does not have: 0 modes, and Zoo Tycoon 2 counting its
   adapter's modes read in front of its adapter table (pc 0 in enumerateD3DAdapterModes, after the disc check).
   The list is made from this Mac's modes (one entry per size and refresh rate, 16 and 32 bits each), as the 10.6
   structures in guest memory, and the iterator is called with each. In a virtual machine the main display's ID is
   1, which Zoo Tycoon 2 takes for "no display yet": small IDs go to the guest tagged (0x52440000 + id) and are
   untagged where the guest hands one back. PPCX_NO_DMMODES=1, PPCX_NO_DMIDTAG=1, PPCX_DMLOG=1. ---- */
#define DMLIST_MAGIC 0x444d4c53u
#define DMID_TAG 0x52440000u
#define DMM 320 /* bytes per mode in the guest */

int svc_dm_on(void) {
    return !getenv("PPCX_NO_DMMODES");
}

int svc_dmid_on(void) {
    return !getenv("PPCX_NO_DMIDTAG");
}

static int dm_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_DMLOG") ? 1 : 0;
    return v;
}

/* Fills in one mode of the Display Manager's list (DMDisplayModeListEntryRec and what it points to) at b. */
static void dm_fill(ga_t b, u32 idx, u32 w, u32 h, u32 hz) {
    ga_t E = b, RES = b + 32, SW = b + 64, BLK = b + 84, D = b + 104, DSW = b + 144, VP = b + 184, TIM = b + 272;
    int k;
    memset(GPTR(b), 0, DMM);
    st32(E, 3);
    st32(E + 4, SW);
    st32(E + 8, RES);
    st32(E + 12, TIM);
    st32(E + 16, BLK);
    st32(RES, idx ? 0x100 + idx - 1 : 0);
    st32(RES + 4, 0x100 + idx);
    st32(RES + 8, w);
    st32(RES + 12, h);
    st32(RES + 16, (hz ? hz : 60) << 16);
    st32(RES + 20, 0x81);
    st16(SW, 0x80);
    st32(SW + 2, 0x100 + idx);
    st32(TIM, 0x100 + idx);
    st32(TIM + 8, 0x6465636c);
    st32(TIM + 16, 1);
    st32(BLK, 2);
    st32(BLK + 4, D);
    for (k = 0; k < 2; k++) {
        u32 bpp = k ? 32 : 16;
        ga_t v = VP + 44 * (u32)k;
        u32 rb = w * bpp / 8;
        st16(DSW + 20 * (u32)k, (u16)(0x80 + k));
        st32(DSW + 20 * (u32)k + 2, 0x100 + idx);
        st32(D + 20 * (u32)k, DSW + 20 * (u32)k);
        st32(D + 20 * (u32)k + 4, v);
        st16(v + 4, (u16)(rb > 0x7fff ? 0x7fff : rb));
        st16(v + 10, (u16)h);
        st16(v + 12, (u16)w);
        st32(v + 22, 72u << 16);
        st32(v + 26, 72u << 16);
        st16(v + 30, 16);
        st16(v + 32, (u16)bpp);
        st16(v + 34, 3);
        st16(v + 36, bpp == 16 ? 5 : 8);
    }
}

/* DMNewDisplayModeList(displayID, flags, reserved, count *, list *) */
void svc_dm_newlist(cpu_t *c) {
    CFArrayRef a = CGDisplayCopyAllDisplayModes(CGMainDisplayID(), NULL);
    CFIndex i, n = a ? CFArrayGetCount(a) : 0;
    u32 sz[96][3], ns = 0, j;
    ga_t l, cnt = ga_of(c->gpr[6]), out = ga_of(c->gpr[7]);
    /* the older list (CGDisplayAvailableModes, liboah's) first: it has 640x480 and 800x600, which the mode
       objects leave out on a VM's display, and games want those (Zoo Tycoon 2 quit after its Check Config) */
    {
        static CFArrayRef (*avail)(CGDirectDisplayID);
        static int once;
        CFArrayRef d;
        CFIndex m;
        if (!once) {
            once = 1;
            avail = (CFArrayRef (*)(CGDirectDisplayID))dlsym(RTLD_DEFAULT, "CGDisplayAvailableModes");
        }
        if (avail && !getenv("PPCX_DM_NEWMODES") && (d = avail(CGMainDisplayID())))
            for (m = 0; m < CFArrayGetCount(d) && ns < 88; m++) {
                CFDictionaryRef e = (CFDictionaryRef)CFArrayGetValueAtIndex(d, m);
                CFNumberRef nw, nh, nr;
                double w = 0, h = 0, r = 0;
                if (!e || CFGetTypeID(e) != CFDictionaryGetTypeID()) continue;
                nw = CFDictionaryGetValue(e, CFSTR("Width"));
                nh = CFDictionaryGetValue(e, CFSTR("Height"));
                nr = CFDictionaryGetValue(e, CFSTR("RefreshRate"));
                if (nw) CFNumberGetValue(nw, kCFNumberDoubleType, &w);
                if (nh) CFNumberGetValue(nh, kCFNumberDoubleType, &h);
                if (nr) CFNumberGetValue(nr, kCFNumberDoubleType, &r);
                if (w < 1 || h < 1) continue;
                for (j = 0; j < ns; j++)
                    if (sz[j][0] == (u32)w && sz[j][1] == (u32)h && sz[j][2] == (u32)(r + 0.5)) break;
                if (j == ns) {
                    sz[ns][0] = (u32)w;
                    sz[ns][1] = (u32)h;
                    sz[ns][2] = (u32)(r + 0.5);
                    ns++;
                }
            }
    }
    for (i = 0; i < n && ns < 88; i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(a, i);
        u32 w = (u32)CGDisplayModeGetWidth(m), h = (u32)CGDisplayModeGetHeight(m),
            hz = (u32)(CGDisplayModeGetRefreshRate(m) + 0.5);
        if (!w || !h) continue;
        for (j = 0; j < ns; j++)
            if (sz[j][0] == w && sz[j][1] == h && sz[j][2] == hz) break;
        if (j == ns) {
            sz[ns][0] = w;
            sz[ns][1] = h;
            sz[ns][2] = hz;
            ns++;
        }
    }
    /* Modern 4K/5K external displays (e.g. LG UltraFine 5K) omit classic 4:3 modes like 800x600 and 1024x768;
       games like Zoo Tycoon 2 require them in DMNewDisplayModeList and exit after Check Config without them. */
    {
        static const u32 std_modes[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 960}};
        unsigned k;
        for (k = 0; k < sizeof std_modes / sizeof std_modes[0] && ns < 96; k++) {
            for (j = 0; j < ns; j++)
                if (sz[j][0] == std_modes[k][0] && sz[j][1] == std_modes[k][1]) break;
            if (j == ns) {
                sz[ns][0] = std_modes[k][0];
                sz[ns][1] = std_modes[k][1];
                sz[ns][2] = 60;
                ns++;
            }
        }
    }
    if (a) CFRelease(a);
    if (!(l = mem_alloc(0, (8 + DMM * (ns ? ns : 1) + 0xfff) & ~0xfffu, MEM_ANYWHERE))) return;
    st32(l, DMLIST_MAGIC);
    st32(l + 4, ns);
    for (j = 0; j < ns; j++) dm_fill(l + 8 + DMM * j, j, sz[j][0], sz[j][1], sz[j][2]);
    if (cnt && mem_mapped(cnt, 4)) st32(cnt, ns);
    if (out && mem_mapped(out, 4)) st32(out, l);
    if (dm_log()) {
        fprintf(stderr, "[dm] DMNewDisplayModeList(%#llx) -> %u modes:", (u64)c->gpr[3], ns);
        for (j = 0; j < ns; j++) fprintf(stderr, " %ux%u@%u", sz[j][0], sz[j][1], sz[j][2]);
        fprintf(stderr, "\n");
    }
    hook_skip(0);
}

/* DMGetIndexedDisplayModeFromList(list, index, reserved, iterator, userData) */
void svc_dm_getindexed(cpu_t *c) {
    ga_t l = ga_of(c->gpr[3]), idx = ga_of(c->gpr[4]);
    u32 upp = c->gpr[6];
    ga_t ud = ga_of(c->gpr[7]);
    u32 err = 0;
    if (!l || !mem_mapped(l, 8) || ld32(l) != DMLIST_MAGIC) return;
    if (idx >= ld32(l + 4))
        err = (u32)-50;
    else if (upp) {
        ga_t a[3];
        a[0] = ud;
        a[1] = idx;
        a[2] = l + 8 + DMM * idx;
        guest_call(c, upp, 3, a);
    }
    hook_skip(err);
}

void svc_dm_dispose(cpu_t *c) {
    ga_t l = ga_of(c->gpr[3]);
    if (!l || !mem_mapped(l, 8) || ld32(l) != DMLIST_MAGIC) return;
    mem_free(l, (8 + DMM * (ld32(l + 4) ? ld32(l + 4) : 1) + 0xfff) & ~0xfffu);
    hook_skip(0);
}

static __thread ga_t t_dmid_out;

/* DMGetDisplayIDByGDevice(gdevice, DisplayIDType *, failToMain) */
void svc_dm_idbygd(cpu_t *c) {
    t_dmid_out = ga_of(c->gpr[4]);
}

void svc_dm_idbygd_ret(cpu_t *c, ga_t a0) {
    u32 id;
    (void)a0;
    if (!t_dmid_out || c->gpr[3] || !mem_mapped(t_dmid_out, 4)) {
        t_dmid_out = 0;
        return;
    }
    id = ld32(t_dmid_out);
    if (id && id < 0x10000) {
        st32(t_dmid_out, DMID_TAG + id);
        if (dm_log()) fprintf(stderr, "[dm] display %u handed out as %#x\n", id, DMID_TAG + id);
    }
    t_dmid_out = 0;
}

void svc_dm_untag(cpu_t *c) {
    if ((c->gpr[3] & 0xffff0000u) == DMID_TAG) c->gpr[3] &= 0xffffu;
}

/* coreservicesd: CarbonCore asks for the kernel's mount and unmount notifications (com.apple.system.kernel.mount and
   .unmount, whose callback FSNodeServer_MountsChangedCallback reads the mounted volumes again and tells the volume
   observers: NSWorkspace's did-mount and did-unmount, Adobe CS2's "insert Disk 2", SimCity 4's second disc) only while
   FileIDTreeServerInitCallbacks sets up the system (uid 0) universe, as coreservicesd runs as root on 10.6. Translated
   it runs as the user: nothing was registered and no program heard of a mount. After the first of those calls the two
   registrations are made as that code makes them (a CFMachPort source on the same run loop). PPCX_NO_MOUNTNOTIFY=1: as
   before. */
int svc_mntnotify_on(void) {
    return !getenv("PPCX_NO_MOUNTNOTIFY") && getuid() != 0;
}

/* Makes the two registrations (above). */
void svc_mntnotify_ret(cpu_t *c, ga_t a0) {
    static int done;
    static u32 freg, fcb;
    static const char *names[2] = {"com.apple.system.kernel.mount", "com.apple.system.kernel.unmount"};
    reg_t sv[8], rl, mode, mk;
    int i, n = 0;
    (void)a0;
    if (done) return;
    done = 1;
    if (!freg) freg = guest_sym("libSystem.B.dylib", "_notify_register_mach_port");
    if (!fcb) fcb = guest_sym("CarbonCore", "_FSNodeServer_MountsChangedCallback");
    if (!freg || !fcb) {
        fprintf(stderr, "ppcx: mount notifications: CarbonCore callback not found\n");
        return;
    }
    for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
    mk = guest_scratch_mark();
    rl = CF(CFRunLoopGetCurrent, 0, 0, 0, 0, 0);
    {
        u32 m = guest_sym("CoreFoundation", "_kCFRunLoopDefaultMode");
        mode = m ? ldp(m) : 0;
    }
    for (i = 0; i < 2 && rl && mode; i++) {
        u32 nm = guest_scratch(64), pp = guest_scratch(4), tp = guest_scratch(4), ctx = guest_scratch(5 * WSZ);
        ga_t a[4];
        u32 st;
        ga_t mp, src;
        if (!nm || !pp || !tp || !ctx) break;
        mem_copyout(nm, names[i], strlen(names[i]) + 1);
        a[0] = nm;
        a[1] = pp;
        a[2] = 0;
        a[3] = tp;
        if ((st = guest_call(c, freg, 4, a))) {
            fprintf(stderr, "ppcx: notify_register_mach_port(%s) -> %u\n", names[i], st);
            continue;
        }
        /* (allocator, port, callout, context, shouldFreeInfo) */
        {
            static u32 fmp;
            ga_t b[5] = {0, ld32(pp), fcb, ctx, 0};
            if (!fmp) fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
            if (!fmp || !(mp = guest_call(c, fmp, 5, b))) continue;
        }
        if ((src = CF(CFMachPortCreateRunLoopSource, 3, 0, mp, 0, 0))) {
            CF(CFRunLoopAddSource, 3, rl, src, mode, 0);
            n++;
        }
    }
    guest_scratch_release(mk);
    if (g_trace || getenv("PPCX_MNTLOG"))
        fprintf(stderr, "[mnt] %d mount notification source(s) on run loop %08llx\n", n, (u64)rl);
    /* The volumes are read once now, as 10.6's coreservicesd did at login (FSNodeServer_SyncAllUniverses). Started
       on demand by its first client, the agent read them only when that client added its volume observer: the
       observer was told of every mounted volume as just mounted (NSWorkspace's did-mount for "/" and each disk),
       and the next mount was recorded without an event for anyone (no did-mount, will-unmount or did-unmount
       in the first program to watch). PPCX_NO_CSDINITSYNC=1: as before. */
    if (!getenv("PPCX_NO_CSDINITSYNC")) {
        static u32 fsync;
        ga_t a[4] = {0, 0, 0, 0};
        if (!fsync) fsync = guest_sym("CarbonCore", "_FSNodeServer_SyncAllUniverses");
        if (fsync) {
            guest_call(c, fsync, 4, a);
            if (g_trace || getenv("PPCX_MNTLOG")) fprintf(stderr, "[mnt] volumes read at start\n");
        }
    }
    for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
}

/* SCSessionUniverseByUIDAcquire(uid) for a connecting client (SCSessionUniverseInitConnection): a client running
   as root (Adobe CS2's installer after AuthorizationExecuteWithPrivileges, "sudo" tools) got the system universe
   (uid 0), whose volume observers this per-user coreservicesd never tells of a mount: CS2's installer waited at
   "Insert Disk 2". Such a client gets the user's universe, as a client of 10.6's root coreservicesd shared
   the system one with everything. PPCX_NO_ROOTUNIVERSE=1: as before. */
void svc_rootuniv_fix(cpu_t *c) {
    static u32 ic;
    if (c->gpr[3] != 0 || getuid() == 0 || getenv("PPCX_NO_ROOTUNIVERSE")) return;
    if (!ic) ic = guest_sym("CarbonCore", "__scserver_SCSessionUniverseInitConnection_rpc");
    if (ic && c->lr == ic + 0x150) {
        c->gpr[3] = (u32)getuid();
        if (g_trace || getenv("PPCX_MNTLOG"))
            fprintf(stderr, "[mnt] a root client: the universe of uid %u\n", (unsigned)getuid());
    }
}

/* FileIDTree_FindVolumeRecordFromDeviceID(universe, device, ...) called from FSNode_VolumeUnmounted: the volume
   record keeps its device little-endian (+0x90, the x86 server's layout; every other caller reads it with lwbrx),
   but FSNode_VolumeUnmounted passes the field as loaded. On x86 the two agree; here the lookup found nothing
   (nsvErr), an unmounted volume stayed in coreservicesd's list, no program was told of it, and the next disc on
   the same device (CS2's Disk 2 after Disk 1, both disk12s2) was taken for the old one. The device is swapped back
   for that caller. */
void svc_volunmount_dev_fix(cpu_t *c) {
    static u32 vu;
    if (!vu) vu = guest_sym("CarbonCore", "_FSNode_VolumeUnmounted");
    if (vu && c->lr == vu + 0x78) {
        u32 d = c->gpr[4];
        c->gpr[4] = (d >> 24) | ((d >> 8) & 0xff00u) | ((d << 8) & 0xff0000u) | (d << 24);
        if (g_trace || getenv("PPCX_MNTLOG"))
            fprintf(stderr, "[mnt] FSNode_VolumeUnmounted: device %08x -> %08llx\n", d, (u64)c->gpr[4]);
    }
}

/* FSNodeServer_MountsChangedCallback, returning: coreservicesd has read the mounted volumes again and queued the
   changes for each volume observer, which it sends from that observer's DiskArbitration idle callback (a DA
   session per observer, FileIDTreeServerInternal_AddVolumeObserver). This Mac's DA is not asked, so the idle
   callbacks ran once, when the sessions were scheduled: only the volumes known by then were ever reported.
   They run again here, after each change. */
void svc_mntchg_ret(cpu_t *c, ga_t a0) {
    reg_t sv[8], cbs[16], ctxs[16];
    int i, k, n = 0;
    (void)a0;
    pthread_mutex_lock(&g_da_mx);
    for (k = 0; k < 16; k++)
        if (g_da_idle[k].cb && g_da_idle[k].done) {
            cbs[n] = g_da_idle[k].cb;
            ctxs[n] = g_da_idle[k].ctx;
            n++;
        }
    pthread_mutex_unlock(&g_da_mx);
    for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
    for (k = 0; k < n; k++) {
        ga_t a[1] = {ga_of(ctxs[k])};
        guest_call(c, cbs[k], 1, a);
    }
    if (g_trace || getenv("PPCX_MNTLOG")) fprintf(stderr, "[mnt] volumes changed: %d idle callback(s) run again\n", n);
    for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
}

/* FSMakePath(vRefNum, dirID, name, maxLen, out) - FSRefMakePath's - for an item directly in the startup disk's root
   (dirID 2 with a name): its shortcut for "the root itself" (mount point "/" and dirID 2) ignored the name, and
   FSRefMakePath of /System, /Applications, /Users, /Library ... said "/" (FSFindFolder for the Applications folder
   then named the disk). On 10.6 those FSRefs carried their own node ID (FSRef flag 0x8000) and never came here
   with a name; on APFS (64-bit object IDs) they carry their parent and name. The name is put back.
   tests/ppc/ffq. PPCX_NO_ROOTNAMEPATH=1: as before. */
int svc_fsmakepath_on(void) {
    return !getenv("PPCX_NO_ROOTNAMEPATH");
}

static __thread struct {
    ga_t a0;
    u32 dir;
    ga_t name, len, out;
} t_fmp[8];

static __thread int t_fmp_n;

void svc_fsmakepath_fix(cpu_t *c) {
    if (t_fmp_n < 8) {
        t_fmp[t_fmp_n].a0 = ga_of(c->gpr[3]);
        t_fmp[t_fmp_n].dir = c->gpr[4];
        t_fmp[t_fmp_n].name = ga_of(c->gpr[5]);
        t_fmp[t_fmp_n].len = ga_of(c->gpr[6]);
        t_fmp[t_fmp_n].out = ga_of(c->gpr[7]);
    }
    t_fmp_n++;
}

void svc_fsmakepath_ret(cpu_t *c, ga_t a0) {
    ga_t name, len, out;
    char nm[1024];
    if (t_fmp_n <= 0) return;
    t_fmp_n--;
    if (t_fmp_n >= 8 || t_fmp[t_fmp_n].a0 != a0 || c->gpr[3] != 0 || t_fmp[t_fmp_n].dir != 2) return;
    name = t_fmp[t_fmp_n].name;
    len = t_fmp[t_fmp_n].len;
    out = t_fmp[t_fmp_n].out;
    if (!name || !out || len < 4 || !mem_mapped(name, 1) || !ld8(name) || !mem_mapped(out, len)) return;
    if (ld8(out) != '/' || ld8(out + 1) != 0) return;
    mem_copyin(nm, name, sizeof nm - 1);
    nm[sizeof nm - 1] = 0;
    if (!memchr(nm, 0, sizeof nm) || strchr(nm, '/') || strlen(nm) + 2 > len) return;
    st8(out, '/');
    mem_copyout(out + 1, nm, strlen(nm) + 1);
}

/* FSPathMakeRef(path, ref, isDir) / FSPathMakeRefWithOptions(path, options, ref, isDir): a volume mounted while
   the File Manager agent (the translated coreservicesd) runs is not known to it yet when the first program asks:
   that call said ioErr (-36), and every later one found the volume (tests/ppc/eject `ref /Volumes/X`, 3 of 3).
   A failed call for a path this Mac has is made once more. PPCX_NO_FSREFRETRY=1: as before. */
int svc_fsref_retry_on(void) {
    return !getenv("PPCX_NO_FSREFRETRY");
}

static __thread struct {
    ga_t a0, r[4];
    int opt;
} t_fsr[8];

static __thread int t_fsr_n;

static void fsr_push(cpu_t *c, int opt) {
    if (t_fsr_n < 8) {
        int i;
        t_fsr[t_fsr_n].a0 = ga_of(c->gpr[3]);
        t_fsr[t_fsr_n].opt = opt;
        for (i = 0; i < 4; i++) t_fsr[t_fsr_n].r[i] = ga_of(c->gpr[3 + i]);
    }
    t_fsr_n++;
}

void svc_fsref_fix(cpu_t *c) {
    fsr_push(c, 0);
}

void svc_fsrefopt_fix(cpu_t *c) {
    fsr_push(c, 1);
}

/* Safari lies on a volume of its own (/System/Volumes/Preboot/Cryptexes/App/System/Applications/Safari.app, with a link
   to it in /Applications). 10.6's File Manager knows no such volume and refuses every FSRef on it, so a program that
   asked for the default browser got nothing: Illustrator CS2's PNG export ended with "The file was not found". The link
   in /Applications stands for the app then. tests/ppc/lsbrowser. */
static void fsref_system_app(cpu_t *c, const char *hp, u32 mkopt, ga_t ref, ga_t isdir) {
    static const char dir[] = "/System/Volumes/Preboot/Cryptexes/App/System/Applications/";
    char rp[PATH_MAX], lp[PATH_MAX];
    struct stat st;
    u32 m, gp;
    if (!realpath(hp, rp) || strncmp(rp, dir, sizeof dir - 1) || strchr(rp + sizeof dir - 1, '/')) return;
    snprintf(lp, sizeof lp, "/Applications/%s", rp + sizeof dir - 1);
    if (lstat(lp, &st) || !S_ISLNK(st.st_mode)) return;
    m = guest_scratch_mark();
    if ((gp = guest_scratch((u32)strlen(lp) + 1))) {
        ga_t a[4] = {gp, 1 /* kFSPathMakeRefDoNotFollowLeafSymlink */, ref, 0};
        mem_copyout(gp, lp, (u32)strlen(lp) + 1);
        c->gpr[3] = guest_call(c, mkopt, 4, a);
        if (!c->gpr[3] && isdir && mem_mapped(isdir, 1)) st8(isdir, 1);
    }
    guest_scratch_release(m);
}

/* After FSPathMakeRef gave ioErr for a file that this Mac does find: asked again. */
void svc_fsref_ret(cpu_t *c, ga_t a0) {
    static u32 f0, f1;
    static __thread int busy;
    ga_t r[4] = {0};
    int opt = -1, i;
    char gp[PATH_MAX], hp[PATH_MAX];
    struct stat st;
    if (t_fsr_n > 0) {
        t_fsr_n--;
        if (t_fsr_n < 8 && t_fsr[t_fsr_n].a0 == a0) {
            opt = t_fsr[t_fsr_n].opt;
            for (i = 0; i < 4; i++) r[i] = t_fsr[t_fsr_n].r[i];
        }
    }
    if (opt < 0 || busy || (int)c->gpr[3] != -36 || !r[0] || !mem_mapped(r[0], 1)) return;
    mem_copyin(gp, r[0], sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    if (!memchr(gp, 0, sizeof gp) || stat(sys_path(gp, hp, sizeof hp), &st)) return;
    if (!f0) {
        f0 = guest_sym("CarbonCore", "_FSPathMakeRef");
        f1 = guest_sym("CarbonCore", "_FSPathMakeRefWithOptions");
    }
    busy = 1;
    {
        ga_t res, sv3 = ga_of(c->gpr[3]);
        if (opt) {
            ga_t a[4] = {r[0], r[1], r[2], r[3]};
            res = f1 ? guest_call(c, f1, 4, a) : sv3;
        } else {
            ga_t a[3] = {r[0], r[1], r[2]};
            res = f0 ? guest_call(c, f0, 3, a) : sv3;
        }
        TR(1, "[fs] %s: ioErr, again -> %d\n", gp, (int)res);
        if (getenv("PPCX_FSREFLOG")) fprintf(stderr, "[fs] FSPathMakeRef %s: ioErr, made again -> %d\n", gp, (int)res);
        c->gpr[3] = res;
    }
    if (!opt && c->gpr[3] && f1 && r[1]) fsref_system_app(c, hp, f1, r[1], r[2]);
    busy = 0;
}

/* IntlFCOpenComponentData (CarbonCore's international data: script bundles, keyboard layouts) holds a plain
   mutex while it rebuilds a missing cache. The rebuild (CacheFMMapData) looks for components; the
   Component Manager, started lazily then, asks Gestalt, whose Script Manager selector calls
   IntlFCOpenComponentData again: the thread waited for its own mutex. A program whose first international
   call was TISCreateInputSourceList(..., true) hung there (tests/ppc/uck on a Mac whose big-endian
   /System/Library/Caches/com.apple.IntlDataCache.kbdx no root PowerPC process had made yet: a clean install).
   Snow Leopard had its Script Manager started before. At the first call the Script Manager is started here,
   outside that mutex (GetScriptManagerVariable(smSysScript)); its own calls come back here and pass.
   PPCX_NO_INTLPRIME=1: not. */
/* (not in coreservicesd: the Script Manager asks the font server, which asks coreservicesd: 10.5's waited for itself)
 */
int svc_intlfc_on(void) {
    return !getenv("PPCX_NO_INTLPRIME") && !(getenv("OAH_AGENT") && svc_is_agent("coreservicesd"));
}

void svc_intlfc_fix(cpu_t *c) {
    static int done;
    static u32 gsv;
    if (done) return;
    done = 1;
    if (!gsv) gsv = guest_sym("CarbonCore", "_GetScriptManagerVariable");
    if (gsv) {
        ga_t a[1] = {18};
        guest_call(c, gsv, 1, a);
        TR(1, "[intl] Script Manager started before IntlFCOpenComponentData\n");
    }
}

/* ---- recent documents kept between launches ----
   The guest's Launch Services runs in the process (guest.c sc_fix_create), and its shared file lists live only
   there: File > Open Recent (NSDocumentController, through kLSSharedFileListRecentDocumentItems) listed the
   documents of the current run and was empty after a relaunch (Keynote's theme chooser too). 10.6 kept them in <app
   id>.LSSharedFileList.plist. Here the app's recent documents are kept in ~/Library/Application Support/Behistun/Recent
   Documents/<app id>.plist (paths, newest first, at most 10): recorded at each insertion into the app's or the global
   recent-documents list, put back into each the first time the process makes one, emptied by Clear Menu
   (RemoveAllItems). PPCX_NO_RECENTS=1: as before. */

int svc_recents_on(void) {
    return !getenv("PPCX_NO_RECENTS");
}

static ga_t g_sfl_lists[16];
static int g_sfl_nlists, g_sfl_loaded;
static pthread_mutex_t g_sfl_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread ga_t t_sfl_a[3];
static __thread int t_sfl_pop;

static int sfl_is_recent_locked(ga_t l) {
    int i;
    for (i = 0; i < g_sfl_nlists; i++)
        if (g_sfl_lists[i] == l) return 1;
    return 0;
}

static int sfl_is_recent(ga_t l) {
    int r;
    pthread_mutex_lock(&g_sfl_mu);
    r = sfl_is_recent_locked(l);
    pthread_mutex_unlock(&g_sfl_mu);
    return r;
}

static int sfl_file(cpu_t *c, char *out, size_t n, int mk) {
    ga_t mb = CF(CFBundleGetMainBundle, 0, 0, 0, 0, 0), gid = mb ? CF(CFBundleGetIdentifier, 1, mb, 0, 0, 0) : 0;
    CFStringRef id;
    char ib[256];
    const char *h = getenv("HOME");
    if (!gid || !h || !(id = guest_cfstring_native(c, gid))) return 0;
    if (!CFStringGetCString(id, ib, sizeof ib, kCFStringEncodingUTF8) || strchr(ib, '/')) {
        CFRelease(id);
        return 0;
    }
    CFRelease(id);
    if (mk) {
        char d[1200];
        snprintf(d, sizeof d, "%s/Library/Application Support/Behistun", h);
        mkdir(d, 0755);
        strlcat(d, "/Recent Documents", sizeof d);
        mkdir(d, 0755);
    }
    snprintf(out, n, "%s/Library/Application Support/Behistun/Recent Documents/%s.plist", h, ib);
    return 1;
}

static CFMutableArrayRef sfl_load(const char *f) {
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    FILE *fp = fopen(f, "rb");
    CFIndex i;
    if (fp) {
        char *b = malloc(1 << 20);
        size_t n = b ? fread(b, 1, 1 << 20, fp) : 0;
        CFDataRef d;
        CFPropertyListRef p = NULL;
        fclose(fp);
        if (n && (d = CFDataCreate(NULL, (const UInt8 *)b, (CFIndex)n))) {
            p = CFPropertyListCreateWithData(NULL, d, 0, NULL, NULL);
            CFRelease(d);
        }
        free(b);
        if (p && CFGetTypeID(p) == CFArrayGetTypeID())
            for (i = 0; i < CFArrayGetCount(p); i++) {
                CFTypeRef v = CFArrayGetValueAtIndex(p, i);
                if (CFGetTypeID(v) == CFStringGetTypeID()) CFArrayAppendValue(a, v);
            }
        if (p) CFRelease(p);
    }
    return a;
}

static void sfl_save(const char *f, CFArrayRef a) {
    CFDataRef d = CFPropertyListCreateData(NULL, a, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    char tmp[1300];
    FILE *fp;
    if (!d) return;
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", f, (int)getpid());
    if ((fp = fopen(tmp, "wb"))) {
        fwrite(CFDataGetBytePtr(d), 1, (size_t)CFDataGetLength(d), fp);
        fclose(fp);
        rename(tmp, f);
    }
    CFRelease(d);
}

static ga_t sfl_const(const char *sym) {
    u32 a = guest_sym("LaunchServices", sym);
    return a && mem_mapped(a, WSZ) ? ldp(a) : 0;
}

void svc_sfl_create_fix(cpu_t *c) {
    t_sfl_a[0] = ga_of(c->gpr[4]);
}

void svc_sfl_create_ret(cpu_t *c, ga_t a0) { /* LSSharedFileListCreate(alloc, listType, options) */
    static u32 f_ins;
    ga_t l = ga_of(c->gpr[3]), type = t_sfl_a[0];
    char f[1300];
    CFMutableArrayRef a;
    CFIndex i;
    int load;
    (void)a0;
    /* (AppKit reads the app's own list, ApplicationRecentDocuments,
       and adds to both it and the global RecentDocumentItems) */
    int which;
    if (!l || !type) return;
    if (type == sfl_const("_kLSSharedFileListApplicationRecentDocuments"))
        which = 1;
    else if (type == sfl_const("_kLSSharedFileListRecentDocumentItems"))
        which = 2;
    else
        return;
    pthread_mutex_lock(&g_sfl_mu);
    if (!sfl_is_recent_locked(l)) {
        if (g_sfl_nlists < 16)
            g_sfl_lists[g_sfl_nlists++] = l;
        else {
            memmove(g_sfl_lists, g_sfl_lists + 1, 15 * sizeof *g_sfl_lists);
            g_sfl_lists[15] = l;
        }
    }
    load = !(g_sfl_loaded & which);
    g_sfl_loaded |= which;
    pthread_mutex_unlock(&g_sfl_mu);
    if (!load || !sfl_file(c, f, sizeof f, 0)) return;
    if (!f_ins) f_ins = guest_sym("LaunchServices", "_LSSharedFileListInsertItemURL");
    a = sfl_load(f);
    t_sfl_pop = 1;
    /* (oldest first, each before the first: newest on top) */
    for (i = CFArrayGetCount(a) - 1; f_ins && i >= 0; i--) {
        char gp[PATH_MAX], hp[PATH_MAX];
        struct stat st;
        u32 m, b;
        ga_t u, it;
        if (!CFStringGetCString(CFArrayGetValueAtIndex(a, i), gp, sizeof gp, kCFStringEncodingUTF8)) continue;
        sys_path(gp, hp, sizeof hp);
        if (stat(hp, &st)) continue; /* (gone since: left out) */
        m = guest_scratch_mark();
        b = guest_scratch((u32)strlen(gp) + 1);
        if (b) {
            mem_copyout(b, gp, (u32)strlen(gp) + 1);
            if ((u = CF(
                     CFURLCreateFromFileSystemRepresentation, 4, 0, b, (u32)strlen(gp), S_ISDIR(st.st_mode) ? 1 : 0))) {
                ga_t args[7] = {l, sfl_const("_kLSSharedFileListItemBeforeFirst"), 0, 0, u, 0, 0};
                if ((it = guest_call(c, f_ins, 7, args))) guest_cf_release(c, it);
                guest_cf_release(c, u);
            }
        }
        guest_scratch_release(m);
    }
    t_sfl_pop = 0;
    if (getenv("PPCX_LSTRACE"))
        fprintf(stderr, "[ls] recent documents: %ld put back from %s\n", (long)CFArrayGetCount(a), f);
    CFRelease(a);
    c->gpr[3] = l;
}

void svc_sfl_insert_fix(cpu_t *c) {
    t_sfl_a[1] = ga_of(c->gpr[3]);
    t_sfl_a[2] = ga_of(c->gpr[7]);
}

/* LSSharedFileListInsertItemURL(list, after, name, icon, url, props, clear) */
void svc_sfl_insert_ret(cpu_t *c, ga_t a0) {
    ga_t l = t_sfl_a[1], u = t_sfl_a[2], r = ga_of(c->gpr[3]);
    u32 m, b;
    char f[1300], gp[PATH_MAX];
    CFMutableArrayRef a;
    CFStringRef s;
    CFIndex i;
    (void)a0;
    if (t_sfl_pop || !r || !u || !sfl_is_recent(l) || !sfl_file(c, f, sizeof f, 1)) return;
    m = guest_scratch_mark();
    b = guest_scratch(PATH_MAX);
    if (!b || !(CF(CFURLGetFileSystemRepresentation, 4, u, 1, b, PATH_MAX - 1) & 0xff)) {
        guest_scratch_release(m);
        return;
    }
    mem_copyin(gp, b, sizeof gp - 1);
    gp[sizeof gp - 1] = 0;
    guest_scratch_release(m);
    if (!(s = CFStringCreateWithCString(NULL, gp, kCFStringEncodingUTF8))) return;
    a = sfl_load(f);
    for (i = CFArrayGetCount(a) - 1; i >= 0; i--)
        if (CFEqual(CFArrayGetValueAtIndex(a, i), s)) CFArrayRemoveValueAtIndex(a, i);
    CFArrayInsertValueAtIndex(a, 0, s);
    CFRelease(s);
    while (CFArrayGetCount(a) > 10) CFArrayRemoveValueAtIndex(a, CFArrayGetCount(a) - 1);
    sfl_save(f, a);
    CFRelease(a);
    c->gpr[3] = r;
}

void svc_sfl_removeall_fix(cpu_t *c) { /* LSSharedFileListRemoveAllItems(list): Clear Menu */
    char f[1300];
    ga_t r3 = ga_of(c->gpr[3]);
    if (sfl_is_recent(r3) && sfl_file(c, f, sizeof f, 0)) {
        CFArrayRef a = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        sfl_save(f, a);
        CFRelease(a);
    }
    c->gpr[3] = r3;
}

/* ---- power assertions and display info ----
   IOPMAssertionCreate / IOPMAssertionCreateWithName: 10.6's IOKit asks powerd in a protocol it no longer
   answers (kIOReturnInternalError): a player, a game or a slide show asking that the display not sleep was
   refused, and the screen slept under it. They are made on this Mac (the type names are still understood) and
   released by IOPMAssertionRelease. PPCX_NO_PMASSERT=1: as before.
   IODisplayCreateInfoDictionary: CGDisplayIOServicePort has no display service here (none on this Mac's
   graphics either), and the 10.6 call gave NULL for it - code reading the display's name from the dictionary
   (games' resolution menus) used it without a check. For service 0 a dictionary in the usual shape is made
   from the main display: DisplayProductName {en_US: name}, vendor / product / serial numbers, image size in mm.
   PPCX_NO_DISPINFO=1: NULL, as before. tests/ppc/iokq. */

int svc_pmassert_on(void) {
    return !getenv("PPCX_NO_PMASSERT");
}

int svc_dispinfo_on(void) {
    return !getenv("PPCX_NO_DISPINFO");
}

static void pm_create(cpu_t *c, ga_t gtype, u32 level, ga_t gname, ga_t outid) {
    CFStringRef t = gtype ? guest_cfstring_native(c, gtype) : NULL, n = gname ? guest_cfstring_native(c, gname) : NULL;
    IOPMAssertionID id = 0;
    IOReturn r;
    /* (no type: the guest's own answer) */
    if (!t) {
        if (n) CFRelease(n);
        return;
    }
    r = IOPMAssertionCreateWithName(t, (IOPMAssertionLevel)level, n ? n : CFSTR("PowerPC application (Behistun)"), &id);
    TR(1, "[pm] assertion -> %#x id %u\n", r, id);
    if (!r && outid && mem_mapped(outid, 4)) st32(outid, id);
    CFRelease(t);
    if (n) CFRelease(n);
    hook_skip((u32)r);
}

void svc_pm_create_fix(cpu_t *c) {
    pm_create(c, ga_of(c->gpr[3]), c->gpr[4], 0, ga_of(c->gpr[5]));
}

void svc_pm_createname_fix(cpu_t *c) {
    pm_create(c, ga_of(c->gpr[3]), c->gpr[4], ga_of(c->gpr[5]), ga_of(c->gpr[6]));
}

void svc_pm_release_fix(cpu_t *c) {
    IOReturn r = IOPMAssertionRelease((IOPMAssertionID)c->gpr[3]);
    TR(1, "[pm] release %llu -> %#x\n", (u64)c->gpr[3], r);
    hook_skip((u32)r);
}

/* IODisplayCreateInfoDictionary where no display service exists: name, size and numbers of the main display. */
void svc_dispinfo_fix(cpu_t *c) {
    CGDirectDisplayID d = CGMainDisplayID();
    CFMutableDictionaryRef info, names;
    CGSize mm;
    ga_t g;
    int v;
    if (c->gpr[3]) return; /* (a real service: as it is) */
    info = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    names = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(names, CFSTR("en_US"), CGDisplayIsBuiltin(d) ? CFSTR("Color LCD") : CFSTR("Display"));
    CFDictionarySetValue(info, CFSTR("DisplayProductName"), names);
    CFRelease(names);
#define NUM(k, x)                                        \
    do {                                                 \
        CFNumberRef n_;                                  \
        v = (int)(x);                                    \
        n_ = CFNumberCreate(NULL, kCFNumberIntType, &v); \
        CFDictionarySetValue(info, CFSTR(k), n_);        \
        CFRelease(n_);                                   \
    } while (0)
    NUM("DisplayVendorID", CGDisplayVendorNumber(d));
    NUM("DisplayProductID", CGDisplayModelNumber(d));
    NUM("DisplaySerialNumber", CGDisplaySerialNumber(d));
    mm = CGDisplayScreenSize(d);
    NUM("DisplayHorizontalImageSize", mm.width);
    NUM("DisplayVerticalImageSize", mm.height);
#undef NUM
    g = guest_cf_from_native(c, info);
    CFRelease(info);
    TR(1, "[display] IODisplayCreateInfoDictionary(0) -> %08llx (made)\n", (u64)g);
    hook_skip(g);
}

/* UpdateSystemActivity (screen savers, players and slide shows nudge it to keep the display awake): 10.6's
   CarbonCore answers paramErr (-50) here. A user-activity declaration on this Mac; 0. PPCX_NO_USERACT=1: off. */
int svc_useract_on(void) {
    return !getenv("PPCX_NO_USERACT");
}

void svc_useract_fix(cpu_t *c) {
    static IOPMAssertionID id;
    IOReturn r = IOPMAssertionDeclareUserActivity(CFSTR("PowerPC application (Behistun)"), kIOPMUserActiveLocal, &id);
    TR(1, "[pm] UpdateSystemActivity(%llu) -> %#x\n", (u64)c->gpr[3], r);
    hook_skip(0);
}

/* LSFindApplicationForInfo(creator, bundleID, name, FSRef *outApp, CFURLRef *outURL): the guest's Launch Services
   knows no application, so it said kLSApplicationNotFoundErr for every app. AppleScript finds a "tell application"
   target this way: tell application "Finder" stopped at an invisible "Where is Finder?" panel (StandardAdditions'
   choose application) and the script hung. This Mac's Launch Services answers when the guest's cannot (an app
   inside Behistun's root, 10.6's own, is not taken). PPCX_NO_LSFIND=1: as before. tests/ppc/aeq. */
int svc_lsfind_on(void) {
    return !getenv("PPCX_NO_LSFIND");
}

static __thread ga_t t_lsfind_args[5];

/* This Mac's Launch Services leaves out apps it cannot run - every PowerPC-only one: LSFindApplicationForInfo,
   LSCopyApplicationURLsForBundleIdentifier and NSWorkspace all said none for com.apple.iWeb, so iWork's Share > Send
   to iWeb stayed disabled (+[SFAppiWebUtils systemHasiWebVersion:] -> -[NSWorkspace
   absolutePathForAppBundleWithIdentifier:]
   -> LSFindApplicationForInfo). By bundle ID, Spotlight then the usual folders find it (a Behistun wrapper, ppcx's
   cache and the root left out; a local volume before /Volumes). PPCX_NO_PPCAPPFIND=1: not looked for. */
static int ppc_app_ok(const char *p, const char *root) {
    char wp[PATH_MAX];
    const char *h = getenv("HOME");
    if (!strncmp(p, root, strlen(root))) return 0;
    if (h) {
        snprintf(wp, sizeof wp, "%s/Library/Caches/ppcx/", h);
        if (!strncmp(p, wp, strlen(wp))) return 0;
    }
    return access(p, R_OK) == 0;
}

static int ppc_app_bid_is(const char *app, CFStringRef bid) {
    char ip[PATH_MAX];
    CFURLRef u;
    CFDataRef d = NULL;
    CFPropertyListRef pl = NULL;
    int ok = 0;
    SInt32 err;
    snprintf(ip, sizeof ip, "%s/Contents/Info.plist", app);
    u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)ip, (CFIndex)strlen(ip), false);
    if (u && CFURLCreateDataAndPropertiesFromResource(NULL, u, &d, NULL, NULL, &err) && d) {
        pl = CFPropertyListCreateWithData(NULL, d, 0, NULL, NULL);
        if (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
            CFTypeRef v = CFDictionaryGetValue((CFDictionaryRef)pl, CFSTR("CFBundleIdentifier"));
            ok = v && CFGetTypeID(v) == CFStringGetTypeID() &&
                 CFStringCompare((CFStringRef)v, bid, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        }
    }
    if (pl) CFRelease(pl);
    if (d) CFRelease(d);
    if (u) CFRelease(u);
    return ok;
}

/* Looks for a PowerPC app with bundle identifier bid, with Spotlight and in the usual folders; its path in out. 0:
   none. */
static int ppc_app_find(CFStringRef bid, const char *root, char *out, size_t n) {
    int best = 0;
    char cand[PATH_MAX];
    if (!bid || getenv("PPCX_NO_PPCAPPFIND")) return 0;
    {
        CFStringRef qs = CFStringCreateWithFormat(NULL, NULL,
            CFSTR("kMDItemCFBundleIdentifier == \"%@\"c && kMDItemContentTypeTree == \"com.apple.application-bundle\""),
            bid);
        MDQueryRef q = qs ? MDQueryCreate(NULL, qs, NULL, NULL) : NULL;
        CFIndex i, k;
        if (q && MDQueryExecute(q, kMDQuerySynchronous)) {
            for (i = 0, k = MDQueryGetResultCount(q); i < k; i++) {
                MDItemRef it = (MDItemRef)MDQueryGetResultAtIndex(q, i);
                CFStringRef pth = it ? MDItemCopyAttribute(it, kMDItemPath) : NULL;
                int rank;
                if (pth && CFStringGetFileSystemRepresentation(pth, cand, sizeof cand) && ppc_app_ok(cand, root)) {
                    rank = strncmp(cand, "/Volumes/", 9) ? (strncmp(cand, "/Applications/", 14) ? 2 : 3) : 1;
                    if (rank > best) {
                        best = rank;
                        snprintf(out, n, "%s", cand);
                    }
                }
                if (pth) CFRelease(pth);
            }
        }
        if (q) CFRelease(q);
        if (qs) CFRelease(qs);
    }
    if (!best) { /* (Spotlight off or not indexed yet) */
        const char *h = getenv("HOME");
        char dirs[3][PATH_MAX];
        int d;
        snprintf(dirs[0], PATH_MAX, "/Applications");
        snprintf(dirs[1], PATH_MAX, "%s/Applications", h ? h : "/nonexistent");
        snprintf(dirs[2], PATH_MAX, "/Applications/Utilities");
        for (d = 0; d < 3 && !best; d++) {
            DIR *dp = opendir(dirs[d]);
            struct dirent *e;
            while (dp && !best && (e = readdir(dp))) {
                size_t l = strlen(e->d_name);
                if (e->d_name[0] == '.') continue;
                snprintf(cand, sizeof cand, "%s/%s", dirs[d], e->d_name);
                if (l > 4 && !strcmp(e->d_name + l - 4, ".app")) {
                    if (ppc_app_ok(cand, root) && ppc_app_bid_is(cand, bid)) {
                        best = 1;
                        snprintf(out, n, "%s", cand);
                    }
                } else { /* one folder down (iWork '09/Pages.app) */
                    DIR *d2 = opendir(cand);
                    struct dirent *e2;
                    char c2[PATH_MAX];
                    while (d2 && !best && (e2 = readdir(d2))) {
                        size_t l2 = strlen(e2->d_name);
                        if (l2 > 4 && !strcmp(e2->d_name + l2 - 4, ".app")) {
                            snprintf(c2, sizeof c2, "%s/%s", cand, e2->d_name);
                            if (ppc_app_ok(c2, root) && ppc_app_bid_is(c2, bid)) {
                                best = 1;
                                snprintf(out, n, "%s", c2);
                            }
                        }
                    }
                    if (d2) closedir(d2);
                }
            }
            if (dp) closedir(dp);
        }
    }
    return best != 0;
}

void svc_lsfind_fix(cpu_t *c) {
    int i;
    for (i = 0; i < 5; i++) t_lsfind_args[i] = ga_of(c->gpr[3 + i]);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* After LSFindApplicationForInfo found nothing: looked for among this Mac's apps and the PowerPC ones. */
void svc_lsfind_ret(cpu_t *c, ga_t a0) {
    static u32 mkref;
    CFStringRef bid = NULL, name = NULL;
    CFURLRef app = NULL;
    OSStatus e;
    char hp[PATH_MAX];
    const char *root = getenv("PPCX_ROOT") ? getenv("PPCX_ROOT") : "/Library/Behistun";
    ga_t outref = t_lsfind_args[3], outurl = t_lsfind_args[4];
    (void)a0;
    if ((int)c->gpr[3] != -10814) return;
    if (t_lsfind_args[1]) bid = guest_cfstring_native(c, t_lsfind_args[1]);
    if (t_lsfind_args[2]) name = guest_cfstring_native(c, t_lsfind_args[2]);
    /* (iChat, gone: Messages, its successor - events for iChat go there too, aen.c) */
    if (!getenv("PPCX_NO_ICHATMAP") &&
        (t_lsfind_args[0] == 'fez!' ||
            (bid && CFStringCompare(bid, CFSTR("com.apple.iChat"), kCFCompareCaseInsensitive) == kCFCompareEqualTo) ||
            (name && (CFStringCompare(name, CFSTR("iChat"), kCFCompareCaseInsensitive) == kCFCompareEqualTo ||
                         CFStringCompare(name, CFSTR("iChat.app"), kCFCompareCaseInsensitive) == kCFCompareEqualTo)))) {
        if (bid) CFRelease(bid);
        if (name) CFRelease(name);
        bid = CFStringCreateCopy(NULL, CFSTR("com.apple.MobileSMS"));
        name = NULL;
        t_lsfind_args[0] = kLSUnknownCreator;
    }
    /* (iTunes, gone: Music, which kept its scripting - add, playlists, tracks; iWork's Send To > iTunes was disabled.
       Its events go there too, aen.c. PPCX_NO_ITUNESMAP=1: not.) */
    if (!getenv("PPCX_NO_ITUNESMAP") &&
        (t_lsfind_args[0] == 'hook' ||
            (bid && CFStringCompare(bid, CFSTR("com.apple.iTunes"), kCFCompareCaseInsensitive) == kCFCompareEqualTo) ||
            (name &&
                (CFStringCompare(name, CFSTR("iTunes"), kCFCompareCaseInsensitive) == kCFCompareEqualTo ||
                    CFStringCompare(name, CFSTR("iTunes.app"), kCFCompareCaseInsensitive) == kCFCompareEqualTo)))) {
        if (bid) CFRelease(bid);
        if (name) CFRelease(name);
        bid = CFStringCreateCopy(NULL, CFSTR("com.apple.Music"));
        name = NULL;
        t_lsfind_args[0] = kLSUnknownCreator;
    }
    e = LSFindApplicationForInfo((OSType)t_lsfind_args[0], bid, name, NULL, &app);
    if (e && bid && ppc_app_find(bid, root, hp, sizeof hp)) {
        app = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), true);
        e = app ? 0 : e;
        if (getenv("PPCX_LSTRACE"))
            fprintf(stderr, "[ls] a PowerPC app this Mac's Launch Services leaves out: %s\n", hp);
    }
    if (getenv("PPCX_LSTRACE")) {
        char nb[256] = "", bb[256] = "";
        if (name) CFStringGetCString(name, nb, sizeof nb, kCFStringEncodingUTF8);
        if (bid) CFStringGetCString(bid, bb, sizeof bb, kCFStringEncodingUTF8);
        fprintf(stderr, "[ls] find application (creator %08llx, id \"%s\", name \"%s\") on this Mac -> %d\n",
            (u64)t_lsfind_args[0], bb, nb, (int)e);
    }
    if (bid) CFRelease(bid);
    if (name) CFRelease(name);
    if (e || !app || !CFURLGetFileSystemRepresentation(app, true, (UInt8 *)hp, sizeof hp) ||
        !strncmp(hp, root, strlen(root))) {
        if (app) CFRelease(app);
        return;
    }
    CFRelease(app);
    /* (a Behistun wrapper: the PowerPC app it stands for) */
    {
        int ls_unwrap(char *, size_t);
        ls_unwrap(hp, sizeof hp);
    }
    {
        u32 m = guest_scratch_mark(), gp = guest_scratch((u32)strlen(hp) + 1);
        if (!gp) {
            guest_scratch_release(m);
            return;
        }
        mem_copyout(gp, hp, (u32)strlen(hp) + 1);
        if (outref) {
            ga_t a[3] = {gp, outref, 0};
            if (!mkref) mkref = guest_sym("CarbonCore", "_FSPathMakeRef");
            if (!mkref || guest_call(c, mkref, 3, a)) {
                guest_scratch_release(m);
                return;
            }
        }
        if (outurl) stp(outurl, CF(CFURLCreateFromFileSystemRepresentation, 4, 0, gp, (u32)strlen(hp), 1));
        guest_scratch_release(m);
    }
    c->gpr[3] = 0;
}

#pragma clang diagnostic pop

/* -[NSWorkspace launchedApplications] / -[NSWorkspace activeApplication]: 10.6 builds them from Launch Services'
   running-application table, which the guest's in-process Launch Services does not have: an empty array and nil
   (an app checking "is Mail running?" or showing the front app saw nothing), while the Process Manager lists
   every process. When the guest's answer is empty, the dictionaries are made from this Mac's Process Manager:
   NSApplicationPath, NSApplicationName, NSApplicationBundleIdentifier, NSApplicationProcessIdentifier,
   NSApplicationProcessSerialNumberHigh/Low; background-only and agent (LSUIElement) processes left out, as AppKit
   did. PPCX_NO_WSAPPS=1: as before. tests/ppc/wsq. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
CFDictionaryRef ProcessInformationCopyDictionary(const ProcessSerialNumber *, UInt32);
OSStatus GetProcessPID(const ProcessSerialNumber *, pid_t *);
/* (HIServices, deprecated, still there) */
OSErr GetNextProcess(ProcessSerialNumber *);
OSErr GetFrontProcess(ProcessSerialNumber *);
#define kNoProcess 0
#define kProcessDictionaryIncludeAllInformationMask ((UInt32)0xFFFFFFFF)

int svc_wsapps_on(void) {
    return !getenv("PPCX_NO_WSAPPS");
}

/* A running app as the dictionary that NSWorkspace gives (launchedApplications, activeApplication); NULL for one in
   the background only. */
static CFDictionaryRef ws_app_dict(ProcessSerialNumber *psn) {
    CFDictionaryRef in = ProcessInformationCopyDictionary(psn, kProcessDictionaryIncludeAllInformationMask);
    CFMutableDictionaryRef d;
    CFTypeRef v;
    CFStringRef path, name;
    long n;
    pid_t pid = 0;
    if (!in) return NULL;
    if (((v = CFDictionaryGetValue(in, CFSTR("LSBackgroundOnly"))) && CFGetTypeID(v) == CFBooleanGetTypeID() &&
            CFBooleanGetValue(v)) ||
        ((v = CFDictionaryGetValue(in, CFSTR("LSUIElement"))) && CFGetTypeID(v) == CFBooleanGetTypeID() &&
            CFBooleanGetValue(v)) ||
        !(path = CFDictionaryGetValue(in, CFSTR("BundlePath"))) || CFGetTypeID(path) != CFStringGetTypeID() ||
        !CFStringHasSuffix(path, CFSTR(".app"))) {
        CFRelease(in);
        return NULL;
    }
    d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(d, CFSTR("NSApplicationPath"), path);
    name = CFDictionaryGetValue(in, CFSTR("CFBundleName"));
    if (name && CFGetTypeID(name) == CFStringGetTypeID())
        CFDictionarySetValue(d, CFSTR("NSApplicationName"), name);
    else {
        CFURLRef u = CFURLCreateWithFileSystemPath(NULL, path, kCFURLPOSIXPathStyle, true),
                 u2 = u ? CFURLCreateCopyDeletingPathExtension(NULL, u) : NULL;
        CFStringRef nm = u2 ? CFURLCopyLastPathComponent(u2) : NULL;
        if (nm) {
            CFDictionarySetValue(d, CFSTR("NSApplicationName"), nm);
            CFRelease(nm);
        }
        if (u2) CFRelease(u2);
        if (u) CFRelease(u);
    }
    if ((v = CFDictionaryGetValue(in, kCFBundleIdentifierKey)) && CFGetTypeID(v) == CFStringGetTypeID())
        CFDictionarySetValue(d, CFSTR("NSApplicationBundleIdentifier"), v);
    GetProcessPID(psn, &pid);
#define NUMK(k, x)                                        \
    do {                                                  \
        CFNumberRef n_;                                   \
        n = (long)(x);                                    \
        n_ = CFNumberCreate(NULL, kCFNumberLongType, &n); \
        CFDictionarySetValue(d, CFSTR(k), n_);            \
        CFRelease(n_);                                    \
    } while (0)
    NUMK("NSApplicationProcessIdentifier", pid);
    NUMK("NSApplicationProcessSerialNumberHigh", psn->highLongOfPSN);
    NUMK("NSApplicationProcessSerialNumberLow", psn->lowLongOfPSN);
#undef NUMK
    CFRelease(in);
    return d;
}

void svc_wsapps_ret(cpu_t *c, ga_t a0) { /* -[NSWorkspace launchedApplications] */
    CFMutableArrayRef a;
    ProcessSerialNumber psn = {0, kNoProcess};
    ga_t g;
    (void)a0;
    if (c->gpr[3] && CF(CFArrayGetCount, 1, c->gpr[3], 0, 0, 0)) return;
    a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    while (!GetNextProcess(&psn)) {
        CFDictionaryRef d = ws_app_dict(&psn);
        if (d) {
            CFArrayAppendValue(a, d);
            CFRelease(d);
        }
    }
    g = guest_cf_from_native(c, a);
    TR(1, "[ws] launchedApplications: %ld from this Mac\n", (long)CFArrayGetCount(a));
    CFRelease(a);
    if (g) c->gpr[3] = g;
}

void svc_wsactive_ret(cpu_t *c, ga_t a0) { /* -[NSWorkspace activeApplication] */
    ProcessSerialNumber psn;
    CFDictionaryRef d;
    ga_t g;
    (void)a0;
    if (c->gpr[3] || GetFrontProcess(&psn) || !(d = ws_app_dict(&psn))) return;
    g = guest_cf_from_native(c, d);
    CFRelease(d);
    if (g) c->gpr[3] = g;
}

#pragma clang diagnostic pop

/* Handler lookups: LSCopyApplicationURLsForURL (Open With menus), LSCopyDefaultHandlerForURLScheme /
   LSCopyAllHandlersForURLScheme ("your default browser / mail client"), LSCopyDefaultRoleHandlerForContentType /
   LSCopyAllRoleHandlersForContentType, LSCopyApplicationForMIMEType: the guest's Launch Services, knowing no
   application, answered NULL to every one. When it does, this Mac's answers (URLs, bundle identifiers).
   PPCX_NO_LSFIND=1 turns these off with LSFindApplicationForInfo. tests/ppc/lsq2. */
static __thread ga_t t_lshandler_args[3];

void svc_lsh_fix(cpu_t *c) {
    t_lshandler_args[0] = ga_of(c->gpr[3]);
    t_lshandler_args[1] = ga_of(c->gpr[4]);
    t_lshandler_args[2] = ga_of(c->gpr[5]);
}

static CFTypeRef lsh_nat(cpu_t *c, ga_t g, int url) {
    return !g ? NULL : url ? (CFTypeRef)native_url(c, g) : (CFTypeRef)guest_cfstring_native(c, g);
}

static void lsh_give(cpu_t *c, CFTypeRef r, const char *what) {
    ga_t g = r ? guest_cf_from_native(c, r) : 0;
    if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] %s on this Mac -> %s\n", what, r ? "found" : "nothing");
    if (r) CFRelease(r);
    if (g) c->gpr[3] = g;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void svc_lsh_ret_LSCopyApplicationURLsForURL(cpu_t *c, ga_t a0) {
    CFURLRef u;
    (void)a0;
    if (c->gpr[3] || !(u = lsh_nat(c, t_lshandler_args[0], 1))) return;
    {
        CFArrayRef r = LSCopyApplicationURLsForURL(u, (LSRolesMask)t_lshandler_args[1]);
        CFRelease(u);
        lsh_give(c, r, "application URLs for URL");
    }
}

static int urlh_path(char *out, size_t n, int mk) {
    const char *h = getenv("HOME");
    if (!h) return 0;
    if (mk) {
        char d[1200];
        snprintf(d, sizeof d, "%s/Library/Application Support/Behistun", h);
        mkdir(d, 0755);
    }
    snprintf(out, n, "%s/Library/Application Support/Behistun/URLHandlers.plist", h);
    return 1;
}

static CFMutableDictionaryRef urlh_load(const char *f) {
    CFMutableDictionaryRef m =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    FILE *fp = fopen(f, "rb");
    if (fp) {
        char *b = malloc(262144);
        size_t n = b ? fread(b, 1, 262144, fp) : 0;
        fclose(fp);
        if (n) {
            CFDataRef d = CFDataCreate(NULL, (const UInt8 *)b, (CFIndex)n);
            CFPropertyListRef p = d ? CFPropertyListCreateWithData(NULL, d, 0, NULL, NULL) : NULL;
            if (d) CFRelease(d);
            if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
                CFMutableDictionaryRef cp = CFDictionaryCreateMutableCopy(NULL, 0, (CFDictionaryRef)p);
                if (cp) {
                    CFRelease(m);
                    m = cp;
                }
            }
            if (p) CFRelease(p);
        }
        free(b);
    }
    return m;
}

/* LSSetDefaultHandlerForURLScheme: kept in a file of Behistun's, this Mac's setting stays. */
void svc_lsh_set_url_fix(cpu_t *c) {
    CFStringRef sc = lsh_nat(c, ga_of(c->gpr[3]), 0), bid = lsh_nat(c, ga_of(c->gpr[4]), 0);
    char f[1300];
    if (!sc || !bid) {
        if (sc) CFRelease(sc);
        if (bid) CFRelease(bid);
        return;
    }
    if (urlh_path(f, sizeof f, 1)) {
        CFMutableDictionaryRef m = urlh_load(f);
        CFDictionarySetValue(m, sc, bid);
        CFDataRef d = CFPropertyListCreateData(NULL, m, kCFPropertyListXMLFormat_v1_0, 0, NULL);
        if (d) {
            char tmp[1320];
            FILE *fp;
            snprintf(tmp, sizeof tmp, "%s.%d.tmp", f, (int)getpid());
            if ((fp = fopen(tmp, "wb"))) {
                fwrite(CFDataGetBytePtr(d), 1, (size_t)CFDataGetLength(d), fp);
                fclose(fp);
                rename(tmp, f);
            }
            CFRelease(d);
        }
        CFRelease(m);
    }
    CFRelease(sc);
    CFRelease(bid);
    hook_skip(0);
}

void svc_lsh_ret_LSCopyDefaultHandlerForURLScheme(cpu_t *c, ga_t a0) {
    CFStringRef sc;
    char f[1300];
    (void)a0;
    if (c->gpr[3] || !(sc = lsh_nat(c, t_lshandler_args[0], 0))) return;
    if (urlh_path(f, sizeof f, 0)) {
        CFMutableDictionaryRef m = urlh_load(f);
        CFStringRef v = (CFStringRef)CFDictionaryGetValue(m, sc);
        if (v && CFGetTypeID(v) == CFStringGetTypeID()) {
            CFRetain(v);
            CFRelease(m);
            CFRelease(sc);
            lsh_give(c, v, "saved default handler for scheme");
            return;
        }
        CFRelease(m);
    }
    {
        CFStringRef r = LSCopyDefaultHandlerForURLScheme(sc);
        CFRelease(sc);
        lsh_give(c, r, "default handler for scheme");
    }
}

void svc_lsh_ret_LSCopyAllHandlersForURLScheme(cpu_t *c, ga_t a0) {
    CFStringRef sc;
    (void)a0;
    if (c->gpr[3] || !(sc = lsh_nat(c, t_lshandler_args[0], 0))) return;
    {
        CFArrayRef r = LSCopyAllHandlersForURLScheme(sc);
        CFRelease(sc);
        lsh_give(c, r, "all handlers for scheme");
    }
}

void svc_lsh_ret_LSCopyDefaultRoleHandlerForContentType(cpu_t *c, ga_t a0) {
    CFStringRef ty;
    (void)a0;
    if (c->gpr[3] || !(ty = lsh_nat(c, t_lshandler_args[0], 0))) return;
    {
        CFStringRef r = LSCopyDefaultRoleHandlerForContentType(ty, (LSRolesMask)t_lshandler_args[1]);
        CFRelease(ty);
        lsh_give(c, r, "default role handler");
    }
}

void svc_lsh_ret_LSCopyAllRoleHandlersForContentType(cpu_t *c, ga_t a0) {
    CFStringRef ty;
    (void)a0;
    if (c->gpr[3] || !(ty = lsh_nat(c, t_lshandler_args[0], 0))) return;
    {
        CFArrayRef r = LSCopyAllRoleHandlersForContentType(ty, (LSRolesMask)t_lshandler_args[1]);
        CFRelease(ty);
        lsh_give(c, r, "all role handlers");
    }
}

void svc_lsh_ret_LSCopyApplicationForMIMEType(cpu_t *c, ga_t a0) { /* (mime, roles, CFURLRef *out): an OSStatus */
    CFStringRef mt;
    CFURLRef r = NULL;
    OSStatus e;
    ga_t out = t_lshandler_args[2];
    (void)a0;
    if (!c->gpr[3] || (int)c->gpr[3] != -10814 || !(mt = lsh_nat(c, t_lshandler_args[0], 0))) return;
    e = LSCopyApplicationForMIMEType(mt, (LSRolesMask)t_lshandler_args[1], &r);
    CFRelease(mt);
    if (getenv("PPCX_LSTRACE")) fprintf(stderr, "[ls] application for MIME type on this Mac -> %d\n", (int)e);
    if (e || !r) {
        if (r) CFRelease(r);
        return;
    }
    if (out && mem_mapped(out, WSZ)) stp(out, guest_cf_from_native(c, r));
    CFRelease(r);
    c->gpr[3] = 0;
}

#pragma clang diagnostic pop

/* ---- Spotlight (Metadata.framework) ----
   The guest's 10.5 Metadata asks this Mac's mds in the old MIG protocol (message 10031), which mds no longer
   speaks: MDItemCreate gave NULL for every file and every MDQuery found nothing (tests/ppc/mdq). The public API
   is answered here from this Mac's Spotlight: an MDItem is a guest mutable dictionary of its attributes
   (kMDItemPath always; others looked up by that path when first asked for, and kept), an MDQuery a guest
   dictionary marked "BhMDQ" whose query runs here (synchronously; an asynchronous one then posts its
   kMDQueryProgress/DidFinish notifications on the local center from the run loop). MDQuerySetCreateResultFunction is
   honoured. PPCX_NO_MDBRIDGE=1: the guest's own (nothing found). */
int svc_md_on(void) {
    return !getenv("PPCX_NO_MDBRIDGE");
}

static int md_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_MDTRACE") != NULL;
    return v;
}

static ga_t guest_key(cpu_t *c, ga_t *cache, CFStringRef s) {
    if (!*cache) *cache = guest_cf_from_native(c, s);
    return *cache;
}

static ga_t gplist_mut(cpu_t *c, CFTypeRef o) { /* as gplist, its containers mutable */
    CFDataRef x;
    ga_t d, r = 0;
    if (!o || !(x = CFPropertyListCreateData(NULL, o, kCFPropertyListXMLFormat_v1_0, 0, NULL))) return 0;
    if ((d = gcfdata(c, CFDataGetBytePtr(x), (u32)CFDataGetLength(x)))) {
        r = CF(CFPropertyListCreateFromXMLData, 4, 0, d, 1 /* mutable containers */, 0);
        guest_cf_release(c, d);
    }
    CFRelease(x);
    return r;
}

static CFTypeRef md_clean(CFTypeRef v) { /* a property list copy of an attribute value, or NULL */
    CFTypeID t;
    if (!v) return NULL;
    t = CFGetTypeID(v);
    if (t == CFStringGetTypeID() || t == CFNumberGetTypeID() || t == CFBooleanGetTypeID() || t == CFDateGetTypeID() ||
        t == CFDataGetTypeID())
        return CFRetain(v);
    if (t == CFArrayGetTypeID()) {
        CFIndex i, n = CFArrayGetCount(v);
        CFMutableArrayRef a = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
        for (i = 0; i < n; i++) {
            CFTypeRef e = md_clean(CFArrayGetValueAtIndex(v, i));
            if (e) {
                CFArrayAppendValue(a, e);
                CFRelease(e);
            }
        }
        return a;
    }
    return NULL;
}

static void md_put(CFMutableDictionaryRef d, MDItemRef it, CFStringRef name) {
    CFTypeRef v, cv;
    if (CFDictionaryContainsKey(d, name) || !(v = MDItemCopyAttribute(it, name))) return;
    if ((cv = md_clean(v))) {
        CFDictionarySetValue(d, name, cv);
        CFRelease(cv);
    }
    CFRelease(v);
}

/* the attributes a new guest item starts with: all of them (full), or the usual few and those the query lists */
static CFMutableDictionaryRef md_attrs(MDItemRef it, int full, CFArrayRef extra) {
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef base[] = {kMDItemPath, kMDItemFSName, kMDItemDisplayName, kMDItemContentType, kMDItemContentTypeTree,
        kMDItemKind, kMDItemFSSize, kMDItemContentModificationDate};
    CFIndex i;
    if (!getenv("PPCX_NO_MDBULK")) { /* one round trip to mds for the usual few and the query's own, not one each */
        CFMutableArrayRef nm = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFDictionaryRef all;
        for (i = 0; i < (CFIndex)(sizeof base / sizeof *base); i++) CFArrayAppendValue(nm, base[i]);
        if (extra)
            for (i = 0; i < CFArrayGetCount(extra); i++) {
                CFTypeRef k = CFArrayGetValueAtIndex(extra, i);
                if (CFGetTypeID(k) == CFStringGetTypeID()) CFArrayAppendValue(nm, k);
            }
        if ((all = MDItemCopyAttributes(it, nm))) {
            for (i = 0; i < CFArrayGetCount(nm); i++) {
                CFStringRef k = CFArrayGetValueAtIndex(nm, i);
                CFTypeRef v = CFDictionaryGetValue(all, k), cv;
                if (v && !CFDictionaryContainsKey(d, k) && (cv = md_clean(v))) {
                    CFDictionarySetValue(d, k, cv);
                    CFRelease(cv);
                }
            }
            CFRelease(all);
            CFRelease(nm);
            if (!full) return d;
        } else
            CFRelease(nm);
    }
    for (i = 0; i < (CFIndex)(sizeof base / sizeof *base); i++) md_put(d, it, base[i]);
    if (full) {
        CFArrayRef nm = MDItemCopyAttributeNames(it);
        if (nm) {
            for (i = 0; i < CFArrayGetCount(nm); i++) md_put(d, it, CFArrayGetValueAtIndex(nm, i));
            CFRelease(nm);
        }
    }
    if (extra)
        for (i = 0; i < CFArrayGetCount(extra); i++) {
            CFTypeRef k = CFArrayGetValueAtIndex(extra, i);
            if (CFGetTypeID(k) == CFStringGetTypeID()) md_put(d, it, k);
        }
    return d;
}

static ga_t md_gitem(cpu_t *c, MDItemRef it, int full, CFArrayRef extra) {
    CFMutableDictionaryRef d = md_attrs(it, full, extra);
    ga_t g = gplist_mut(c, d);
    CFRelease(d);
    return g;
}

static int g_isdict(cpu_t *c, ga_t g) {
    return g && mem_mapped(g, 8) && CF(CFGetTypeID, 1, g, 0, 0, 0) == CF(CFDictionaryGetTypeID, 0, 0, 0, 0, 0);
}

static ga_t k_path, k_q, k_items, k_results;

static void md_keys(cpu_t *c) {
    guest_key(c, &k_path, kMDItemPath);
    guest_key(c, &k_q, CFSTR("BhMDQ"));
    guest_key(c, &k_items, CFSTR("items"));
    guest_key(c, &k_results, CFSTR("results"));
}

/* an attribute of a guest item, looked up here by its path when the item does not have it yet (and kept): +0 */
static ga_t md_get(cpu_t *c, ga_t gi, ga_t gname) {
    ga_t v, gp;
    CFStringRef path, name;
    MDItemRef it;
    CFTypeRef hv, cv;
    md_keys(c);
    if (!g_isdict(c, gi) || !gname) return 0;
    if ((v = CF(CFDictionaryGetValue, 2, gi, gname, 0, 0))) return v;
    if (!(gp = CF(CFDictionaryGetValue, 2, gi, k_path, 0, 0)) || !(path = guest_cfstring_native(c, gp))) return 0;
    name = guest_cfstring_native(c, gname);
    it = name ? MDItemCreate(NULL, path) : NULL;
    CFRelease(path);
    hv = it ? MDItemCopyAttribute(it, name) : NULL;
    if (md_log()) {
        char b[128] = "";
        if (name) CFStringGetCString(name, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[md] attribute %s looked up: %s\n", b, hv ? "found" : "none");
    }
    if (it) CFRelease(it);
    if (name) CFRelease(name);
    if (!hv) return 0;
    cv = md_clean(hv);
    CFRelease(hv);
    if (!cv) return 0;
    /* (dates and the like: through a property list) */
    {
        CFArrayRef one = CFArrayCreate(NULL, &cv, 1, &kCFTypeArrayCallBacks);
        ga_t ga = gplist(c, one);
        CFRelease(one);
        CFRelease(cv);
        if (!ga) return 0;
        v = CF(CFArrayGetValueAtIndex, 2, ga, 0, 0, 0);
        if (v) CF(CFDictionarySetValue, 3, gi, gname, v, 0);
        guest_cf_release(c, ga);
        return CF(CFDictionaryGetValue, 2, gi, gname, 0, 0);
    }
}

static MDItemRef md_host_item(cpu_t *c, ga_t gi) {
    ga_t gp;
    CFStringRef p;
    MDItemRef it;
    md_keys(c);
    if (!g_isdict(c, gi) || !(gp = CF(CFDictionaryGetValue, 2, gi, k_path, 0, 0)) ||
        !(p = guest_cfstring_native(c, gp)))
        return NULL;
    it = MDItemCreate(NULL, p);
    CFRelease(p);
    return it;
}

/* MDItemRef MDItemCreate(alloc, CFStringRef path) / MDItemCreateWithURL(alloc, CFURLRef) */
void svc_md_itemcreate(cpu_t *c) {
    CFStringRef p = native_cfstring(c, ga_of(c->gpr[4]));
    MDItemRef it = p ? MDItemCreate(NULL, p) : NULL;
    ga_t g = it ? md_gitem(c, it, 1, NULL) : 0;
    if (md_log()) {
        char b[512] = "";
        if (p) CFStringGetCString(p, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[md] MDItemCreate %s -> %s\n", b, g ? "item" : "NULL");
    }
    if (it) CFRelease(it);
    if (p) CFRelease(p);
    hook_skip(g);
}

void svc_md_itemcreateurl(cpu_t *c) {
    CFURLRef u = c->gpr[4] ? native_url(c, ga_of(c->gpr[4])) : NULL;
    MDItemRef it = u ? MDItemCreateWithURL(NULL, u) : NULL;
    ga_t g = it ? md_gitem(c, it, 1, NULL) : 0;
    if (it) CFRelease(it);
    if (u) CFRelease(u);
    hook_skip(g);
}

/* CFTypeRef MDItemCopyAttribute(item, name) */
void svc_md_copyattr(cpu_t *c) {
    ga_t v = md_get(c, ga_of(c->gpr[3]), ga_of(c->gpr[4]));
    if (v) CF(CFRetain, 1, v, 0, 0, 0);
    hook_skip(v);
}

/* CFDictionaryRef MDItemCopyAttributes(item, CFArrayRef names) */
void svc_md_copyattrs(cpu_t *c) {
    ga_t gi = ga_of(c->gpr[3]), gn = ga_of(c->gpr[4]);
    u32 n, i;
    ga_t r;
    if (!g_isdict(c, gi) || !gn) {
        hook_skip(0);
        return;
    }
    r = CF(CFDictionaryCreateMutable, 4, 0, 0, guest_sym("CoreFoundation", "_kCFTypeDictionaryKeyCallBacks"),
        guest_sym("CoreFoundation", "_kCFTypeDictionaryValueCallBacks"));
    n = CF(CFArrayGetCount, 1, gn, 0, 0, 0);
    for (i = 0; r && i < n; i++) {
        ga_t k = CF(CFArrayGetValueAtIndex, 2, gn, i, 0, 0), v = md_get(c, gi, k);
        if (v) CF(CFDictionarySetValue, 3, r, k, v, 0);
    }
    hook_skip(r);
}

/* CFArrayRef MDItemCopyAttributeNames(item) */
void svc_md_copynames(cpu_t *c) {
    MDItemRef it = md_host_item(c, ga_of(c->gpr[3]));
    CFArrayRef nm = it ? MDItemCopyAttributeNames(it) : NULL;
    ga_t g = nm ? gplist(c, nm) : 0;
    if (nm) CFRelease(nm);
    if (it) CFRelease(it);
    hook_skip(g);
}

/* MDItemSetAttribute(item, name, value), MDItemSetAttributes(item, dict), MDItemRemoveAttribute(item, name),
   MDItemRemoveAttributes(item, names), MDItemSetLocalizedAttribute(item, name, lang, value): the items here are
   guest dictionaries, and 10.6's own functions trapped on them (tw: not an 'MDit' object) - iDVD's media browser
   stopped the app now and then (Metadata+0xf940, MDItemSetAttribute). The item's own copy is changed (Spotlight's
   store is not: this Mac's importers keep it); Boolean true. */
void svc_md_setattr(cpu_t *c) {
    ga_t gi = ga_of(c->gpr[3]), k = ga_of(c->gpr[4]), v = ga_of(c->gpr[5]);
    if (!g_isdict(c, gi) || !k) {
        hook_skip(0);
        return;
    }
    if (v)
        CF(CFDictionarySetValue, 3, gi, k, v, 0);
    else
        CF(CFDictionaryRemoveValue, 2, gi, k, 0, 0);
    if (md_log()) fprintf(stderr, "[md] MDItemSetAttribute on a guest item\n");
    hook_skip(1);
}

void svc_md_setlocattr(cpu_t *c) { /* (item, name, language, value) */
    ga_t gi = ga_of(c->gpr[3]), k = ga_of(c->gpr[4]), v = ga_of(c->gpr[6]);
    if (!g_isdict(c, gi) || !k) {
        hook_skip(0);
        return;
    }
    if (v) CF(CFDictionarySetValue, 3, gi, k, v, 0);
    hook_skip(1);
}

void svc_md_setattrs(cpu_t *c) {
    ga_t gi = ga_of(c->gpr[3]), gd = ga_of(c->gpr[4]);
    u32 n, i, m, ks, vs;
    if (!g_isdict(c, gi) || !g_isdict(c, gd)) {
        hook_skip(0);
        return;
    }
    n = CF(CFDictionaryGetCount, 1, gd, 0, 0, 0);
    /* (the call below writes them all) */
    if (n > 4096) {
        hook_skip(0);
        return;
    }
    m = guest_scratch_mark();
    ks = guest_scratch(WSZ * (n + 1));
    vs = guest_scratch(WSZ * (n + 1));
    CF(CFDictionaryGetKeysAndValues, 3, gd, ks, vs, 0);
    for (i = 0; i < n; i++) CF(CFDictionarySetValue, 3, gi, ldp(ks + WSZ * i), ldp(vs + WSZ * i), 0);
    guest_scratch_release(m);
    hook_skip(1);
}

void svc_md_rmattr(cpu_t *c) {
    ga_t gi = ga_of(c->gpr[3]), k = ga_of(c->gpr[4]);
    if (!g_isdict(c, gi) || !k) {
        hook_skip(0);
        return;
    }
    CF(CFDictionaryRemoveValue, 2, gi, k, 0, 0);
    hook_skip(1);
}

void svc_md_rmattrs(cpu_t *c) {
    ga_t gi = ga_of(c->gpr[3]), ga = ga_of(c->gpr[4]);
    u32 n, i;
    if (!g_isdict(c, gi) || !ga) {
        hook_skip(0);
        return;
    }
    n = CF(CFArrayGetCount, 1, ga, 0, 0, 0);
    for (i = 0; i < n && i < 4096; i++)
        CF(CFDictionaryRemoveValue, 2, gi, CF(CFArrayGetValueAtIndex, 2, ga, i, 0, 0), 0, 0);
    hook_skip(1);
}

/* queries */
void svc_md_noop(cpu_t *c);

typedef struct {
    MDQueryRef q;
    ga_t gq, cb, ctx;
    CFArrayRef extra;
    int done;
    ga_t src;
    int owed, dq;
} mdq_t;

static mdq_t g_md_queries[256];
static int g_nmd_queries = 256, g_mdq_next;
static pthread_mutex_t g_mdq_mx = PTHREAD_MUTEX_INITIALIZER;

static mdq_t *md_query(cpu_t *c, ga_t gq) {
    ga_t v;
    int s;
    md_keys(c);
    if (!g_isdict(c, gq) || !(v = CF(CFDictionaryGetValue, 2, gq, k_q, 0, 0))) return NULL;
    {
        u32 m = guest_scratch_mark(), out = guest_scratch(4);
        s = -1;
        if (CF(CFNumberGetValue, 3, v, 3 /* kCFNumberSInt32Type */, out, 0)) s = (int)ld32(out);
        guest_scratch_release(m);
    }
    return s >= 0 && s < g_nmd_queries && g_md_queries[s].gq == gq ? &g_md_queries[s] : NULL;
}

static int md_isq(cpu_t *c, ga_t gq) {
    return md_query(c, gq) != NULL;
}

/* MDQueryRef MDQueryCreate(alloc, CFStringRef query, CFArrayRef valueListAttrs, CFArrayRef sortingAttrs) */
void svc_md_querycreate(cpu_t *c) {
    CFStringRef qs = native_cfstring(c, ga_of(c->gpr[4]));
    CFArrayRef vl = c->gpr[5] ? nplist(c, ga_of(c->gpr[5])) : NULL, so = c->gpr[6] ? nplist(c, ga_of(c->gpr[6])) : NULL;
    MDQueryRef q = NULL;
    ga_t g = 0;
    int s = -1;
    if (qs)
        q = MDQueryCreate(NULL, qs, vl && CFGetTypeID(vl) == CFArrayGetTypeID() ? vl : NULL,
            so && CFGetTypeID(so) == CFArrayGetTypeID() ? so : NULL);
    pthread_mutex_lock(&g_mdq_mx);
    if (q) { /* (a ring: the oldest of 256 queries is let go) */
        s = g_mdq_next++ % 256;
        if (g_md_queries[s].q) {
            CFRelease(g_md_queries[s].q);
            if (g_md_queries[s].extra) CFRelease(g_md_queries[s].extra);
        }
        g_md_queries[s].q = q;
        g_md_queries[s].gq = 1;
        g_md_queries[s].extra = NULL;
    }
    pthread_mutex_unlock(&g_mdq_mx);
    if (s >= 0) {
        CFMutableDictionaryRef d =
            CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFNumberRef sn = CFNumberCreate(NULL, kCFNumberIntType, &s);
        CFArrayRef e = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(d, CFSTR("BhMDQ"), sn);
        CFDictionarySetValue(d, CFSTR("items"), e);
        CFDictionarySetValue(d, CFSTR("results"), e);
        if (qs) CFDictionarySetValue(d, CFSTR("query"), qs);
        g = gplist_mut(c, d);
        CFRelease(d);
        CFRelease(sn);
        CFRelease(e);
        g_md_queries[s].gq = g;
        g_md_queries[s].cb = g_md_queries[s].ctx = 0;
        g_md_queries[s].done = 0;
        g_md_queries[s].src = 0;
        g_md_queries[s].owed = g_md_queries[s].dq = 0;
        g_md_queries[s].extra = NULL;
        if (vl || so) {
            CFMutableArrayRef x = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
            if (vl && CFGetTypeID(vl) == CFArrayGetTypeID())
                CFArrayAppendArray(x, vl, CFRangeMake(0, CFArrayGetCount(vl)));
            if (so && CFGetTypeID(so) == CFArrayGetTypeID())
                CFArrayAppendArray(x, so, CFRangeMake(0, CFArrayGetCount(so)));
            g_md_queries[s].extra = x;
        }
        if (!g) {
            CFRelease(q);
            g_md_queries[s].q = NULL;
            if (g_md_queries[s].extra) CFRelease(g_md_queries[s].extra);
            g_md_queries[s].gq = 0;
        }
    } else if (q)
        CFRelease(q);
    if (md_log()) {
        char b[512] = "";
        if (qs) CFStringGetCString(qs, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[md] MDQueryCreate \"%s\" -> %s (slot %d)\n", b, g ? "query" : "NULL", s);
    }
    if (qs) CFRelease(qs);
    if (vl) CFRelease(vl);
    if (so) CFRelease(so);
    hook_skip(g);
}

/* void MDQuerySetSearchScope(query, CFArrayRef scopeDirectories, OptionBits) */
void svc_md_setscope(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    CFTypeRef sc;
    if (!q) return;
    /* (paths and the kMDQueryScope names; URLs are left out) */
    sc = c->gpr[4] ? nplist(c, ga_of(c->gpr[4])) : NULL;
    if (sc && CFGetTypeID(sc) == CFArrayGetTypeID()) MDQuerySetSearchScope(q->q, sc, (OptionBits)c->gpr[5]);
    if (sc) CFRelease(sc);
    hook_skip(0);
}

/* void MDQuerySetCreateResultFunction(query, func, context, const CFArrayCallBacks *) */
void svc_md_setcreateresult(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    if (!q) return;
    q->cb = ga_of(c->gpr[4]);
    q->ctx = ga_of(c->gpr[5]);
    hook_skip(0);
}

/* (the framework's own constant: observers compare its address) */
static void md_post(cpu_t *c, ga_t gq, const char *name) {
    static u32 fcenter, fpost;
    ga_t a[5];
    u32 p = guest_sym("Metadata", name);
    ga_t nm = p ? ldp(p) : 0;
    if (!fcenter) {
        fcenter = guest_sym("CoreFoundation", "_CFNotificationCenterGetLocalCenter");
        fpost = guest_sym("CoreFoundation", "_CFNotificationCenterPostNotification");
    }
    if (!fcenter || !fpost || !nm) return;
    a[0] = guest_call(c, fcenter, 0, a);
    a[1] = nm;
    a[2] = gq;
    a[3] = 0;
    a[4] = 1;
    guest_call(c, fpost, 5, a);
}

/* An asynchronous query tells its end from the run loop of the thread that executed it, never inside
   MDQueryExecute (gdb's DebugSymbols notes "running" when that returns, and took a "finished" told before
   it for none: it waited out its time for every library). A run loop source does it, performed by the hook
   on MDQueryEnableUpdates; it stays until MDQueryStop, so that the run loop has something to wait for. */
#define MDQ_MAGIC 0xd1b60000u

static void md_told(cpu_t *c, mdq_t *q, ga_t gq) {
    if (!q->owed) return;
    q->owed = 0;
    md_post(c, gq, "_kMDQueryProgressNotification");
    md_post(c, gq, "_kMDQueryDidFinishNotification");
}

static void md_unsrc(cpu_t *c, mdq_t *q) {
    ga_t s = q->src;
    q->src = 0;
    if (s) {
        CF(CFRunLoopSourceInvalidate, 1, s, 0, 0, 0);
        guest_cf_release(c, s);
    }
}

static void md_tell(cpu_t *c, mdq_t *q, ga_t gq) {
    static u32 tramp, common;
    u32 mk = guest_scratch_mark(), ctx = guest_scratch(10 * WSZ);
    ga_t m, rl;
    if (!tramp) tramp = guest_sym("Metadata", "_MDQueryEnableUpdates");
    if (!common) common = guest_sym("CoreFoundation", "_kCFRunLoopCommonModes");
    md_unsrc(c, q);
    q->owed = 1;
    m = common ? ldp(common) : 0;
    rl = CF(CFRunLoopGetCurrent, 0, 0, 0, 0, 0);
    if (!q->dq && tramp && ctx && m && rl) {
        stp(ctx + WSZ, MDQ_MAGIC | (u32)(q - g_md_queries));
        stp(ctx + 9 * WSZ, tramp);
        q->src = CF(CFRunLoopSourceCreate, 3, 0, 0, ctx, 0);
    }
    guest_scratch_release(mk);
    if (!q->src) {
        md_told(c, q, gq);
        return;
    }
    CF(CFRetain, 1, gq, 0, 0, 0); /* until it is told */
    CF(CFRunLoopAddSource, 3, rl, q->src, m, 0);
    CF(CFRunLoopSourceSignal, 1, q->src, 0, 0, 0);
}

void svc_md_enable(cpu_t *c) { /* MDQueryEnableUpdates, or the source's perform */
    u32 k = c->gpr[3] & 0xffffu;
    ga_t gq;
    if ((c->gpr[3] & ~(reg_t)0xffffu) != MDQ_MAGIC || k >= 256) {
        svc_md_noop(c);
        return;
    }
    gq = g_md_queries[k].gq;
    if (md_log())
        fprintf(stderr, "[md] telling the end of the query in slot %u%s\n", k,
            g_md_queries[k].owed ? "" : " (told already)");
    if (g_md_queries[k].owed) {
        md_told(c, &g_md_queries[k], gq);
        guest_cf_release(c, gq);
    }
    hook_skip(0);
}

void svc_md_stop(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    ga_t gq = ga_of(c->gpr[3]);
    if (!q) return;
    md_unsrc(c, q);
    if (q->owed) {
        q->owed = 0;
        guest_cf_release(c, gq);
    }
    hook_skip(0);
}

void svc_md_setqueue(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    if (!q) return;
    q->dq = c->gpr[4] != 0;
    hook_skip(0);
}

/* Boolean MDQueryExecute(query, CFOptionFlags) */
void svc_md_execute(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    u32 opts = c->gpr[4];
    ga_t gq = ga_of(c->gpr[3]), gitems;
    CFIndex n, i, max = 5000;
    Boolean ok;
    CFMutableArrayRef items;
    if (!q) return;
    if (getenv("PPCX_MDMAX")) max = atol(getenv("PPCX_MDMAX"));
    double t0 = CFAbsoluteTimeGetCurrent(), t1, t2;
    ok = MDQueryExecute(q->q, kMDQuerySynchronous);
    q->done = 1;
    t1 = CFAbsoluteTimeGetCurrent();
    n = ok ? MDQueryGetResultCount(q->q) : 0;
    if (n > max) n = max;
    items = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
    if (n > 64 && !getenv("PPCX_NO_MDPAR")) { /* (each item is a round trip to mds: several at once) */
        CFMutableDictionaryRef *ds = calloc(n, sizeof *ds);
        MDItemRef *its = calloc(n, sizeof *its);
        CFArrayRef ex = q->extra;
        for (i = 0; i < n; i++) its[i] = (MDItemRef)MDQueryGetResultAtIndex(q->q, i);
        dispatch_apply((size_t)n, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t k) {
          if (its[k]) ds[k] = md_attrs(its[k], 0, ex);
        });
        for (i = 0; i < n; i++)
            if (ds[i]) {
                CFArrayAppendValue(items, ds[i]);
                CFRelease(ds[i]);
            }
        free(ds);
        free(its);
    } else
        for (i = 0; i < n; i++) {
            MDItemRef it = (MDItemRef)MDQueryGetResultAtIndex(q->q, i);
            if (it) {
                CFMutableDictionaryRef d = md_attrs(it, 0, q->extra);
                CFArrayAppendValue(items, d);
                CFRelease(d);
            }
        }
    MDQueryStop(q->q);
    t2 = CFAbsoluteTimeGetCurrent();
    gitems = gplist_mut(c, items);
    CFRelease(items);
    if (md_log())
        fprintf(stderr,
            "[md] MDQueryExecute (options %x) -> %d, %ld results (gather %.2fs, attrs %.2fs, guest %.2fs)\n", opts, ok,
            (long)n, t1 - t0, t2 - t1, CFAbsoluteTimeGetCurrent() - t2);
    if (!gitems) {
        hook_skip(0);
        return;
    }
    CF(CFDictionarySetValue, 3, gq, k_items, gitems, 0);

    if (q->cb) { /* the application's own result objects */
        CFArrayRef none = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        u32 m = CF(CFArrayGetCount, 1, gitems, 0, 0, 0), j;
        ga_t e = gplist_mut(c, none);
        CFRelease(none);

        for (j = 0; e && j < m; j++) {
            ga_t a[3] = {gq, CF(CFArrayGetValueAtIndex, 2, gitems, j, 0, 0), q->ctx}, o = guest_call(c, q->cb, 3, a);
            if (o) {
                CF(CFArrayAppendValue, 2, e, o, 0, 0);
                CF(CFRelease, 1, o, 0, 0, 0);
            }
        }
        if (e) {
            CF(CFDictionarySetValue, 3, gq, k_results, e, 0);
            guest_cf_release(c, e);
        }
    } else
        CF(CFDictionarySetValue, 3, gq, k_results, gitems, 0);
    guest_cf_release(c, gitems);
    if (!(opts & kMDQuerySynchronous)) md_tell(c, q, gq);
    hook_skip(ok);
}

static ga_t md_arr(cpu_t *c, ga_t gq, ga_t key) {
    return CF(CFDictionaryGetValue, 2, gq, key, 0, 0);
}

void svc_md_count(cpu_t *c) {
    ga_t a;
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    a = md_arr(c, ga_of(c->gpr[3]), k_results);
    hook_skip(a ? CF(CFArrayGetCount, 1, a, 0, 0, 0) : 0);
}

void svc_md_resultat(cpu_t *c) {
    ga_t a, n;
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    a = md_arr(c, ga_of(c->gpr[3]), k_results);
    n = a ? CF(CFArrayGetCount, 1, a, 0, 0, 0) : 0;
    hook_skip(ga_of(c->gpr[4]) < n ? CF(CFArrayGetValueAtIndex, 2, a, c->gpr[4], 0, 0) : 0);
}

/* void *MDQueryGetAttributeValueOfResultAtIndex(query, CFStringRef name, CFIndex) */
void svc_md_valueat(cpu_t *c) {
    ga_t a, n, it;
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    a = md_arr(c, ga_of(c->gpr[3]), k_items);
    n = a ? CF(CFArrayGetCount, 1, a, 0, 0, 0) : 0;
    it = ga_of(c->gpr[5]) < n ? CF(CFArrayGetValueAtIndex, 2, a, c->gpr[5], 0, 0) : 0;
    hook_skip(it ? md_get(c, it, ga_of(c->gpr[4])) : 0);
}

/* CFIndex MDQueryGetIndexOfResult(query, const void *result) */
void svc_md_indexof(cpu_t *c) {
    ga_t a;
    u32 n;
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    a = md_arr(c, ga_of(c->gpr[3]), k_results);
    n = a ? CF(CFArrayGetCount, 1, a, 0, 0, 0) : 0;
    {
        u32 i;
        for (i = 0; i < n; i++)
            if (CF(CFArrayGetValueAtIndex, 2, a, i, 0, 0) == (u32)c->gpr[4]) {
                hook_skip(gint(i));
                return;
            }
    }
    hook_skip((u32)-1);
}

/* MDQueryIsGatheringComplete */
void svc_md_true(cpu_t *c) {
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    hook_skip(1);
}

/* Stop, Disable/EnableUpdates, SetSortComparator, SetBatchingParameters, SetCreateValueFunction */
void svc_md_noop(cpu_t *c) {
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    hook_skip(0);
}

void svc_md_copyqstr(cpu_t *c) {
    static ga_t kq;
    ga_t v;
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    v = CF(CFDictionaryGetValue, 2, c->gpr[3], guest_key(c, &kq, CFSTR("query")), 0, 0);
    if (v) CF(CFRetain, 1, v, 0, 0, 0);
    hook_skip(v);
}

/* The rest of the MDQuery calls, on a query of ours (a guest dictionary, above): 10.6's own code took the dictionary
   for its __MDQuery and wrote through its fields - a saved search in an Open window's sidebar (Today, Past Week...:
   DesktopServicesPriv's TNodeQuery sets MatchesSupportFiles right after the scope) killed the app in
   CFDictionarySetValue. Settings that this Mac's query has go to it; the others are taken and forgotten. */
void svc_md_supportfiles(cpu_t *c) {
    static void (*f)(MDQueryRef, Boolean);
    static int looked;
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    if (md_log())
        fprintf(stderr, "[md] MDQuerySetMatchesSupportFiles(%08llx, %lld): %s\n", (u64)c->gpr[3],
            (u64)(c->gpr[4] & 0xff), q ? "ours" : "not ours");
    if (!q) return;
    /* (not in today's headers) */
    if (!looked) {
        looked = 1;
        *(void **)&f = dlsym(RTLD_DEFAULT, "MDQuerySetMatchesSupportFiles");
    }
    if (f) f(q->q, (c->gpr[4] & 0xff) != 0);
    hook_skip(0);
}

void svc_md_maxcount(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    if (!q) return;
    MDQuerySetMaxCount(q->q, (CFIndex)(int)c->gpr[4]);
    hook_skip(0);
}

void svc_md_zero(cpu_t *c) {
    if (!md_isq(c, ga_of(c->gpr[3]))) return;
    hook_skip(0);
}

/* (10.6: stopped once a synchronous Execute is over; ours all are) */
/* IsStopped (no), SetDispatchQueue, SetSortComparatorBlock, Copy...Attributes / CopyValuesOfAttribute / CreateSubset
 * (NULL), GetCountOfResultsWithAttributeValue (0) */
void svc_md_isstopped(cpu_t *c) {
    mdq_t *q = md_query(c, ga_of(c->gpr[3]));
    if (!q) return;
    hook_skip(q->done ? 1 : 0);
}

/* MDQueryBatchingParams MDQueryGetBatchingParameters(query): the struct through r3, the query in r4 */
void svc_md_getbatching(cpu_t *c) {
    ga_t out = ga_of(c->gpr[3]);
    u32 i;
    if (!md_isq(c, ga_of(c->gpr[4])) || !out) return;
    /* first_max_num, first_max_ms, progress_max_num, progress_max_ms, update_max_num, update_max_ms */
    {
        u32 v[6] = {0, 0, 0, 0, 0, 0};
        for (i = 0; i < 6; i++) stl(out + WSZ * i, v[i]);
    }
    hook_skip(out);
}

/* Private calls DesktopServicesPriv makes on our queries and items (a saved search's sidebar node):
   _MDQuerySetMatchesOnlyFinderFiles and the group / update ones are taken and forgotten; _MDItemCreateFSRef(item,
   FSRef *, Boolean *isDir) and _MDItemCopyCFURL(item) are made from the item's kMDItemPath (10.6's own fall back to
   that path when the item's store token gives none). */
static int md_itempath(cpu_t *c, ga_t gi, char *out, size_t n) {
    ga_t gp;
    CFStringRef p;
    md_keys(c);
    if (!g_isdict(c, gi) || !(gp = CF(CFDictionaryGetValue, 2, gi, k_path, 0, 0)) ||
        !(p = guest_cfstring_native(c, gp)))
        return 0;
    if (!CFStringGetFileSystemRepresentation(p, out, (CFIndex)n)) out[0] = 0;
    CFRelease(p);
    return out[0] != 0;
}

void svc_md_itemfsref(cpu_t *c) {
    static u32 fmk;
    char p[PATH_MAX];
    u32 m, b;
    ga_t a[3];
    if (!md_itempath(c, ga_of(c->gpr[3]), p, sizeof p)) return;
    if (!fmk) fmk = guest_sym("CarbonCore", "_FSPathMakeRef");
    if (!fmk) return;
    m = guest_scratch_mark();
    b = guest_scratch((u32)strlen(p) + 1);
    if (!b) {
        guest_scratch_release(m);
        return;
    }
    mem_copyout(b, p, (u32)strlen(p) + 1);
    a[0] = b;
    a[1] = ga_of(c->gpr[4]);
    a[2] = ga_of(c->gpr[5]);
    {
        ga_t r = guest_call(c, fmk, 3, a);
        guest_scratch_release(m);
        hook_skip(r);
    }
}

/* iDisk is iCloud Drive. The sidebar's iDisk (DesktopServicesPriv) is mounted by
   TFSInfo::MountiDisk(TCountedPtr<TFSInfo> &): with a MobileMe member name and password it mounts idisk.me.com over
   WebDAV, then makes the TFSInfo the new volume's root (TFSInfo::Initialize(FSRef, 0x8dc7e)); with none it returns
   nsvErr and nothing opens. MobileMe is gone; here the TFSInfo is made iCloud Drive's folder instead, when this Mac has
   one (PPCX_IDISK_PATH=folder: another one). No iCloud Drive: as on 10.6 without MobileMe. PPCX_NO_IDISKICLOUD=1: as
   before. */
int svc_idisk_on(void) {
    return !getenv("PPCX_NO_IDISKICLOUD");
}

/* the FSRef MountiDisk gave iCloud Drive's folder */
static unsigned char g_idisk_ref[80];
static int g_idisk_have;

static int idisk_path(char *p, size_t n) {
    const char *e = getenv("PPCX_IDISK_PATH"), *h = getenv("HOME");
    struct stat st;
    if (e && *e)
        snprintf(p, n, "%s", e);
    else {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_dir) h = pw->pw_dir;
        if (!h) return 0;
        snprintf(p, n, "%s/Library/Mobile Documents/com~apple~CloudDocs", h);
    }
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

/* The iDisk in the Finder's sidebar and the save panels: iCloud Drive's folder takes its place. */
void svc_idisk_mount(cpu_t *c) {
    static u32 fmk, init;
    char p[PATH_MAX];
    ga_t info;
    u32 m, b, ref;
    ga_t a[3], r;
    if (!c->gpr[3] || !idisk_path(p, sizeof p) || !(info = ldp(c->gpr[3]))) return;
    if (!fmk) fmk = guest_sym("CarbonCore", "_FSPathMakeRef");
    if (!init) init = guest_sym("DesktopServicesPriv", "__ZN7TFSInfo10InitializeERK5FSRefm");
    if (!fmk || !init) return;
    m = guest_scratch_mark();
    b = guest_scratch((u32)strlen(p) + 1);
    ref = guest_scratch(80);
    if (!b || !ref) {
        guest_scratch_release(m);
        return;
    }
    mem_copyout(b, p, (u32)strlen(p) + 1);
    a[0] = b;
    a[1] = ref;
    a[2] = 0;
    r = guest_call(c, fmk, 3, a);
    if (!r) {
        a[0] = info;
        a[1] = ref;
        a[2] = 0x8dc7e;
        r = guest_call(c, init, 3, a);
    }
    if (getenv("PPCX_SVCLOG")) fprintf(stderr, "[idisk] iDisk is %s -> %d (info %08llx)\n", p, (int)r, (u64)info);
    if (!r) {
        mem_copyin(g_idisk_ref, ref, 80);
        g_idisk_have = 1;
    }
    guest_scratch_release(m);
    hook_skip(r);
}

/* The sidebar marks iDisk while it is shown: TNode::FindVirtualProxyIn (from NodeFindVirtualChild, AppKit's
   -[NSNavSidebarController _selectRootNode]) takes the sidebar's iDisk for the folder shown when both nodes'
   TFSInfo::IsiDisk() say so (TNode::IsiDisk). 10.6's says so for an iDisk volume's root (volume flag); iCloud Drive's
   folder is not one, so nothing was marked. TNode::IsiDisk answers 1 for a node whose TFSInfo (+0x10) holds the FSRef
   MountiDisk gave the folder,
   asked from FindVirtualProxyIn only (elsewhere iDisk means a WebDAV volume). PPCX_NO_IDISKMARK=1: as before. */
void svc_idisk_isidisk(cpu_t *c) {
    static u32 fvp;
    u32 info;
    unsigned char r[80];
    if (WSZ == 8 || getenv("PPCX_NO_IDISKMARK") || !g_idisk_have) return;
    if (!fvp) fvp = guest_sym("DesktopServicesPriv", "__ZNK5TNode18FindVirtualProxyInERK8TNodePtrRS0_Rm");
    if (!fvp || c->lr < fvp || c->lr >= fvp + 0x400 || !c->gpr[3] || !mem_mapped(c->gpr[3] + 0x10, 4)) return;
    if (!(info = ld32(c->gpr[3] + 0x10)) || !mem_mapped(info + 8, 80)) return;
    mem_copyin(r, info + 8, 80); /* TFSInfo's FSRef (TFSInfo::CopyFSRef: +8, 80 bytes) */
    if (!memcmp(r, g_idisk_ref, 80)) {
        if (getenv("PPCX_SVCLOG")) fprintf(stderr, "[idisk] node %08llx is iDisk\n", (u64)c->gpr[3]);
        hook_skip(1);
    }
}

/* NetAuth: connecting to a server, its shares and mounting them (the Open window's SHARED servers, Connect As,
   NWNodeResolve) through this Mac's NetAuth. OSServices' private NetAuth (NetAuthOpenSessionAsync, ...ConnectToServer,
   ...EnumerateShares, ...Mount, ...CloseSession) runs __NetAuth*Sync on a worker; each asked 10.6's NetAuthAgent over
   MIG (com.apple.netauth.useragent - NA_Proxy_OpenSession and the like), which today's Mac does not have
   (com.apple.netauth.user.auth speaks another version), so a server's shares never came. Today's NetAuth.framework has
   the same calls as NA*Sync, with the same arguments (its connection made by NAOpenSessionSync): the guest's
   __NetAuth*Sync are answered here with them - URLs, strings and dictionaries converted, the guest's connection kept
   with this Mac's. Its UI (authentication, the share picker) is this Mac's NetAuthAgent's. PPCX_NO_NETAUTH=1: the
   guest's own, as before. PPCX_SVCLOG: each call. Probes nwsq / nwrq in ~/utit on the SL Mac (need a server). */
typedef int (*na_open_t)(CFURLRef, CFDictionaryRef, CFDictionaryRef *, CFTypeRef *);
typedef int (*na_enum_t)(CFTypeRef, CFDictionaryRef, CFDictionaryRef *);
typedef int (*na_mount_t)(CFTypeRef, CFStringRef, CFStringRef, CFDictionaryRef, CFDictionaryRef *);
typedef int (*na_close_t)(CFTypeRef);
typedef int (*na_connect_t)(CFURLRef, CFStringRef, CFDictionaryRef, CFDictionaryRef, CFDictionaryRef *);

static struct {
    na_open_t open;
    na_enum_t enumerate;
    na_mount_t mount;
    na_close_t close;
    na_connect_t connect;
    int tried;
} g_na;

static struct {
    ga_t g;
    CFTypeRef h;
} g_naconn[64];

static pthread_mutex_t g_naconn_mx = PTHREAD_MUTEX_INITIALIZER;

int svc_netauth_on(void) {
    return !getenv("PPCX_NO_NETAUTH");
}

static int na_load(void) {
    if (!g_na.tried) {
        void *h = dlopen("/System/Library/PrivateFrameworks/NetAuth.framework/NetAuth", RTLD_LAZY);
        g_na.tried = 1;
        if (h) {
            g_na.open = (na_open_t)dlsym(h, "NAOpenSessionSync");
            g_na.enumerate = (na_enum_t)dlsym(h, "NAEnumerateSharesSync");
            g_na.mount = (na_mount_t)dlsym(h, "NAMountSync");
            g_na.close = (na_close_t)dlsym(h, "NACloseSessionSync");
            g_na.connect = (na_connect_t)dlsym(h, "NAConnectToServerSync");
        }
    }
    return g_na.open && g_na.enumerate && g_na.mount && g_na.close && g_na.connect;
}

static CFTypeRef na_host(ga_t g) {
    CFTypeRef h = 0;
    int i;
    pthread_mutex_lock(&g_naconn_mx);
    for (i = 0; i < 64; i++)
        if (g_naconn[i].g == g) {
            h = g_naconn[i].h;
            break;
        }
    pthread_mutex_unlock(&g_naconn_mx);
    return h;
}

static void na_keep(ga_t g, CFTypeRef h) {
    int i;
    pthread_mutex_lock(&g_naconn_mx);
    for (i = 0; i < 64 && g_naconn[i].g; i++);
    if (i < 64) {
        g_naconn[i].g = g;
        g_naconn[i].h = h;
    } else
        CFRelease(h);
    pthread_mutex_unlock(&g_naconn_mx);
}

static CFTypeRef na_drop(ga_t g) {
    CFTypeRef h = 0;
    int i;
    pthread_mutex_lock(&g_naconn_mx);
    for (i = 0; i < 64; i++)
        if (g_naconn[i].g == g) {
            h = g_naconn[i].h;
            g_naconn[i].g = 0;
            g_naconn[i].h = 0;
            break;
        }
    pthread_mutex_unlock(&g_naconn_mx);
    return h;
}

static CFDictionaryRef na_dict(cpu_t *c, ga_t g) {
    CFPropertyListRef d = nplist(c, g);
    if (d && CFGetTypeID(d) != CFDictionaryGetTypeID()) {
        CFRelease(d);
        d = 0;
    }
    return (CFDictionaryRef)d;
}

static void na_out(cpu_t *c, ga_t out, CFDictionaryRef d) {
    if (out && mem_mapped(out, WSZ)) stp(out, d ? gplist(c, d) : 0);
    if (d) CFRelease(d);
}

static void na_log(const char *what, int e) {
    if (getenv("PPCX_SVCLOG")) fprintf(stderr, "[netauth] %s -> %d\n", what, e);
}

void svc_na_open(cpu_t *c) { /* __NetAuthOpenSessionSync(conn, url, openOptions, CFDictionaryRef *sessionInfo) */
    CFURLRef u = 0;
    CFDictionaryRef o, info = 0;
    CFTypeRef h = 0;
    int e, ld = na_load();
    if (ld && c->gpr[3]) u = native_url(c, ga_of(c->gpr[4]));
    if (getenv("PPCX_SVCLOG"))
        fprintf(stderr, "[netauth] OpenSession: NetAuth %s, url %s\n", ld ? "loaded" : "missing", u ? "ok" : "none");
    if (!u) return;
    o = na_dict(c, ga_of(c->gpr[5]));
    if (getenv("PPCX_SVCLOG") && o) {
        CFStringRef d = CFCopyDescription(o);
        char t[512] = "";
        if (d) {
            CFStringGetCString(d, t, sizeof t, kCFStringEncodingUTF8);
            CFRelease(d);
        }
        fprintf(stderr, "[netauth] OpenSession options %s\n", t);
    }
    e = g_na.open(u, o, &info, &h);
    if (!e && h) {
        CFTypeRef old = na_drop(ga_of(c->gpr[3]));
        if (old) {
            g_na.close(old);
            CFRelease(old);
        }
        na_keep(ga_of(c->gpr[3]), h);
    } else if (h)
        CFRelease(h);
    na_out(c, ga_of(c->gpr[6]), info);
    CFRelease(u);
    if (o) CFRelease(o);
    na_log("OpenSession", e);
    hook_skip((u32)e);
}

void svc_na_enum(cpu_t *c) { /* __NetAuthEnumerateSharesSync(conn, options, CFDictionaryRef *shares) */
    CFTypeRef h = na_host(ga_of(c->gpr[3]));
    CFDictionaryRef o, sh = 0;
    int e;
    if (!na_load()) return;
    if (!h) {
        hook_skip((u32)EINVAL);
        return;
    }
    o = na_dict(c, ga_of(c->gpr[4]));
    e = g_na.enumerate(h, o, &sh);
    if (getenv("PPCX_SVCLOG") && sh) fprintf(stderr, "[netauth] %ld shares\n", (long)CFDictionaryGetCount(sh));
    na_out(c, ga_of(c->gpr[5]), sh);
    if (o) CFRelease(o);
    na_log("EnumerateShares", e);
    hook_skip((u32)e);
}

void svc_na_mount(cpu_t *c) { /* __NetAuthMountSync(conn, share, mountpoint, options, CFDictionaryRef *mountInfo) */
    CFTypeRef h = na_host(ga_of(c->gpr[3]));
    CFStringRef sh, mp;
    CFDictionaryRef o, info = 0;
    int e;
    if (!na_load()) return;
    if (!h) {
        hook_skip((u32)EINVAL);
        return;
    }
    sh = native_cfstring(c, ga_of(c->gpr[4]));
    mp = native_cfstring(c, ga_of(c->gpr[5]));
    o = na_dict(c, ga_of(c->gpr[6]));
    e = g_na.mount(h, sh, mp, o, &info);
    na_out(c, ga_of(c->gpr[7]), info);
    if (sh) CFRelease(sh);
    if (mp) CFRelease(mp);
    if (o) CFRelease(o);
    na_log("Mount", e);
    hook_skip((u32)e);
}

void svc_na_close(cpu_t *c) { /* __NetAuthCloseSessionSync(conn) */
    CFTypeRef h;
    int e = 0;
    if (!na_load()) return;
    if ((h = na_drop(ga_of(c->gpr[3])))) {
        e = g_na.close(h);
        CFRelease(h);
    }
    na_log("CloseSession", e);
    hook_skip((u32)e);
}

/* __NetAuthConnectToServerSync(conn, url, mountpoint, openOptions, mountOptions, CFDictionaryRef *info) */
void svc_na_connect(cpu_t *c) {
    CFURLRef u;
    CFStringRef mp;
    CFDictionaryRef oo, mo, info = 0;
    int e;
    if (!na_load() || !(u = native_url(c, ga_of(c->gpr[4])))) return;
    mp = native_cfstring(c, ga_of(c->gpr[5]));
    oo = na_dict(c, ga_of(c->gpr[6]));
    mo = na_dict(c, ga_of(c->gpr[7]));
    e = g_na.connect(u, mp, oo, mo, &info);
    na_out(c, ga_of(c->gpr[8]), info);
    CFRelease(u);
    if (mp) CFRelease(mp);
    if (oo) CFRelease(oo);
    if (mo) CFRelease(mo);
    na_log("ConnectToServer", e);
    hook_skip((u32)e);
}

/* iCloud Drive's folder by the name today's Finder gives it: _LSCopyDisplayNameForRefInfo(refinfo, CFStringRef *),
   which DesktopServicesPriv names items with (the Open window's folder menu said "com~apple~CloudDocs"). */
static __thread ga_t t_lsdn_out;

void svc_lsdn_fix(cpu_t *c) {
    t_lsdn_out = ga_of(c->gpr[4]);
}

void svc_lsdn_ret(cpu_t *c, ga_t a0) {
    ga_t o = t_lsdn_out, gs, g;
    CFStringRef n;
    (void)a0;
    t_lsdn_out = 0;
    if (c->gpr[3] || !o || !mem_mapped(o, WSZ) || !(gs = ldp(o)) || !(n = guest_cfstring_native(c, gs))) return;
    if (CFEqual(n, CFSTR("com~apple~CloudDocs")) && (g = guest_cf_from_native(c, CFSTR("iCloud Drive")))) {
        stp(o, g);
        guest_cf_release(c, gs);
    }
    CFRelease(n);
}

/* MDItemCopyCFURL for an item that this Mac's Spotlight found. */
void svc_md_itemurl(cpu_t *c) {
    static u32 fu;
    char p[PATH_MAX];
    u32 m, b;
    ga_t a[4];
    struct stat st;
    char hp[PATH_MAX + 200];
    if (!md_itempath(c, ga_of(c->gpr[3]), p, sizeof p)) return;
    if (!fu) fu = guest_sym("CoreFoundation", "_CFURLCreateFromFileSystemRepresentation");
    if (!fu) return;
    sys_path(p, hp, sizeof hp);
    m = guest_scratch_mark();
    b = guest_scratch((u32)strlen(p) + 1);
    if (!b) {
        guest_scratch_release(m);
        return;
    }
    mem_copyout(b, p, (u32)strlen(p) + 1);
    a[0] = 0;
    a[1] = b;
    a[2] = ga_of(strlen(p));
    a[3] = !stat(hp, &st) && S_ISDIR(st.st_mode);
    {
        ga_t r = guest_call(c, fu, 4, a);
        guest_scratch_release(m);
        hook_skip(r);
    }
}

/* (for snd.c) */
CFURLRef svc_native_url(cpu_t *c, ga_t g) {
    return native_url(c, g);
}

/* Apple Help: AHRegisterHelpBook(const FSRef *) / AHRegisterHelpBookWithURL(CFURLRef) registered the book with
   the guest's Help only, and AHGotoPage, AHLookupAnchor, AHSearch and the Help menu hand "help:" URLs to this
   Mac's Help (the Tips window), which knew no such book: a blank window. Registered with this Mac's Help too
   (which shows those old books: Pages '09 Help). PPCX_NO_AHREG=1: the guest's alone. */
OSStatus AHRegisterHelpBookWithURL(CFURLRef); /* (Carbon Help) */

int svc_ahreg_on(void) {
    return !getenv("PPCX_NO_AHREG");
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static void ahreg(CFURLRef u) {
    OSStatus e = u ? AHRegisterHelpBookWithURL(u) : -50;
    if (getenv("PPCX_LSTRACE")) {
        char b[1024] = "";
        if (u) CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b);
        fprintf(stderr, "[help] registered with this Mac's Help: %s -> %d\n", b, (int)e);
    }
}

void svc_ahreg_fsref_fix(cpu_t *c) {
    CFURLRef u = c->gpr[3] ? lsa_guest_fsref_url(c, ga_of(c->gpr[3])) : NULL;
    ahreg(u);
    if (u) CFRelease(u);
}

void svc_ahreg_url_fix(cpu_t *c) {
    CFURLRef u = c->gpr[3] ? native_url(c, ga_of(c->gpr[3])) : NULL;
    ahreg(u);
    if (u) CFRelease(u);
}

#pragma clang diagnostic pop

/* ...and before any Help "go" call (AHGotoPage, AHGotoMainTOC, AHSearch, AHLookupAnchor, AHGotoApplicationHelp),
   the application's own bundle, once: Cocoa's Help menu (NSHelpManager) registers its book with the guest's Help
   through Help's own BookRegistration, not AHRegisterHelpBook (Pages '09: Help > Pages Help). */
void svc_ahgo_fix(cpu_t *c) {
    static int done;
    ga_t mb, gu;
    CFURLRef u;
    if (done) return;
    done = 1;
    if (!(mb = CF(CFBundleGetMainBundle, 0, 0, 0, 0, 0)) || !(gu = CF(CFBundleCopyBundleURL, 1, mb, 0, 0, 0))) return;
    u = native_url(c, gu);
    guest_cf_release(c, gu);
    if (u) {
        char b[1024] = "";
        size_t n;
        CFURLGetFileSystemRepresentation(u, true, (UInt8 *)b, sizeof b);
        n = strlen(b);
        if (n > 4 && !strcmp(b + n - 4, ".app")) ahreg(u); /* (a bundled application; not a bare tool) */
        CFRelease(u);
    }
}

/* CGWindowList (10.5): CGWindowListCopyWindowInfo, CGWindowListCreate, CGWindowListCreateDescriptionFromArray,
   CGWindowListCreateImage and ...FromArray. The guest's CoreGraphics asks its own window server, which is not
   there ("Window Server is not available": NULL): screenshot and window-picker features found no windows
   (tests/ppc/cgq). This Mac answers: window dictionaries as guest property lists, window ID arrays as guest
   arrays of numbers (CFArrayCreate with NULL callbacks, as CG makes them), images at 1x (nominal resolution,
   as a 10.5 app expects) through PNG. A CGRect argument comes in r3-r6 (Darwin PowerPC: a struct by value in
   GPRs). PPCX_NO_CGWINLIST=1: the guest's own. */

int svc_cgwl_on(void) {
    return !getenv("PPCX_NO_CGWINLIST");
}

static int cgwl_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_CGWLTRACE") != NULL;
    return v;
}

static ga_t cgwl_ids_guest(cpu_t *c, CFArrayRef ids) { /* a guest CFArray of CGWindowIDs (no callbacks) */
    CFIndex i, n = ids ? CFArrayGetCount(ids) : 0;
    ga_t buf = g_malloc(c, (u32)(n ? n : 1) * WSZ), r;
    if (!buf) return 0;
    for (i = 0; i < n; i++) stl(buf + WSZ * (u32)i, ga_of((uintptr_t)CFArrayGetValueAtIndex(ids, i)));
    r = CF(CFArrayCreate, 4, 0, buf, gint((u32)n), 0);
    g_free(c, buf);
    return r;
}

static CFArrayRef cgwl_ids_native(cpu_t *c, ga_t ga) { /* the other way */
    u32 n, i;
    CFMutableArrayRef a;
    if (!ga) return NULL;
    n = CF(CFArrayGetCount, 1, ga, 0, 0, 0);
    if (n > 100000) return NULL;
    a = CFArrayCreateMutable(NULL, n, NULL);
    for (i = 0; i < n; i++) CFArrayAppendValue(a, (const void *)(uintptr_t)CF(CFArrayGetValueAtIndex, 2, ga, i, 0, 0));
    return a;
}

static ga_t cgwl_gimage(cpu_t *c, CGImageRef im) { /* a host image as a guest CGImage, through PNG */
    CFMutableDataRef d;
    CGImageDestinationRef dst;
    ga_t gd, prov, r = 0;
    if (!im || !(d = CFDataCreateMutable(NULL, 0))) return 0;
    if ((dst = CGImageDestinationCreateWithData(d, CFSTR("public.png"), 1, NULL))) {
        CGImageDestinationAddImage(dst, im, NULL);
        CGImageDestinationFinalize(dst);
        CFRelease(dst);
    }
    if (CFDataGetLength(d) && (gd = gcfdata(c, CFDataGetBytePtr(d), (u32)CFDataGetLength(d)))) {
        static u32 fprov, fpng;
        if (!fprov) {
            fprov = guest_sym("CoreGraphics", "_CGDataProviderCreateWithCFData");
            fpng = guest_sym("CoreGraphics", "_CGImageCreateWithPNGDataProvider");
        }
        if (fprov && fpng) {
            ga_t a[4] = {gd};
            prov = guest_call(c, fprov, 1, a);
            if (prov) {
                a[0] = prov;
                a[1] = 0;
                a[2] = 1;
                a[3] = 0;
                r = guest_call(c, fpng, 4, a);
                a[0] = prov;
                {
                    static u32 frel;
                    if (!frel) frel = guest_sym("CoreGraphics", "_CGDataProviderRelease");
                    if (frel) guest_call(c, frel, 1, a);
                }
            }
        }
        guest_cf_release(c, gd);
    }
    CFRelease(d);
    return r;
}

static CGRect cgwl_rect(cpu_t *c, int r0) {
    /* (64-bit: four doubles, f1-f4; the registers r3-r6 are passed over) */
    double f[4];
    int k;
    for (k = 0; k < 4; k++) f[k] = WSZ == 8 ? u2d(c->fpr[1 + k]) : cgf_reg(c->gpr[r0 + k]);
    return CGRectMake(f[0], f[1], f[2], f[3]);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* CoreDock window minimize / restore and Hide Others / Show All (Issue #3):
   10.6 HIServices sends obsolete 10.6 Mach messages (e.g. 96507) to com.apple.dock.server
   which modern macOS Dock ignores, leaving minimized windows visible and unresponsive.
   Bridge CoreDockMinimize/Restore and _HideOtherApplications/_ShowAllApplications directly
   to host HIServices. PPCX_NO_COREDOCK=1 disables. */
int svc_coredock_on(void) {
    return !getenv("PPCX_NO_COREDOCK");
}

static void *cd_hiserv(const char *sym) {
    static void *h;
    if (!h)
        h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/Frameworks/HIServices.framework/HIServices",
            RTLD_LAZY);
    return h ? dlsym(h, sym) : NULL;
}

extern void cgs_win_minimized(ga_t wid, int state);

void svc_cd_min_title(cpu_t *c) {
    int (*fn)(u32, CFStringRef) = cd_hiserv("CoreDockMinimizeItemWithTitle");
    ga_t wid = ga_of(c->gpr[3]);
    CFStringRef title = c->gpr[4] ? native_cfstring(c, ga_of(c->gpr[4])) : NULL;
    int r = fn ? fn(wid, title) : -50;
    if (!r) cgs_win_minimized(wid, 1);
    if (title) CFRelease(title);
    hook_skip((u32)r);
}

void svc_cd_min_title_async(cpu_t *c) {
    int (*fn)(u32, CFStringRef) = cd_hiserv("CoreDockMinimizeItemWithTitleAsync");
    ga_t wid = ga_of(c->gpr[3]);
    CFStringRef title = c->gpr[4] ? native_cfstring(c, ga_of(c->gpr[4])) : NULL;
    int r = fn ? fn(wid, title) : -50;
    if (!r) cgs_win_minimized(wid, 1);
    if (title) CFRelease(title);
    hook_skip((u32)r);
}

void svc_cd_restore(cpu_t *c) {
    int (*fn)(u32) = cd_hiserv("CoreDockRestoreItem");
    if (fn) fn(c->gpr[3]);
    cgs_win_minimized(ga_of(c->gpr[3]), 0);
    hook_skip(0);
}

void svc_cd_restore_async(cpu_t *c) {
    int (*fn)(u32) = cd_hiserv("CoreDockRestoreItemAsync");
    if (fn) fn(c->gpr[3]);
    cgs_win_minimized(ga_of(c->gpr[3]), 0);
    hook_skip(0);
}

void svc_cd_restore_order(cpu_t *c) {
    int (*fn)(u32, int, u32) = cd_hiserv("CoreDockRestoreItemWithOrder");
    if (fn) fn(c->gpr[3], (int)c->gpr[4], c->gpr[5]);
    cgs_win_minimized(ga_of(c->gpr[3]), 0);
    hook_skip(0);
}

void svc_cd_restore_order_async(cpu_t *c) {
    int (*fn)(u32, int, u32) = cd_hiserv("CoreDockRestoreItemWithOrderAsync");
    if (fn) fn(c->gpr[3], (int)c->gpr[4], c->gpr[5]);
    cgs_win_minimized(ga_of(c->gpr[3]), 0);
    hook_skip(0);
}

static void *hideothers_thr(void *arg) {
    int show_all = (int)(intptr_t)arg;
    int (*fn)(void) = cd_hiserv(show_all ? "_ShowAllApplications" : "_HideOtherApplications");
    if (fn) fn();
    return 0;
}

void svc_hide_others(cpu_t *c) {
    pthread_t th;
    (void)c;
    if (!pthread_create(&th, 0, hideothers_thr, (void *)0)) pthread_detach(th);
    hook_skip(0);
}

void svc_show_all(cpu_t *c) {
    extern void cgs_app_hide(int);
    pthread_t th;
    (void)c;
    cgs_app_hide(0);
    if (!pthread_create(&th, 0, hideothers_thr, (void *)1)) pthread_detach(th);
    hook_skip(0);
}

/* Snow Leopard's CoreFP.framework has no PPC slice, so QuickTime's AMF DRM helper fails to
   initialize FairPlay (-42404, truncated to +23132 / 0x5a5c) even on unencrypted movies when
   callers query ('drm ', 'chlg'), breaking iDVD movie import & slideshow encoding.
   Return an empty CFArray (0 DRM challenges). PPCX_NO_QTDRM=1 disables. */
int svc_qtdrm_on(void) {
    return !getenv("PPCX_NO_QTDRM");
}

void svc_qtdrm_propinfo(cpu_t *c) {
    if (c->gpr[4] != 0x64726d20u || c->gpr[5] != 0x63686c67u) return;
    if (c->gpr[6] && mem_mapped(c->gpr[6], 4)) st32(c->gpr[6], 0x63666172u); /* 'cfar' */
    if (c->gpr[7] && mem_mapped(c->gpr[7], 4)) st32(c->gpr[7], 4);
    if (c->gpr[8] && mem_mapped(c->gpr[8], 4)) st32(c->gpr[8], 0x8); /* CanGetNow */
    hook_skip(0);
}

void svc_qtdrm_prop(cpu_t *c) {
    ga_t out = ga_of(c->gpr[7]), outsz = ga_of(c->gpr[8]);
    u32 arr;
    if (c->gpr[4] != 0x64726d20u || c->gpr[5] != 0x63686c67u) return;
    if (c->gpr[6] < 4 || !out || !mem_mapped(out, 4)) {
        hook_skip((u32)-50);
        return;
    }
    arr = CF(CFArrayCreate, 4, 0, 0, 0, 0);
    st32(out, arr);
    if (outsz && mem_mapped(outsz, 4)) st32(outsz, 4);
    hook_skip(0);
}

void svc_cgwl_info(cpu_t *c) { /* CFArrayRef CGWindowListCopyWindowInfo(option, relativeToWindow) */
    CFArrayRef a = CGWindowListCopyWindowInfo((CGWindowListOption)c->gpr[3], (CGWindowID)c->gpr[4]);
    ga_t g = a ? guest_cf_from_native(c, a) : 0;
    if (cgwl_log())
        fprintf(stderr, "[cgwl] CopyWindowInfo(%llx, %llu) -> %ld windows\n", (u64)c->gpr[3], (u64)c->gpr[4],
            a ? (long)CFArrayGetCount(a) : -1L);
    if (a) CFRelease(a);
    hook_skip(g);
}

void svc_cgwl_create(cpu_t *c) { /* CFArrayRef CGWindowListCreate(option, relativeToWindow) */
    CFArrayRef a = CGWindowListCreate((CGWindowListOption)c->gpr[3], (CGWindowID)c->gpr[4]);
    ga_t g = a ? cgwl_ids_guest(c, a) : 0;
    if (a) CFRelease(a);
    hook_skip(g);
}

void svc_cgwl_desc(cpu_t *c) { /* CFArrayRef CGWindowListCreateDescriptionFromArray(CFArrayRef windowArray) */
    CFArrayRef ids = cgwl_ids_native(c, ga_of(c->gpr[3])), a = ids ? CGWindowListCreateDescriptionFromArray(ids) : NULL;
    ga_t g = a ? guest_cf_from_native(c, a) : 0;
    if (a) CFRelease(a);
    if (ids) CFRelease(ids);
    hook_skip(g);
}

void svc_cgwl_image(cpu_t *c) { /* CGImageRef CGWindowListCreateImage(CGRect, option, windowID, imageOption) */
    CGRect r = cgwl_rect(c, 3);
    u32 io = c->gpr[9];
    CGImageRef im;
    ga_t g;
    if (!(io & kCGWindowImageBestResolution)) io |= kCGWindowImageNominalResolution;
    im = CGWindowListCreateImage(r, (CGWindowListOption)c->gpr[7], (CGWindowID)c->gpr[8], (CGWindowImageOption)io);
    g = cgwl_gimage(c, im);
    if (cgwl_log())
        fprintf(stderr, "[cgwl] CreateImage((%g,%g %gx%g), %llx, %llu, %llx) -> %zux%zu\n", r.origin.x, r.origin.y,
            r.size.width, r.size.height, (u64)c->gpr[7], (u64)c->gpr[8], (u64)c->gpr[9], im ? CGImageGetWidth(im) : 0,
            im ? CGImageGetHeight(im) : 0);
    if (im) CGImageRelease(im);
    hook_skip(g);
}

/* ---- Quick Look thumbnails: 10.6's QuickLook makes them in quicklookd, which it starts from its own Resources -
   an Intel-only program (x86_64 / i386), as are the generators it loads: nothing in the guest can make one, and
   QLThumbnailImageCreate answered NULL (the Open window's preview of a text file stayed empty). The thumbnail comes
   from this Mac's Quick Look (its generators: text, PDF, Office, pictures, movies...), handed back as a guest
   CGImage. The options' IconMode is passed on. PPCX_NO_QLBRIDGE=1: as before; PPCX_QLLOG=1 logs each one. ---- */

int svc_ql_on(void) {
    return !getenv("PPCX_NO_QLBRIDGE");
}

/* the guest CGImage, or 0 */
static ga_t ql_host_thumb(cpu_t *c, ga_t gurl, float w, float h, ga_t opts, size_t *iw, size_t *ih) {
    static CGImageRef (*f)(CFAllocatorRef, CFURLRef, CGSize, CFDictionaryRef);
    static CFStringRef *iconkey;
    static ga_t gkey, gtrue;
    u32 m, b;
    char gpth[PATH_MAX], hp[PATH_MAX + 200];
    CFURLRef u = NULL;
    CGImageRef im = NULL;
    ga_t g = 0;
    int icon = 0;
    if (!f) {
        void *hq = dlopen("/System/Library/Frameworks/QuickLook.framework/QuickLook", RTLD_LAZY);
        if (hq) {
            *(void **)&f = dlsym(hq, "QLThumbnailImageCreate");
            iconkey = (CFStringRef *)dlsym(hq, "kQLThumbnailOptionIconModeKey");
        }
        {
            u32 k = guest_sym("QuickLook", "_kQLThumbnailOptionIconModeKey"),
                t = guest_sym("CoreFoundation", "_kCFBooleanTrue");
            gkey = k && mem_mapped(k, WSZ) ? ldp(k) : 0;
            gtrue = t && mem_mapped(t, WSZ) ? ldp(t) : 0;
        }
    }
    if (!f || !gurl) return 0;
    m = guest_scratch_mark();
    b = guest_scratch(PATH_MAX);
    if (!b || !(CF(CFURLGetFileSystemRepresentation, 4, gurl, 1, b, PATH_MAX - 1) & 0xff)) {
        guest_scratch_release(m);
        return 0;
    }
    mem_copyin(gpth, b, sizeof gpth - 1);
    gpth[sizeof gpth - 1] = 0;
    guest_scratch_release(m);
    sys_path(gpth, hp, sizeof hp);
    if (opts && gkey && gtrue && CF(CFDictionaryGetValue, 2, opts, gkey, 0, 0) == gtrue) icon = 1;
    if ((u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), false))) {
        CFDictionaryRef no = NULL;
        if (icon && iconkey && *iconkey) {
            const void *k[1] = {*iconkey}, *v[1] = {kCFBooleanTrue};
            no = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        }
        im = f(NULL, u, CGSizeMake(w, h), no);
        if (no) CFRelease(no);
        CFRelease(u);
    }
    if (im) {
        g = cgwl_gimage(c, im);
        if (iw) *iw = CGImageGetWidth(im);
        if (ih) *ih = CGImageGetHeight(im);
    }
    if (getenv("PPCX_QLLOG"))
        fprintf(stderr, "[ql] thumbnail of %s (%gx%g%s) -> %zux%zu\n", hp, w, h, icon ? ", icon" : "",
            im ? CGImageGetWidth(im) : 0, im ? CGImageGetHeight(im) : 0);
    if (im) CGImageRelease(im);
    return g;
}

/* CGImageRef QLThumbnailImageCreate(alloc, CFURLRef, CGSize (r5, r6), CFDictionaryRef options) */
void svc_ql_thumb(cpu_t *c) {
    float w, h;
    ga_t g;
    w = (float)cgf_reg(c->gpr[5]);
    h = (float)cgf_reg(c->gpr[6]);
    if (!c->gpr[4]) return;
    g = ql_host_thumb(c, ga_of(c->gpr[4]), w, h, ga_of(c->gpr[7]), 0, 0);
    hook_skip(g);
}

/* The object form, as QuickLookUI (the Open window's preview column) uses it: QLThumbnailCreate(alloc, url, CGSize,
   options), then QLThumbnailCopyImage on another thread, which waits for quicklookd's answer - for good here.
   Each thumbnail's URL and size are noted at its creation; a CopyImage that finds none makes it as above. */
static struct {
    ga_t th, url;
    float w, h;
    int icon;
    size_t iw, ih;
} g_qlt[32];

static int g_qlt_n;
static pthread_mutex_t g_qlt_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread ga_t t_qlt_url;
static __thread u32 t_qlt_opts;
static __thread float t_qlt_w, t_qlt_h;

void svc_qlt_create(cpu_t *c) {
    t_qlt_url = ga_of(c->gpr[4]);
    t_qlt_w = (float)cgf_reg(c->gpr[5]);
    t_qlt_h = (float)cgf_reg(c->gpr[6]);
    t_qlt_opts = c->gpr[7];
}

void svc_qlt_create_ret(cpu_t *c, ga_t a0) {
    ga_t th = ga_of(c->gpr[3]);
    int k;
    (void)a0;
    if (!th || !t_qlt_url) return;
    CF(CFRetain, 1, t_qlt_url, 0, 0, 0);
    pthread_mutex_lock(&g_qlt_mu);
    /* a released thumbnail's address again: its file is not meant */
    for (k = 0; k < 32; k++)
        if (g_qlt[k].th == th) g_qlt[k].th = 0;
    k = g_qlt_n++ % 32;
    if (g_qlt[k].url) {
        ga_t old = g_qlt[k].url;
        g_qlt[k].url = 0;
        pthread_mutex_unlock(&g_qlt_mu);
        guest_cf_release(c, old);
        pthread_mutex_lock(&g_qlt_mu);
    }
    g_qlt[k].th = th;
    g_qlt[k].url = t_qlt_url;
    g_qlt[k].w = t_qlt_w;
    g_qlt[k].h = t_qlt_h;
    pthread_mutex_unlock(&g_qlt_mu);
    c->gpr[3] = th;
}

void svc_qlt_copy(cpu_t *c) { /* QLThumbnailCopyImage(QLThumbnailRef) -> CGImageRef */
    ga_t th = ga_of(c->gpr[3]), url = 0, g;
    float w = 0, h = 0;
    int k;
    if (!th) return;
    pthread_mutex_lock(&g_qlt_mu);
    for (k = 0; k < 32; k++)
        if (g_qlt[k].th == th && g_qlt[k].url) {
            url = g_qlt[k].url;
            w = g_qlt[k].w;
            h = g_qlt[k].h;
            CF(CFRetain, 1, url, 0, 0, 0);
            break;
        }
    pthread_mutex_unlock(&g_qlt_mu);
    if (!url) return; /* (not one we know: the guest's own) */
    /* (answered before the guest's: its CopyImage waits for quicklookd's answer, for good) */
    {
        size_t iw = 0, ih = 0;
        g = ql_host_thumb(c, url, w, h, 0, &iw, &ih); /* (its options may be gone by now) */
        pthread_mutex_lock(&g_qlt_mu);
        for (k = 0; k < 32; k++)
            if (g_qlt[k].th == th) {
                g_qlt[k].iw = iw;
                g_qlt[k].ih = ih;
                break;
            }
        pthread_mutex_unlock(&g_qlt_mu);
    }
    guest_cf_release(c, url);
    hook_skip(g);
}

/* _QLThumbnailGetContentRect(CGRect *result, QLThumbnailRef): where in the image the thumbnail is - QuickLookUI
   places the image so; quicklookd's computation sets it, zero here: the preview column stayed blank. The whole
   image. */
void svc_qlt_rect(cpu_t *c) {
    ga_t out = ga_of(c->gpr[3]), th = ga_of(c->gpr[WSZ == 8 ? 3 : 4]);
    size_t iw = 0, ih = 0;
    int k;
    pthread_mutex_lock(&g_qlt_mu);
    for (k = 0; k < 32; k++)
        if (g_qlt[k].th == th) {
            iw = g_qlt[k].iw;
            ih = g_qlt[k].ih;
            break;
        }
    pthread_mutex_unlock(&g_qlt_mu);
    if (!iw || !ih || !out) return;
    /* (four doubles come back in f1-f4) */
    if (WSZ == 8) {
        c->fpr[1] = c->fpr[2] = 0;
        c->fpr[3] = d2u((double)iw);
        c->fpr[4] = d2u((double)ih);
        hook_skip(0);
        return;
    }
    {
        float r[4] = {0, 0, (float)iw, (float)ih};
        int i;
        for (i = 0; i < 4; i++) {
            u32 v;
            memcpy(&v, &r[i], 4);
            st32(out + 4 * (u32)i, v);
        }
    }
    hook_skip(out);
}

/* CGImageRef CGWindowListCreateImageFromArray(CGRect, CFArrayRef windowArray, imageOption) */
void svc_cgwl_imagearr(cpu_t *c) {
    CGRect r = cgwl_rect(c, 3);
    u32 io = c->gpr[8];
    CFArrayRef ids = cgwl_ids_native(c, ga_of(c->gpr[7]));
    CGImageRef im = NULL;
    ga_t g;
    if (!(io & kCGWindowImageBestResolution)) io |= kCGWindowImageNominalResolution;
    if (ids) {
        im = CGWindowListCreateImageFromArray(r, ids, (CGWindowImageOption)io);
        CFRelease(ids);
    }
    g = cgwl_gimage(c, im);
    if (im) CGImageRelease(im);
    hook_skip(g);
}

#pragma clang diagnostic pop

/* Image formats newer than 10.6 (HEIC/HEIF from phones, AVIF, WebP): the guest's ImageIO knows none
   (CGImageSource with no type and no images; NSImage nil: tests/ppc/ifq). When a guest CGImageSource
   (from a URL, data or a data provider) has no type, this Mac reads it, and if it can, the guest gets a source
   of the same images as TIFF (CGImageDestinationAddImageFromSource: lossless, with their properties -
   orientation, EXIF). CGImageSourceCopyTypeIdentifiers lists those types too. PPCX_NO_IMGXCODE=1: as before. */
int svc_imgx_on(void) {
    return !getenv("PPCX_NO_IMGXCODE");
}

/* (each function its own argument slot: the guest's CGImageSourceCreateWithURL calls ...GetTypeWithExtension
   inside, and one slot for all gave the outer hook the extension as its URL: an exception) */
static __thread ga_t t_imgx_a[8][2];
#define IMGX_FIX(k)                  \
    void svc_imgx_fix##k(cpu_t *c) { \
        t_imgx_a[k][0] = c->gpr[3];  \
        t_imgx_a[k][1] = c->gpr[4];  \
    }

IMGX_FIX(0)
IMGX_FIX(1)
IMGX_FIX(2)
IMGX_FIX(3)
IMGX_FIX(4)
IMGX_FIX(5)
IMGX_FIX(6)

static int imgx_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_IMGXTRACE") != NULL;
    return v;
}

/* After a guest CGImageSource function failed: the picture hs, read by this Mac, goes to the guest as a TIFF, and
   its image source is the result. Releases hs. */
static void imgx_replace(cpu_t *c, CGImageSourceRef hs, const char *from, ga_t gopts) {
    static u32 ftype, fmk, fcnt;
    ga_t g = ga_of(c->gpr[3]), gd, ng, a[2];
    CFMutableDataRef d;
    CGImageDestinationRef dst;
    size_t n, i;
    CFStringRef ht;
    if (!hs) return;
    ht = CGImageSourceGetType(hs);
    n = CGImageSourceGetCount(hs);
    if (!ht || !n) {
        CFRelease(hs);
        return;
    }
    if (!ftype) {
        ftype = guest_sym("ImageIO", "_CGImageSourceGetType");
        fmk = guest_sym("ImageIO", "_CGImageSourceCreateWithData");
        fcnt = guest_sym("ImageIO", "_CGImageSourceGetCount");
    }
    if (!ftype || !fmk) {
        CFRelease(hs);
        return;
    }
    if (n > 64) n = 64;
    d = CFDataCreateMutable(NULL, 0);
    if ((dst = CGImageDestinationCreateWithData(d, CFSTR("public.tiff"), n, NULL))) {
        int lzw = 5;
        CFNumberRef cn = CFNumberCreate(NULL, kCFNumberIntType, &lzw);
        const void *tk[] = {kCGImagePropertyTIFFCompression}, *tv[] = {cn};
        CFDictionaryRef tiff =
            CFDictionaryCreate(NULL, tk, tv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *ok[] = {kCGImagePropertyTIFFDictionary}, *ov[] = {tiff};
        CFDictionaryRef opts =
            CFDictionaryCreate(NULL, ok, ov, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        for (i = 0; i < n; i++) CGImageDestinationAddImageFromSource(dst, hs, i, opts);
        if (!CGImageDestinationFinalize(dst)) CFDataSetLength(d, 0);
        CFRelease(dst);
        CFRelease(opts);
        CFRelease(tiff);
        CFRelease(cn);
    }
    if (imgx_log()) {
        char tb[96] = "";
        CFStringGetCString(ht, tb, sizeof tb, kCFStringEncodingUTF8);
        fprintf(stderr, "[imgx] %s: %s, %zu image(s) -> TIFF %ld bytes\n", from, tb, n, (long)CFDataGetLength(d));
    }
    CFRelease(hs);
    if (!CFDataGetLength(d) || !(gd = gcfdata(c, CFDataGetBytePtr(d), (u32)CFDataGetLength(d)))) {
        CFRelease(d);
        return;
    }
    CFRelease(d);
    a[0] = gd;
    a[1] = gopts;
    ng = guest_call(c, fmk, 2, a);
    guest_cf_release(c, gd);
    if (!ng) return;
    a[0] = ng;
    if (!guest_call(c, ftype, 1, a)) {
        guest_cf_release(c, ng);
        return;
    }
    if (g) guest_cf_release(c, g);
    c->gpr[3] = ng;
}

static int imgx_guest_untyped(cpu_t *c, ga_t g) {
    static u32 ftype;
    ga_t a[1];
    if (!g) return 1;
    if (!ftype) ftype = guest_sym("ImageIO", "_CGImageSourceGetType");
    if (!ftype) return 0;
    a[0] = g;
    return guest_call(c, ftype, 1, a) == 0;
}

void svc_imgx_url_ret(cpu_t *c, ga_t a0) { /* CGImageSourceCreateWithURL(CFURLRef, options) */
    CFURLRef u;
    (void)a0;
    if (!t_imgx_a[0][0] || !imgx_guest_untyped(c, ga_of(c->gpr[3])) || !(u = native_url(c, t_imgx_a[0][0]))) return;
    imgx_replace(c, CGImageSourceCreateWithURL(u, NULL), "url", t_imgx_a[0][1]);
    CFRelease(u);
}

void svc_imgx_data_ret(cpu_t *c, ga_t a0) { /* CGImageSourceCreateWithData(CFDataRef, options) */
    ga_t p, n;
    CFDataRef d;
    (void)a0;
    if (!t_imgx_a[1][0] || !imgx_guest_untyped(c, ga_of(c->gpr[3]))) return;
    p = CF(CFDataGetBytePtr, 1, t_imgx_a[1][0], 0, 0, 0);
    n = CF(CFDataGetLength, 1, t_imgx_a[1][0], 0, 0, 0);
    if (!p || n < 12 || n > 512u << 20 || !mem_mapped(p, n)) return;
    d = CFDataCreate(NULL, GPTR(p), n);
    imgx_replace(c, CGImageSourceCreateWithData(d, NULL), "data", t_imgx_a[1][1]);
    CFRelease(d);
}

/* CGImageSourceCreateWithDataProvider(CGDataProviderRef, options) */
void svc_imgx_prov_ret(cpu_t *c, ga_t a0) {
    static u32 fcopy;
    ga_t gd, p, n, a[1];
    CFDataRef d;
    (void)a0;
    if (!t_imgx_a[2][0] || !imgx_guest_untyped(c, ga_of(c->gpr[3]))) return;
    if (!fcopy) fcopy = guest_sym("CoreGraphics", "_CGDataProviderCopyData");
    if (!fcopy) return;
    a[0] = t_imgx_a[2][0];
    if (!(gd = guest_call(c, fcopy, 1, a))) return;
    p = CF(CFDataGetBytePtr, 1, gd, 0, 0, 0);
    n = CF(CFDataGetLength, 1, gd, 0, 0, 0);
    if (p && n >= 12 && n <= 512u << 20 && mem_mapped(p, n)) {
        d = CFDataCreate(NULL, GPTR(p), n);
        imgx_replace(c, CGImageSourceCreateWithData(d, NULL), "provider", t_imgx_a[2][1]);
        CFRelease(d);
    }
    guest_cf_release(c, gd);
}

/* CFArrayRef CGImageSourceCopyTypeIdentifiers(void): this Mac's extra types added */
void svc_imgx_types_ret(cpu_t *c, ga_t a0) {
    static const char *extra[] = {"public.heic", "public.heif", "public.avif", "org.webmproject.webp"};
    CFArrayRef host = CGImageSourceCopyTypeIdentifiers();
    ga_t m;
    u32 k;
    (void)a0;
    if (!c->gpr[3] || !host) {
        if (host) CFRelease(host);
        return;
    }
    m = CF(CFArrayCreateMutableCopy, 3, 0, 0, c->gpr[3], 0);
    for (k = 0; m && k < 4; k++) {
        CFStringRef t = CFStringCreateWithCString(NULL, extra[k], kCFStringEncodingUTF8);
        ga_t gt;
        if (CFArrayContainsValue(host, CFRangeMake(0, CFArrayGetCount(host)), t) && (gt = guest_cf_from_native(c, t))) {
            if (!CF(CFArrayContainsValue, 4, m, 0, CF(CFArrayGetCount, 1, m, 0, 0, 0), gt))
                CF(CFArrayAppendValue, 2, m, gt, 0, 0);
            /* (gt not released: the copy may not retain its values - WebCore released this array and crashed) */
        }
        CFRelease(t);
    }
    CFRelease(host);
    if (m) c->gpr[3] = m; /* (the original not released: 10.6 hands out its cached array) */
}

/* ...and the type sniffing behind NSImage (+[NSBitmapImageRep canInitWithData:], imageRepClassForFileType:):
   ImageIO's CGImageSourceGetTypeWithData / ...WithDataProvider / ...WithURL / ...WithExtension answered NULL for
   those formats, and CGImageSourceCopyTypeExtensions did not list them. When the guest has no answer, this
   Mac's (only the four types above); the type strings are kept (callers do not release them). */
static const char *g_imgx_types[] = {"public.heic", "public.heif", "public.avif", "org.webmproject.webp"};

static ga_t imgx_gtype(cpu_t *c, CFStringRef t) { /* a kept guest string for one of the four, else 0 */
    static ga_t g[4];
    int k;
    if (!t) return 0;
    for (k = 0; k < 4; k++) {
        CFStringRef s2 = CFStringCreateWithCString(NULL, g_imgx_types[k], kCFStringEncodingUTF8);
        int eq = CFEqual(s2, t);
        CFRelease(s2);
        if (eq) {
            if (!g[k]) {
                CFStringRef s3 = CFStringCreateWithCString(NULL, g_imgx_types[k], kCFStringEncodingUTF8);
                g[k] = guest_cf_from_native(c, s3);
                CFRelease(s3);
            }
            return g[k];
        }
    }
    return 0;
}

void svc_imgx_tdata_ret(cpu_t *c, ga_t a0) { /* CFStringRef CGImageSourceGetTypeWithData(CFDataRef, ...) */
    ga_t p, n;
    CFDataRef d;
    CGImageSourceRef hs;
    (void)a0;
    if (c->gpr[3] || !t_imgx_a[3][0]) return;
    p = CF(CFDataGetBytePtr, 1, t_imgx_a[3][0], 0, 0, 0);
    n = CF(CFDataGetLength, 1, t_imgx_a[3][0], 0, 0, 0);
    if (!p || n < 12 || n > 512u << 20 || !mem_mapped(p, n)) return;
    d = CFDataCreate(NULL, GPTR(p), n);
    hs = CGImageSourceCreateWithData(d, NULL);
    CFRelease(d);
    if (hs) {
        c->gpr[3] = imgx_gtype(c, CGImageSourceGetType(hs));
        CFRelease(hs);
    }
}

/* CGImageSourceGetTypeWithDataProvider(CGDataProviderRef, ...) */
void svc_imgx_tprov_ret(cpu_t *c, ga_t a0) {
    static u32 fcopy;
    ga_t gd, a[1];
    (void)a0;
    if (c->gpr[3] || !t_imgx_a[4][0]) return;
    if (!fcopy) fcopy = guest_sym("CoreGraphics", "_CGDataProviderCopyData");
    if (!fcopy) return;
    a[0] = t_imgx_a[4][0];
    if (!(gd = guest_call(c, fcopy, 1, a))) return;
    {
        ga_t save = t_imgx_a[3][0];
        t_imgx_a[3][0] = gd;
        svc_imgx_tdata_ret(c, 0);
        t_imgx_a[3][0] = save;
    }
    guest_cf_release(c, gd);
}

void svc_imgx_turl_ret(cpu_t *c, ga_t a0) { /* CGImageSourceGetTypeWithURL(CFURLRef, ...) */
    CFURLRef u;
    CGImageSourceRef hs;
    (void)a0;
    if (c->gpr[3] || !t_imgx_a[5][0] || !(u = native_url(c, t_imgx_a[5][0]))) return;
    hs = CGImageSourceCreateWithURL(u, NULL);
    CFRelease(u);
    if (hs) {
        c->gpr[3] = imgx_gtype(c, CGImageSourceGetType(hs));
        CFRelease(hs);
    }
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void svc_imgx_text_ret(cpu_t *c, ga_t a0) { /* CGImageSourceGetTypeWithExtension(CFStringRef extension) */
    CFStringRef e, t;
    (void)a0;
    if (c->gpr[3] || !t_imgx_a[6][0] || !(e = guest_cfstring_native(c, t_imgx_a[6][0]))) return;
    t = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, e, NULL);
    CFRelease(e);
    if (t) {
        c->gpr[3] = imgx_gtype(c, t);
        CFRelease(t);
    }
}

#pragma clang diagnostic pop

void svc_imgx_exts_ret(cpu_t *c, ga_t a0) { /* CFArrayRef CGImageSourceCopyTypeExtensions(void) */
    static const char *ext[] = {"heic", "heif", "avif", "webp"};
    CFArrayRef host = CGImageSourceCopyTypeIdentifiers();
    ga_t m;
    u32 k;
    (void)a0;
    if (!c->gpr[3] || !host) {
        if (host) CFRelease(host);
        return;
    }
    m = CF(CFArrayCreateMutableCopy, 3, 0, 0, c->gpr[3], 0);
    for (k = 0; m && k < 4; k++) {
        CFStringRef t = CFStringCreateWithCString(NULL, g_imgx_types[k], kCFStringEncodingUTF8), x;
        ga_t gx;
        if (CFArrayContainsValue(host, CFRangeMake(0, CFArrayGetCount(host)), t)) {
            x = CFStringCreateWithCString(NULL, ext[k], kCFStringEncodingUTF8);
            if ((gx = guest_cf_from_native(c, x))) {
                if (!CF(CFArrayContainsValue, 4, m, 0, CF(CFArrayGetCount, 1, m, 0, 0, 0), gx))
                    CF(CFArrayAppendValue, 2, m, gx, 0, 0);
            }
            CFRelease(x);
        }
        CFRelease(t);
    }
    CFRelease(host);
    if (m) c->gpr[3] = m; /* (the original not released: 10.6 hands out its cached array) */
}

/* QuickTime's GraphicsImporter for those formats (GetGraphicsImporterForFile[WithFlags]): Carbon applications
   (AppleWorks, Office 2004) take pictures through it and found no importer. When the guest's finds none, this
   Mac writes the file's images as a TIFF in ~/Library/Caches/ppcx/Images (named by path, size and date) and
   the guest's importer is opened on that. PPCX_NO_IMGXCODE=1: as before. */
static __thread ga_t t_qt_importer_args[3];

void svc_qtgi_fix(cpu_t *c) {
    t_qt_importer_args[0] = ga_of(c->gpr[3]);
    t_qt_importer_args[1] = ga_of(c->gpr[4]);
    t_qt_importer_args[2] = ga_of(c->gpr[5]);
}

static __thread int qtgi_busy;
static u32 qt_fmkref, qt_fspec, qt_fmkfsref, qt_forig[2];

static int qtgi_syms(void) {
    if (!qt_fmkfsref) {
        qt_fmkfsref = guest_sym("CarbonCore", "_FSpMakeFSRef");
        qt_fmkref = guest_sym("CarbonCore", "_FSPathMakeRef");
        qt_fspec = guest_sym("CarbonCore", "_FSGetCatalogInfo");
        qt_forig[0] = guest_sym("QuickTime", "_GetGraphicsImporterForFile");
        qt_forig[1] = guest_sym("QuickTime", "_GetGraphicsImporterForFileWithFlags");
    }
    return qt_fmkfsref && qt_fmkref && qt_fspec && qt_forig[0] && qt_forig[1];
}

/* hs (this Mac's decoder) into a TIFF in ~/Library/Caches/ppcx/Images named after name and hash, and the guest's own
   GetGraphicsImporterForFile(WithFlags) on that: 0 and *out set, or not 0. (guest scratch marked by the caller) */
static u32 qtgi_through_tiff(cpu_t *c, CGImageSourceRef hs, const char *name, unsigned long h, ga_t out, ga_t flags,
    int withflags, const char *what) {
    char cp[PATH_MAX], dir[PATH_MAX];
    struct stat st;
    const char *home = getenv("HOME");
    u32 gp, gref, gspec;
    ga_t a[6];
    u32 r = 1;
    if (!home) return 1;
    snprintf(dir, sizeof dir, "%s/Library/Caches/ppcx", home);
    mkdir(dir, 0755);
    snprintf(dir, sizeof dir, "%s/Library/Caches/ppcx/Images", home);
    mkdir(dir, 0755);
    snprintf(cp, sizeof cp, "%s/%.80s-%08lx.tiff", dir, name, h & 0xffffffffUL);
    if (stat(cp, &st)) {
        CFURLRef cu = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)cp, (CFIndex)strlen(cp), false);
        CGImageDestinationRef dst = cu ? CGImageDestinationCreateWithURL(cu, CFSTR("public.tiff"),
                                             CGImageSourceGetCount(hs) > 64 ? 64 : CGImageSourceGetCount(hs), NULL)
                                       : NULL;
        size_t i, n = CGImageSourceGetCount(hs) > 64 ? 64 : CGImageSourceGetCount(hs);
        if (dst) {
            for (i = 0; i < n; i++) CGImageDestinationAddImageFromSource(dst, hs, i, NULL);
            if (!CGImageDestinationFinalize(dst)) unlink(cp);
            CFRelease(dst);
        }
        if (cu) CFRelease(cu);
    }
    if (imgx_log()) fprintf(stderr, "[imgx] QuickTime importer for %s: through %s\n", what, cp);
    gp = guest_scratch((u32)strlen(cp) + 1);
    mem_copyout(gp, cp, (u32)strlen(cp) + 1);
    gspec = guest_scratch(80);
    gref = guest_scratch(80);
    a[0] = gp;
    a[1] = gref;
    a[2] = 0;
    if (!guest_call(c, qt_fmkref, 3, a)) {
        a[0] = gref;
        a[1] = 0;
        a[2] = 0;
        a[3] = 0;
        a[4] = gspec;
        a[5] = 0;
        if (!guest_call(c, qt_fspec, 6, a)) {
            qtgi_busy = 1;
            a[0] = gspec;
            a[1] = out;
            a[2] = flags;
            r = guest_call(c, qt_forig[withflags], withflags ? 3 : 2, a);
            qtgi_busy = 0;
        }
    }
    return r;
}

/* After GetGraphicsImporterForFile failed: a picture this Mac can read is converted to TIFF, and the guest opens
   that. */
static void qtgi_ret(cpu_t *c, int withflags) {
    ga_t spec = t_qt_importer_args[0], out = t_qt_importer_args[1];
    u32 m, gref;
    ga_t a[2];
    char hp[PATH_MAX];
    CFURLRef u;
    CGImageSourceRef hs;
    struct stat st;
    if (!c->gpr[3] || qtgi_busy || !spec || !out || !qtgi_syms()) return;
    m = guest_scratch_mark();
    gref = guest_scratch(80);
    a[0] = spec;
    a[1] = gref;
    u = guest_call(c, qt_fmkfsref, 2, a) ? NULL : lsa_guest_fsref_url(c, gref);
    if (!u || !CFURLGetFileSystemRepresentation(u, true, (UInt8 *)hp, sizeof hp)) {
        if (u) CFRelease(u);
        guest_scratch_release(m);
        return;
    }
    hs = CGImageSourceCreateWithURL(u, NULL);
    CFRelease(u);
    if (!hs || !CGImageSourceGetType(hs) || !CGImageSourceGetCount(hs) || stat(hp, &st)) {
        if (hs) CFRelease(hs);
        guest_scratch_release(m);
        return;
    }
    {
        const char *b = strrchr(hp, '/');
        unsigned long h = 5381;
        const char *q;
        for (q = hp; *q; q++) h = h * 33 + (unsigned char)*q;
        h ^= (unsigned long)st.st_size * 2654435761u ^ (unsigned long)st.st_mtime;
        if (!qtgi_through_tiff(c, hs, b ? b + 1 : hp, h, out, t_qt_importer_args[2], withflags, hp)) c->gpr[3] = 0;
    }
    CFRelease(hs);
    guest_scratch_release(m);
}

/* GetGraphicsImporterForDataRef(WithFlags)(dataRef, dataRefType, &importer[, flags]): an image in memory (a handle or
   pointer data reference) or behind a file URL, in a format 10.6's QuickTime has no importer for (HEIC, AVIF, WebP...):
   decoded here into the same TIFF cache, and the guest's file importer on that. PPCX_NO_IMGXCODE=1: off (as the
   other image bridges). */
static __thread ga_t t_qt_dataref_args[4];

void svc_qtdr_fix(cpu_t *c) {
    t_qt_dataref_args[0] = ga_of(c->gpr[3]);
    t_qt_dataref_args[1] = ga_of(c->gpr[4]);
    t_qt_dataref_args[2] = ga_of(c->gpr[5]);
    t_qt_dataref_args[3] = ga_of(c->gpr[6]);
}

/* After GetGraphicsImporterForDataRef failed (above). */
static void qtdr_ret(cpu_t *c, int withflags) {
    static u32 fhsize;
    ga_t dref = t_qt_dataref_args[0];
    u32 type = t_qt_dataref_args[1];
    ga_t out = t_qt_dataref_args[2];
    u32 m;
    ga_t a[1];
    u32 p = 0;
    ga_t len = 0;
    CFDataRef d = NULL;
    CGImageSourceRef hs = NULL;
    char name[64] = "data", fp[PATH_MAX] = "";
    if (!c->gpr[3] || qtgi_busy || !dref || !out || !qtgi_syms()) return;
    if (!fhsize) fhsize = guest_sym("CarbonCore", "_GetHandleSize");
    if (!fhsize || !mem_mapped(dref, 4) || !ld32(dref) || !mem_mapped(ld32(dref), 4)) return;
    if (type == 0x686e646c) { /* 'hndl': the reference holds a handle to the data */
        u32 h = ld32(ld32(dref));
        if (h && mem_mapped(h, 4) && ld32(h)) {
            a[0] = h;
            len = guest_call(c, fhsize, 1, a);
            p = ld32(h);
        }
    } else if (type == 0x70747220 && mem_mapped(ld32(dref), 8)) { /* 'ptr ': {data, length} */
        p = ld32(ld32(dref));
        len = ld32(ld32(dref) + 4);
    } else if (type == 0x75726c20) { /* 'url ': a C string */
        char us[1024];
        u32 k, s0 = ld32(dref);
        for (k = 0; k < sizeof us - 1 && mem_mapped(s0 + k, 1) && (*(u8 *)GPTR(s0 + k)); k++)
            us[k] = (char)(*(u8 *)GPTR(s0 + k));
        us[k] = 0;
        if (!strncmp(us, "file:", 5)) {
            CFURLRef u = CFURLCreateWithBytes(NULL, (const UInt8 *)us, (CFIndex)k, kCFStringEncodingUTF8, NULL);
            if (u) {
                hs = CGImageSourceCreateWithURL(u, NULL);
                if (!CFURLGetFileSystemRepresentation(u, true, (UInt8 *)fp, sizeof fp)) fp[0] = 0;
                CFRelease(u);
            }
            {
                const char *b = strrchr(us, '/');
                snprintf(name, sizeof name, "%s", b ? b + 1 : "url");
            }
        }
    }
    if (!hs && p && len > 16 && len < (256u << 20) && mem_mapped(p, len)) {
        d = CFDataCreate(NULL, GPTR(p), (CFIndex)len);
        if (d) hs = CGImageSourceCreateWithData(d, NULL);
    }
    if (hs && CGImageSourceGetType(hs) && CGImageSourceGetCount(hs)) {
        unsigned long h = 5381;
        u32 k;
        if (d) {
            const UInt8 *b = CFDataGetBytePtr(d);
            CFIndex n = CFDataGetLength(d);
            for (k = 0; k < (u32)n; k++) h = h * 33 + b[k];
        } else { /* a file: its path, size and date, as GetGraphicsImporterForFile's cache */
            struct stat st;
            const char *q;
            for (q = fp[0] ? fp : name; *q; q++) h = h * 33 + (unsigned char)*q;
            if (fp[0] && !stat(fp, &st)) h ^= (unsigned long)st.st_size * 2654435761u ^ (unsigned long)st.st_mtime;
        }
        m = guest_scratch_mark();
        if (!qtgi_through_tiff(c, hs, name, h, out, t_qt_dataref_args[3], withflags, d ? "in-memory data" : name))
            c->gpr[3] = 0;
        guest_scratch_release(m);
    }
    if (hs) CFRelease(hs);
    if (d) CFRelease(d);
}

void svc_qtdr_ret(cpu_t *c, ga_t a0) {
    (void)a0;
    qtdr_ret(c, 0);
}

void svc_qtdr_flags_ret(cpu_t *c, ga_t a0) {
    (void)a0;
    qtdr_ret(c, 1);
}

void svc_qtgi_ret(cpu_t *c, ga_t a0) {
    (void)a0;
    qtgi_ret(c, 0);
}

void svc_qtgi_flags_ret(cpu_t *c, ga_t a0) {
    (void)a0;
    qtgi_ret(c, 1);
}

/* Audio files in formats newer than 10.6 (FLAC, Opus - also inside a CAF, which opens but does not decode - ...):
   AudioFileOpenURL / AudioFileOpen / ExtAudioFileOpenURL / ExtAudioFileOpen said 'typ?' or 'fmt?'. When the guest
   cannot open a file this Mac can read, this Mac decodes it once into ~/Library/Caches/ppcx/Audio (CAF, 16- or 24-bit
   big-endian integer PCM, the file's rate and channels; named by path, size and date) and the guest opens that.
   PPCX_NO_AUDXCODE=1: as before. */

int svc_audx_on(void) {
    return !getenv("PPCX_NO_AUDXCODE");
}

static __thread ga_t t_audio_args[4][4];
#define AUDX_FIX(k)                                                 \
    void svc_audx_fix##k(cpu_t *c) {                                \
        int i;                                                      \
        for (i = 0; i < 4; i++) t_audio_args[k][i] = c->gpr[3 + i]; \
    }
AUDX_FIX(0)
AUDX_FIX(1)
AUDX_FIX(2)
AUDX_FIX(3)
static __thread int audx_busy;

static int audx_err(u32 e) {
    return e == 0x7479703fu /* typ? */ || e == 0x666d743fu /* fmt? */ || e == 0x6474613fu /* dta? */ ||
           e == 0x7768743fu /* wht? */;
}

/* this Mac's decoded copy of path hp (made if needed): 0 and the copy's path, or -1 */
static int audx_copy(const char *hp0, char *cp, size_t cn) {
    /* (/tmp and /private/tmp: one copy) */
    char rp[PATH_MAX];
    const char *hp = realpath(hp0, rp) ? rp : hp0;
    struct stat st;
    const char *home = getenv("HOME"), *b = strrchr(hp, '/');
    unsigned long h = 5381;
    const char *q;
    char dir[PATH_MAX], tmp[PATH_MAX + 40];
    CFURLRef u, cu;
    ExtAudioFileRef in = NULL, out = NULL;
    AudioStreamBasicDescription ff, cf, of;
    UInt32 sz;
    AudioFileID probe = NULL;
    int ok = 0;
    if (!home || stat(hp, &st)) return -1;
    for (q = hp; *q; q++) h = h * 33 + (unsigned char)*q;
    h ^= (unsigned long)st.st_size * 2654435761u ^ (unsigned long)st.st_mtime;
    snprintf(dir, sizeof dir, "%s/Library/Caches/ppcx", home);
    mkdir(dir, 0755);
    snprintf(dir, sizeof dir, "%s/Library/Caches/ppcx/Audio", home);
    mkdir(dir, 0755);
    snprintf(cp, cn, "%s/%.80s-%08lx.caf", dir, b ? b + 1 : hp, h & 0xffffffffUL);
    if (!stat(cp, &st) && st.st_size > 0) return 0;
    /* (its name only once it is whole) */
    snprintf(tmp, sizeof tmp, "%s.%d.%p.tmp", cp, (int)getpid(), (void *)pthread_self());
    if (!(u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)hp, (CFIndex)strlen(hp), false))) return -1;
    /* (not audio here either) */
    if (AudioFileOpenURL(u, kAudioFileReadPermission, 0, &probe)) {
        CFRelease(u);
        return -1;
    }
    AudioFileClose(probe);
    if (ExtAudioFileOpenURL(u, &in)) {
        CFRelease(u);
        return -1;
    }
    CFRelease(u);
    sz = sizeof ff;
    if (!ExtAudioFileGetProperty(in, kExtAudioFileProperty_FileDataFormat, &sz, &ff) && ff.mChannelsPerFrame &&
        ff.mSampleRate > 0) {
        int bits = ff.mBitsPerChannel > 16 || ff.mFormatID != kAudioFormatLinearPCM ? 24 : 16;
        memset(&of, 0, sizeof of);
        of.mSampleRate = ff.mSampleRate;
        of.mFormatID = kAudioFormatLinearPCM;
        of.mChannelsPerFrame = ff.mChannelsPerFrame;
        of.mBitsPerChannel = (UInt32)bits;
        of.mFramesPerPacket = 1;
        of.mBytesPerFrame = of.mBytesPerPacket = ff.mChannelsPerFrame * (UInt32)bits / 8;
        of.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked | kAudioFormatFlagIsBigEndian;
        cf = of;
        cf.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        cf.mBitsPerChannel = 32;
        cf.mBytesPerFrame = cf.mBytesPerPacket = ff.mChannelsPerFrame * 4;
        cu = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)tmp, (CFIndex)strlen(tmp), false);
        if (cu && !ExtAudioFileCreateWithURL(cu, kAudioFileCAFType, &of, NULL, kAudioFileFlags_EraseFile, &out) &&
            !ExtAudioFileSetProperty(in, kExtAudioFileProperty_ClientDataFormat, sizeof cf, &cf) &&
            !ExtAudioFileSetProperty(out, kExtAudioFileProperty_ClientDataFormat, sizeof cf, &cf)) {
            UInt32 frames = 8192, nb = frames * cf.mBytesPerFrame;
            float *buf = malloc(nb);
            ok = buf != NULL;
            while (ok) {
                AudioBufferList bl;
                UInt32 n = frames;
                bl.mNumberBuffers = 1;
                bl.mBuffers[0].mNumberChannels = cf.mChannelsPerFrame;
                bl.mBuffers[0].mDataByteSize = nb;
                bl.mBuffers[0].mData = buf;
                if (ExtAudioFileRead(in, &n, &bl)) {
                    ok = 0;
                    break;
                }
                if (!n) break;
                if (ExtAudioFileWrite(out, n, &bl)) {
                    ok = 0;
                    break;
                }
            }
            free(buf);
        }
        if (out) ExtAudioFileDispose(out);
        if (cu) CFRelease(cu);
    }
    ExtAudioFileDispose(in);
    if (!ok || rename(tmp, cp)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static ga_t audx_gurl(cpu_t *c, const char *cp) { /* a guest file URL for a path (the caller releases it) */
    u32 m = guest_scratch_mark(), gp = guest_scratch((u32)strlen(cp) + 1);
    ga_t r;
    mem_copyout(gp, cp, (u32)strlen(cp) + 1);
    r = CF(CFURLCreateFromFileSystemRepresentation, 4, 0, gp, (u32)strlen(cp), 0);
    guest_scratch_release(m);
    return r;
}

/* k: 0 AudioFileOpenURL(url, perms, hint, out), 1 AudioFileOpen(FSRef *, perms, hint, out), 2 ExtAudioFileOpenURL(url,
 * out), 3 ExtAudioFileOpen(FSRef *, out) */
static void audx_ret(cpu_t *c, int k) {
    static const char *nm[4] = {"_AudioFileOpenURL", "_AudioFileOpen", "_ExtAudioFileOpenURL", "_ExtAudioFileOpen"};
    static u32 fn[4];
    CFURLRef u;
    char hp[PATH_MAX], cp[PATH_MAX];
    ga_t a[4], gu;
    u32 r;
    if (!c->gpr[3] && k < 2 && !audx_busy && t_audio_args[k][3] && mem_mapped(t_audio_args[k][3], 4)) {
        /* opened, but in a format 10.6 has no decoder for (Opus, FLAC in a CAF): "n 1, peak 0" when read.
           The guest's file is closed and the decoded copy opened instead. */
        static u32 fget, fclose;
        ga_t id = ldp(t_audio_args[k][3]);
        u32 m = guest_scratch_mark(), sz = guest_scratch(4), d = guest_scratch(40), fmt = 0;
        if (!fget) {
            fget = guest_sym("AudioToolbox", "_AudioFileGetProperty");
            fclose = guest_sym("AudioToolbox", "_AudioFileClose");
        }
        st32(sz, 40);
        if (fget && fclose && id) {
            a[0] = id;
            a[1] = 'dfmt';
            a[2] = sz;
            a[3] = d;
            if (!guest_call(c, fget, 4, a)) fmt = ld32(d + 8);
        }
        guest_scratch_release(m);
        if (fmt != 'opus' && fmt != 'flac') return;
        a[0] = id;
        guest_call(c, fclose, 1, a);
        stp(t_audio_args[k][3], 0);
        c->gpr[3] = 0x666d743fu; /* ('fmt?' if no copy can be made) */
    }
    if (!audx_err(c->gpr[3]) || audx_busy || !t_audio_args[k][0]) return;
    u = (k & 1) ? lsa_guest_fsref_url(c, t_audio_args[k][0]) : native_url(c, t_audio_args[k][0]);
    if (!u) return;
    if (!CFURLGetFileSystemRepresentation(u, true, (UInt8 *)hp, sizeof hp)) {
        CFRelease(u);
        return;
    }
    CFRelease(u);
    if (audx_copy(hp, cp, sizeof cp)) return;
    if (!fn[0]) {
        int i;
        for (i = 0; i < 4; i++) fn[i] = guest_sym("AudioToolbox", nm[i]);
    }
    if (!fn[k & 2] || !(gu = audx_gurl(c, cp))) return;
    audx_busy = 1;
    if (k < 2) {
        a[0] = gu;
        a[1] = t_audio_args[k][1];
        a[2] = 0;
        a[3] = t_audio_args[k][3];
        r = guest_call(c, fn[0], 4, a);
    } else {
        a[0] = gu;
        a[1] = t_audio_args[k][1];
        r = guest_call(c, fn[2], 2, a);
    }
    audx_busy = 0;
    guest_cf_release(c, gu);
    if (getenv("PPCX_AUTRACE")) fprintf(stderr, "[audx] %s %s: through %s -> %d\n", nm[k] + 1, hp, cp, (int)r);
    if (!r) c->gpr[3] = 0;
}

void svc_audx_ret0(cpu_t *c, ga_t a0) {
    (void)a0;
    audx_ret(c, 0);
}

void svc_audx_ret1(cpu_t *c, ga_t a0) {
    (void)a0;
    audx_ret(c, 1);
}

void svc_audx_ret2(cpu_t *c, ga_t a0) {
    (void)a0;
    audx_ret(c, 2);
}

void svc_audx_ret3(cpu_t *c, ga_t a0) {
    (void)a0;
    audx_ret(c, 3);
}

/* ---- certificates, policies and trust, answered by this Mac's Security (needs_user 34) ----
   10.6 Security's first request to this Mac's securityd is refused, so its CSSM modules are never set up and every
   call that needs them failed (status 1): SecCertificateCopyCommonName, SecPolicyCreateBasicX509 / SSL,
   SecTrustCreateWithCertificates, SecTrustEvaluate, SecTrustCopyAnchorCertificates (no anchors at all). They are
   answered here as tls.c answers SSL: trusts and policies handed to the guest are proxies (as the keychain's, above)
   for this Mac's objects; certificates stay the guest's own objects (made from DER data, which works without CSSM)
   and are read back through SecCertificateGetData. Evaluation uses today's roots and rules. A guest SecPolicy that
   is not one of ours (SecPolicySearchCopyNext's) counts as the basic X.509 policy. The calls that only exist for
   CSSM (TP handles, CSSM results and parameters, user trust) return errSecUnimplemented for one of our trusts
   instead of running the guest's code on it. tests/ppc/trustq. PPCX_NO_HOSTTRUST=1: as before; PPCX_TRLOG=1 logs. */
int svc_tr_on(void) {
    return !getenv("PPCX_NO_HOSTTRUST");
}

static int tr_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_TRLOG") ? 1 : 0;
    return v;
}

#define TRL(...)                                               \
    do {                                                       \
        if (tr_log()) fprintf(stderr, "[trust] " __VA_ARGS__); \
    } while (0)

static SecCertificateRef tr_cert_in(cpu_t *c, ga_t g) { /* a guest certificate as this Mac's (retained) */
    static u32 f;
    u32 m, cd;
    ga_t a[2];
    SecCertificateRef r = NULL;
    if (!g) return NULL;
    if (!f) f = guest_sym("Security", "_SecCertificateGetData");
    if (!f) return NULL;
    m = guest_scratch_mark();
    cd = guest_scratch(16);
    a[0] = g;
    a[1] = cd;
    if (cd && guest_call(c, f, 2, a) == 0) {
        ga_t len = (ga_t)ldl(cd), p = ldp(cd + WSZ); /* CSSM_DATA */
        if (len && len < (1u << 20) && mem_mapped(p, len)) {
            CFDataRef d = CFDataCreate(NULL, GPTR(p), len);
            r = SecCertificateCreateWithData(NULL, d);
            CFRelease(d);
        }
    }
    guest_scratch_release(m);
    return r;
}

static int g_is_array(cpu_t *c, ga_t g) {
    return g && mem_mapped(g, 8) && CF(CFGetTypeID, 1, g, 0, 0, 0) == CF(CFArrayGetTypeID, 0, 0, 0, 0, 0);
}

static CFArrayRef tr_certs_in(cpu_t *c, ga_t g) { /* a certificate or an array of them */
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    SecCertificateRef h;
    if (g_is_array(c, g)) {
        u32 n = CF(CFArrayGetCount, 1, g, 0, 0, 0), i;
        for (i = 0; i < n && i < 512; i++)
            if ((h = tr_cert_in(c, CF(CFArrayGetValueAtIndex, 2, g, i, 0, 0)))) {
                CFArrayAppendValue(a, h);
                CFRelease(h);
            }
    } else if ((h = tr_cert_in(c, g))) {
        CFArrayAppendValue(a, h);
        CFRelease(h);
    }
    return a;
}

static ga_t tr_cert_out(cpu_t *c, SecCertificateRef h) { /* this Mac's certificate as a new guest one (+1) */
    static u32 fcd, fcc, frel;
    CFDataRef d;
    ga_t r = 0;
    if (!h || !(d = SecCertificateCopyData(h))) return 0;
    if (!fcd) fcd = guest_sym("CoreFoundation", "_CFDataCreate");
    if (!fcc) fcc = guest_sym("Security", "_SecCertificateCreateWithData");
    if (!frel) frel = guest_sym("CoreFoundation", "_CFRelease");
    if (fcd && fcc && frel) {
        u32 m = guest_scratch_mark(), len = (u32)CFDataGetLength(d), gb = guest_scratch(len ? len : 1);
        ga_t gd, a[3];
        if (gb) {
            memcpy(GPTR(gb), CFDataGetBytePtr(d), len);
            a[0] = 0;
            a[1] = gb;
            a[2] = len;
            gd = guest_call(c, fcd, 3, a);
            if (gd) {
                a[0] = 0;
                a[1] = gd;
                r = guest_call(c, fcc, 2, a);
                a[0] = gd;
                guest_call(c, frel, 1, a);
            }
        }
        guest_scratch_release(m);
    }
    CFRelease(d);
    return r;
}

static ga_t tr_garray(cpu_t *c, const ga_t *v, u32 n, int release_items) { /* a guest CFArray of guest objects */
    static u32 fcb, frel;
    u32 m = guest_scratch_mark(), b;
    ga_t r = 0;
    u32 i;
    if (!fcb) fcb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks");
    if (!frel) frel = guest_sym("CoreFoundation", "_CFRelease");
    if (fcb && (b = guest_scratch(n ? n * WSZ : WSZ))) {
        for (i = 0; i < n; i++) stp(b + WSZ * i, v[i]);
        r = CF(CFArrayCreate, 4, 0, b, gint(n), fcb);
    }
    guest_scratch_release(m);
    if (release_items && frel)
        for (i = 0; i < n; i++)
            if (v[i]) {
                ga_t a[1] = {v[i]};
                guest_call(c, frel, 1, a);
            }
    return r;
}

static ga_t tr_certs_out(cpu_t *c, CFArrayRef h) {
    CFIndex n = h ? CFArrayGetCount(h) : 0, i;
    ga_t *v = calloc((size_t)(n ? n : 1), sizeof(ga_t));
    u32 k = 0;
    ga_t r;
    for (i = 0; i < n; i++) {
        ga_t g = tr_cert_out(c, (SecCertificateRef)CFArrayGetValueAtIndex(h, i));
        if (g) v[k++] = g;
    }
    r = tr_garray(c, v, k, 1);
    free(v);
    return r;
}

static SecTrustRef tr_trust(ga_t g) {
    CFTypeRef n = px_unwrap(g);
    return n && CFGetTypeID(n) == SecTrustGetTypeID() ? (SecTrustRef)n : NULL;
}

static SecPolicyRef tr_policy(ga_t g) {
    CFTypeRef n = px_unwrap(g);
    return n && CFGetTypeID(n) == SecPolicyGetTypeID() ? (SecPolicyRef)n : NULL;
}

static CFArrayRef tr_policies_in(cpu_t *c, ga_t g) {
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    SecPolicyRef p;
    u32 n = 1, i;
    ga_t one = g;
    if (g_is_array(c, g)) n = CF(CFArrayGetCount, 1, g, 0, 0, 0);
    for (i = 0; g && i < n && i < 16; i++) {
        ga_t e = g_is_array(c, g) ? CF(CFArrayGetValueAtIndex, 2, g, i, 0, 0) : one;
        if ((p = tr_policy(e))) CFArrayAppendValue(a, p);
        /* (a guest policy of its own) */
        else {
            SecPolicyRef b = SecPolicyCreateBasicX509();
            CFArrayAppendValue(a, b);
            CFRelease(b);
        }
    }
    return a;
}

/* the chain's guest certificates, kept with the trust (SecTrustGetCertificateAtIndex and SecTrustGetResult hand out
   references the trust owns) */
#define NTRC 64

static struct {
    ga_t trust, n, *certs;
} g_trc[NTRC];

static int g_trc_next;
static pthread_mutex_t g_trc_mu = PTHREAD_MUTEX_INITIALIZER;

/* The certificates of trust gt (t natively) as guest objects in *certs; how many. */
static ga_t tr_chain(cpu_t *c, ga_t gt, SecTrustRef t, ga_t **certs) {
    int i, slot = -1;
    CFIndex n, k;
    ga_t *v;
    pthread_mutex_lock(&g_trc_mu);
    for (i = 0; i < NTRC; i++)
        if (g_trc[i].trust == gt) {
            *certs = g_trc[i].certs;
            n = g_trc[i].n;
            pthread_mutex_unlock(&g_trc_mu);
            return ga_of(n);
        }
    pthread_mutex_unlock(&g_trc_mu);
    n = SecTrustGetCertificateCount(t);
    v = calloc((size_t)(n ? n : 1), sizeof *v);
    for (k = 0; k < n; k++) v[k] = tr_cert_out(c, SecTrustGetCertificateAtIndex(t, k));
    pthread_mutex_lock(&g_trc_mu);
    slot = g_trc_next++ % NTRC;
    /* (the oldest: its guest certificates stay, unreferenced from here) */
    free(g_trc[slot].certs);
    g_trc[slot].trust = gt;
    g_trc[slot].n = ga_of(n);
    g_trc[slot].certs = v;
    pthread_mutex_unlock(&g_trc_mu);
    *certs = v;
    return ga_of(n);
}

static void tr_chain_forget(ga_t gt) {
    int i;
    pthread_mutex_lock(&g_trc_mu);
    for (i = 0; i < NTRC; i++)
        if (g_trc[i].trust == gt) {
            free(g_trc[i].certs);
            g_trc[i].certs = NULL;
            g_trc[i].trust = 0;
            g_trc[i].n = 0;
        }
    pthread_mutex_unlock(&g_trc_mu);
}

static ga_t tr_gstr(cpu_t *c, CFStringRef s) {
    return s ? gcf_any(c, s) : 0;
}

enum {
    TR_CREATE,
    TR_EVAL,
    TR_GETRESULT,
    TR_SETANCHORS,
    TR_ANCHORSONLY,
    TR_SETPOLICIES,
    TR_COPYPOLICIES,
    TR_SETDATE,
    TR_SETKC,
    TR_RESULTCODE,
    TR_CERTCOUNT,
    TR_CERTAT,
    TR_COPYANCHORS,
    TR_COPYCUSTOM,
    TR_COPYEXT,
    TR_COPYKEY,
    TR_UNIMPL,
    TR_POLBASIC,
    TR_POLSSL,
    TR_POLUNIMPL,
    TR_CN,
    TR_GETCN,
    TR_SUMMARY,
    TR_EMAILS,
    TR_EMAIL,
    TR_SELFSIGNED,
    TR_N
};

/* One SecTrust, SecPolicy or SecCertificate function (which: TR_...), made with this Mac's Security. */
static void tr_call(cpu_t *c, int which, const char *name) {
    ga_t R[11];
    int i;
    OSStatus e = 0;
    SecTrustRef t;
    for (i = 3; i < 11; i++) R[i] = ga_of(c->gpr[i]);
    if (!svc_tr_on()) return;
    t = tr_trust(R[3]);
    switch (which) {
    case TR_CREATE: { /* (certificates, policies, SecTrustRef *) */
        CFArrayRef cs = tr_certs_in(c, R[3]), ps = tr_policies_in(c, R[4]);
        SecTrustRef nt = NULL;
        e = CFArrayGetCount(cs) ? SecTrustCreateWithCertificates(cs, ps, &nt) : errSecParam;
        /* (its address may have been another's) */
        {
            ga_t g = e ? 0 : px_wrap_own(c, nt);
            tr_chain_forget(g);
            putp(R[5], g);
        }
        TRL("SecTrustCreateWithCertificates %ld certificates -> %d\n", (long)CFArrayGetCount(cs), (int)e);
        if (nt) CFRelease(nt);
        CFRelease(cs);
        CFRelease(ps);
        break;
    }
    /* (trust, SecTrustResultType *) */
    case TR_EVAL: {
        SecTrustResultType r = 0;
        if (!t) return;
        e = SecTrustEvaluate(t, &r);
        guest_write_u32(R[4], (u32)r);
        tr_chain_forget(R[3]);
        TRL("SecTrustEvaluate -> %d result %d\n", (int)e, (int)r);
        break;
    }
    /* (trust, *result, CFArrayRef *chain, evidence **) */
    case TR_GETRESULT: {
        SecTrustResultType r = 0;
        ga_t *cv;
        u32 n;
        ga_t ev = 0;
        if (!t) return;
        e = SecTrustGetTrustResult(t, &r);
        guest_write_u32(R[4], (u32)r);
        n = tr_chain(c, R[3], t, &cv);
        if (R[5]) {
            u32 k;
            ga_t *rv = calloc(n ? n : 1, sizeof(ga_t));
            static u32 fret;
            if (!fret) fret = guest_sym("CoreFoundation", "_CFRetain");
            for (k = 0; k < n; k++) {
                rv[k] = cv[k];
                if (cv[k] && fret) {
                    ga_t a[1] = {cv[k]};
                    guest_call(c, fret, 1, a);
                }
            }
            putp(R[5], tr_garray(c, rv, n, 1));
            free(rv);
        }
        /* CSSM_TP_APPLE_EVIDENCE_INFO per certificate (28 bytes): no CSSM detail */
        if (R[6]) {
            if ((ev = g_malloc(c, O64(28, 48) * (n ? n : 1)))) {
                memset(GPTR(ev), 0, O64(28, 48) * (n ? n : 1));
                {
                    u32 k;
                    for (k = 0; k < n; k++) st32(ev + O64(28, 48) * k + 12, k);
                }
            }
            putp(R[6], ev);
        }
        break;
    }
    case TR_SETANCHORS: {
        CFArrayRef a;
        if (!t) return;
        a = tr_certs_in(c, R[4]);
        e = SecTrustSetAnchorCertificates(t, a);
        CFRelease(a);
        tr_chain_forget(R[3]);
        break;
    }
    case TR_ANCHORSONLY:
        if (!t) return;
        e = SecTrustSetAnchorCertificatesOnly(t, (Boolean)(R[4] & 0xff));
        break;
    case TR_SETPOLICIES: {
        CFArrayRef p;
        if (!t) return;
        p = tr_policies_in(c, R[4]);
        e = SecTrustSetPolicies(t, p);
        CFRelease(p);
        break;
    }
    case TR_COPYPOLICIES: {
        CFArrayRef p = NULL;
        if (!t) return;
        e = SecTrustCopyPolicies(t, &p);
        if (!e && p) {
            CFIndex n = CFArrayGetCount(p), k;
            ga_t *v = calloc((size_t)(n ? n : 1), sizeof(ga_t));
            for (k = 0; k < n; k++) v[k] = px_wrap(c, CFArrayGetValueAtIndex(p, k));
            putp(R[4], tr_garray(c, v, (u32)n, 0));
            free(v);
        } else
            putp(R[4], 0);
        if (p) CFRelease(p);
        break;
    }
    /* (trust, CFDateRef): a guest CFDate is its base and a big-endian double */
    case TR_SETDATE: {
        u64 bits;
        double at;
        CFDateRef d;
        if (!t) return;
        if (!R[4] || !mem_mapped(R[4], 24)) {
            e = errSecParam;
            break;
        }
        bits = ld64(R[4] + O64(8, 16));
        memcpy(&at, &bits, 8);
        d = CFDateCreate(NULL, at);
        e = SecTrustSetVerifyDate(t, d);
        CFRelease(d);
        break;
    }
    /* (this Mac's keychains are what it searches) */
    case TR_SETKC:
        if (!t) {
            kc_guard(c, "SecTrustSetKeychains", 2);
            return;
        }
        e = 0;
        break;
    case TR_RESULTCODE: {
        SecTrustResultType r = 0;
        if (!t) return;
        e = SecTrustGetTrustResult(t, &r);
        guest_write_u32(R[4], e ? 0
                              : (r == kSecTrustResultProceed || r == kSecTrustResultUnspecified)
                                  ? 0
                                  : (u32)-2147408886 /* CSSMERR_TP_NOT_TRUSTED */);
        break;
    }
    case TR_CERTCOUNT: {
        ga_t *cv;
        if (!t) return;
        c->gpr[3] = tr_chain(c, R[3], t, &cv);
        hook_skip(c->gpr[3]);
        return;
    }
    case TR_CERTAT: {
        ga_t *cv, n;
        if (!t) return;
        n = tr_chain(c, R[3], t, &cv);
        hook_skip(R[4] < n ? cv[R[4]] : 0);
        return;
    }
    /* (CFArrayRef *): today's roots */
    case TR_COPYANCHORS: {
        CFArrayRef a = NULL;
        e = SecTrustCopyAnchorCertificates(&a);
        putp(R[3], e ? 0 : tr_certs_out(c, a));
        TRL("SecTrustCopyAnchorCertificates -> %d, %ld\n", (int)e, a ? (long)CFArrayGetCount(a) : 0L);
        if (a) CFRelease(a);
        break;
    }
    case TR_COPYCUSTOM: {
        CFArrayRef a = NULL;
        if (!t) return;
        e = SecTrustCopyCustomAnchorCertificates(t, &a);
        putp(R[4], (!e && a) ? tr_certs_out(c, a) : 0);
        if (a) CFRelease(a);
        break;
    }
    case TR_COPYEXT: {
        CFDictionaryRef d;
        if (!t) return;
        d = SecTrustCopyResult(t);
        putp(R[4], d ? gcf_any(c, d) : 0);
        e = d ? 0 : errSecParam;
        if (d) CFRelease(d);
        break;
    }
    /* (a key of this Mac's: not handed over) */
    case TR_COPYKEY:
        if (!t) return;
        hook_skip(0);
        return;
    case TR_UNIMPL:
        if (!t) return;
        e = -4;
        break;
    case TR_POLBASIC: {
        SecPolicyRef p = SecPolicyCreateBasicX509();
        ga_t g = px_wrap_own(c, p);
        if (p) CFRelease(p);
        hook_skip(g);
        return;
    }
    case TR_POLSSL: { /* (Boolean server, CFStringRef hostname) */
        CFStringRef h = R[4] ? guest_cfstring_native(c, R[4]) : NULL;
        SecPolicyRef p = SecPolicyCreateSSL((Boolean)(R[3] & 0xff), h);
        ga_t g = px_wrap_own(c, p);
        if (p) CFRelease(p);
        if (h) CFRelease(h);
        hook_skip(g);
        return;
    }
    case TR_POLUNIMPL:
        if (!tr_policy(R[3])) return;
        e = -4;
        break;
    case TR_CN:
    case TR_GETCN: {
        SecCertificateRef h = tr_cert_in(c, R[3]);
        CFStringRef s = NULL;
        if (!h) return; /* (not a certificate we can read: the guest's own way) */
        e = SecCertificateCopyCommonName(h, &s);
        putp(R[4], (!e && s) ? tr_gstr(c, s) : 0);
        if (s) CFRelease(s);
        CFRelease(h);
        break;
    }
    case TR_SUMMARY: {
        SecCertificateRef h = tr_cert_in(c, R[3]);
        CFStringRef s;
        ga_t g = 0;
        if (!h) return;
        if ((s = SecCertificateCopySubjectSummary(h))) {
            g = tr_gstr(c, s);
            CFRelease(s);
        }
        CFRelease(h);
        hook_skip(g);
        return;
    }
    case TR_EMAILS: {
        SecCertificateRef h = tr_cert_in(c, R[3]);
        CFArrayRef a = NULL;
        if (!h) return;
        e = SecCertificateCopyEmailAddresses(h, &a);
        putp(R[4], (!e && a) ? gcf_any(c, a) : 0);
        if (a) CFRelease(a);
        CFRelease(h);
        break;
    }
    /* (cert, CFStringRef *): the first */
    case TR_EMAIL: {
        SecCertificateRef h = tr_cert_in(c, R[3]);
        CFArrayRef a = NULL;
        if (!h) return;
        e = SecCertificateCopyEmailAddresses(h, &a);
        putp(R[4], (!e && a && CFArrayGetCount(a)) ? tr_gstr(c, CFArrayGetValueAtIndex(a, 0)) : 0);
        if (!e && (!a || !CFArrayGetCount(a))) e = errSecItemNotFound;
        if (a) CFRelease(a);
        CFRelease(h);
        break;
    }
    /* (cert, Boolean *) */
    case TR_SELFSIGNED: {
        SecCertificateRef h = tr_cert_in(c, R[3]);
        CFDataRef s, i2;
        Boolean same = 0;
        if (!h) return;
        s = SecCertificateCopyNormalizedSubjectSequence(h);
        i2 = SecCertificateCopyNormalizedIssuerSequence(h);
        same = s && i2 && CFEqual(s, i2);
        if (s) CFRelease(s);
        if (i2) CFRelease(i2);
        CFRelease(h);
        if (R[4] && mem_mapped(R[4], 1)) st8(R[4], same);
        break;
    }
    }
    if (tr_log() && which != TR_CREATE && which != TR_EVAL && which != TR_COPYANCHORS)
        fprintf(stderr, "[trust] %s -> %d\n", name, (int)e);
    hook_skip((u32)e);
}

#define TRFIX(n, w)             \
    void svc_tr_##n(cpu_t *c) { \
        tr_call(c, w, #n);      \
    }

TRFIX(SecTrustCreateWithCertificates, TR_CREATE)

TRFIX(SecTrustEvaluate, TR_EVAL)

TRFIX(SecTrustGetResult, TR_GETRESULT)
TRFIX(SecTrustSetAnchorCertificates, TR_SETANCHORS)
TRFIX(SecTrustSetAnchorCertificatesOnly, TR_ANCHORSONLY)
TRFIX(SecTrustSetPolicies, TR_SETPOLICIES)
TRFIX(SecTrustCopyPolicies, TR_COPYPOLICIES)
TRFIX(SecTrustSetVerifyDate, TR_SETDATE)
TRFIX(SecTrustSetKeychains, TR_SETKC)
TRFIX(SecTrustGetCssmResultCode, TR_RESULTCODE)
TRFIX(SecTrustGetCertificateCount, TR_CERTCOUNT)
TRFIX(SecTrustGetCertificateAtIndex, TR_CERTAT)
TRFIX(SecTrustCopyAnchorCertificates, TR_COPYANCHORS)
TRFIX(SecTrustCopyCustomAnchorCertificates, TR_COPYCUSTOM)
TRFIX(SecTrustCopyExtendedResult, TR_COPYEXT)
TRFIX(SecTrustCopyPublicKey, TR_COPYKEY)
TRFIX(SecTrustGetCssmResult, TR_UNIMPL)
TRFIX(SecTrustGetTPHandle, TR_UNIMPL)
TRFIX(SecTrustSetParameters, TR_UNIMPL)
TRFIX(SecTrustGetUserTrust, TR_UNIMPL)
TRFIX(SecTrustSetUserTrust, TR_UNIMPL)
TRFIX(SecTrustGetCSSMAnchorCertificates, TR_UNIMPL)
TRFIX(SecPolicyCreateBasicX509, TR_POLBASIC)
TRFIX(SecPolicyCreateSSL, TR_POLSSL)
TRFIX(SecPolicyGetOID, TR_POLUNIMPL)
TRFIX(SecPolicyGetValue, TR_POLUNIMPL)
TRFIX(SecPolicySetValue, TR_POLUNIMPL)
TRFIX(SecPolicyGetTPHandle, TR_POLUNIMPL)
TRFIX(SecCertificateCopyCommonName, TR_CN)
TRFIX(SecCertificateGetCommonName, TR_GETCN)
TRFIX(SecCertificateCopySubjectSummary, TR_SUMMARY)
TRFIX(SecCertificateCopyEmailAddresses, TR_EMAILS)
TRFIX(SecCertificateGetEmailAddress, TR_EMAIL)
TRFIX(SecCertificateIsSelfSigned, TR_SELFSIGNED)
/* ---- DiskArbitration: unmount approval ----
   10.6's coreservicesd registers an unmount-approval callback (FileIDTree_UnmountApprovalCallback) and from it
   tells every volume observer kFSEventVolumeAboutToUnmount: NSWorkspaceWillUnmountNotification, and Carbon
   apps' "volume is about to go" handling. DARegisterDiskUnmountApprovalCallback was accepted and never called,
   so no program heard of an unmount before it happened. Now a native approval session (on a thread of its own)
   is asked by this Mac's DiskArbitration; each request is handed to the guest's callback on the run loop its
   approval session is scheduled on (a guest CFMachPort on a port of ours, whose callout is the hooked
   DAUnregisterApprovalCallback), and the unmount is approved once it returns, or after 5 s. A dissent is not
   passed on (this Mac's Finder and apps decide). PPCX_NO_DAAPPROVAL=1: as before. */
#define DA_AMAGIC 0xda5a0001u

static struct {
    ga_t sess, cb, ctx;
} g_da_ua[8];

static struct {
    ga_t sess, rl, mode;
} g_da_arl[8];

/* sessions given a dispatch queue */
static struct {
    ga_t sess, q;
} g_da_aq[8];

#define DA_AMAGIC2 0xda5a0002u
static mach_port_t g_da_aport;
static ga_t g_da_amp;
static u32 g_da_arl_on;
static int g_da_athr;
static pthread_mutex_t g_da_amx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_da_acv = PTHREAD_COND_INITIALIZER;
/* 0 idle, 1 asked, 2 answered */
static char g_da_aname[64];
static int g_da_astate;

static int da_appr_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_DAAPPROVAL");
    return on;
}

static int da_alog(void) {
    return g_trace || getenv("PPCX_DALOG") != NULL;
}

static const void *da_appr_host_cb(void *disk, void *ctx) { /* this Mac's DA (our thread): ask the guest, wait */
    static const char *(*bsd)(void *);
    const char *n;
    mach_msg_header_t h;
    struct timespec ts;
    int r = 0;
    (void)ctx;
    if (!bsd) *(void **)&bsd = dlsym(RTLD_DEFAULT, "DADiskGetBSDName");
    if (!bsd || !(n = bsd(disk)) || !g_da_aport) return NULL;
    pthread_mutex_lock(&g_da_amx);
    snprintf(g_da_aname, sizeof g_da_aname, "%s", n);
    g_da_astate = 1;
    pthread_mutex_unlock(&g_da_amx);
    memset(&h, 0, sizeof h);
    h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    h.msgh_size = sizeof h;
    /* 'DAAP' */
    h.msgh_remote_port = g_da_aport;
    h.msgh_id = 0x44414150;
    if (mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 100, MACH_PORT_NULL) !=
        KERN_SUCCESS) {
        pthread_mutex_lock(&g_da_amx);
        g_da_astate = 0;
        pthread_mutex_unlock(&g_da_amx);
        return NULL;
    }
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    pthread_mutex_lock(&g_da_amx);
    while (g_da_astate == 1 && r == 0) r = pthread_cond_timedwait(&g_da_acv, &g_da_amx, &ts);
    if (da_alog())
        fprintf(stderr, "[da] unmount of %s: %s\n", g_da_aname,
            g_da_astate == 2 ? "the guest's approval callback ran" : "no answer in 5 s, approved");
    g_da_astate = 0;
    pthread_mutex_unlock(&g_da_amx);
    return NULL;
}

static void *da_appr_thread(void *a) {
    void *h = dlopen("/System/Library/Frameworks/DiskArbitration.framework/DiskArbitration", RTLD_LAZY);
    void *(*create)(CFAllocatorRef);
    void (*reg)(void *, CFDictionaryRef, const void *(*)(void *, void *), void *);
    void (*sched)(void *, CFRunLoopRef, CFStringRef);
    void *sess;
    (void)a;
    if (!h) return NULL;
    *(void **)&create = dlsym(h, "DAApprovalSessionCreate");
    *(void **)&reg = dlsym(h, "DARegisterDiskUnmountApprovalCallback");
    *(void **)&sched = dlsym(h, "DAApprovalSessionScheduleWithRunLoop");
    if (!create || !reg || !sched || !(sess = create(NULL))) return NULL;
    reg(sess, NULL, da_appr_host_cb, NULL);
    sched(sess, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    if (da_alog()) fprintf(stderr, "[da] native unmount approval session up\n");
    CFRunLoopRun();
    return NULL;
}

/* the guest's port and source, on the run loop of a session that has an unmount-approval callback; then our thread */
static void da_appr_setup(cpu_t *c) {
    ga_t rl = 0, mode = 0, sess = 0;
    u32 mk, ctx;
    ga_t src, a[5];
    int k, j;
    static u32 fmp, tramp;
    if (g_da_amp) return;
    for (k = 0; k < 8 && !rl; k++)
        if (g_da_ua[k].cb)
            for (j = 0; j < 8; j++)
                if (g_da_arl[j].sess && g_da_arl[j].sess == g_da_ua[k].sess) {
                    rl = g_da_arl[j].rl;
                    mode = g_da_arl[j].mode;
                    sess = g_da_arl[j].sess;
                    break;
                }
    /* (coreservicesd gives its approval session a dispatch queue - DASessionSetDispatchQueue: the main run loop's
       default mode hands the request to that queue) */
    for (k = 0; k < 8 && !rl; k++)
        if (g_da_ua[k].cb && da_is_sched(g_da_ua[k].sess)) {
            u32 cm = guest_sym("CoreFoundation", "_kCFRunLoopDefaultMode");
            rl = CF(CFRunLoopGetMain, 0, 0, 0, 0, 0);
            mode = cm ? ldp(cm) : 0;
            sess = g_da_ua[k].sess;
            if (!mode) rl = 0;
        }
    if (!rl) {
        if (da_alog()) fprintf(stderr, "[da] unmount approval: callback registered, its session not scheduled yet\n");
        return;
    }
    if (!fmp) fmp = guest_sym("CoreFoundation", "_CFMachPortCreateWithPort");
    if (!tramp) tramp = guest_sym("DiskArbitration", "_DAUnregisterApprovalCallback");
    if (!fmp || !tramp) return;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &g_da_aport) != KERN_SUCCESS) {
        g_da_aport = 0;
        return;
    }
    mk = guest_scratch_mark();
    ctx = guest_scratch(5 * WSZ);
    if (!ctx) {
        guest_scratch_release(mk);
        return;
    }
    stp(ctx + WSZ, DA_AMAGIC);
    a[0] = 0;
    a[1] = g_da_aport;
    a[2] = tramp;
    a[3] = ctx;
    a[4] = 0;
    g_da_amp = guest_call(c, fmp, 5, a);
    guest_scratch_release(mk);
    if (!g_da_amp) return;
    if ((src = CF(CFMachPortCreateRunLoopSource, 3, 0, g_da_amp, 0, 0))) CF(CFRunLoopAddSource, 3, rl, src, mode, 0);
    g_da_arl_on = rl;
    if (!g_da_athr) {
        pthread_t t;
        g_da_athr = 1;
        pthread_create(&t, NULL, da_appr_thread, NULL);
        pthread_detach(t);
    }
    if (da_alog())
        fprintf(stderr, "[da] unmount approval: session %08llx, guest port %u on run loop %08llx\n", (u64)sess,
            (unsigned)g_da_aport, (u64)rl);
}

/* DARegisterDiskUnmountApprovalCallback(session, match, callback, context) */
void svc_da_regunappr(cpu_t *c) {
    int k;
    if (!da_appr_on()) {
        hook_skip(0);
        return;
    }
    for (k = 0; k < 8 && g_da_ua[k].cb; k++);
    if (k < 8) {
        g_da_ua[k].sess = ga_of(c->gpr[3]);
        g_da_ua[k].cb = ga_of(c->gpr[5]);
        g_da_ua[k].ctx = ga_of(c->gpr[6]);
    }
    da_appr_setup(c);
    hook_skip(0);
}

void svc_da_asched(cpu_t *c) { /* DAApprovalSessionScheduleWithRunLoop(session, rl, mode) */
    int k;
    if (!da_appr_on() || !c->gpr[4]) {
        hook_skip(0);
        return;
    }
    for (k = 0; k < 8 && g_da_arl[k].sess && g_da_arl[k].sess != ga_of(c->gpr[3]); k++);
    if (k < 8) {
        g_da_arl[k].sess = ga_of(c->gpr[3]);
        g_da_arl[k].rl = ga_of(c->gpr[4]);
        g_da_arl[k].mode = ga_of(c->gpr[5]);
    }
    da_appr_setup(c);
    hook_skip(0);
}

static void da_appr_noteq(ga_t sess, ga_t q) {
    int k;
    for (k = 0; k < 8 && g_da_aq[k].sess && g_da_aq[k].sess != sess; k++);
    if (k < 8) {
        g_da_aq[k].sess = sess;
        g_da_aq[k].q = q;
    }
}

static void da_appr_run(cpu_t *c);

/* DAUnregisterApprovalCallback(session, callback, context), or our port's callout (port, msg, size, info). The
   callback is called on the dispatch queue its session was given, as on 10.6: called on coreservicesd's main
   run loop it waited for the observers' answers while the main thread could not serve their requests (wsmount
   hung after its will-unmount notification, in FSGetVolumeInfo). */
void svc_da_unregappr(cpu_t *c) {
    int k;
    ga_t q = 0;
    if (!g_da_amp || ga_of(c->gpr[3]) != g_da_amp || c->gpr[6] != DA_AMAGIC) {
        for (k = 0; k < 8; k++)
            if (g_da_ua[k].sess == ga_of(c->gpr[3]) && g_da_ua[k].cb == ga_of(c->gpr[4])) g_da_ua[k].cb = 0;
        hook_skip(0);
        return;
    }
    for (k = 0; k < 8 && !q; k++)
        if (g_da_ua[k].cb) {
            int j;
            for (j = 0; j < 8; j++)
                if (g_da_aq[j].sess == g_da_ua[k].sess) q = g_da_aq[j].q;
        }
    {
        static u32 fasync, tramp;
        if (!fasync) fasync = guest_sym("libSystem.B.dylib", "_dispatch_async_f");
        if (!tramp) tramp = guest_sym("DiskArbitration", "_DARegisterDiskPeekCallback");
        if (q && fasync && tramp) {
            reg_t sv[8];
            ga_t a[3] = {q, DA_AMAGIC2, tramp};
            int i;
            for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
            guest_call(c, fasync, 3, a);
            for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
            hook_skip(0);
            return;
        }
    }
    da_appr_run(c);
    hook_skip(0);
}

/* DARegisterDiskPeekCallback(session, match, order, callback, context) - accepted, never called - or our
   dispatch_async_f function (context) on the approval session's queue */
void svc_da_peek(cpu_t *c) {
    if (c->gpr[3] == DA_AMAGIC2) da_appr_run(c);
    hook_skip(0);
}

static void da_appr_run(cpu_t *c) {
    char nm[64];
    int k, any = 0;
    pthread_mutex_lock(&g_da_amx);
    snprintf(nm, sizeof nm, "%s", g_da_astate == 1 ? g_da_aname : "");
    pthread_mutex_unlock(&g_da_amx);
    if (nm[0]) {
        reg_t sv[8];
        ga_t tok = da_token(c, nm);
        int i;
        for (i = 0; i < 8; i++) sv[i] = c->gpr[3 + i];
        for (k = 0; k < 8; k++)
            if (g_da_ua[k].cb && tok) {
                ga_t a[2] = {tok, g_da_ua[k].ctx}, d = guest_call(c, g_da_ua[k].cb, 2, a);
                if (d) guest_cf_release(c, d);
                any++;
            }
        for (i = 0; i < 8; i++) c->gpr[3 + i] = sv[i];
        if (da_alog()) fprintf(stderr, "[da] unmount of %s: %d guest approval callback(s)\n", nm, any);
    }
    pthread_mutex_lock(&g_da_amx);
    if (g_da_astate == 1) g_da_astate = 2;
    pthread_cond_broadcast(&g_da_acv);
    pthread_mutex_unlock(&g_da_amx);
}

/* ---- CFUserNotification objects (unote.c has the one-call forms) ----
   10.6's CFUserNotificationCreate talks to the UNCUserNotification service in a way today's server refuses
   (unote.c), so it was left to fail: error 1102 and NULL. The notification is this Mac's now, behind a guest
   proxy: Create (the dictionary through its XML), ReceiveResponse (blocking, as the guest asked), the response
   dictionary and values (guest copies kept per notification), Cancel, Update. A run loop source for one is a
   source that never fires (no callout: the guest must poll or cancel). tests/ppc/unq. PPCX_NO_UNOTE=1: as before. */
#define UN_MAX 32

static struct {
    ga_t g, gd;
} g_un[UN_MAX];

static pthread_mutex_t g_un_mu = PTHREAD_MUTEX_INITIALIZER;

static double un_fpr(cpu_t *c, int k) {
    double d;
    u64 u = c->fpr[k];
    memcpy(&d, &u, 8);
    return d;
}

static CFUserNotificationRef un_native(ga_t g) {
    CFTypeRef n = px_unwrap(g);
    return n && CFGetTypeID(n) == CFUserNotificationGetTypeID() ? (CFUserNotificationRef)n : NULL;
}

static ga_t un_dict(ga_t g) {
    int k;
    ga_t r = 0;
    pthread_mutex_lock(&g_un_mu);
    for (k = 0; k < UN_MAX; k++)
        if (g_un[k].g == g) {
            r = g_un[k].gd;
            break;
        }
    pthread_mutex_unlock(&g_un_mu);
    return r;
}

static void un_keep(cpu_t *c, ga_t g, CFUserNotificationRef n) {
    CFDictionaryRef d = CFUserNotificationGetResponseDictionary(n);
    ga_t gd = d ? gplist(c, d) : 0, old = 0;
    int k, free_k = -1;
    pthread_mutex_lock(&g_un_mu);
    for (k = 0; k < UN_MAX; k++) {
        if (g_un[k].g == g) break;
        if (!g_un[k].g && free_k < 0) free_k = k;
    }
    if (k == UN_MAX) {
        static int rr;
        k = free_k >= 0 ? free_k : (rr++ % UN_MAX);
        old = g_un[k].gd;
        g_un[k].g = g;
        g_un[k].gd = gd;
    } else {
        old = g_un[k].gd;
        g_un[k].gd = gd;
    }
    pthread_mutex_unlock(&g_un_mu);
    if (old) guest_cf_release(c, old);
}

/* (allocator r3, timeout f1 [r4 r5], flags r6, SInt32 *error r7, dictionary r8) */
void svc_un_create(cpu_t *c) {
    CFPropertyListRef d = nplist(c, ga_of(ADF(8)));
    SInt32 err = 0;
    CFUserNotificationRef n;
    ga_t g = 0;
    if (d && CFGetTypeID(d) != CFDictionaryGetTypeID()) {
        CFRelease(d);
        d = NULL;
    }
    if (d && g_blue) {
        CFStringRef h = CFDictionaryGetValue((CFDictionaryRef)d, kCFUserNotificationAlertHeaderKey);
        CFStringRef m = CFDictionaryGetValue((CFDictionaryRef)d, kCFUserNotificationAlertMessageKey);
        char hb[256] = "", mb[512] = "";
        if (h && CFGetTypeID(h) == CFStringGetTypeID()) CFStringGetCString(h, hb, sizeof hb, kCFStringEncodingUTF8);
        if (m && CFGetTypeID(m) == CFStringGetTypeID()) CFStringGetCString(m, mb, sizeof mb, kCFStringEncodingUTF8);
        if ((strstr(hb, "Classic") && (strstr(hb, "copy") || strstr(hb, "Copying"))) ||
            (strstr(mb, "Classic") && (strstr(mb, "copy") || strstr(mb, "Copying")))) {
            CFMutableDictionaryRef md = CFDictionaryCreateMutableCopy(0, 0, (CFDictionaryRef)d);
            CFStringRef extra = CFSTR(
                "\n\nThis is expected behavior with extremely large files or content types not supported by Classic.");
            CFStringRef nm = (m && CFGetTypeID(m) == CFStringGetTypeID())
                                 ? CFStringCreateWithFormat(0, 0, CFSTR("%@%@"), m, extra)
                                 : CFRetain(extra);
            if (md && nm) {
                CFDictionarySetValue(md, kCFUserNotificationAlertMessageKey, nm);
                CFRelease(d);
                d = md;
            } else if (md)
                CFRelease(md);
            if (nm) CFRelease(nm);
        }
    }
    n = CFUserNotificationCreate(NULL, un_fpr(c, 1), (CFOptionFlags)ADF(6), &err, (CFDictionaryRef)d);
    if (d) CFRelease(d);
    if (ADF(7) && mem_mapped(ADF(7), 4)) st32(ADF(7), (u32)err);
    if (n) {
        g = px_wrap_own(c, n);
        CFRelease(n);
    }
    if (getenv("PPCX_UNLOG")) fprintf(stderr, "[unote] create -> %08llx (error %d)\n", (u64)g, (int)err);
    hook_skip(g);
}

void svc_un_receive(cpu_t *c) { /* (notification r3, timeout f1 [r4 r5], CFOptionFlags *responseFlags r6) */
    CFUserNotificationRef n = un_native(ga_of(c->gpr[3]));
    CFOptionFlags f = 0;
    SInt32 r;
    if (!n) {
        hook_skip((u32)-1);
        return;
    }
    r = CFUserNotificationReceiveResponse(n, un_fpr(c, 1), &f);
    if (ADF(6) && mem_mapped(ADF(6), WSZ)) stl(ADF(6), ga_of(f));
    un_keep(c, ga_of(c->gpr[3]), n);
    if (getenv("PPCX_UNLOG")) fprintf(stderr, "[unote] response %d flags %lx\n", (int)r, (unsigned long)f);
    hook_skip((u32)r);
}

void svc_un_respdict(cpu_t *c) {
    hook_skip(un_native(ga_of(c->gpr[3])) ? un_dict(ga_of(c->gpr[3])) : 0);
}

void svc_un_respvalue(cpu_t *c) { /* (notification, key, index): from the kept guest dictionary */
    ga_t gd = un_native(ga_of(c->gpr[3])) ? un_dict(ga_of(c->gpr[3])) : 0, v = 0, idx = ga_of(c->gpr[5]);
    if (gd && c->gpr[4] && (v = CF(CFDictionaryGetValue, 2, gd, c->gpr[4], 0, 0))) {
        if (CF(CFGetTypeID, 1, v, 0, 0, 0) == CF(CFArrayGetTypeID, 0, 0, 0, 0, 0))
            v = (s32)idx >= 0 && idx < CF(CFArrayGetCount, 1, v, 0, 0, 0) ? CF(CFArrayGetValueAtIndex, 2, v, idx, 0, 0)
                                                                          : 0;
        else if (idx)
            v = 0;
    }
    hook_skip(v);
}

void svc_un_cancel(cpu_t *c) {
    CFUserNotificationRef n = un_native(ga_of(c->gpr[3]));
    hook_skip(n ? (u32)CFUserNotificationCancel(n) : (u32)-1);
}

void svc_un_update(cpu_t *c) { /* (notification r3, timeout f1 [r4 r5], flags r6, dictionary r7) */
    CFUserNotificationRef n = un_native(ga_of(c->gpr[3]));
    CFPropertyListRef d;
    SInt32 r;
    if (!n) {
        hook_skip((u32)-1);
        return;
    }
    d = nplist(c, ga_of(ADF(7)));
    if (d && CFGetTypeID(d) != CFDictionaryGetTypeID()) {
        CFRelease(d);
        d = NULL;
    }
    r = CFUserNotificationUpdate(n, un_fpr(c, 1), (CFOptionFlags)ADF(6), (CFDictionaryRef)d);
    if (d) CFRelease(d);
    hook_skip((u32)r);
}

/* (allocator, notification, callout, order) */
void svc_un_rlsource(cpu_t *c) {
    hook_skip(un_native(ga_of(c->gpr[4])) ? sc_dummy_source(c) : 0);
}

/* Image Capture (ICA): 10.6's ImageCapture framework asks "Image Capture Extension" for everything with Apple
   events, after finding it running through Launch Services; a guest's Launch Services finds no process here, and
   every call failed with -600 (procNotFound) where Snow Leopard with no camera or scanner attached answers a device
   list that is empty. The device list object is answered here as that: its property dictionary {devices: ()}, no
   children (kICAIndexOutOfRangeErr for the first), notifications registered (none will come), no properties
   (kICAInvalidPropertyErr) - values measured on 10.6 (~/utit/icalq). With a camera attached, ica.m answers first. A
   completion routine is called before the call returns. PPCX_NO_ICA=1: the framework's own calls, as before. */
#define ICA_DEVLIST 0x49434c31u /* ('ICL1': the device list object; the extension's objects never reach the guest) */

int svc_ica_on(void) {
    return !getenv("PPCX_NO_ICA");
}

int ica_call(cpu_t *c, int f); /* ica.m: cameras */

/* header.err (OSErr at 0; ICAHeader is 6 bytes, 68k-aligned), the completion, the result */
static void ica_done(cpu_t *c, ga_t pb, int err) {
    u32 done = c->gpr[4];
    st16(pb, (u16)(s16)err);
    if (done) guest_call(c, done, 1, &pb);
    hook_skip((u32)(s32)err);
}

void svc_ica_devlist(cpu_t *c) { /* ICAGetDeviceList(pb, completion): object at 6 */
    ga_t pb = ga_of(c->gpr[3]);
    if (!pb) {
        hook_skip((u32)(s32)-50);
        return;
    }
    st32(pb + O64(6, 10), ICA_DEVLIST);
    ica_done(c, pb, 0);
}

/* ICACopyObjectPropertyDictionary(pb): object at 6, CFDictionaryRef *theDict at 10 */
void svc_ica_copydict(cpu_t *c) {
    ga_t pb = ga_of(c->gpr[3]), out;
    u32 tmp = 0, mk = guest_scratch_mark();
    if (ica_call(c, 0)) return;
    if (!pb || ld32(pb + O64(6, 10)) != ICA_DEVLIST) return;
    out = ldp(pb + O64(10, 14));
    /* (10.5's Image Capture gives none and takes the dictionary from the block in its completion) */
    if (!out && c->gpr[4]) {
        if (!(tmp = guest_scratch(WSZ))) return;
        stp(tmp, 0);
        stp(pb + O64(10, 14), out = tmp);
    }
    if (out) {
        CFArrayRef a = CFArrayCreate(0, 0, 0, &kCFTypeArrayCallBacks);
        const void *k[1] = {CFSTR("devices")}, *v[1] = {a};
        CFDictionaryRef dict =
            CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        stp(out, guest_cf_from_native(c, dict));
        CFRelease(dict);
        CFRelease(a);
    }
    ica_done(c, pb, out ? 0 : -50);
    if (tmp) {
        stp(pb + O64(10, 14), 0);
        guest_scratch_release(mk);
    }
}

void svc_ica_childcount(cpu_t *c) { /* ICAGetChildCount(pb): object at 6, count at 10 */
    ga_t pb = ga_of(c->gpr[3]);
    if (ica_call(c, 1)) return;
    if (!pb || ld32(pb + O64(6, 10)) != ICA_DEVLIST) return;
    st32(pb + O64(10, 14), 0);
    ica_done(c, pb, 0);
}

void svc_ica_nthchild(cpu_t *c) { /* ICAGetNthChild(pb): parent at 6 - none: kICAIndexOutOfRangeErr */
    ga_t pb = ga_of(c->gpr[3]);
    if (ica_call(c, 2)) return;
    if (!pb || ld32(pb + O64(6, 10)) != ICA_DEVLIST) return;
    ica_done(c, pb, -9907);
}

/* ICARegisterEventNotification / ICARegisterForEventNotification: object at 6 */
void svc_ica_register(cpu_t *c) {
    ga_t pb = ga_of(c->gpr[3]);
    if (ica_call(c, 100)) return;
    if (!pb || ld32(pb + O64(6, 10)) != ICA_DEVLIST) return;
    ica_done(c, pb, 0);
}

void svc_ica_propbytype(cpu_t *c) { /* ICAGetPropertyByType(pb): object at 6 - kICAInvalidPropertyErr */
    ga_t pb = ga_of(c->gpr[3]);
    if (ica_call(c, 10)) return;
    if (!pb || ld32(pb + O64(6, 10)) != ICA_DEVLIST) return;
    ica_done(c, pb, -9906);
}

/* the rest, with a camera (without one: the framework's own, as before) */
void svc_ica_objinfo(cpu_t *c) {
    ica_call(c, 3);
}

void svc_ica_parent(cpu_t *c) {
    ica_call(c, 4);
}

void svc_ica_root(cpu_t *c) {
    ica_call(c, 5);
}

void svc_ica_getrefcon(cpu_t *c) {
    ica_call(c, 6);
}

void svc_ica_setrefcon(cpu_t *c) {
    ica_call(c, 7);
}

void svc_ica_propcount(cpu_t *c) {
    ica_call(c, 8);
}

void svc_ica_nthprop(cpu_t *c) {
    ica_call(c, 9);
}

void svc_ica_propinfo(cpu_t *c) {
    ica_call(c, 11);
}

void svc_ica_propdata(cpu_t *c) {
    ica_call(c, 12);
}

void svc_ica_propparent(cpu_t *c) {
    ica_call(c, 13);
}

void svc_ica_thumb(cpu_t *c) {
    ica_call(c, 14);
}

void svc_ica_data(cpu_t *c) {
    ica_call(c, 15);
}

void svc_ica_download(cpu_t *c) {
    ica_call(c, 16);
}

void svc_ica_message(cpu_t *c) {
    ica_call(c, 17);
}

void svc_ica_open(cpu_t *c) {
    ica_call(c, 18);
}

void svc_ica_close(cpu_t *c) {
    ica_call(c, 19);
}

void svc_ica_registerfor(cpu_t *c) {
    if (!ica_call(c, 101)) svc_ica_register(c);
}

/* Undo groups and class posing. iWork's SFUtility poses SFUUndoManagerImposter as NSUndoManager when its first
   undo manager is made (-[SFUUndoManager init]), and its undo managers wait for +_endTopLevelGroupings - which AppKit
   sends at the end of each event, the imposter's version ending iWork's groups. -[NSApplication run] reads its
   NSUndoManager class reference once, at its start; the class it holds was renamed "%NSUndoManager" by the posing,
   so its messages kept going to Foundation's version, iWork's groups never ended, and Pages never counted a change:
   no dot in the close button, no save sheet on closing an edited document. (On Snow Leopard the first undo manager
   was evidently made before the run loop read the class.) A message to these class methods whose receiver is a
   class posed away ("%" name) goes to the class that now has the name. PPCX_NO_POSEFIX=1: as before. */
int svc_posefix_on(void) {
    return !getenv("PPCX_NO_POSEFIX");
}

/* Before a class method: when another class has posed as the receiver, the receiver becomes the class that has its
   name now (above). */
void svc_posefix(cpu_t *c) {
    static u32 getclass, msgsend;
    ga_t cls = ga_of(c->gpr[3]);
    u32 name;
    ga_t cur;
    /* (a posed-away class is renamed "%Name", its metaclass "_%Name") */
    if (WSZ == 8 || !cls || !mem_mapped(cls + 8, 4) || !(name = ld32(cls + 8)) || !mem_mapped(name, 2) ||
        ld8(name) != '%')
        return;
    if (!getclass) {
        getclass = guest_sym("libobjc.A.dylib", "_objc_getClass");
        msgsend = guest_sym("libobjc.A.dylib", "_objc_msgSend");
    }
    if (!getclass || !msgsend) return;
    {
        ga_t a = name + 1;
        cur = guest_call(c, getclass, 1, &a);
    }
    if (!cur || cur == cls) return;
    {
        ga_t a[4] = {cur, ga_of(c->gpr[4]), ga_of(c->gpr[5]), ga_of(c->gpr[6])};
        ga_t r;
        static int n;
        if (n++ < 3 && getenv("PPCX_POSELOG"))
            fprintf(stderr, "[pose] a message to posed-away class %08llx sent to %08llx instead\n", (u64)cls, (u64)cur);
        r = guest_call(c, msgsend, 4, a);
        hook_skip(r);
    }
}

/* ---- ColorSync display ICC profiles (host CGDisplayCopyColorSpace -> guest CMOpenProfile) ---- */
int svc_cs_on(void) {
    return !getenv("PPCX_NO_COLORSYNC");
}

/* Opens the color profile of display disp for the guest (a CMProfileRef in *out_prof): this Mac's ICC data in a
   file that the guest's ColorSync opens. */
static u32 cs_open_display_profile(cpu_t *c, CGDirectDisplayID disp, ga_t out_prof) {
    static u32 f_open;
    CGColorSpaceRef cs;
    CFDataRef icc;
    char path[256], tmp[300];
    int fd, ok;
    if (!out_prof) return (u32)-50;
    if (!f_open) f_open = guest_sym("ColorSync", "_CMOpenProfile");
    if (!f_open) return (u32)-1;
    if (!disp) disp = CGMainDisplayID();
    cs = CGDisplayCopyColorSpace(disp);
    if (!cs) return (u32)-1;
    icc = CGColorSpaceCopyICCData(cs);
    CGColorSpaceRelease(cs);
    if (!icc) return (u32)-1;
    snprintf(path, sizeof path, "/tmp/behistun_disp_%u_%u.icc", (unsigned)getuid(), (unsigned)disp);
    /* (a new file put in its place: never through somebody's link in /tmp, nor half written) */
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    if ((fd = mkstemp(tmp)) < 0) {
        CFRelease(icc);
        return (u32)-1;
    }
    ok = write(fd, CFDataGetBytePtr(icc), (size_t)CFDataGetLength(icc)) == CFDataGetLength(icc);
    close(fd);
    CFRelease(icc);
    if (!ok || rename(tmp, path)) {
        unlink(tmp);
        return (u32)-1;
    }
    /* CMProfileLocation: short locType, then the path at +2, in 64-bit (no mac68k alignment there) at +8: no display
       profile at all, and no color was converted */
    {
        u32 m = guest_scratch_mark(), loc = guest_scratch(1040);
        ga_t a[2];
        u32 r;
        if (!loc) {
            guest_scratch_release(m);
            return (u32)-1;
        }
        memset(GPTR(loc), 0, 1040);
        st16(loc, 5); /* cmPathBasedProfile = 5 */
        snprintf((char *)GPTR(loc + (WSZ == 8 ? 8 : 2)), 256, "%s", path);
        a[0] = out_prof;
        a[1] = loc;
        r = guest_call(c, f_open, 2, a);
        guest_scratch_release(m);
        return r;
    }
}

void svc_cs_GETBYAVID(cpu_t *c) {
    u32 r = cs_open_display_profile(c, (CGDirectDisplayID)c->gpr[3], ga_of(c->gpr[4]));
    if (r == 0) hook_skip(0);
}

void svc_cs_GETSYS(cpu_t *c) {
    u32 r = cs_open_display_profile(c, CGMainDisplayID(), ga_of(c->gpr[3]));
    if (r == 0) hook_skip(0);
}

/* ---- Devices: IOBluetooth, DiscRecording, ForceFeedback ---- */
int svc_dev_on(void) {
    return !getenv("PPCX_NO_DEVBRIDGE");
}

void svc_bt_AVAIL(cpu_t *c) {
    static int (*fn)(void);
    static int tried;
    (void)c;
    if (!tried) {
        tried = 1;
        void *h = dlopen("/System/Library/Frameworks/IOBluetooth.framework/IOBluetooth", RTLD_LAZY);
        if (h) *(void **)&fn = dlsym(h, "IOBluetoothLocalDeviceAvailable");
    }
    hook_skip(fn ? (u32)(fn() != 0) : 0);
}

void svc_bt_NHID(cpu_t *c) {
    static int (*fn)(void);
    static int tried;
    (void)c;
    if (!tried) {
        tried = 1;
        void *h = dlopen("/System/Library/Frameworks/IOBluetooth.framework/IOBluetooth", RTLD_LAZY);
        if (h) *(void **)&fn = dlsym(h, "IOBluetoothNumberOfAvailableHIDDevices");
    }
    hook_skip(fn ? (u32)fn() : 0);
}

/* FFERR_NOINTERFACE */
void svc_ff_NOIF(cpu_t *c) {
    (void)c;
    hook_skip(0x80000004u);
}

void svc_ff_OK(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

CFTypeRef svc_px_unwrap(ga_t g) {
    return px_unwrap(g);
}

/* ---- AddressBook C API bridge (host AddressBook.framework -> live Contacts) ---- */
int svc_ab_on(void) {
    return !getenv("PPCX_NO_ADDRESSBOOK");
}

static void *ab_sym(const char *name) {
    static void *h;
    if (!h) h = dlopen("/System/Library/Frameworks/AddressBook.framework/AddressBook", RTLD_LAZY);
    return h ? dlsym(h, name) : 0;
}

static ga_t ab_wrap_array(cpu_t *c, CFArrayRef na) {
    static u32 fmk, fapp;
    if (!na) return 0;
    if (!fmk) fmk = guest_sym("CoreFoundation", "_CFArrayCreateMutable");
    if (!fapp) fapp = guest_sym("CoreFoundation", "_CFArrayAppendValue");
    if (!fmk || !fapp) return 0;
    {
        CFIndex i, n = CFArrayGetCount(na);
        ga_t a[3] = {0, ga_of(n), 0}, ga = guest_call(c, fmk, 3, a);
        if (!ga) return 0;
        for (i = 0; i < n; i++) {
            CFTypeRef item = CFArrayGetValueAtIndex(na, i);
            ga_t g = item ? px_wrap_own(c, item) : 0;
            if (g) {
                a[0] = ga;
                a[1] = g;
                guest_call(c, fapp, 2, a);
            }
        }
        return ga;
    }
}

void svc_ab_SHARED(cpu_t *c) {
    static CFTypeRef (*fn)(void);
    if (!fn) *(void **)&fn = ab_sym("ABGetSharedAddressBook");
    {
        CFTypeRef ab = fn ? fn() : 0;
        hook_skip(ab ? px_wrap(c, ab) : 0);
    }
}

void svc_ab_PEOPLE(cpu_t *c) {
    static CFArrayRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABCopyArrayOfAllPeople");
    {
        CFTypeRef ab = px_unwrap(ga_of(c->gpr[3]));
        CFArrayRef arr = (fn && ab) ? fn(ab) : 0;
        ga_t r = ab_wrap_array(c, arr);
        if (arr) CFRelease(arr);
        hook_skip(r);
    }
}

void svc_ab_GROUPS(cpu_t *c) {
    static CFArrayRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABCopyArrayOfAllGroups");
    {
        CFTypeRef ab = px_unwrap(ga_of(c->gpr[3]));
        CFArrayRef arr = (fn && ab) ? fn(ab) : 0;
        ga_t r = ab_wrap_array(c, arr);
        if (arr) CFRelease(arr);
        hook_skip(r);
    }
}

void svc_ab_GMEMBERS(cpu_t *c) {
    static CFArrayRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABGroupCopyArrayOfAllMembers");
    {
        CFTypeRef g = px_unwrap(ga_of(c->gpr[3]));
        CFArrayRef arr = (fn && g) ? fn(g) : 0;
        ga_t r = ab_wrap_array(c, arr);
        if (arr) CFRelease(arr);
        hook_skip(r);
    }
}

void svc_ab_GSUBGROUPS(cpu_t *c) {
    static CFArrayRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABGroupCopyArrayOfAllSubgroups");
    {
        CFTypeRef g = px_unwrap(ga_of(c->gpr[3]));
        CFArrayRef arr = (fn && g) ? fn(g) : 0;
        ga_t r = ab_wrap_array(c, arr);
        if (arr) CFRelease(arr);
        hook_skip(r);
    }
}

static ga_t ab_val_to_guest(cpu_t *c, CFTypeRef v) {
    if (!v) return 0;
    {
        CFTypeID tid = CFGetTypeID(v);
        if (tid == CFStringGetTypeID() || tid == CFNumberGetTypeID() || tid == CFDateGetTypeID() ||
            tid == CFDataGetTypeID() || tid == CFBooleanGetTypeID())
            return guest_cf_from_native(c, v);
        return px_wrap_own(c, v); /* ABMultiValueRef or other AB object */
    }
}

void svc_ab_RECVAL(cpu_t *c) {
    static CFTypeRef (*fn)(CFTypeRef, CFStringRef);
    if (!fn) *(void **)&fn = ab_sym("ABRecordCopyValue");
    {
        CFTypeRef rec = px_unwrap(ga_of(c->gpr[3]));
        CFStringRef prop = guest_cfstring_native(c, ga_of(c->gpr[4]));
        CFTypeRef v = (fn && rec && prop) ? fn(rec, prop) : 0;
        ga_t r = ab_val_to_guest(c, v);
        if (prop) CFRelease(prop);
        if (v) CFRelease(v);
        hook_skip(r);
    }
}

void svc_ab_RECUID(cpu_t *c) {
    static CFStringRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABRecordCopyUniqueId");
    {
        CFTypeRef rec = px_unwrap(ga_of(c->gpr[3]));
        CFStringRef s = (fn && rec) ? fn(rec) : 0;
        ga_t r = s ? guest_cf_from_native(c, s) : 0;
        if (s) CFRelease(s);
        hook_skip(r);
    }
}

void svc_ab_RECTYPE(cpu_t *c) {
    static CFStringRef (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABRecordCopyRecordType");
    {
        CFTypeRef rec = px_unwrap(ga_of(c->gpr[3]));
        CFStringRef s = (fn && rec) ? fn(rec) : 0;
        ga_t r = s ? guest_cf_from_native(c, s) : 0;
        if (s) CFRelease(s);
        hook_skip(r);
    }
}

void svc_ab_MVCOUNT(cpu_t *c) {
    static CFIndex (*fn)(CFTypeRef);
    if (!fn) *(void **)&fn = ab_sym("ABMultiValueCount");
    {
        CFTypeRef mv = px_unwrap(ga_of(c->gpr[3]));
        hook_skip((fn && mv) ? ga_of(fn(mv)) : 0);
    }
}

void svc_ab_MVVAL(cpu_t *c) {
    static CFTypeRef (*fn)(CFTypeRef, CFIndex);
    if (!fn) *(void **)&fn = ab_sym("ABMultiValueCopyValueAtIndex");
    {
        CFTypeRef mv = px_unwrap(ga_of(c->gpr[3]));
        CFTypeRef v = (fn && mv) ? fn(mv, (CFIndex)c->gpr[4]) : 0;
        ga_t r = ab_val_to_guest(c, v);
        if (v) CFRelease(v);
        hook_skip(r);
    }
}

void svc_ab_MVLABEL(cpu_t *c) {
    static CFStringRef (*fn)(CFTypeRef, CFIndex);
    if (!fn) *(void **)&fn = ab_sym("ABMultiValueCopyLabelAtIndex");
    {
        CFTypeRef mv = px_unwrap(ga_of(c->gpr[3]));
        CFStringRef s = (fn && mv) ? fn(mv, (CFIndex)c->gpr[4]) : 0;
        ga_t r = s ? guest_cf_from_native(c, s) : 0;
        if (s) CFRelease(s);
        hook_skip(r);
    }
}

/* ---- QuickTime SequenceGrabber camera discovery & clean lifecycle (via host AVFoundation) ---- */
int svc_sg_on(void) {
    return !getenv("PPCX_NO_SG");
}

static int sg_host_cam_count(void) {
    static void *avf;
    if (!avf) avf = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY);
    if (!avf) return 0;
    {
        id cls = (id)objc_getClass("AVCaptureDevice");
        if (!cls) return 0;
        id devs =
            ((id (*)(id, SEL, id))objc_msgSend)(cls, sel_registerName("devicesWithMediaType:"), (id)CFSTR("vide"));
        return devs ? (int)((unsigned long (*)(id, SEL))objc_msgSend)(devs, sel_registerName("count")) : 0;
    }
}

void svc_sg_INIT(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void svc_sg_NEWCHAN(cpu_t *c) {
    u32 mtype = c->gpr[4];
    ga_t out = ga_of(c->gpr[5]);
    if (mtype == 0x76696465u /* 'vide' */ && sg_host_cam_count() <= 0) {
        if (out) st32(out, 0);
        hook_skip((u32)(s32)-9405); /* couldntGetRequiredComponent: no camera attached */
        return;
    }
    if (out) st32(out, 0x53470001u);
    hook_skip(0);
}

static u32 g_sg_proc;
static ga_t g_sg_refcon, g_sg_gbuf;
static size_t g_sg_gcap;
static int g_sg_lastseq;

void svc_sg_DATAPROC(cpu_t *c) {
    g_sg_proc = c->gpr[4];
    g_sg_refcon = ga_of(c->gpr[5]);
    hook_skip(0);
}

void svc_sg_START(cpu_t *c) {
    extern int appkit_sg_start(void);
    (void)c;
    appkit_sg_start();
    hook_skip(0);
}

void svc_sg_STOP(cpu_t *c) {
    extern void appkit_sg_stop(void);
    (void)c;
    appkit_sg_stop();
    hook_skip(0);
}

/* SGGetChannelDeviceList: this Mac's cameras. */
void svc_sg_DEVLIST(cpu_t *c) {
    ga_t out = ga_of(c->gpr[5]);
    static void *avf;
    static u32 fnewh;
    if (!out) {
        hook_skip((u32)(s32)-50);
        return;
    }
    if (!avf) avf = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY);
    if (!fnewh) fnewh = guest_sym("CarbonCore", "_NewHandleClear");
    {
        id cls = avf ? (id)objc_getClass("AVCaptureDevice") : 0;
        id devs =
            cls ? ((id (*)(id, SEL, id))objc_msgSend)(cls, sel_registerName("devicesWithMediaType:"), (id)CFSTR("vide"))
                : 0;
        int n = devs ? (int)((unsigned long (*)(id, SEL))objc_msgSend)(devs, sel_registerName("count")) : 0, i;
        if (n > 16) n = 16;
        if (!fnewh) {
            st32(out, 0);
            hook_skip((u32)(s32)-108);
            return;
        }
        {
            u32 sz = (u32)(8 + (n > 0 ? n : 1) * 80);
            ga_t a[1] = {sz};
            ga_t h = guest_call(c, fnewh, 1, a);
            if (!h) {
                st32(out, 0);
                hook_skip((u32)(s32)-108);
                return;
            }
            {
                u32 p = ld32(h);
                if (p) {
                    st16(p, (u16)n);
                    st16(p + 2, 0);
                    st32(p + 4, 0);
                    for (i = 0; i < n; i++) {
                        id d = ((id (*)(id, SEL, unsigned long))objc_msgSend)(
                            devs, sel_registerName("objectAtIndex:"), (unsigned long)i);
                        id nm = d ? ((id (*)(id, SEL))objc_msgSend)(d, sel_registerName("localizedName")) : 0;
                        const char *u8s =
                            nm ? ((const char *(*)(id, SEL))objc_msgSend)(nm, sel_registerName("UTF8String"))
                               : "Camera";
                        size_t L = u8s ? strlen(u8s) : 0;
                        u32 e = p + 8u + (u32)i * 80u;
                        if (L > 63) L = 63;
                        *(u8 *)GPTR(e) = (u8)L;
                        if (L) memcpy(GPTR(e + 1), u8s, L);
                    }
                }
            }
            st32(out, h);
            hook_skip(0);
        }
    }
}

void svc_sg_DISPDEVLIST(cpu_t *c) {
    ga_t h = ga_of(c->gpr[4]);
    static u32 fdisph;
    if (!fdisph) fdisph = guest_sym("CarbonCore", "_DisposeHandle");
    if (h && fdisph) {
        ga_t a[1] = {h};
        guest_call(c, fdisph, 1, a);
    }
    hook_skip(0);
}

/* SGIdle: hands the newest camera frame to the program's data procedure. */
void svc_sg_IDLE(cpu_t *c) {
    extern int appkit_sg_poll_frame(u8 **, size_t *, int *);
    u8 *buf = 0;
    size_t len = 0;
    if (g_sg_proc && appkit_sg_poll_frame(&buf, &len, &g_sg_lastseq)) {
        if (len > g_sg_gcap) {
            if (g_sg_gbuf) mem_free(g_sg_gbuf, ga_of(g_sg_gcap));
            g_sg_gbuf = mem_alloc(0x10000000u, ga_of(((len + 4095) & ~(ga_t)4095u)), MEM_ANYWHERE);
            g_sg_gcap = g_sg_gbuf ? ((len + 4095) & ~4095u) : 0;
        }
        if (g_sg_gbuf && len <= g_sg_gcap) {
            u32 m = guest_scratch_mark(), offp = guest_scratch(4);
            ga_t a[8];
            memcpy(GPTR(g_sg_gbuf), buf, len);
            st32(offp, 0);
            a[0] = 0x53470001u;
            a[1] = g_sg_gbuf;
            a[2] = (ga_t)len;
            a[3] = offp;
            a[4] = 0;
            a[5] = 0;
            a[6] = 0;
            a[7] = g_sg_refcon;
            guest_call(c, g_sg_proc, 8, a);
            guest_scratch_release(m);
        }
        free(buf);
    }
    hook_skip(0);
}

void svc_sg_OK(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

/* ---- Virtual .kext user-space IOKit driver shim (AppleSMC) ----
   PowerPC hardware monitors (iStat, Temperature Monitor, CoconutBattery, etc.) open AppleSMC via
   IOServiceGetMatchingService("AppleSMC") -> IOServiceOpen -> IOConnectCallStructMethod(selector 2, SMCKeyData_t).
   On Apple silicon and in a VM there is no such device, or its 80-byte SMCKeyData_t is in the other byte order.
   This shim answers in the process, without a kernel extension. ITS VALUES ARE MADE UP (CPU 42.5 C, battery 31 C,
   fan 2000 rpm, anything else 35 C): they keep such a program running and say nothing about this Mac.
   PPCX_NO_VKEXT=1 disables. */
int svc_vkext_on(void) {
    return !getenv("PPCX_NO_VKEXT");
}

#define VKEXT_SMC_SVC 0x564b0001u
#define VKEXT_SMC_CONN 0x564b0101u

void svc_vkext_SERVICE(cpu_t *c) {
    /* intercept IOServiceGetMatchingService("AppleSMC") when no host service or to wrap with virtual kext */
    CFDictionaryRef nd = iok_dict(c, ga_of(c->gpr[4]));
    if (nd && CFGetTypeID(nd) == CFDictionaryGetTypeID()) {
        CFStringRef cl = CFDictionaryGetValue(nd, CFSTR("IOProviderClass"));
        if (cl && CFGetTypeID(cl) == CFStringGetTypeID() && CFEqual(cl, CFSTR("AppleSMC"))) {
            CFRelease(nd);
            guest_cf_release(c, ga_of(c->gpr[4]));
            hook_skip(VKEXT_SMC_SVC);
            return;
        }
    }
    if (nd) CFRelease(nd);
    svc_iok_service(c);
}

void svc_vkext_OPEN(cpu_t *c) {
    if (c->gpr[3] == VKEXT_SMC_SVC) {
        if (c->gpr[6]) st32(c->gpr[6], VKEXT_SMC_CONN);
        hook_skip(0);
    }
}

void svc_vkext_CLOSE(cpu_t *c) {
    if (c->gpr[3] == VKEXT_SMC_CONN) hook_skip(0);
}

void svc_vkext_CALLSTRUCT(cpu_t *c) {
    /* IOConnectCallStructMethod(conn, selector, inStruct, inSize, outStruct, outSizePtr) */
    if (c->gpr[3] != VKEXT_SMC_CONN) return;
    u32 sel = c->gpr[4];
    ga_t in_a = ga_of(c->gpr[5]);
    u32 in_sz = c->gpr[6];
    ga_t out_a = ga_of(c->gpr[7]), out_szp = ga_of(c->gpr[8]);
    u32 out_sz = out_szp ? (u32)ldl(out_szp) : 0;
    if (sel == 2 && in_sz >= 80 && out_sz >= 80 && in_a && out_a && mem_mapped(in_a, 80) && mem_mapped(out_a, 80)) {
        u32 key = ld32(in_a);
        u8 cmd = ld8(in_a + 42);
        memset(GPTR(out_a), 0, 80);
        st32(out_a, key);
        if (cmd == 9 /* SMC_CMD_READ_KEYINFO */) {
            /* ui32 */
            if (key == 0x234b4559u /* #KEY */) {
                st32(out_a + 28, 4);
                st32(out_a + 32, 0x75693332u);
            }
            /* sp78 */
            else {
                st32(out_a + 28, 2);
                st32(out_a + 32, 0x73703738u);
            }
        } else if (cmd == 5 /* SMC_CMD_READ_BYTES */) {
            if (key == 0x234b4559u /* #KEY */) {
                st32(out_a + 48, 3);
            } else if (key == 0x54433050u /* TC0P: CPU temp 42.5C in sp78 */) {
                st8(out_a + 48, 42);
                st8(out_a + 49, 128);
            } else if (key == 0x54423054u /* TB0T: Battery temp 31.0C in sp78 */) {
                st8(out_a + 48, 31);
                st8(out_a + 49, 0);
            } else if (key == 0x46304163u /* F0Ac: Fan 0 RPM 2000 in fpe2 */) {
                st8(out_a + 48, 0x1f);
                st8(out_a + 49, 0x40);
            } else {
                st8(out_a + 48, 35);
                st8(out_a + 49, 0);
            }
        }
        stl(out_szp, 80);
        hook_skip(0);
        return;
    }
    hook_skip(0);
}
