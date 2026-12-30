/* tls_openssl HOST: a guest's libssl through translator/src/tls.c: a client over SSL_set_fd, over BIO_new_ssl_connect
 * and without waiting (O_NONBLOCK), SSL_peek, extra data, and a server and client in memory and over a socket, which
 * libssl does by itself. tests/tls_openssl.sh builds and runs it. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>
static int bad;
static const char *host;

static void ok(const char *w, int r) {
    printf("%s %s\n", r ? "ok " : "BAD", w);
    fflush(stdout);
    if (!r) {
        bad = 1;
        ERR_print_errors_fp(stdout);
    }
}

static int dial(void) {
    struct addrinfo h = {0}, *a;
    int s;
    h.ai_family = AF_INET;
    h.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "443", &h, &a)) return -1;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(s, a->ai_addr, a->ai_addrlen)) return -1;
    return s;
}

static int wait_for(SSL *s, int r) {
    int e = SSL_get_error(s, r), f = SSL_get_fd(s);
    fd_set d;
    struct timeval t = {20, 0};
    if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) return 0;
    FD_ZERO(&d);
    FD_SET(f, &d);
    return select(f + 1, e == SSL_ERROR_WANT_READ ? &d : 0, e == SSL_ERROR_WANT_WRITE ? &d : 0, 0, &t) > 0;
}

static void *serve(void *x) {
    SSL *s = x;
    char b[64];
    int n;
    if (SSL_accept(s) == 1 && (n = SSL_read(s, b, sizeof b)) > 0) SSL_write(s, b, n);
    return 0;
}

static void cert(SSL_CTX *c) {
    RSA *r = RSA_generate_key(1024, 65537, 0, 0);
    EVP_PKEY *k = EVP_PKEY_new();
    X509 *x = X509_new();
    EVP_PKEY_assign_RSA(k, r);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_get_notBefore(x), 0);
    X509_gmtime_adj(X509_get_notAfter(x), 86400);
    X509_set_pubkey(x, k);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC, (unsigned char *)"localhost", -1, -1, 0);
    X509_set_issuer_name(x, X509_get_subject_name(x));
    X509_sign(x, k, EVP_sha1());
    SSL_CTX_use_certificate(c, x);
    SSL_CTX_use_PrivateKey(c, k);
}

int main(int n, char **v) {
    char q[300], b[4096], b2[8];
    int r, s, i;
    SSL_CTX *c, *sc;
    SSL *l, *m;
    X509 *x;
    BIO *o;
    host = v[1];
    SSL_library_init();
    SSL_load_error_strings();
    c = SSL_CTX_new(SSLv23_client_method());
    sc = SSL_CTX_new(SSLv23_server_method());
    cert(sc);
    snprintf(q, sizeof q, "GET / HTTP/1.0\r\nHost: %s\r\n\r\n", host);
    l = SSL_new(c);
    s = dial();
    SSL_set_fd(l, s);
    SSL_set_ex_data(l, 0, "mine");
    ok("connect", SSL_connect(l) == 1);
    ok("write", SSL_write(l, q, strlen(q)) == (int)strlen(q));
    ok("peek", SSL_peek(l, b2, 4) == 4 && !memcmp(b2, "HTTP", 4));
    ok("read", SSL_read(l, b, 7) == 7 && !memcmp(b, "HTTP/1.", 7));
    ok("its other calls", SSL_get_ex_data(l, 0) && !strcmp(SSL_get_ex_data(l, 0), "mine") && SSL_get_SSL_CTX(l) == c &&
                              SSL_get_fd(l) == s && SSL_is_init_finished(l) && SSL_get_rbio(l) &&
                              sk_X509_NAME_num(SSL_get_client_CA_list(l)) <= 0);
    x = SSL_get_peer_certificate(l);
    ok("certificate", x != 0);
    X509_free(x);
    while ((r = SSL_read(l, b, sizeof b)) > 0);
    ok("end", r == 0 && SSL_get_error(l, r) == SSL_ERROR_ZERO_RETURN);
    SSL_shutdown(l);
    SSL_free(l);
    close(s);
    l = SSL_new(c);
    s = dial();
    fcntl(s, F_SETFL, O_NONBLOCK);
    SSL_set_fd(l, s);
    for (i = 0; (r = SSL_connect(l)) != 1 && wait_for(l, r); i++);
    ok("connect without waiting", r == 1 && i > 0);
    while ((r = SSL_write(l, q, strlen(q))) <= 0 && wait_for(l, r));
    while ((r = SSL_read(l, b, 4)) <= 0 && wait_for(l, r));
    ok("read without waiting", r == 4 && !memcmp(b, "HTTP", 4));
    SSL_free(l);
    close(s);
    o = BIO_new_ssl_connect(c);
    snprintf(b, sizeof b, "%s:443", host);
    BIO_set_conn_hostname(o, b);
    r = BIO_do_connect(o);
    if (r == 1) r = BIO_do_handshake(o);
    ok("BIO_new_ssl_connect", r == 1);
    BIO_puts(o, q);
    ok("BIO_read", BIO_read(o, b, 4) == 4 && !memcmp(b, "HTTP", 4));
    BIO_free_all(o);
    {
        BIO *p1, *p2;
        BIO_new_bio_pair(&p1, 0, &p2, 0);
        l = SSL_new(c);
        m = SSL_new(sc);
        SSL_set_bio(l, p1, p1);
        SSL_set_bio(m, p2, p2);
        for (i = 0, r = s = 0; i < 20 && (r != 1 || s != 1); i++) {
            if (r != 1) r = SSL_connect(l);
            if (s != 1) s = SSL_accept(m);
        }
        ok("a server in memory", r == 1 && s == 1);
        SSL_write(l, "abc", 3);
        ok("its data", SSL_read(m, b, 9) == 3 && !memcmp(b, "abc", 3));
        SSL_free(l);
        SSL_free(m);
    }
    {
        int p[2];
        pthread_t t;
        socketpair(AF_UNIX, SOCK_STREAM, 0, p);
        m = SSL_new(sc);
        SSL_set_fd(m, p[0]);
        pthread_create(&t, 0, serve, m);
        setenv("x", "y", 1);
        l = SSL_new(c);
        SSL_set_fd(l, p[1]);
        r = SSL_connect(l);
        if (r != 1) printf("    (error %d)\n", SSL_get_error(l, r));
        ok("a server over a socket, TLS 1.0",
            r == 1 && SSL_write(l, "echo", 4) == 4 && SSL_read(l, b, 9) == 4 && !memcmp(b, "echo", 4));
        SSL_free(l);
        close(p[1]);
        pthread_join(t, 0);
    }
    return bad;
}
