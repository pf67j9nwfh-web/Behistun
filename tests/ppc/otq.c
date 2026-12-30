/* otq: Open Transport (10.6's compatibility layer over sockets): InitOpenTransportInContext, address strings
   (OTInetStringToHost, OTInetHostToString, OTInitInetAddress), an internet services provider (OTInetStringToAddress
   for localhost and a literal), a synchronous TCP endpoint connected to a BSD-socket server in this process
   (OTConnect, OTSnd, OTRcv, OTSndOrderlyDisconnect), endpoint info, UDP OTSndUData/OTRcvUData to itself.
   Facts only. */
#define OTCARBONAPPLICATION 1
#include <Carbon/Carbon.h>
#include <CoreServices/../Frameworks/OSServices.framework/Headers/OpenTransport.h>
#include <CoreServices/../Frameworks/OSServices.framework/Headers/OpenTransportProviders.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int g_port;
static volatile int g_ready;

static void *server(void *a) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1, c;
    struct sockaddr_in sa;
    socklen_t l = sizeof sa;
    char b[64];
    ssize_t n;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, (struct sockaddr *)&sa, sizeof sa);
    listen(s, 1);
    getsockname(s, (struct sockaddr *)&sa, &l);
    g_port = ntohs(sa.sin_port);
    g_ready = 1;
    c = accept(s, 0, 0);
    n = read(c, b, sizeof b - 1);
    if (n < 0) n = 0;
    b[n] = 0;
    char r[80];
    snprintf(r, sizeof r, "got[%s]", b);
    write(c, r, strlen(r));
    shutdown(c, SHUT_WR);
    while (read(c, b, sizeof b) > 0);
    close(c);
    close(s);
    return 0;
}

int main(void) {
    OSStatus e;
    OTClientContextPtr ctx = 0;
    e = InitOpenTransportInContext(kInitOTForApplicationMask, &ctx);
    printf("InitOpenTransport %ld\n", (long)e);
    InetHost h = 0;
    char str[32];
    e = OTInetStringToHost("10.1.2.3", &h);
    OTInetHostToString(h, str);
    printf("StringToHost %ld %08lx back %s\n", (long)e, (unsigned long)h, str);
    InetSvcRef svc = OTOpenInternetServicesInContext(kDefaultInternetServicesPath, 0, &e, ctx);
    printf("OpenInternetServices %ld %d\n", (long)e, svc != 0);
    if (svc) {
        InetHostInfo hi;
        memset(&hi, 0, sizeof hi);
        e = OTInetStringToAddress(svc, "localhost", &hi);
        printf("StringToAddress localhost %ld first %08lx\n", (long)e, (unsigned long)hi.addrs[0]);
        e = OTInetStringToAddress(svc, "127.0.0.1", &hi);
        printf("StringToAddress literal %ld first %08lx\n", (long)e, (unsigned long)hi.addrs[0]);
        e = OTInetStringToAddress(svc, "no-such-host.invalid", &hi);
        printf("StringToAddress unknown failed %d\n", e != 0);
        OTCloseProvider(svc);
    }
    pthread_t t;
    pthread_create(&t, 0, server, 0);
    while (!g_ready) usleep(1000);
    TEndpointInfo info;
    EndpointRef ep = OTOpenEndpointInContext(OTCreateConfiguration(kTCPName), 0, &info, &e, ctx);
    printf("OpenEndpoint tcp %ld %d servtype %ld\n", (long)e, ep != kOTInvalidEndpointRef, (long)info.servtype);
    if (ep) {
        OTSetSynchronous(ep);
        OTSetBlocking(ep);
        e = OTBind(ep, 0, 0);
        printf("Bind %ld state %ld\n", (long)e, (long)OTGetEndpointState(ep));
        InetAddress ia;
        OTInitInetAddress(&ia, (InetPort)g_port, 0x7f000001);
        TCall call;
        memset(&call, 0, sizeof call);
        call.addr.buf = (UInt8 *)&ia;
        call.addr.len = sizeof ia;
        e = OTConnect(ep, &call, 0);
        printf("Connect %ld state %ld\n", (long)e, (long)OTGetEndpointState(ep));
        OTResult n = OTSnd(ep, "hello", 5, 0);
        printf("Snd %ld\n", (long)n);
        char buf[64];
        OTFlags fl = 0;
        int tot = 0;
        for (;;) {
            n = OTRcv(ep, buf + tot, sizeof buf - 1 - tot, &fl);
            if (n <= 0) break;
            tot += n;
            if (tot >= 12) break;
        }
        buf[tot] = 0;
        printf("Rcv %d '%s'\n", tot, buf);
        n = OTRcv(ep, buf, sizeof buf, &fl);
        printf("Rcv at end %ld look %ld\n", (long)n, (long)OTLook(ep));
        e = OTRcvOrderlyDisconnect(ep);
        printf("RcvOrderlyDisconnect %ld\n", (long)e);
        e = OTSndOrderlyDisconnect(ep);
        printf("SndOrderlyDisconnect %ld state %ld\n", (long)e, (long)OTGetEndpointState(ep));
        OTUnbind(ep);
        OTCloseProvider(ep);
    }
    pthread_join(t, 0);
    EndpointRef u = OTOpenEndpointInContext(OTCreateConfiguration(kUDPName), 0, &info, &e, ctx);
    printf("OpenEndpoint udp %ld %d\n", (long)e, u != kOTInvalidEndpointRef);
    if (u) {
        OTSetSynchronous(u);
        OTSetBlocking(u);
        InetAddress me, got;
        OTInitInetAddress(&me, 0, 0x7f000001);
        TBind req, ret;
        memset(&req, 0, sizeof req);
        memset(&ret, 0, sizeof ret);
        req.addr.buf = (UInt8 *)&me;
        req.addr.len = sizeof me;
        ret.addr.buf = (UInt8 *)&got;
        ret.addr.maxlen = sizeof got;
        e = OTBind(u, &req, &ret);
        printf("udp Bind %ld port some %d\n", (long)e, got.fPort != 0);
        TUnitData ud;
        memset(&ud, 0, sizeof ud);
        ud.addr.buf = (UInt8 *)&got;
        ud.addr.len = sizeof got;
        ud.udata.buf = (UInt8 *)"dgram";
        ud.udata.len = 5;
        e = OTSndUData(u, &ud);
        char rb[16];
        InetAddress from;
        TUnitData rd;
        OTFlags fl = 0;
        memset(&rd, 0, sizeof rd);
        rd.addr.buf = (UInt8 *)&from;
        rd.addr.maxlen = sizeof from;
        rd.udata.buf = (UInt8 *)rb;
        rd.udata.maxlen = sizeof rb;
        OSStatus r = OTRcvUData(u, &rd, &fl);
        printf("udp SndUData %ld RcvUData %ld len %lu '%.*s' from self %d\n", (long)e, (long)r,
            (unsigned long)rd.udata.len, (int)rd.udata.len, rb, from.fPort == got.fPort);
        OTCloseProvider(u);
    }
    CloseOpenTransportInContext(ctx);
    return 0;
}
