/* bridge.c - guest library functions answered with the host's own (ppcx's counterpart of liboah's
   bridges). When dyld maps a library named here, each listed entry point is overwritten in the
   guest's private copy with a host call and a blr; the handler reads the PowerPC arguments (r3..,
   f1..) and leaves the result in r3 (r4) or f1. Guest pointers are guest addresses (G()), and
   structures the guest reads are written in its layout (big-endian, 32-bit pointers).

   The services behind these functions changed under the 10.6 userland (notifyd's MIG protocol,
   DirectoryService, dirhelper ...), so the guest's own code cannot do them on this macOS. */
#include "ppcx.h"
#include <ifaddrs.h>
#include <net/if.h>
#include <IOKit/IOKitLib.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#include <grp.h>
#include <notify.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <mach/mach.h>
#include <sys/mount.h>
#include <sys/attr.h>
#include <limits.h>
#include <dlfcn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/AuthSession.h>
#include <libproc.h>
#include <membership.h>

#define BR_BASE 0x2000u
#define R(n) (c->gpr[n])
#define GS(n) ((const char *)GPTR(c->gpr[n])) /* a guest C string argument */

static void put32(ga_t ga, u32 v) {
    if (ga) st32(ga, v);
}

/* (a pointer) */
static void putp(ga_t ga, ga_t p) {
    if (ga) stp(ga, p);
}

/* guest memory for a function's static result (getpwnam and the like) */
static u32 gstatic(u32 *cell, u32 size) {
    if (!*cell) *cell = (u32)mem_alloc(0x80000000u, size, MEM_LOW);
    return *cell;
}

/* copy a string into a guest pool [*pool, end); its guest address or 0. No room: *pool past end from then on */
static ga_t gstrdup(ga_t *pool, ga_t end, const char *s) {
    u32 n;
    ga_t d;
    if (!s) return 0;
    n = (u32)strlen(s) + 1;
    if (*pool > end || n > end - *pool) {
        *pool = end + 1;
        return 0;
    }
    d = *pool;
    mem_copyout(d, s, n);
    *pool += n;
    return d;
}

/* ---- libnotify: the 10.6 client speaks notifyd's old MIG protocol, which today's notifyd does
   not accept; the public calls go to the host's libnotify. Tokens, ports and descriptors are the
   host's, valid in the guest. ---- */
static void br_notify_post(cpu_t *c) {
    R(3) = notify_post(GS(3));
}

static void br_notify_register_check(cpu_t *c) {
    int t = -1;
    u32 s = notify_register_check(GS(3), &t);
    if (!s) put32(ga_of(R(4)), (u32)t);
    R(3) = s;
}

static void br_notify_register_signal(cpu_t *c) {
    int t = -1;
    u32 s = notify_register_signal(GS(3), (int)R(4), &t);
    if (!s) put32(ga_of(R(5)), (u32)t);
    R(3) = s;
}

/* (name, mach_port_t *inout, flags, int *token): NOTIFY_REUSE reads *inout */
static void br_notify_register_mach_port(cpu_t *c) {
    mach_port_t p = R(4) ? ld32(R(4)) : 0;
    int t = -1;
    u32 s = notify_register_mach_port(GS(3), &p, (int)R(5), &t);
    if (!s) {
        put32(ga_of(R(4)), p);
        put32(ga_of(R(6)), (u32)t);
    }
    R(3) = s;
}

static void br_notify_register_file_descriptor(cpu_t *c) {
    int fd = R(4) ? (int)ld32(R(4)) : -1, t = -1;
    u32 s = notify_register_file_descriptor(GS(3), &fd, (int)R(5), &t);
    if (!s) {
        put32(ga_of(R(4)), (u32)fd);
        put32(ga_of(R(6)), (u32)t);
    }
    R(3) = s;
}

/* notify_register_dispatch(name, int *token, queue, block): the host registers a Mach port (its names are the
   guest's), and a guest dispatch source on that port, on the guest's queue, calls the block with the token. The
   source's handler is the hooked notify_resume, told apart by its context (ND_MAGIC first). 10.6's CFTimeZone and
   printing register so for com.apple.system.timezone and com.apple.printerPrefsChange: the call failed, and they
   never heard of a change. tests/ppc/ndq. PPCX_NO_NOTIFYDISPATCH=1: NOTIFY_STATUS_FAILED, as before. */
#define ND_MAGIC 0x4e445350u /* 'NDSP' */

static struct {
    int tok;
    ga_t src, ctx;
    u32 blk;
    mach_port_t port;
} g_notify_sources[64];

static pthread_mutex_t g_nd_mu = PTHREAD_MUTEX_INITIALIZER;

static u32 nd_sym(const char *n) {
    return guest_sym("libSystem.B.dylib", n);
}

/* notify_register_dispatch(name, &token, queue, block): a native registration with a Mach port, and a guest
   dispatch source on that port that calls the block. */
static void br_notify_register_dispatch(cpu_t *c) {
    static u32 ftype, fcreate, fsetctx, fsethandler, fresume, fcopy, fmalloc, tramp;
    ga_t tokp = ga_of(R(4)), q = ga_of(R(5)), blk = ga_of(R(6)), a[4], ctx, src;
    u32 cb;
    mach_port_t port = MACH_PORT_NULL;
    int tok = -1, k;
    u32 st;
    if (!fcreate) {
        ftype = nd_sym("__dispatch_source_type_mach_recv");
        fcreate = nd_sym("_dispatch_source_create");
        fsetctx = nd_sym("_dispatch_set_context");
        fsethandler = nd_sym("_dispatch_source_set_event_handler_f");
        fresume = nd_sym("_dispatch_resume");
        fcopy = nd_sym("__Block_copy");
        fmalloc = nd_sym("_malloc");
        tramp = nd_sym("_notify_resume");
    }
    if (getenv("PPCX_NO_NOTIFYDISPATCH") || !ftype || !fcreate || !fsetctx || !fsethandler || !fresume || !fcopy ||
        !fmalloc || !tramp || !blk || !q) {
        put32(tokp, 0xffffffffu);
        fprintf(stderr, "ppcx: notify_register_dispatch(\"%s\") not bridged\n", GS(3));
        R(3) = NOTIFY_STATUS_FAILED;
        return;
    }
    if ((st = notify_register_mach_port(GS(3), &port, 0, &tok))) {
        put32(tokp, 0xffffffffu);
        R(3) = st;
        return;
    }
    a[0] = blk;
    cb = guest_call(c, fcopy, 1, a);
    a[0] = 16;
    ctx = guest_call(c, fmalloc, 1, a);
    if (!cb || !ctx) {
        notify_cancel(tok);
        put32(tokp, 0xffffffffu);
        R(3) = NOTIFY_STATUS_FAILED;
        return;
    }
    st32(ctx, ND_MAGIC);
    st32(ctx + 4, (u32)tok);
    st32(ctx + 8, cb);
    st32(ctx + 12, (u32)port);
    a[0] = ftype;
    a[1] = (u32)port;
    a[2] = 0;
    a[3] = q;
    src = guest_call(c, fcreate, 4, a);
    if (!src) {
        notify_cancel(tok);
        put32(tokp, 0xffffffffu);
        R(3) = NOTIFY_STATUS_FAILED;
        return;
    }
    a[0] = src;
    a[1] = ctx;
    guest_call(c, fsetctx, 2, a);
    a[0] = src;
    a[1] = tramp;
    guest_call(c, fsethandler, 2, a);
    a[0] = src;
    guest_call(c, fresume, 1, a);
    pthread_mutex_lock(&g_nd_mu);
    for (k = 0; k < 64 && g_notify_sources[k].src; k++);
    if (k < 64) {
        g_notify_sources[k].tok = tok;
        g_notify_sources[k].src = src;
        g_notify_sources[k].ctx = ctx;
        g_notify_sources[k].blk = cb;
        g_notify_sources[k].port = port;
    }
    pthread_mutex_unlock(&g_nd_mu);
    TR(1, "[notify] %s: dispatch on queue %08llx, token %d, port %#x\n", GS(3), (u64)q, tok, port);
    put32(tokp, (u32)tok);
    R(3) = NOTIFY_STATUS_OK;
}

/* the dispatch source's handler (context): take the notification's message, then the block (block, token) */
static int nd_fire(cpu_t *c, ga_t ctx) {
    struct {
        mach_msg_header_t h;
        char pad[256];
    } m;

    u32 blk, inv;
    ga_t a[2];
    int tok;
    if (!ctx || !mem_mapped(ctx, 16) || ld32(ctx) != ND_MAGIC) return 0;
    tok = (int)ld32(ctx + 4);
    blk = ld32(ctx + 8);
    while (mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m, (mach_port_t)ld32(ctx + 12), 0,
               MACH_PORT_NULL) == MACH_MSG_SUCCESS);
    if (blk && mem_mapped(blk, 16) && (inv = ld32(blk + 12))) {
        a[0] = blk;
        a[1] = (u32)tok;
        guest_call(c, inv, 2, a);
    }
    return 1;
}

static void br_notify_check(cpu_t *c) {
    int v = 0;
    u32 s = notify_check((int)R(3), &v);
    put32(ga_of(R(4)), (u32)v);
    R(3) = s;
}

static void br_notify_cancel(cpu_t *c) {
    int tok = (int)R(3), k;
    ga_t src = 0;
    u32 sv = R(3);
    pthread_mutex_lock(&g_nd_mu);
    for (k = 0; k < 64; k++)
        if (g_notify_sources[k].src && g_notify_sources[k].tok == tok) {
            src = g_notify_sources[k].src;
            st32(g_notify_sources[k].ctx, 0);
            g_notify_sources[k].src = 0;
            break;
        }
    pthread_mutex_unlock(&g_nd_mu);
    if (src) {
        static u32 fcancel;
        ga_t a[1] = {src};
        if (!fcancel) fcancel = nd_sym("_dispatch_source_cancel");
        if (fcancel) guest_call(c, fcancel, 1, a);
    }
    R(3) = notify_cancel((int)sv);
}

static void br_notify_suspend(cpu_t *c) {
    R(3) = notify_suspend((int)R(3));
}

static void br_notify_resume(cpu_t *c) {
    if (nd_fire(c, ga_of(R(3)))) {
        R(3) = 0;
        return;
    }
    R(3) = notify_resume((int)R(3));
}

static void br_notify_get_state(cpu_t *c) {
    uint64_t st = 0;
    u32 s = notify_get_state((int)R(3), &st);
    if (R(4)) st64(R(4), st);
    R(3) = s;
}

/* (token, u64: 32-bit in r4:r5) */
static void br_notify_set_state(cpu_t *c) {
    R(3) = notify_set_state((int)R(3), WSZ == 8 ? (u64)R(4) : (u64)R(4) << 32 | (u32)R(5));
}

extern uint32_t notify_monitor_file(int, char *, int);

static void br_notify_monitor_file(cpu_t *c) {
    char p[2048];
    R(3) = notify_monitor_file((int)R(3), (char *)sys_path(GS(4), p, sizeof p), (int)R(5));
}

static void br_notify_peek(cpu_t *c) {
    extern uint32_t notify_peek(int, uint32_t *);
    uint32_t v = 0, s = notify_peek((int)R(3), &v);
    put32(ga_of(R(4)), v);
    R(3) = s;
}

static void br_notify_unsupported(cpu_t *c) {
    R(3) = NOTIFY_STATUS_FAILED;
}

/* ---- confstr: 10.6 asks launchd's dirhelper (gone) for the per-user folders ---- */
static void br_confstr(cpu_t *c) {
    char b[1024 + 32];
    size_t n = confstr((int)R(3), b, 1024);
    /* Leopard's CarbonCore and HIToolbox keep com.apple.IntlDataCache* (script and keyboard layout data) in the user's
       cache folder in another form than 10.6's, under the same names: after a program of the 10.6 subsystem had written
       them, most Leopard programs ran into endless recursion or a wild pointer at their start. Leopard's go into a
       folder of their own. */
    if (R(3) == _CS_DARWIN_USER_CACHE_DIR && n > 1 && n < 1000 && guest_leopard()) {
        strcat(b, "org.behistun.leopard/");
        if (mkdir(b, 0700) && errno != EEXIST) b[n - 1] = 0;
        n = strlen(b) + 1;
    }
    /* 10.6's font server keeps com.apple.FontRegistry/fontregistry.user there, as this Mac's does: it
       put its own file in place of the one macOS had open, and macOS's -wal beside it made that one malformed (GitHub
       issue 13; fontcache.c puts such a file right). Its libraries alone get a folder of their own: some thirty others
       ask for this one (Launch Services, Security, WebKit...), and nothing changes for them. */
    if (R(3) == _CS_DARWIN_USER_CACHE_DIR && n > 1 && n < 1000 && !guest_leopard() && !guest_tiger()) {
        char w[128];
        sys_where((u32)c->lr, w, sizeof w);
        if (!strncmp(w, "libATSServer.", 13) || !strncmp(w, "libFontRegistry", 15)) {
            strcat(b, "org.behistun.snowleopard/");
            mkdir(b, 0700); /* (failed: no font cache, sooner than macOS's) */
            n = strlen(b) + 1;
        }
    }
    if (n && R(4) && R(5)) {
        size_t m = n < R(5) ? n : R(5);
        mem_copyout(R(4), b, m);
        st8(R(4) + ga_of(m) - 1, 0);
    }
    R(3) = ga_of(n);
}

/* ---- IONetworkOpen, ...GetDataHandle, ...ReadData, ...Close: today's network drivers have no such client (e00002c7,
   and 10.5's Network Utility left at its start). The connection is the interface's own registry entry; its counters
   (IONetworkStats: packets in, errors, packets out, errors, collisions) are the ones getifaddrs tells. Other data:
   none. ---- */
void ionet_open(cpu_t *c) {
    u32 o = R(3);
    ga_t out = ga_of(R(4));
    if (!o || !out) {
        hook_skip(0xe00002c2u);
        return;
    }
    mach_port_mod_refs(mach_task_self(), o, MACH_PORT_RIGHT_SEND, 1);
    st32(out, o);
    hook_skip(0);
}

void ionet_close(cpu_t *c) {
    mach_port_deallocate(mach_task_self(), R(3));
    hook_skip(0);
}

void ionet_handle(cpu_t *c) {
    const char *n = R(4) ? (const char *)GPTR(R(4)) : "";
    int st = !strcmp(n, "IONetworkStatsKey");
    if (st && R(5)) st32(R(5), 1);
    hook_skip(st && R(5) ? 0 : 0xe00002f0u /* kIOReturnNotFound */);
}

/* IONetworkReadData for a network interface's packet and error counts, taken from getifaddrs. */
void ionet_read(cpu_t *c) {
    CFStringRef bn = IORegistryEntryCreateCFProperty(R(3), CFSTR("BSD Name"), 0, 0);
    char n[32] = "";
    struct ifaddrs *l = 0, *p;
    u32 v[5] = {0}, i;
    if (bn) {
        CFStringGetCString(bn, n, sizeof n, kCFStringEncodingUTF8);
        CFRelease(bn);
    }
    if (R(4) != 1 || !R(5) || !R(6) || ld32(R(6)) < sizeof v || !*n) {
        hook_skip(0xe00002c2u);
        return;
    }
    if (!getifaddrs(&l))
        for (p = l; p; p = p->ifa_next)
            if (p->ifa_addr && p->ifa_addr->sa_family == AF_LINK && !strcmp(p->ifa_name, n) && p->ifa_data) {
                const struct if_data *d = p->ifa_data;
                v[0] = d->ifi_ipackets;
                v[1] = d->ifi_ierrors;
                v[2] = d->ifi_opackets;
                v[3] = d->ifi_oerrors;
                v[4] = d->ifi_collisions;
            }
    if (l) freeifaddrs(l);
    for (i = 0; i < 5; i++) st32(R(5) + 4 * i, v[i]);
    st32(R(6), sizeof v);
    hook_skip(0);
}

/* ---- the system log's files: today's syslogd writes the same format as 10.5's but for one byte put into the header
   (the filter mask, at 0x24): the last record's place, after it, was read shifted, and a program reading backwards
   (10.5's Console) took what is there for a message and crashed. After asl_file_open_read(path, asl_file_t **) the
   place is put right if a record is there and none where the guest looks. ---- */
static __thread ga_t t_asl[2];

void asl_fix_open(cpu_t *c) {
    t_asl[0] = ga_of(R(3));
    t_asl[1] = ga_of(R(4));
}

static int asl_rec(int fd, u64 at) {
    u8 b[14];
    return at >= 0x50 && at < 1ull << 40 && pread(fd, b, 14, (off_t)at) == 14 && !b[0] && !b[1] && !b[2] && !b[3] &&
           !b[6] && !b[7];
}

void asl_ret_open(cpu_t *c, ga_t r) {
    char p[1024];
    u8 h[0x2d];
    ga_t s;
    u32 f = O64(0x18, 0x20);
    u64 was = 0, last = 0;
    int fd, k;
    if (R(3) || !t_asl[0] || !t_asl[1] || !(s = ldp(t_asl[1])) || !mem_mapped(s, 0x30)) return;
    if (mem_strlen(t_asl[0]) >= sizeof p) return;
    strcpy(p, (const char *)GPTR(t_asl[0]));
    if ((fd = open(p, O_RDONLY | O_CLOEXEC)) < 0) return;
    if (pread(fd, h, sizeof h, 0) == (ssize_t)sizeof h && !memcmp(h, "ASL DB", 6)) {
        for (k = 0; k < 8; k++) {
            was = was << 8 | h[0x24 + k];
            last = last << 8 | h[0x25 + k];
        }
        if (last && ld64(s + f) == was && asl_rec(fd, last) && !asl_rec(fd, was)) st64(s + f, last);
    }
    close(fd);
}

/* ---- the user and group database: the guest asks DirectoryService (libinfo_v1 MIG), which
   macOS no longer runs. struct passwd / group in the 32-bit layout: 10 and 4 words. ---- */
static int put_pw(const struct passwd *p, ga_t gpw, ga_t buf, ga_t bsz) {
    ga_t q = buf, end = buf + bsz;
    u32 v[10];
    int i;
    if (WSZ == 8) { /* the two times are 8 bytes, after the ids */
        static const u8 at[7] = {0, 8, 32, 40, 48, 56};
        const char *s[6] = {p->pw_name, p->pw_passwd, p->pw_class, p->pw_gecos, p->pw_dir, p->pw_shell};
        for (i = 0; i < 6; i++) { stp(gpw + at[i], gstrdup(&q, end, s[i])); }
        if (q > end) return ERANGE;
        st32(gpw + 16, p->pw_uid);
        st32(gpw + 20, p->pw_gid);
        st64(gpw + 24, (u64)p->pw_change);
        st64(gpw + 64, (u64)p->pw_expire);
        return 0;
    }
    v[0] = gstrdup(&q, end, p->pw_name);
    v[1] = gstrdup(&q, end, p->pw_passwd);
    v[2] = p->pw_uid;
    v[3] = p->pw_gid;
    v[4] = (u32)p->pw_change;
    v[5] = gstrdup(&q, end, p->pw_class);
    v[6] = gstrdup(&q, end, p->pw_gecos);
    v[7] = gstrdup(&q, end, p->pw_dir);
    v[8] = gstrdup(&q, end, p->pw_shell);
    v[9] = (u32)p->pw_expire;
    if (q > end) return ERANGE; /* (the caller asks again with a larger buffer) */
    for (i = 0; i < 10; i++) st32(gpw + 4 * (u32)i, v[i]);
    return 0;
}

static int put_gr(const struct group *g, ga_t ggr, ga_t buf, ga_t bsz) {
    u32 nm = 0, i;
    ga_t q, end = buf + bsz, mem;
    while (g->gr_mem && g->gr_mem[nm]) nm++;
    if ((nm + 1) * WSZ > bsz) return ERANGE;
    mem = buf;
    q = buf + (nm + 1) * WSZ;
    for (i = 0; i < nm; i++) stp(mem + WSZ * i, gstrdup(&q, end, g->gr_mem[i]));
    stp(mem + WSZ * nm, 0);
    stp(ggr, gstrdup(&q, end, g->gr_name));
    stp(ggr + WSZ, gstrdup(&q, end, g->gr_passwd));
    st32(ggr + 2 * WSZ, g->gr_gid);
    stp(ggr + 3 * WSZ, mem);
    if (q > end) return ERANGE;
    return 0;
}

static u32 g_passwd_static, g_group_static;

/* ---- services and protocols: 10.6's libinfo asked DirectoryService for /etc/services and /etc/protocols
   (getservbyname("http", "tcp") was NULL, getnameinfo gave "80" for the service); the host's answers, in the
   32-bit layouts: servent (name, aliases, port, proto), protoent (name, aliases, proto). A port travels in
   network order: on PowerPC that is the number itself. ---- */
static u32 g_serv_static, g_proto_static;

static ga_t put_aliases(ga_t *q, u32 end, char **al) {
    u32 n = 0, i;
    ga_t arr;
    while (al && al[n] && n < 64) n++;
    arr = (*q + WSZ - 1) & ~(ga_t)(WSZ - 1);
    if (arr + WSZ * (n + 1) > end) return 0;
    *q = arr + WSZ * (n + 1);
    for (i = 0; i < n; i++) stp(arr + WSZ * i, gstrdup(q, end, al[i]));
    stp(arr + WSZ * n, 0);
    return arr;
}

static u32 put_serv(const struct servent *se) {
    u32 s = gstatic(&g_serv_static, 4096);
    ga_t q;
    u32 end;
    if (!se || !s) return 0;
    q = s + 4 * WSZ;
    end = s + 4096;
    stp(s, gstrdup(&q, end, se->s_name));
    stp(s + WSZ, put_aliases(&q, end, se->s_aliases));
    st32(s + 2 * WSZ, (u32)ntohs((u16)se->s_port));
    stp(s + 3 * WSZ, gstrdup(&q, end, se->s_proto));
    return s;
}

static void br_getservbyname(cpu_t *c) {
    R(3) = put_serv(getservbyname(GS(3), R(4) ? GS(4) : 0));
}

static void br_getservbyport(cpu_t *c) {
    R(3) = put_serv(getservbyport((int)htons((u16)R(3)), R(4) ? GS(4) : 0));
}

static u32 put_proto(const struct protoent *pe) {
    u32 s = gstatic(&g_proto_static, 2048);
    ga_t q;
    u32 end;
    if (!pe || !s) return 0;
    q = s + 3 * WSZ;
    end = s + 2048;
    stp(s, gstrdup(&q, end, pe->p_name));
    stp(s + WSZ, put_aliases(&q, end, pe->p_aliases));
    st32(s + 2 * WSZ, (u32)pe->p_proto);
    return s;
}

static void br_getprotobyname(cpu_t *c) {
    R(3) = put_proto(getprotobyname(GS(3)));
}

static void br_getprotobynumber(cpu_t *c) {
    R(3) = put_proto(getprotobynumber((int)R(3)));
}

static void br_getpw(cpu_t *c, int byname) {
    struct passwd *p = byname ? getpwnam(GS(3)) : getpwuid((uid_t)R(3));
    u32 s = gstatic(&g_passwd_static, 8192);
    R(3) = (p && s && !put_pw(p, s, s + 80, 8192 - 80)) ? s : 0;
}

static void br_getpwnam(cpu_t *c) {
    br_getpw(c, 1);
}

static void br_getpwuid(cpu_t *c) {
    br_getpw(c, 0);
}

/* (key, struct passwd *pwd, char *buf, size_t size, struct passwd **result) */
static void br_getpw_r(cpu_t *c, int byname) {
    struct passwd pw, *p = 0;
    char tmp[4096];
    int err;
    err = byname ? getpwnam_r(GS(3), &pw, tmp, sizeof tmp, &p) : getpwuid_r((uid_t)R(3), &pw, tmp, sizeof tmp, &p);
    if (!err && p) err = put_pw(p, ga_of(R(4)), ga_of(R(5)), ga_of(R(6)));
    putp(ga_of(R(7)), (!err && p) ? ga_of(R(4)) : 0);
    R(3) = (u32)err;
}

static void br_getpwnam_r(cpu_t *c) {
    br_getpw_r(c, 1);
}

static void br_getpwuid_r(cpu_t *c) {
    br_getpw_r(c, 0);
}

static void br_getgr(cpu_t *c, int byname) {
    struct group *g = byname ? getgrnam(GS(3)) : getgrgid((gid_t)R(3));
    u32 s = gstatic(&g_group_static, 32768);
    R(3) = (g && s && !put_gr(g, s, s + 64, 32768 - 64)) ? s : 0;
}

static void br_getgrnam(cpu_t *c) {
    br_getgr(c, 1);
}

static void br_getgrgid(cpu_t *c) {
    br_getgr(c, 0);
}

static void br_getgr_r(cpu_t *c, int byname) {
    struct group gr, *g = 0;
    char tmp[16384];
    int err;
    err = byname ? getgrnam_r(GS(3), &gr, tmp, sizeof tmp, &g) : getgrgid_r((gid_t)R(3), &gr, tmp, sizeof tmp, &g);
    if (!err && g) err = put_gr(g, ga_of(R(4)), ga_of(R(5)), ga_of(R(6)));
    putp(ga_of(R(7)), (!err && g) ? ga_of(R(4)) : 0);
    R(3) = (u32)err;
}

/* getgrouplist_2(name, basegid, gid_t **groups) -> count: libinfo asks the membership service, which does not
   answer the guest (Snow Leopard's Python takes os.getgroups() from it: EINVAL). The list is the guest's
   malloc'd array, as there. getgrouplist(name, basegid, int *groups, int *ngroups) likewise. */
extern int32_t getgrouplist_2(const char *, gid_t, gid_t **);

static void br_getgrouplist_2(cpu_t *c) {
    gid_t *g = 0;
    int32_t n = getgrouplist_2(GS(3), (gid_t)R(4), &g), k;
    u32 fn = guest_sym("libSystem.B.dylib", "_malloc");
    ga_t a, sz;
    if (n < 0 || !fn) {
        free(g);
        R(3) = (u32)-1;
        return;
    }
    sz = (u32)(n ? n : 1) * 4;
    a = guest_call(c, fn, 1, &sz);
    if (!a) {
        free(g);
        R(3) = (u32)-1;
        return;
    }
    for (k = 0; k < n; k++) st32(a + 4 * (u32)k, (u32)g[k]);
    free(g);
    putp(ga_of(R(5)), a);
    R(3) = (u32)n;
}

static void br_getgrouplist(cpu_t *c) {
    int cap = R(6) ? (int)ld32(R(6)) : 0, n = cap < 0 ? 0 : cap > 4096 ? 4096 : cap, k, r;
    int g[4096];
    r = getgrouplist(GS(3), (int)R(4), g, &n);
    if (R(5))
        for (k = 0; k < n && k < cap; k++) st32(R(5) + 4 * (u32)k, (u32)g[k]);
    if (R(6)) st32(R(6), (u32)n);
    R(3) = (u32)r;
}

static void br_getgrnam_r(cpu_t *c) {
    br_getgr_r(c, 1);
}

static void br_getgrgid_r(cpu_t *c) {
    br_getgr_r(c, 0);
}

/* ---- FSGetVolumeInfo(volume, index, *actual, which, *info, *name, *root) ----
   The 10.6 CarbonCore builds its volume list from coreservicesd, which macOS's daemon does not
   answer (every index lookup: nsvErr). The list comes from the mount table (getfsstat, browsable
   mounts, "/" first); refnums and root FSRefs from the guest's own FSPathMakeRef/FSGetCatalogInfo,
   so they match the rest of its File Manager. From liboah (oah_fs_get_volume_info). */
static u32 g_mnt_gen;

static struct {
    char path[MNAMELEN];
    short vref;
    u8 ref[80];
    u32 gen;
} g_vref[64];

/* The kernel's mount and unmount notifications count too: the same disk image detached and attached again between
   two lookups gives the same mount table (path and fsid), so the vRefNum cached for its path was the old mount's -
   the File Manager had given the new one another - and FSGetVolumeInfo of the new vRefNum said nsvErr. NSWorkspace
   then posted no did-mount for the second mount of a volume (nor the did-unmount after it): tests/goldengate/
   wsmount.sh. PPCX_NO_MNTNOTIFYGEN=1: the table alone, as before. */

static int mount_notified(void) {
    static int tok[2] = {-1, -1}, inited;
    int i, ch = 0, any = 0;
    if (!inited) {
        inited = 1;
        if (getenv("PPCX_NO_MNTNOTIFYGEN")) return 0;
        if (notify_register_check("com.apple.system.kernel.mount", &tok[0]) != NOTIFY_STATUS_OK) tok[0] = -1;
        if (notify_register_check("com.apple.system.kernel.unmount", &tok[1]) != NOTIFY_STATUS_OK) tok[1] = -1;
    }
    for (i = 0; i < 2; i++)
        if (tok[i] >= 0 && notify_check(tok[i], &ch) == NOTIFY_STATUS_OK && ch) any = 1;
    return any;
}

/* The mounted volumes in the order of the File Manager's volume index, the startup disk first. *out points to a
   static array; the result is the count. Adds 1 to g_mnt_gen when anything was mounted or ejected. */
static int mount_list(struct statfs **out) {
    static struct statfs buf[64], all[64];
    static u64 last;
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    u64 h = 1469598103934665603ull;
    int n = getfsstat(all, sizeof all, MNT_NOWAIT), i, k = 0, moved = mount_notified();
    const char *p;
    if (n < 0) n = 0;
    for (i = 0; i < n; i++) {
        for (p = all[i].f_mntonname; *p; p++) h = (h ^ (u8)*p) * 1099511628211ull;
        h = (h ^ (u32)all[i].f_fsid.val[0]) * 1099511628211ull;
    }
    pthread_mutex_lock(&mx);
    if (h != last || moved || !g_mnt_gen) {
        last = h;
        if (!++g_mnt_gen) g_mnt_gen = 1;
    }
    pthread_mutex_unlock(&mx);
    for (i = 0; i < n; i++)
        if (!strcmp(all[i].f_mntonname, "/")) buf[k++] = all[i];
    for (i = 0; i < n && k < 64; i++) {
        if (!strcmp(all[i].f_mntonname, "/") || (all[i].f_flags & MNT_DONTBROWSE)) continue;
        if (!strcmp(all[i].f_fstypename, "devfs") || !strcmp(all[i].f_fstypename, "autofs")) continue;
        buf[k++] = all[i];
    }
    *out = buf;
    return k;
}

/* the guest's vRefNum for a mount point (and its root FSRef into rootref, a guest address, when asked) */
static int vref_for(cpu_t *c, const char *path, ga_t rootref, short *vref) {
    static u32 fmake, fcat;
    u32 m, ref, ci;
    ga_t a[6];
    int i, slot = -1;
    for (i = 0; i < 64; i++) {
        if (g_vref[i].gen == g_mnt_gen && g_mnt_gen && !strcmp(g_vref[i].path, path)) {
            *vref = g_vref[i].vref;
            if (rootref) mem_copyout(rootref, g_vref[i].ref, 80);
            return 0;
        }
        if (slot < 0 && g_vref[i].gen != g_mnt_gen) slot = i;
    }
    if (!fmake) fmake = guest_sym("CarbonCore", "_FSPathMakeRef");
    if (!fcat) fcat = guest_sym("CarbonCore", "_FSGetCatalogInfo");
    if (!fmake || !fcat) return -1;
    m = guest_scratch_mark();
    ref = guest_scratch(80);
    ci = guest_scratch(160);
    { /* the guest path: our root is not part of it (FSPathMakeRef goes through the guest's own calls) */
        u32 r;
        a[0] = guest_strdup(path);
        a[1] = ref;
        a[2] = 0;
        if ((r = guest_call(c, fmake, 3, a))) {
            TR(1, "[vol] FSPathMakeRef(%s) -> %d\n", path, (int)r);
            guest_scratch_release(m);
            return -1;
        }
    }
    a[0] = ref;
    a[1] = 0x4 /* kFSCatInfoVolume */;
    a[2] = ci;
    a[3] = 0;
    a[4] = 0;
    a[5] = 0;
    {
        u32 r = guest_call(c, fcat, 6, a);
        if (r) {
            TR(1, "[vol] FSGetCatalogInfo(%s) -> %d\n", path, (int)r);
            guest_scratch_release(m);
            return -1;
        }
    }
    *vref = (short)ld16(ci + 2); /* FSCatalogInfo.volume */
    if (rootref) memmove(GPTR(rootref), GPTR(ref), 80);
    if (slot >= 0 && strlen(path) < MNAMELEN) {
        snprintf(g_vref[slot].path, MNAMELEN, "%s", path);
        g_vref[slot].vref = *vref;
        mem_copyin(g_vref[slot].ref, ref, 80);
        g_vref[slot].gen = g_mnt_gen;
    }
    guest_scratch_release(m);
    return 0;
}

static void vol_name(const char *mnt, ga_t dst) { /* HFSUniStr255 */

    struct {
        u32 len;
        attrreference_t ref;
        char name[1024];
    } ab;
    struct attrlist al;
    const char *nm;
    CFStringRef s;
    CFIndex n = 0, i;
    UniChar u[255];
    memset(&al, 0, sizeof al);
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.volattr = ATTR_VOL_INFO | ATTR_VOL_NAME;
    if (!getattrlist(mnt, &al, &ab, sizeof ab, 0))
        nm = (const char *)&ab.ref + ab.ref.attr_dataoffset;
    else {
        nm = strrchr(mnt, '/');
        nm = (nm && nm[1]) ? nm + 1 : mnt;
    }
    if ((s = CFStringCreateWithCString(NULL, nm, kCFStringEncodingUTF8))) {
        n = CFStringGetLength(s);
        if (n > 255) n = 255;
        CFStringGetCharacters(s, CFRangeMake(0, n), u);
        CFRelease(s);
    }
    st16(dst, (u16)n);
    for (i = 0; i < n; i++) st16(dst + 2 + 2 * (u32)i, u[i]);
}

static int vol_nobrowse(const struct statfs *m) { /* (one that FSGetVolumeInfo finds by vRefNum, below) */
    return (m->f_flags & MNT_DONTBROWSE) && strncmp(m->f_mntonname, "/System/Volumes/", 16) &&
           strcmp(m->f_fstypename, "devfs") && strcmp(m->f_fstypename, "autofs");
}

int svc_is_agent(const char *n);

/* Leopard's coreservicesd, for each request to DesktopDB (10.6 has no such service), before that takes its lock: it
   asked FSGetVolumeInfo with the lock held, a volume that was not known yet was announced to all services, DesktopDB
   too, and that waited for its own lock. No program got an answer about the desktop database from then on (Word 2008
   stayed at its start screen). tests/ppc/dtdb. ponytail: a volume mounted while a request is answered can still do
   it. */
int vol_service_on(void) {
    return guest_leopard() && svc_is_agent("coreservicesd") && !getenv("PPCX_NO_VOLTOUCH");
}

/* Before a volume is looked up by name (FileIDTreeGetVRefNumFromVolumeStringPtr: FSMakeFSSpec "Macintosh HD:",
   the HFS paths of the open panels' Go to Folder): the File Manager knows a volume once a path on it was
   resolved, and 10.6's coreservicesd had them all from its start; a name looked up first found none (nsvErr).
   Every mounted volume's root is resolved once here (per change of the mount table). PPCX_NO_VOLTOUCH: not. */
void vol_touch_all(cpu_t *c) {
    static u32 done_gen;
    static __thread int busy;
    struct statfs *m;
    int n, i;
    short v;
    if (busy || getenv("PPCX_NO_VOLTOUCH")) return;
    n = mount_list(&m);
    if (done_gen == g_mnt_gen) return;
    busy = 1;
    for (i = 0; i < n; i++) vref_for(c, m[i].f_mntonname, 0, &v);
    if (vol_service_on()) {
        struct statfs nb[64];
        n = getfsstat(nb, sizeof nb, MNT_NOWAIT);
        for (i = 0; i < n; i++)
            if (vol_nobrowse(&nb[i])) vref_for(c, nb[i].f_mntonname, 0, &v);
    }
    done_gen = g_mnt_gen;
    busy = 0;
}

/* FSGetVolumeInfo by index or by volume reference number, answered from the mount table. */
static void br_FSGetVolumeInfo(cpu_t *c) {
    short want = (short)R(3), vref = 0;
    u32 index = R(4), which = R(6);
    ga_t info = ga_of(R(7));
    struct statfs *m, *hit = 0;
    int n = mount_list(&m), i;
    if (index > 0) {
        if ((int)index <= n) {
            hit = &m[index - 1];
            if (vref_for(c, hit->f_mntonname, ga_of(R(9)), &vref)) vref = (short)(-200 - (int)index);
        }
    } else {
        for (i = 0; i < n && !hit; i++) {
            short v;
            if (!vref_for(c, m[i].f_mntonname, 0, &v) && v == want) {
                hit = &m[i];
                vref = v;
            }
        }
        /* by vRefNum, a volume mounted nobrowse counts too (an installer's or a tool's disk image attached with
           -nobrowse, tests/ppc/fatq): the File Manager gave it a vRefNum, and FSGetVolumeInfo said nsvErr. The list
           by index stays the browsable volumes. PPCX_NO_NOBROWSEVOL=1: as before. */
        if (!hit && want && !getenv("PPCX_NO_NOBROWSEVOL")) {
            static struct statfs nb[64];
            int k = getfsstat(nb, sizeof nb, MNT_NOWAIT);
            for (i = 0; i < k && !hit; i++) {
                short v;
                if (!vol_nobrowse(&nb[i])) continue;
                if (!vref_for(c, nb[i].f_mntonname, 0, &v) && v == want) {
                    hit = &nb[i];
                    vref = v;
                }
            }
        }
        if (hit && R(9)) vref_for(c, hit->f_mntonname, ga_of(R(9)), &vref);
    }
    /* nsvErr */
    if (!hit) {
        R(3) = (u32)-35;
        return;
    }
    if (R(5)) st16(R(5), (u16)vref);
    if (info) {
        u64 bs = hit->f_bsize, files = hit->f_files > hit->f_ffree ? hit->f_files - hit->f_ffree : hit->f_files;
        memset(GPTR(info), 0, 0x7e);
        if (which & 0x0010) st32(info + 0x20, (u32)files);
        if (which & 0x0040) {
            st64(info + 0x28, (u64)hit->f_blocks * bs);
            st64(info + 0x30, (u64)hit->f_bavail * bs);
        }
        if (which & 0x0080) {
            st32(info + 0x38, (u32)bs);
            st32(info + 0x3c, (u32)hit->f_blocks);
            st32(info + 0x40, (u32)hit->f_bavail);
        }
        if ((which & 0x1000) && !strcmp(hit->f_mntonname, "/")) { /* finderInfo: the blessed folder */
            struct stat st;
            if (!stat("/System/Library/CoreServices", &st)) st32(info + 0x54, (u32)st.st_ino);
            if (!stat("/System/Library/CoreServices/boot.efi", &st)) st32(info + 0x58, (u32)st.st_ino);
        }
        if (which & 0x2000) { /* read-only -> locked; not the sealed system volume */
            int ro = (hit->f_flags & MNT_RDONLY) != 0;
            if (ro && !strcmp(hit->f_mntonname, "/") && !access("/System/Volumes/Data", F_OK)) ro = 0;
            /* (10.6: a read-only mount is software-locked, an ISO 9660 one too - tests/ppc/roq and isoq, disk
               images attached read-only. Hardware-locked used to be set for every one.) */
            st16(info + 0x74, ro ? 0x8000 : 0);
        }
        /* (other file systems - FAT, NTFS, SMB - said 'BD' on 10.6, the signature it gave every non-HFS+ volume) */
        if (which & 0x4000)
            st16(info + 0x78, (!strcmp(hit->f_fstypename, "hfs") || !strcmp(hit->f_fstypename, "apfs")) ? 0x482B
                              : !strcmp(hit->f_fstypename, "cd9660") ? 0x4147 /* 'AG', ISO 9660 (isoq) */
                                                                     : 0x4244);
    }
    if (R(8)) vol_name(hit->f_mntonname, ga_of(R(8)));
    R(3) = 0;
}

/* ---- Security: SessionGetInfo(session, SecuritySessionId *, SessionAttributeBits *) asks securityd with
   10.6's protocol, which today's securityd does not answer (the call waited forever) ---- */

static void br_SessionGetInfo(cpu_t *c) {
    SecuritySessionId id = 0;
    SessionAttributeBits at = 0;
    OSStatus e = SessionGetInfo((SecuritySessionId)R(3), &id, &at);
    if (!e) {
        put32(ga_of(R(4)), (u32)id);
        put32(ga_of(R(5)), (u32)at);
    }
    R(3) = (u32)e;
}

/* ---- the Process Manager and the Launch Services check-in ----
   The process is a real, registered application here (cgs.c make_foreground) and guest PSNs are
   the host's: the Process Manager calls go to the host's, PSNs written big-endian. 10.6's
   HIServices checks in with coreservicesd (_LSApplicationCheckIn), which today's does not answer;
   the answers come from the host's Launch Services, rebuilt as guest CF objects. */

static void *process_manager_sym(const char *n) {
    static void *h;
    if (!h)
        h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY | RTLD_GLOBAL);
    return h ? dlsym(h, n) : 0;
}

static void *launch_services_sym(const char *n) {
    static void *h;
    if (!h) h = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY | RTLD_GLOBAL);
    return h ? dlsym(h, n) : 0;
}

static void get_psn(ga_t ga, u32 psn[2]) {
    psn[0] = ga ? ld32(ga) : 0;
    psn[1] = ga ? ld32(ga + 4) : 0;
}

static void put_psn(ga_t ga, const u32 psn[2]) {
    if (ga) {
        st32(ga, psn[0]);
        st32(ga + 4, psn[1]);
    }
}

/* 10.4 names the preferences of one computer (ByHost) after its network address; since 10.5 it is the hardware UUID.
   Give it that: the same files as this Mac's own programs */
static void br_CFCopyEthernetAddrString(cpu_t *c) {
    uuid_t u;
    uuid_string_t s;
    struct timespec t = {0, 0};
    R(3) = 0;
    if (gethostuuid(u, &t)) return;
    uuid_unparse_upper(u, s);
    R(3) = guest_cf_str(c, s);
}

static void br_GetCurrentProcess(cpu_t *c) {
    int (*f)(u32 *) = process_manager_sym("GetCurrentProcess");
    u32 p[2] = {0, 0};
    int e = f ? f(p) : -50;
    if (!e) put_psn(ga_of(R(3)), p);
    R(3) = (u32)e;
}

/* an XPC service or an app extension of macOS: 10.5 and 10.6 had none. Adobe CS4's installer took
   com.apple.SafariPlatformSupport.Helper for Safari and waited for it to quit, which nobody can make it do. */
static int psn_is_xpc(const u32 *p) {
    int (*g)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
    char path[PROC_PIDPATHINFO_MAXSIZE];
    pid_t pid = 0;
    return g && !g(p, &pid) && proc_pidpath(pid, path, sizeof path) > 0 &&
           (strstr(path, ".xpc/Contents/") || strstr(path, ".appex/Contents/"));
}

/* (those are left out; PPCX_XPCPROCS=1: listed, as before) */
static void br_GetNextProcess(cpu_t *c) {
    int (*f)(u32 *) = process_manager_sym("GetNextProcess");
    u32 p[2];
    int e;
    get_psn(ga_of(R(3)), p);
    do e = f ? f(p) : -50;
    while (!e && psn_is_xpc(p) && !getenv("PPCX_XPCPROCS"));
    put_psn(ga_of(R(3)), p);
    R(3) = (u32)e;
}

static void br_SetFrontProcess(cpu_t *c) {
    int (*f)(const u32 *) = process_manager_sym("SetFrontProcess");
    u32 p[2], me[2] = {0, 0};
    int (*g)(u32 *) = process_manager_sym("GetCurrentProcess"), cgs_blue_front(void);
    get_psn(ga_of(R(3)), p);
    if (g_blue && g && !g(me) && ((!p[0] && p[1] == 2) || (p[0] == me[0] && p[1] == me[1])) && !cgs_blue_front()) {
        R(3) = 0;
        return;
    }
    R(3) = f ? (u32)f(p) : (u32)-50;
}

static void br_IsProcessVisible(cpu_t *c) {
    unsigned char (*f)(const u32 *) = process_manager_sym("IsProcessVisible");
    u32 p[2];
    get_psn(ga_of(R(3)), p);
    R(3) = f ? f(p) : 1;
}

static void br_GetProcessPID(cpu_t *c) {
    int (*f)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
    u32 p[2];
    pid_t pid = 0;
    int e;
    get_psn(ga_of(R(3)), p);
    e = f ? f(p, &pid) : -50;
    if (!e) put32(ga_of(R(4)), (u32)pid);
    R(3) = (u32)e;
}

static void br_GetProcessForPID(cpu_t *c) {
    int (*f)(pid_t, u32 *) = process_manager_sym("GetProcessForPID");
    u32 p[2] = {0, 0};
    int e = f ? f((pid_t)R(3), p) : -50;
    if (!e) put_psn(ga_of(R(4)), p);
    R(3) = (u32)e;
}

static void br_SameProcess(cpu_t *c) {
    u32 a[2], b[2];
    get_psn(ga_of(R(3)), a);
    get_psn(ga_of(R(4)), b);
    if (R(5)) st8(R(5), a[0] == b[0] && a[1] == b[1]);
    R(3) = 0;
}

/* a guest program's 'SIZE' resource flags (-1, else 0): the low half of its process mode; -1 when it has none
   (read from the file's resource fork: a CFM application's) */
static int size_flags_of(const char *path) {
    char rp[PATH_MAX + 32];
    u8 h[16], *m = 0;
    int fd, i, j, v = -1;
    snprintf(rp, sizeof rp, "%s/..namedfork/rsrc", path);
    if ((fd = open(rp, O_RDONLY)) < 0) return v;
    if (pread(fd, h, 16, 0) == 16) {
        u32 doff = (u32)h[0] << 24 | (u32)h[1] << 16 | (u32)h[2] << 8 | h[3],
            moff = (u32)h[4] << 24 | (u32)h[5] << 16 | (u32)h[6] << 8 | h[7];
        u32 mlen = (u32)h[12] << 24 | (u32)h[13] << 16 | (u32)h[14] << 8 | h[15];
        if (mlen >= 30 && mlen < (16u << 20) && (m = malloc(mlen)) && pread(fd, m, mlen, moff) == (ssize_t)mlen) {
            u32 tl = (u32)m[24] << 8 | m[25], nt = tl + 2 <= mlen ? ((u32)m[tl] << 8 | m[tl + 1]) + 1 : 0;
            for (i = 0; i < (int)nt && tl + 10 + 8u * (u32)i <= mlen; i++) {
                u8 *t = m + tl + 2 + 8 * i;
                u32 cnt = ((u32)t[4] << 8 | t[5]) + 1, ro = (u32)t[6] << 8 | t[7];
                if (memcmp(t, "SIZE", 4)) continue;
                for (j = 0; j < (int)cnt && tl + ro + 12u * (u32)j + 8 <= mlen; j++) {
                    u8 *r = m + tl + ro + 12 * j;
                    s16 id = (s16)((u32)r[0] << 8 | r[1]);
                    u32 off = ((u32)r[5] << 16 | (u32)r[6] << 8 | r[7]);
                    u8 f[6];
                    if ((id == -1 || (id == 0 && v < 0)) && pread(fd, f, 6, doff + off) == 6)
                        v = (int)((u32)f[4] << 8 | f[5]);
                }
            }
        }
    }
    free(m);
    close(fd);
    return v;
}

static const char *guest_exe_real(void) { /* this process's guest program (realpath), or 0 */
    static char rp[PATH_MAX];
    static int done;
    if (!done) {
        const char *e = getenv("OAH_GUEST_EXE");
        if (!e || !*e) e = g_exe_path;
        if (!e || !realpath(e, rp)) rp[0] = 0;
        done = 1;
    }
    return rp[0] ? rp : 0;
}

int guest_size_flags(void) {
    static int v = -2;
    if (v == -2) v = guest_exe_real() ? size_flags_of(guest_exe_real()) : -1;
    return v;
}

/* Each ppcx process names its guest program in $TMPDIR/ppcx-procs/<pid> (with its start time), so that the
   Process Manager calls of the others see that program, not ppcx: Office 2004's Database Daemon looks for a
   running Entourage by its processAppSpec's creator ('OPIM') and quit when it found none. */

static int proc_start(pid_t pid, u64 *t) {
    struct proc_bsdinfo bi;
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != (int)sizeof bi) return -1;
    *t = bi.pbi_start_tvsec * 1000000ull + bi.pbi_start_tvusec;
    return 0;
}

static void proc_file(pid_t pid, char *b, size_t n) {
    const char *t = getenv("TMPDIR");
    snprintf(b, n, "%s/ppcx-procs/%d", t && *t ? t : "/tmp", (int)pid);
}

void proc_register(void) {
    char f[PATH_MAX], tmp[PATH_MAX + 8];
    const char *g = guest_exe_real();
    u64 st;
    FILE *o;
    if (!g || proc_start(getpid(), &st)) return;
    proc_file(getpid(), f, sizeof f);
    {
        char d[PATH_MAX];
        snprintf(d, sizeof d, "%s", f);
        *strrchr(d, '/') = 0;
        mkdir(d, 0700);
    }
    snprintf(tmp, sizeof tmp, "%s.new", f);
    if (!(o = fopen(tmp, "w"))) return;
    fprintf(o, "%llu\n%s\n", (unsigned long long)st, g);
    fclose(o);
    if (rename(tmp, f)) unlink(tmp);
}

static int proc_guest_exe(pid_t pid, char *out, size_t n) {
    char f[PATH_MAX], l[PATH_MAX + 32];
    unsigned long long t = 0;
    u64 st;
    FILE *i;
    int ok = 0;
    if (pid <= 0 || proc_start(pid, &st)) return 0;
    proc_file(pid, f, sizeof f);
    if (!(i = fopen(f, "r"))) return 0;
    if (fgets(l, sizeof l, i) && sscanf(l, "%llu", &t) == 1 && t == st && fgets(out, (int)n, i)) {
        size_t k = strlen(out);
        if (k && out[k - 1] == '\n') out[k - 1] = 0;
        ok = out[0] == '/';
    }
    fclose(i);
    return ok;
}

/* a guest program's process name, type and creator: a bundle's name and package info, a CFM file's name and
   Finder info */
static void prog_info(const char *rp, u8 *name, u32 *type, u32 *sig) {
    char b[PATH_MAX];
    const char *m = strrstr(rp, ".app/Contents/MacOS/"), *s0, *sl;
    *type = *sig = 0;
    if (m) {
        CFURLRef bu;
        CFBundleRef bd;
        UInt32 t = 0, s = 0;
        snprintf(b, sizeof b, "%.*s", (int)(m + 4 - rp), rp);
        bu = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)b, (CFIndex)strlen(b), true);
        bd = bu ? CFBundleCreate(0, bu) : 0;
        if (bd) {
            CFBundleGetPackageInfo(bd, &t, &s);
            CFRelease(bd);
        }
        if (bu) CFRelease(bu);
        if (s && s != 0x3f3f3f3f) {
            *type = t ? t : 0x4150504c;
            *sig = s;
        }
        for (s0 = m; s0 > rp && s0[-1] != '/'; s0--);
        if (name) {
            size_t L = (size_t)(m - s0);
            if (L > 31) L = 31;
            name[0] = (u8)L;
            memcpy(name + 1, s0, L);
        }
    } else {
        u8 fi[32];
        if (getxattr(rp, "com.apple.FinderInfo", fi, sizeof fi, 0, 0) >= 8 && (fi[4] | fi[5] | fi[6] | fi[7])) {
            *type = (u32)fi[0] << 24 | (u32)fi[1] << 16 | (u32)fi[2] << 8 | fi[3];
            *sig = (u32)fi[4] << 24 | (u32)fi[5] << 16 | (u32)fi[6] << 8 | fi[7];
        }
        if (name && (sl = strrchr(rp, '/'))) {
            size_t L = strlen(sl + 1);
            if (L > 31) L = 31;
            name[0] = (u8)L;
            memcpy(name + 1, sl + 1, L);
        }
    }
}

static void br_GetProcessInformation(cpu_t *c) {
    /* (const PSN *, ProcessInfoRec *): ProcessInfoRec (pack 2, 60 bytes): 0 length, 4 name, 8 PSN, 16 type,
       20 signature, 24 mode, 28 location, 32 size, 36 freeMem, 40 launcher PSN, 48 launchDate,
       52 activeTime, 56 FSSpec *appSpec */
    /* the host's record (64-bit, pack 2) has pointers for the name, location and application FSRef */
#pragma pack(push, 2)

    struct hpi {
        u32 len;
        void *name;
        u32 psn[2], type, sig, mode;
        void *loc;
        u32 size, freemem, lpsn[2], ldate, atime;
        void *appref;
    };

#pragma pack(pop)
    int (*f)(const u32 *, struct hpi *) =
        (int (*)(const u32 *, struct hpi *))process_manager_sym("GetProcessInformation");
    struct hpi r;
    u8 name[64], aref[80];
    u32 psn[2];
    ga_t gi = ga_of(R(4)), gname, gspec;
    int e, self;
    char gexe[PATH_MAX] = ""; /* the process's guest program, when it is a ppcx process */
    if (!f || !R(3) || !gi) {
        R(3) = (u32)-50;
        return;
    }
    get_psn(ga_of(R(3)), psn);
    /* (64-bit: an FSRef * instead of the FSSpec *) */
    gname = ldp(gi + 4);
    gspec = ldp(gi + O64(56, 64));
    /* a record from operator new may have only processAppSpec set (liboah: Vue 5 Esprit's installer) */
    if (gname && (gname < 0x1000 || !mem_mapped(gname, 64))) gname = 0;
    if (gspec && (gspec < 0x1000 || !mem_mapped(gspec, 70))) gspec = 0;
    memset(&r, 0, sizeof r);
    r.len = sizeof r;
    r.name = gname ? name : 0;
    r.appref = gspec ? aref : 0;
    name[0] = 0;
    e = f(psn, &r);
    {
        int (*gcp)(u32 *) = process_manager_sym("GetCurrentProcess");
        u32 me[2] = {0, 0};
        if (gcp) gcp(me);
        self = (psn[0] == 0 && psn[1] == 2) || (psn[0] == me[0] && psn[1] == me[1]);
    }
    if (!e) {
        if (self) {
            if (guest_exe_real()) snprintf(gexe, sizeof gexe, "%s", guest_exe_real());
        } else if (!getenv("PPCX_NO_PROCREG")) {
            int (*gpid)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
            pid_t pid = 0;
            if (gpid && !gpid(psn, &pid)) proc_guest_exe(pid, gexe, sizeof gexe);
        }
    }
    if (!e && gspec) {
        /* processAppSpec: the host has an FSRef there. Rebuild the FSSpec from the path (a ppcx process:
           its guest program): the guest's vref of the folder, the folder's inode as parID, the name. */
        char full[PATH_MAX] = "", rp[PATH_MAX], *sl;
        struct stat st;
        short gv;
        if (gexe[0])
            snprintf(full, sizeof full, "%s", gexe);
        else {
            static OSStatus (*mkpath)(const void *, u8 *, u32);
            if (!mkpath) *(void **)&mkpath = dlsym(RTLD_DEFAULT, "FSRefMakePath");
            if (mkpath && !mkpath(aref, (u8 *)rp, sizeof rp)) snprintf(full, sizeof full, "%s", rp);
        }
        if (WSZ == 8) {
            static u32 fmake;
            ga_t a[3];
            u32 m = guest_scratch_mark();
            if (!fmake) fmake = guest_sym("CarbonCore", "_FSPathMakeRef");
            a[0] = guest_strdup(full);
            a[1] = gspec;
            a[2] = 0;
            if (!full[0] || !fmake || guest_call(c, fmake, 3, a)) memset(GPTR(gspec), 0, 80);
            guest_scratch_release(m);
        } else {
            u8 sp[70];
            memset(sp, 0, sizeof sp);
            if (full[0] && (sl = strrchr(full, '/'))) {
                size_t L = strlen(sl + 1);
                if (L > 63) L = 63;
                *sl = 0;
                if (!stat(full[0] ? full : "/", &st)) {
                    sp[6] = (u8)L;
                    memcpy(sp + 7, sl + 1, L);
                    st32(gspec + 2, (u32)st.st_ino);
                    st16(gspec, vref_for(c, full[0] ? full : "/", 0, &gv) ? 0 : (u16)gv);
                } else {
                    st16(gspec, 0);
                    st32(gspec + 2, 0);
                }
            } else {
                st16(gspec, 0);
                st32(gspec + 2, 0);
            }
            mem_copyout(gspec + 6, sp + 6, 64);
        }
    }
    if (!e) {
        ga_t q = gi + (WSZ - 4), t = q + (WSZ - 4); /* past the name's pointer, and past the location's */
        st32(q + 8, r.psn[0]);
        st32(q + 12, r.psn[1]);
        st32(q + 16, r.type);
        st32(q + 20, r.sig);
        st32(q + 24, r.mode);
        stp(q + 28, 0);
        st32(t + 32, r.size);
        st32(t + 36, r.freemem);
        st32(t + 40, r.lpsn[0]);
        st32(t + 44, r.lpsn[1]);
        st32(t + 48, r.ldate);
        st32(t + 52, r.atime);
        if (gexe[0]) {
            /* a ppcx process (ourselves or another): its guest program's name, type and creator, and the
               SIZE resource's flags as the mode's low half (the Database Daemon checks that it is
               modeOnlyBackground, and quits otherwise) */
            u8 nm[64];
            u32 t, s;
            int sf;
            nm[0] = 0;
            prog_info(gexe, nm, &t, &s);
            if (s) {
                st32(gi + O64(16, 20), t);
                st32(gi + O64(20, 24), s);
            }
            if (nm[0]) memcpy(name, nm, nm[0] + 1u);
            sf = self ? guest_size_flags() : size_flags_of(gexe);
            if (sf >= 0) st32(gi + O64(24, 28), (ld32(gi + O64(24, 28)) & 0xffff0000u) | (u32)sf);
        }
        if (gname && mem_mapped(gname, 64)) mem_copyout(gname, name, name[0] < 63 ? name[0] + 1u : 64u);
    }
    TR(1, "[pm] GetProcessInformation(%u.%u%s) -> %d: type %08x sig %08x mode %08x name %.*s%s%s\n", psn[0], psn[1],
        self ? ", ourselves" : "", e, e ? 0 : ld32(gi + O64(16, 20)), e ? 0 : ld32(gi + O64(20, 24)),
        e ? 0 : ld32(gi + O64(24, 28)), (int)name[0], (const char *)name + 1, gexe[0] ? ", guest " : "", gexe);
    R(3) = (u32)e;
}

static ga_t g_ls_self_info;
static u32 g_ls_self_lo;

static ga_t asn_guest(cpu_t *c, u32 hi, u32 lo) { /* a guest LSASN for a PSN */
    static u32 fmk;
    ga_t a[3];
    if (!fmk) fmk = guest_sym("LaunchServices", "__LSASNCreate");
    if (!fmk) return 0;
    a[0] = 0;
    a[1] = hi;
    a[2] = lo;
    return guest_call(c, fmk, 3, a);
}

ga_t ls_asn_from_native(cpu_t *c, CFTypeRef o) { /* the host's LSASN -> the guest's; 0 if o is something else */
    CFTypeID (*tid)(void) = launch_services_sym("_LSASNGetTypeID");
    void (*ext)(CFTypeRef, u32 *, u32 *) = launch_services_sym("_LSASNExtractHighAndLowParts");
    u32 hi = 0, lo = 0;
    if (!tid || !ext || CFGetTypeID(o) != tid()) return 0;
    ext(o, &hi, &lo);
    return asn_guest(c, hi, lo);
}

static CFTypeRef asn_native(cpu_t *c, ga_t gasn, u32 *hi, u32 *lo) { /* guest ASN -> the host's (through its PSN) */
    static u32 fext;
    CFTypeRef (*mk)(CFAllocatorRef, pid_t) = launch_services_sym("_LSASNCreateWithPid");
    int (*gpid)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
    u32 m;
    ga_t a[3];
    u32 psn[2], hp;
    pid_t pid = 0;
    if (!fext) fext = guest_sym("LaunchServices", "__LSASNExtractHighAndLowParts");
    if (!gasn || !fext || !mk) return 0;
    m = guest_scratch_mark();
    hp = guest_scratch(8);
    a[0] = gasn;
    a[1] = hp;
    a[2] = hp + 4;
    guest_call(c, fext, 3, a);
    psn[0] = ld32(hp);
    psn[1] = ld32(hp + 4);
    guest_scratch_release(m);
    if (hi) *hi = psn[0];
    if (lo) *lo = psn[1];
    if (!gpid || gpid(psn, &pid) || pid <= 0) return 0;
    return mk(0, pid);
}

/* the run-time state keys of the host's dictionary (the host describes ppcx itself) */
static CFDictionaryRef ls_state_only(CFDictionaryRef d) {
    static const char *keep[] = {"pid", "ApplicationType", "LSApplicationHasRegistered",
        "LSApplicationReadyToBeFrontableKey", "CanBecomeFrontmost", "Flavor", "ChangeCount", "LSUIElement",
        "LSBackgroundOnly", "IsHiddenAttr", "IsStopped", 0};
    CFMutableDictionaryRef m;
    int i;
    if (!d) return 0;
    m = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (i = 0; keep[i]; i++) {
        CFStringRef k = CFStringCreateWithCString(0, keep[i], kCFStringEncodingUTF8);
        const void *v = CFDictionaryGetValue(d, k);
        if (v) CFDictionarySetValue(m, k, v);
        CFRelease(k);
    }
    return m;
}

static void ls_merge_guest(cpu_t *c, ga_t gd, ga_t gsrc) { /* every entry of guest dictionary gsrc into gd */
    static u32 fcnt, fkv;
    u32 m, kv, n, i;
    ga_t a[3];
    if (!gd || !gsrc) return;
    if (!fcnt) fcnt = guest_sym("CoreFoundation", "_CFDictionaryGetCount");
    if (!fkv) fkv = guest_sym("CoreFoundation", "_CFDictionaryGetKeysAndValues");
    if (!fcnt || !fkv) return;
    a[0] = gsrc;
    n = guest_call(c, fcnt, 1, a);
    m = guest_scratch_mark();
    kv = n < 4096 ? guest_scratch(2 * WSZ * n) : 0;
    if (!n || !kv) {
        guest_scratch_release(m);
        return;
    }
    a[0] = gsrc;
    a[1] = kv;
    a[2] = kv + WSZ * n;
    guest_call(c, fkv, 3, a);
    for (i = 0; i < n; i++) guest_cf_dict_set(c, gd, ldp(kv + WSZ * i), ldp(kv + WSZ * n + WSZ * i));
    guest_scratch_release(m);
}

/* This Mac's record of a PowerPC program that has not checked in (a command line one) names ppcx: its guest
   program's path instead (AppleScript looks there whether osacompile itself is scriptable, before it asks it
   for the dictionary of its -i). A new reference; anything else as it is. */
static CFTypeRef ls_guest_path(CFTypeRef v, u32 hi, u32 lo) {
    char p[PATH_MAX], g[PATH_MAX] = "";
    const char *b;
    u32 psn[2] = {hi, lo}, me[2] = {0, 0};
    int (*gcp)(u32 *) = process_manager_sym("GetCurrentProcess"),
                   (*gpid)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
    pid_t pid = 0;
    if (!v || CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetFileSystemRepresentation(v, p, sizeof p) ||
        p[0] != '/')
        return v ? CFRetain(v) : 0;
    b = strrchr(p, '/') + 1;
    if (strcmp(b, "ppcx") && strcmp(b, "ppcx64")) return CFRetain(v);
    if (gcp) gcp(me);
    if ((hi == 0 && lo == 2) || (hi == me[0] && lo == me[1])) {
        if (guest_exe_real()) snprintf(g, sizeof g, "%s", guest_exe_real());
    } else if (gpid && !gpid(psn, &pid))
        proc_guest_exe(pid, g, sizeof g);
    return g[0] ? CFStringCreateWithFileSystemRepresentation(0, g) : CFRetain(v);
}

static CFDictionaryRef ls_guest_paths(CFDictionaryRef d, u32 hi, u32 lo) { /* (takes d's reference) */
    static const CFStringRef k[] = {CFSTR("CFBundleExecutablePath"), CFSTR("LSBundlePath"), CFSTR("LSExecutablePath")};
    int i;
    CFMutableDictionaryRef m = 0;
    for (i = 0; d && i < 3; i++) {
        CFTypeRef v = CFDictionaryGetValue(d, k[i]), n = ls_guest_path(v, hi, lo);
        if (n && n != v) {
            if (!m) m = CFDictionaryCreateMutableCopy(0, 0, d);
            CFDictionarySetValue(m, k[i], n);
        }
        if (n) CFRelease(n);
    }
    if (m) {
        CFRelease(d);
        return m;
    }
    return d;
}

/* What Launch Services knows of a running application (PSN hi:lo), as a guest dictionary with the keys 10.6 has.
   gextra: the guest's own entries, which go before this Mac's. */
static ga_t ls_info_guest(cpu_t *c, CFTypeRef nasn, u32 hi, u32 lo, ga_t gextra) {
    CFDictionaryRef (*cp)(int, CFTypeRef, CFArrayRef) = launch_services_sym("_LSCopyApplicationInformation");
    CFDictionaryRef d = 0, st;
    ga_t gd, ga, gk;
    if (cp && nasn) d = ls_guest_paths(cp(-2, nasn, 0), hi, lo);
    /* a program that has just ended: nothing, as from 10.6 (HIServices traps on a description without a type) */
    if (!d && !gextra && cp) {
        int (*gcp)(u32 *) = process_manager_sym("GetCurrentProcess");
        u32 me[2] = {0, 0};
        if (gcp) gcp(me);
        if (lo != me[1] && !(hi == 0 && lo == 2)) return 0;
    }
    st = gextra ? ls_state_only(d) : (d ? CFRetain(d) : 0);
    gd = st ? guest_cf_from_native(c, st) : 0;
    if (st) CFRelease(st);
    if (!gd) gd = guest_cf_dict_new(c);
    ls_merge_guest(c, gd, gextra);
    if (gd && (ga = asn_guest(c, hi, lo))) {
        gk = guest_cf_str(c, "LSASN");
        guest_cf_dict_set(c, gd, gk, ga);
        guest_cf_release(c, gk);
        guest_cf_release(c, ga);
    }
    /* one that is only just starting has none yet */
    if (gd && d && !gextra && !CFDictionaryGetValue(d, CFSTR("ApplicationType"))) {
        ga_t gt = guest_cf_str(c, "BackgroundOnly");
        gk = guest_cf_str(c, "ApplicationType");
        guest_cf_dict_set(c, gd, gk, gt);
        guest_cf_release(c, gk);
        guest_cf_release(c, gt);
    }
    /* 10.6 has LSLaunchTime for every application; now those that launchd starts (Finder, Dock) have only the time they
     * checked in */
    if (gd && d) {
        CFTypeRef t = CFDictionaryGetValue(d, CFSTR("LSLaunchTime"));
        ga_t gt;
        if (!t) t = CFDictionaryGetValue(d, CFSTR("LSCheckInTime*"));
        if (t && (gt = guest_cf_from_native(c, t))) {
            gk = guest_cf_str(c, "LSLaunchTime");
            guest_cf_dict_set(c, gd, gk, gt);
            guest_cf_release(c, gk);
            guest_cf_release(c, gt);
        }
    }
    if (d) CFRelease(d);
    return gd;
}

static void br_LSApplicationCheckIn(cpu_t *c) { /* (LSSessionID, CFDictionaryRef info) -> app info */
    int (*gcp)(u32 *) = process_manager_sym("GetCurrentProcess");
    CFTypeRef (*mk)(CFAllocatorRef, pid_t) = launch_services_sym("_LSASNCreateWithPid");
    u32 psn[2] = {0, 0};
    CFTypeRef nasn;
    if (gcp) gcp(psn);
    nasn = mk ? mk(0, getpid()) : 0;
    R(3) = psn[1] ? ls_info_guest(c, nasn, psn[0], psn[1], ga_of(R(4))) : 0;
    if (R(4) && R(3)) {
        static u32 fret;
        ga_t a[1];
        if (!fret) fret = guest_sym("CoreFoundation", "_CFRetain");
        if (g_ls_self_info) guest_cf_release(c, g_ls_self_info);
        a[0] = ga_of(R(4));
        g_ls_self_info = fret ? guest_call(c, fret, 1, a) : 0;
        g_ls_self_lo = psn[1];
    }
    if (nasn) CFRelease(nasn);
    TR(1, "[ls] ApplicationCheckIn -> guest dictionary %08llx for psn %u.%u\n", (u64)R(3), psn[0], psn[1]);
}

/* TransformProcessType of this process: what it checked in with says so too. A program without a bundle checks in as
   "BackgroundOnly", and HIToolbox, which asks for it, gave it no menu bar after it had made itself an app with a Dock
   icon */
void ls_self_type(cpu_t *c, const char *type) {
    ga_t a[3] = {0, 0, g_ls_self_info}, m, k, v;
    if (!g_ls_self_info || !(m = guest_call(c, guest_sym("CoreFoundation", "_CFDictionaryCreateMutableCopy"), 3, a)))
        return;
    k = guest_cf_str(c, "ApplicationType");
    v = guest_cf_str(c, type);
    guest_cf_dict_set(c, m, k, v);
    guest_cf_release(c, k);
    guest_cf_release(c, v);
    guest_cf_release(c, g_ls_self_info);
    g_ls_self_info = m;
}

static void br_LSCopyApplicationInformation(cpu_t *c) { /* (session, ASN, CFArrayRef keys) */
    u32 hi = 0, lo = 0;
    CFTypeRef asn = asn_native(c, ga_of(R(4)), &hi, &lo);
    R(3) = asn ? ls_info_guest(c, asn, hi, lo, (lo == g_ls_self_lo || (hi == 0 && lo == 2)) ? g_ls_self_info : 0) : 0;
    if (asn) CFRelease(asn);
}

static void br_LSCopyApplicationInformationItem(cpu_t *c) { /* (session, ASN, CFStringRef key) */
    CFTypeRef (*cp)(int, CFTypeRef, CFStringRef) = launch_services_sym("_LSCopyApplicationInformationItem");
    u32 hi = 0, lo = 0;
    ga_t gkey = ga_of(R(5));
    CFTypeRef asn = asn_native(c, ga_of(R(4)), &hi, &lo), v = 0;
    CFStringRef key;
    char kb[128] = "";
    /* the app's own check-in dictionary first */
    if (g_ls_self_info && (lo == g_ls_self_lo || (hi == 0 && lo == 2)) && gkey) {
        static u32 fget, fret;
        ga_t a[2], gv;
        if (!fget) fget = guest_sym("CoreFoundation", "_CFDictionaryGetValue");
        if (!fret) fret = guest_sym("CoreFoundation", "_CFRetain");
        a[0] = g_ls_self_info;
        a[1] = gkey;
        if (fget && fret && (gv = guest_call(c, fget, 2, a))) {
            a[0] = gv;
            R(3) = guest_call(c, fret, 1, a);
            if (asn) CFRelease(asn);
            return;
        }
    }
    key = guest_cfstring_native(c, gkey);
    if (key) CFStringGetCString(key, kb, sizeof kb, kCFStringEncodingUTF8);
    if (cp && asn && key) {
        CFTypeRef h = cp(-2, asn, key);
        v = ls_guest_path(h, hi, lo);
        if (h) CFRelease(h);
    }
    R(3) = v ? guest_cf_from_native(c, v) : 0;
    if (!R(3) && (!strncmp(kb, "LSBackgroundOnly", 16) || !strncmp(kb, "LSUIElement", 11) || !strncmp(kb, "Is", 2) ||
                     strstr(kb, "Hidden") || strstr(kb, "Stopped")))
        R(3) = guest_cf_bool(0);
    if (v) CFRelease(v);
    if (key) CFRelease(key);
    if (asn) CFRelease(asn);
}

/* the running applications: CPSGetNextProcess, CPSGetFrontProcess and others in the guest's CoreGraphics ask these, all
 * with (session) */
static void ls_copy_asns(cpu_t *c, const char *fn) {
    CFTypeRef (*cp)(int) = launch_services_sym(fn), v = cp ? cp(-2) : 0;
    R(3) = v ? guest_cf_from_native(c, v) : 0;
    if (v) CFRelease(v);
}

static void br_LSCopyApplicationArray(cpu_t *c) {
    ls_copy_asns(c, "_LSCopyApplicationArray");
}

static void br_LSCopyApplicationArrayInFrontToBackOrder(cpu_t *c) {
    ls_copy_asns(c, "_LSCopyApplicationArrayInFrontToBackOrder");
}

static void br_LSCopyFrontApplication(cpu_t *c) {
    ls_copy_asns(c, "_LSCopyFrontApplication");
}

static void br_LSCopyMetaApplicationInformationItem(cpu_t *c) { /* (session, CFStringRef key) */
    CFTypeRef (*cp)(int, CFStringRef) = launch_services_sym("_LSCopyMetaApplicationInformationItem");
    CFStringRef key = guest_cfstring_native(c, ga_of(R(4)));
    CFTypeRef v = (cp && key) ? cp(-2, key) : 0;
    R(3) = v ? guest_cf_from_native(c, v) : 0;
    if (v) CFRelease(v);
    if (key) CFRelease(key);
}

/* ---- group membership (membership.h): the guest asks memberd (memberdDSmig MIG), which today's macOS does
   not run - the request got no answer. Microsoft Word 2004 waited for ever on its first launch: FSFindFolder made
   ~/Library/Fonts, CreateFolder -> ApplyEveryoneDenyDelete -> UNIXMapIDName -> mbr_identifier_to_uuid. The
   host's functions answer; a uid or gid is a 32-bit word in the guest's byte order. (PPCX_NO_BRIDGES=1
   turns every bridge off.) ---- */

static void br_mbr_identifier_to_uuid(cpu_t *c) { /* (int type, const void *id, size_t size, uuid_t uu) */
    int type = (int)R(3);
    ga_t gid = ga_of(R(4));
    u32 sz = R(5);
    uuid_t uu;
    int e;
    if ((type == ID_TYPE_UID || type == ID_TYPE_GID) && sz == 4) {
        id_t v = (id_t)ld32(gid);
        e = mbr_identifier_to_uuid(type, &v, sizeof v, uu);
    } else {
        char tmp[1024];
        if (sz > sizeof tmp) {
            R(3) = (u32)EINVAL;
            return;
        }
        memcpy(tmp, GPTR(gid), sz);
        e = mbr_identifier_to_uuid(type, tmp, sz, uu);
    }
    if (!e && R(6)) mem_copyout(R(6), uu, sizeof uu);
    TR(1, "[bridge] mbr_identifier_to_uuid(%d) -> %d\n", type, e);
    R(3) = (u32)e;
}

static void br_mbr_uid_to_uuid(cpu_t *c) { /* (uid_t, uuid_t) */
    uuid_t uu;
    int e = mbr_uid_to_uuid((uid_t)R(3), uu);
    if (!e && R(4)) mem_copyout(R(4), uu, sizeof uu);
    R(3) = (u32)e;
}

static void br_mbr_gid_to_uuid(cpu_t *c) { /* (gid_t, uuid_t) */
    uuid_t uu;
    int e = mbr_gid_to_uuid((gid_t)R(3), uu);
    if (!e && R(4)) mem_copyout(R(4), uu, sizeof uu);
    R(3) = (u32)e;
}

static void br_mbr_uuid_to_id(cpu_t *c) { /* (const uuid_t, id_t *, int *type) */
    uuid_t uu;
    id_t id = 0;
    int type = 0, e;
    memcpy(uu, GPTR(R(3)), sizeof uu);
    e = mbr_uuid_to_id(uu, &id, &type);
    if (!e) {
        if (R(4)) put32(ga_of(R(4)), (u32)id);
        if (R(5)) put32(ga_of(R(5)), (u32)type);
    }
    R(3) = (u32)e;
}

static void br_mbr_check_membership(cpu_t *c) { /* (const uuid_t user, const uuid_t group, int *ismember) */
    uuid_t u, g;
    int m = 0, e;
    memcpy(u, GPTR(R(3)), sizeof u);
    memcpy(g, GPTR(R(4)), sizeof g);
    e = mbr_check_membership(u, g, &m);
    if (!e && R(5)) put32(ga_of(R(5)), (u32)m);
    R(3) = (u32)e;
}

static void br_mbr_check_membership_by_id(cpu_t *c) { /* (uuid_t user, gid_t group, int *ismember) */
    uuid_t u;
    int m = 0, e;
    memcpy(u, GPTR(R(3)), sizeof u);
    /* (not in the SDK's header) */
    {
        uuid_t g;
        e = mbr_gid_to_uuid((gid_t)R(4), g);
        if (!e) e = mbr_check_membership(u, g, &m);
    }
    if (!e && R(5)) put32(ga_of(R(5)), (u32)m);
    R(3) = (u32)e;
}

static void br_mbr_check_service_membership(cpu_t *c) { /* (const uuid_t user, const char *service, int *ismember) */
    uuid_t u;
    int m = 0, e;
    memcpy(u, GPTR(R(3)), sizeof u);
    e = mbr_check_service_membership(u, GS(4), &m);
    if (!e && R(5)) put32(ga_of(R(5)), (u32)m);
    R(3) = (u32)e;
}

static void br_mbr_reset_cache(cpu_t *c) {
    R(3) = 0;
}

typedef void (*br_fn)(cpu_t *);
/* sr.c: the Speech Recognition Manager on this Mac's speech recognition */
void br_CGEventTapCreate(cpu_t *), br_CGEventTapCreateForPSN(cpu_t *), br_CGEventTapEnable(cpu_t *),
    br_CGEventTapIsEnabled(cpu_t *), br_CGEventTapPostEvent(cpu_t *), br_CGGetEventTapList(cpu_t *),
    br_CGEventPost(cpu_t *), br_CGEventPostToPSN(cpu_t *), br_CGPostKeyboardEvent(cpu_t *),
    br_CGPostScrollWheelEvent(cpu_t *);
void sr_SROpenRecognitionSystem(cpu_t *), sr_SRCloseRecognitionSystem(cpu_t *), sr_SRNewRecognizer(cpu_t *),
    sr_SRGetSpeechSource(cpu_t *), sr_SRStartListening(cpu_t *), sr_SRStopListening(cpu_t *),
    sr_SRSetLanguageModel(cpu_t *), sr_SRGetLanguageModel(cpu_t *), sr_SRContinueRecognition(cpu_t *),
    sr_SRCancelRecognition(cpu_t *), sr_SRIdle(cpu_t *), sr_SRNewLanguageModel(cpu_t *), sr_SRNewPath(cpu_t *),
    sr_SRNewPhrase(cpu_t *), sr_SRNewWord(cpu_t *), sr_SRAddText(cpu_t *), sr_SRAddLanguageObject(cpu_t *),
    sr_SRRemoveLanguageObject(cpu_t *), sr_SRCountItems(cpu_t *), sr_SRGetIndexedItem(cpu_t *),
    sr_SRSetIndexedItem(cpu_t *), sr_SRRemoveIndexedItem(cpu_t *), sr_SREmptyLanguageObject(cpu_t *),
    sr_SRChangeLanguageObject(cpu_t *), sr_SRGetReference(cpu_t *), sr_SRReleaseObject(cpu_t *),
    sr_SRSetProperty(cpu_t *), sr_SRGetProperty(cpu_t *), sr_SRPutLanguageObjectIntoHandle(cpu_t *),
    sr_SRNewLanguageObjectFromHandle(cpu_t *), sr_SRPutLanguageObjectIntoDataFile(cpu_t *),
    sr_SRNewLanguageObjectFromDataFile(cpu_t *), sr_SRDrawText(cpu_t *), sr_SRDrawRecognizedText(cpu_t *),
    sr_SRSpeakText(cpu_t *), sr_SRSpeakAndDrawText(cpu_t *), sr_SRSpeakAndDrawCFString(cpu_t *),
    sr_SRStopSpeech(cpu_t *), sr_SRSpeechBusy(cpu_t *), sr_SRProcessBegin(cpu_t *), sr_SRProcessEnd(cpu_t *);
/* speech.c: the Speech Synthesis Manager on this Mac's */
void br_CountVoices(cpu_t *), br_GetIndVoice(cpu_t *), br_GetVoiceDescription(cpu_t *), br_GetVoiceInfo(cpu_t *),
    br_NewSpeechChannel(cpu_t *), br_DisposeSpeechChannel(cpu_t *), br_SpeakString(cpu_t *), br_SpeakText(cpu_t *),
    br_SpeakBuffer(cpu_t *), br_SpeakCFString(cpu_t *), br_StopSpeech(cpu_t *), br_StopSpeechAt(cpu_t *),
    br_PauseSpeechAt(cpu_t *), br_ContinueSpeech(cpu_t *), br_SpeechBusy(cpu_t *), br_SpeechBusySystemWide(cpu_t *),
    br_SpeechManagerVersion(cpu_t *), br_SetSpeechRate(cpu_t *), br_SetSpeechPitch(cpu_t *), br_GetSpeechRate(cpu_t *),
    br_GetSpeechPitch(cpu_t *), br_SetSpeechInfo(cpu_t *), br_GetSpeechInfo(cpu_t *), br_UseDictionary(cpu_t *),
    br_TextToPhonemes(cpu_t *), br_CopyIdentifierStringForVoiceSpec(cpu_t *),
    br_MakeVoiceSpecForIdentifierString(cpu_t *), br_CopySpeechProperty(cpu_t *), br_SetSpeechProperty(cpu_t *),
    br_CopyPhonemesFromText(cpu_t *), br_UseSpeechDictionary(cpu_t *);

/* 10.4 (Classic's files): its Carbon asks its window server about processes (CPS). Without an answer a menu bar takes a
   process name for a string that isn't there, and crashes. The Process Manager answers; keys go where the front process
   is. */
static void br_cps_ok(cpu_t *c) {
    R(3) = 0;
}

static void cps_psn(ga_t ga, u32 p[2]) { /* { 0, 2 } is the caller */
    get_psn(ga, p);
    if (!p[0] && p[1] == 2) {
        int (*f)(u32 *) = process_manager_sym("GetCurrentProcess");
        if (f) f(p);
    }
}

static void br_CPSGetFrontProcess(cpu_t *c) {
    int (*f)(u32 *) = process_manager_sym("GetFrontProcess");
    u32 p[2] = {0, 0};
    int e = f ? f(p) : -50;
    if (!e) put_psn(ga_of(R(3)), p);
    R(3) = (u32)e;
}

static void br_CPSEqualProcess(cpu_t *c) {
    u32 a[2], b[2];
    if (!R(3) || !R(4)) {
        R(3) = 0;
        return;
    }
    cps_psn(ga_of(R(3)), a);
    cps_psn(ga_of(R(4)), b);
    R(3) = a[0] == b[0] && a[1] == b[1];
}

static void br_CPSGetHiddenProcessCount(cpu_t *c) {
    int k;
    for (k = 3; k < 7; k++)
        if (R(k)) st32(R(k), 0);
    R(3) = 0;
}

static void put_cstr(ga_t ga, ga_t max, const char *s) {
    ga_t n = ga_of(strlen(s));
    if (!ga || !max) return;
    if (n >= max) n = max - 1;
    mem_copyout(ga, s, n);
    st8(ga + n, 0);
}

/* (PSN *, { parent PSN, date (2), flavour, attributes, type, creator, pid } *, path, size, length *, name, size) */
static void br_CPSGetProcessInfo(cpu_t *c) {
#pragma pack(push, 2)

    struct hpi {
        u32 len;
        void *name;
        u32 psn[2], type, sig, mode;
        void *loc;
        u32 size, freemem, lpsn[2], ldate, atime;
        void *appref;
    } r;

#pragma pack(pop)
    int (*f)(const u32 *, struct hpi *) =
        (int (*)(const u32 *, struct hpi *))process_manager_sym("GetProcessInformation");
    int (*gpid)(const u32 *, pid_t *) = process_manager_sym("GetProcessPID");
    OSStatus (*cn)(const u32 *, CFStringRef *) = process_manager_sym("CopyProcessName");
    CFStringRef s = NULL;
    char t[PATH_MAX] = "";
    u32 p[2];
    ga_t w;
    pid_t pid = 0;
    int e;
    if (!R(3) || !f) {
        R(3) = (u32)-50;
        return;
    }
    cps_psn(ga_of(R(3)), p);
    memset(&r, 0, sizeof r);
    r.len = sizeof r;
    if ((e = f(p, &r))) {
        R(3) = (u32)e;
        return;
    }
    if (gpid) gpid(p, &pid);
    if ((w = ga_of(R(4)))) {
        put_psn(w, r.lpsn);
        st32(w + 8, 0);
        st32(w + 12, 0);
        st32(w + 16, pid == getpid() ? 2 : 3);
        st32(w + 20, r.mode & 0x400);
        st32(w + 24, r.type);
        st32(w + 28, r.sig);
        st32(w + 32, (u32)pid);
    }
    if (proc_pidpath(pid, t, sizeof t) <= 0) t[0] = 0;
    if (pid == getpid() && guest_exe_real()) snprintf(t, sizeof t, "%s", guest_exe_real());
    put_cstr(ga_of(R(5)), ga_of(R(6)), t);
    if (R(7)) st32(R(7), (u32)strlen(t));
    t[0] = 0;
    if (cn && !cn(p, &s) && s) {
        CFStringGetCString(s, t, sizeof t, kCFStringEncodingUTF8);
        CFRelease(s);
    }
    put_cstr(ga_of(R(8)), ga_of(R(9)), t);
    R(3) = 0;
}

static const struct {
    const char *lib, *sym;
    br_fn fn;
} g_bridges[] = {
    {"SpeechSynthesis", "_CountVoices", br_CountVoices},
    {"SpeechSynthesis", "_GetIndVoice", br_GetIndVoice},
    {"SpeechSynthesis", "_GetVoiceDescription", br_GetVoiceDescription},
    {"SpeechSynthesis", "_GetVoiceInfo", br_GetVoiceInfo},
    {"SpeechSynthesis", "_NewSpeechChannel", br_NewSpeechChannel},
    {"SpeechSynthesis", "_DisposeSpeechChannel", br_DisposeSpeechChannel},
    {"SpeechSynthesis", "_SpeakString", br_SpeakString},
    {"SpeechSynthesis", "_SpeakText", br_SpeakText},
    {"SpeechSynthesis", "_SpeakBuffer", br_SpeakBuffer},
    {"SpeechSynthesis", "_SpeakCFString", br_SpeakCFString},
    {"SpeechSynthesis", "_StopSpeech", br_StopSpeech},
    {"SpeechSynthesis", "_StopSpeechAt", br_StopSpeechAt},
    {"SpeechSynthesis", "_PauseSpeechAt", br_PauseSpeechAt},
    {"SpeechSynthesis", "_ContinueSpeech", br_ContinueSpeech},
    {"SpeechSynthesis", "_SpeechBusy", br_SpeechBusy},
    {"SpeechSynthesis", "_SpeechBusySystemWide", br_SpeechBusySystemWide},
    {"SpeechSynthesis", "_SpeechManagerVersion", br_SpeechManagerVersion},
    {"SpeechSynthesis", "_SetSpeechRate", br_SetSpeechRate},
    {"SpeechSynthesis", "_SetSpeechPitch", br_SetSpeechPitch},
    {"SpeechSynthesis", "_GetSpeechRate", br_GetSpeechRate},
    {"SpeechSynthesis", "_GetSpeechPitch", br_GetSpeechPitch},
    {"SpeechSynthesis", "_SetSpeechInfo", br_SetSpeechInfo},
    {"SpeechSynthesis", "_GetSpeechInfo", br_GetSpeechInfo},
    {"SpeechSynthesis", "_UseDictionary", br_UseDictionary},
    {"SpeechSynthesis", "_TextToPhonemes", br_TextToPhonemes},
    {"SpeechSynthesis", "_CopyIdentifierStringForVoiceSpec", br_CopyIdentifierStringForVoiceSpec},
    {"SpeechSynthesis", "_MakeVoiceSpecForIdentifierString", br_MakeVoiceSpecForIdentifierString},
    {"SpeechSynthesis", "_CopySpeechProperty", br_CopySpeechProperty},
    {"SpeechSynthesis", "_SetSpeechProperty", br_SetSpeechProperty},
    {"SpeechSynthesis", "_CopyPhonemesFromText", br_CopyPhonemesFromText},
    {"SpeechSynthesis", "_UseSpeechDictionary", br_UseSpeechDictionary},
    {"libSystem", "_notify_post", br_notify_post},
    {"libSystem", "_notify_register_check", br_notify_register_check},
    {"libSystem", "_notify_register_plain", br_notify_register_check},
    {"libSystem", "_notify_register_signal", br_notify_register_signal},
    {"libSystem", "_notify_register_mach_port", br_notify_register_mach_port},
    {"libSystem", "_notify_register_file_descriptor", br_notify_register_file_descriptor},
    {"libSystem", "_notify_register_dispatch", br_notify_register_dispatch},
    {"libSystem", "_notify_check", br_notify_check},
    {"libSystem", "_notify_cancel", br_notify_cancel},
    {"libSystem", "_notify_suspend", br_notify_suspend},
    {"libSystem", "_notify_resume", br_notify_resume},
    {"libSystem", "_notify_get_state", br_notify_get_state},
    {"libSystem", "_notify_set_state", br_notify_set_state},
    {"libSystem", "_notify_monitor_file", br_notify_monitor_file},
    {"libSystem", "_notify_peek", br_notify_peek},
    {"libSystem", "_notify_get_event", br_notify_unsupported},
    {"libSystem", "_confstr", br_confstr},
    {"libSystem", "_confstr$UNIX2003", br_confstr},
    {"libSystem", "_getpwnam", br_getpwnam},
    {"libSystem", "_getpwuid", br_getpwuid},
    {"libSystem", "_getpwnam_r", br_getpwnam_r},
    {"libSystem", "_getpwuid_r", br_getpwuid_r},
    {"libSystem", "_getgrnam", br_getgrnam},
    {"libSystem", "_getgrgid", br_getgrgid},
    {"libSystem", "_getgrnam_r", br_getgrnam_r},
    {"libSystem", "_getgrgid_r", br_getgrgid_r},
    {"libSystem", "_getgrouplist_2", br_getgrouplist_2},
    {"libSystem", "_getgrouplist", br_getgrouplist},
    {"libSystem", "_getservbyname", br_getservbyname},
    {"libSystem", "_getservbyport", br_getservbyport},
    {"libSystem", "_getprotobyname", br_getprotobyname},
    {"libSystem", "_getprotobynumber", br_getprotobynumber},
    {"libSystem", "_mbr_identifier_to_uuid", br_mbr_identifier_to_uuid},
    {"libSystem", "_mbr_uid_to_uuid", br_mbr_uid_to_uuid},
    {"libSystem", "_mbr_gid_to_uuid", br_mbr_gid_to_uuid},
    {"libSystem", "_mbr_uuid_to_id", br_mbr_uuid_to_id},
    {"libSystem", "_mbr_check_membership", br_mbr_check_membership},
    {"libSystem", "_mbr_check_membership_refresh", br_mbr_check_membership},
    {"libSystem", "_mbr_check_membership_by_id", br_mbr_check_membership_by_id},
    {"libSystem", "_mbr_check_service_membership", br_mbr_check_service_membership},
    {"libSystem", "_mbr_reset_cache", br_mbr_reset_cache},
    {"CarbonCore", "_FSGetVolumeInfo", br_FSGetVolumeInfo},
    {"Security", "_SessionGetInfo", br_SessionGetInfo},
    /* 10.4 only (bridge_patch) */
    {"CoreGraphics", "_CPSGetProcessInfo", br_CPSGetProcessInfo},
    {"CoreGraphics", "_CPSGetFrontProcess", br_CPSGetFrontProcess},
    {"CoreGraphics", "_CPSGetKeyFocusProcess", br_CPSGetFrontProcess},
    {"CoreGraphics", "_CPSEqualProcess", br_CPSEqualProcess},
    {"CoreGraphics", "_CPSGetHiddenProcessCount", br_CPSGetHiddenProcessCount},
    {"CoreGraphics", "_CPSSetNotifications", br_cps_ok},
    {"CoreGraphics", "_CPSClearNotifications", br_cps_ok},
    {"CoreGraphics", "_CPSSetProcessAttributes", br_cps_ok},
    {"CoreGraphics", "_CPSSetProcessAttributesForPSN", br_cps_ok},
    {"CoreGraphics", "_CPSSignalAppReady", br_cps_ok},
    {"CoreGraphics", "_CPSStealKeyFocus", br_cps_ok},
    {"CoreGraphics", "_CPSReleaseKeyFocus", br_cps_ok},
    /* the check-in with the window server (the process is registered already: cgs.c make_foreground), and then its
       number, which HIServices names a port after: without the number it was "Processes-0.0" for everyone, and the
       second program that showed an alert was ended by abort() */
    {"CoreGraphics", "_CPSRegisterWithServer", br_cps_ok},
    {"CoreGraphics", "_CPSGetCurrentProcess", br_GetCurrentProcess},
    {"CoreFoundation", "___CFCopyEthernetAddrString", br_CFCopyEthernetAddrString}, /* (10.4 only) */
    {"HIServices", "_GetCurrentProcess", br_GetCurrentProcess},
    {"HIServices", "_GetNextProcess", br_GetNextProcess},
    {"HIServices", "_SetFrontProcess", br_SetFrontProcess},
    {"HIServices", "_IsProcessVisible", br_IsProcessVisible},
    {"HIServices", "_GetProcessPID", br_GetProcessPID},
    {"HIServices", "_GetProcessForPID", br_GetProcessForPID},
    {"HIServices", "_SameProcess", br_SameProcess},
    {"HIServices", "_GetProcessInformation", br_GetProcessInformation},
    {"LaunchServices", "__LSApplicationCheckIn", br_LSApplicationCheckIn},
    {"LaunchServices", "__LSCopyApplicationInformation", br_LSCopyApplicationInformation},
    {"LaunchServices", "__LSCopyApplicationArray", br_LSCopyApplicationArray},
    {"LaunchServices", "__LSCopyFrontApplication", br_LSCopyFrontApplication},
    {"LaunchServices", "__LSCopyApplicationArrayInFrontToBackOrder", br_LSCopyApplicationArrayInFrontToBackOrder},
    {"LaunchServices", "__LSCopyApplicationInformationItem", br_LSCopyApplicationInformationItem},
    /* (tap.c) */
    {"LaunchServices", "__LSCopyMetaApplicationInformationItem", br_LSCopyMetaApplicationInformationItem},
    {"CoreGraphics", "_CGEventTapCreate", br_CGEventTapCreate},
    {"CoreGraphics", "_CGEventTapCreateForPSN", br_CGEventTapCreateForPSN},
    {"CoreGraphics", "_CGEventTapEnable", br_CGEventTapEnable},
    {"CoreGraphics", "_CGEventTapIsEnabled", br_CGEventTapIsEnabled},
    {"CoreGraphics", "_CGEventTapPostEvent", br_CGEventTapPostEvent},
    {"CoreGraphics", "_CGGetEventTapList", br_CGGetEventTapList},
    {"CoreGraphics", "_CGEventPost", br_CGEventPost},
    {"CoreGraphics", "_CGEventPostToPSN", br_CGEventPostToPSN},
    {"CoreGraphics", "_CGPostKeyboardEvent", br_CGPostKeyboardEvent},
    {"CoreGraphics", "_CGPostScrollWheelEvent", br_CGPostScrollWheelEvent},
    {"SpeechRecognition", "_SROpenRecognitionSystem", sr_SROpenRecognitionSystem},
    {"SpeechRecognition", "_SRCloseRecognitionSystem", sr_SRCloseRecognitionSystem},
    {"SpeechRecognition", "_SRNewRecognizer", sr_SRNewRecognizer},
    {"SpeechRecognition", "_SRGetSpeechSource", sr_SRGetSpeechSource},
    {"SpeechRecognition", "_SRStartListening", sr_SRStartListening},
    {"SpeechRecognition", "_SRStopListening", sr_SRStopListening},
    {"SpeechRecognition", "_SRSetLanguageModel", sr_SRSetLanguageModel},
    {"SpeechRecognition", "_SRGetLanguageModel", sr_SRGetLanguageModel},
    {"SpeechRecognition", "_SRContinueRecognition", sr_SRContinueRecognition},
    {"SpeechRecognition", "_SRCancelRecognition", sr_SRCancelRecognition},
    {"SpeechRecognition", "_SRIdle", sr_SRIdle},
    {"SpeechRecognition", "_SRNewLanguageModel", sr_SRNewLanguageModel},
    {"SpeechRecognition", "_SRNewPath", sr_SRNewPath},
    {"SpeechRecognition", "_SRNewPhrase", sr_SRNewPhrase},
    {"SpeechRecognition", "_SRNewWord", sr_SRNewWord},
    {"SpeechRecognition", "_SRAddText", sr_SRAddText},
    {"SpeechRecognition", "_SRAddLanguageObject", sr_SRAddLanguageObject},
    {"SpeechRecognition", "_SRRemoveLanguageObject", sr_SRRemoveLanguageObject},
    {"SpeechRecognition", "_SRCountItems", sr_SRCountItems},
    {"SpeechRecognition", "_SRGetIndexedItem", sr_SRGetIndexedItem},
    {"SpeechRecognition", "_SRSetIndexedItem", sr_SRSetIndexedItem},
    {"SpeechRecognition", "_SRRemoveIndexedItem", sr_SRRemoveIndexedItem},
    {"SpeechRecognition", "_SREmptyLanguageObject", sr_SREmptyLanguageObject},
    {"SpeechRecognition", "_SRChangeLanguageObject", sr_SRChangeLanguageObject},
    {"SpeechRecognition", "_SRGetReference", sr_SRGetReference},
    {"SpeechRecognition", "_SRReleaseObject", sr_SRReleaseObject},
    {"SpeechRecognition", "_SRSetProperty", sr_SRSetProperty},
    {"SpeechRecognition", "_SRGetProperty", sr_SRGetProperty},
    {"SpeechRecognition", "_SRPutLanguageObjectIntoHandle", sr_SRPutLanguageObjectIntoHandle},
    {"SpeechRecognition", "_SRNewLanguageObjectFromHandle", sr_SRNewLanguageObjectFromHandle},
    {"SpeechRecognition", "_SRPutLanguageObjectIntoDataFile", sr_SRPutLanguageObjectIntoDataFile},
    {"SpeechRecognition", "_SRNewLanguageObjectFromDataFile", sr_SRNewLanguageObjectFromDataFile},
    {"SpeechRecognition", "_SRDrawText", sr_SRDrawText},
    {"SpeechRecognition", "_SRDrawRecognizedText", sr_SRDrawRecognizedText},
    {"SpeechRecognition", "_SRSpeakText", sr_SRSpeakText},
    {"SpeechRecognition", "_SRSpeakAndDrawText", sr_SRSpeakAndDrawText},
    {"SpeechRecognition", "_SRSpeakAndDrawCFString", sr_SRSpeakAndDrawCFString},
    {"SpeechRecognition", "_SRStopSpeech", sr_SRStopSpeech},
    {"SpeechRecognition", "_SRSpeechBusy", sr_SRSpeechBusy},
    {"SpeechRecognition", "_SRProcessBegin", sr_SRProcessBegin},
    {"SpeechRecognition", "_SRProcessEnd", sr_SRProcessEnd},
    {"SpeechRecognition", "_SRAddLMObject", sr_SRAddLanguageObject},
    {"SpeechRecognition", "_SRChangeLMObject", sr_SRChangeLanguageObject},
    {"SpeechRecognition", "_SREmptyLMObject", sr_SREmptyLanguageObject},
    {"SpeechRecognition", "_SRGetIndItem", sr_SRGetIndexedItem},
    {"SpeechRecognition", "_SRRemoveIndItem", sr_SRRemoveIndexedItem},
    {"SpeechRecognition", "_SRRemoveLMObject", sr_SRRemoveLanguageObject},
    {"SpeechRecognition", "_SRSetIndItem", sr_SRSetIndexedItem},
    {"SpeechRecognition", "_SRAbortRecognition", sr_SRCancelRecognition},
};

#define NBR (sizeof g_bridges / sizeof g_bridges[0])

/* the library's name as the table writes it: the file name without ".dylib", a version or ".prebridge" */
static void libkey(const char *file, char *out, size_t n) {
    char *d;
    snprintf(out, n, "%s", file);
    if ((d = strstr(out, ".prebridge"))) *d = 0;
    if ((d = strstr(out, ".dylib"))) *d = 0;
    if ((d = strchr(out, '.'))) *d = 0; /* libSystem.B -> libSystem */
}

int bridge_wants(const char *file) {
    char k[256];
    u32 i;
    libkey(file, k, sizeof k);
    for (i = 0; i < NBR; i++)
        if (!strcmp(g_bridges[i].lib, k)) return 1;
    return 0;
}

void bridge_patch(const char *file, ga_t addr, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    char k[256];
    u32 i, n = 0;
    if (getenv("PPCX_NO_BRIDGES")) return;
    libkey(file, k, sizeof k);
    for (i = 0; i < NBR; i++) {
        u32 v;
        if (strcmp(g_bridges[i].lib, k) || !(v = lookup(ctx, g_bridges[i].sym))) continue;
        if (!strncmp(g_bridges[i].sym, "_CPS", 4) && !guest_tiger()) continue;
        if (!strcmp(k, "SpeechRecognition") && getenv("PPCX_NO_SR")) continue; /* (sr.c) */
        if (!strcmp(k, "CoreGraphics") && getenv("PPCX_NO_EVENTTAPS")) continue; /* (tap.c) */
        st32(addr + v, 0x04000000u | HC_RET | (BR_BASE + i));
        n++;
    }
    TR(1, "[bridge] %s: %u functions bridged\n", file, n);
}

int bridge_call(cpu_t *c, u32 n) {
    if (n < BR_BASE || n - BR_BASE >= NBR) return -1;
    TR(2, "[bridge] %s\n", g_bridges[n - BR_BASE].sym);
    g_bridges[n - BR_BASE].fn(c);
    /* an error: sign-extended */
    if (WSZ == 8 && (u32)R(3) >= TOP64_LO && !((u64)R(3) >> 32)) R(3) = canon(ga_of(R(3)));
    return 0;
}

/* PBHGetVInfo / PBXGetVolInfo with ioVolIndex > 0 (volume enumeration; liboah's volindex fix): the 10.6 File
   Manager walks a volume list that the coreservicesd agent fills, and once that agent had been restarted the
   list stayed empty (index 1 said nsvErr: Zoo Tycoon 2 found no disc, a test no volume). The n-th volume of the
   mount table (startup disk first, as FSGetVolumeInfo answers) is asked for by vRefNum instead, and the index
   is put back. Both blocks keep ioVRefNum at 22 and ioVolIndex at 28. PPCX_NO_VOLINDEXFIX=1: as before. */
static __thread ga_t t_vi_pb;
static __thread int t_vi_idx;

int bridge_volindex_on(void) {
    return !getenv("PPCX_NO_VOLINDEXFIX");
}

void bridge_volindex_fix(cpu_t *c) {
    ga_t pb = ga_of(c->gpr[3]);
    int idx, n;
    struct statfs *m;
    short v;
    t_vi_pb = 0;
    if (!pb || !mem_mapped(pb, 32) || (idx = (short)ld16(pb + 28)) <= 0) return;
    n = mount_list(&m);
    /* nsvErr past the end */
    if (idx > n) {
        st16(pb + 16, (u16)-35);
        hook_skip((u32)-35);
        return;
    }
    if (vref_for(c, m[idx - 1].f_mntonname, 0, &v)) return;
    c->gpr[3] = pb; /* (vref_for's calls clobber r3) */
    st16(pb + 22, (u16)v);
    st16(pb + 28, 0);
    t_vi_pb = pb;
    t_vi_idx = idx;
}

void bridge_volindex_ret(cpu_t *c, ga_t a0) {
    if (getenv("PPCX_VITRACE") && a0 && mem_mapped(a0, 80)) {
        int i;
        fprintf(stderr, "[vinfo] r3=%d pb:", (int)c->gpr[3]);
        for (i = 0; i < 80; i += 4) fprintf(stderr, " %08x", ld32(a0 + i));
        fprintf(stderr, "\n");
    }
    if (a0 && c->gpr[3] == 0 && mem_mapped(a0, 64) && !getenv("PPCX_NO_VIPIN")) {
        /* the classic counts pinned to 2 GB, as large-volume support documents for PBHGetVInfo: ioVNmAlBlks
           (46) and ioVFrBlk (62) times ioVAlBlkSiz (48) at most 0x7fffffff. 10.6 scales the block size but
           not the counts, and Zoo Tycoon 2 multiplies them in 32 bits: free space on a 112 GB disk came out
           as 481 MB and it would not start ("requires at least 500 MB"). */
        u32 bs = ld32(a0 + 48), cap = bs ? 0x7fffffffu / bs : 0;
        u16 tot = ld16(a0 + 46), fr = ld16(a0 + 62);
        if (cap && cap < 0xffff) {
            if (fr > cap) st16(a0 + 62, (u16)cap);
            if (tot > cap || tot == 0 || tot < fr) st16(a0 + 46, (u16)cap);
        }
    }
    if (t_vi_pb && t_vi_pb == a0) st16(t_vi_pb + 28, (u16)t_vi_idx);
    t_vi_pb = 0;
}
