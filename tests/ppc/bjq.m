/* bjq: Bonjour - dns_sd (DNSServiceRegister, Browse, Resolve) and NSNetService (publish, browse, resolve)
   on the probe's own _bhtest._tcp service (local, brief). Facts only. */
#import <Foundation/Foundation.h>
#include <dns_sd.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/select.h>
static char g_name[64];
static int g_reg, g_found, g_port = -1;

static void pump(DNSServiceRef r, double secs) {
    int fd = DNSServiceRefSockFD(r);
    double t;
    for (t = 0; t < secs; t += 0.1) {
        fd_set s;
        struct timeval tv = {0, 100000};
        FD_ZERO(&s);
        FD_SET(fd, &s);
        if (select(fd + 1, &s, 0, 0, &tv) > 0) DNSServiceProcessResult(r);
        if (g_reg && g_found && g_port >= 0) break;
    }
}

static void regcb(
    DNSServiceRef r, DNSServiceFlags f, DNSServiceErrorType e, const char *n, const char *t, const char *d, void *c) {
    if (!e) g_reg = 1;
}

static void rescb(DNSServiceRef r, DNSServiceFlags f, uint32_t i, DNSServiceErrorType e, const char *fn, const char *h,
    uint16_t port, uint16_t tl, const unsigned char *txt, void *c) {
    if (!e) g_port = ntohs(port);
}

static void brcb(DNSServiceRef r, DNSServiceFlags f, uint32_t i, DNSServiceErrorType e, const char *n, const char *t,
    const char *d, void *c) {
    if (!e && (f & kDNSServiceFlagsAdd) && !strcmp(n, g_name)) {
        DNSServiceRef rr;
        g_found = 1;
        if (!DNSServiceResolve(&rr, 0, i, n, t, d, rescb, 0)) {
            pump(rr, 5);
            DNSServiceRefDeallocate(rr);
        }
    }
}

@interface B : NSObject {
  @public
    int found, resolved, published;
    NSNetService *svc;
    NSString *want;
}
@end
@implementation B

- (void)netServiceDidPublish:(NSNetService *)s {
    published = 1;
}

- (void)netServiceBrowser:(NSNetServiceBrowser *)b didFindService:(NSNetService *)s moreComing:(BOOL)m {
    if ([[s name] isEqual:want]) {
        found = 1;
        svc = [s retain];
        [s setDelegate:self];
        [s resolveWithTimeout:5];
    }
}

- (void)netServiceDidResolveAddress:(NSNetService *)s {
    if ([s port] == 4322) resolved = 1;
}

@end

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    DNSServiceRef reg = 0, br = 0;
    DNSServiceErrorType e;
    int i;
    snprintf(g_name, sizeof g_name, "BhProbe %d", getpid());
    e = DNSServiceRegister(&reg, 0, 0, g_name, "_bhtest._tcp", NULL, NULL, htons(4321), 0, NULL, regcb, NULL);
    printf("DNSServiceRegister %d\n", e);
    if (!e) pump(reg, 5);
    printf("registered %d\n", g_reg);
    e = DNSServiceBrowse(&br, 0, 0, "_bhtest._tcp", NULL, brcb, NULL);
    printf("DNSServiceBrowse %d\n", e);
    if (!e) {
        pump(br, 8);
        DNSServiceRefDeallocate(br);
    }
    printf("found own %d resolved port %d\n", g_found, g_port);
    if (reg) DNSServiceRefDeallocate(reg);
    {
        B *b = [B new];
        NSString *nm = [NSString stringWithFormat:@"BhProbeNS %d", getpid()];
        NSNetService *ps = [[NSNetService alloc] initWithDomain:@"" type:@"_bhtest._tcp." name:nm port:4322];
        NSNetServiceBrowser *nb = [NSNetServiceBrowser new];
        b->want = nm;
        [ps setDelegate:b];
        [ps publish];
        [nb setDelegate:b];
        [nb searchForServicesOfType:@"_bhtest._tcp." inDomain:@""];
        for (i = 0; i < 150 && !(b->published && b->found && b->resolved); i++)
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
        printf("NSNetService published %d found %d resolved %d\n", b->published, b->found, b->resolved);
        [nb stop];
        [ps stop];
    }
    [p release];
    return 0;
}
