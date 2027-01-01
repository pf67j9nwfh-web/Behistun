/* nameq NAME...: is each server found, by every way a program has to look one up (OAH_BLOCKED_NAMES, blocked.h)?
   A line for each: found or not, and "slow" if it took over 2 s. tests/blocked_names.sh runs it. On Snow Leopard:
   gcc -w -arch ppc -arch ppc64 -arch i386 -arch x86_64 -isysroot /Developer/SDKs/MacOSX10.5.sdk
       -mmacosx-version-min=10.5 -o nameq nameq.m -framework Foundation -framework CoreServices
       -framework SystemConfiguration -lresolv */
#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <arpa/nameser.h>
#include <dns_sd.h>
#include <netdb.h>
#include <resolv.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>

static double t0;
static int g_done;

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static void say(const char *how, const char *nm, int ok) {
    printf("%-16s %-24s %s%s\n", how, nm, ok ? "found" : "not found", now() - t0 > 2 ? " slow" : "");
    fflush(stdout);
    t0 = now();
}

static void host_cb(CFHostRef h, CFHostInfoType t, const CFStreamError *e, void *i) {
    g_done = e && e->error ? -1 : 1;
}

static void dns_cb(DNSServiceRef r, DNSServiceFlags f, uint32_t i, DNSServiceErrorType e, const char *n, uint16_t t,
    uint16_t c, uint16_t l, const void *d, uint32_t ttl, void *x) {
    g_done = e ? -1 : 1;
}

static void look_up(const char *nm) {
    NSString *s = [NSString stringWithUTF8String:nm];
    struct addrinfo h = {0}, *r = 0;
    struct hostent *he;
    int e;
    unsigned char ans[2048];
    t0 = now();
    h.ai_socktype = SOCK_STREAM;
    e = getaddrinfo(nm, "80", &h, &r);
    say("getaddrinfo", nm, !e && r);
    he = gethostbyname(nm);
    if (!he && h_errno != HOST_NOT_FOUND) printf("  h_errno %d\n", h_errno);
    say("gethostbyname", nm, he != 0);
    say("gethostbyname2", nm, gethostbyname2(nm, AF_INET) != 0);
    say("getipnodebyname", nm, getipnodebyname(nm, AF_INET, 0, &e) != 0);
    say("res_query", nm, res_query(nm, ns_c_in, ns_t_a, ans, sizeof ans) > 0);
    {
        CFHostRef ch = CFHostCreateWithName(0, (CFStringRef)s);
        CFStreamError se;
        CFHostClientContext x = {0};
        Boolean b = CFHostStartInfoResolution(ch, kCFHostAddresses, &se);
        say("CFHost", nm, b && CFHostGetAddressing(ch, 0));
        CFRelease(ch);
        ch = CFHostCreateWithName(0, (CFStringRef)s);
        CFHostSetClient(ch, host_cb, &x);
        CFHostScheduleWithRunLoop(ch, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        g_done = CFHostStartInfoResolution(ch, kCFHostAddresses, &se) ? 0 : -1;
        while (!g_done && now() - t0 < 10) CFRunLoopRunInMode(kCFRunLoopDefaultMode, .2, true);
        say("CFHost async", nm, g_done > 0);
        CFRelease(ch);
    }
    {
        NSURLResponse *rs = nil;
        NSError *er = nil;
        NSURL *u = [NSURL URLWithString:[NSString stringWithFormat:@"http://%@/", s]];
        NSData *d = [NSURLConnection
            sendSynchronousRequest:[NSURLRequest requestWithURL:u
                                                    cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                timeoutInterval:10]
                 returningResponse:&rs
                             error:&er];
        if (!d || !rs) printf("  error %d\n", (int)[er code]);
        say("NSURLConnection", nm, d && rs);
    }
    {
        SCNetworkReachabilityRef sr = SCNetworkReachabilityCreateWithName(0, nm);
        SCNetworkConnectionFlags f = 0;
        Boolean b = SCNetworkReachabilityGetFlags(sr, &f);
        say("Reachability", nm, b && (f & kSCNetworkFlagsReachable));
    }
    {
        DNSServiceRef dr = 0;
        g_done = DNSServiceQueryRecord(&dr, 0, 0, nm, kDNSServiceType_A, kDNSServiceClass_IN, dns_cb, 0) ? -1 : 0;
        if (!g_done) {
            fd_set fs;
            struct timeval tv = {5, 0};
            FD_ZERO(&fs);
            FD_SET(DNSServiceRefSockFD(dr), &fs);
            if (select(DNSServiceRefSockFD(dr) + 1, &fs, 0, 0, &tv) > 0) DNSServiceProcessResult(dr);
            DNSServiceRefDeallocate(dr);
        }
        say("DNSService", nm, g_done > 0);
    }
}

int main(int c, char **v) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    while (*++v) look_up(*v);
    [p release];
    return 0;
}
