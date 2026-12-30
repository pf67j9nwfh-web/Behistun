/* cfnsq: CFNetServices (Bonjour through CoreFoundation, as iTunes-era sharing and chat apps use it): register a
   service of a private type on this machine, browse for it until our own name shows up, resolve it to its port,
   then cancel. And CFXMLParser / CFXMLTree (CoreFoundation's old XML parser).
   gcc -arch ppc -O1 -o cfnsq cfnsq.c -framework CoreServices -framework CoreFoundation */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>

static int g_reg, g_found, g_port = -1;
static CFStringRef g_name;

static void reg_cb(CFNetServiceRef s, CFStreamError *e, void *i) {
    (void)s;
    (void)i;
    g_reg = e->error == 0 ? 1 : -1;
}

static void browse_cb(CFNetServiceBrowserRef b, CFOptionFlags f, CFTypeRef d, CFStreamError *e, void *i) {
    (void)b;
    (void)i;
    (void)e;
    if (!(f & kCFNetServiceFlagIsDomain) && !(f & kCFNetServiceFlagRemove) &&
        CFEqual(CFNetServiceGetName((CFNetServiceRef)d), g_name)) {
        CFStreamError er;
        CFNetServiceRef s = (CFNetServiceRef)d;
        g_found = 1;
        if (CFNetServiceResolveWithTimeout(s, 5.0, &er)) {
            CFArrayRef a = CFNetServiceGetAddressing(s);
            CFIndex k;
            for (k = 0; a && k < CFArrayGetCount(a); k++) {
                const struct sockaddr *sa = (const struct sockaddr *)CFDataGetBytePtr(CFArrayGetValueAtIndex(a, k));
                if (sa->sa_family == AF_INET) g_port = ntohs(((const struct sockaddr_in *)sa)->sin_port);
            }
        }
    }
}

static void xml(void) {
    const char *doc = "<?xml version=\"1.0\"?><root a=\"1\"><item>one</item><item>two</item><!-- c --></root>";
    CFDataRef d = CFDataCreate(NULL, (const UInt8 *)doc, strlen(doc));
    CFXMLTreeRef t = CFXMLTreeCreateFromData(NULL, d, NULL, kCFXMLParserSkipWhitespace, kCFXMLNodeCurrentVersion);
    int items = 0;
    CFIndex i, n;
    if (t) {
        CFXMLTreeRef root = NULL;
        for (i = 0, n = CFTreeGetChildCount(t); i < n; i++) {
            CFXMLTreeRef c = CFTreeGetChildAtIndex(t, i);
            if (CFXMLNodeGetTypeCode(CFXMLTreeGetNode(c)) == kCFXMLNodeTypeElement) root = c;
        }
        for (i = 0, n = root ? CFTreeGetChildCount(root) : 0; i < n; i++)
            if (CFXMLNodeGetTypeCode(CFXMLTreeGetNode(CFTreeGetChildAtIndex(root, i))) == kCFXMLNodeTypeElement)
                items++;
        printf("CFXMLTree: parsed, root %s, item elements %d\n", root ? "found" : "missing", items);
        CFRelease(t);
    } else
        printf("CFXMLTree: failed\n");
    CFRelease(d);
}

int main(void) {
    char nm[64];
    CFNetServiceRef s;
    CFNetServiceBrowserRef b;
    CFStreamError e;
    CFNetServiceClientContext ctx = {0, NULL, NULL, NULL, NULL};
    int i;
    setvbuf(stdout, NULL, _IONBF, 0);
    xml();
    snprintf(nm, sizeof nm, "behistun-cfnsq-%d", (int)getpid());
    g_name = CFStringCreateWithCString(NULL, nm, kCFStringEncodingUTF8);
    s = CFNetServiceCreate(NULL, CFSTR("local."), CFSTR("_bhcfnsq._tcp"), g_name, 4242);
    CFNetServiceSetClient(s, reg_cb, &ctx);
    CFNetServiceScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("register started %d\n", CFNetServiceRegisterWithOptions(s, 0, &e));
    b = CFNetServiceBrowserCreate(NULL, browse_cb, &ctx);
    CFNetServiceBrowserScheduleWithRunLoop(b, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("browse started %d\n", CFNetServiceBrowserSearchForServices(b, CFSTR("local."), CFSTR("_bhcfnsq._tcp"), &e));
    for (i = 0; i < 100 && !(g_found && g_port >= 0); i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    printf("registration error-free %d, found our service %d, resolved port %d\n", g_reg >= 0, g_found, g_port);
    CFNetServiceBrowserInvalidate(b);
    CFRelease(b);
    CFNetServiceCancel(s);
    CFNetServiceUnscheduleFromRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    CFRelease(s);
    printf("done\n");
    return 0;
}
