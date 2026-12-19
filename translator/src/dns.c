/* dns.c - the DNS resolver configuration for the guest.
   The 10.6 libSystem asks configd for the resolver list with the old shared_dns_infoGet MIG call (21000),
   which today's configd drops (the reply right comes back as a send-once notification). With no
   configuration libinfo's mdns module resolves nothing: gethostbyname and getaddrinfo fail, and Internet
   Explorer reported "The specified server could not be found" for every URL. dns_configuration_copy and
   dns_configuration_free are hooked: the host's own configuration is copied into one guest block in the
   10.6 PowerPC layout, as the old Rosetta engine did (oah_net.h). SystemConfiguration carries its own copy of
   both functions (it logged "dns_configuration_copy shared_dns_infoGet(): (ipc/mig) server died"); they are
   hooked the same way.
   Both releases use configd's DNS_PTR layout (each pointer in an 8-byte union, pack(4)), so the offsets are
   the same on both sides; the guest's words are big-endian, a pointer in its union's first word.
     dns_config_t    0 n_resolver 4 resolver 12 n_scoped 16 scoped
     dns_resolver_t  0 domain 8 n_ns 12 ns 20 port 24 n_search 28 search 36 n_sort 40 sort 48 options
                     56 timeout 60 search_order 64 if_index 68 flags 72 reach_flags
   The host configuration is fetched on a thread of its own and kept for 30 s (a lookup never waits on
   configd for more than 5 s). PPCX_NO_DNSCONF=1 turns this off. */
#include "ppcx.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <sys/socket.h>

#define BLK 65536
typedef struct { u32 b, p, end; } gbuf;
static u32 g_alloc(gbuf *d, u32 n) {
    u32 r = (d->p + 3) & ~3u, k;
    if (r + n > d->end) return 0;
    for (k = 0; k < n; k += 4) st32(r + k, 0);
    d->p = r + n; return r;
}
static u32 put_string(gbuf *d, const char *s) {
    u32 r; if (!s) return 0;
    if ((r = g_alloc(d, (u32)strlen(s) + 1))) mem_copyout(r, s, strlen(s) + 1);
    return r;
}
static int count_of(const char *p) { int n = *(const int *)p; return n < 0 || n > 64 ? 0 : n; }
static u32 g_resolver(gbuf *d, const char *nr) {
    u32 g = g_alloc(d, 96), a; int i, n;
    if (!g || !nr) return 0;
    st32(g + 0, put_string(d, *(char *const *)(nr + 0)));
    n = count_of(nr + 8); a = n ? g_alloc(d, 4u * (u32)n) : 0;
    for (i = 0; i < n && a; i++) {
        struct sockaddr *sa = (*(struct sockaddr *const *const *)(nr + 12))[i]; u32 c = 0;
        if (sa && sa->sa_len >= 2 && (c = g_alloc(d, sa->sa_len))) mem_copyout(c, sa, sa->sa_len);   /* network order already */
        st32(a + 4u * (u32)i, c);
    }
    st32(g + 8, a ? (u32)n : 0); st32(g + 12, a);
    st16(g + 20, *(const u16 *)(nr + 20));
    n = count_of(nr + 24); a = n ? g_alloc(d, 4u * (u32)n) : 0;
    for (i = 0; i < n && a; i++) st32(a + 4u * (u32)i, put_string(d, (*(char *const *const *)(nr + 28))[i]));
    st32(g + 24, a ? (u32)n : 0); st32(g + 28, a);
    n = count_of(nr + 36); a = n ? g_alloc(d, 4u * (u32)n) : 0;
    for (i = 0; i < n && a; i++) {
        u32 c = g_alloc(d, 8);
        if (c) mem_copyout(c, (*(void *const *const *)(nr + 40))[i], 8);   /* address and mask, network order */
        st32(a + 4u * (u32)i, c);
    }
    st32(g + 36, a ? (u32)n : 0); st32(g + 40, a);
    st32(g + 48, put_string(d, *(char *const *)(nr + 48)));
    for (i = 56; i <= 72; i += 4) st32(g + (u32)i, *(const u32 *)(nr + i));   /* timeout, search_order, if_index, flags, reach_flags */
    return g;
}
static u32 g_list(gbuf *d, int n, char *const *lst) {
    u32 a; int i;
    if (n <= 0 || n > 256 || !lst) return 0;
    a = g_alloc(d, 4u * (u32)n);
    for (i = 0; i < n && a; i++) st32(a + 4u * (u32)i, g_resolver(d, lst[i]));
    return a;
}

/* the host's configuration, fetched on a thread of its own */
static void *(*h_copy)(void); static void (*h_free)(void *);
static pthread_mutex_t nmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t ncv = PTHREAD_COND_INITIALIZER;
static char *h_conf; static time_t h_time; static int fetching;
static void *fetch_thread(void *arg) {
    char *nc = (char *)h_copy(), *old;
    (void)arg;
    pthread_mutex_lock(&nmu);
    if (nc) { old = h_conf; h_conf = nc; h_time = time(0); if (old && h_free) h_free(old); }
    fetching = 0; pthread_cond_broadcast(&ncv);
    pthread_mutex_unlock(&nmu);
    return 0;
}
static char *host_conf(void) {                          /* nmu held */
    time_t now = time(0);
    if (!fetching && (!h_conf || now - h_time >= 30)) {
        pthread_t t; fetching = 1;
        if (pthread_create(&t, 0, fetch_thread, 0)) fetching = 0; else pthread_detach(t);
    }
    if (!h_conf && fetching) {
        struct timespec ts; struct timeval tv;
        gettimeofday(&tv, 0); ts.tv_sec = tv.tv_sec + 5; ts.tv_nsec = tv.tv_usec * 1000;
        while (!h_conf && fetching) if (pthread_cond_timedwait(&ncv, &nmu, &ts)) break;
    }
    return h_conf;
}

static u32 blocks[32];
static pthread_mutex_t bmu = PTHREAD_MUTEX_INITIALIZER;
int dns_on(void) { return !getenv("PPCX_NO_DNSCONF"); }
void dns_fix_copy(cpu_t *c) {                          /* dns_configuration_copy(void) -> dns_config_t * */
    gbuf d; char *nc; u32 g, a; int n, i;
    (void)c;
    if (!h_copy) { h_copy = (void *(*)(void))dlsym(RTLD_DEFAULT, "dns_configuration_copy"); h_free = (void (*)(void *))dlsym(RTLD_DEFAULT, "dns_configuration_free"); }
    if (!h_copy) { hook_skip(0); return; }
    pthread_mutex_lock(&nmu);
    if (!(nc = host_conf())) { pthread_mutex_unlock(&nmu); TR(1, "[dns] no DNS configuration from the host yet\n"); hook_skip(0); return; }
    if (!(d.b = mem_alloc(0, BLK, 0))) { pthread_mutex_unlock(&nmu); hook_skip(0); return; }
    d.p = d.b; d.end = d.b + BLK;
    g = g_alloc(&d, 64);
    n = *(int *)(nc + 0); a = g_list(&d, n, *(char *const *const *)(nc + 4));
    st32(g + 0, a ? (u32)n : 0); st32(g + 4, a);
    n = *(int *)(nc + 12); a = g_list(&d, n, *(char *const *const *)(nc + 16));
    st32(g + 12, a ? (u32)n : 0); st32(g + 16, a);
    pthread_mutex_unlock(&nmu);
    pthread_mutex_lock(&bmu);
    for (i = 0; i < 32 && blocks[i]; i++) ;
    if (i < 32) blocks[i] = d.b;                        /* (more live copies than that: never freed) */
    pthread_mutex_unlock(&bmu);
    TR(1, "[dns] dns_configuration_copy -> %#x: %u resolvers, %u scoped, %u bytes\n", g, ld32(g), ld32(g + 12), d.p - d.b);
    hook_skip(g);
}
void dns_fix_free(cpu_t *c) {                          /* dns_configuration_free(dns_config_t *) */
    u32 g = c->gpr[3]; int i;
    pthread_mutex_lock(&bmu);
    for (i = 0; i < 32; i++) if (blocks[i] && blocks[i] == g) { mem_free(g, BLK); blocks[i] = 0; break; }
    pthread_mutex_unlock(&bmu);
    hook_skip(0);
}

/* ---- names from /etc/hosts ("localhost"): 10.6's libinfo found them through DirectoryService, which this macOS
   does not run, and its mdns module does not answer them either (getaddrinfo("localhost") -> EAI_NONAME,
   gethostbyname("localhost") NULL; a numeric host works). At the entry of getaddrinfo / gethostbyname /
   gethostbyname2 a name listed in this Mac's /etc/hosts is replaced with its address (IPv4 unless IPv6 is
   asked for), and the guest's own resolver goes on with the numeric host. PPCX_NO_HOSTSFILE=1: as before. ---- */
#include <stdio.h>
#include <arpa/inet.h>
static int hosts_on(void) { static int v = -1; if (v < 0) v = getenv("PPCX_NO_HOSTSFILE") ? 0 : 1; return v; }
static int hosts_lookup(const char *name, int want6, char *out, size_t n) {   /* 1: found, out = the address */
    FILE *f; char line[512]; int found = 0;
    if (!name || !*name || strlen(name) > 255) return 0;
    {   struct in6_addr a6; struct in_addr a4; if (inet_pton(AF_INET, name, &a4) == 1 || inet_pton(AF_INET6, name, &a6) == 1) return 0; }
    if (!(f = fopen("/etc/hosts", "r"))) return 0;
    while (fgets(line, sizeof line, f)) {
        char *p = strchr(line, '#'), *addr, *tok, *sv; int is6;
        if (p) *p = 0;
        if (!(addr = strtok_r(line, " \t\r\n", &sv))) continue;
        is6 = strchr(addr, ':') != 0;
        if (strchr(addr, '%')) continue;                 /* (a scoped address: fe80::1%lo0) */
        while ((tok = strtok_r(0, " \t\r\n", &sv)))
            if (!strcasecmp(tok, name)) {
                if (is6 == want6) { snprintf(out, n, "%s", addr); fclose(f); return 1; }
                if (!found) { snprintf(out, n, "%s", addr); found = 1; }   /* the other family, if nothing better */
            }
    }
    fclose(f);
    return found;
}
static u32 hosts_guest_string(const char *s) {   /* a small ring of guest buffers (a lookup reads its name at once) */
    static u32 base; static unsigned next; u32 g;
    if (!base) base = mem_alloc(0x80000000u, 64 * 64, MEM_ANYWHERE);
    if (!base) return 0;
    g = base + 64 * (__atomic_fetch_add(&next, 1, __ATOMIC_RELAXED) % 64);
    mem_copyout(g, s, strlen(s) + 1);
    return g;
}
static __thread char t_last_dns_host[256];
static char g_last_dns_host[256];
static pthread_mutex_t g_dns_host_mu = PTHREAD_MUTEX_INITIALIZER;
static void dns_note_host(const char *name) {
    struct in_addr a4; struct in6_addr a6;
    if (!name || !*name || strlen(name) > 253) return;
    if (inet_pton(AF_INET, name, &a4) == 1 || inet_pton(AF_INET6, name, &a6) == 1) return;
    snprintf(t_last_dns_host, sizeof t_last_dns_host, "%s", name);
    pthread_mutex_lock(&g_dns_host_mu);
    snprintf(g_last_dns_host, sizeof g_last_dns_host, "%s", name);
    pthread_mutex_unlock(&g_dns_host_mu);
}
int dns_last_host(char *out, size_t n) {
    if (!out || !n) return 0;
    if (t_last_dns_host[0]) { snprintf(out, n, "%s", t_last_dns_host); return 1; }
    pthread_mutex_lock(&g_dns_host_mu);
    if (g_last_dns_host[0]) { snprintf(out, n, "%s", g_last_dns_host); pthread_mutex_unlock(&g_dns_host_mu); return 1; }
    pthread_mutex_unlock(&g_dns_host_mu);
    return 0;
}
static void hosts_rewrite_r(cpu_t *c, int r, int want6) {   /* the host name in register r */
    char a[64]; u32 g;
    if (!c->gpr[r] || !mem_mapped(c->gpr[r], 1)) return;
    dns_note_host((const char *)GPTR(c->gpr[r]));
    if (!hosts_on()) return;
    if (hosts_lookup((const char *)GPTR(c->gpr[r]), want6, a, sizeof a) && (g = hosts_guest_string(a))) {
        TR(1, "[dns] %s: %s from /etc/hosts\n", (const char *)GPTR(c->gpr[r]), a);
        c->gpr[r] = g;
    }
}
static void hosts_rewrite(cpu_t *c, int want6) { hosts_rewrite_r(c, 3, want6); }
#include <netdb.h>
/* getaddrinfo with AI_CANONNAME for a name rewritten to its /etc/hosts address: the answer's canonical name
   was NULL (the address has none); 10.6 gave the name ("localhost", tests/ppc/rdnsq). Kept per thread for the
   return. PPCX_NO_HOSTSCANON=1: as before. */
static __thread char t_gai_name[256]; static __thread u32 t_gai_res;
static void gai_fix(cpu_t *c, int r) {         /* (hostname, servname, hints) from register r */
    u32 h = c->gpr[r + 2], before = c->gpr[r]; int fam = h && mem_mapped(h, 12) ? (int)ld32(h + 4) : 0, st = h && mem_mapped(h, 12) ? (int)ld32(h + 8) : 0;
    t_gai_name[0] = 0; t_gai_res = 0;
    if (r == 3 && before && mem_mapped(before, 1) && h && mem_mapped(h, 4) && (ld32(h) & 2 /* AI_CANONNAME */)) {
        snprintf(t_gai_name, sizeof t_gai_name, "%s", (const char *)GPTR(before)); t_gai_res = c->gpr[6];
    }
    hosts_rewrite_r(c, r, fam == 30 /* AF_INET6 on 10.6 */);
    if (c->gpr[r] == before) t_gai_name[0] = 0;   /* (not rewritten: the resolver's own canonical name) */
    /* a service name ("http"): libinfo looked it up in DirectoryService too (EAI_NONAME); this Mac's port number instead.
       Not with AI_NUMERICSERV (0x1000) in the hints: then a name is refused, as on 10.6 (tests/ppc/netq2). */
    if (hosts_on() && c->gpr[r + 1] && mem_mapped(c->gpr[r + 1], 1) && !(h && mem_mapped(h, 4) && (ld32(h) & 0x1000))) {
        const char *sv = (const char *)GPTR(c->gpr[r + 1]); struct servent *se; char num[16]; u32 g;
        if (*sv && strspn(sv, "0123456789") != strlen(sv) && strlen(sv) < 64 &&
            (se = getservbyname(sv, st == 2 /* SOCK_DGRAM */ ? "udp" : "tcp")) && (snprintf(num, sizeof num, "%d", ntohs((u16)se->s_port)), g = hosts_guest_string(num))) {
            TR(1, "[dns] service %s: %s\n", sv, num);
            c->gpr[r + 1] = g;
        }
    }
}
void dns_fix_getaddrinfo(cpu_t *c) { gai_fix(c, 3); }
void dns_ret_getaddrinfo(cpu_t *c, u32 a0) {   /* r3: the result; *res's first addrinfo: ai_canonname at +20 */
    static u32 fmalloc; u32 res, ai, g, n, a[1]; (void)a0;
    if (!t_gai_name[0] || c->gpr[3] || getenv("PPCX_NO_HOSTSCANON")) { t_gai_name[0] = 0; return; }
    res = t_gai_res;
    if (res && mem_mapped(res, 4) && (ai = ld32(res)) && mem_mapped(ai, 32) && !ld32(ai + 20)) {
        if (!fmalloc) fmalloc = guest_sym("libSystem.B.dylib", "_malloc");
        n = (u32)strlen(t_gai_name) + 1; a[0] = n;
        if (fmalloc && (g = guest_call(c, fmalloc, 1, a)) && mem_mapped(g, n)) { mem_copyout(g, t_gai_name, n); st32(ai + 20, g); }
        c->gpr[3] = 0;                               /* (guest_call left its result in r3) */
    }
    t_gai_name[0] = 0;
}   /* (hostname, servname, hints, res): hints->ai_family at +4, ai_socktype +8 */
/* getaddrinfo_async_start(&port, hostname, servname, hints, callback, context): CFHost and CFNetwork's
   streams resolve this way; "localhost" and the other /etc/hosts names failed (no DirectoryService) -
   CFHostStartInfoResolution said no (tests/ppc/netq3) */
void dns_fix_getaddrinfo_async(cpu_t *c) { gai_fix(c, 4); }
/* getnameinfo(sa, salen, host, hostlen, serv, servlen, flags): the service came back as a number (no DirectoryService);
   unless NI_NUMERICSERV (8) was asked for, this Mac's name for the port. */
static __thread u32 t_gni[4];
void dns_fix_getnameinfo(cpu_t *c) { t_gni[0] = c->gpr[3]; t_gni[1] = c->gpr[7]; t_gni[2] = c->gpr[8]; t_gni[3] = c->gpr[9]; }
void dns_ret_getnameinfo(cpu_t *c, u32 a0) {
    u32 sa = t_gni[0], sv = t_gni[1], svl = t_gni[2], fl = t_gni[3]; struct servent *se; (void)a0;
    if (!hosts_on() || c->gpr[3] || !sa || !sv || !svl || (fl & 8) || !mem_mapped(sa, 4) || !mem_mapped(sv, svl)) return;
    {   const char *cur = (const char *)GPTR(sv); u16 port = (u16)(ld8(sa + 2) << 8 | ld8(sa + 3));
        if (!*cur || strspn(cur, "0123456789") != strlen(cur)) return;   /* (already a name) */
        if ((se = getservbyport((int)htons(port), (fl & 0x10) ? "udp" : "tcp")) && strlen(se->s_name) < svl) mem_copyout(sv, se->s_name, strlen(se->s_name) + 1);
    }
}
void dns_fix_gethostbyname(cpu_t *c) { hosts_rewrite(c, 0); }
void dns_fix_gethostbyname2(cpu_t *c) { hosts_rewrite(c, (int)c->gpr[4] == 30); }
