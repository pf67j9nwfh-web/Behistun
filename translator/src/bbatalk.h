/* AppleTalk for Mac OS 9 in the Classic Environment (part of bbnet.c)
 *
 * A program can't put Ethernet frames on macOS's network without an administrator, so AppleTalk's frames (EtherTalk
 * phase 2: 802.3 with SNAP) travel in UDP datagrams, as in Basilisk II's and SheepShaver's "udptunnel": the whole
 * frame, port 6066, broadcast on the local network for a multicast or broadcast address, else to one machine. There the
 * Ethernet address is 'B' '2' and the machine's IPv4 address; Mac OS 9 has this Mac's real one, so the two are
 * exchanged on the way, in AARP's packets too. Other Macs with Classic and those emulators see each other in the
 * Chooser; machines with real EtherTalk only see it through a bridge. Off unless CLASSIC_APPLETALK=1 (macOS asks about
 * the local network the first time); CLASSIC_APPLETALK_PORT=number. Never with CLASSIC_NETWORK=mac. */
#include <ifaddrs.h>
#include <net/if.h>
static int at_s = -1;
static u8 at_mac[6];
static u16 at_port;
static double at_when;

static int at_is(const u8 *f, int n) /* 1: AppleTalk, 2: AARP */
{
    if (n < 22 || g16(f + 12) > 1500 || f[14] != 0xaa || f[15] != 0xaa || f[16] != 3) return 0;
    if (!memcmp(f + 17, "\x08\x00\x07\x80\x9b", 5)) return 1;
    return n >= 50 && !memcmp(f + 17, "\x00\x00\x00\x80\xf3", 5) ? 2 : 0;
}

/* this Mac's address: of the way out, or of the first network that can broadcast */
static u32 at_me(void) {
    struct sockaddr_in a = sin_(0xc0000201, 9);
    socklen_t l = sizeof a;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    u32 r = 0;
    struct ifaddrs *i, *p;
    if (s >= 0) {
        if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&a, &l))
            r = ntohl(a.sin_addr.s_addr);
        close(s);
    }
    if (r && r >> 24 != 127) return r;
    if (getifaddrs(&i)) return 0;
    for (r = 0, p = i; p && !r; p = p->ifa_next)
        if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET && (p->ifa_flags & IFF_UP) &&
            (p->ifa_flags & IFF_BROADCAST))
            r = ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr);
    freeifaddrs(i);
    return r;
}

static void at_address(double n) /* (it changes with the network) */
{
    u32 a;
    if (at_when && n - at_when < 10) return;
    at_when = n;
    a = at_me();
    if (!a || a == g32(at_mac + 2)) return;
    at_mac[0] = 'B';
    at_mac[1] = '2';
    p32(at_mac + 2, a);
    L("AppleTalk as %s\n", ip_text(a));
}

static void at_open(void) {
    const char *e = getenv("CLASSIC_APPLETALK"), *q = getenv("CLASSIC_APPLETALK_PORT");
    int on = 1;
    struct sockaddr_in a;
    if (!e || !atoi(e) || g_filter_level >= 2) return;
    at_port = q && atoi(q) ? atoi(q) : 6066;
    a = sin_(INADDR_ANY, at_port);
    if ((at_s = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return;
    nonblock(at_s);
    setsockopt(at_s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    if (bind(at_s, (struct sockaddr *)&a, sizeof a)) {
        L("AppleTalk, port %d: %s\n", at_port, strerror(errno));
        close(at_s);
        at_s = -1;
        return;
    }
    at_address(now());
}

static int at_local(u32 a) {
    u8 b[4];
    p32(b, a);
    return a >> 24 != 127 && net_where(AF_INET, b) != 1;
}

static void at_out(u8 *f, int n) /* from Mac OS 9 */
{
    int k = at_is(f, n);
    u32 to;
    struct sockaddr_in a;
    memcpy(g_guest_mac, f + 6, 6);
    if (at_s < 0 || !at_mac[0]) return;
    if (f[0] == 'B' && f[1] == '2') {
        to = g32(f + 2);
        if (!at_local(to)) return;
    } else if (f[0] & 1)
        to = INADDR_BROADCAST;
    else
        return;
    memcpy(f + 6, at_mac, 6);
    if (k == 2 && !memcmp(f + 30, g_guest_mac, 6)) memcpy(f + 30, at_mac, 6);
    a = sin_(to, at_port);
    if (sendto(at_s, f, n, 0, (struct sockaddr *)&a, sizeof a) < 0)
        L("AppleTalk to %s: %s\n", ip_text(to), strerror(errno));
}

static void at_in(void) /* from the network */
{
    u8 f[2100];
    int i, k;
    ssize_t n;
    struct sockaddr_in a;
    socklen_t l;
    for (i = 0; i < 64; i++) {
        l = sizeof a;
        if ((n = recvfrom(at_s, f, sizeof f, 0, (struct sockaddr *)&a, &l)) < 0) return;
        if (!(k = at_is(f, n)) || n > 1514 ||
            !g_guest_mac[0] + !g_guest_mac[1] + !g_guest_mac[2] + !g_guest_mac[3] + !g_guest_mac[4] + !g_guest_mac[5] ==
                6 ||
            !memcmp(f + 6, at_mac, 6) || !at_local(ntohl(a.sin_addr.s_addr)))
            continue;
        if (!memcmp(f, at_mac, 6))
            memcpy(f, g_guest_mac, 6);
        else if (!(f[0] & 1))
            continue;
        if (k == 2 && !memcmp(f + 40, at_mac, 6)) memcpy(f + 40, g_guest_mac, 6);
        if (n < 60) {
            memset(f + n, 0, 60 - n);
            n = 60;
        }
        send(g_tbe_fd, f, n, 0);
    }
}
