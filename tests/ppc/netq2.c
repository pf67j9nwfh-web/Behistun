/* netq2: loopback networking without the outside world - UDP (sendto/recvfrom, connected UDP, MSG_PEEK), IPv6
   loopback, socket options and their sizes, getsockname/getpeername, nonblocking connect finished by select,
   MSG_WAITALL, shutdown, SO_ERROR on a refused connection, numeric getaddrinfo/getnameinfo, inet_ntop/pton,
   and a CFSocket listener accepting on a run loop. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <CoreFoundation/CoreFoundation.h>
static int accepted;

static void acb(CFSocketRef s, CFSocketCallBackType t, CFDataRef a, const void *d, void *i) {
    if (t == kCFSocketAcceptCallBack) {
        accepted = 1;
        close(*(const int *)d);
    }
}

static int port_of(int s) {
    struct sockaddr_storage a;
    socklen_t l = sizeof a;
    getsockname(s, (struct sockaddr *)&a, &l);
    return a.ss_family == AF_INET ? ntohs(((struct sockaddr_in *)&a)->sin_port)
                                  : ntohs(((struct sockaddr_in6 *)&a)->sin6_port);
}

int main(void) {
    struct sockaddr_in a;
    socklen_t al;
    char buf[256];
    int r, v;
    socklen_t vl;
    setvbuf(stdout, 0, _IONBF, 0);
    /* UDP */
    {
        int u1 = socket(AF_INET, SOCK_DGRAM, 0), u2 = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in from;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_len = sizeof a;
        bind(u1, (struct sockaddr *)&a, sizeof a);
        al = sizeof a;
        getsockname(u1, (struct sockaddr *)&a, &al);
        r = (int)sendto(u2, "datagram one", 12, 0, (struct sockaddr *)&a, sizeof a);
        printf("udp sendto %d", r);
        memset(buf, 0, sizeof buf);
        r = (int)recv(u1, buf, sizeof buf, MSG_PEEK);
        printf(" peek %d '%s'", r, buf);
        memset(buf, 0, sizeof buf);
        al = sizeof from;
        r = (int)recvfrom(u1, buf, sizeof buf, 0, (struct sockaddr *)&from, &al);
        printf(" recvfrom %d '%s' from loopback %d port matches %d\n", r, buf,
            from.sin_addr.s_addr == htonl(INADDR_LOOPBACK), ntohs(from.sin_port) == port_of(u2));
        connect(u2, (struct sockaddr *)&a, sizeof a);
        r = (int)send(u2, "two", 3, 0);
        memset(buf, 0, sizeof buf);
        recv(u1, buf, sizeof buf, 0);
        printf("connected udp send %d '%s'", r, buf);
        r = (int)send(u2, "0123456789", 10, 0);
        memset(buf, 0, sizeof buf);
        r = (int)recv(u1, buf, 4, 0);
        printf(" short read %d '%s' rest dropped %d\n", r, buf, ({
            fcntl(u1, F_SETFL, O_NONBLOCK);
            (int)recv(u1, buf, sizeof buf, 0) < 0 && errno == EAGAIN;
        }));
        close(u1);
        close(u2);
    }
    /* socket options */
    {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        struct linger lg;
        struct timeval tv;
        v = 1;
        printf("SO_REUSEADDR set %d", setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &v, sizeof v));
        v = 0;
        vl = sizeof v;
        getsockopt(s, SOL_SOCKET, SO_REUSEADDR, &v, &vl);
        printf(" get %d len %d", v != 0, (int)vl);
        v = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &v, sizeof v);
        v = 0;
        vl = sizeof v;
        getsockopt(s, IPPROTO_TCP, TCP_NODELAY, &v, &vl);
        printf(" nodelay %d", v != 0);
        v = 65536;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &v, sizeof v);
        v = 0;
        vl = sizeof v;
        getsockopt(s, SOL_SOCKET, SO_RCVBUF, &v, &vl);
        printf(" rcvbuf>=65536 %d", v >= 65536);
        lg.l_onoff = 1;
        lg.l_linger = 5;
        printf(" linger set %d", setsockopt(s, SOL_SOCKET, SO_LINGER, &lg, sizeof lg));
        memset(&lg, 0, sizeof lg);
        vl = sizeof lg;
        getsockopt(s, SOL_SOCKET, SO_LINGER, &lg, &vl);
        printf(" get %d/%d", lg.l_onoff != 0, lg.l_linger);
        tv.tv_sec = 2;
        tv.tv_usec = 500000;
        printf(" rcvtimeo set %d", setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv));
        memset(&tv, 0, sizeof tv);
        vl = sizeof tv;
        getsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, &vl);
        printf(" get %ld.%06ld", (long)tv.tv_sec, (long)tv.tv_usec);
        v = 0;
        vl = sizeof v;
        getsockopt(s, SOL_SOCKET, SO_TYPE, &v, &vl);
        printf(" type %d", v);
        v = 1;
        printf(" nosigpipe %d\n", setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &v, sizeof v));
        close(s);
    }
    /* TCP: nonblocking connect, peername, WAITALL, shutdown */
    {
        int l = socket(AF_INET, SOCK_STREAM, 0), cs = socket(AF_INET, SOCK_STREAM, 0), as;
        fd_set w;
        struct timeval tv = {2, 0};
        struct sockaddr_in pa;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(l, (struct sockaddr *)&a, sizeof a);
        listen(l, 4);
        al = sizeof a;
        getsockname(l, (struct sockaddr *)&a, &al);
        fcntl(cs, F_SETFL, O_NONBLOCK);
        r = connect(cs, (struct sockaddr *)&a, sizeof a);
        printf("nb connect %d einprogress %d", r, r < 0 && errno == EINPROGRESS);
        FD_ZERO(&w);
        FD_SET(cs, &w);
        r = select(cs + 1, 0, &w, 0, &tv);
        v = -1;
        vl = sizeof v;
        getsockopt(cs, SOL_SOCKET, SO_ERROR, &v, &vl);
        printf(" select %d so_error %d", r, v);
        as = accept(l, 0, 0);
        al = sizeof pa;
        getpeername(as, (struct sockaddr *)&pa, &al);
        printf(" peer port matches %d", ntohs(pa.sin_port) == port_of(cs));
        fcntl(cs, F_SETFL, 0);
        write(cs, "abc", 3);
        usleep(50000);
        write(cs, "defgh", 5);
        memset(buf, 0, sizeof buf);
        r = (int)recv(as, buf, 8, MSG_WAITALL);
        printf(" waitall %d '%s'", r, buf);
        shutdown(cs, SHUT_WR);
        r = (int)read(as, buf, sizeof buf);
        printf(" after shutdown read %d", r);
        r = (int)write(as, "back", 4);
        memset(buf, 0, sizeof buf);
        printf(" half-open write %d read %ld '%s'\n", r, (long)read(cs, buf, sizeof buf), buf);
        close(as);
        close(cs);
        {
            int rs = socket(AF_INET, SOCK_STREAM, 0);
            int p = port_of(l);
            close(l);
            a.sin_port = htons((unsigned short)p);
            fcntl(rs, F_SETFL, O_NONBLOCK);
            connect(rs, (struct sockaddr *)&a, sizeof a);
            FD_ZERO(&w);
            FD_SET(rs, &w);
            tv.tv_sec = 2;
            select(rs + 1, 0, &w, 0, &tv);
            v = 0;
            vl = sizeof v;
            getsockopt(rs, SOL_SOCKET, SO_ERROR, &v, &vl);
            printf("refused so_error ECONNREFUSED %d\n", v == ECONNREFUSED);
            close(rs);
        }
    }
    /* IPv6 loopback */
    {
        int l = socket(AF_INET6, SOCK_STREAM, 0), c6 = socket(AF_INET6, SOCK_STREAM, 0), as;
        struct sockaddr_in6 s6;
        char t[64];
        memset(&s6, 0, sizeof s6);
        s6.sin6_family = AF_INET6;
        s6.sin6_addr = in6addr_loopback;
        s6.sin6_len = sizeof s6;
        r = bind(l, (struct sockaddr *)&s6, sizeof s6);
        listen(l, 1);
        al = sizeof s6;
        getsockname(l, (struct sockaddr *)&s6, &al);
        printf("ipv6 bind %d connect %d", r, connect(c6, (struct sockaddr *)&s6, sizeof s6));
        as = accept(l, 0, 0);
        write(c6, "v6", 2);
        memset(buf, 0, sizeof buf);
        read(as, buf, sizeof buf);
        al = sizeof s6;
        getpeername(as, (struct sockaddr *)&s6, &al);
        printf(" read '%s' peer %s\n", buf, inet_ntop(AF_INET6, &s6.sin6_addr, t, sizeof t));
        close(l);
        close(c6);
        close(as);
    }
    /* names without a resolver */
    {
        struct addrinfo h, *res = 0, *p;
        char hb[64], sb[16];
        int n = 0;
        memset(&h, 0, sizeof h);
        h.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
        h.ai_socktype = SOCK_STREAM;
        r = getaddrinfo("127.0.0.1", "8080", &h, &res);
        for (p = res; p; p = p->ai_next) n++;
        printf("getaddrinfo numeric %d results %d family %d port %d", r, n, res ? res->ai_family : -1,
            res ? ntohs(((struct sockaddr_in *)res->ai_addr)->sin_port) : -1);
        if (res) {
            r = getnameinfo(
                res->ai_addr, res->ai_addrlen, hb, sizeof hb, sb, sizeof sb, NI_NUMERICHOST | NI_NUMERICSERV);
            printf(" getnameinfo %d %s:%s", r, hb, sb);
            freeaddrinfo(res);
        }
        res = 0;
        h.ai_family = AF_INET6;
        r = getaddrinfo("::1", "http", &h, &res);
        printf(" v6 %d", r);
        if (res) freeaddrinfo(res);
        r = getaddrinfo("localhost", NULL, NULL, &res);
        printf(" localhost %d", r);
        if (res) freeaddrinfo(res);
        {
            struct in_addr ia;
            unsigned char a6[16];
            printf(" pton %d %08x", inet_pton(AF_INET, "10.1.2.3", &ia), (unsigned)ntohl(ia.s_addr));
            printf(" pton6 %d", inet_pton(AF_INET6, "fe80::1:2", a6));
            printf(" ntop6 %s", inet_ntop(AF_INET6, a6, hb, sizeof hb));
            printf(" aton %08x\n", (unsigned)ntohl(inet_addr("192.168.1.20")));
        }
        {
            struct servent *se = getservbyname("ftp", "tcp");
            struct protoent *pe = getprotobyname("udp");
            printf("services ftp %d udp %d\n", se ? ntohs(se->s_port) : -1, pe ? pe->p_proto : -1);
        }
    }
    /* CFSocket listener on a run loop */
    {
        CFSocketRef cs = CFSocketCreate(0, PF_INET, SOCK_STREAM, IPPROTO_TCP, kCFSocketAcceptCallBack, acb, NULL);
        CFRunLoopSourceRef src;
        int c, k;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_len = sizeof a;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CFDataRef ad = CFDataCreate(0, (UInt8 *)&a, sizeof a);
        r = CFSocketSetAddress(cs, ad);
        CFRelease(ad);
        src = CFSocketCreateRunLoopSource(0, cs, 0);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
        al = sizeof a;
        getsockname(CFSocketGetNative(cs), (struct sockaddr *)&a, &al);
        c = socket(AF_INET, SOCK_STREAM, 0);
        connect(c, (struct sockaddr *)&a, sizeof a);
        for (k = 0; k < 30 && !accepted; k++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, true);
        printf("CFSocket setaddress %d accepted %d\n", (int)r, accepted);
        close(c);
        CFSocketInvalidate(cs);
        CFRelease(src);
        CFRelease(cs);
    }
    return 0;
}
