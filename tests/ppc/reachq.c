/* reachq: SystemConfiguration's network reachability - by address (loopback, a private LAN address, a
   documentation address) and by name (localhost, a name that does not exist under .invalid), flags as
   reachable / local / direct / connection-required, synchronously and with a callback on the run loop; the
   DNS configuration SystemConfiguration reads for name lookups (dns_configuration_copy, resolver count > 0).
   gcc -arch ppc -O1 -o reachq reachq.c -framework SystemConfiguration -framework CoreFoundation */
#include <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

/* (first field of dns_config_t) */
typedef struct {
    int32_t n_resolver;
} dns_config_head;

extern void *dns_configuration_copy(void);
extern void dns_configuration_free(void *);

static void show(const char *what, SCNetworkReachabilityRef r) {
    SCNetworkConnectionFlags f = 0;
    Boolean ok = SCNetworkReachabilityGetFlags(r, &f);
    printf("%-28s ok %d reachable %d local %d direct %d connreq %d\n", what, ok, (f & kSCNetworkFlagsReachable) != 0,
        (f & kSCNetworkFlagsIsLocalAddress) != 0, (f & kSCNetworkFlagsIsDirect) != 0,
        (f & kSCNetworkFlagsConnectionRequired) != 0);
}

static SCNetworkReachabilityRef by_addr(const char *ip) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    inet_aton(ip, &a.sin_addr);
    return SCNetworkReachabilityCreateWithAddress(NULL, (struct sockaddr *)&a);
}

static int g_cb;
static SCNetworkConnectionFlags g_cbf;

static void cb(SCNetworkReachabilityRef r, SCNetworkConnectionFlags f, void *info) {
    g_cb++;
    g_cbf = f;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

int main(void) {
    SCNetworkReachabilityRef r;
    {
        void *d = dns_configuration_copy();
        printf("dns configuration %s, resolvers %s\n", d ? "copied" : "NULL",
            d && ((dns_config_head *)d)->n_resolver > 0 ? "some" : "none");
        if (d) dns_configuration_free(d);
    }
    r = by_addr("127.0.0.1");
    show("127.0.0.1", r);
    CFRelease(r);
    r = by_addr("192.0.2.1");
    show("192.0.2.1 (TEST-NET)", r);
    CFRelease(r);
    r = SCNetworkReachabilityCreateWithName(NULL, "localhost");
    show("name localhost", r);
    CFRelease(r);
    r = SCNetworkReachabilityCreateWithName(NULL, "nothing-here.invalid");
    show("name nothing-here.invalid", r);
    {
        SCNetworkReachabilityContext ctx = {0, NULL, NULL, NULL, NULL};
        Boolean s = SCNetworkReachabilitySetCallback(r, cb, &ctx);
        Boolean sch = SCNetworkReachabilityScheduleWithRunLoop(r, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, false);
        printf("callback set %d scheduled %d, called %s, reachable %d\n", s, sch, g_cb ? "yes" : "no",
            (g_cbf & kSCNetworkFlagsReachable) != 0);
        SCNetworkReachabilityUnscheduleFromRunLoop(r, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    }
    CFRelease(r);
    {
        SCNetworkConnectionFlags f = 0;
        Boolean ok = SCNetworkCheckReachabilityByName("localhost", &f);
        printf(
            "SCNetworkCheckReachabilityByName localhost ok %d reachable %d\n", ok, (f & kSCNetworkFlagsReachable) != 0);
    }
    printf("done\n");
    return 0;
}
