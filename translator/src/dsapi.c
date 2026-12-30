/* dsapi.c - 10.6's DirectoryService C API on this macOS.
   The guest's DirectoryService.framework talks to a DirectoryService daemon over Mach, and this macOS has none
   (opendirectoryd speaks something else): dsOpenDirService failed (eServerNotRunning, -14270), and so did
   everything after it. Rosetta on 10.6 failed the same way (-14950), so a PPC app never had it there either.
   Keynote '09 uses it for "Require password to exit show": it looks the user up in the authentication search
   node (RecordName, AppleMetaNodeLocation, AuthenticationHint) and checks the typed password with
   dsDoDirNodeAuth - without the API the check can never pass, so the show could only be left by force quitting.

   Here the calls that reached the daemon are answered with this Mac's Open Directory (CFOpenDirectory): the
   record and attribute names and the match types are the same strings and numbers in both APIs. The record-list
   buffer uses a private layout (it is only read back by the hooked dsGet*Entry calls); the entries those return
   are single guest malloc blocks in 10.6's layout, so the guest's own dsDealloc* (free) release them. The
   buffer, data-list and path utilities are local code in the guest framework and run as they are.
   A password is read from the guest's buffer only for the check, never logged, and wiped afterwards.
   PPCX_NO_DSBRIDGE turns this off; PPCX_DSLOG logs the calls. */
#include "ppcx.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CFOpenDirectory/CFOpenDirectory.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define DIRREF 0x42440001u
#define NODEBASE 0x42450000u
#define NNODES 64
#define ALBASE 0x50000000u /* attribute-list ref: a record's offset in the buffer */
#define VLBASE 0x60000000u /* value-list ref: an attribute's offset in the buffer */
#define CTXBASE 0x42470000u
#define NCTX 16
#define TAG_NODES 0x42484e44u /* 'BHND' */
#define TAG_RECS 0x42485243u /* 'BHRC' */

enum {
    eDSNoErr = 0,
    eDSNodeNotFound = -14008,
    eDSInvalidIndex = -14061,
    eDSIndexOutOfRange = -14062,
    eDSInvalidDirRef = -14073,
    eDSInvalidNodeRef = -14074,
    eDSInvalidAttrListRef = -14076,
    eDSInvalidAttrValueRef = -14077,
    eDSInvalidContinueData = -14078,
    eDSInvalidBuffFormat = -14079,
    eDSAuthFailed = -14090,
    eDSAuthMethodNotSupported = -14091,
    eDSAuthUnknownUser = -14098,
    eDSNullParameter = -14200,
    eDSNullDataBuff = -14201,
    eDSBufferTooSmall = -14260,
    eNotHandledByThisNode = -14292
};

typedef struct {
    int used;
    char path[512];
    ODNodeRef node;
    int search;
} dsnode_t;

typedef struct {
    int used;
    CFArrayRef recs;
    CFIndex next;
} dsctx_t;

static dsnode_t g_nodes[NNODES];
static dsctx_t g_ctx[NCTX];
static pthread_mutex_t g_ds_lock = PTHREAD_MUTEX_INITIALIZER;

int ds_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_DSBRIDGE") ? 0 : 1;
    return v;
}

static int dslog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_DSLOG") ? 1 : 0;
    return v;
}

#define DL(...)                                            \
    do {                                                   \
        if (dslog()) fprintf(stderr, "[ds] " __VA_ARGS__); \
    } while (0)

static u32 guest_symbol(const char *lib, const char *sym, u32 *cache) {
    if (!*cache) *cache = guest_sym(lib, sym);
    return *cache;
}

static ga_t gmalloc(cpu_t *c, u32 n) {
    static u32 f;
    ga_t a[1] = {gint(n ? n : 1)};
    return guest_symbol("libSystem.B.dylib", "_malloc", &f) ? guest_call(c, f, 1, a) : 0;
}

static void gfree(cpu_t *c, ga_t p) {
    static u32 f;
    ga_t a[1] = {p};
    if (p && guest_symbol("libSystem.B.dylib", "_free", &f)) guest_call(c, f, 1, a);
}

static dsnode_t *node_get(u32 r) {
    u32 i = r - NODEBASE;
    if ((r & ~(reg_t)0xffffu) != NODEBASE || i >= NNODES || !g_nodes[i].used) return NULL;
    return &g_nodes[i];
}

/* a guest tDataList as host strings (the guest's own dsGetPathFromList joins them) */
static int list_strings(cpu_t *c, ga_t list, char out[][256], int max) {
    static u32 fpath;
    u32 m, sep;
    ga_t a[3], s;
    int n = 0;
    char *p, *q;
    if (!list || !guest_symbol("DirectoryService", "_dsGetPathFromList", &fpath)) return 0;
    m = guest_scratch_mark();
    sep = guest_scratch(4);
    (*(u8 *)GPTR(sep)) = 0x1f;
    a[0] = DIRREF;
    a[1] = list;
    a[2] = sep;
    s = guest_call(c, fpath, 3, a);
    guest_scratch_release(m);
    if (!s) return 0;
    p = (char *)GPTR(s);
    if (*p == 0x1f) p++;
    while (p && *p && n < max) {
        q = strchr(p, 0x1f);
        snprintf(out[n], 256, "%.*s", q ? (int)(q - p) : (int)strlen(p), p);
        n++;
        p = q ? q + 1 : NULL;
    }
    gfree(c, s);
    return n;
}

static CFStringRef cfstr(const char *s) {
    return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
}

static ODNodeRef node_open(dsnode_t *d) {
    CFErrorRef err = NULL;
    if (d->node) return d->node;
    if (d->search)
        d->node = ODNodeCreateWithNodeType(NULL, kODSessionDefault, kODNodeTypeAuthentication, &err);
    else {
        CFStringRef p = cfstr(d->path);
        d->node = ODNodeCreateWithName(NULL, kODSessionDefault, p, &err);
        CFRelease(p);
    }
    if (err) CFRelease(err);
    return d->node;
}

/* Callers that live with the API failing, as they did before: 10.6's CSIdentity code (OSServices) went from
   the error to its own fallback (idq); with answers it took another path and trapped in CoreFoundation. The other
   10.6 libraries that link the API are kept on the failure too until each is checked. Their dsOpenDirService
   runs as it is (and fails), so no reference of ours reaches them. */
static int ds_keep_failing(u32 lr) {
    static const char *const libs[] = {"AddressBook", "Admin", "BEEP", "DSObjCWrappers", "PrintingPrivate",
        "ScreenSharing", "SetupAssistantSupport", "SoftwareUpdate", "SystemMigration", "Security", "SecurityFoundation",
        NULL};
    char b[256], *p;
    int i;
    if (getenv("PPCX_DSBRIDGE_ALL")) return 0;
    sys_where(lr, b, sizeof b);
    if ((p = strchr(b, '+'))) *p = 0;
    for (i = 0; libs[i]; i++)
        if (!strcmp(b, libs[i])) return 1;
    return 0;
}

/* dsOpenDirService(tDirReference *) */
void ds_open(cpu_t *c) {
    ga_t out = ga_of(c->gpr[3]);
    if (ds_keep_failing(c->lr)) {
        DL("dsOpenDirService from %#llx: left to fail\n", (u64)c->lr);
        return;
    }
    if (!out) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    st32(out, DIRREF);
    DL("dsOpenDirService\n");
    hook_skip(0);
}

#define ARG8 ldp(ga_of(c->gpr[1]) + 14 * WSZ) /* the ninth and tenth arguments */
#define ARG9 ldp(ga_of(c->gpr[1]) + 15 * WSZ)

static int ours(u32 r) {
    return r == DIRREF || node_get(r) != NULL;
}

void ds_close(cpu_t *c) {
    if (c->gpr[3] != DIRREF) return;
    hook_skip(0);
}

void ds_verify(cpu_t *c) {
    if (c->gpr[3] != DIRREF) return;
    hook_skip(0);
}

void ds_nodecount(cpu_t *c) {
    ga_t o = ga_of(c->gpr[4]);
    if (c->gpr[3] != DIRREF) return;
    if (o) st32(o, 3);
    hook_skip(0);
}

/* dsFindDirNodes(dirRef, buf, pattern, matchType, &count, &ctx): the search, authentication search, local
   and contacts nodes name themselves; a pattern is matched by name. */
void ds_findnodes(cpu_t *c) {
    ga_t buf = ga_of(c->gpr[4]), pat = ga_of(c->gpr[5]);
    u32 mt = c->gpr[6];
    ga_t pc = ga_of(c->gpr[7]), px = ga_of(c->gpr[8]);
    u32 n = 0, o, sz;
    const char *names[4];
    char ps[4][256];
    int i, np;
    if (c->gpr[3] != DIRREF) return;
    if (!buf) {
        hook_skip((u32)eDSNullDataBuff);
        return;
    }
    switch (mt) {
    /* (authentication) search node */
    case 0x2201:
    case 0x2202: names[n++] = "/Search"; break;
    /* eDSLocalNodeNames */
    case 0x2200: names[n++] = "/Local/Default"; break;
    /* contacts search */
    case 0x2204:
    case 0x2205: names[n++] = "/Search/Contacts"; break;
    case 0x2206: names[n++] = "/Search/Network"; break;
    /* eDSLocalHostedNodes */
    case 0x2203: names[n++] = "/Local/Default"; break;
    default:
        np = list_strings(c, pat, ps, 4);
        if (np) {
            static char one[1040];
            size_t l = 0;
            for (i = 0; i < np; i++) l += (size_t)snprintf(one + l, sizeof one - l, "/%s", ps[i]);
            if (!strcmp(one, "/Local/Default") || !strcmp(one, "/Search") || !strcmp(one, "/Search/Contacts"))
                names[n++] = one;
        } else {
            names[n++] = "/Search";
            names[n++] = "/Local/Default";
            names[n++] = "/Search/Contacts";
        }
    }
    sz = ld32(buf);
    o = 8;
    for (i = 0; i < (int)n; i++) {
        u32 l = strlen(names[i]);
        if (o + 2 + l > sz) {
            hook_skip((u32)eDSBufferTooSmall);
            return;
        }
        o += 2 + l;
    }
    st32(buf + 8, TAG_NODES);
    st32(buf + 12, n);
    o = 16;
    for (i = 0; i < (int)n; i++) {
        u32 l = strlen(names[i]);
        st16(buf + 8 + o - 8, l);
        memcpy((u8 *)GPTR(buf + o + 2), names[i], l);
        o += 2 + l;
    }
    st32(buf + 4, o - 8);
    if (pc) st32(pc, n);
    if (px) st32(px, 0);
    DL("dsFindDirNodes type %#x -> %u\n", mt, n);
    hook_skip(0);
}

/* dsGetDirNodeName(dirRef, buf, index, &dataList): the guest's dsBuildFromPath makes the list */
void ds_nodename(cpu_t *c) {
    static u32 fbuild;
    ga_t buf = ga_of(c->gpr[4]);
    u32 idx = c->gpr[5];
    ga_t out = ga_of(c->gpr[6]);
    u32 n;
    ga_t o;
    u32 i, l, m, gs;
    ga_t a[3], r;
    if (c->gpr[3] != DIRREF) return;
    if (!buf || !out) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    if (ld32(buf + 8) != TAG_NODES) {
        hook_skip((u32)eDSInvalidBuffFormat);
        return;
    }
    n = ld32(buf + 12);
    if (idx < 1 || idx > n) {
        hook_skip((u32)eDSIndexOutOfRange);
        return;
    }
    for (o = buf + 16, i = 1; i < idx; i++) o += 2 + ld16(o);
    l = ld16(o);
    if (!guest_symbol("DirectoryService", "_dsBuildFromPath", &fbuild)) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    m = guest_scratch_mark();
    gs = guest_scratch(l + 4);
    memcpy((u8 *)GPTR(gs), (u8 *)GPTR(o + 2), l);
    (*(u8 *)GPTR(gs + l)) = 0;
    (*(u8 *)GPTR(gs + l + 1)) = '/';
    a[0] = DIRREF;
    a[1] = gs;
    a[2] = gs + l + 1;
    r = guest_call(c, fbuild, 3, a);
    guest_scratch_release(m);
    stp(out, r);
    hook_skip(r ? 0 : (u32)eDSNullParameter);
}

/* dsOpenDirNode(dirRef, dataList, &nodeRef) */
void ds_opennode(cpu_t *c) {
    ga_t list = ga_of(c->gpr[4]), out = ga_of(c->gpr[5]);
    char ps[16][256], path[512] = "";
    int n, i;
    if (c->gpr[3] != DIRREF) return;
    if (!list || !out) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    n = list_strings(c, list, ps, 16);
    for (i = 0; i < n; i++) {
        strlcat(path, "/", sizeof path);
        strlcat(path, ps[i], sizeof path);
    }
    if (!n) {
        hook_skip((u32)eDSNodeNotFound);
        return;
    }
    pthread_mutex_lock(&g_ds_lock);
    for (i = 0; i < NNODES && g_nodes[i].used; i++);
    if (i == NNODES) {
        pthread_mutex_unlock(&g_ds_lock);
        hook_skip((u32)eDSNodeNotFound);
        return;
    }
    memset(&g_nodes[i], 0, sizeof g_nodes[i]);
    g_nodes[i].used = 1;
    strlcpy(g_nodes[i].path, path, sizeof g_nodes[i].path);
    g_nodes[i].search = !strcmp(path, "/Search");
    pthread_mutex_unlock(&g_ds_lock);
    if (!node_open(&g_nodes[i])) {
        g_nodes[i].used = 0;
        DL("dsOpenDirNode %s: not found\n", path);
        hook_skip((u32)eDSNodeNotFound);
        return;
    }
    st32(out, NODEBASE + i);
    DL("dsOpenDirNode %s -> %#x\n", path, NODEBASE + i);
    hook_skip(0);
}

void ds_closenode(cpu_t *c) {
    dsnode_t *d = node_get(c->gpr[3]);
    if (!d) return;
    pthread_mutex_lock(&g_ds_lock);
    if (d->node) CFRelease(d->node);
    d->node = NULL;
    d->used = 0;
    pthread_mutex_unlock(&g_ds_lock);
    hook_skip(0);
}

/* the record-list buffer: 'BHRC', count, then per record: u32 size, u16+name, u16+type, u32 attrs,
   per attribute: u16+name, u32 values, per value: u32+bytes */
typedef struct {
    u8 *p;
    u32 n, cap;
} wbuf;

static void wput(wbuf *w, const void *d, u32 n) {
    if (w->n + n > w->cap) {
        w->cap = (w->n + n) * 2 + 256;
        w->p = realloc(w->p, w->cap);
    }
    memcpy(w->p + w->n, d, n);
    w->n += n;
}

static void w32(wbuf *w, u32 v) {
    u8 b[4] = {v >> 24, v >> 16, v >> 8, v};
    wput(w, b, 4);
}

static void wstr16(wbuf *w, const char *s) {
    u32 l = strlen(s);
    u8 b[2] = {l >> 8, l};
    wput(w, b, 2);
    wput(w, s, l);
}

static char *cstr(CFStringRef s, char *b, size_t n) {
    b[0] = 0;
    if (s) CFStringGetCString(s, b, n, kCFStringEncodingUTF8);
    return b;
}

static void enc_value(wbuf *w, CFTypeRef v) {
    char b[4096];
    if (CFGetTypeID(v) == CFStringGetTypeID()) {
        cstr(v, b, sizeof b);
        w32(w, strlen(b));
        wput(w, b, strlen(b));
    } else if (CFGetTypeID(v) == CFDataGetTypeID()) {
        u32 l = CFDataGetLength(v);
        w32(w, l);
        wput(w, CFDataGetBytePtr(v), l);
    } else
        w32(w, 0);
}

/* Adds record r to buffer w in the layout of dsGetRecordList, with the attributes asked for (infoonly: their names
   without values). */
static void enc_record(wbuf *w, ODRecordRef r, char attrs[][256], int na, int infoonly) {
    char b[1024];
    u32 start = w->n, cnt = 0, cntat;
    int i, all = 0;
    CFDictionaryRef d = NULL;
    CFErrorRef err = NULL;
    w32(w, 0);
    wstr16(w, cstr(ODRecordGetRecordName(r), b, sizeof b));
    wstr16(w, cstr(ODRecordGetRecordType(r), b, sizeof b));
    cntat = w->n;
    w32(w, 0);
    for (i = 0; i < na; i++)
        if (!strcmp(attrs[i], "dsAttrTypeStandard:All") || !strcmp(attrs[i], "dsAttributesAll") ||
            !strcmp(attrs[i], "dsAttributesStandardAll") || !strcmp(attrs[i], "dsAttrTypeNative:All"))
            all = 1;
    if (all) d = ODRecordCopyDetails(r, NULL, &err);
    if (err) {
        CFRelease(err);
        err = NULL;
    }
    if (d) {
        CFIndex k, nk = CFDictionaryGetCount(d);
        const void **ks = malloc(sizeof(void *) * (nk + 1)), **vs = malloc(sizeof(void *) * (nk + 1));
        CFDictionaryGetKeysAndValues(d, ks, vs);
        for (k = 0; k < nk; k++) {
            CFArrayRef va = vs[k];
            CFIndex j, nv = CFGetTypeID(va) == CFArrayGetTypeID() ? CFArrayGetCount(va) : 0;
            wstr16(w, cstr(ks[k], b, sizeof b));
            w32(w, infoonly ? 0 : nv);
            for (j = 0; !infoonly && j < nv; j++) enc_value(w, CFArrayGetValueAtIndex(va, j));
            cnt++;
        }
        free(ks);
        free(vs);
        CFRelease(d);
    } else
        for (i = 0; i < na; i++) {
            CFStringRef an = cfstr(attrs[i]);
            CFArrayRef va = ODRecordCopyValues(r, an, &err);
            CFIndex j, nv;
            if (err) {
                CFRelease(err);
                err = NULL;
            }
            if (!va && (!strcmp(attrs[i], "dsAttrTypeStandard:RecordType") ||
                           !strcmp(attrs[i], "dsAttrTypeStandard:RecordName"))) {
                /* DirectoryService answered these for every record; Open Directory keeps them outside the attributes
                   (CSIdentity compared the type with CFEqual and trapped on NULL) */
                CFStringRef v = attrs[i][25] == 'T' ? ODRecordGetRecordType(r) : ODRecordGetRecordName(r);
                if (v) va = CFArrayCreate(NULL, (const void **)&v, 1, &kCFTypeArrayCallBacks);
            }
            if (!va && strcmp(attrs[i], "dsAttrTypeStandard:AuthenticationHint")) {
                CFRelease(an);
                continue;
            }
            nv = va ? CFArrayGetCount(va) : 0; /* AuthenticationHint: present and empty, as 10.6 answered */
            wstr16(w, attrs[i]);
            w32(w, infoonly ? 0 : nv);
            for (j = 0; !infoonly && j < nv; j++) enc_value(w, CFArrayGetValueAtIndex(va, j));
            if (va) CFRelease(va);
            CFRelease(an);
            cnt++;
        }
    w->p[cntat] = cnt >> 24;
    w->p[cntat + 1] = cnt >> 16;
    w->p[cntat + 2] = cnt >> 8;
    w->p[cntat + 3] = cnt;
    {
        u32 sz = w->n - start;
        w->p[start] = sz >> 24;
        w->p[start + 1] = sz >> 16;
        w->p[start + 2] = sz >> 8;
        w->p[start + 3] = sz;
    }
}

/* dsGetRecordList(node, buf, recNames, matchType, recTypes, attrTypes, attrInfoOnly, &recCount, &ctx) */
static void node_str(ga_t n, char *out, size_t sz) { /* a guest tDataNode's text */
    u32 l = n ? ld32(n + 4) : 0;
    if (l >= sz) l = sz - 1;
    if (l) memcpy(out, (u8 *)GPTR(n + 8), l);
    out[l] = 0;
}

/* a record list (by RecordName) or an attribute-value search (by anode's attribute, values from the list ln or
   the single node pnode) */
static void rl_common(cpu_t *c, u32 nr, ga_t buf, ga_t ln, ga_t pnode, ga_t anode, u32 mt, ga_t lt, ga_t la, u32 info,
    ga_t pcnt, ga_t pctx) {
    u32 want, cx, sz, got = 0;
    char mattr[256] = "";
    char names[32][256], types[16][256], attrs[64][256];
    dsnode_t *d = node_get(nr);
    dsctx_t *x = NULL;
    int nn, nt, na, i;
    CFIndex k, total;
    wbuf w = {0};
    if (!d) return;
    if (!buf || !pcnt) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    want = ld32(pcnt);
    cx = pctx ? ld32(pctx) : 0;
    sz = ld32(buf);
    nn = list_strings(c, ln, names, 32);
    nt = list_strings(c, lt, types, 16);
    na = list_strings(c, la, attrs, 64);
    if (pnode) {
        node_str(pnode, names[0], sizeof names[0]);
        nn = 1;
    }
    if (anode) node_str(anode, mattr, sizeof mattr);
    if (cx) {
        u32 i2 = cx - CTXBASE;
        if ((cx & ~(reg_t)0xffffu) != CTXBASE || i2 >= NCTX || !g_ctx[i2].used) {
            hook_skip((u32)eDSInvalidContinueData);
            return;
        }
        x = &g_ctx[i2];
    } else {
        CFMutableArrayRef qv = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks),
                          qt = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFErrorRef err = NULL;
        ODQueryRef q;
        CFArrayRef res = NULL;
        int any = 0;
        for (i = 0; i < nn; i++) {
            CFStringRef s;
            if (!strcmp(names[i], "dsRecordsAll")) any = 1;
            s = cfstr(names[i]);
            CFArrayAppendValue(qv, s);
            CFRelease(s);
        }
        for (i = 0; i < nt; i++) {
            CFStringRef s = cfstr(types[i]);
            CFArrayAppendValue(qt, s);
            CFRelease(s);
        }
        if (node_open(d) && nt) {
            CFStringRef qa = mattr[0] ? cfstr(mattr) : CFRetain(kODAttributeTypeRecordName);
            if (mt == 0x0001) any = 1; /* eDSAnyMatch */
            q = ODQueryCreateWithNode(NULL, d->node, qt, any ? NULL : qa, any ? kODMatchAny : (ODMatchType)mt,
                any ? NULL : qv, NULL, 0, &err);
            CFRelease(qa);
            if (err) {
                CFRelease(err);
                err = NULL;
            }
            if (q) {
                res = ODQueryCopyResults(q, false, &err);
                if (err) {
                    CFRelease(err);
                    err = NULL;
                }
                CFRelease(q);
            }
        }
        CFRelease(qv);
        CFRelease(qt);
        pthread_mutex_lock(&g_ds_lock);
        for (i = 0; i < NCTX && g_ctx[i].used; i++);
        if (i == NCTX) {
            pthread_mutex_unlock(&g_ds_lock);
            if (res) CFRelease(res);
            hook_skip((u32)eDSInvalidContinueData);
            return;
        }
        g_ctx[i].used = 1;
        g_ctx[i].recs = res;
        g_ctx[i].next = 0;
        x = &g_ctx[i];
        pthread_mutex_unlock(&g_ds_lock);
        if (dslog())
            for (i = 0; i < na; i++) DL("  attr %s\n", attrs[i]);
        DL("record search %s=%s type %s match %#x -> %ld\n", mattr[0] ? mattr : "RecordName", nn ? names[0] : "-",
            nt ? types[0] : "-", mt, res ? (long)CFArrayGetCount(res) : -1L);
    }
    total = x->recs ? CFArrayGetCount(x->recs) : 0;
    w32(&w, TAG_RECS);
    w32(&w, 0);
    for (k = x->next; k < total && (!want || got < want); k++) {
        u32 before = w.n;
        enc_record(&w, (ODRecordRef)CFArrayGetValueAtIndex(x->recs, k), attrs, na, info);
        if (w.n > sz) {
            w.n = before;
            break;
        }
        got++;
    }
    /* (a new search is asked for again, with a larger buffer: nothing refers to this one) */
    if (!got && k < total) {
        if (!cx) {
            if (x->recs) CFRelease(x->recs);
            x->recs = NULL;
            x->used = 0;
        }
        free(w.p);
        st32(pcnt, 0);
        hook_skip((u32)eDSBufferTooSmall);
        return;
    }
    w.p[4] = got >> 24;
    w.p[5] = got >> 16;
    w.p[6] = got >> 8;
    w.p[7] = got;
    memcpy((u8 *)GPTR(buf + 8), w.p, w.n);
    st32(buf + 4, w.n);
    free(w.p);
    st32(pcnt, got);
    x->next = k;
    if (k < total && pctx)
        st32(pctx, CTXBASE + (u32)(x - g_ctx));
    else {
        if (x->recs) CFRelease(x->recs);
        x->recs = NULL;
        x->used = 0;
        if (pctx) st32(pctx, 0);
    }
    hook_skip(0);
}

void ds_recordlist(cpu_t *c) { /* (node, buf, recNames, match, recTypes, attrTypes, infoOnly, &count, &ctx) */
    rl_common(c, c->gpr[3], ga_of(c->gpr[4]), ga_of(c->gpr[5]), 0, 0, c->gpr[6], ga_of(c->gpr[7]), ga_of(c->gpr[8]),
        c->gpr[9] & 0xff, ga_of(c->gpr[10]), ARG8);
}

/* dsDoAttributeValueSearch(WithData)(node, buf, recTypes, attrType, match, pattern node, [attrTypes, infoOnly,]
   &count, &ctx) and dsDoMultipleAttributeValueSearch(WithData) (patterns: a list) - CSIdentity's queries */
void ds_valsearch(cpu_t *c) {
    rl_common(c, c->gpr[3], ga_of(c->gpr[4]), 0, ga_of(c->gpr[8]), ga_of(c->gpr[6]), c->gpr[7], ga_of(c->gpr[5]), 0, 0,
        ga_of(c->gpr[9]), ga_of(c->gpr[10]));
}

void ds_valsearchd(cpu_t *c) {
    rl_common(c, c->gpr[3], ga_of(c->gpr[4]), 0, ga_of(c->gpr[8]), ga_of(c->gpr[6]), c->gpr[7], ga_of(c->gpr[5]),
        ga_of(c->gpr[9]), c->gpr[10] & 0xff, ARG8, ARG9);
}

void ds_mvalsearch(cpu_t *c) {
    rl_common(c, c->gpr[3], ga_of(c->gpr[4]), ga_of(c->gpr[8]), 0, ga_of(c->gpr[6]), c->gpr[7], ga_of(c->gpr[5]), 0, 0,
        ga_of(c->gpr[9]), ga_of(c->gpr[10]));
}

void ds_mvalsearchd(cpu_t *c) {
    rl_common(c, c->gpr[3], ga_of(c->gpr[4]), ga_of(c->gpr[8]), 0, ga_of(c->gpr[6]), c->gpr[7], ga_of(c->gpr[5]),
        ga_of(c->gpr[9]), c->gpr[10] & 0xff, ARG8, ARG9);
}

void ds_releasectx(cpu_t *c) {
    u32 cx = c->gpr[4], i = cx - CTXBASE;
    if (!node_get(c->gpr[3])) return;
    if ((cx & ~(reg_t)0xffffu) == CTXBASE && i < NCTX && g_ctx[i].used) {
        pthread_mutex_lock(&g_ds_lock);
        if (g_ctx[i].recs) CFRelease(g_ctx[i].recs);
        g_ctx[i].recs = NULL;
        g_ctx[i].used = 0;
        pthread_mutex_unlock(&g_ds_lock);
    }
    hook_skip(0);
}

/* walking the buffer */
static ga_t rec_at(ga_t buf, u32 idx) { /* idx 1-based; 0 if out of range */
    u32 n;
    ga_t o;
    u32 i;
    if (ld32(buf + 8) != TAG_RECS) return 0;
    n = ld32(buf + 12);
    if (idx < 1 || idx > n) return 0;
    for (o = buf + 16, i = 1; i < idx; i++) o += ld32(o);
    return o;
}

static ga_t attr_skip(ga_t a) {
    u32 nv = ld32(a + 2 + ld16(a));
    ga_t o = a + 6 + ld16(a);
    u32 j;
    for (j = 0; j < nv; j++) o += 4 + ld32(o);
    return o;
}

/* dsGetRecordEntry(node, buf, index, &attrListRef, &recordEntry) */
void ds_recentry(cpu_t *c) {
    ga_t buf = ga_of(c->gpr[4]);
    u32 idx = c->gpr[5];
    ga_t pal = ga_of(c->gpr[6]), pre = ga_of(c->gpr[7]), r;
    u32 ln, lt;
    ga_t e;
    if (!node_get(c->gpr[3])) return;
    if (!buf || !pal || !pre) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    if (ld32(buf + 8) != TAG_RECS) {
        hook_skip((u32)eDSInvalidBuffFormat);
        return;
    }
    if (!(r = rec_at(buf, idx))) {
        hook_skip((u32)eDSIndexOutOfRange);
        return;
    }
    ln = ld16(r + 4);
    lt = ld16(r + 6 + ln);
    e = gmalloc(c, 36 + 4 + ln + lt + 1);
    if (!e) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    memset((u8 *)GPTR(e), 0, 36 + 4 + ln + lt + 1);
    st32(e + 24, ld32(r + 8 + ln + lt)); /* attribute count */
    /* fRecordNameAndType */
    st32(e + 28, 4 + ln + lt + 1);
    st32(e + 32, 4 + ln + lt);
    memcpy((u8 *)GPTR(e + 36), (u8 *)GPTR(r + 4), 4 + ln + lt); /* u16 len, name, u16 len, type */
    st32(pal, ALBASE + (r - buf));
    stp(pre, e);
    hook_skip(0);
}

/* dsGetAttributeEntry(node, buf, attrListRef, index, &valueListRef, &attrEntry) */
void ds_attrentry(cpu_t *c) {
    ga_t buf = ga_of(c->gpr[4]), al = ga_of(c->gpr[5]);
    u32 idx = c->gpr[6];
    ga_t pvl = ga_of(c->gpr[7]), pae = ga_of(c->gpr[8]), r, a;
    u32 i, n, ln, lt, nl, nv;
    ga_t o;
    u32 tot = 0, mx = 0;
    ga_t e;
    if (!node_get(c->gpr[3])) return;
    if (!buf || !pvl || !pae) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    if ((al & ~(ga_t)0x0fffffffu) != ALBASE || ld32(buf + 8) != TAG_RECS) {
        hook_skip((u32)eDSInvalidAttrListRef);
        return;
    }
    r = buf + (al - ALBASE);
    ln = ld16(r + 4);
    lt = ld16(r + 6 + ln);
    n = ld32(r + 8 + ln + lt);
    if (idx < 1 || idx > n) {
        hook_skip((u32)eDSIndexOutOfRange);
        return;
    }
    for (a = r + 12 + ln + lt, i = 1; i < idx; i++) a = attr_skip(a);
    nl = ld16(a);
    nv = ld32(a + 2 + nl);
    for (o = a + 6 + nl, i = 0; i < nv; i++) {
        u32 l = ld32(o);
        tot += l;
        if (l > mx) mx = l;
        o += 4 + l;
    }
    e = gmalloc(c, 44 + nl + 1);
    if (!e) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    memset((u8 *)GPTR(e), 0, 44 + nl + 1);
    st32(e + 24, nv);
    st32(e + 28, tot);
    st32(e + 32, mx);
    st32(e + 36, nl + 1);
    st32(e + 40, nl);
    memcpy((u8 *)GPTR(e + 44), (u8 *)GPTR(a + 2), nl);
    st32(pvl, VLBASE + (a - buf));
    stp(pae, e);
    hook_skip(0);
}

/* dsGetAttributeValue(node, buf, index, valueListRef, &valueEntry) */
void ds_attrvalue(cpu_t *c) {
    ga_t buf = ga_of(c->gpr[4]);
    u32 idx = c->gpr[5];
    ga_t vl = ga_of(c->gpr[6]), pve = ga_of(c->gpr[7]), a;
    u32 nl, nv;
    ga_t o;
    u32 i, l;
    ga_t e;
    if (!node_get(c->gpr[3])) return;
    if (!buf || !pve) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    if ((vl & ~(ga_t)0x0fffffffu) != VLBASE || ld32(buf + 8) != TAG_RECS) {
        hook_skip((u32)eDSInvalidAttrValueRef);
        return;
    }
    a = buf + (vl - VLBASE);
    nl = ld16(a);
    nv = ld32(a + 2 + nl);
    if (idx < 1 || idx > nv) {
        hook_skip((u32)eDSIndexOutOfRange);
        return;
    }
    for (o = a + 6 + nl, i = 1; i < idx; i++) o += 4 + ld32(o);
    l = ld32(o);
    e = gmalloc(c, 12 + l + 1);
    if (!e) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    memset((u8 *)GPTR(e), 0, 12 + l + 1);
    st32(e, idx);
    st32(e + 4, l + 1);
    st32(e + 8, l);
    memcpy((u8 *)GPTR(e + 12), (u8 *)GPTR(o + 4), l);
    stp(pve, e);
    hook_skip(0);
}

/* dsGetDirNodeInfo(node, attrTypes, buf, attrInfoOnly, &attrCount, &attrListRef, &ctx): the node's own
   attributes, as 10.6 gave them (measured natively): CSIdentity's authorities take their names from NodePath and
   compared a missing one with CFEqual (trap). One record in the buffer; the attribute list is read with
   dsGetAttributeEntry / dsGetAttributeValue like a record's. */
typedef struct {
    const char *attr;
    const char *v[5];
} nattr_t;

/* dsGetDirNodeInfo: the attributes of a directory node, from Open Directory. */
void ds_nodeinfo(cpu_t *c) {
    u32 nr = c->gpr[3];
    ga_t la = ga_of(c->gpr[4]), buf = ga_of(c->gpr[5]);
    u32 info = c->gpr[6] & 0xff;
    ga_t pcnt = ga_of(c->gpr[7]), pal = ga_of(c->gpr[8]), pctx = ga_of(c->gpr[9]);
    dsnode_t *d = node_get(nr);
    char attrs[64][256], comp[8][128];
    nattr_t t[12];
    int na, n = 0, i, k, all = 0, nc = 0;
    u32 cnt = 0, cntat, sz;
    wbuf w = {0};
    char *p, *q;
    if (!d) return;
    if (!buf || !pcnt || !pal) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    memset(t, 0, sizeof t);
    if (d->search) {
        t[n].attr = "dsAttrTypeStandard:SearchPath";
        t[n++].v[0] = "/Local/Default";
        t[n].attr = "dsAttrTypeStandard:NSPSearchPath";
        t[n++].v[0] = "/Local/Default";
        t[n].attr = "dsAttrTypeStandard:LSPSearchPath";
        t[n++].v[0] = "/Local/Default";
        t[n].attr = "dsAttrTypeStandard:CSPSearchPath";
        t[n++].v[0] = "/Local/Default";
        t[n].attr = "dsAttrTypeStandard:SearchPolicy";
        t[n++].v[0] = "dsAttrTypeStandard:NSPSearchPath";
        t[n].attr = "dsAttrTypeStandard:ReadOnlyNode";
        t[n++].v[0] = "ReadOnly";
    } else {
        for (p = d->path + 1; *p && nc < 5; p = q ? q + 1 : p + strlen(p)) {
            q = strchr(p, '/');
            snprintf(comp[nc], sizeof comp[nc], "%.*s", q ? (int)(q - p) : (int)strlen(p), p);
            nc++;
            if (!q) break;
        }
        t[n].attr = "dsAttrTypeStandard:ReadOnlyNode";
        t[n++].v[0] = strcmp(d->path, "/Local/Default") ? "ReadOnly" : "ReadWrite";
        t[n].attr = "dsAttrTypeStandard:TrustInformation";
        t[n++].v[0] = "FullTrust";
        t[n].attr = "dsAttrTypeStandard:RealName";
        t[n++].v[0] = nc ? comp[nc - 1] : "";
        t[n].attr = "dsAttrTypeStandard:AuthMethod";
        t[n].v[0] = "dsAuthMethodStandard:dsAuthClearText";
        t[n].v[1] = "dsAuthMethodStandard:dsAuthNodeNativeCannotUseClearText";
        t[n++].v[2] = "dsAuthMethodStandard:dsAuthNodeNativeCanUseClearText";
        t[n].attr = "dsAttrTypeStandard:NodePath";
        for (i = 0; i < nc; i++) t[n].v[i] = comp[i];
        n++;
    }
    na = list_strings(c, la, attrs, 64);
    for (i = 0; i < na; i++)
        if (!strcmp(attrs[i], "dsAttributesAll") || !strcmp(attrs[i], "dsAttributesStandardAll") ||
            !strcmp(attrs[i], "dsAttrTypeStandard:All"))
            all = 1;
    w32(&w, TAG_RECS);
    w32(&w, 1);
    w32(&w, 0);
    wstr16(&w, d->path);
    wstr16(&w, "dsRecTypeStandard:DirectoryNodeInfo");
    cntat = w.n;
    w32(&w, 0);
    for (k = 0; k < n; k++) {
        int want = all, nv = 0;
        for (i = 0; !want && i < na; i++)
            if (!strcmp(attrs[i], t[k].attr)) want = 1;
        if (!want) continue;
        while (nv < 5 && t[k].v[nv]) nv++;
        wstr16(&w, t[k].attr);
        w32(&w, info ? 0 : nv);
        for (i = 0; !info && i < nv; i++) {
            w32(&w, strlen(t[k].v[i]));
            wput(&w, t[k].v[i], strlen(t[k].v[i]));
        }
        cnt++;
    }
    w.p[cntat] = cnt >> 24;
    w.p[cntat + 1] = cnt >> 16;
    w.p[cntat + 2] = cnt >> 8;
    w.p[cntat + 3] = cnt;
    {
        u32 rs = w.n - 8;
        w.p[8] = rs >> 24;
        w.p[9] = rs >> 16;
        w.p[10] = rs >> 8;
        w.p[11] = rs;
    }
    sz = ld32(buf);
    if (w.n > sz) {
        free(w.p);
        hook_skip((u32)eDSBufferTooSmall);
        return;
    }
    memcpy((u8 *)GPTR(buf + 8), w.p, w.n);
    st32(buf + 4, w.n);
    free(w.p);
    st32(pcnt, cnt);
    st32(pal, ALBASE + 16);
    if (pctx) st32(pctx, 0);
    DL("dsGetDirNodeInfo %s -> %u attributes\n", d->path, cnt);
    hook_skip(0);
}

void ds_closelist(cpu_t *c) {
    reg_t r = c->gpr[3] & ~(reg_t)0x0fffffffu;
    if (r != ALBASE && r != VLBASE) return;
    hook_skip(0);
}

/* dsDoDirNodeAuth(node, method, directedOnly, authData, stepResult, &ctx) and
   dsDoDirNodeAuthOnRecordType(..., recordType): the clear-text methods take u32 name length, name, u32
   password length, password; the password is checked against this Mac's record, never kept. */
void ds_auth(cpu_t *c) {
    u32 nr = c->gpr[3];
    ga_t meth = ga_of(c->gpr[4]), ad = ga_of(c->gpr[6]);
    u32 ml, al, ul, pl;
    ga_t o;
    dsnode_t *d = node_get(nr);
    char m[128], user[256];
    char *pw;
    CFStringRef us, ps, rt;
    ODRecordRef rec;
    CFErrorRef err = NULL;
    u32 rc;
    if (!d) return;
    if (!meth || !ad) {
        hook_skip((u32)eDSNullParameter);
        return;
    }
    ml = ld32(meth + 4);
    if (ml > 127) ml = 127;
    memcpy(m, (u8 *)GPTR(meth + 8), ml);
    m[ml] = 0;
    if (strcmp(m, "dsAuthMethodStandard:dsAuthNodeNativeCanUseClearText") &&
        strcmp(m, "dsAuthMethodStandard:dsAuthNodeNativeCannotUseClearText") &&
        strcmp(m, "dsAuthMethodStandard:dsAuthClearText")) {
        DL("dsDoDirNodeAuth %s: not supported\n", m);
        hook_skip((u32)eDSAuthMethodNotSupported);
        return;
    }
    al = ld32(ad + 4);
    o = ad + 8;
    ul = ld32(o);
    if (4 + ul + 4 > al || ul > 255) {
        hook_skip((u32)eDSInvalidBuffFormat);
        return;
    }
    memcpy(user, (u8 *)GPTR(o + 4), ul);
    user[ul] = 0;
    pl = ld32(o + 4 + ul);
    if (pl > al || 8 + ul + pl > al) {
        hook_skip((u32)eDSInvalidBuffFormat);
        return;
    }
    if (!node_open(d)) {
        hook_skip((u32)eDSNodeNotFound);
        return;
    }
    us = cfstr(user);
    rec = ODNodeCopyRecord(d->node, kODRecordTypeUsers, us, NULL, &err);
    if (err) {
        CFRelease(err);
        err = NULL;
    }
    CFRelease(us);
    if (!rec) {
        DL("dsDoDirNodeAuth: no such user\n");
        hook_skip((u32)(d->search ? eNotHandledByThisNode : eDSAuthUnknownUser));
        return;
    }
    pw = calloc(1, pl + 1);
    memcpy(pw, (u8 *)GPTR(o + 8 + ul), pl);
    ps = CFStringCreateWithBytes(NULL, (const u8 *)pw, pl, kCFStringEncodingUTF8, false);
    memset(pw, 0, pl);
    free(pw);
    rc = ps && ODRecordVerifyPassword(rec, ps, &err) ? 0 : (u32)eDSAuthFailed;
    if (err) CFRelease(err);
    if (ps) CFRelease(ps);
    rt = NULL;
    (void)rt;
    CFRelease(rec);
    DL("dsDoDirNodeAuth: %s\n", rc ? "refused" : "accepted");
    hook_skip(rc);
}

/* the rest of the API (records opened for editing, plug-in custom calls, node info, attribute-value searches):
   not answered here. 10.6's OpenDirectory/CFOpenDirectory reach them with these references; a plain error
   (an invalid reference) is what they handle, where the guest's own code looked the reference up in its table
   and faulted. */
void ds_unsupported(cpu_t *c) {
    if (!ours(c->gpr[3])) return;
    DL("unsupported call (lr %#llx)\n", (u64)c->lr);
    hook_skip((u32)-14071); /* eDSInvalidReference */
}
