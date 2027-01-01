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
   the same on both sides; the guest's words are big-endian, a pointer in its union's first word (64-bit programs, 10.5:
   all of it). dns_config_t    0 n_resolver 4 resolver 12 n_scoped 16 scoped dns_resolver_t  0 domain 8 n_ns 12 ns 20
   port 24 n_search 28 search 36 n_sort 40 sort 48 options 56 timeout 60 search_order 64 if_index 68 flags 72
   reach_flags The host configuration is fetched on a thread of its own and kept for 30 s (a lookup never waits on
   configd for more than 5 s). PPCX_NO_DNSCONF=1 turns this off. */
#include "ppcx.h"
#include "blocked.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <mach/mach.h>

#define BLK 65536

typedef struct {
    u32 b, p, end;
} gbuf;

static u32 g_alloc(gbuf *d, u32 n) {
    u32 r = (d->p + 3) & ~3u, k;
    if (r + n > d->end) return 0;
    for (k = 0; k < n; k += 4) st32(r + k, 0);
    d->p = r + n;
    return r;
}

static u32 put_string(gbuf *d, const char *s) {
    u32 r;
    if (!s) return 0;
    if ((r = g_alloc(d, (u32)strlen(s) + 1))) mem_copyout(r, s, strlen(s) + 1);
    return r;
}

static int count_of(const char *p) {
    int n = *(const int *)p;
    return n < 0 || n > 64 ? 0 : n;
}

/* One dns_resolver_t of this Mac's configuration (nr) as the guest's structure in d; its address. */
static u32 g_resolver(gbuf *d, const char *nr) {
    u32 g = g_alloc(d, 96), a;
    int i, n;
    if (!g || !nr) return 0;
    stp(g + 0, put_string(d, *(char *const *)(nr + 0)));
    n = count_of(nr + 8);
    a = n ? g_alloc(d, WSZ * (u32)n) : 0;
    for (i = 0; i < n && a; i++) {
        struct sockaddr *sa = (*(struct sockaddr *const *const *)(nr + 12))[i];
        u32 c = 0;
        /* network order already */
        if (sa && sa->sa_len >= 2 && (c = g_alloc(d, sa->sa_len))) mem_copyout(c, sa, sa->sa_len);
        stp(a + WSZ * (u32)i, c);
    }
    st32(g + 8, a ? (u32)n : 0);
    stp(g + 12, a);
    st16(g + 20, *(const u16 *)(nr + 20));
    n = count_of(nr + 24);
    a = n ? g_alloc(d, WSZ * (u32)n) : 0;
    for (i = 0; i < n && a; i++) stp(a + WSZ * (u32)i, put_string(d, (*(char *const *const *)(nr + 28))[i]));
    st32(g + 24, a ? (u32)n : 0);
    stp(g + 28, a);
    n = count_of(nr + 36);
    a = n ? g_alloc(d, WSZ * (u32)n) : 0;
    for (i = 0; i < n && a; i++) {
        u32 c = g_alloc(d, 8);
        if (c) mem_copyout(c, (*(void *const *const *)(nr + 40))[i], 8); /* address and mask, network order */
        stp(a + WSZ * (u32)i, c);
    }
    st32(g + 36, a ? (u32)n : 0);
    stp(g + 40, a);
    stp(g + 48, put_string(d, *(char *const *)(nr + 48)));
    /* timeout, search_order, if_index, flags, reach_flags */
    for (i = 56; i <= 72; i += 4) st32(g + (u32)i, *(const u32 *)(nr + i));
    return g;
}

static u32 g_list(gbuf *d, int n, char *const *lst) {
    u32 a;
    int i;
    if (n <= 0 || n > 256 || !lst) return 0;
    a = g_alloc(d, WSZ * (u32)n);
    for (i = 0; i < n && a; i++) stp(a + WSZ * (u32)i, g_resolver(d, lst[i]));
    return a;
}

/* the host's configuration, fetched on a thread of its own */
static void *(*h_copy)(void);
static void (*h_free)(void *);
static pthread_mutex_t g_conf_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_conf_cond = PTHREAD_COND_INITIALIZER;
static char *h_conf;
static time_t h_time;
static int fetching;

static void *fetch_thread(void *arg) {
    char *nc = (char *)h_copy(), *old;
    (void)arg;
    pthread_mutex_lock(&g_conf_lock);
    if (nc) {
        old = h_conf;
        h_conf = nc;
        h_time = time(0);
        if (old && h_free) h_free(old);
    }
    fetching = 0;
    pthread_cond_broadcast(&g_conf_cond);
    pthread_mutex_unlock(&g_conf_lock);
    return 0;
}

static char *host_conf(void) { /* nmu held */
    time_t now = time(0);
    if (!fetching && (!h_conf || now - h_time >= 30)) {
        pthread_t t;
        fetching = 1;
        if (pthread_create(&t, 0, fetch_thread, 0))
            fetching = 0;
        else
            pthread_detach(t);
    }
    if (!h_conf && fetching) {
        struct timespec ts;
        struct timeval tv;
        gettimeofday(&tv, 0);
        ts.tv_sec = tv.tv_sec + 5;
        ts.tv_nsec = tv.tv_usec * 1000;
        while (!h_conf && fetching)
            if (pthread_cond_timedwait(&g_conf_cond, &g_conf_lock, &ts)) break;
    }
    return h_conf;
}

static u32 g_blocks[32];
static pthread_mutex_t g_blocks_lock = PTHREAD_MUTEX_INITIALIZER;

int dns_on(void) {
    return !getenv("PPCX_NO_DNSCONF");
}

void dns_fix_copy(cpu_t *c) { /* dns_configuration_copy(void) -> dns_config_t * */
    gbuf d;
    char *nc;
    u32 g, a;
    int n, i;
    (void)c;
    if (!h_copy) {
        h_copy = (void *(*)(void))dlsym(RTLD_DEFAULT, "dns_configuration_copy");
        h_free = (void (*)(void *))dlsym(RTLD_DEFAULT, "dns_configuration_free");
    }
    if (!h_copy) {
        hook_skip(0);
        return;
    }
    pthread_mutex_lock(&g_conf_lock);
    if (!(nc = host_conf())) {
        pthread_mutex_unlock(&g_conf_lock);
        TR(1, "[dns] no DNS configuration from the host yet\n");
        hook_skip(0);
        return;
    }
    if (!(d.b = (u32)mem_alloc(0, BLK, MEM_LOW))) {
        pthread_mutex_unlock(&g_conf_lock);
        hook_skip(0);
        return;
    }
    d.p = d.b;
    d.end = d.b + BLK;
    g = g_alloc(&d, 64);
    n = *(int *)(nc + 0);
    a = g_list(&d, n, *(char *const *const *)(nc + 4));
    st32(g + 0, a ? (u32)n : 0);
    stp(g + 4, a);
    n = *(int *)(nc + 12);
    a = g_list(&d, n, *(char *const *const *)(nc + 16));
    st32(g + 12, a ? (u32)n : 0);
    stp(g + 16, a);
    pthread_mutex_unlock(&g_conf_lock);
    pthread_mutex_lock(&g_blocks_lock);
    for (i = 0; i < 32 && g_blocks[i]; i++);
    if (i < 32) g_blocks[i] = d.b; /* (more live copies than that: never freed) */
    pthread_mutex_unlock(&g_blocks_lock);
    TR(1, "[dns] dns_configuration_copy -> %#x: %u resolvers, %u scoped, %u bytes\n", g, ld32(g), ld32(g + 12),
        d.p - d.b);
    hook_skip(g);
}

void dns_fix_free(cpu_t *c) { /* dns_configuration_free(dns_config_t *) */
    ga_t g = ga_of(c->gpr[3]);
    int i;
    pthread_mutex_lock(&g_blocks_lock);
    for (i = 0; i < 32; i++)
        if (g_blocks[i] && g_blocks[i] == g) {
            mem_free(g, BLK);
            g_blocks[i] = 0;
            break;
        }
    pthread_mutex_unlock(&g_blocks_lock);
    hook_skip(0);
}

/* ---- names from /etc/hosts ("localhost"): 10.6's libinfo found them through DirectoryService, which this macOS
   does not run, and its mdns module does not answer them either (getaddrinfo("localhost") -> EAI_NONAME,
   gethostbyname("localhost") NULL; a numeric host works). At the entry of getaddrinfo / gethostbyname /
   gethostbyname2 a name listed in this Mac's /etc/hosts is replaced with its address (IPv4 unless IPv6 is
   asked for), and the guest's own resolver goes on with the numeric host. PPCX_NO_HOSTSFILE=1: as before. ---- */

static int hosts_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_HOSTSFILE") ? 0 : 1;
    return v;
}

static int hosts_lookup(const char *name, int want6, char *out, size_t n) { /* 1: found, out = the address */
    FILE *f;
    char line[512];
    int found = 0;
    if (!name || !*name || strlen(name) > 255) return 0;
    {
        struct in6_addr a6;
        struct in_addr a4;
        if (inet_pton(AF_INET, name, &a4) == 1 || inet_pton(AF_INET6, name, &a6) == 1) return 0;
    }
    if (!(f = fopen("/etc/hosts", "r"))) return 0;
    while (fgets(line, sizeof line, f)) {
        char *p = strchr(line, '#'), *addr, *tok, *sv;
        int is6;
        if (p) *p = 0;
        if (!(addr = strtok_r(line, " \t\r\n", &sv))) continue;
        is6 = strchr(addr, ':') != 0;
        if (strchr(addr, '%')) continue; /* (a scoped address: fe80::1%lo0) */
        while ((tok = strtok_r(0, " \t\r\n", &sv)))
            if (!strcasecmp(tok, name)) {
                if (is6 == want6) {
                    snprintf(out, n, "%s", addr);
                    fclose(f);
                    return 1;
                }
                /* the other family, if nothing better */
                if (!found) {
                    snprintf(out, n, "%s", addr);
                    found = 1;
                }
            }
    }
    fclose(f);
    return found;
}

static u32 hosts_guest_string(const char *s) { /* a small ring of guest buffers (a lookup reads its name at once) */
    static u32 base;
    static unsigned next;
    u32 g;
    if (!base) base = (u32)mem_alloc(0x80000000u, 64 * 64, MEM_LOW);
    if (!base) return 0;
    g = base + 64 * (__atomic_fetch_add(&next, 1, __ATOMIC_RELAXED) % 64);
    mem_copyout(g, s, strlen(s) + 1);
    return g;
}

static __thread char t_last_dns_host[256];
static char g_last_dns_host[256];
static pthread_mutex_t g_dns_host_mu = PTHREAD_MUTEX_INITIALIZER;

static void dns_note_host(const char *name) {
    struct in_addr a4;
    struct in6_addr a6;
    if (!name || !*name || strlen(name) > 253) return;
    if (inet_pton(AF_INET, name, &a4) == 1 || inet_pton(AF_INET6, name, &a6) == 1) return;
    snprintf(t_last_dns_host, sizeof t_last_dns_host, "%s", name);
    pthread_mutex_lock(&g_dns_host_mu);
    snprintf(g_last_dns_host, sizeof g_last_dns_host, "%s", name);
    pthread_mutex_unlock(&g_dns_host_mu);
}

int dns_last_host(char *out, size_t n) {
    if (!out || !n) return 0;
    if (t_last_dns_host[0]) {
        snprintf(out, n, "%s", t_last_dns_host);
        return 1;
    }
    pthread_mutex_lock(&g_dns_host_mu);
    if (g_last_dns_host[0]) {
        snprintf(out, n, "%s", g_last_dns_host);
        pthread_mutex_unlock(&g_dns_host_mu);
        return 1;
    }
    pthread_mutex_unlock(&g_dns_host_mu);
    return 0;
}

/* ---- 10.5: libinfo resolved every name through DirectoryService (LI_DSLookupQuery) and had nothing else, so with no
   such service no name was found (EAI 11) and CFNetwork reported ECONNREFUSED for every address, numbers included.
   The lookups are answered by this Mac's: getaddrinfo, getnameinfo, gethostbyname/2/addr, getipnodebyname/addr and
   the asynchronous pairs CFHost uses. PPCX_NO_DNSNATIVE=1: as before. ---- */

int dns_native(void) {
    static int v = -1;
    /* (10.6 resolves itself, and its freehostent takes only its own) */
    if (v < 0) v = !getenv("PPCX_NO_DNSNATIVE") && guest_leopard();
    return v;
}

/* a name on the list; or network access blocked for the app: numbers and /etc/hosts only */
static int dns_blocked(const char *name) {
    int net_level(void);
    struct in_addr a4;
    struct in6_addr a6;
    char a[64];
    if (name_blocked(name)) return 1;
    if (net_level() < 2 || !name) return 0;
    return inet_pton(AF_INET, name, &a4) != 1 && inet_pton(AF_INET6, name, &a6) != 1 &&
           !hosts_lookup(name, 0, a, sizeof a);
}

static ga_t g_malloc(cpu_t *c, u32 n) {
    static u32 f;
    ga_t a[1] = {n}, g;
    if (!f) f = guest_sym("libSystem.B.dylib", "_malloc");
    g = guest_call(c, f, 1, a);
    return g && mem_mapped(g, n) ? g : 0;
}

static ga_t g_dup(cpu_t *c, const void *p, u32 n) {
    ga_t g = p ? g_malloc(c, n) : 0;
    if (g) mem_copyout(g, p, n);
    return g;
}

/* the answers as the guest's freeaddrinfo frees them: node, canonical name and address one block each */
static ga_t put_ai(cpu_t *c, const struct addrinfo *ai) {
    ga_t first = 0, prev = 0;
    for (; ai; ai = ai->ai_next) {
        ga_t g = g_malloc(c, 16 + 4 * WSZ);
        if (!g) break;
        st32(g, (u32)ai->ai_flags);
        st32(g + 4, (u32)ai->ai_family);
        st32(g + 8, (u32)ai->ai_socktype);
        st32(g + 12, (u32)ai->ai_protocol);
        /* (64-bit: padded) */
        stp(g + 16, 0);
        st32(g + 16, ai->ai_addrlen);
        stp(g + 16 + WSZ, ai->ai_canonname ? g_dup(c, ai->ai_canonname, (u32)strlen(ai->ai_canonname) + 1) : 0);
        stp(g + 16 + 2 * WSZ, g_dup(c, ai->ai_addr, ai->ai_addrlen));
        stp(g + 16 + 3 * WSZ, 0);
        if (prev)
            stp(prev + 16 + 3 * WSZ, g);
        else
            first = g;
        prev = g;
    }
    return first;
}

static const char *guest_string(ga_t a) {
    return a && mem_mapped(a, 1) ? (const char *)GPTR(a) : 0;
}

static struct addrinfo *get_hints(ga_t h, struct addrinfo *n) {
    if (!h || !mem_mapped(h, 16)) return 0;
    memset(n, 0, sizeof *n);
    n->ai_flags = (int)ld32(h);
    n->ai_family = (int)ld32(h + 4);
    n->ai_socktype = (int)ld32(h + 8);
    n->ai_protocol = (int)ld32(h + 12);
    return n;
}

static void nat_getaddrinfo(cpu_t *c) {
    struct addrinfo hn, *res = 0;
    ga_t out = ga_of(c->gpr[6]), g;
    int e;
    const char *nm = guest_string(ga_of(c->gpr[3]));
    if (nm) dns_note_host(nm);
    e = dns_blocked(nm) ? EAI_NONAME
                        : getaddrinfo(nm, guest_string(ga_of(c->gpr[4])), get_hints(ga_of(c->gpr[5]), &hn), &res);
    TR(1, "[dns] getaddrinfo(%s) -> %d\n", nm ? nm : "(null)", e);
    g = e ? 0 : put_ai(c, res);
    if (res) freeaddrinfo(res);
    if (out) stp(out, g);
    hook_skip((u32)e);
}

static void nat_getnameinfo(cpu_t *c) {
    char h[NI_MAXHOST] = "", s[NI_MAXSERV] = "";
    ga_t gh = ga_of(c->gpr[5]), gsv = ga_of(c->gpr[7]);
    int e;
    u32 hl = gh ? (u32)c->gpr[6] : 0, sl = gsv ? (u32)c->gpr[8] : 0;
    e = getnameinfo((const struct sockaddr *)GPTR(c->gpr[3]), (socklen_t)c->gpr[4], hl ? h : 0, hl ? sizeof h : 0,
        sl ? s : 0, sl ? sizeof s : 0, (int)c->gpr[9]);
    if (!e && ((hl && strlen(h) >= hl) || (sl && strlen(s) >= sl))) e = EAI_OVERFLOW;
    if (!e && hl) mem_copyout(gh, h, strlen(h) + 1);
    if (!e && sl) mem_copyout(gsv, s, strlen(s) + 1);
    hook_skip((u32)e);
}

/* a hostent, each part a block of its own (freehostent frees them so) */
static ga_t put_he(cpu_t *c, const struct hostent *h) {
    ga_t g = g_malloc(c, 2 * WSZ + 8 + WSZ);
    u32 n, k;
    ga_t a;
    if (!g) return 0;
    stp(g, h->h_name ? g_dup(c, h->h_name, (u32)strlen(h->h_name) + 1) : 0);
    for (n = 0; h->h_aliases && h->h_aliases[n]; n++);
    if ((a = g_malloc(c, WSZ * (n + 1)))) {
        for (k = 0; k < n; k++) stp(a + WSZ * k, g_dup(c, h->h_aliases[k], (u32)strlen(h->h_aliases[k]) + 1));
        stp(a + WSZ * n, 0);
    }
    stp(g + WSZ, a);
    st32(g + 2 * WSZ, (u32)h->h_addrtype);
    st32(g + 2 * WSZ + 4, (u32)h->h_length);
    for (n = 0; h->h_addr_list && h->h_addr_list[n]; n++);
    if ((a = g_malloc(c, WSZ * (n + 1)))) {
        for (k = 0; k < n; k++) stp(a + WSZ * k, g_dup(c, h->h_addr_list[k], (u32)h->h_length));
        stp(a + WSZ * n, 0);
    }
    stp(g + 2 * WSZ + 8, a);
    return g;
}

static void he_free(cpu_t *c, ga_t g) {
    static u32 f;
    ga_t a[1] = {g};
    if (!f) f = guest_sym("libSystem.B.dylib", "_freehostent");
    if (g && f) guest_call(c, f, 1, a);
}

/* gerr: getipnodeby...'s own error word, else h_errno and one answer a thread */
static void nat_host(cpu_t *c, struct hostent *h, int err, ga_t gerr) {
    static __thread ga_t t_last;
    static u32 gh;
    ga_t g = h ? put_he(c, h) : 0;
    if (gerr)
        st32(gerr, h ? 0 : (u32)err);
    else {
        if (!gh) gh = guest_sym("libSystem.B.dylib", "_h_errno");
        if (gh) st32(gh, h ? 0 : (u32)err);
        he_free(c, t_last);
        t_last = g;
    }
    hook_skip(g);
}

static void nat_byname(cpu_t *c, int af, int flags, ga_t gerr) {
    const char *nm = guest_string(ga_of(c->gpr[3]));
    int e = HOST_NOT_FOUND;
    struct hostent *h = 0;
    if (nm) dns_note_host(nm);
    if (nm && !dns_blocked(nm)) h = getipnodebyname(nm, af, flags, &e);
    TR(1, "[dns] gethostbyname(%s) -> %s\n", nm ? nm : "(null)", h ? h->h_name : "none");
    nat_host(c, h, e, gerr);
    if (h) freehostent(h);
}

static void nat_byaddr(cpu_t *c, ga_t gerr) {
    int e = HOST_NOT_FOUND;
    ga_t l = ga_of(c->gpr[4]);
    struct hostent *h =
        c->gpr[3] && mem_mapped(c->gpr[3], l) ? getipnodebyaddr(GPTR(c->gpr[3]), l, (int)c->gpr[5], &e) : 0;
    nat_host(c, h, e, gerr);
    if (h) freehostent(h);
}

void dns_fix_gethostbyaddr(cpu_t *c) {
    nat_byaddr(c, 0);
}

void dns_fix_getipnodebyaddr(cpu_t *c) {
    nat_byaddr(c, ga_of(c->gpr[6]));
}

void dns_fix_getipnodebyname(cpu_t *c) {
    nat_byname(c, (int)c->gpr[4], (int)c->gpr[5], ga_of(c->gpr[6]));
}

/* the asynchronous pairs: a thread looks the name up and then sends an empty message to the port _start gave; the app
   hands that message to _handle_reply, which calls the callback */
typedef struct areq {
    struct areq *next;
    mach_port_t port;
    int info, err, fl;
    char *name, *serv;
    int hashints;
    struct addrinfo hints, *res;
    struct sockaddr_storage sa;
    u32 salen;
    char h[NI_MAXHOST], s[NI_MAXSERV];
    u32 cb;
    ga_t ctx;
    int done, gone;
} areq;

static areq *g_areqs;
static pthread_mutex_t g_areqs_lock = PTHREAD_MUTEX_INITIALIZER;

static void areq_free(areq *q) {
    if (q->res) freeaddrinfo(q->res);
    free(q->name);
    free(q->serv);
    free(q);
}

static void *areq_thread(void *arg) {
    areq *q = arg;
    int gone;
    if (q->info)
        q->err = getnameinfo((struct sockaddr *)&q->sa, q->salen, q->h, sizeof q->h, q->s, sizeof q->s, q->fl);
    else
        q->err =
            dns_blocked(q->name) ? EAI_NONAME : getaddrinfo(q->name, q->serv, q->hashints ? &q->hints : 0, &q->res);
    pthread_mutex_lock(&g_areqs_lock);
    q->done = 1;
    gone = q->gone;
    if (!gone) {
        mach_msg_header_t m;
        memset(&m, 0, sizeof m);
        m.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
        m.msgh_size = sizeof m;
        m.msgh_remote_port = q->port;
        m.msgh_id = 50200;
        mach_msg(&m, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, 0, 1000, 0);
    }
    pthread_mutex_unlock(&g_areqs_lock);
    if (gone) areq_free(q);
    return 0;
}

/* off the list, its port gone (as libinfo did, before the callback) */
static areq *areq_take(mach_port_t p) {
    areq **pp, *q = 0;
    pthread_mutex_lock(&g_areqs_lock);
    for (pp = &g_areqs; *pp; pp = &(*pp)->next)
        if ((*pp)->port == p) {
            q = *pp;
            *pp = q->next;
            break;
        }
    if (q) mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
    pthread_mutex_unlock(&g_areqs_lock);
    return q;
}

/* getaddrinfo_async_start and getnameinfo_async_start: the lookup runs on a native thread; the guest gets a Mach
   port that says when it is done. */
static void areq_start(cpu_t *c, int info) {
    areq *q = calloc(1, sizeof *q);
    ga_t out = ga_of(c->gpr[3]);
    pthread_t t;
    if (!q || !out || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &q->port)) {
        free(q);
        hook_skip((u32)EAI_SYSTEM);
        return;
    }
    q->info = info;
    q->cb = c->gpr[7];
    q->ctx = ga_of(c->gpr[8]);
    if (info) {
        q->salen = (u32)c->gpr[5] < sizeof q->sa ? (u32)c->gpr[5] : (u32)sizeof q->sa;
        memcpy(&q->sa, GPTR(c->gpr[4]), q->salen);
        q->fl = (int)c->gpr[6];
    } else {
        const char *n = guest_string(ga_of(c->gpr[4])), *s = guest_string(ga_of(c->gpr[5]));
        if (n) {
            q->name = strdup(n);
            dns_note_host(n);
        }
        if (s) q->serv = strdup(s);
        q->hashints = get_hints(ga_of(c->gpr[6]), &q->hints) != 0;
    }
    pthread_mutex_lock(&g_areqs_lock);
    q->next = g_areqs;
    g_areqs = q;
    pthread_mutex_unlock(&g_areqs_lock);
    st32(out, q->port);
    TR(1, "[dns] async %s %s -> port %#x\n", info ? "getnameinfo" : "getaddrinfo", q->name ? q->name : "", q->port);
    if (pthread_create(&t, 0, areq_thread, q)) {
        areq_free(areq_take(q->port));
        hook_skip((u32)EAI_SYSTEM);
        return;
    }
    pthread_detach(t);
    hook_skip(0);
}

void dns_fix_async_reply(cpu_t *c) { /* (the message received on the port) */
    ga_t m = ga_of(c->gpr[3]);
    areq *q = m && mem_mapped(m, 24) ? areq_take(ld32(m + 12)) : 0;
    if (q && q->cb) {
        if (q->info) {
            ga_t a[4] = {(u32)q->err, q->err ? 0 : g_dup(c, q->h, (u32)strlen(q->h) + 1),
                q->err ? 0 : g_dup(c, q->s, (u32)strlen(q->s) + 1), q->ctx};
            guest_call(c, q->cb, 4, a);
        } else {
            ga_t a[3] = {(u32)q->err, q->err ? 0 : put_ai(c, q->res), q->ctx};
            guest_call(c, q->cb, 3, a);
        }
    }
    if (q) areq_free(q);
    hook_skip(0);
}

void dns_fix_async_cancel(cpu_t *c) {
    areq *q = areq_take((mach_port_t)c->gpr[3]);
    int done;
    if (q) {
        pthread_mutex_lock(&g_areqs_lock);
        done = q->done;
        q->gone = 1;
        pthread_mutex_unlock(&g_areqs_lock);
        if (done) areq_free(q);
    }
    hook_skip(0);
}

void dns_fix_getnameinfo_async(cpu_t *c) {
    areq_start(c, 1);
}

/* ---- OAH_BLOCKED_NAMES (blocked.h) for what doesn't come through dns_blocked: 10.6's own resolver, and in both
   systems the calls that ask DNS themselves ---- */
int dns_list_on(void) {
    const char *e = getenv("OAH_BLOCKED_NAMES");
    return e && *e;
}

static int refused(cpu_t *c, int r, ga_t ret) { /* 1: the name in register r is on the list; the call returns ret */
    const char *nm = guest_string(ga_of(c->gpr[r]));
    if (!name_blocked(nm)) return 0;
    TR(1, "[dns] %s refused (OAH_BLOCKED_NAMES)\n", nm);
    hook_skip(ret);
    return 1;
}

static int refused_h(cpu_t *c, int r, ga_t ret) { /* ... with h_errno */
    u32 g;
    if (!refused(c, r, ret)) return 0;
    if ((g = guest_sym("libSystem.B.dylib", "_h_errno"))) st32(g, HOST_NOT_FOUND);
    return 1;
}

void dns_fix_res_query(cpu_t *c) { /* res_query, res_search(name, class, type, answer, its length) */
    refused_h(c, 3, (u32)-1);
}

void dns_fix_queryrecord(cpu_t *c) { /* DNSServiceQueryRecord(&ref, flags, interface, name, ...) */
    refused(c, 6, (u32)-65538 /* kDNSServiceErr_NoSuchName */);
}

void dns_fix_dnsaddrinfo(cpu_t *c) { /* DNSServiceGetAddrInfo(&ref, flags, interface, protocol, name, ...) */
    refused(c, 7, (u32)-65538);
}

static void hosts_rewrite_r(cpu_t *c, int r, int want6) { /* the host name in register r */
    char a[64];
    u32 g;
    if (!c->gpr[r] || !mem_mapped(c->gpr[r], 1)) return;
    dns_note_host((const char *)GPTR(c->gpr[r]));
    if (!hosts_on()) return;
    if (hosts_lookup((const char *)GPTR(c->gpr[r]), want6, a, sizeof a) && (g = hosts_guest_string(a))) {
        TR(1, "[dns] %s: %s from /etc/hosts\n", (const char *)GPTR(c->gpr[r]), a);
        c->gpr[r] = g;
    }
}

static void hosts_rewrite(cpu_t *c, int want6) {
    hosts_rewrite_r(c, 3, want6);
}

/* getaddrinfo with AI_CANONNAME for a name rewritten to its /etc/hosts address: the answer's canonical name
   was NULL (the address has none); 10.6 gave the name ("localhost", tests/ppc/rdnsq). Kept per thread for the
   return. PPCX_NO_HOSTSCANON=1: as before. */
static __thread char t_gai_name[256];
static __thread ga_t t_gai_res;

static void gai_fix(cpu_t *c, int r) { /* (hostname, servname, hints) from register r */
    ga_t h = ga_of(c->gpr[r + 2]), before = ga_of(c->gpr[r]);
    int fam = h && mem_mapped(h, 12) ? (int)ld32(h + 4) : 0, st = h && mem_mapped(h, 12) ? (int)ld32(h + 8) : 0;
    t_gai_name[0] = 0;
    t_gai_res = 0;
    if (refused(c, r, (u32)EAI_NONAME)) {
        /* (no answers: SystemConfiguration frees what is there) */
        if (r == 3 && ga_of(c->gpr[6])) stp(ga_of(c->gpr[6]), 0);
        return;
    }
    if (r == 3 && before && mem_mapped(before, 1) && h && mem_mapped(h, 4) && (ld32(h) & 2 /* AI_CANONNAME */)) {
        snprintf(t_gai_name, sizeof t_gai_name, "%s", (const char *)GPTR(before));
        t_gai_res = ga_of(c->gpr[6]);
    }
    hosts_rewrite_r(c, r, fam == 30 /* AF_INET6 on 10.6 */);
    if (ga_of(c->gpr[r]) == before) t_gai_name[0] = 0; /* (not rewritten: the resolver's own canonical name) */
    /* a service name ("http"): libinfo looked it up in DirectoryService too (EAI_NONAME); this Mac's port number
       instead. Not with AI_NUMERICSERV (0x1000) in the hints: then a name is refused, as on 10.6 (tests/ppc/netq2). */
    if (hosts_on() && c->gpr[r + 1] && mem_mapped(c->gpr[r + 1], 1) && !(h && mem_mapped(h, 4) && (ld32(h) & 0x1000))) {
        const char *sv = (const char *)GPTR(c->gpr[r + 1]);
        struct servent *se;
        char num[16];
        u32 g;
        if (*sv && strspn(sv, "0123456789") != strlen(sv) && strlen(sv) < 64 &&
            (se = getservbyname(sv, st == 2 /* SOCK_DGRAM */ ? "udp" : "tcp")) &&
            (snprintf(num, sizeof num, "%d", ntohs((u16)se->s_port)), g = hosts_guest_string(num))) {
            TR(1, "[dns] service %s: %s\n", sv, num);
            c->gpr[r + 1] = g;
        }
    }
}

void dns_fix_getaddrinfo(cpu_t *c) {
    if (dns_native())
        nat_getaddrinfo(c);
    else
        gai_fix(c, 3);
}

/* r3: the result; *res's first addrinfo: ai_canonname at +20 (64-bit: +24) */
void dns_ret_getaddrinfo(cpu_t *c, ga_t a0) {
    static u32 fmalloc;
    ga_t res, ai, g;
    u32 n;
    ga_t a[1];
    (void)a0;
    if (!t_gai_name[0] || c->gpr[3] || getenv("PPCX_NO_HOSTSCANON")) {
        t_gai_name[0] = 0;
        return;
    }
    res = t_gai_res;
    if (res && mem_mapped(res, WSZ) && (ai = ldp(res)) && mem_mapped(ai, 16 + 4 * WSZ) && !ldp(ai + 16 + WSZ)) {
        if (!fmalloc) fmalloc = guest_sym("libSystem.B.dylib", "_malloc");
        n = (u32)strlen(t_gai_name) + 1;
        a[0] = n;
        if (fmalloc && (g = guest_call(c, fmalloc, 1, a)) && mem_mapped(g, n)) {
            mem_copyout(g, t_gai_name, n);
            stp(ai + 16 + WSZ, g);
        }
        c->gpr[3] = 0; /* (guest_call left its result in r3) */
    }
    t_gai_name[0] = 0;
}

/* getaddrinfo_async_start(&port, hostname, servname, hints, callback, context): CFHost and CFNetwork's
   streams resolve this way; "localhost" and the other /etc/hosts names failed (no DirectoryService) -
   CFHostStartInfoResolution said no (tests/ppc/netq3) */
void dns_fix_getaddrinfo_async(cpu_t *c) {
    if (dns_native())
        areq_start(c, 0);
    else
        gai_fix(c, 4);
}

/* getnameinfo(sa, salen, host, hostlen, serv, servlen, flags): the service came back as a number (no DirectoryService);
   unless NI_NUMERICSERV (8) was asked for, this Mac's name for the port. */
static __thread ga_t t_getnameinfo_args[4];

void dns_fix_getnameinfo(cpu_t *c) {
    t_getnameinfo_args[0] = 0;
    if (dns_native()) {
        nat_getnameinfo(c);
        return;
    }
    t_getnameinfo_args[0] = ga_of(c->gpr[3]);
    t_getnameinfo_args[1] = ga_of(c->gpr[7]);
    t_getnameinfo_args[2] = ga_of(c->gpr[8]);
    t_getnameinfo_args[3] = ga_of(c->gpr[9]);
}

void dns_ret_getnameinfo(cpu_t *c, ga_t a0) {
    ga_t sa = t_getnameinfo_args[0], sv = t_getnameinfo_args[1], svl = t_getnameinfo_args[2];
    u32 fl = t_getnameinfo_args[3];
    struct servent *se;
    (void)a0;
    if (!hosts_on() || c->gpr[3] || !sa || !sv || !svl || (fl & 8) || !mem_mapped(sa, 4) || !mem_mapped(sv, svl))
        return;
    {
        const char *cur = (const char *)GPTR(sv);
        u16 port = (u16)(ld8(sa + 2) << 8 | ld8(sa + 3));
        if (!*cur || strspn(cur, "0123456789") != strlen(cur)) return; /* (already a name) */
        if ((se = getservbyport((int)htons(port), (fl & 0x10) ? "udp" : "tcp")) && strlen(se->s_name) < svl)
            mem_copyout(sv, se->s_name, strlen(se->s_name) + 1);
    }
}

void dns_fix_gethostbyname(cpu_t *c) {
    if (dns_native())
        nat_byname(c, AF_INET, 0, 0);
    else if (!refused_h(c, 3, 0))
        hosts_rewrite(c, 0);
}

void dns_fix_gethostbyname2(cpu_t *c) {
    if (dns_native())
        nat_byname(c, (int)c->gpr[4], 0, 0);
    else if (!refused_h(c, 3, 0))
        hosts_rewrite(c, (int)c->gpr[4] == 30);
}
