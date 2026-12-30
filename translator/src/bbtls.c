/* today's TLS for Mac OS 9 programs in the Classic Environment (bbnet.c hands their connections to https, secure mail
 * and news ports over)
 *
 * Their own SSL libraries (Internet Explorer 5, Netscape, Outlook Express) stop at SSL 3 or TLS 1.0, which servers
 * refuse today. So a connection is made in two halves: this Mac's Secure Transport talks to the server (TLS 1.2 or 1.3)
 * and checks its certificate, and here is a small SSL 3 / TLS 1.0 server for the Mac OS 9 program (RSA with RC4, 3DES,
 * DES or AES), all inside this process: nothing encrypted the old way leaves the Mac. The program sees a certificate
 * for the same name, signed by an authority of this Mac's own, made the first time (Classic's folder). It is a stranger
 * to Mac OS 9, so programs ask whether to go on, some for every connection. http://169.254.0.2/ gives a browser the
 * authority's certificate, to accept it once and for good. It is not added to macOS. When the server can't be reached
 * that way, its certificate isn't good, or the program offers nothing we know, the connection goes to the server as it
 * is, with the program's own library, as without this. PPCX_NO_TLS=1: always. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <CommonCrypto/CommonCrypto.h>
#include <Security/Security.h>
#include <Security/SecureTransport.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
static int logn;
#define L(...)                                            \
    do {                                                  \
        if (logn) fprintf(stderr, "[tls9] " __VA_ARGS__); \
    } while (0)

/* ---- which name an address has: from the DNS answers Mac OS 9 gets (its programs don't tell the server the name) ----
 */
/* ponytail: the last name asked for wins when several share an address (CDNs); the program's request itself would tell,
 * but only after the handshake */
static struct {
    u32 a;
    char n[128];
} names[512];

static int nnames;
static pthread_mutex_t g_names_lock = PTHREAD_MUTEX_INITIALIZER;

/* Reads a name server's reply on its way to Mac OS 9 and notes which addresses belong to the name: the certificate
   for a connection must have the name, and the connection only has the address. */
void bb_tls_dns(const u8 *p, int n) {
    char q[256];
    int i = 12, k = 0, an, l;
    if (n < 17 || !(p[2] & 0x80) || p[4] || p[5] != 1) return;
    while (i < n && (l = p[i])) {
        if (l > 63 || i + 1 + l >= n || k + l + 2 > 127) return;
        if (k) q[k++] = '.';
        memcpy(q + k, p + i + 1, l);
        k += l;
        i += l + 1;
    }
    q[k] = 0;
    i += 5;
    for (l = 0; l < k; l++)
        if (!((q[l] >= '0' && q[l] <= '9') || ((q[l] | 32) >= 'a' && (q[l] | 32) <= 'z') || q[l] == '-' ||
                q[l] == '.' || q[l] == '_'))
            return;
    for (an = p[6] << 8 | p[7]; k && an-- > 0 && i < n;) {
        int ty, len;
        while (i < n && p[i] && p[i] < 0xc0) i += p[i] + 1;
        i += i < n && p[i] ? 2 : 1;
        if (i + 10 > n) return;
        ty = p[i] << 8 | p[i + 1];
        len = p[i + 8] << 8 | p[i + 9];
        i += 10;
        if (i + len > n) return;
        if (ty == 1 && len == 4) {
            u32 a = (u32)p[i] << 24 | p[i + 1] << 16 | p[i + 2] << 8 | p[i + 3];
            int j;
            pthread_mutex_lock(&g_names_lock);
            for (j = 0; j < 512 && names[j].a != a; j++);
            if (j == 512) j = nnames++ & 511;
            names[j].a = a;
            strcpy(names[j].n, q);
            pthread_mutex_unlock(&g_names_lock);
        }
        i += len;
    }
}

static int name_of(u32 a, char *o) {
    int j, ok = 0;
    pthread_mutex_lock(&g_names_lock);
    for (j = 0; j < 512; j++)
        if (a && names[j].a == a) {
            strcpy(o, names[j].n);
            ok = 1;
        }
    pthread_mutex_unlock(&g_names_lock);
    return ok;
}

/* ---- certificates ---- */
typedef struct {
    u8 b[4096];
    int n;
} der;

static void put(der *d, int tag, const void *p, int n) /* tag, length, contents */
{
    if (d->n + n + 5 > (int)sizeof d->b) return;
    d->b[d->n++] = tag;
    if (n > 255) {
        d->b[d->n++] = 0x82;
        d->b[d->n++] = n >> 8;
    } else if (n > 127)
        d->b[d->n++] = 0x81;
    d->b[d->n++] = n;
    memcpy(d->b + d->n, p, n);
    d->n += n;
}

static void name(der *d, const char *cn) {
    der a = {{0}, 0}, s = {{0}, 0}, t = {{0}, 0};
    put(&a, 6, "\x55\x04\x03", 3);
    put(&a, 0x13, cn, (int)strlen(cn));
    put(&s, 0x30, a.b, a.n);
    put(&t, 0x31, s.b, s.n);
    put(d, 0x30, t.b, t.n);
}

#define CA_NAME "Behistun Subsystem for Classic"
static SecKeyRef g_ca_key, key;
static pthread_mutex_t g_ca_lock = PTHREAD_MUTEX_INITIALIZER;

static CFDataRef sign(SecKeyRef k, const u8 *p, int n) {
    CFDataRef d = CFDataCreate(0, p, n),
              s = SecKeyCreateSignature(k, kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA1, d, 0);
    CFRelease(d);
    return s;
}

/* Makes a certificate for the name cn, signed with the certificate authority made here (ca: that authority's own). */
static int make_certificate(const char *cn, int ca, der *out) {
    static const u8 alg[] = {0x30, 13, 6, 9, 0x2a, 0x86, 0x48, 0x86, 0xf7, 13, 1, 1, 5, 5, 0},
                    rsa[] = {0x30, 13, 6, 9, 0x2a, 0x86, 0x48, 0x86, 0xf7, 13, 1, 1, 1, 5, 0};
    der t = {{0}, 0}, v = {{0}, 0}, k = {{0}, 0}, all = {{0}, 0};
    u8 ser[20], bits[1200];
    CFDataRef pk, sg;
    SecKeyRef pub = SecKeyCopyPublicKey(ca ? g_ca_key : key);
    if (!pub) return 0;
    pk = SecKeyCopyExternalRepresentation(pub, 0);
    CFRelease(pub);
    if (!pk) return 0;
    /* (the same certificate each time: Internet Explorer connects again after its question) */
    put(&t, 0xa0, "\x02\x01\x02", 3);
    CC_SHA1(cn, (CC_LONG)strlen(cn), ser);
    ser[0] = 0x40 | (ser[0] & 0x3f);
    put(&t, 2, ser, 8);
    memcpy(t.b + t.n, alg, sizeof alg);
    t.n += sizeof alg;
    name(&t, CA_NAME);
    put(&v, 0x17, "000101000000Z", 13);
    put(&v, 0x17, "391231235959Z", 13);
    put(&t, 0x30, v.b, v.n);
    name(&t, cn);
    memcpy(k.b, rsa, sizeof rsa);
    k.n = sizeof rsa;
    bits[0] = 0;
    memcpy(bits + 1, CFDataGetBytePtr(pk), CFDataGetLength(pk));
    put(&k, 3, bits, (int)CFDataGetLength(pk) + 1);
    put(&t, 0x30, k.b, k.n);
    CFRelease(pk);
    /* it is an authority */
    if (ca)
        put(&t, 0xa3, "\x30\x11\x30\x0f\x06\x03\x55\x1d\x13\x01\x01\xff\x04\x05\x30\x03\x01\x01\xff", 19);
    else { /* it is not; for signing and keys; for servers. Internet Explorer 5 calls a version 3 certificate without
              extensions invalid */
        v.n = k.n = 0;
        put(&v, 0x30, "\x06\x03\x55\x1d\x13\x04\x02\x30\x00", 9);
        put(&v, 0x30, "\x06\x03\x55\x1d\x0f\x04\x04\x03\x02\x05\xa0", 11);
        put(&v, 0x30, "\x06\x03\x55\x1d\x25\x04\x0c\x30\x0a\x06\x08\x2b\x06\x01\x05\x05\x07\x03\x01", 19);
        put(&k, 0x30, v.b, v.n);
        put(&t, 0xa3, k.b, k.n);
    }
    put(&all, 0x30, t.b, t.n);
    if (!(sg = sign(g_ca_key, all.b, all.n))) return 0;
    memcpy(all.b + all.n, alg, sizeof alg);
    all.n += sizeof alg;
    bits[0] = 0;
    memcpy(bits + 1, CFDataGetBytePtr(sg), CFDataGetLength(sg));
    put(&all, 3, bits, (int)CFDataGetLength(sg) + 1);
    CFRelease(sg);
    out->n = 0;
    put(out, 0x30, all.b, all.n);
    return 1;
}

static SecKeyRef rsakey(int bits, const char *file) /* the one in the file, or a new one */
{
    CFNumberRef nb = CFNumberCreate(0, kCFNumberIntType, &bits);
    const void *k[] = {kSecAttrKeyType, kSecAttrKeySizeInBits, kSecAttrKeyClass},
               *v[] = {kSecAttrKeyTypeRSA, nb, kSecAttrKeyClassPrivate};
    SecKeyRef r = 0;
    u8 b[4096];
    ssize_t n;
    int f;
    if (file && (f = open(file, O_RDONLY)) >= 0) {
        n = read(f, b, sizeof b);
        close(f);
        if (n > 0) {
            CFDataRef d = CFDataCreate(0, b, n);
            CFDictionaryRef a =
                CFDictionaryCreate(0, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            r = SecKeyCreateWithData(d, a, 0);
            CFRelease(d);
            CFRelease(a);
        }
    }
    if (!r) {
        CFDictionaryRef a =
            CFDictionaryCreate(0, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        r = SecKeyCreateRandomKey(a, 0);
        CFRelease(a);
        if (r && file) {
            CFDataRef d = SecKeyCopyExternalRepresentation(r, 0);
            if (d && (f = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600)) >= 0) {
                fchmod(f, 0600);
                if (write(f, CFDataGetBytePtr(d), CFDataGetLength(d)) != CFDataGetLength(d)) unlink(file);
                close(f);
            }
            if (d) CFRelease(d);
        }
    }
    CFRelease(nb);
    return r;
}

static der cacert;

static int make_keys(void) {
    int ok;
    pthread_mutex_lock(&g_ca_lock);
    if (!key) {
        char p[1024];
        const char *h = getenv("HOME");
        snprintf(
            p, sizeof p, "%s/Library/Application Support/Behistun Subsystem for Classic/Encryption key", h ? h : "");
        g_ca_key = rsakey(2048, h ? p : 0);
        key = rsakey(1024, 0);
        if (g_ca_key && key) make_certificate(CA_NAME, 1, &cacert);
    }
    ok = g_ca_key && key && cacert.n;
    pthread_mutex_unlock(&g_ca_lock);
    return ok;
}

/* ---- the server half: SSL 3 and TLS 1.0 ---- */
typedef struct {
    CCCryptorRef c;
    u8 mac[20];
    u32 seq;
} dir;

typedef struct {
    int fd, ver, enc_in, enc_out, suite, mlen, keyl, ivl, alg;
    dir in, out;
    u8 cr[32], sr[32], master[48], sid[32];
    int nsid;
    CC_MD5_CTX m;
    CC_SHA1_CTX s;
    u8 rec[18500], hs[9000];
    int nhs;
} ssl;

/* the best one that both know; mac: 16 MD5, 20 SHA */
static const struct {
    u16 id;
    u8 alg, keyl, ivl, mac;
} suites[] = {{0x35, kCCAlgorithmAES, 32, 16, 20}, {0x2f, kCCAlgorithmAES, 16, 16, 20},
    {0x0a, kCCAlgorithm3DES, 24, 8, 20}, {0x05, kCCAlgorithmRC4, 16, 0, 20}, {0x04, kCCAlgorithmRC4, 16, 0, 16},
    {0x09, kCCAlgorithmDES, 8, 8, 20}};

static int rdall(int fd, u8 *p, int n) {
    while (n > 0) {
        struct pollfd f = {fd, POLLIN, 0};
        ssize_t k;
        if (poll(&f, 1, 600000) <= 0) return 0; /* (it may be asking about the certificate) */
        k = read(fd, p, n);
        if (k <= 0) {
            if (k < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            return 0;
        }
        p += k;
        n -= k;
    }
    return 1;
}

static int wrall(int fd, const u8 *p, int n) {
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0) {
            struct pollfd f = {fd, POLLOUT, 0};
            if (errno != EAGAIN && errno != EINTR && errno != ENOBUFS) return 0;
            if (poll(&f, 1, 180000) <= 0) return 0;
            continue;
        }
        p += k;
        n -= k;
    }
    return 1;
}

/* TLS 1.0: MD5 and SHA-1, half the secret each */
static void tls_prf(const u8 *sec, int sn, const char *lab, const u8 *seed, int n, u8 *o, int on) {
    int h, i, half = (sn + 1) / 2, ln = (int)strlen(lab);
    memset(o, 0, on);
    for (h = 0; h < 2; h++) {
        CCHmacAlgorithm a = h ? kCCHmacAlgSHA1 : kCCHmacAlgMD5;
        int hl = h ? 20 : 16, k;
        const u8 *s = h ? sec + sn - half : sec;
        u8 A[20], b[20 + 32 + 64], r[20];
        memcpy(b, lab, ln);
        memcpy(b + ln, seed, n);
        CCHmac(a, s, half, b, ln + n, A);
        for (i = 0; i < on; i += hl) {
            memcpy(b, A, hl);
            memcpy(b + hl, lab, ln);
            memcpy(b + hl + ln, seed, n);
            CCHmac(a, s, half, b, hl + ln + n, r);
            for (k = 0; k < hl && i + k < on; k++) o[i + k] ^= r[k];
            CCHmac(a, s, half, A, hl, A);
        }
    }
}

static void kdf3(const u8 *sec, int sn, const u8 *r1, const u8 *r2, u8 *o, int on) /* SSL 3 */
{
    int i, k;
    u8 l[16], h[20], d[16];
    CC_SHA1_CTX s;
    CC_MD5_CTX m;
    for (i = 0; i * 16 < on; i++) {
        memset(l, 'A' + i, i + 1);
        CC_SHA1_Init(&s);
        CC_SHA1_Update(&s, l, i + 1);
        CC_SHA1_Update(&s, sec, sn);
        CC_SHA1_Update(&s, r1, 32);
        CC_SHA1_Update(&s, r2, 32);
        CC_SHA1_Final(h, &s);
        CC_MD5_Init(&m);
        CC_MD5_Update(&m, sec, sn);
        CC_MD5_Update(&m, h, 20);
        CC_MD5_Final(d, &m);
        for (k = 0; k < 16 && i * 16 + k < on; k++) o[i * 16 + k] = d[k];
    }
}

/* The checksum (MAC) of one record in o, as SSL 3 or TLS 1.0 has it. d: the direction, with its key and sequence
   number. */
static void record_mac(ssl *c, dir *d, int type, const u8 *p, int n, u8 *o) {
    u8 h[13] = {0, 0, 0, 0, d->seq >> 24, d->seq >> 16, d->seq >> 8, d->seq, type}, pad[48];
    int k = 9, pl = c->mlen == 16 ? 48 : 40;
    d->seq++;
    if (c->ver == 0x301) {
        h[9] = 3;
        h[10] = 1;
        k = 11;
    }
    h[k++] = n >> 8;
    h[k++] = n;
    if (c->ver == 0x301) {
        CCHmacContext x;
        CCHmacInit(&x, c->mlen == 16 ? kCCHmacAlgMD5 : kCCHmacAlgSHA1, d->mac, c->mlen);
        CCHmacUpdate(&x, h, k);
        CCHmacUpdate(&x, p, n);
        CCHmacFinal(&x, o);
        return;
    }
#define H3(T, X)                         \
    {                                    \
        X##_CTX x;                       \
        memset(pad, 0x36, 48);           \
        X##_Init(&x);                    \
        X##_Update(&x, d->mac, c->mlen); \
        X##_Update(&x, pad, pl);         \
        X##_Update(&x, h, k);            \
        X##_Update(&x, p, n);            \
        X##_Final(o, &x);                \
        memset(pad, 0x5c, 48);           \
        X##_Init(&x);                    \
        X##_Update(&x, d->mac, c->mlen); \
        X##_Update(&x, pad, pl);         \
        X##_Update(&x, o, c->mlen);      \
        X##_Final(o, &x);                \
    }
    if (c->mlen == 16) H3(0, CC_MD5) else H3(0, CC_SHA1)
}

static int send_rec(ssl *c, int type, const u8 *p, int n) /* n <= 16384 */
{
    static __thread u8 b[16384 + 64];
    int k = n;
    size_t mv = 0;
    b[0] = type;
    b[1] = 3;
    b[2] = c->ver & 255;
    memcpy(b + 5, p, n);
    if (c->enc_out) {
        record_mac(c, &c->out, type, p, n, b + 5 + n);
        k += c->mlen;
        if (c->ivl) {
            int pd = c->ivl - (k + 1) % c->ivl;
            if (pd == c->ivl) pd = 0;
            memset(b + 5 + k, pd, pd + 1);
            k += pd + 1;
        }
        CCCryptorUpdate(c->out.c, b + 5, k, b + 5, k, &mv);
    }
    b[3] = k >> 8;
    b[4] = k;
    return wrall(c->fd, b, k + 5);
}

static int alert(ssl *c, int lev, int d) {
    u8 a[2] = {lev, d};
    return send_rec(c, 21, a, 2);
}

static int recv_rec(ssl *c, int *len) /* the type, or 0; the contents are at rec + 5 */
{
    u8 *b = c->rec, m[20];
    int n, pd;
    size_t mv = 0;
    if (!rdall(c->fd, b, 5)) return 0;
    n = b[3] << 8 | b[4];
    if (b[1] != 3 || n > 16384 + 1024 || !rdall(c->fd, b + 5, n)) return 0;
    if (c->enc_in) {
        if (c->ivl && (n % c->ivl || !n)) return 0;
        CCCryptorUpdate(c->in.c, b + 5, n, b + 5, n, &mv);
        if (c->ivl) {
            pd = b[5 + n - 1];
            if (pd + 1 > n) return 0;
            n -= pd + 1;
        }
        n -= c->mlen;
        if (n < 0) return 0;
        record_mac(c, &c->in, b[0], b + 5, n, m);
        if (memcmp(m, b + 5 + n, c->mlen)) {
            L("a record that isn't right\n");
            return 0;
        }
    }
    *len = n;
    return b[0];
}

static void hash(ssl *c, const u8 *p, int n) {
    CC_MD5_Update(&c->m, p, n);
    CC_SHA1_Update(&c->s, p, n);
}

static int recv_hs(ssl *c, int *n) /* one handshake message at hs, with its 4 bytes; the type or 0 */
{
    int l, k;
    for (;;) {
        if (c->nhs >= 4 && c->nhs >= (l = 4 + (c->hs[1] << 16 | c->hs[2] << 8 | c->hs[3]))) {
            *n = l;
            return c->hs[0];
        }
        if (recv_rec(c, &l) != 22 || c->nhs + l > (int)sizeof c->hs) return 0;
        memcpy(c->hs + c->nhs, c->rec + 5, l);
        c->nhs += l;
        k = c->hs[1] << 16 | c->hs[2] << 8 | c->hs[3];
        if (k > (int)sizeof c->hs - 4) return 0;
    }
}

static void drop_hs(ssl *c, int n) {
    c->nhs -= n;
    memmove(c->hs, c->hs + n, c->nhs);
}

static void finished(ssl *c, int server, u8 *o) /* 12 bytes (TLS), 36 (SSL 3) */
{
    CC_MD5_CTX m = c->m;
    CC_SHA1_CTX s = c->s;
    u8 h[36], p[48];
    const char *who = server ? "SRVR" : "CLNT";
    if (c->ver == 0x301) {
        CC_MD5_Final(h, &m);
        CC_SHA1_Final(h + 16, &s);
        tls_prf(c->master, 48, server ? "server finished" : "client finished", h, 36, o, 12);
        return;
    }
    memset(p, 0x36, 48);
    CC_MD5_Update(&m, who, 4);
    CC_MD5_Update(&m, c->master, 48);
    CC_MD5_Update(&m, p, 48);
    CC_MD5_Final(h, &m);
    CC_SHA1_Update(&s, who, 4);
    CC_SHA1_Update(&s, c->master, 48);
    CC_SHA1_Update(&s, p, 40);
    CC_SHA1_Final(h + 16, &s);
    memset(p, 0x5c, 48);
    CC_MD5_Init(&m);
    CC_MD5_Update(&m, c->master, 48);
    CC_MD5_Update(&m, p, 48);
    CC_MD5_Update(&m, h, 16);
    CC_MD5_Final(o, &m);
    CC_SHA1_Init(&s);
    CC_SHA1_Update(&s, c->master, 48);
    CC_SHA1_Update(&s, p, 40);
    CC_SHA1_Update(&s, h + 16, 20);
    CC_SHA1_Final(o + 16, &s);
}

/* the program's first message, h[0..n), all of it: version, random and cipher suite. 0: not for us */
static int hello(ssl *c, const u8 *h, int n) {
    int i, j, nc, v, off, v2 = h[0] & 0x80;
    const u8 *cs;
    if (v2) { /* in SSL 2's form */
        int sl, cl;
        if (n < 11 || h[2] != 1) return 0;
        v = h[3] << 8 | h[4];
        nc = h[5] << 8 | h[6];
        sl = h[7] << 8 | h[8];
        cl = h[9] << 8 | h[10];
        if (11 + nc + sl + cl > n || cl < 16) return 0;
        cs = h + 11;
        if (cl > 32) cl = 32;
        memset(c->cr, 0, 32);
        memcpy(c->cr + 32 - cl, h + 11 + nc + sl, cl);
        if (sl == 32) memcpy(c->sid, h + 11 + nc, c->nsid = 32);
        c->ver = v >= 0x301 ? 0x301 : v == 0x300 ? 0x300 : 0;
        hash(c, h + 2, n - 2);
    } else {
        if (n < 5 + 4 + 35 + 2 || h[5] != 1) return 0;
        v = h[9] << 8 | h[10];
        memcpy(c->cr, h + 11, 32);
        off = 43 + 1 + h[43];
        if (off + 2 > n) return 0;
        if (h[43] == 32) memcpy(c->sid, h + 44, c->nsid = 32);
        nc = h[off] << 8 | h[off + 1];
        cs = h + off + 2;
        if (off + 2 + nc > n) return 0;
        c->ver = v >= 0x301 ? 0x301 : v == 0x300 ? 0x300 : 0;
        hash(c, h + 5, n - 5);
    }
    L("SSL %x%s, ciphers", v, v2 ? " (hello of SSL 2)" : "");
    for (i = 0; logn && i < nc; i += v2 ? 3 : 2)
        fprintf(stderr, v2 ? " %02x%02x%02x" : " %02x%02x", cs[i], cs[i + 1], cs[i + 2]);
    if (logn) fputc('\n', stderr);
    if (!c->ver) return 0;
    for (j = 0; j < (int)(sizeof suites / sizeof *suites); j++)
        for (i = 0; i + (v2 ? 3 : 2) <= nc; i += v2 ? 3 : 2)
            if ((!v2 || !cs[i]) && (cs[i + !!v2] << 8 | cs[i + 1 + !!v2]) == suites[j].id) {
                c->suite = suites[j].id;
                c->alg = suites[j].alg;
                c->keyl = suites[j].keyl;
                c->ivl = suites[j].ivl;
                c->mlen = suites[j].mac;
                return 1;
            }
    return 0;
}

/* sessions: a program goes on with one without seeing the certificate again, so that it asks about it once for a
 * server, not for every connection */
static struct {
    u8 id[32], master[48];
    int ver, suite;
    char host[128];
} sess[256];

static int nsess;
static pthread_mutex_t g_sessions_lock = PTHREAD_MUTEX_INITIALIZER;

static int known(ssl *c, const char *host) {
    int i, ok = 0;
    pthread_mutex_lock(&g_sessions_lock);
    for (i = 0; i < 256 && c->nsid && !ok; i++)
        if (sess[i].ver == c->ver && sess[i].suite == c->suite && !memcmp(sess[i].id, c->sid, 32) &&
            !strcmp(sess[i].host, host)) {
            memcpy(c->master, sess[i].master, 48);
            ok = 1;
        }
    pthread_mutex_unlock(&g_sessions_lock);
    return ok;
}

static void remember(ssl *c, const char *host) {
    int i;
    pthread_mutex_lock(&g_sessions_lock);
    i = nsess++ & 255;
    memcpy(sess[i].id, c->sid, 32);
    memcpy(sess[i].master, c->master, 48);
    sess[i].ver = c->ver;
    sess[i].suite = c->suite;
    strlcpy(sess[i].host, host, sizeof sess[i].host);
    pthread_mutex_unlock(&g_sessions_lock);
}

static int ciphers(ssl *c) /* from the master secret */
{
    u8 kb[160], seed[64];
    int o = 2 * c->mlen, t = 2 * (c->mlen + c->keyl + c->ivl);
    memcpy(seed, c->sr, 32);
    memcpy(seed + 32, c->cr, 32);
    if (c->ver == 0x301)
        tls_prf(c->master, 48, "key expansion", seed, 64, kb, t);
    else
        kdf3(c->master, 48, c->sr, c->cr, kb, t);
    memcpy(c->in.mac, kb, c->mlen);
    memcpy(c->out.mac, kb + c->mlen, c->mlen);
    CCCryptorCreate(kCCDecrypt, c->alg, 0, kb + o, c->keyl, kb + o + 2 * c->keyl, &c->in.c);
    CCCryptorCreate(kCCEncrypt, c->alg, 0, kb + o + c->keyl, c->keyl, kb + o + 2 * c->keyl + c->ivl, &c->out.c);
    return c->in.c && c->out.c;
}

static int his_end(ssl *c, const char *host) /* the program's change of ciphers and last message */
{
    u8 want[36];
    int n, fl = c->ver == 0x301 ? 12 : 36;
    if (recv_rec(c, &n) != 20) return 0;
    c->enc_in = 1;
    finished(c, 0, want);
    if (recv_hs(c, &n) != 20 || n != fl + 4 || memcmp(want, c->hs + 4, fl)) {
        L("%s: its last message isn't right\n", host);
        return 0;
    }
    hash(c, c->hs, n);
    drop_hs(c, n);
    return 1;
}

static int my_end(ssl *c) {
    u8 b[40] = {20, 0, 0, c->ver == 0x301 ? 12 : 36};
    if (!send_rec(c, 20, (const u8 *)"\1", 1)) return 0;
    c->enc_out = 1;
    finished(c, 1, b + 4);
    hash(c, b, b[3] + 4);
    return send_rec(c, 22, b, b[3] + 4);
}

/* The server's side of the old handshake (SSL 3 or TLS 1.0) with Mac OS 9's program, which believes it is talking
   to host. 1: both sides have their keys. */
static int serve_hs(ssl *c, const char *host) {
    der leaf;
    u8 b[9000], pre[48], seed[64];
    int n, t, off, again = known(c, host);
    CFDataRef in, dec;
    if (!make_keys() || !make_certificate(host, 0, &leaf)) return 0;
    arc4random_buf(c->sr, 32);
    if (!again) arc4random_buf(c->sid, 32);
    n = 0;
    b[n++] = 2;
    b[n++] = 0;
    b[n++] = 0;
    b[n++] = 70;
    b[n++] = 3;
    b[n++] = c->ver & 255;
    memcpy(b + n, c->sr, 32);
    n += 32;
    b[n++] = 32;
    memcpy(b + n, c->sid, 32);
    n += 32;
    b[n++] = 0;
    b[n++] = c->suite;
    b[n++] = 0;
    if (again) {
        L("%s: the same session\n", host);
        hash(c, b, n);
        return send_rec(c, 22, b, n) && ciphers(c) && my_end(c) && his_end(c, host);
    }
    t = leaf.n + cacert.n + 6;
    b[n++] = 11;
    b[n++] = 0;
    b[n++] = (t + 3) >> 8;
    b[n++] = t + 3;
    b[n++] = 0;
    b[n++] = t >> 8;
    b[n++] = t;
    b[n++] = 0;
    b[n++] = leaf.n >> 8;
    b[n++] = leaf.n;
    memcpy(b + n, leaf.b, leaf.n);
    n += leaf.n;
    b[n++] = 0;
    b[n++] = cacert.n >> 8;
    b[n++] = cacert.n;
    memcpy(b + n, cacert.b, cacert.n);
    n += cacert.n;
    b[n++] = 14;
    b[n++] = 0;
    b[n++] = 0;
    b[n++] = 0;
    hash(c, b, n);
    if (!send_rec(c, 22, b, n)) return 0;
    if (recv_hs(c, &n) != 16) {
        L("%s: the program didn't go on\n", host);
        return 0;
    }
    off = c->ver == 0x301 ? 6 : 4;
    arc4random_buf(pre, 48);
    if (n < off + 128) return 0;
    in = CFDataCreate(0, c->hs + off, n - off);
    dec = SecKeyCreateDecryptedData(key, kSecKeyAlgorithmRSAEncryptionPKCS1, in, 0);
    if (dec && CFDataGetLength(dec) == 48) memcpy(pre, CFDataGetBytePtr(dec), 48);
    CFRelease(in);
    if (dec) CFRelease(dec);
    hash(c, c->hs, n);
    drop_hs(c, n);
    if (c->ver == 0x301) {
        memcpy(seed, c->cr, 32);
        memcpy(seed + 32, c->sr, 32);
        tls_prf(pre, 48, "master secret", seed, 64, c->master, 48);
    } else
        kdf3(pre, 48, c->cr, c->sr, c->master, 48);
    if (!ciphers(c) || !his_end(c, host) || !my_end(c)) return 0;
    remember(c, host);
    return 1;
}

/* ---- the half to the server, and between them ---- */
static OSStatus server_read(SSLConnectionRef x, void *d, size_t *len) {
    size_t want = *len, got = 0;
    int fd = (int)(intptr_t)x;
    while (got < want) {
        ssize_t k = read(fd, (u8 *)d + got, want - got);
        if (k > 0) {
            got += k;
            continue;
        }
        *len = got;
        if (!k) return errSSLClosedNoNotify;
        if (errno == EINTR) continue;
        return errno == EAGAIN ? errSSLWouldBlock : errSSLClosedAbort;
    }
    *len = got;
    return 0;
}

static OSStatus server_write(SSLConnectionRef x, const void *d, size_t *len) {
    size_t want = *len, got = 0;
    int fd = (int)(intptr_t)x;
    while (got < want) {
        ssize_t k = write(fd, (const u8 *)d + got, want - got);
        if (k > 0) {
            got += k;
            continue;
        }
        *len = got;
        if (errno == EINTR) continue;
        return errno == EAGAIN ? errSSLWouldBlock : errSSLClosedAbort;
    }
    *len = got;
    return 0;
}

static int dial(u32 a, u16 port) {
    struct sockaddr_in s;
    struct pollfd f;
    int on = 1, e = 0, fd = socket(AF_INET, SOCK_STREAM, 0);
    socklen_t l = sizeof e;
    if (fd < 0) return -1;
    memset(&s, 0, sizeof s);
    s.sin_len = sizeof s;
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(a);
    s.sin_port = htons(port);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    f.fd = fd;
    f.events = POLLOUT;
    if ((connect(fd, (struct sockaddr *)&s, sizeof s) && errno != EINPROGRESS) || poll(&f, 1, 30000) <= 0 ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) || e) {
        close(fd);
        return -1;
    }
    return fd;
}

static SSLContextRef secure(int fd, const char *host) {
    SSLContextRef h = SSLCreateContext(0, kSSLClientSide, kSSLStreamType);
    OSStatus e;
    struct pollfd f = {fd, POLLIN, 0};
    if (!h) return 0;
    SSLSetIOFuncs(h, server_read, server_write);
    SSLSetConnection(h, (SSLConnectionRef)(intptr_t)fd);
    SSLSetPeerDomainName(h, host, strlen(host));
    while ((e = SSLHandshake(h)) == errSSLWouldBlock)
        if (poll(&f, 1, 30000) <= 0) {
            e = -1;
            break;
        }
    if (e) {
        L("%s: %d\n", host, (int)e);
        CFRelease(h);
        return 0;
    }
    return h;
}

static void plain(int g, int s) /* as it is, in both directions */
{
    int k, open[2] = {1, 1}, fd[2] = {g, s};
    static __thread u8 b[16384];
    while (open[0] || open[1]) {
        struct pollfd f[2] = {{open[0] ? g : -1, POLLIN, 0}, {open[1] ? s : -1, POLLIN, 0}};
        if (poll(f, 2, 3600000) <= 0) return;
        for (k = 0; k < 2; k++)
            if (f[k].revents) {
                ssize_t n = read(fd[k], b, sizeof b);
                if (n > 0) {
                    if (!wrall(fd[!k], b, (int)n)) return;
                } else if (!n) {
                    open[k] = 0;
                    shutdown(fd[!k], SHUT_WR);
                } else if (errno != EAGAIN && errno != EINTR)
                    return;
            }
    }
}

static void relay(ssl *c, SSLContextRef h, int s) {
    /* ponytail: one thread, so a program that sends while it doesn't read can hold both up; two threads if a protocol
     * ever needs it */
    static __thread u8 b[16384];
    int n, t;
    size_t k, buf;
    OSStatus e;
    for (;;) {
        struct pollfd f[2] = {{c->fd, POLLIN, 0}, {s, POLLIN, 0}};
        buf = 0;
        SSLGetBufferedReadSize(h, &buf);
        if (!buf && poll(f, 2, 3600000) <= 0) return;
        if (f[0].revents) {
            /* a warning */
            t = recv_rec(c, &n);
            if (t == 21 && n == 2 && c->rec[5] == 1 && c->rec[6]) continue;
            if (t != 23) return;
            for (u8 *p = c->rec + 5; n > 0;) {
                k = 0;
                e = SSLWrite(h, p, n, &k);
                p += k;
                n -= (int)k;
                if (e == errSSLWouldBlock) {
                    struct pollfd w = {s, POLLOUT, 0};
                    if (poll(&w, 1, 180000) <= 0) return;
                } else if (e)
                    return;
            }
            /* what it still holds */
            while ((e = SSLWrite(h, b, 0, &k)) == errSSLWouldBlock) {
                struct pollfd w = {s, POLLOUT, 0};
                if (poll(&w, 1, 180000) <= 0) return;
            }
        }
        if (buf || f[1].revents) {
            k = 0;
            e = SSLRead(h, b, sizeof b, &k);
            if (k && !send_rec(c, 23, b, (int)k)) return;
            if (e && e != errSSLWouldBlock) {
                alert(c, 1, 0);
                return;
            }
        }
    }
}

#define CERTPAGE 0xa9fe0002u /* 169.254.0.2 */

static void serve_certificate(int fd) {
    char h[256];
    u8 b[2048];
    int n = 0;
    ssize_t k = 0;
    struct pollfd f = {fd, POLLIN, 0};
    while (n < (int)sizeof b - 1 && poll(&f, 1, 10000) > 0 && (k = read(fd, b + n, sizeof b - 1 - n)) > 0) {
        n += (int)k;
        b[n] = 0;
        if (strstr((char *)b, "\r\n\r\n")) break;
    }
    if (k <= 0 || !make_keys()) return;
    n = snprintf(h, sizeof h,
        "HTTP/1.0 200 OK\r\nContent-Type: application/x-x509-ca-cert\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
        cacert.n);
    if (wrall(fd, (u8 *)h, n)) wrall(fd, cacert.b, cacert.n);
}

struct job {
    int fd;
    u32 a;
    u16 port;
};

/* The thread of one connection: reads the first record; if it is an old browser's hello, answers it here and speaks
   today's TLS with the real server, passing the data on; anything else goes through unchanged. */
static void *connection_thread(void *x) {
    struct job j = *(struct job *)x;
    u8 h[4096];
    int n = 0, want = 5, s = -1;
    char host[128];
    ssl *c = calloc(1, sizeof *c);
    SSLContextRef t = 0;
    free(x);
    if (!c) {
        close(j.fd);
        return 0;
    }
    if (j.a == CERTPAGE) {
        serve_certificate(j.fd);
        goto out;
    }
    c->fd = j.fd;
    CC_MD5_Init(&c->m);
    CC_SHA1_Init(&c->s);
    if (rdall(j.fd, h, 5)) {
        n = 5;
        want = h[0] & 0x80 && h[2] == 1  ? 2 + ((h[0] & 0x7f) << 8 | h[1])
               : h[0] == 22 && h[1] == 3 ? 5 + (h[3] << 8 | h[4])
                                         : 0;
        if (want > 5 && want <= (int)sizeof h) {
            if (!rdall(j.fd, h + 5, want - 5)) goto out;
            n = want;
            if (!name_of(j.a, host))
                L("no name for %x\n", j.a);
            else if (hello(c, h, n) && (s = dial(j.a, j.port)) >= 0 && !(t = secure(s, host))) {
                close(s);
                s = -1;
            }
        }
        if (t) {
            int ok = serve_hs(c, host);
            L("%s:%d, %s, cipher %x: %s\n", host, j.port, c->ver == 0x301 ? "TLS 1.0" : "SSL 3", c->suite,
                ok ? "ready" : "failed");
            if (ok) relay(c, t, s);
            SSLClose(t);
            CFRelease(t);
        } else if ((s = dial(j.a, j.port)) >= 0) {
            L("as it is\n");
            if (wrall(s, h, n)) plain(j.fd, s);
        }
    }
out:
    if (s >= 0) close(s);
    close(j.fd);
    if (c->in.c) CCCryptorRelease(c->in.c);
    if (c->out.c) CCCryptorRelease(c->out.c);
    free(c);
    return 0;
}

/* a connection to one of these ports: the socket for bbnet.c, or -1 (it connects itself) */
int bb_tls_open(u32 a, int port, int lg) {
    static const u16 ports[] = {443, 465, 563, 636, 993, 995, 8443};
    int i, p[2], on = 1, z = 128 * 1024;
    struct job *j;
    pthread_t t;
    pthread_attr_t at;
    if (getenv("PPCX_NO_TLS")) return -1;
    for (i = 0; i < 7 && ports[i] != port; i++);
    if (a == CERTPAGE && port == 80) i = 0;
    logn = lg;
    if (i == 7 || socketpair(AF_UNIX, SOCK_STREAM, 0, p)) return -1;
    for (i = 0; i < 2; i++) {
        fcntl(p[i], F_SETFL, O_NONBLOCK);
        fcntl(p[i], F_SETFD, FD_CLOEXEC);
        setsockopt(p[i], SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
        setsockopt(p[i], SOL_SOCKET, SO_SNDBUF, &z, sizeof z);
    }
    j = malloc(sizeof *j);
    j->fd = p[1];
    j->a = a;
    j->port = port;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, connection_thread, j)) {
        free(j);
        close(p[0]);
        close(p[1]);
        return -1;
    }
    return p[0];
}
