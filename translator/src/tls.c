/* tls.c - SecureTransport (SSL*) for PowerPC programs through this Mac's.

   10.6's SecureTransport speaks SSL 3 and TLS 1.0 with that period's ciphers: today's servers refuse it, so
   every https request a PowerPC program made failed ("The network connection was lost" from apple.com and
   google.com, 400 from example.com) - Internet Explorer, update checks, iWeb publishing, CFNetwork in any app.
   The guest's SSL* calls are answered here by this Mac's SecureTransport (TLS 1.2 / 1.3): a guest context is a
   handle (0x53540000 | slot) for a native SSLContextRef. The bytes still go through the guest's own I/O
   functions (SSLSetIOFuncs: CFNetwork's socket stream), called back from the native handshake, read and write
   on the same thread, so the guest's sockets, proxies and streams are unchanged.

   Certificates: this Mac's SecureTransport checks the server's chain against today's roots and the host name
   (10.6's roots have expired or are missing). 10.6's CFNetwork turns that check off and stops the handshake
   after the server's certificate to judge it itself; neither is passed on (svc_tls_SETVERIFY): the handshake
   completes or fails with this Mac's verdict (NSURLErrorServerCertificateUntrusted, -1202, for expired,
   self-signed or wrong-host certificates). A guest that explicitly allows any root or expired certificates
   still gets that. Peer certificates are handed back as guest SecCertificateRefs made from their DER data.
   Client certificates (SSLSetCertificate) are not passed on. Apps with their own TLS code (Internet Explorer
   5.2) are not helped. tests/tls_https.sh checks it.

   PPCX_NO_TLS=1: the guest's own SecureTransport, as before. PPCX_TLSLOG=1 logs each call. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <Security/Security.h>
#include <Security/SecureTransport.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#ifndef errSSLBadParam
#define errSSLBadParam (-50)      /* (10.6: paramErr) */
#endif

#define NT 256
#define HBASE 0x53540000u
typedef struct { SSLContextRef h; u32 gread, gwrite, gconn; int used, verify_off; } tctx_t;
static tctx_t g_t[NT];
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static __thread cpu_t *t_cpu;

int svc_tls_on(void) { static int v = -1; if (v < 0) v = getenv("PPCX_NO_TLS") ? 0 : 1; return v; }
static int tlog(void) { static int v = -1; if (v < 0) v = getenv("PPCX_TLSLOG") ? 1 : 0; return v; }
#define TL(...) do { if (tlog()) fprintf(stderr, "[tls] " __VA_ARGS__); } while (0)

static tctx_t *tget(u32 g) {
    u32 i = g - HBASE;
    if ((g & 0xffff0000u) != HBASE || i >= NT || !g_t[i].used) return NULL;
    return &g_t[i];
}
static u32 gsym(const char *lib, const char *sym, u32 *cache) { if (!*cache) *cache = guest_sym(lib, sym); return *cache; }
static u32 gmalloc(cpu_t *c, u32 n) { static u32 f; u32 a[1] = { n ? n : 1 }; return gsym("libSystem.B.dylib", "_malloc", &f) ? guest_call(c, f, 1, a) : 0; }
static void gfree(cpu_t *c, u32 p) { static u32 f; u32 a[1] = { p }; if (p && gsym("libSystem.B.dylib", "_free", &f)) guest_call(c, f, 1, a); }

/* the native handshake / read / write asks for bytes: the guest's I/O function moves them */
static OSStatus tio(SSLConnectionRef conn, void *data, size_t *len, int wr) {
    tctx_t *t = &g_t[(int)(intptr_t)conn]; cpu_t *c = t_cpu;
    u32 m, gb, gl, a[3], fn = wr ? t->gwrite : t->gread, n = (u32)*len, heap = 0; OSStatus r;
    if (!c || !fn) { *len = 0; return errSSLInternal; }
    m = guest_scratch_mark();
    gl = guest_scratch(4);
    gb = n <= 0x20000 ? guest_scratch(n ? n : 1) : 0;
    if (!gb) { gb = heap = gmalloc(c, n); }
    if (!gb || !gl) { guest_scratch_release(m); *len = 0; return errSSLInternal; }
    if (wr && n) memcpy(GPTR(gb), data, n);
    st32(gl, n);
    a[0] = t->gconn; a[1] = gb; a[2] = gl;
    r = (OSStatus)guest_call(c, fn, 3, a);
    {   u32 got = ld32(gl); if (got > n) got = n;
        if (!wr && got) memcpy(data, GPTR(gb), got);
        *len = got; }
    if (heap) gfree(c, heap);
    guest_scratch_release(m);
    return r;
}
static OSStatus tread(SSLConnectionRef conn, void *data, size_t *len) { return tio(conn, data, len, 0); }
static OSStatus twrite(SSLConnectionRef conn, const void *data, size_t *len) { return tio(conn, (void *)data, len, 1); }

#define A(i) (c->gpr[3 + (i)])
#define CTX(t) tctx_t *t = tget(A(0)); if (!t) { TL("%s: bad context %08x\n", __func__, A(0)); hook_skip((u32)errSSLBadParam); return; }

void svc_tls_NEW(cpu_t *c) {                          /* SSLNewContext(Boolean isServer, SSLContextRef *ctx) */
    int i, slot = -1; SSLContextRef h;
    h = SSLCreateContext(NULL, (A(0) & 0xff) ? kSSLServerSide : kSSLClientSide, kSSLStreamType);
    if (!h) { hook_skip((u32)errSSLInternal); return; }
    pthread_mutex_lock(&g_tmu);
    for (i = 0; i < NT; i++) if (!g_t[i].used) { slot = i; break; }
    if (slot >= 0) { memset(&g_t[slot], 0, sizeof g_t[slot]); g_t[slot].used = 1; g_t[slot].h = h; }
    pthread_mutex_unlock(&g_tmu);
    if (slot < 0) { CFRelease(h); hook_skip((u32)errSSLInternal); return; }
    SSLSetIOFuncs(h, tread, twrite);
    SSLSetConnection(h, (SSLConnectionRef)(intptr_t)slot);
    if (A(1)) st32(A(1), HBASE | (u32)slot);
    TL("SSLNewContext(server %u) -> %08x\n", A(0) & 0xff, HBASE | (u32)slot);
    hook_skip(0);
}
void svc_tls_DISPOSE(cpu_t *c) { CTX(t); TL("SSLDisposeContext %08x\n", A(0)); pthread_mutex_lock(&g_tmu); CFRelease(t->h); t->used = 0; t->h = NULL; pthread_mutex_unlock(&g_tmu); hook_skip(0); }
void svc_tls_SETIO(cpu_t *c) { CTX(t); t->gread = A(1); t->gwrite = A(2); hook_skip(0); }
void svc_tls_SETCONN(cpu_t *c) { CTX(t); t->gconn = A(1); hook_skip(0); }
void svc_tls_GETCONN(cpu_t *c) { CTX(t); if (A(1)) st32(A(1), t->gconn); hook_skip(0); }
void svc_tls_SETPEERNAME(cpu_t *c) {                 /* (ctx, const char *name, size_t len) */
    CTX(t); OSStatus e = SSLSetPeerDomainName(t->h, A(1) ? (const char *)GPTR(A(1)) : NULL, A(2));
    TL("SSLSetPeerDomainName %.*s -> %d\n", (int)A(2), A(1) ? (const char *)GPTR(A(1)) : "", (int)e); hook_skip((u32)e);
}
void svc_tls_GETPEERNAMELEN(cpu_t *c) { CTX(t); size_t n = 0; OSStatus e = SSLGetPeerDomainNameLength(t->h, &n); if (A(1)) st32(A(1), (u32)n); hook_skip((u32)e); }
void svc_tls_GETPEERNAME(cpu_t *c) {                 /* (ctx, char *buf, size_t *len) */
    CTX(t); char b[1024]; size_t n = sizeof b; OSStatus e = SSLGetPeerDomainName(t->h, b, &n);
    if (!e && A(1) && A(2)) { u32 cap = ld32(A(2)); if (n > cap) n = cap; memcpy(GPTR(A(1)), b, n); st32(A(2), (u32)n); }
    hook_skip((u32)e);
}
void svc_tls_HANDSHAKE(cpu_t *c) {
    CTX(t); OSStatus e; cpu_t *was = t_cpu; t_cpu = c;
    e = SSLHandshake(t->h);
    t_cpu = was;
    if (tlog()) { SSLProtocol p = kSSLProtocolUnknown; SSLGetNegotiatedProtocolVersion(t->h, &p); TL("SSLHandshake %08x -> %d (protocol %d)\n", A(0), (int)e, (int)p); }
    hook_skip((u32)e);
}
void svc_tls_READ(cpu_t *c) {                         /* (ctx, void *data, size_t len, size_t *processed) */
    CTX(t); size_t p = 0; OSStatus e; cpu_t *was = t_cpu; t_cpu = c;
    e = SSLRead(t->h, A(1) ? GPTR(A(1)) : NULL, A(2), &p);
    t_cpu = was;
    if (A(3)) st32(A(3), (u32)p);
    TL("SSLRead %08x %u -> %d, %zu\n", A(0), A(2), (int)e, p);
    hook_skip((u32)e);
}
void svc_tls_WRITE(cpu_t *c) {
    CTX(t); size_t p = 0; OSStatus e; cpu_t *was = t_cpu; t_cpu = c;
    e = SSLWrite(t->h, A(1) ? GPTR(A(1)) : NULL, A(2), &p);
    t_cpu = was;
    if (A(3)) st32(A(3), (u32)p);
    TL("SSLWrite %08x %u -> %d, %zu\n", A(0), A(2), (int)e, p);
    hook_skip((u32)e);
}
void svc_tls_CLOSE(cpu_t *c) { CTX(t); OSStatus e; cpu_t *was = t_cpu; t_cpu = c; e = SSLClose(t->h); t_cpu = was; TL("SSLClose %08x -> %d\n", A(0), (int)e); hook_skip((u32)e); }
void svc_tls_STATE(cpu_t *c) { CTX(t); SSLSessionState s = kSSLIdle; OSStatus e = SSLGetSessionState(t->h, &s); if (A(1)) st32(A(1), (u32)s); hook_skip((u32)e); }
void svc_tls_BUFFERED(cpu_t *c) { CTX(t); size_t n = 0; OSStatus e = SSLGetBufferedReadSize(t->h, &n); if (A(1)) st32(A(1), (u32)n); hook_skip((u32)e); }
/* protocol versions: this Mac's defaults (TLS 1.2 - 1.3) stand; 10.6's enable/disable list is answered as asked
   and the negotiated version reported as TLS 1.0 or later in 10.6's numbering (kTLSProtocol1 4, 1.1 7, 1.2 8) */
void svc_tls_SETPROTO(cpu_t *c) { CTX(t); (void)t; TL("SSLSetProtocolVersionEnabled %u %u (kept: this Mac's)\n", A(1), A(2) & 0xff); hook_skip(0); }
void svc_tls_GETPROTOEN(cpu_t *c) { CTX(t); (void)t; if (A(2)) st8(A(2), 1); hook_skip(0); }
static u32 proto10_6(SSLProtocol p) { return p == kTLSProtocol11 ? 7 : (p == kTLSProtocol12 || (int)p > 8) ? 8 : (u32)p; }
void svc_tls_GETNEGPROTO(cpu_t *c) { CTX(t); SSLProtocol p = kSSLProtocolUnknown; OSStatus e = SSLGetNegotiatedProtocolVersion(t->h, &p); if (A(1)) st32(A(1), proto10_6(p)); hook_skip((u32)e); }
void svc_tls_GETPROTO(cpu_t *c) { CTX(t); SSLProtocol p = kSSLProtocolUnknown; SSLGetNegotiatedProtocolVersion(t->h, &p); if (A(1)) st32(A(1), p ? proto10_6(p) : 4); hook_skip(0); }
/* certificate checking: the guest's choices passed on (verification is on unless it turns it off) */
/* 10.6's CFNetwork turns SecureTransport's own check off, asks to stop after the server's certificate
   (kSSLSessionOptionBreakOnServerAuth) and judges it itself with 10.6's roots and SecTrust - which today's
   chains no longer pass. Here this Mac's SecureTransport keeps checking (chain to today's roots, the host
   name set by SSLSetPeerDomainName) and the stop is not passed on: the handshake completes, or fails with this
   Mac's verdict (errSSLXCertChainInvalid ...). A guest that explicitly allows any root or expired certificates
   still gets that. PPCX_TLS_GUESTVERIFY=1: the guest's choices as they are. */
static int guestverify(void) { static int v = -1; if (v < 0) v = getenv("PPCX_TLS_GUESTVERIFY") ? 1 : 0; return v; }
void svc_tls_SETVERIFY(cpu_t *c) {
    CTX(t); OSStatus e; t->verify_off = !(A(1) & 0xff);
    e = guestverify() ? SSLSetEnableCertVerify(t->h, (A(1) & 0xff) != 0) : 0;
    TL("SSLSetEnableCertVerify %u -> %d%s\n", A(1) & 0xff, (int)e, guestverify() ? "" : " (this Mac checks)"); hook_skip((u32)e);
}
void svc_tls_ANYROOT(cpu_t *c) { CTX(t); OSStatus e = SSLSetAllowsAnyRoot(t->h, (A(1) & 0xff) != 0); TL("SSLSetAllowsAnyRoot %u\n", A(1) & 0xff); hook_skip((u32)e); }
void svc_tls_EXPCERTS(cpu_t *c) { CTX(t); OSStatus e = SSLSetAllowsExpiredCerts(t->h, (A(1) & 0xff) != 0); hook_skip((u32)e); }
void svc_tls_EXPROOTS(cpu_t *c) { CTX(t); OSStatus e = SSLSetAllowsExpiredRoots(t->h, (A(1) & 0xff) != 0); hook_skip((u32)e); }
void svc_tls_OK(cpu_t *c) { (void)c; hook_skip(0); }   /* anonymous ciphers, trusted leaf certificates */
void svc_tls_SETCERT(cpu_t *c) {                       /* SSLSetCertificate(ctx, CFArrayRef certRefs) */
    CTX(t); u32 garr = A(1); OSStatus e = 0;
    static u32 fcnt, fget, fcertdata;
    if (!garr) { e = SSLSetCertificate(t->h, NULL); hook_skip((u32)e); return; }
    if (gsym("CoreFoundation", "_CFArrayGetCount", &fcnt) && gsym("CoreFoundation", "_CFArrayGetValueAtIndex", &fget)) {
        extern CFTypeRef svc_px_unwrap(u32);
        u32 a[2] = { garr, 0 }, i, n = guest_call(c, fcnt, 1, a);
        CFMutableArrayRef na = CFArrayCreateMutable(NULL, (CFIndex)n, &kCFTypeArrayCallBacks);
        if (na) {
            gsym("Security", "_SecCertificateGetData", &fcertdata);
            for (i = 0; i < n && i < 64; i++) {
                u32 gv; CFTypeRef nv;
                a[0] = garr; a[1] = i; gv = guest_call(c, fget, 2, a);
                if (!gv) continue;
                nv = svc_px_unwrap(gv);
                if (nv) { CFArrayAppendValue(na, nv); continue; }
                if (fcertdata) {
                    u32 m = guest_scratch_mark(), cssm = guest_scratch(8);
                    a[0] = gv; a[1] = cssm;
                    if (cssm && !guest_call(c, fcertdata, 2, a)) {
                        u32 dlen = ld32(cssm), dptr = ld32(cssm + 4);
                        if (dlen > 0 && dlen <= 65536 && dptr && mem_mapped(dptr, dlen)) {
                            CFDataRef d = CFDataCreate(NULL, GPTR(dptr), (CFIndex)dlen);
                            if (d) {
                                SecCertificateRef sc = SecCertificateCreateWithData(NULL, d);
                                if (sc) { CFArrayAppendValue(na, sc); CFRelease(sc); }
                                CFRelease(d);
                            }
                        }
                    }
                    guest_scratch_release(m);
                }
            }
            if (CFArrayGetCount(na) > 0) e = SSLSetCertificate(t->h, na);
            CFRelease(na);
        }
    }
    TL("SSLSetCertificate %08x -> %d\n", garr, (int)e);
    hook_skip((u32)e);
}
void svc_tls_OPTION(cpu_t *c) {                        /* (ctx, SSLSessionOption, Boolean) */
    CTX(t); OSStatus e = (A(1) == 0 && !guestverify()) ? 0 : SSLSetSessionOption(t->h, (SSLSessionOption)A(1), (A(2) & 0xff) != 0);   /* (0: BreakOnServerAuth, above) */
    TL("SSLSetSessionOption %u %u -> %d\n", A(1), A(2) & 0xff, (int)e); hook_skip(0);   /* (an option 10.6 knew and today's not: no error) */
}
void svc_tls_SETPEERID(cpu_t *c) { CTX(t); OSStatus e = SSLSetPeerID(t->h, A(1) ? GPTR(A(1)) : NULL, A(2)); hook_skip((u32)e); }
void svc_tls_GETPEERID(cpu_t *c) { CTX(t); (void)t; if (A(1)) st32(A(1), 0); if (A(2)) st32(A(2), 0); hook_skip(0); }
void svc_tls_NULLOUT(cpu_t *c) { CTX(t); (void)t; if (A(1)) st32(A(1), 0); hook_skip(0); }   /* GetCertificate, CopyDistinguishedNames: none */
void svc_tls_CLIENTAUTH(cpu_t *c) { CTX(t); (void)t; if (A(1)) st32(A(1), 0); hook_skip(0); }  /* GetClientSideAuthenticate / ClientCertificateState: none */

/* the server's certificates, as guest SecCertificateRefs in a guest CFArray */
static u32 gcerts(cpu_t *c, tctx_t *t) {
    static u32 fcd, fcc, fac, fapp, frel;
    SecTrustRef tr = NULL; CFIndex i, n; u32 arr;
    if (SSLCopyPeerTrust(t->h, &tr) || !tr) return 0;
    if (!gsym("CoreFoundation", "_CFDataCreate", &fcd) || !gsym("Security", "_SecCertificateCreateWithData", &fcc) ||
        !gsym("CoreFoundation", "_CFArrayCreateMutable", &fac) || !gsym("CoreFoundation", "_CFArrayAppendValue", &fapp) ||
        !gsym("CoreFoundation", "_CFRelease", &frel)) { CFRelease(tr); return 0; }
    {   u32 cb = guest_sym("CoreFoundation", "_kCFTypeArrayCallBacks"), a[3] = { 0, 0, cb };
        arr = guest_call(c, fac, 3, a); }
    n = SecTrustGetCertificateCount(tr);
    for (i = 0; arr && i < n; i++) {
        SecCertificateRef cert = SecTrustGetCertificateAtIndex(tr, i); CFDataRef d = cert ? SecCertificateCopyData(cert) : NULL;
        if (d) {
            u32 m = guest_scratch_mark(), len = (u32)CFDataGetLength(d), gb = guest_scratch(len ? len : 1), gd, gc, a[3];
            if (gb) {
                memcpy(GPTR(gb), CFDataGetBytePtr(d), len);
                a[0] = 0; a[1] = gb; a[2] = len; gd = guest_call(c, fcd, 3, a);
                if (gd) {
                    a[0] = 0; a[1] = gd; gc = guest_call(c, fcc, 2, a);
                    if (gc) { a[0] = arr; a[1] = gc; guest_call(c, fapp, 2, a); a[0] = gc; guest_call(c, frel, 1, a); }
                    a[0] = gd; guest_call(c, frel, 1, a);
                }
            }
            guest_scratch_release(m);
            CFRelease(d);
        }
    }
    CFRelease(tr);
    return arr;
}
void svc_tls_PEERCERTS(cpu_t *c) { CTX(t); u32 arr = gcerts(c, t); if (A(1)) st32(A(1), arr); TL("SSLCopyPeerCertificates %08x -> %08x\n", A(0), arr); hook_skip(arr ? 0 : (u32)errSSLBadParam); }
/* SSLCopyPeerTrust: a guest SecTrust over the peer's certificates with the SSL policy. This Mac has already
   checked them (unless the guest turned that off); 10.6's own evaluation of it, with 10.6's roots, may not
   agree - a guest that evaluates it itself gets 10.6's answer. */
void svc_tls_COPYTRUST(cpu_t *c) {
    static u32 fpol, ftr, frel;
    CTX(t); u32 certs = gcerts(c, t), tr = 0;
    if (certs && gsym("Security", "_SecPolicyCreateSSL", &fpol) && gsym("Security", "_SecTrustCreateWithCertificates", &ftr) && gsym("CoreFoundation", "_CFRelease", &frel)) {
        u32 m = guest_scratch_mark(), out = guest_scratch(4), a[3], pol;
        a[0] = 1; a[1] = 0; pol = guest_call(c, fpol, 2, a);
        a[0] = certs; a[1] = pol; a[2] = out;
        if (!guest_call(c, ftr, 3, a)) tr = ld32(out);
        if (pol) { a[0] = pol; guest_call(c, frel, 1, a); }
        guest_scratch_release(m);
    }
    if (certs) { u32 a[1] = { certs }; guest_call(c, frel ? frel : (frel = guest_sym("CoreFoundation", "_CFRelease")), 1, a); }
    if (A(1)) st32(A(1), tr);
    TL("SSLCopyPeerTrust %08x -> %08x\n", A(0), tr);
    hook_skip(tr ? 0 : (u32)errSSLBadParam);
}

/* the rest of 10.6's SSL* functions, so a guest never hands its own code one of our handles */
void svc_tls_ZERO1(cpu_t *c) { CTX(t); (void)t; if (A(1)) st32(A(1), 0); hook_skip(0); }            /* (ctx, T *out): none */
void svc_tls_ZERO123(cpu_t *c) { CTX(t); (void)t; if (A(1)) st32(A(1), 0); if (A(2)) st32(A(2), 0); if (A(3)) st32(A(3), 0); hook_skip(0); }
void svc_tls_BOOL1(cpu_t *c) { CTX(t); (void)t; if (A(1)) st8(A(1), 0); hook_skip(0); }            /* (ctx, Boolean *out): false */
void svc_tls_BOOL2(cpu_t *c) { CTX(t); (void)t; if (A(2)) st8(A(2), 0); hook_skip(0); }            /* (ctx, option, Boolean *out) */
void svc_tls_GETVERIFY(cpu_t *c) { CTX(t); if (A(1)) st8(A(1), t->verify_off ? 0 : 1); hook_skip(0); }
void svc_tls_UNIMPL(cpu_t *c) { (void)c; hook_skip((u32)errSSLInternal); }                            /* SSLInternal* (EAP) */
/* ciphers: this Mac's set (10.6's SSLCipherSuite is 32 bits) */
void svc_tls_NUMCIPH(cpu_t *c) { CTX(t); size_t n = 0; OSStatus e = SSLGetNumberEnabledCiphers(t->h, &n); if (A(1)) st32(A(1), (u32)n); hook_skip((u32)e); }
void svc_tls_GETCIPH(cpu_t *c) {                                                                       /* (ctx, SSLCipherSuite *buf, size_t *num) */
    CTX(t); SSLCipherSuite s[128]; size_t n = 128, i, cap = A(2) ? ld32(A(2)) : 0; OSStatus e = SSLGetEnabledCiphers(t->h, s, &n);
    if (!e) { if (n > cap) n = cap; for (i = 0; i < n && A(1); i++) st32(A(1) + 4 * (u32)i, s[i]); if (A(2)) st32(A(2), (u32)n); }
    hook_skip((u32)e);
}
void svc_tls_NEGCIPH(cpu_t *c) { CTX(t); SSLCipherSuite s = 0; OSStatus e = SSLGetNegotiatedCipher(t->h, &s); if (A(1)) st32(A(1), s); hook_skip((u32)e); }

/* ---- OpenSSL 0.9.8 (libssl.0.9.8.dylib) -> Host SecureTransport TLS 1.2/1.3 bridge ----
   10.6's libssl.0.9.8 only speaks SSLv3/TLS 1.0, breaking Python urllib2/ssl, curl, Transmission, Ruby, etc.
   Client-side SSL* objects become tagged handles (0x53530000 | slot) backed by a native SSLContextRef
   talking directly over the guest's real BSD socket fd. PPCX_NO_OPENSSL_TLS=1 disables. */
#include <unistd.h>
#include <errno.h>
#define OSSL_MAX 128
static u32 g_ossl_base;
typedef struct {
    SSLContextRef h;
    int fd;
    int last_err;
    int verify;
    int sni_set;
} ossl_t;
static ossl_t g_ossl[OSSL_MAX];
static pthread_mutex_t g_ossl_mu = PTHREAD_MUTEX_INITIALIZER;

int svc_ossl_on(void) { return !getenv("PPCX_NO_OPENSSL_TLS") && !getenv("PPCX_NO_TLS"); }

static ossl_t *ossl_get(u32 g) {
    if (!g_ossl_base || g < g_ossl_base || g >= g_ossl_base + OSSL_MAX * 64u) return NULL;
    { u32 i = (g - g_ossl_base) / 64u; if (((g - g_ossl_base) & 63u) || !g_ossl[i].h) return NULL; return &g_ossl[i]; }
}
static OSStatus ossl_io_read(SSLConnectionRef ref, void *data, size_t *len) {
    ossl_t *o = (ossl_t *)ref; size_t want = *len, got = 0;
    while (got < want) {
        ssize_t n = read(o->fd, (u8 *)data + got, want - got);
        if (n > 0) got += (size_t)n;
        else if (n == 0) { *len = got; return got ? errSSLWouldBlock : errSSLClosedGraceful; }
        else if (errno == EINTR) continue;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) { *len = got; return errSSLWouldBlock; }
        else { *len = got; return errSSLClosedAbort; }
    }
    *len = got; return noErr;
}
static OSStatus ossl_io_write(SSLConnectionRef ref, const void *data, size_t *len) {
    ossl_t *o = (ossl_t *)ref; size_t want = *len, put = 0;
    while (put < want) {
        ssize_t n = write(o->fd, (const u8 *)data + put, want - put);
        if (n > 0) put += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { *len = put; return errSSLWouldBlock; }
        else { *len = put; return errSSLClosedAbort; }
    }
    *len = put; return noErr;
}
static int ossl_map_err(OSStatus e) {
    if (e == noErr) return 0; /* SSL_ERROR_NONE */
    if (e == errSSLWouldBlock) return 2; /* SSL_ERROR_WANT_READ */
    if (e == errSSLClosedGraceful || e == errSSLClosedNoNotify) return 6; /* SSL_ERROR_ZERO_RETURN */
    return 1; /* SSL_ERROR_SSL */
}
static struct { u32 ctx; int verify; } g_ossl_ctxv[64];
void svc_ossl_NEW(cpu_t *c) {
    int i, verify = 0; u32 gctx = A(0); SSLContextRef ctx;
    ctx = SSLCreateContext(NULL, kSSLClientSide, kSSLStreamType);
    if (!ctx) return;
    SSLSetIOFuncs(ctx, ossl_io_read, ossl_io_write);
    pthread_mutex_lock(&g_ossl_mu);
    for (i = 0; i < 64 && g_ossl_ctxv[i].ctx; i++) if (g_ossl_ctxv[i].ctx == gctx) { verify = g_ossl_ctxv[i].verify; break; }
    /* OpenSSL 0.9.8 defaults to SSL_VERIFY_NONE unless caller sets SSL_VERIFY_PEER */
    SSLSetEnableCertVerify(ctx, verify ? true : false);
    if (!g_ossl_base) g_ossl_base = mem_alloc(0x10000000u, OSSL_MAX * 64u, MEM_ANYWHERE);
    for (i = 0; i < OSSL_MAX && g_ossl[i].h; i++) ;
    if (g_ossl_base && i < OSSL_MAX) {
        u32 gh = g_ossl_base + (u32)i * 64u;
        memset(&g_ossl[i], 0, sizeof g_ossl[i]);
        memset(GPTR(gh), 0, 64);
        g_ossl[i].h = ctx; g_ossl[i].fd = -1;
        SSLSetConnection(ctx, &g_ossl[i]);
        pthread_mutex_unlock(&g_ossl_mu);
        TL("libssl SSL_new -> %08x\n", gh);
        hook_skip(gh);
        return;
    }
    pthread_mutex_unlock(&g_ossl_mu);
    CFRelease(ctx);
}
void svc_ossl_FREE(cpu_t *c) {
    ossl_t *o = ossl_get(A(0));
    if (!o) return;
    pthread_mutex_lock(&g_ossl_mu);
    if (o->h) { CFRelease(o->h); o->h = NULL; }
    o->fd = -1;
    pthread_mutex_unlock(&g_ossl_mu);
    hook_skip(0);
}
void svc_ossl_SETFD(cpu_t *c) {
    ossl_t *o = ossl_get(A(0));
    if (!o) return;
    o->fd = (int)A(1);
    TL("libssl SSL_set_fd %08x fd=%d\n", A(0), o->fd);
    hook_skip(1);
}
void svc_ossl_GETFD(cpu_t *c) {
    ossl_t *o = ossl_get(A(0));
    if (!o) return;
    hook_skip((u32)o->fd);
}
void svc_ossl_SETVERIFY(cpu_t *c) {
    ossl_t *o = ossl_get(A(0));
    if (!o) return;
    o->verify = (A(1) & 1) != 0;
    SSLSetEnableCertVerify(o->h, o->verify ? true : false);
    hook_skip(0);
}
void svc_ossl_CTRL(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); u32 cmd = A(1), parg = A(3);
    if (!o) return;
    if (cmd == 55 /* SSL_CTRL_SET_TLSEXT_HOSTNAME */ && parg && mem_mapped(parg, 1)) {
        const char *host = (const char *)GPTR(parg);
        SSLSetPeerDomainName(o->h, host, strlen(host));
        o->sni_set = 1;
        TL("libssl SNI host=%s\n", host);
    }
    hook_skip(1);
}
void svc_ossl_CONNECT(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); OSStatus e;
    if (!o) return;
    if (o->fd < 0) { o->last_err = 1; hook_skip((u32)-1); return; }
    if (!o->sni_set && !getenv("PPCX_NO_AUTOSNI")) {
        extern int dns_last_host(char *, size_t);
        char hbuf[256];
        if (dns_last_host(hbuf, sizeof hbuf)) {
            SSLSetPeerDomainName(o->h, hbuf, strlen(hbuf));
            o->sni_set = 1;
            TL("libssl auto-SNI host=%s\n", hbuf);
        }
    }
    do { e = SSLHandshake(o->h); } while (e == errSSLWouldBlock);
    o->last_err = ossl_map_err(e);
    TL("libssl SSL_connect %08x -> %d (os=%d)\n", A(0), e == noErr ? 1 : -1, (int)e);
    hook_skip(e == noErr ? 1u : (u32)-1);
}
void svc_ossl_READ(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); u32 buf = A(1), num = A(2); size_t got = 0; OSStatus e;
    if (!o) return;
    if (!num || !buf || !mem_mapped(buf, num)) { hook_skip(0); return; }
    e = SSLRead(o->h, GPTR(buf), num, &got);
    if (got > 0) { o->last_err = 0; hook_skip((u32)got); return; }
    if (e == errSSLClosedGraceful || e == errSSLClosedNoNotify) { o->last_err = 6; hook_skip(0); return; }
    o->last_err = ossl_map_err(e);
    hook_skip((u32)-1);
}
void svc_ossl_WRITE(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); u32 buf = A(1), num = A(2); size_t put = 0; OSStatus e;
    if (!o) return;
    if (!num || !buf || !mem_mapped(buf, num)) { hook_skip(0); return; }
    e = SSLWrite(o->h, GPTR(buf), num, &put);
    if (put > 0) { o->last_err = 0; hook_skip((u32)put); return; }
    o->last_err = ossl_map_err(e);
    hook_skip((u32)-1);
}
void svc_ossl_SHUTDOWN(cpu_t *c) {
    ossl_t *o = ossl_get(A(0));
    if (!o) return;
    SSLClose(o->h); o->last_err = 0;
    hook_skip(1);
}
void svc_ossl_GETERR(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); int ret = (int)A(1);
    if (!o) return;
    hook_skip(ret > 0 ? 0u : (u32)o->last_err);
}
void svc_ossl_PENDING(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); size_t n = 0;
    if (!o) return;
    SSLGetBufferedReadSize(o->h, &n);
    hook_skip((u32)n);
}
void svc_ossl_CTXVERIFY(cpu_t *c) {
    u32 gctx = A(0); int mode = (int)A(1), i;
    pthread_mutex_lock(&g_ossl_mu);
    for (i = 0; i < 64 && g_ossl_ctxv[i].ctx && g_ossl_ctxv[i].ctx != gctx; i++) ;
    if (i < 64) { g_ossl_ctxv[i].ctx = gctx; g_ossl_ctxv[i].verify = (mode & 1) != 0; }
    pthread_mutex_unlock(&g_ossl_mu);
    /* let guest SSL_CTX_set_verify also run normally */
}
void svc_ossl_SETBIO(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); u32 rbio = A(1);
    if (!o) return;
    if (rbio) {
        static u32 fbio_ctrl;
        if (!fbio_ctrl) fbio_ctrl = guest_sym("libcrypto.0.9.8.dylib", "_BIO_ctrl");
        if (fbio_ctrl) {
            u32 a[4] = { rbio, 105 /* BIO_C_GET_FD */, 0, 0 };
            int fd = (int)guest_call(c, fbio_ctrl, 4, a);
            if (fd >= 0) { o->fd = fd; TL("libssl SSL_set_bio %08x fd=%d\n", A(0), fd); }
        }
    }
    hook_skip(0);
}
void svc_ossl_NOOP(cpu_t *c) {
    if (!ossl_get(A(0))) return;
    hook_skip(0);
}
/* SSL_get_peer_certificate: the server's own certificate, an X509 of the guest's libcrypto (the caller frees it). With
   none, curl refused every site it was to check ("couldn't get peer certificate"). */
void svc_ossl_PEERCERT(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); SecTrustRef tr = NULL; SecCertificateRef cert; CFDataRef d = NULL; u32 x = 0, f;
    if (!o) return;
    f = guest_sym("libcrypto.0.9.8.dylib", "_d2i_X509");
    if (f && !SSLCopyPeerTrust(o->h, &tr) && tr && (cert = SecTrustGetCertificateAtIndex(tr, 0))) d = SecCertificateCopyData(cert);
    if (d) {
        u32 m = guest_scratch_mark(), len = (u32)CFDataGetLength(d), gb = guest_scratch(len + 1), pp = guest_scratch(4);
        if (gb && pp) { u32 a[3] = { 0, pp, len }; memcpy(GPTR(gb), CFDataGetBytePtr(d), len); st32(pp, gb); x = guest_call(c, f, 3, a); }
        guest_scratch_release(m); CFRelease(d);
    }
    if (tr) CFRelease(tr);
    TL("libssl SSL_get_peer_certificate %08x -> %08x\n", A(0), x);
    hook_skip(x);
}
/* SSL_get_verify_result: X509_V_OK, or 20 (unable to get local issuer certificate) for one this Mac does not trust */
void svc_ossl_VERIFYRES(cpu_t *c) {
    ossl_t *o = ossl_get(A(0)); SecTrustRef tr = NULL; int ok = 0;
    if (!o) return;
    if (!SSLCopyPeerTrust(o->h, &tr) && tr) { ok = SecTrustEvaluateWithError(tr, NULL); CFRelease(tr); }
    hook_skip(ok ? 0 : 20);
}
