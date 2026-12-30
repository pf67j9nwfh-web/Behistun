/* iosurf.c - User-space IOSurface.framework bridge for Snow Leopard guests (e.g. QuartzCore CAOpenGLLayer
 * and Unity Web Player 2.x). Snow Leopard's IOSurface.framework talks to IOSurfaceRoot via IOKit user-client
 * selectors that modern macOS rejects ("IOSurface couldn't read limits"). This bridge backs each guest
 * IOSurfaceRef (allocated with the guest IOSurface CFTypeID so CFRetain/CFRelease/CFGetTypeID work natively)
 * with guest-accessible shared memory and coordinates texture sync with gl.c's CGLTexImageIOSurface2D. */
#include "ppcx.h"
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <string.h>

extern CFPropertyListRef svc_guest_plist(cpu_t *c, ga_t g);

#define MAX_IOSURF 128

typedef struct bh_iosurf {
    ga_t ref; /* guest IOSurfaceRef (allocated via _CFRuntimeCreateInstance) */
    u32 id; /* monotonic surface ID (1, 2, ...) */
    int width, height;
    int bpe, bpr;
    u32 alloc_size;
    u32 pixfmt;
    u32 seed;
    int use_count;
    ga_t gbase; /* guest virtual address of pixel buffer */
    void *host_px; /* g2h(gbase): shared CPU + OpenGL backing buffer */
    void *writer_ctx; /* glctx_t* that renders into this surface */
    u32 writer_tex; /* GLuint texture bound in writer_ctx */
    u32 writer_target; /* GLenum target (GL_TEXTURE_RECTANGLE_ARB / GL_TEXTURE_2D) */
    void *reader_ctx; /* glctx_t* that composites this surface */
    u32 reader_tex; /* GLuint texture bound in reader_ctx */
    u32 reader_target;
    int dirty; /* writer flushed/unlocked since reader last pulled */
} bh_iosurf_t;

static bh_iosurf_t g_iosurf[MAX_IOSURF];
static u32 g_iosurf_next_id = 1;
static volatile int g_iosurf_active = 0;
static pthread_mutex_t g_iosurf_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_iosurf_px_mu = PTHREAD_MUTEX_INITIALIZER;

void iosurf_gl_lock_px(void) {
    pthread_mutex_lock(&g_iosurf_px_mu);
}

void iosurf_gl_unlock_px(void) {
    pthread_mutex_unlock(&g_iosurf_px_mu);
}

static int iosurf_on(void) {
    return !getenv("PPCX_NO_IOSURF");
}

static bh_iosurf_t *iosurf_by_ref_locked(ga_t ref) {
    if (!ref) return NULL;
    for (int i = 0; i < MAX_IOSURF; i++)
        if (g_iosurf[i].ref == ref) return &g_iosurf[i];
    return NULL;
}

static bh_iosurf_t *iosurf_by_id_locked(u32 sid) {
    if (!sid) return NULL;
    for (int i = 0; i < MAX_IOSURF; i++)
        if (g_iosurf[i].id == sid) return &g_iosurf[i];
    return NULL;
}

/* Public accessors used by translator/src/gl.c for CGLTexImageIOSurface2D. */
int iosurf_gl_info_by_id(u32 id, ga_t *out_ref, int *w, int *h, int *bpr, void **host_px) {
    int ok = 0;
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_id_locked(id);
    if (s) {
        if (out_ref) *out_ref = s->ref;
        if (w) *w = s->width;
        if (h) *h = s->height;
        if (bpr) *bpr = s->bpr;
        if (host_px) *host_px = s->host_px;
        ok = 1;
    }
    pthread_mutex_unlock(&g_iosurf_mu);
    return ok;
}

int iosurf_gl_info(ga_t ref, int *w, int *h, int *bpr, void **host_px) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ref);
    if (!s) {
        pthread_mutex_unlock(&g_iosurf_mu);
        return 0;
    }
    if (w) *w = s->width;
    if (h) *h = s->height;
    if (bpr) *bpr = s->bpr;
    if (host_px) *host_px = s->host_px;
    pthread_mutex_unlock(&g_iosurf_mu);
    return 1;
}

int iosurf_gl_bind(
    ga_t ref, void *ctx, u32 tex, u32 target, void **out_writer_ctx, u32 *out_writer_tex, u32 *out_writer_target) {
    int is_reader = 0;
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ref);
    if (s) {
        if (!s->writer_ctx || s->writer_ctx == ctx) {
            s->writer_ctx = ctx;
            s->writer_tex = tex;
            s->writer_target = target;
            s->dirty = 1;
        } else {
            s->reader_ctx = ctx;
            s->reader_tex = tex;
            s->reader_target = target;
            is_reader = 1;
            if (out_writer_ctx) *out_writer_ctx = s->writer_ctx;
            if (out_writer_tex) *out_writer_tex = s->writer_tex;
            if (out_writer_target) *out_writer_target = s->writer_target;
            s->dirty = 0;
        }
    }
    pthread_mutex_unlock(&g_iosurf_mu);
    return is_reader;
}

void iosurf_gl_mark_dirty(void *ctx) {
    if (!g_iosurf_active || !ctx) return;
    pthread_mutex_lock(&g_iosurf_mu);
    for (int i = 0; i < MAX_IOSURF; i++)
        if (g_iosurf[i].ref && g_iosurf[i].writer_ctx == ctx) {
            g_iosurf[i].dirty = 1;
            g_iosurf[i].seed++;
        }
    pthread_mutex_unlock(&g_iosurf_mu);
}

int iosurf_gl_writer_info(
    void *ctx, int start_idx, u32 *out_tex, u32 *out_target, int *out_w, int *out_h, void **out_px) {
    int found = -1;
    if (!g_iosurf_active || !ctx || start_idx < 0) return -1;
    pthread_mutex_lock(&g_iosurf_mu);
    for (int i = start_idx; i < MAX_IOSURF; i++) {
        bh_iosurf_t *s = &g_iosurf[i];
        if (s->ref && s->writer_ctx == ctx && s->writer_tex && s->host_px) {
            if (out_tex) *out_tex = s->writer_tex;
            if (out_target) *out_target = s->writer_target;
            if (out_w) *out_w = s->width;
            if (out_h) *out_h = s->height;
            if (out_px) *out_px = s->host_px;
            s->dirty = 1;
            s->seed++;
            found = i;
            break;
        }
    }
    pthread_mutex_unlock(&g_iosurf_mu);
    return found;
}

int iosurf_gl_check_reader(void *ctx, u32 tex, u32 target, int *w, int *h, void **host_px, void **out_writer_ctx,
    u32 *out_writer_tex, u32 *out_writer_target) {
    int need = 0;
    if (!g_iosurf_active) return 0;
    pthread_mutex_lock(&g_iosurf_mu);
    for (int i = 0; i < MAX_IOSURF; i++) {
        bh_iosurf_t *s = &g_iosurf[i];
        if (s->ref && s->dirty && s->reader_ctx == ctx && s->reader_tex == tex && s->reader_target == target &&
            s->writer_ctx) {
            if (w) *w = s->width;
            if (h) *h = s->height;
            if (host_px) *host_px = s->host_px;
            if (out_writer_ctx) *out_writer_ctx = s->writer_ctx;
            if (out_writer_tex) *out_writer_tex = s->writer_tex;
            if (out_writer_target) *out_writer_target = s->writer_target;
            s->dirty = 0;
            need = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_iosurf_mu);
    return need;
}

static int dict_int(CFDictionaryRef d, CFStringRef key, int defval) {
    if (!d) return defval;
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        int out = defval;
        CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &out);
        return out;
    }
    return defval;
}

/* Allocate a genuine guest IOSurfaceRef using guest _CFRuntimeCreateInstance + _IOSurfaceGetTypeID. */
static ga_t alloc_guest_iosurface_ref(cpu_t *c) {
    static u32 fn_gettid = 0, fn_create_inst = 0;
    if (!fn_gettid) fn_gettid = guest_sym("IOSurface", "_IOSurfaceGetTypeID");
    if (!fn_create_inst) fn_create_inst = guest_sym("CoreFoundation", "__CFRuntimeCreateInstance");
    if (!fn_gettid || !fn_create_inst) return 0;
    ga_t tid = guest_call(c, fn_gettid, 0, NULL);
    if (!tid) return 0;
    ga_t args[4] = {0, tid, 64, 0};
    return guest_call(c, fn_create_inst, 4, args);
}

/* Surfaces the program has let go of. The table holds a reference of its own to each surface, so one that has no
 * other is unused. Its pixels are freed at the next call only: another thread may just be copying them (gl.c). */
static void release_unused_surfaces(cpu_t *c) {
    /* let go of at the last call */
    static ga_t old_px[MAX_IOSURF];
    static u32 old_len[MAX_IOSURF];
    static int n_old;
    static pthread_mutex_t one_at_a_time = PTHREAD_MUTEX_INITIALIZER;
    u32 fn_count = guest_sym("CoreFoundation", "_CFGetRetainCount");
    if (!fn_count || pthread_mutex_trylock(&one_at_a_time)) return;
    while (n_old) {
        n_old--;
        mem_free(old_px[n_old], old_len[n_old]);
    }
    for (int i = 0; i < MAX_IOSURF; i++) {
        ga_t ref = g_iosurf[i].ref; /* (only this function clears it) */
        if (!ref || guest_call(c, fn_count, 1, &ref) != 1) continue;
        pthread_mutex_lock(&g_iosurf_mu);
        int unused = !g_iosurf[i].use_count;
        if (unused) {
            old_px[n_old] = g_iosurf[i].gbase;
            old_len[n_old++] = g_iosurf[i].alloc_size;
            memset(&g_iosurf[i], 0, sizeof g_iosurf[i]);
        }
        pthread_mutex_unlock(&g_iosurf_mu);
        if (unused) guest_cf_release(c, ref);
    }
    pthread_mutex_unlock(&one_at_a_time);
}

/* IOSurfaceCreate(properties): a surface with its pixels in guest memory, and the guest's object for it. */
void iosurf_create(cpu_t *c) {
    release_unused_surfaces(c);
    CFPropertyListRef pl = svc_guest_plist(c, ga_of(c->gpr[3]));
    CFDictionaryRef d = (pl && CFGetTypeID(pl) == CFDictionaryGetTypeID()) ? (CFDictionaryRef)pl : NULL;
    int w = dict_int(d, CFSTR("IOSurfaceWidth"), 0);
    int h = dict_int(d, CFSTR("IOSurfaceHeight"), 0);
    int bpe = dict_int(d, CFSTR("IOSurfaceBytesPerElement"), 4);
    if (bpe <= 0) bpe = 4;
    int bpr = dict_int(d, CFSTR("IOSurfaceBytesPerRow"), ((w * bpe) + 15) & ~15);
    if (bpr < w * bpe) bpr = ((w * bpe) + 15) & ~15;
    u32 pixfmt = (u32)dict_int(d, CFSTR("IOSurfacePixelFormat"), 0x42475241 /* 'BGRA' */);
    int alloc_sz = dict_int(d, CFSTR("IOSurfaceAllocSize"), bpr * h);
    if (pl) CFRelease(pl);

    if (w <= 0 || h <= 0 || alloc_sz <= 0 || alloc_sz > 64 * 1024 * 1024) {
        hook_skip(0);
        return;
    }
    ga_t ref = alloc_guest_iosurface_ref(c);
    if (!ref) {
        hook_skip(0);
        return;
    }

    u32 alloc_len = ((u32)alloc_sz + 4095u) & ~4095u;
    ga_t gbase = mem_alloc(0, alloc_len, MEM_ANYWHERE);
    if (!gbase) {
        guest_cf_release(c, ref);
        hook_skip(0);
        return;
    }
    void *hpx = GPTR(gbase);
    memset(hpx, 0, alloc_len);

    /* (the table's own) */
    {
        u32 fn_retain = guest_sym("CoreFoundation", "_CFRetain");
        if (fn_retain) guest_call(c, fn_retain, 1, &ref);
    }
    pthread_mutex_lock(&g_iosurf_mu);
    int slot = -1;
    for (int i = 0; i < MAX_IOSURF; i++)
        if (!g_iosurf[i].ref) {
            slot = i;
            break;
        }
    if (slot < 0) { /* as many in use as we can keep */
        pthread_mutex_unlock(&g_iosurf_mu);
        mem_free(gbase, alloc_len);
        guest_cf_release(c, ref);
        guest_cf_release(c, ref);
        hook_skip(0);
        return;
    }
    bh_iosurf_t *s = &g_iosurf[slot];
    memset(s, 0, sizeof *s);
    s->ref = ref;
    s->id = g_iosurf_next_id++;
    s->width = w;
    s->height = h;
    s->bpe = bpe;
    s->bpr = bpr;
    s->alloc_size = alloc_len;
    s->pixfmt = pixfmt;
    s->seed = 1;
    s->gbase = gbase;
    s->host_px = hpx;
    g_iosurf_active = 1;
    pthread_mutex_unlock(&g_iosurf_mu);

    if (getenv("PPCX_GLTRACE"))
        fprintf(stderr, "[iosurf] Create %dx%d bpe=%d bpr=%d fmt=%08x -> ref=%08llx id=%u gbase=%08llx\n", w, h, bpe,
            bpr, pixfmt, (u64)ref, s->id, (u64)gbase);
    hook_skip(ref);
}

void iosurf_lookup(cpu_t *c) {
    u32 sid = c->gpr[3];
    ga_t ref = 0;
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_id_locked(sid);
    if (s) ref = s->ref;
    pthread_mutex_unlock(&g_iosurf_mu);
    if (ref) {
        u32 fn_ret = guest_sym("CoreFoundation", "_CFRetain");
        if (fn_ret) {
            ga_t a[1] = {ref};
            guest_call(c, fn_ret, 1, a);
        }
    }
    hook_skip(ref);
}

void iosurf_get_id(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? s->id : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_width(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? (u32)s->width : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_height(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? (u32)s->height : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_bpr(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? (u32)s->bpr : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_bpe(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? (u32)s->bpe : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_alloc_size(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? s->alloc_size : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_pixfmt(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? s->pixfmt : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_base(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    ga_t v = s ? s->gbase : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_get_seed(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = s ? s->seed : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_lock(cpu_t *c) {
    ga_t seedp = ga_of(c->gpr[5]);
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    if (s && seedp && mem_mapped(seedp, 4)) st32(seedp, s->seed);
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(0);
}

void iosurf_unlock(cpu_t *c) {
    u32 opts = c->gpr[4];
    ga_t seedp = ga_of(c->gpr[5]);
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    if (s) {
        /* not read-only */
        if (!(opts & 1)) {
            s->seed++;
            s->dirty = 1;
        }
        if (seedp && mem_mapped(seedp, 4)) st32(seedp, s->seed);
    }
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(0);
}

void iosurf_inc_use(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    if (s) s->use_count++;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(0);
}

void iosurf_dec_use(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    if (s && s->use_count > 0) s->use_count--;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(0);
}

void iosurf_is_in_use(cpu_t *c) {
    pthread_mutex_lock(&g_iosurf_mu);
    bh_iosurf_t *s = iosurf_by_ref_locked(ga_of(c->gpr[3]));
    u32 v = (s && s->use_count > 0) ? 1 : 0;
    pthread_mutex_unlock(&g_iosurf_mu);
    hook_skip(v);
}

void iosurf_prop_max(cpu_t *c) {
    (void)c;
    hook_skip(16384);
}

void iosurf_prop_align(cpu_t *c) {
    (void)c;
    hook_skip(16);
}

void iosurf_align_prop(cpu_t *c) {
    ga_t v = ga_of(c->gpr[4]);
    hook_skip((v + 15u) & ~(ga_t)15u);
}

void iosurf_copy_val(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void iosurf_set_val(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void iosurf_rem_val(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void iosurf_plane_count(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

void iosurf_ok_zero(cpu_t *c) {
    (void)c;
    hook_skip(0);
}

int iosurf_enabled(void) {
    return iosurf_on();
}
