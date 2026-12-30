/* bonjq: Bonjour (dns_sd) - register a service of our own on this Mac, browse for its type and find it, resolve it
   to its port, and the TXT record; iChat, iTunes and iPhoto sharing, and many games' LAN play do this.
   gcc -arch ppc -O1 -o bonjq bonjq.c */
#include <dns_sd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/select.h>
#include <arpa/inet.h>

static char g_name[64];
static int g_reg, g_found, g_port, g_txt;

static void reg_cb(DNSServiceRef s, DNSServiceFlags f, DNSServiceErrorType e, const char *name, const char *type,
    const char *dom, void *ctx) {
    (void)s;
    (void)f;
    (void)type;
    (void)dom;
    (void)ctx;
    if (!e && !strcmp(name, g_name)) g_reg = 1;
}

static void res_cb(DNSServiceRef s, DNSServiceFlags f, uint32_t ifi, DNSServiceErrorType e, const char *full,
    const char *host, uint16_t port, uint16_t tl, const unsigned char *txt, void *ctx) {
    uint8_t vl = 0;
    const void *v;
    (void)s;
    (void)f;
    (void)ifi;
    (void)full;
    (void)host;
    (void)ctx;
    if (e) return;
    g_port = ntohs(port);
    v = TXTRecordGetValuePtr(tl, txt, "who", &vl);
    if (v && vl == 8 && !memcmp(v, "behistun", 8)) g_txt = 1;
}

static void browse_cb(DNSServiceRef s, DNSServiceFlags f, uint32_t ifi, DNSServiceErrorType e, const char *name,
    const char *type, const char *dom, void *ctx) {
    (void)s;
    (void)ctx;
    if (!e && (f & kDNSServiceFlagsAdd) && !strcmp(name, g_name) && !g_found) {
        DNSServiceRef r;
        g_found = 1;
        if (!DNSServiceResolve(&r, 0, ifi, name, type, dom, res_cb, NULL)) {
            int k;
            for (k = 0; k < 50 && !g_port; k++) {
                fd_set fs;
                struct timeval tv = {0, 100000};
                int fd = DNSServiceRefSockFD(r);
                FD_ZERO(&fs);
                FD_SET(fd, &fs);
                if (select(fd + 1, &fs, 0, 0, &tv) > 0) DNSServiceProcessResult(r);
            }
            DNSServiceRefDeallocate(r);
        }
    }
}

static void pump(DNSServiceRef r, int *flag, int tenths) {
    int k;
    for (k = 0; k < tenths && !*flag; k++) {
        fd_set fs;
        struct timeval tv = {0, 100000};
        int fd = DNSServiceRefSockFD(r);
        FD_ZERO(&fs);
        FD_SET(fd, &fs);
        if (select(fd + 1, &fs, 0, 0, &tv) > 0) DNSServiceProcessResult(r);
    }
}

int main(void) {
    DNSServiceRef reg, br;
    TXTRecordRef t;
    DNSServiceErrorType e;
    char tb[64];
    snprintf(g_name, sizeof g_name, "behistun-bonjq-%d", (int)getpid());
    TXTRecordCreate(&t, sizeof tb, tb);
    TXTRecordSetValue(&t, "who", 8, "behistun");
    e = DNSServiceRegister(&reg, 0, 0, g_name, "_bhtest._tcp", "local.", NULL, htons(5577), TXTRecordGetLength(&t),
        TXTRecordGetBytesPtr(&t), reg_cb, NULL);
    printf("register: %d\n", (int)e);
    if (!e) pump(reg, &g_reg, 50);
    printf("registered: %s\n", g_reg ? "yes" : "no");
    e = DNSServiceBrowse(&br, 0, 0, "_bhtest._tcp", "local.", browse_cb, NULL);
    printf("browse: %d\n", (int)e);
    if (!e) {
        pump(br, &g_found, 80);
        DNSServiceRefDeallocate(br);
    }
    printf("found our service: %s, port %d, TXT %s\n", g_found ? "yes" : "no", g_port, g_txt ? "yes" : "no");
    DNSServiceRefDeallocate(reg);
    return 0;
}
