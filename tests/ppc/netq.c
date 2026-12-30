/* netq: local networking only - getaddrinfo for localhost, TCP and UDP over loopback (a thread as the server),
   select / poll / kqueue readiness, socket options, getifaddrs, if_nametoindex, SCDynamicStore keys and
   reachability of 127.0.0.1; results as ok / classes. gcc -arch ppc -o netq netq.c -framework SystemConfiguration
   -framework CoreFoundation */
#include <SystemConfiguration/SystemConfiguration.h>
#include <sys/socket.h>
#include <sys/event.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int lfd;
static unsigned short lport;

static void *server(void *x) {
    int c = accept(lfd, 0, 0);
    char b[64];
    ssize_t n;
    (void)x;
    if (c < 0) return 0;
    n = read(c, b, sizeof b);
    if (n > 0) {
        int k;
        for (k = 0; k < n; k++) b[k] = (char)(b[k] ^ 0x20);
        write(c, b, (size_t)n);
    }
    close(c);
    return 0;
}

int main(void) {
    struct addrinfo h, *r = 0, *p;
    int n = 0, v4 = 0, v6 = 0;
    memset(&h, 0, sizeof h);
    h.ai_socktype = SOCK_STREAM;
    printf("getaddrinfo localhost %d", getaddrinfo("localhost", "80", &h, &r));
    for (p = r; p; p = p->ai_next) {
        n++;
        if (p->ai_family == AF_INET) v4++;
        if (p->ai_family == AF_INET6) v6++;
    }
    printf(" entries %s v4 %s\n", n ? "some" : "none", v4 ? "yes" : "no");
    if (r) freeaddrinfo(r);
    {
        struct sockaddr_in a;
        socklen_t al = sizeof a;
        pthread_t th;
        int c, one = 1, got = 0;
        socklen_t gl = sizeof got;
        char buf[64];
        ssize_t k;
        lfd = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        printf("bind %d listen %d\n", bind(lfd, (struct sockaddr *)&a, sizeof a), listen(lfd, 4));
        getsockname(lfd, (struct sockaddr *)&a, &al);
        lport = ntohs(a.sin_port);
        printf("ephemeral port %s\n", lport > 1023 ? "ok" : "bad");
        pthread_create(&th, 0, server, 0);
        c = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        getsockopt(c, IPPROTO_TCP, TCP_NODELAY, &got, &gl);
        printf("TCP_NODELAY %s\n", got ? "set" : "unset");
        printf("connect %d\n", connect(c, (struct sockaddr *)&a, sizeof a));
        write(c, "Hello TCP", 9);
        {
            struct pollfd pf = {c, POLLIN, 0};
            printf("poll %d revents %s\n", poll(&pf, 1, 2000), (pf.revents & POLLIN) ? "in" : "none");
        }
        k = read(c, buf, sizeof buf);
        printf("tcp echo %.*s\n", (int)(k > 0 ? k : 0), buf);
        close(c);
        pthread_join(th, 0);
        close(lfd);
    }
    {
        int s = socket(AF_INET, SOCK_DGRAM, 0), t = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a;
        socklen_t al = sizeof a;
        fd_set fs;
        struct timeval tv = {2, 0};
        char b[32];
        ssize_t k;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s, (struct sockaddr *)&a, sizeof a);
        getsockname(s, (struct sockaddr *)&a, &al);
        sendto(t, "dgram", 5, 0, (struct sockaddr *)&a, sizeof a);
        FD_ZERO(&fs);
        FD_SET(s, &fs);
        printf("select %d\n", select(s + 1, &fs, 0, 0, &tv));
        {
            int kq = kqueue();
            struct kevent ev, out;
            struct timespec ts = {2, 0};
            EV_SET(&ev, s, EVFILT_READ, EV_ADD, 0, 0, 0);
            printf("kevent %d", kevent(kq, &ev, 1, &out, 1, &ts));
            printf(" data %ld filter %s\n", (long)out.data, out.filter == EVFILT_READ ? "read" : "other");
            close(kq);
        }
        k = recv(s, b, sizeof b, 0);
        printf("udp %.*s\n", (int)(k > 0 ? k : 0), b);
        close(s);
        close(t);
    }
    {
        struct ifaddrs *ia = 0, *q;
        int lo = 0, cnt = 0;
        getifaddrs(&ia);
        for (q = ia; q; q = q->ifa_next) {
            cnt++;
            if (!strcmp(q->ifa_name, "lo0") && q->ifa_addr && q->ifa_addr->sa_family == AF_INET) lo = 1;
        }
        printf("getifaddrs %s lo0 inet %s, if_nametoindex(lo0) %s\n", cnt ? "some" : "none", lo ? "yes" : "no",
            if_nametoindex("lo0") ? "ok" : "0");
        if (ia) freeifaddrs(ia);
    }
    {
        SCDynamicStoreRef ds = SCDynamicStoreCreate(0, CFSTR("netq"), 0, 0);
        CFArrayRef ks = ds ? SCDynamicStoreCopyKeyList(ds, CFSTR("State:/Network/Global/.*")) : 0;
        CFDictionaryRef px = SCDynamicStoreCopyProxies(ds);
        printf("SCDynamicStore %s, global keys %s, proxies %s\n", ds ? "ok" : "none",
            ks && CFArrayGetCount(ks) ? "some" : "none", px ? "dict" : "none");
        {
            struct sockaddr_in a;
            SCNetworkReachabilityRef re;
            SCNetworkReachabilityFlags fl = 0;
            memset(&a, 0, sizeof a);
            a.sin_len = sizeof a;
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            re = SCNetworkReachabilityCreateWithAddress(0, (struct sockaddr *)&a);
            printf("reachability 127.0.0.1 %s reachable %s local %s\n",
                re && SCNetworkReachabilityGetFlags(re, &fl) ? "ok" : "failed",
                (fl & kSCNetworkReachabilityFlagsReachable) ? "yes" : "no",
                (fl & kSCNetworkReachabilityFlagsIsLocalAddress) ? "yes" : "no");
        }
    }
    return 0;
}
