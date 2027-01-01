/* Classic's network (translator/src/bbnet.c) at each network setting, with this program in Mac OS 9's place:
 *   sh tests/classic/bbnet_levels.sh LAN_IP      (another device with ssh on, on this Mac's network; this Mac has it on
 * too) It asks for a TCP connection and gets a SYN+ACK (yes) or a reset (no). */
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

static const char *tcp(u32 me, u32 to, int port, int sport) {
    u8 f[2048];
    int n;
    struct pollfd p = {fd, POLLIN, 0};
    double t0 = now();
    memset(f, 0, sizeof f);
    memset(f, 0xff, 6);
    f[6] = 2;
    f[11] = 9;
    p16(f + 12, 0x0800);
    f[14] = 0x45;
    p16(f + 16, 40);
    f[22] = 64;
    f[23] = 6;
    p32(f + 26, me);
    p32(f + 30, to);
    p16(f + 24, checksum_finish(checksum_add(f + 14, 20, 0)));
    p16(f + 34, sport);
    p16(f + 36, port);
    p32(f + 38, 1000);
    f[46] = 0x50;
    f[47] = T_SYN;
    p16(f + 48, 8192);
    p16(f + 50, checksum_finish(checksum_add(f + 34, 20, pseudo(me, to, 6, 20))));
    send(fd, f, 60, 0);
    while (now() - t0 < 6)
        if (poll(&p, 1, 500) > 0 && (n = recv(fd, f, sizeof f, 0)) >= 54 && f[23] == 6 && g16(f + 36) == sport)
            return f[47] & T_RST ? "no" : (f[47] & (T_SYN | T_ACK)) == (T_SYN | T_ACK) ? "yes" : "?";
    return "silence";
}

int main(int c, char **v) {
    u32 me = ntohl(inet_addr(v[1])), lan = ntohl(inet_addr(v[2]));
    u8 f[60] = {0};
    int k = 20000 + getpid() % 9000;
    fd = bb_net_start();
    if (fd < 0) {
        puts("no network at all");
        return 0;
    }
    p16(f + 12, 0x0806);
    f[6] = 2;
    f[11] = 9;
    p16(f + 20, 1);
    memcpy(f + 22, f + 6, 6);
    p32(f + 28, me);
    p32(f + 38, me);
    send(fd, f, 60, 0);
    printf("mac=%s lan=%s internet=%s\n", tcp(me, 0xa9fe0001, 22, k), tcp(me, lan, 22, k + 1),
        tcp(me, 0x01010101, 443, k + 2));
    return 0;
}
