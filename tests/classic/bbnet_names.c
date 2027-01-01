/* Classic's name lookups (translator/src/bbnet.c) with a list of blocked names, with this program in Mac OS 9's place:
 *   sh tests/classic/bbnet_names.sh NAME_SERVER     It asks for a blocked name and another one. */
#include <ifaddrs.h>
#include <net/if.h>
#include <time.h>
#include "net_where.inc" /* (and net_level_of: out of sys.c) */

/* (bbtls.c: tests/classic/tls9.c) */
int bb_tls_open(u32 a, int port, int lg) {
    return -1;
}

void bb_tls_dns(const u8 *p, int n) {}

static int fd;

static void ask(u32 me, u32 dns, const char *name, int sport) {
    u8 f[2048] = {0}, *d = f + 42;
    char b[256], *p, *q = b;
    int n = 12, r;
    struct pollfd pf = {0, POLLIN, 0};
    double t0 = now();
    pf.fd = fd;
    strcpy(b, name);
    memcpy(d, "\x12\x34\1\0\0\1\0\0\0\0\0\0", 12);
    while ((p = strsep(&q, "."))) {
        d[n] = strlen(p);
        memcpy(d + n + 1, p, d[n]);
        n += d[n] + 1;
    }
    memcpy(d + n, "\0\0\1\0\1", 5);
    n += 5;
    memset(f, 0xff, 6);
    f[6] = 2;
    f[11] = 9;
    p16(f + 12, 0x0800);
    f[14] = 0x45;
    p16(f + 16, 28 + n);
    f[22] = 64;
    f[23] = 17;
    p32(f + 26, me);
    p32(f + 30, dns);
    p16(f + 24, checksum_finish(checksum_add(f + 14, 20, 0)));
    p16(f + 34, sport);
    p16(f + 36, 53);
    p16(f + 38, 8 + n);
    send(fd, f, 42 + n, 0);
    while (now() - t0 < 6)
        if (poll(&pf, 1, 500) > 0 && (r = recv(fd, f, sizeof f, 0)) >= 54 && f[23] == 17 && g16(f + 36) == sport) {
            u16 c = checksum_finish(checksum_add(f + 34, g16(f + 38), pseudo(dns, me, 17, g16(f + 38))));
            printf("%s: id %x, code %d, %d answers, checksum %s, %s\n", name, g16(d), d[3] & 15, g16(d + 6),
                c ? "WRONG" : "ok", now() - t0 < .02 ? "at once" : "from the server");
            return;
        }
    printf("%s: silence\n", name);
}

int main(int c, char **v) {
    u32 me = ntohl(inet_addr(v[1])), dns = ntohl(inet_addr(v[2]));
    u8 f[60] = {0};
    int k = 20000 + getpid() % 9000;
    fd = bb_net_start();
    if (fd < 0) return 1;
    p16(f + 12, 0x0806);
    f[6] = 2;
    f[11] = 9;
    p16(f + 20, 1);
    memcpy(f + 22, f + 6, 6);
    p32(f + 28, me);
    p32(f + 38, me);
    send(fd, f, 60, 0);
    ask(me, dns, "www.example.com", k);
    ask(me, dns, "www.example.org", k + 1);
    return 0;
}
