/* the network for Mac OS 9 in the Classic Environment (from the Classic subsystem; started by bluebox.c)
 *
 * On a PowerPC Mac, Classic reads and writes Ethernet frames on a raw socket, and Tiger's SharedIP kernel extension lets it share the
 * Mac's own IP address. That extension is PowerPC code. Here the raw socket is one end of a socket pair (see cl_socket in
 * the shim), and this thread is at the other end: it answers ARP, takes the TCP connections, UDP datagrams and pings of Mac OS 9 out of
 * the frames and makes ordinary sockets of them. Nothing in the kernel, no administrator, and it works with any kind of connection.
 * Mac OS 9 uses the Mac's address as before, so what it sees (router, name servers) is right.
 * Servers: when Mac OS 9 reserves a TCP or UDP port (frames of type 0x88b5 from the shim), this listens there for it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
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
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;
#define SB 65536
#define MAXF 480
#define T_FIN 1
#define T_SYN 2
#define T_RST 4
#define T_PSH 8
#define T_ACK 16
static int nfd = -1, logn; static u8 gmac[6]; static u32 gip; static const u8 mymac[6] = { 0x02, 0x00, 0x43, 0x4c, 0x53, 0x39 }; static u16 ipid;
#define L(...) do { if (logn) { fprintf(stderr, "[net] " __VA_ARGS__); } } while (0)
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }
static u16 g16(const u8 *p) { return p[0] << 8 | p[1]; }
static u32 g32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void p16(u8 *p, u32 v) { p[0] = v >> 8; p[1] = v; }
static void p32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static u32 sum(const u8 *p, int n, u32 s) { for (; n > 1; n -= 2, p += 2) s += g16(p); if (n) s += p[0] << 8; return s; }
static u16 fold(u32 s) { while (s >> 16) s = (s & 0xffff) + (s >> 16); return ~s; }
static const char *ip(u32 a) { static char b[4][16]; static int k; char *o = b[k++ & 3]; sprintf(o, "%u.%u.%u.%u", a >> 24, a >> 16 & 255, a >> 8 & 255, a & 255); return o; }

/* frame buffer: 14 Ethernet, 20 IP, then the protocol's part, which starts at PL */
#define PL 34
static int out_ip(u8 *f, int proto, u32 from, u32 to, int n)
{
    memcpy(f, gmac, 6); memcpy(f + 6, mymac, 6); p16(f + 12, 0x0800);
    f[14] = 0x45; f[15] = 0; p16(f + 16, n + 20); p16(f + 18, ++ipid); p16(f + 20, 0); f[22] = 64; f[23] = proto; p16(f + 24, 0); p32(f + 26, from); p32(f + 30, to);
    p16(f + 24, fold(sum(f + 14, 20, 0))); n += PL; if (n < 60) { memset(f + n, 0, 60 - n); n = 60; }
    return send(nfd, f, n, 0) == n;
}
static u32 pseudo(u32 a, u32 b, int proto, int n) { return (a >> 16) + (a & 0xffff) + (b >> 16) + (b & 0xffff) + proto + n; }

/* ---- TCP ---- */
struct tcp {
    int used, s; u16 gport, rport; u32 raddr; int inbound;
    enum { CONNECTING, SYN_SENT, OPEN } st;                /* CONNECTING: ours to the server; SYN_SENT: Mac OS 9 hasn't confirmed yet */
    u32 una, nxt, wnd, rcv; int mss;                       /* una..nxt: sent to Mac OS 9 and not confirmed; rcv: expected from it */
    u8 *tx; int ntx;                                       /* from the server, starting at una */
    u8 *rx; int nrx;                                       /* from Mac OS 9, not yet written to the server */
    int geof, gshut, heof, finsent, tries, wantack, dups; double sent, touched;
};
static struct tcp T[MAXF];
static int tseg(struct tcp *t, u32 seq, int flags, const u8 *d, int n)
{
    u8 f[1600]; int h = 20, w = SB - t->nrx;
    if (w > 65535) w = 65535;
    p16(f + PL, t->rport); p16(f + PL + 2, t->gport); p32(f + PL + 4, seq); p32(f + PL + 8, flags & T_ACK ? t->rcv : 0);
    f[PL + 13] = flags; p16(f + PL + 14, w); p16(f + PL + 16, 0); p16(f + PL + 18, 0);
    if (flags & T_SYN) { f[PL + 20] = 2; f[PL + 21] = 4; p16(f + PL + 22, 1460); h = 24; }
    f[PL + 12] = h / 4 << 4; if (n) memcpy(f + PL + h, d, n);
    p16(f + PL + 16, fold(sum(f + PL, h + n, pseudo(t->raddr, gip, 6, h + n)))); t->wantack = 0;
    return out_ip(f, 6, t->raddr, gip, h + n);
}
static void tfree(struct tcp *t) { if (t->s >= 0) close(t->s); free(t->tx); free(t->rx); memset(t, 0, sizeof *t); t->s = -1; }
static void treset(struct tcp *t) { tseg(t, t->nxt, T_RST | T_ACK, 0, 0); tfree(t); }
static struct tcp *tnew(void)
{
    int i, o = -1;
    for (i = 0; i < MAXF; i++) if (!T[i].used) break;
    if (i == MAXF) { for (i = 0; i < MAXF; i++) if (o < 0 || T[i].touched < T[o].touched) o = i; i = o; treset(&T[i]); }
    memset(&T[i], 0, sizeof T[i]); T[i].used = 1; T[i].s = -1; T[i].tx = malloc(SB); T[i].rx = malloc(SB); T[i].mss = 536; T[i].touched = now();
    T[i].una = T[i].nxt = arc4random(); return &T[i];
}
static void tout(struct tcp *t)      /* send what Mac OS 9 has room for */
{
    int off, n;
    if (t->st != OPEN) return;
    for (;;) {
        off = t->nxt - t->una; if (off > t->ntx) break;
        n = t->ntx - off; if (n > t->mss) n = t->mss; if (off + n > (int)t->wnd) n = (int)t->wnd - off;
        if (n <= 0) break;
        if (n < t->mss && off + n < t->ntx && off) break;          /* wait for a whole segment's room */
        if (!tseg(t, t->nxt, T_ACK | (off + n == t->ntx ? T_PSH : 0), t->tx + off, n)) return;
        t->nxt += n; t->sent = now();
    }
    if (t->heof && (int)(t->nxt - t->una) == t->ntx && !t->finsent) { if (tseg(t, t->nxt, T_ACK | T_FIN, 0, 0)) { t->nxt++; t->finsent = 1; t->sent = now(); } }
}
static void tflush(struct tcp *t)    /* Mac OS 9's data to the server */
{
    while (t->nrx > 0 && t->st != CONNECTING) {
        ssize_t n = write(t->s, t->rx, t->nrx); int full = t->nrx > SB - 2 * 1460;
        if (n < 0) { if (errno == EINTR) continue; if (errno != EAGAIN && errno != ENOBUFS) treset(t); return; }
        t->nrx -= n; memmove(t->rx, t->rx + n, t->nrx); if (full) tseg(t, t->nxt, T_ACK, 0, 0);
    }
    if (t->geof && !t->nrx && !t->gshut && t->st == OPEN) { shutdown(t->s, SHUT_WR); t->gshut = 1; }
}
static void nonblock(int s) { int on = 1; fcntl(s, F_SETFL, O_NONBLOCK); fcntl(s, F_SETFD, FD_CLOEXEC); setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on); }
static struct sockaddr_in sin_(u32 a, u16 p) { struct sockaddr_in s; memset(&s, 0, sizeof s); s.sin_len = sizeof s; s.sin_family = AF_INET; s.sin_addr.s_addr = htonl(a); s.sin_port = htons(p); return s; }
static void on_tcp(u32 dst, const u8 *p, int n)
{
    u16 sp = g16(p), dp = g16(p + 2); u32 seq = g32(p + 4), ack = g32(p + 8); int fl = p[13], h = (p[12] >> 4) * 4, wnd = g16(p + 14), i, k; struct tcp *t = 0;
    if (n < 20 || h < 20 || h > n) return;
    for (i = 0; i < MAXF && !t; i++) if (T[i].used && T[i].gport == sp && T[i].rport == dp && T[i].raddr == dst) t = &T[i];
    if (t && (fl & T_SYN) && !(fl & T_ACK) && t->rcv != seq + 1) { tfree(t); t = 0; }        /* a new connection from the same port */
    if (!t) {
        if (fl & T_RST) return;
        if ((fl & (T_SYN | T_ACK)) == T_SYN) {
            struct sockaddr_in a = sin_(dst, dp); int on = 1;
            t = tnew(); t->gport = sp; t->rport = dp; t->raddr = dst; t->rcv = seq + 1; t->wnd = wnd;
            for (i = 20; i + 1 < h && p[i]; i += p[i] == 1 ? 1 : p[i + 1] < 2 ? 40 : p[i + 1]) if (p[i] == 2 && i + 3 < h) t->mss = g16(p + i + 2);
            if (t->mss > 1460 || t->mss < 64) t->mss = 1460;
            t->s = socket(AF_INET, SOCK_STREAM, 0); if (t->s < 0) { treset(t); return; }
            nonblock(t->s); setsockopt(t->s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            L("tcp %d -> %s:%d\n", sp, ip(dst), dp);
            if (connect(t->s, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS) { L("connect: %s\n", strerror(errno)); treset(t); }
            return;
        }
        { struct tcp x; memset(&x, 0, sizeof x); x.gport = sp; x.rport = dp; x.raddr = dst; x.rcv = seq + (n - h) + !!(fl & (T_SYN | T_FIN)); tseg(&x, fl & T_ACK ? ack : 0, T_RST | T_ACK, 0, 0); }
        return;
    }
    t->touched = now();
    if (fl & T_RST) { L("tcp %d reset by Mac OS 9\n", sp); if (t->s >= 0) { struct linger lg = { 1, 0 }; setsockopt(t->s, SOL_SOCKET, SO_LINGER, &lg, sizeof lg); } tfree(t); return; }
    if (t->st == CONNECTING) return;                       /* its SYN again */
    if (t->st == SYN_SENT) {
        if (t->inbound) {
            if ((fl & (T_SYN | T_ACK)) != (T_SYN | T_ACK) || ack != t->una + 1) return;
            t->rcv = seq + 1;
            for (i = 20; i + 1 < h && p[i]; i += p[i] == 1 ? 1 : p[i + 1] < 2 ? 40 : p[i + 1]) if (p[i] == 2 && i + 3 < h) t->mss = g16(p + i + 2);
            if (t->mss > 1460) t->mss = 1460;
            t->una = t->nxt = ack; t->st = OPEN; t->wnd = wnd; tseg(t, t->nxt, T_ACK, 0, 0); return;
        }
        if (fl & T_SYN) { tseg(t, t->una, T_SYN | T_ACK, 0, 0); return; }
        if (!(fl & T_ACK) || ack != t->una + 1) return;
        t->una = t->nxt = ack; t->st = OPEN; t->tries = 0;
    }
    if (fl & T_ACK) {
        int d = ack - t->una, out = t->nxt - t->una;
        if (d > 0 && d <= out + (t->tries ? SB : 0)) {
            int dat = d > t->ntx ? t->ntx : d; t->ntx -= dat; memmove(t->tx, t->tx + dat, t->ntx); t->una = ack; if ((int)(t->nxt - t->una) < 0) t->nxt = t->una; t->tries = 0; t->sent = now();
            if (d > dat) { t->finsent = 2; t->nxt = t->una; }    /* our FIN, too */
        }
        /* The window was closed, and is open again: it has dropped the byte that asked for room, so begin with that one, now. The same when it says
           three times that it still waits for una: something was lost. */
        if (d > 0) t->dups = 0; else if (d == 0 && n == h && !(fl & T_FIN) && out > 0 && wnd == (int)t->wnd) t->dups++;
        if (d == 0 && out > 0 && wnd && (!t->wnd || t->dups == 3)) { t->nxt = t->una; if (t->finsent == 1) t->finsent = 0; t->tries = 0; t->sent = now(); }
        t->wnd = wnd;
    }
    p += h; n -= h; k = t->rcv - seq;                      /* already have k bytes of it */
    if (n > 0 || (fl & T_FIN)) {
        if (k < 0 || k > n) { tseg(t, t->nxt, T_ACK, 0, 0); if (k < 0) return; }
        else {
            p += k; n -= k; i = SB - t->nrx; if (n > i) { n = i; fl &= ~T_FIN; }
            if (n > 0 && !t->geof) { memcpy(t->rx + t->nrx, p, n); t->nrx += n; t->rcv += n; }
            if ((fl & T_FIN) && !t->geof) { t->geof = 1; t->rcv++; }
            t->wantack = 1;
        }
    }
    tflush(t); if (!t->used) return;
    tout(t); if (t->wantack) tseg(t, t->nxt, T_ACK, 0, 0);
    if (t->geof && t->gshut && t->finsent == 2) { L("tcp %d done\n", t->gport); tfree(t); }
}
static void t_event(struct tcp *t, int ev)
{
    if (t->st == CONNECTING) {
        int e = 0; socklen_t l = sizeof e; getsockopt(t->s, SOL_SOCKET, SO_ERROR, &e, &l);
        if (e) { L("tcp %d: %s\n", t->gport, strerror(e)); treset(t); return; }
        if (!(ev & POLLOUT)) return;
        t->st = SYN_SENT; tseg(t, t->una, T_SYN | T_ACK, 0, 0); t->sent = now(); t->tries = 0; return;
    }
    if (ev & POLLOUT) { tflush(t); if (!t->used) return; }
    if ((ev & (POLLIN | POLLHUP | POLLERR)) && !t->heof && t->ntx < SB && t->st == OPEN) {
        ssize_t n = read(t->s, t->tx + t->ntx, SB - t->ntx);
        if (n > 0) { t->ntx += n; t->touched = now(); } else if (n == 0) t->heof = 1; else if (errno != EAGAIN && errno != EINTR) { treset(t); return; }
        tout(t);
    }
    if (t->used && t->geof && t->gshut && t->finsent == 2) tfree(t);
}
static void t_timer(struct tcp *t, double n)
{
    double rto = 0.3 * (1 << (t->tries > 6 ? 6 : t->tries));
    if (t->st == CONNECTING) { if (n - t->touched > 80) treset(t); return; }
    if (t->st == SYN_SENT) { if (n - t->sent > 1 + t->tries) { if (++t->tries > 6) { treset(t); return; } t->sent = n; tseg(t, t->una, t->inbound ? T_SYN : T_SYN | T_ACK, 0, 0); } return; }
    if (t->nxt != t->una && n - t->sent > rto) {           /* not confirmed: again from una */
        if (++t->tries > 12) { treset(t); return; }
        t->nxt = t->una; if (t->finsent == 1) t->finsent = 0; if (!t->wnd && t->ntx) { tseg(t, t->una, T_ACK, t->tx, 1); t->nxt = t->una + 1; } else tout(t); t->sent = n;
    } else if (t->ntx && !t->wnd && t->nxt == t->una && n - t->sent > 1) { tseg(t, t->una, T_ACK, t->tx, 1); t->nxt = t->una + 1; t->sent = n; }      /* is there room now? */
    if ((t->geof || t->heof) && n - t->touched > 180) tfree(t); else if (n - t->touched > 4 * 3600) treset(t);
}

/* ---- UDP and ping ---- */
struct udp { int used, s, icmp, keep; u16 gport; u32 raddr; double touched; };
static struct udp U[MAXF];
static struct udp *uget(u16 gport, int icmp, u32 raddr)
{
    int i, o = -1, on = 1; double n = now(); struct sockaddr_in a = sin_(INADDR_ANY, gport);
    for (i = 0; i < MAXF; i++) if (U[i].used && U[i].gport == gport && U[i].icmp == icmp && (!icmp || U[i].raddr == raddr)) { U[i].touched = n; return &U[i]; }
    for (i = 0; i < MAXF && U[i].used; i++) if (!U[i].keep && (o < 0 || U[i].touched < U[o].touched)) o = i;
    if (i == MAXF) { if (o < 0) return 0; i = o; close(U[i].s); U[i].used = 0; }
    U[i].s = icmp ? socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP) : socket(AF_INET, SOCK_DGRAM, 0); if (U[i].s < 0) return 0;
    nonblock(U[i].s); setsockopt(U[i].s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    if (!icmp && gport >= 1024) bind(U[i].s, (struct sockaddr *)&a, sizeof a);      /* the same number if it is free here */
    U[i].used = 1; U[i].gport = gport; U[i].icmp = icmp; U[i].raddr = raddr; U[i].keep = 0; U[i].touched = n; return &U[i];
}
static void u_event(struct udp *u)
{
    u8 f[2100]; struct sockaddr_in a; socklen_t l = sizeof a; ssize_t n = recvfrom(u->s, f + PL + 8, 1472, 0, (struct sockaddr *)&a, &l); u32 from;
    if (n < 0) return;
    from = ntohl(a.sin_addr.s_addr); u->touched = now();
    if (u->icmp) {
        u8 *p = f + PL + 8; int h = n > 20 && p[0] >> 4 == 4 ? (p[0] & 15) * 4 : 0; n -= h; if (n < 8) return;
        memmove(f + PL, p + h, n); if (f[PL]) return;
        p16(f + PL + 4, u->gport); p16(f + PL + 2, 0); p16(f + PL + 2, fold(sum(f + PL, n, 0))); out_ip(f, 1, from, gip, n); return;
    }
    p16(f + PL, ntohs(a.sin_port)); p16(f + PL + 2, u->gport); p16(f + PL + 4, n + 8); p16(f + PL + 6, 0);
    { u16 c = fold(sum(f + PL, n + 8, pseudo(from, gip, 17, n + 8))); p16(f + PL + 6, c ? c : 0xffff); } out_ip(f, 17, from, gip, n + 8);
}

/* ---- servers in Mac OS 9 ---- */
static struct { int s; u16 port; double until; } S[64];
static void serve(int port, double secs)
{
    int i, s, on = 1; struct sockaddr_in a = sin_(INADDR_ANY, port);
    for (i = 0; i < 64; i++) if (S[i].port == port) { if (secs) S[i].until = now() + secs; return; }
    for (i = 0; i < 64 && S[i].port; i++) ;
    if (i == 64 || (s = socket(AF_INET, SOCK_STREAM, 0)) < 0) return;
    nonblock(s); setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) { L("port %d for Mac OS 9: %s\n", port, strerror(errno)); close(s); return; }
    L("listening on port %d for Mac OS 9\n", port); S[i].s = s; S[i].port = port; S[i].until = secs ? now() + secs : 0;
}
static void unserve(int port) { int i; for (i = 0; i < 64; i++) if (S[i].port == port) { close(S[i].s); S[i].port = 0; L("port %d closed\n", port); } }
static void s_event(int i)
{
    struct sockaddr_in a; socklen_t l = sizeof a; int s = accept(S[i].s, (struct sockaddr *)&a, &l), on = 1; struct tcp *t;
    if (s < 0) return;
    nonblock(s); setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    t = tnew(); t->s = s; t->inbound = 1; t->gport = S[i].port; t->rport = ntohs(a.sin_port); t->raddr = ntohl(a.sin_addr.s_addr); t->st = SYN_SENT; t->sent = now();
    if (t->raddr == gip || t->raddr >> 24 == 127) t->raddr = (gip & 0xffffff00) | ((gip & 255) == 254 ? 253 : 254);     /* from this Mac itself: Mac OS 9 has the same address */
    L("tcp from %s:%d to port %d\n", ip(t->raddr), t->rport, t->gport); tseg(t, t->una, T_SYN, 0, 0);
}

static void on_frame(u8 *f, int n)
{
    int ty = n < 14 ? 0 : g16(f + 12);
    if (ty == 0x88b5 && n >= 18) { int port = g16(f + 16); if (f[14] == 6) { if (f[15]) serve(port, 0); else unserve(port); } else if (f[14] == 17 && f[15]) { struct udp *u = uget(port, 0, 0); if (u) u->keep = 1; } return; }
    if (ty == 0x0806 && n >= 42) {
        u32 spa = g32(f + 28), tpa = g32(f + 38); memcpy(gmac, f + 22, 6);
        if (spa && !gip) gip = spa;
        if (g16(f + 20) != 1 || !spa || spa == tpa || tpa == gip) return;        /* who has my own address? Nobody else */
        gip = spa; memcpy(f, gmac, 6); memcpy(f + 6, mymac, 6); p16(f + 20, 2); memcpy(f + 32, f + 22, 6); p32(f + 38, spa); memcpy(f + 22, mymac, 6); p32(f + 28, tpa); if (n < 60) { memset(f + n, 0, 60 - n); n = 60; } send(nfd, f, n, 0); return;
    }
    if (ty == 0x0800 && n >= 34 && f[14] >> 4 == 4) {
        int h = (f[14] & 15) * 4, len = g16(f + 16); u32 src = g32(f + 26), dst = g32(f + 30); u8 *p = f + 14 + h; int k = len - h;
        if (len + 14 > n || k < 8 || (g16(f + 20) & 0x3fff) || !src) return;      /* (no fragments) */
        gip = src; memcpy(gmac, f + 6, 6);
        if (f[23] == 6) { if (k > 30 && g16(p + 2) == 21) { int h2 = (p[12] >> 4) * 4, a, b, c, d, x, y; char t[64] = ""; if (k - h2 > 6 && k - h2 < 60) { memcpy(t, p + h2, k - h2); if (sscanf(t, "PORT %d,%d,%d,%d,%d,%d", &a, &b, &c, &d, &x, &y) == 6) serve((x & 255) << 8 | (y & 255), 120); } }
            on_tcp(dst, p, k); }
        else if (f[23] == 17) { struct udp *u = uget(g16(p), 0, 0); struct sockaddr_in a = sin_(dst, g16(p + 2)); int m = g16(p + 4) - 8; if (u && m >= 0 && m <= k - 8) { ssize_t r = sendto(u->s, p + 8, m, 0, (struct sockaddr *)&a, sizeof a); L("udp %d -> %s:%d %d%s\n", g16(p), ip(dst), g16(p + 2), m, r < 0 ? strerror(errno) : ""); } }
        else if (f[23] == 1 && p[0] == 8) { struct udp *u = uget(g16(p + 4), 1, dst); struct sockaddr_in a = sin_(dst, 0); if (u) sendto(u->s, p, k, 0, (struct sockaddr *)&a, sizeof a); }
    }
}
static void *loop(void *x)
{
    static struct pollfd pf[2 * MAXF + 70]; static int who[2 * MAXF + 70]; u8 f[2100]; double last = 0, n; int i, k, np, busy;
    for (;;) {
        np = 0; busy = 0; pf[0].fd = nfd; pf[0].events = POLLIN; np = 1;
        for (i = 0; i < MAXF; i++) if (T[i].used) { struct tcp *t = &T[i]; short e = 0;
            if (t->st == CONNECTING || t->nrx) e |= POLLOUT; if (t->st == OPEN && !t->heof && t->ntx < SB) e |= POLLIN; busy = 1;
            if (e) { pf[np].fd = t->s; pf[np].events = e; who[np++] = i; } }
        for (i = 0; i < MAXF; i++) if (U[i].used) { pf[np].fd = U[i].s; pf[np].events = POLLIN; who[np++] = 1000 + i; }
        for (i = 0; i < 64; i++) if (S[i].port) { pf[np].fd = S[i].s; pf[np].events = POLLIN; who[np++] = 2000 + i; }
        k = poll(pf, np, busy ? 100 : 2000);
        if (k > 0) {
            for (i = 1; i < np; i++) if (pf[i].revents) { if (who[i] >= 2000) s_event(who[i] - 2000); else if (who[i] >= 1000) { if (U[who[i] - 1000].used) u_event(&U[who[i] - 1000]); } else if (T[who[i]].used && T[who[i]].s == pf[i].fd) t_event(&T[who[i]], pf[i].revents); }
            if (pf[0].revents) for (i = 0; i < 64; i++) { ssize_t r = recv(nfd, f, sizeof f, MSG_DONTWAIT); if (r <= 0) { if (r < 0 && errno != EAGAIN && errno != EINTR && errno != ENOBUFS) sleep(1); break; } on_frame(f, r); }
        }
        n = now(); if (n - last < 0.1) continue; last = n;
        for (i = 0; i < MAXF; i++) if (T[i].used) t_timer(&T[i], n);
        for (i = 0; i < MAXF; i++) if (U[i].used && !U[i].keep && n - U[i].touched > (U[i].icmp ? 20 : 120)) { close(U[i].s); U[i].used = 0; }
        for (i = 0; i < 64; i++) if (S[i].port && S[i].until && n > S[i].until) unserve(S[i].port);
    }
    return x;
}
/* makes the pair; returns the end for TruBlueEnvironment (it inherits it) */
int bb_net_start(void)
{
    int p[2], i, z = 400 * 1024; pthread_t th;
    if (getenv("CLASSIC_NO_NET") && atoi(getenv("CLASSIC_NO_NET"))) return -1;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, p)) return -1;
    for (i = 0; i < 2; i++) { setsockopt(p[i], SOL_SOCKET, SO_RCVBUF, &z, sizeof z); setsockopt(p[i], SOL_SOCKET, SO_SNDBUF, &z, sizeof z); }
    fcntl(p[0], F_SETFD, FD_CLOEXEC); nfd = p[0]; nonblock(nfd); for (i = 0; i < MAXF; i++) T[i].s = -1;
    { FILE *f = getenv("CLASSIC_CONF") ? fopen(getenv("CLASSIC_CONF"), "r") : 0; char l[512]; if (f) { while (fgets(l, sizeof l, f)) if (!strncmp(l, "CLASSIC_NET_LOG=", 18)) logn = atoi(l + 18); fclose(f); } }
    { char v[16]; sprintf(v, "%d", p[1]); setenv("CLASSIC_NET_FD", v, 1); }
    pthread_create(&th, 0, loop, 0); return p[1];
}
