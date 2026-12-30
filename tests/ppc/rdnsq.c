/* rdnsq: reverse lookups of the loopback address through /etc/hosts: gethostbyaddr, getnameinfo with
   NI_NAMEREQD, getaddrinfo with AI_CANONNAME for localhost, and CFHost names for 127.0.0.1. Facts only. */
#include <CoreServices/CoreServices.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    struct in_addr a;
    inet_pton(AF_INET, "127.0.0.1", &a);
    struct hostent *he = gethostbyaddr((const char *)&a, sizeof a, AF_INET);
    printf("gethostbyaddr %d\n", he != 0); /* (the name is the first /etc/hosts entry for 127.0.0.1: per Mac) */
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_len = sizeof sa;
    sa.sin_family = AF_INET;
    sa.sin_addr = a;
    sa.sin_port = htons(80);
    char host[256] = "", serv[32] = "";
    int r = getnameinfo((struct sockaddr *)&sa, sizeof sa, host, sizeof host, serv, sizeof serv, NI_NAMEREQD);
    printf("getnameinfo %d named %d serv %s\n", r, host[0] != 0 && strcmp(host, "127.0.0.1") != 0, serv);
    r = getnameinfo((struct sockaddr *)&sa, sizeof sa, host, sizeof host, NULL, 0, NI_NUMERICHOST);
    printf("getnameinfo numeric %d %s\n", r, host);
    struct addrinfo hints, *res = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_flags = AI_CANONNAME;
    r = getaddrinfo("localhost", NULL, &hints, &res);
    printf("getaddrinfo canonname %d %s\n", r, res && res->ai_canonname ? res->ai_canonname : "(none)");
    if (res) freeaddrinfo(res);
    CFDataRef ad = CFDataCreate(NULL, (const UInt8 *)&sa, sizeof sa);
    CFHostRef h = CFHostCreateWithAddress(NULL, ad);
    CFStreamError se;
    Boolean ok = CFHostStartInfoResolution(h, kCFHostNames, &se);
    Boolean resd = 0;
    CFArrayRef names = CFHostGetNames(h, &resd);
    int lh = 0;
    CFIndex k;
    for (k = 0; names && k < CFArrayGetCount(names); k++)
        if (CFStringCompare(CFArrayGetValueAtIndex(names, k), CFSTR("localhost"), 0) == kCFCompareEqualTo) lh = 1;
    printf("CFHost names %d resolved %d some %d\n", ok, resd, names && CFArrayGetCount(names) > 0);
    (void)lh;
    CFRelease(h);
    CFRelease(ad);
    return 0;
}
