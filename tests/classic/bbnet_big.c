/* Classic's network (translator/src/bbnet.c): datagrams larger than a frame, both ways, and AppleTalk in UDP. This
 * plays Mac OS 9 on the raw socket. bbnet_big            with an echo server of its own on this Mac bbnet_big peer IP
 * AppleTalk with another machine, which runs bbatalk_peer.py */
#include "../../translator/src/bbnet.c"

/* (bbtls.c: tests/classic/tls9.c) */
int bb_tls_open(u32 a, int port, int lg) {
    return -1;
}

void bb_tls_dns(const u8 *p, int n) {}

int net_level_of(const char *v) {
    return v ? atoi(v) : 0;
}

int net_where(int fam, const u8 *a) {
    return a[0] == 8 ? 1 : 4;
}

static int m9, bad;
static const u8 mine[6] = {0, 0x1b, 0x63, 1, 2, 3};
static u32 self;

static void ck(const char *w, int ok) {
    printf("%s: %s\n", w, ok ? "right" : "WRONG");
    if (!ok) bad = 1;
}

static void out(int proto, u32 to, u16 id, const u8 *d, int n, int o, int m) {
    u8 f[1600];
    memset(f, 0, sizeof f);
    memcpy(f, mymac, 6);
    memcpy(f + 6, mine, 6);
    p16(f + 12, 0x0800);
    f[14] = 0x45;
    p16(f + 16, m + 20);
    p16(f + 18, id);
    p16(f + 20, o / 8 | (o + m < n ? 0x2000 : 0));
    f[22] = 64;
    f[23] = proto;
    p32(f + 26, self);
    p32(f + 30, to);
    p16(f + 24, fold(sum(f + 14, 20, 0)));
    memcpy(f + 34, d + o, m);
    send(m9, f, m + 34 < 60 ? 60 : m + 34, 0);
}

static u8 in[66000];
static int frames;

static int get(int proto) /* put together what comes back, checking the headers */
{
    u8 f[2100];
    int end = 0, got = 0;
    struct timeval t = {2, 0};
    setsockopt(m9, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    frames = 0;
    for (;;) {
        ssize_t r = recv(m9, f, sizeof f, 0);
        int m, o;
        if (r < 0) return -1;
        if (g16(f + 12) != 0x0800 || f[23] != proto) continue;
        if (r > 1514 || fold(sum(f + 14, 20, 0)) || memcmp(f, mine, 6)) return -2;
        m = g16(f + 16) - 20;
        o = (g16(f + 20) & 0x1fff) * 8;
        memcpy(in + o, f + 34, m);
        got += m;
        frames++;
        if (!(g16(f + 20) & 0x2000)) end = o + m;
        if (end && got == end) return end;
    }
}

static void *echo(void *x) {
    int s = (int)(long)x, z = 65535;
    static u8 b[66000];
    struct sockaddr_in a;
    socklen_t l;
    ssize_t n;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &z, sizeof z);
    for (;;) {
        l = sizeof a;
        if ((n = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&a, &l)) >= 0)
            sendto(s, b, n, 0, (struct sockaddr *)&a, l);
    }
}

static void aarp(u8 *f, const u8 *to, const u8 *from, int op, const u8 *target) {
    memset(f, 0, 60);
    memcpy(f, to, 6);
    memcpy(f + 6, from, 6);
    p16(f + 12, 36);
    memcpy(f + 14, "\xaa\xaa\x03\0\0\0\x80\xf3\0\1\x80\x9b\6\4", 14);
    p16(f + 28, op);
    memcpy(f + 30, from, 6);
    p32(f + 36, 0xff0011);
    if (target) memcpy(f + 40, target, 6);
    p32(f + 46, 0xff0022);
}

int main(int c, char **v) {
    static u8 d[66000];
    int s = socket(AF_INET, SOCK_DGRAM, 0), i, k, n;
    struct sockaddr_in a = sin_(INADDR_LOOPBACK, 0);
    socklen_t l = sizeof a;
    pthread_t th;
    u8 f[2100];
    static const int sz[] = {100, 1472, 1473, 9000, 20000, 60000};
    static const u8 at[6] = {9, 0, 7, 255, 255, 255};
    setvbuf(stdout, 0, _IONBF, 0);
    setenv("CLASSIC_APPLETALK", "1", 1);
    if (c < 3) setenv("CLASSIC_APPLETALK_PORT", "16066", 1);
    self = at_me();
    m9 = bb_net_start();
    if (m9 < 0) return 2;
    /* who has 255.0.34? The peer answers to our address; then a DDP packet to it alone, which comes back */
    if (c > 2) {
        aarp(f, at, mine, 1, 0);
        send(m9, f, 60, 0);
        {
            struct timeval t = {5, 0};
            setsockopt(m9, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        }
        n = recv(m9, f, sizeof f, 0);
        ck("AARP answer", n >= 50 && at_is(f, n) == 2 && !memcmp(f, mine, 6) && !memcmp(f + 40, mine, 6) &&
                              f[30] == 'B' && f[31] == '2' && g16(f + 28) == 2);
        if (n < 0) return 1;
        {
            u8 to[6];
            memcpy(to, f + 30, 6);
            memset(f, 7, 600);
            memcpy(f, to, 6);
            memcpy(f + 6, mine, 6);
            p16(f + 12, 586);
            memcpy(f + 14, "\xaa\xaa\3\x08\0\7\x80\x9b", 8);
            send(m9, f, 600, 0);
            memset(f, 0, 600);
            n = recv(m9, f, sizeof f, 0);
            ck("DDP there and back", n == 600 && !memcmp(f, mine, 6) && !memcmp(f + 6, to, 6) && f[599] == 7);
        }
        return bad;
    }
    bind(s, (struct sockaddr *)&a, sizeof a);
    getsockname(s, (struct sockaddr *)&a, &l);
    pthread_create(&th, 0, echo, (void *)(long)s);
    for (i = 0; i < 6; i++) {
        char w[60];
        n = sz[i];
        for (k = 0; k < n + 8; k++) d[k] = k * 7 + (k >> 8);
        p16(d, 50100);
        p16(d + 2, ntohs(a.sin_port));
        p16(d + 4, n + 8);
        p16(d + 6, 0);
        /* the last part first, one of them twice */
        {
            int fr = (n + 8 + 1479) / 1480, j;
            for (j = fr - 1; j >= 0; j--) {
                int o = j * 1480, m = n + 8 - o > 1480 ? 1480 : n + 8 - o;
                out(17, THISMAC, 100 + i, d, n + 8, o, m);
                if (fr > 2 && j == 1) out(17, THISMAC, 100 + i, d, n + 8, o, m);
            }
        }
        k = get(17);
        sprintf(w, "datagram of %d bytes, %d frames", n, frames);
        ck(w, k == n + 8 && !memcmp(in + 8, d + 8, n) && g16(in + 2) == 50100 &&
                  !fold(sum(in, k, pseudo(THISMAC, self, 17, k))));
    }
    out(17, THISMAC, 900, d, 5000, 0, 1480);
    k = get(17);
    ck("a part alone gives nothing", k == -1);
    n = 3000;
    memset(d, 5, n);
    d[0] = 8;
    d[1] = 0;
    p16(d + 2, 0);
    p16(d + 4, 77);
    p16(d + 6, 1);
    p16(d + 2, fold(sum(d, n, 0)));
    for (k = 0; k < n; k += 1480) out(1, THISMAC, 901, d, n, k, n - k > 1480 ? 1480 : n - k);
    k = get(1);
    ck("ping of 3000 bytes",
        k == n && in[0] == 0 && g16(in + 4) == 77 && !memcmp(in + 8, d + 8, n - 8) && !fold(sum(in, k, 0)));
    /* AppleTalk: another machine's frame comes in with our address, our own and a foreign one don't */
    {
        u8 o[6] = {'B', '2', 10, 9, 8, 7}, z[6] = {'B', '2', 1, 1, 1, 1}, q[600];
        struct sockaddr_in b = sin_(at_me(), 16066);
        struct timeval t = {1, 0};
        s = socket(AF_INET, SOCK_DGRAM, 0);
        aarp(f, at, mine, 1, 0);
        send(m9, f, 60, 0);
        usleep(200000);
        while (recv(m9, f, sizeof f, MSG_DONTWAIT) > 0);
        setsockopt(m9, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        aarp(q, z, o, 2, z);
        sendto(s, q, 50, 0, (struct sockaddr *)&b, sizeof b);
        aarp(q, at, at_mac, 1, 0);
        sendto(s, q, 50, 0, (struct sockaddr *)&b, sizeof b);
        memset(q + 14, 0, 8);
        sendto(s, q, 50, 0, (struct sockaddr *)&b, sizeof b);
        aarp(q, at_mac, o, 2, at_mac);
        sendto(s, q, 50, 0, (struct sockaddr *)&b, sizeof b);
        n = recv(m9, f, sizeof f, 0);
        ck("AppleTalk in", n == 60 && !memcmp(f, mine, 6) && !memcmp(f + 40, mine, 6) && !memcmp(f + 6, o, 6));
        ck("nothing else in", recv(m9, f, sizeof f, 0) < 0);
    }
    return bad;
}
