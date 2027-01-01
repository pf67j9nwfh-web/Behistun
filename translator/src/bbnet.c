/* the network for Mac OS 9 in the Classic Environment (from the Classic subsystem; started by bluebox.c)
 *
 * On a PowerPC Mac, Classic reads and writes Ethernet frames on a raw socket, and Tiger's SharedIP kernel extension
 * lets it share the Mac's own IP address. That extension is PowerPC code. Here the raw socket is one end of a socket
 * pair (see cl_socket in the shim), and this thread is at the other end: it answers ARP, takes the TCP connections, UDP
 * datagrams and pings of Mac OS 9 out of the frames and makes ordinary sockets of them. Nothing in the kernel, no
 * administrator, and it works with any kind of connection. Mac OS 9 uses the Mac's address as before, so what it sees
 * (router, name servers) is right. CLASSIC_NETWORK: what it reaches, as PPCX_NETWORK for the other programs (sys.c):
 * local, this Mac and its local networks; mac, this Mac only; none. Mac OS 9 has the Mac's own address and keeps what
 * it sends there to itself: for it, this Mac is at 169.254.0.1 (of the link-local addresses that no device takes, RFC
 * 3927). Servers: when Mac OS 9 reserves a TCP or UDP port (frames of type 0x88b5 from the shim), this listens there
 * for it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <libkern/OSByteOrder.h>
#include "blocked.h"
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
#define SB 65536
#define MAXF 480
#define T_FIN 1
#define T_SYN 2
#define T_RST 4
#define T_PSH 8
#define T_ACK 16
static int g_tbe_fd = -1, g_logging;
static u8 g_guest_mac[6];
static u32 g_guest_ip;
static const u8 g_router_mac[6] = {0x02, 0x00, 0x43, 0x4c, 0x53, 0x39};
static u16 ipid;
#define L(...)                                                    \
    do {                                                          \
        if (g_logging) { fprintf(stderr, "[net] " __VA_ARGS__); } \
    } while (0)

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static u16 g16(const u8 *p) {
    return p[0] << 8 | p[1];
}

static u32 g32(const u8 *p) {
    return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static void p16(u8 *p, u32 v) {
    p[0] = v >> 8;
    p[1] = v;
}

static void p32(u8 *p, u32 v) {
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static u32 checksum_add(const u8 *p, int n, u32 s) {
    for (; n > 1; n -= 2, p += 2) s += g16(p);
    if (n) s += p[0] << 8;
    return s;
}

static u16 checksum_finish(u32 s) {
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return ~s;
}

static const char *ip_text(u32 a) {
    static char b[4][16];
    static int k;
    char *o = b[k++ & 3];
    sprintf(o, "%u.%u.%u.%u", a >> 24, a >> 16 & 255, a >> 8 & 255, a & 255);
    return o;
}

static int g_filter_level;
int net_level_of(const char *), net_where(int fam, const u8 *a);
#define THISMAC 0xa9fe0001u

static u32 beside(void) {
    return (g_guest_ip & 0xffffff00) | ((g_guest_ip & 255) == 254 ? 253 : 254);
}

/* may it go there (or come from there)? *a becomes the address to use here */
static int reach(u32 *a) {
    u8 b[4];
    if (*a == THISMAC) {
        *a = INADDR_LOOPBACK;
        return 1;
    }
    if (!g_filter_level || *a == g_guest_ip || *a >> 24 == 127) return 1;
    if (g_filter_level == 2) {
        L("%s is not this Mac: refused\n", ip_text(*a));
        return 0;
    }
    p32(b, *a);
    if (net_where(AF_INET, b) != 1) return 1;
    L("%s is not on a local network: refused\n", ip_text(*a));
    return 0;
}

/* frame buffer: 14 Ethernet, 20 IP, then the protocol's part, which starts at PL */
#define PL 34

static int out_ip(u8 *f, int proto, u32 from, u32 to, int n) {
    if (n > 1480) { /* more than a frame holds: in fragments, as a router would */
        u8 g[PL + 1480];
        int o, m;
        u16 id = ++ipid;
        for (o = 0; o < n; o += m) {
            m = n - o > 1480 ? 1480 : n - o;
            memcpy(g + PL, f + PL + o, m);
            memcpy(g, g_guest_mac, 6);
            memcpy(g + 6, g_router_mac, 6);
            p16(g + 12, 0x0800);
            g[14] = 0x45;
            g[15] = 0;
            p16(g + 16, m + 20);
            p16(g + 18, id);
            p16(g + 20, o / 8 | (o + m < n ? 0x2000 : 0));
            g[22] = 64;
            g[23] = proto;
            p16(g + 24, 0);
            p32(g + 26, from);
            p32(g + 30, to);
            p16(g + 24, checksum_finish(checksum_add(g + 14, 20, 0)));
            if (send(g_tbe_fd, g, m + PL < 60 ? 60 : m + PL, 0) < 0) return 0;
        }
        return 1;
    }
    memcpy(f, g_guest_mac, 6);
    memcpy(f + 6, g_router_mac, 6);
    p16(f + 12, 0x0800);
    f[14] = 0x45;
    f[15] = 0;
    p16(f + 16, n + 20);
    p16(f + 18, ++ipid);
    p16(f + 20, 0);
    f[22] = 64;
    f[23] = proto;
    p16(f + 24, 0);
    p32(f + 26, from);
    p32(f + 30, to);
    p16(f + 24, checksum_finish(checksum_add(f + 14, 20, 0)));
    n += PL;
    if (n < 60) {
        memset(f + n, 0, 60 - n);
        n = 60;
    }
    return send(g_tbe_fd, f, n, 0) == n;
}

static u32 pseudo(u32 a, u32 b, int proto, int n) {
    return (a >> 16) + (a & 0xffff) + (b >> 16) + (b & 0xffff) + proto + n;
}

/* bbtls.c */
int bb_tls_open(u32 a, int port, int lg);
void bb_tls_dns(const u8 *p, int n);

/* ---- TCP ---- */
struct tcp {
    int used, s;
    u16 gport, rport;
    u32 raddr;
    int inbound;

    /* CONNECTING: ours to the server; SYN_SENT: Mac OS 9 hasn't confirmed yet */
    enum { CONNECTING, SYN_SENT, OPEN } st;

    /* una..nxt: sent to Mac OS 9 and not confirmed; rcv: expected from it */
    u32 una, nxt, wnd, rcv;
    int mss;
    /* from the server, starting at una */
    u8 *tx;
    int ntx;
    /* from Mac OS 9, not yet written to the server */
    u8 *rx;
    int nrx;
    int geof, gshut, heof, finsent, tries, wantack, dups;
    double sent, touched;
};
static struct tcp g_tcp[MAXF];

static int tcp_segment(struct tcp *t, u32 seq, int flags, const u8 *d, int n) {
    u8 f[1600];
    int h = 20, w = SB - t->nrx;
    if (w > 65535) w = 65535;
    p16(f + PL, t->rport);
    p16(f + PL + 2, t->gport);
    p32(f + PL + 4, seq);
    p32(f + PL + 8, flags & T_ACK ? t->rcv : 0);
    f[PL + 13] = flags;
    p16(f + PL + 14, w);
    p16(f + PL + 16, 0);
    p16(f + PL + 18, 0);
    if (flags & T_SYN) {
        f[PL + 20] = 2;
        f[PL + 21] = 4;
        p16(f + PL + 22, 1460);
        h = 24;
    }
    f[PL + 12] = h / 4 << 4;
    if (n) memcpy(f + PL + h, d, n);
    p16(f + PL + 16, checksum_finish(checksum_add(f + PL, h + n, pseudo(t->raddr, g_guest_ip, 6, h + n))));
    t->wantack = 0;
    return out_ip(f, 6, t->raddr, g_guest_ip, h + n);
}

static void tfree(struct tcp *t) {
    if (t->s >= 0) close(t->s);
    free(t->tx);
    free(t->rx);
    memset(t, 0, sizeof *t);
    t->s = -1;
}

static void treset(struct tcp *t) {
    tcp_segment(t, t->nxt, T_RST | T_ACK, 0, 0);
    tfree(t);
}

static struct tcp *tcp_new(void) {
    int i, o = -1;
    for (i = 0; i < MAXF; i++)
        if (!g_tcp[i].used) break;
    if (i == MAXF) {
        for (i = 0; i < MAXF; i++)
            if (o < 0 || g_tcp[i].touched < g_tcp[o].touched) o = i;
        i = o;
        treset(&g_tcp[i]);
    }
    memset(&g_tcp[i], 0, sizeof g_tcp[i]);
    g_tcp[i].used = 1;
    g_tcp[i].s = -1;
    g_tcp[i].tx = malloc(SB);
    g_tcp[i].rx = malloc(SB);
    g_tcp[i].mss = 536;
    g_tcp[i].touched = now();
    g_tcp[i].una = g_tcp[i].nxt = arc4random();
    return &g_tcp[i];
}

static void tcp_send_waiting(struct tcp *t) /* send what Mac OS 9 has room for */
{
    int off, n;
    if (t->st != OPEN) return;
    for (;;) {
        off = t->nxt - t->una;
        if (off > t->ntx) break;
        n = t->ntx - off;
        if (n > t->mss) n = t->mss;
        if (off + n > (int)t->wnd) n = (int)t->wnd - off;
        if (n <= 0) break;
        if (n < t->mss && off + n < t->ntx && off) break; /* wait for a whole segment's room */
        if (!tcp_segment(t, t->nxt, T_ACK | (off + n == t->ntx ? T_PSH : 0), t->tx + off, n)) return;
        t->nxt += n;
        t->sent = now();
    }
    if (t->heof && (int)(t->nxt - t->una) == t->ntx && !t->finsent) {
        if (tcp_segment(t, t->nxt, T_ACK | T_FIN, 0, 0)) {
            t->nxt++;
            t->finsent = 1;
            t->sent = now();
        }
    }
}

static void tflush(struct tcp *t) /* Mac OS 9's data to the server */
{
    while (t->nrx > 0 && t->st != CONNECTING) {
        ssize_t n = write(t->s, t->rx, t->nrx);
        int full = t->nrx > SB - 2 * 1460;
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != ENOBUFS) treset(t);
            return;
        }
        t->nrx -= n;
        memmove(t->rx, t->rx + n, t->nrx);
        if (full) tcp_segment(t, t->nxt, T_ACK, 0, 0);
    }
    if (t->geof && !t->nrx && !t->gshut && t->st == OPEN) {
        shutdown(t->s, SHUT_WR);
        t->gshut = 1;
    }
}

static void nonblock(int s) {
    int on = 1;
    fcntl(s, F_SETFL, O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
}

static struct sockaddr_in sin_(u32 a, u16 p) {
    struct sockaddr_in s;
    memset(&s, 0, sizeof s);
    s.sin_len = sizeof s;
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(a);
    s.sin_port = htons(p);
    return s;
}

/* A TCP segment from Mac OS 9 to dst: finds its connection or opens one (an ordinary socket), takes its data and
   acknowledgements, closes. p: the TCP header; n: bytes from there. */
static void on_tcp(u32 dst, const u8 *p, int n) {
    u16 sp = g16(p), dp = g16(p + 2);
    u32 seq = g32(p + 4), ack = g32(p + 8);
    int fl = p[13], h = (p[12] >> 4) * 4, wnd = g16(p + 14), i, k;
    struct tcp *t = 0;
    if (n < 20 || h < 20 || h > n) return;
    for (i = 0; i < MAXF && !t; i++)
        if (g_tcp[i].used && g_tcp[i].gport == sp && g_tcp[i].rport == dp && g_tcp[i].raddr == dst) t = &g_tcp[i];
    /* a new connection from the same port */
    if (t && (fl & T_SYN) && !(fl & T_ACK) && t->rcv != seq + 1) {
        tfree(t);
        t = 0;
    }
    if (!t) {
        if (fl & T_RST) return;
        if ((fl & (T_SYN | T_ACK)) == T_SYN) {
            u32 to = dst;
            int ok = reach(&to), on = 1;
            struct sockaddr_in a = sin_(to, dp);
            t = tcp_new();
            t->gport = sp;
            t->rport = dp;
            t->raddr = dst;
            t->rcv = seq + 1;
            t->wnd = wnd;
            for (i = 20; i + 1 < h && p[i]; i += p[i] == 1 ? 1 : p[i + 1] < 2 ? 40 : p[i + 1])
                if (p[i] == 2 && i + 3 < h) t->mss = g16(p + i + 2);
            if (t->mss > 1460 || t->mss < 64) t->mss = 1460;
            if (ok && ntohl(a.sin_addr.s_addr) == dst && (t->s = bb_tls_open(dst, dp, g_logging)) >= 0) {
                L("tcp %d -> %s:%d, with today's TLS\n", sp, ip_text(dst), dp);
                return;
            }
            t->s = ok ? socket(AF_INET, SOCK_STREAM, 0) : -1;
            if (t->s < 0) {
                treset(t);
                return;
            }
            nonblock(t->s);
            setsockopt(t->s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            L("tcp %d -> %s:%d\n", sp, ip_text(dst), dp);
            if (connect(t->s, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS) {
                L("connect: %s\n", strerror(errno));
                treset(t);
            }
            return;
        }
        {
            struct tcp x;
            memset(&x, 0, sizeof x);
            x.gport = sp;
            x.rport = dp;
            x.raddr = dst;
            x.rcv = seq + (n - h) + !!(fl & (T_SYN | T_FIN));
            tcp_segment(&x, fl & T_ACK ? ack : 0, T_RST | T_ACK, 0, 0);
        }
        return;
    }
    t->touched = now();
    if (fl & T_RST) {
        L("tcp %d reset by Mac OS 9\n", sp);
        if (t->s >= 0) {
            struct linger lg = {1, 0};
            setsockopt(t->s, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        }
        tfree(t);
        return;
    }
    if (t->st == CONNECTING) return; /* its SYN again */
    if (t->st == SYN_SENT) {
        if (t->inbound) {
            if ((fl & (T_SYN | T_ACK)) != (T_SYN | T_ACK) || ack != t->una + 1) return;
            t->rcv = seq + 1;
            for (i = 20; i + 1 < h && p[i]; i += p[i] == 1 ? 1 : p[i + 1] < 2 ? 40 : p[i + 1])
                if (p[i] == 2 && i + 3 < h) t->mss = g16(p + i + 2);
            if (t->mss > 1460) t->mss = 1460;
            t->una = t->nxt = ack;
            t->st = OPEN;
            t->wnd = wnd;
            tcp_segment(t, t->nxt, T_ACK, 0, 0);
            return;
        }
        if (fl & T_SYN) {
            tcp_segment(t, t->una, T_SYN | T_ACK, 0, 0);
            return;
        }
        if (!(fl & T_ACK) || ack != t->una + 1) return;
        t->una = t->nxt = ack;
        t->st = OPEN;
        t->tries = 0;
    }
    if (fl & T_ACK) {
        int d = ack - t->una, out = t->nxt - t->una;
        if (d > 0 && d <= out + (t->tries ? SB : 0)) {
            int dat = d > t->ntx ? t->ntx : d;
            t->ntx -= dat;
            memmove(t->tx, t->tx + dat, t->ntx);
            t->una = ack;
            if ((int)(t->nxt - t->una) < 0) t->nxt = t->una;
            t->tries = 0;
            t->sent = now();
            /* our FIN, too */
            if (d > dat) {
                t->finsent = 2;
                t->nxt = t->una;
            }
        }
        /* The window was closed, and is open again: it has dropped the byte that asked for room, so begin with that
           one, now. The same when it says three times that it still waits for una: something was lost. */
        if (d > 0)
            t->dups = 0;
        else if (d == 0 && n == h && !(fl & T_FIN) && out > 0 && wnd == (int)t->wnd)
            t->dups++;
        if (d == 0 && out > 0 && wnd && (!t->wnd || t->dups == 3)) {
            t->nxt = t->una;
            if (t->finsent == 1) t->finsent = 0;
            t->tries = 0;
            t->sent = now();
        }
        t->wnd = wnd;
    }
    /* already have k bytes of it */
    p += h;
    n -= h;
    k = t->rcv - seq;
    if (n > 0 || (fl & T_FIN)) {
        if (k < 0 || k > n) {
            tcp_segment(t, t->nxt, T_ACK, 0, 0);
            if (k < 0) return;
        } else {
            p += k;
            n -= k;
            i = SB - t->nrx;
            if (n > i) {
                n = i;
                fl &= ~T_FIN;
            }
            if (n > 0 && !t->geof) {
                memcpy(t->rx + t->nrx, p, n);
                t->nrx += n;
                t->rcv += n;
            }
            if ((fl & T_FIN) && !t->geof) {
                t->geof = 1;
                t->rcv++;
            }
            t->wantack = 1;
        }
    }
    tflush(t);
    if (!t->used) return;
    tcp_send_waiting(t);
    if (t->wantack) tcp_segment(t, t->nxt, T_ACK, 0, 0);
    if (t->geof && t->gshut && t->finsent == 2) {
        L("tcp %d done\n", t->gport);
        tfree(t);
    }
}

/* Something happened (ev, from poll) on the socket of connection t: connected, data to pass to Mac OS 9, room for
   its data, or the end. */
static void t_event(struct tcp *t, int ev) {
    if (t->st == CONNECTING) {
        int e = 0;
        socklen_t l = sizeof e;
        getsockopt(t->s, SOL_SOCKET, SO_ERROR, &e, &l);
        if (e) {
            L("tcp %d: %s\n", t->gport, strerror(e));
            treset(t);
            return;
        }
        if (!(ev & POLLOUT)) return;
        t->st = SYN_SENT;
        tcp_segment(t, t->una, T_SYN | T_ACK, 0, 0);
        t->sent = now();
        t->tries = 0;
        return;
    }
    if (ev & POLLOUT) {
        tflush(t);
        if (!t->used) return;
    }
    if ((ev & (POLLIN | POLLHUP | POLLERR)) && !t->heof && t->ntx < SB && t->st == OPEN) {
        ssize_t n = read(t->s, t->tx + t->ntx, SB - t->ntx);
        if (n > 0) {
            t->ntx += n;
            t->touched = now();
        } else if (n == 0)
            t->heof = 1;
        else if (errno != EAGAIN && errno != EINTR) {
            treset(t);
            return;
        }
        tcp_send_waiting(t);
    }
    if (t->used && t->geof && t->gshut && t->finsent == 2) tfree(t);
}

/* The timeouts of connection t at time n: segments sent again, a connection that never came about or has gone quiet
   given up. */
static void t_timer(struct tcp *t, double n) {
    double rto = 0.3 * (1 << (t->tries > 6 ? 6 : t->tries));
    if (t->st == CONNECTING) {
        if (n - t->touched > 80) treset(t);
        return;
    }
    if (t->st == SYN_SENT) {
        if (n - t->sent > 1 + t->tries) {
            if (++t->tries > 6) {
                treset(t);
                return;
            }
            t->sent = n;
            tcp_segment(t, t->una, t->inbound ? T_SYN : T_SYN | T_ACK, 0, 0);
        }
        return;
    }
    if (t->nxt != t->una && n - t->sent > rto) { /* not confirmed: again from una */
        if (++t->tries > 12) {
            treset(t);
            return;
        }
        t->nxt = t->una;
        if (t->finsent == 1) t->finsent = 0;
        if (!t->wnd && t->ntx) {
            tcp_segment(t, t->una, T_ACK, t->tx, 1);
            t->nxt = t->una + 1;
        } else
            tcp_send_waiting(t);
        t->sent = n;
    } else if (t->ntx && !t->wnd && t->nxt == t->una && n - t->sent > 1) {
        tcp_segment(t, t->una, T_ACK, t->tx, 1);
        t->nxt = t->una + 1;
        t->sent = n;
    } /* is there room now? */
    if ((t->geof || t->heof) && n - t->touched > 180)
        tfree(t);
    else if (n - t->touched > 4 * 3600)
        treset(t);
}

/* ---- UDP and ping ---- */
struct udp {
    int used, s, icmp, keep;
    u16 gport;
    u32 raddr;
    double touched;
};
static struct udp g_udp[MAXF];

/* The UDP socket that stands for Mac OS 9's port gport (icmp: the ping socket for that identifier to raddr): the
   one there is, or a new one, for which the longest unused may have to go. */
static struct udp *udp_socket(u16 gport, int icmp, u32 raddr) {
    int i, o = -1, on = 1, big = 65535;
    double n = now();
    struct sockaddr_in a = sin_(g_filter_level == 2 ? INADDR_LOOPBACK : INADDR_ANY, gport);
    for (i = 0; i < MAXF; i++)
        if (g_udp[i].used && g_udp[i].gport == gport && g_udp[i].icmp == icmp && (!icmp || g_udp[i].raddr == raddr)) {
            g_udp[i].touched = n;
            return &g_udp[i];
        }
    for (i = 0; i < MAXF && g_udp[i].used; i++)
        if (!g_udp[i].keep && (o < 0 || g_udp[i].touched < g_udp[o].touched)) o = i;
    if (i == MAXF) {
        if (o < 0) return 0;
        i = o;
        close(g_udp[i].s);
        g_udp[i].used = 0;
    }
    g_udp[i].s = icmp ? socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP) : socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp[i].s < 0) return 0;
    /* (else at most 9216 bytes in a datagram) */
    nonblock(g_udp[i].s);
    setsockopt(g_udp[i].s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    setsockopt(g_udp[i].s, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    /* the same number if it is free here */
    if (!icmp && gport >= 1024) bind(g_udp[i].s, (struct sockaddr *)&a, sizeof a);
    g_udp[i].used = 1;
    g_udp[i].gport = gport;
    g_udp[i].icmp = icmp;
    g_udp[i].raddr = raddr;
    g_udp[i].keep = 0;
    g_udp[i].touched = n;
    return &g_udp[i];
}

/* The DNS question p for a name in OAH_BLOCKED_NAMES: answered here, "no such name". 1: done */
static int dns_refuse(u32 server, const u8 *p, int n) {
    static u8 f[PL + 8 + 600];
    u8 *d = f + PL + 8;
    char q[256];
    int i = 20, k = 0, l; /* (UDP's header, then DNS's of 12 bytes) */
    u16 c;
    if (n < 25 || n > 600 || p[10] & 0x80 || g16(p + 12) != 1) return 0;
    while (i < n && (l = p[i])) {
        if (l > 63 || i + 1 + l >= n || k + l + 2 > (int)sizeof q) return 0;
        if (k) q[k++] = '.';
        memcpy(q + k, p + i + 1, l);
        k += l;
        i += l + 1;
    }
    q[k] = 0;
    i += 5;
    if (i > n || !name_blocked(q)) return 0;
    L("%s refused (OAH_BLOCKED_NAMES)\n", q);
    n = i - 8; /* the header and the question */
    memcpy(d, p + 8, n);
    d[2] = 0x80 | (d[2] & 1);
    d[3] = 0x83;
    memset(d + 6, 0, 6);
    p16(f + PL, 53);
    p16(f + PL + 2, g16(p));
    p16(f + PL + 4, n + 8);
    p16(f + PL + 6, 0);
    c = checksum_finish(checksum_add(f + PL, n + 8, pseudo(server, g_guest_ip, 17, n + 8)));
    p16(f + PL + 6, c ? c : 0xffff);
    out_ip(f, 17, server, g_guest_ip, n + 8);
    return 1;
}

/* A datagram or ping reply arrived on socket u: sent on to Mac OS 9 as an Ethernet frame. */
static void u_event(struct udp *u) {
    static u8 f[PL + 65536 + 64];
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    ssize_t n = recvfrom(u->s, f + PL + 8, 65507, 0, (struct sockaddr *)&a, &l);
    u32 from;
    if (n < 0) return;
    from = ntohl(a.sin_addr.s_addr);
    u->touched = now();
    {
        u32 x = from;
        if (!reach(&x)) return;
        if (x == g_guest_ip || x >> 24 == 127) from = THISMAC;
    }
    if (u->icmp) {
        u8 *p = f + PL + 8;
        int h = n > 20 && p[0] >> 4 == 4 ? (p[0] & 15) * 4 : 0;
        n -= h;
        if (n < 8) return;
        memmove(f + PL, p + h, n);
        if (f[PL]) return;
        p16(f + PL + 4, u->gport);
        p16(f + PL + 2, 0);
        p16(f + PL + 2, checksum_finish(checksum_add(f + PL, n, 0)));
        out_ip(f, 1, from, g_guest_ip, n);
        return;
    }
    if (ntohs(a.sin_port) == 53) bb_tls_dns(f + PL + 8, (int)n);
    p16(f + PL, ntohs(a.sin_port));
    p16(f + PL + 2, u->gport);
    p16(f + PL + 4, n + 8);
    p16(f + PL + 6, 0);
    {
        u16 c = checksum_finish(checksum_add(f + PL, n + 8, pseudo(from, g_guest_ip, 17, n + 8)));
        p16(f + PL + 6, c ? c : 0xffff);
    }
    out_ip(f, 17, from, g_guest_ip, n + 8);
}

/* ---- servers in Mac OS 9 ---- */
static struct {
    int s;
    u16 port;
    double until;
} S[64];

static void serve(int port, double secs) {
    int i, s, on = 1;
    struct sockaddr_in a = sin_(g_filter_level == 2 ? INADDR_LOOPBACK : INADDR_ANY, port);
    for (i = 0; i < 64; i++)
        if (S[i].port == port) {
            if (secs) S[i].until = now() + secs;
            return;
        }
    for (i = 0; i < 64 && S[i].port; i++);
    if (i == 64 || (s = socket(AF_INET, SOCK_STREAM, 0)) < 0) return;
    nonblock(s);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) {
        L("port %d for Mac OS 9: %s\n", port, strerror(errno));
        close(s);
        return;
    }
    L("listening on port %d for Mac OS 9\n", port);
    S[i].s = s;
    S[i].port = port;
    S[i].until = secs ? now() + secs : 0;
}

static void unserve(int port) {
    int i;
    for (i = 0; i < 64; i++)
        if (S[i].port == port) {
            close(S[i].s);
            S[i].port = 0;
            L("port %d closed\n", port);
        }
}

/* Somebody connects to a port that Mac OS 9 serves (S[i]): the connection is accepted and opened to Mac OS 9 as
   well. */
static void s_event(int i) {
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    int s = accept(S[i].s, (struct sockaddr *)&a, &l), on = 1;
    struct tcp *t;
    if (s < 0) return;
    {
        u32 x = ntohl(a.sin_addr.s_addr);
        if (!reach(&x)) {
            close(s);
            return;
        }
    }
    nonblock(s);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    t = tcp_new();
    t->s = s;
    t->inbound = 1;
    t->gport = S[i].port;
    t->rport = ntohs(a.sin_port);
    t->raddr = ntohl(a.sin_addr.s_addr);
    t->st = SYN_SENT;
    t->sent = now();
    /* from this Mac itself: Mac OS 9 has the same address */
    if (t->raddr == g_guest_ip || t->raddr >> 24 == 127) t->raddr = beside();
    L("tcp from %s:%d to port %d\n", ip_text(t->raddr), t->rport, t->gport);
    tcp_segment(t, t->una, T_SYN, 0, 0);
}

/* ---- a datagram of Mac OS 9 in several frames: put together here ---- */
static struct frag {
    int used, len, got;
    u32 dst;
    u16 id;
    u8 proto, have[8192];
    double t;
    u8 d[65536];
} G[4];

/* the whole of it when this was its last missing part */
static struct frag *on_frag(u32 dst, u16 id, int proto, int fo, const u8 *p, int k) {
    int i, o = (fo & 0x1fff) * 8, more = fo & 0x2000;
    struct frag *g = 0;
    double n = now();
    if (k <= 0 || o + k > 65515 || (more && (k & 7))) return 0;
    for (i = 0; i < 4 && !g; i++)
        if (G[i].used && G[i].dst == dst && G[i].id == id && G[i].proto == proto && n - G[i].t < 30) g = &G[i];
    if (!g) {
        for (g = G, i = 0; i < 4; i++) {
            if (!G[i].used) {
                g = &G[i];
                break;
            }
            if (G[i].t < g->t) g = &G[i];
        }
        memset(g, 0, offsetof(struct frag, d));
        g->used = 1;
        g->dst = dst;
        g->id = id;
        g->proto = proto;
        g->t = n;
    }
    if (!more) g->len = o + k;
    memcpy(g->d + o, p, k);
    for (i = o / 8; i < (o + k + 7) / 8; i++)
        if (!g->have[i]) {
            g->have[i] = 1;
            g->got++;
        }
    if (!g->len || g->got < (g->len + 7) / 8) return 0;
    g->used = 0;
    return g;
}

#include "bbatalk.h"

/* One Ethernet frame from Mac OS 9 (f, n bytes): a port to serve (type 0x88b5, from the shim), ARP, AppleTalk, or
   IP, whose TCP, UDP and pings go on through sockets of this Mac. */
static void on_frame(u8 *f, int n) {
    int ty = n < 14 ? 0 : g16(f + 12);
    if (ty == 0x88b5 && n >= 18) {
        int port = g16(f + 16);
        if (f[14] == 6) {
            if (f[15])
                serve(port, 0);
            else
                unserve(port);
        } else if (f[14] == 17 && f[15]) {
            struct udp *u = udp_socket(port, 0, 0);
            if (u) u->keep = 1;
        }
        return;
    }
    if (ty == 0x0806 && n >= 42) {
        u32 spa = g32(f + 28), tpa = g32(f + 38);
        memcpy(g_guest_mac, f + 22, 6);
        if (spa && !g_guest_ip) g_guest_ip = spa;
        /* who has my own address? Nobody else */
        if (g16(f + 20) != 1 || !spa || spa == tpa || tpa == g_guest_ip) return;
        g_guest_ip = spa;
        memcpy(f, g_guest_mac, 6);
        memcpy(f + 6, g_router_mac, 6);
        p16(f + 20, 2);
        memcpy(f + 32, f + 22, 6);
        p32(f + 38, spa);
        memcpy(f + 22, g_router_mac, 6);
        p32(f + 28, tpa);
        if (n < 60) {
            memset(f + n, 0, 60 - n);
            n = 60;
        }
        send(g_tbe_fd, f, n, 0);
        return;
    }
    if (at_is(f, n)) {
        at_out(f, n);
        return;
    }
    if (ty == 0x0800 && n >= 34 && f[14] >> 4 == 4) {
        int h = (f[14] & 15) * 4, len = g16(f + 16);
        u32 src = g32(f + 26), dst = g32(f + 30);
        u8 *p = f + 14 + h;
        int k = len - h;
        if (len + 14 > n || h < 20 || k < 1 || !src) return;
        g_guest_ip = src;
        memcpy(g_guest_mac, f + 6, 6);
        if (g16(f + 20) & 0x3fff) {
            struct frag *g = on_frag(dst, g16(f + 18), f[23], g16(f + 20) & 0x3fff, p, k);
            if (!g) return;
            p = g->d;
            k = g->len;
        }
        if (k < 8) return;
        if (f[23] == 6) {
            if (k > 30 && g16(p + 2) == 21) {
                int h2 = (p[12] >> 4) * 4, a, b, c, d, x, y;
                char t[64] = "";
                if (k - h2 > 6 && k - h2 < 60) {
                    memcpy(t, p + h2, k - h2);
                    if (sscanf(t, "PORT %d,%d,%d,%d,%d,%d", &a, &b, &c, &d, &x, &y) == 6)
                        serve((x & 255) << 8 | (y & 255), 120);
                }
            }
            on_tcp(dst, p, k);
        } else if (f[23] == 17) {
            u32 to = dst;
            struct udp *u;
            struct sockaddr_in a;
            int m = g16(p + 4) - 8;
            if (g16(p + 2) == 53 && m >= 0 && m <= k - 8 && dns_refuse(dst, p, m + 8)) return;
            u = reach(&to) ? udp_socket(g16(p), 0, 0) : 0;
            a = sin_(to, g16(p + 2));
            if (u && m >= 0 && m <= k - 8) {
                ssize_t r = sendto(u->s, p + 8, m, 0, (struct sockaddr *)&a, sizeof a);
                L("udp %d -> %s:%d %d%s\n", g16(p), ip_text(dst), g16(p + 2), m, r < 0 ? strerror(errno) : "");
            }
        } else if (f[23] == 1 && p[0] == 8) {
            u32 to = dst;
            struct udp *u = reach(&to) ? udp_socket(g16(p + 4), 1, dst) : 0;
            struct sockaddr_in a = sin_(to, 0);
            if (u) sendto(u->s, p, k, 0, (struct sockaddr *)&a, sizeof a);
        }
    }
}

/* The network thread: waits for frames of Mac OS 9 and for its sockets, and sees to the timeouts. */
static void *network_thread(void *x) {
    static struct pollfd pf[2 * MAXF + 71];
    static int who[2 * MAXF + 71];
    u8 f[2100];
    double last = 0, n;
    int i, k, np, busy;
    for (;;) {
        np = 0;
        busy = 0;
        pf[0].fd = g_tbe_fd;
        pf[0].events = POLLIN;
        np = 1;
        for (i = 0; i < MAXF; i++)
            if (g_tcp[i].used) {
                struct tcp *t = &g_tcp[i];
                short e = 0;
                if (t->st == CONNECTING || t->nrx) e |= POLLOUT;
                if (t->st == OPEN && !t->heof && t->ntx < SB) e |= POLLIN;
                busy = 1;
                if (e) {
                    pf[np].fd = t->s;
                    pf[np].events = e;
                    who[np++] = i;
                }
            }
        for (i = 0; i < MAXF; i++)
            if (g_udp[i].used) {
                pf[np].fd = g_udp[i].s;
                pf[np].events = POLLIN;
                who[np++] = 1000 + i;
            }
        for (i = 0; i < 64; i++)
            if (S[i].port) {
                pf[np].fd = S[i].s;
                pf[np].events = POLLIN;
                who[np++] = 2000 + i;
            }
        if (at_s >= 0) {
            pf[np].fd = at_s;
            pf[np].events = POLLIN;
            who[np++] = 3000;
        }
        k = poll(pf, np, busy ? 100 : 2000);
        if (k > 0) {
            for (i = 1; i < np; i++)
                if (pf[i].revents) {
                    if (who[i] == 3000)
                        at_in();
                    else if (who[i] >= 2000)
                        s_event(who[i] - 2000);
                    else if (who[i] >= 1000) {
                        if (g_udp[who[i] - 1000].used) u_event(&g_udp[who[i] - 1000]);
                    } else if (g_tcp[who[i]].used && g_tcp[who[i]].s == pf[i].fd)
                        t_event(&g_tcp[who[i]], pf[i].revents);
                }
            if (pf[0].revents)
                for (i = 0; i < 64; i++) {
                    ssize_t r = recv(g_tbe_fd, f, sizeof f, MSG_DONTWAIT);
                    if (r <= 0) {
                        if (r < 0 && errno != EAGAIN && errno != EINTR && errno != ENOBUFS) sleep(1);
                        break;
                    }
                    on_frame(f, r);
                }
        }
        n = now();
        if (n - last < 0.1) continue;
        last = n;
        if (at_s >= 0) at_address(n);
        for (i = 0; i < MAXF; i++)
            if (g_tcp[i].used) t_timer(&g_tcp[i], n);
        for (i = 0; i < MAXF; i++)
            if (g_udp[i].used && !g_udp[i].keep && n - g_udp[i].touched > (g_udp[i].icmp ? 20 : 120)) {
                close(g_udp[i].s);
                g_udp[i].used = 0;
            }
        for (i = 0; i < 64; i++)
            if (S[i].port && S[i].until && n > S[i].until) unserve(S[i].port);
    }
    return x;
}

/* makes the pair; returns the end for TruBlueEnvironment (it inherits it) */
/* OAH_BLOCKED_NAMES, unless it is set: from the settings for all apps, where the last line for it counts */
static void blocked_setting(void) {
    static const char N[] = "OAH_BLOCKED_NAMES=";
    char path[1100], *l = 0;
    size_t z = 0;
    const char *h = getenv("HOME");
    FILE *f;
    if (getenv("OAH_BLOCKED_NAMES") || !h) return;
    snprintf(path, sizeof path, "%s/Library/Application Support/Behistun/Settings/global.env", h);
    if (!(f = fopen(path, "r"))) return;
    while (getline(&l, &z, f) > 0)
        if (!strncmp(l, N, sizeof N - 1)) setenv("OAH_BLOCKED_NAMES", l + sizeof N - 1, 1);
    free(l);
    fclose(f);
}

int bb_net_start(void) {
    int p[2], i, z = 400 * 1024;
    pthread_t th;
    g_filter_level = net_level_of(getenv("CLASSIC_NETWORK"));
    if (g_filter_level == 3 || (getenv("CLASSIC_NO_NET") && atoi(getenv("CLASSIC_NO_NET")))) return -1;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, p)) return -1;
    blocked_setting();
    for (i = 0; i < 2; i++) {
        setsockopt(p[i], SOL_SOCKET, SO_RCVBUF, &z, sizeof z);
        setsockopt(p[i], SOL_SOCKET, SO_SNDBUF, &z, sizeof z);
    }
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    g_tbe_fd = p[0];
    nonblock(g_tbe_fd);
    for (i = 0; i < MAXF; i++) g_tcp[i].s = -1;
    {
        FILE *f = getenv("CLASSIC_CONF") ? fopen(getenv("CLASSIC_CONF"), "r") : 0;
        char l[512];
        if (f) {
            while (fgets(l, sizeof l, f))
                if (!strncmp(l, "CLASSIC_NET_LOG=", 16)) g_logging = atoi(l + 16);
            fclose(f);
        }
    }
    {
        char v[16];
        sprintf(v, "%d", p[1]);
        setenv("CLASSIC_NET_FD", v, 1);
    }
    at_open();
    pthread_create(&th, 0, network_thread, 0);
    return p[1];
}
