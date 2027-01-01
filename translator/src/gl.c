/* OpenGL for the guest: the PowerPC libGL has no driver here, so every
   gl* entry point of libGL, the CGL calls of OpenGL.framework and AGL's are patched to host calls and
   replayed on the host's OpenGL (on Metal).
     - gl*: arguments fetched by the prototype's signature (gl_tab.h, generated from the 10.6 headers),
       array arguments byte-swapped with element counts inferred from the name or pname, called through
       libffi (arm64 puts floats in FP registers and packs stack arguments by size).
     - pixel transfers: GL_UNPACK/PACK_SWAP_BYTES is forced on in every context (the guest's own
       setting of those two is inverted); compressed data is byte-defined and passes through.
     - guest pointers become host pointers; a pointer that is not guest memory is an offset into a
       bound buffer and passes as it is.
     - client vertex arrays are recorded and converted into host scratch at each draw.
     - CGL / AGL objects are host objects behind small guest handles. Off-screen contexts (gone from
       today's OpenGL) draw into a framebuffer object, read back into the app's memory (ARGB, top row
       first) at glFinish / glFlush / the drawable flush.
   PPCX_GLTRACE=1 logs the first calls of each function. */
#define GL_SILENCE_DEPRECATION 1
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <pthread.h>
#include <dlfcn.h>
#include <time.h>
#include <ffi/ffi.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
extern void iosurf_gl_mark_dirty(void *ctx);
extern int iosurf_gl_writer_info(
    void *ctx, int start_idx, u32 *out_tex, u32 *out_target, int *out_w, int *out_h, void **out_px);
extern int iosurf_gl_check_reader(void *ctx, u32 tex, u32 target, int *w, int *h, void **host_px, void **out_writer_ctx,
    u32 *out_writer_tex, u32 *out_writer_target);
extern void iosurf_gl_lock_px(void);
extern void iosurf_gl_unlock_px(void);
#ifdef __aarch64__
#include <arm_neon.h>
#endif
#include "gl_tab.h"
#include "gl_disp.h"
/* the hardware backend (glmetal.c) */
int gm_on(void);
void *gm_proc(const char *);
void *gm_ctx_new(void *share);
void gm_ctx_free(void *);
void gm_current(void *);
int gm_is_bound(void *);
void gm_fbsize(void *, int, int);
void gm_enter(void);
void gm_leave(void);
int gm_resize(void *, int, int);

#define GL_BASE 0x6000u
#define NGLT ((u32)(sizeof g_glx_tab / sizeof g_glx_tab[0]))
#define SPEC_BASE (GL_BASE + 0x800u)
static int g_gltrace = -1;
/* calls traced per function (PPCX_GLTRACE=n, PPCX_GLTRACE_FS=n: from the first full-screen context on) */
static unsigned short g_trseen[1024];
static int g_gltrace_draws = -1; /* PPCX_GLTRACE_DRAWS=1: every draw and framebuffer bind too */

static int gltr_draws(void) {
    if (g_gltrace_draws < 0) g_gltrace_draws = getenv("PPCX_GLTRACE_DRAWS") != 0;
    return g_gltrace_draws;
}

#define GLTR(...)                                                      \
    do {                                                               \
        if (g_gltrace < 0) g_gltrace = getenv("PPCX_GLTRACE") ? 1 : 0; \
        if (g_gltrace) fprintf(stderr, __VA_ARGS__);                   \
    } while (0)
#define R(n) (c->gpr[n])

static void gl_nop(void) {}

/* Metal: Apple extensions every Mac had and gl4es lacks (rhost's r2metal.c has the same). APPLE_fence: one GLES
   stream per context, so a fence has passed as soon as it is set and finishing one is glFinish (a missing test
   would answer "not yet" for ever). APPLE_vertex_array_range: a hint - arrays are read from the app's memory at
   each draw (gl.c copies them), so the range calls are no-ops; Halo 2.0.4 counts on the extension. */
static unsigned g_fence_next = 1;

static void gm_GenFences(GLsizei n, GLuint *f) {
    int i;
    for (i = 0; f && i < n; i++) f[i] = __sync_fetch_and_add(&g_fence_next, 1);
}

static GLboolean gm_IsFence(GLuint f) {
    return f != 0 && f < g_fence_next;
}

static GLboolean gm_True2(GLuint a, GLuint b) {
    (void)a;
    (void)b;
    return 1;
}

static GLboolean gm_True1(GLuint a) {
    (void)a;
    return 1;
}

static void gm_FinishFence(GLuint f) {
    (void)f;
    glFinish();
}

static void gm_FinishObject(GLenum o, GLint n) {
    (void)o;
    (void)n;
    glFinish();
}

static void *gm_shim(const char *n) {
    static const struct {
        const char *n;
        void *f;
    } t[] = {{"glGenFencesAPPLE", (void *)gm_GenFences}, {"glDeleteFencesAPPLE", (void *)gl_nop},
        {"glSetFenceAPPLE", (void *)gl_nop}, {"glIsFenceAPPLE", (void *)gm_IsFence},
        {"glTestFenceAPPLE", (void *)gm_True1}, {"glFinishFenceAPPLE", (void *)gm_FinishFence},
        {"glTestObjectAPPLE", (void *)gm_True2}, {"glFinishObjectAPPLE", (void *)gm_FinishObject},
        {"glVertexArrayRangeAPPLE", (void *)gl_nop}, {"glFlushVertexArrayRangeAPPLE", (void *)gl_nop},
        {"glVertexArrayParameteriAPPLE", (void *)gl_nop}, {0, 0}};

    int i;
    for (i = 0; t[i].n; i++)
        if (!strcmp(t[i].n, n)) return t[i].f;
    return 0;
}

static void *host_gl_sym(const char *n) {
    static void *h;
    if (gm_on()) { /* gl4es: by name, else without its vendor suffix */
        void *f = gm_shim(n);
        char b[96];
        size_t l = strlen(n);
        if (!f) f = gm_proc(n);
        if (!f && l < sizeof b) {
            static const char *suf[] = {"APPLE", "EXT", "ARB", 0};
            int k;
            for (k = 0; suf[k] && !f; k++) {
                size_t sl = strlen(suf[k]);
                if (l > sl && !strcmp(n + l - sl, suf[k])) {
                    memcpy(b, n, l - sl);
                    b[l - sl] = 0;
                    f = gm_proc(b);
                }
            }
        }
        return f;
    }
    if (!h) h = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_GLOBAL);
    return h ? dlsym(h, n) : 0;
}

void *gl_fn(int i, const char *n) { /* gl_disp.h: gl.c's own GL calls (a missing one: a no-op) */
    static void *f[GL_NDISP];
    if (!f[i]) {
        void *p = host_gl_sym(n);
        if (!p) {
            fprintf(stderr, "ppcx: [gl] %s: not in the %s backend\n", n, gm_on() ? "Metal" : "host");
            p = (void *)gl_nop;
        }
        f[i] = p;
    }
    return f[i];
}

static int g_metal = -1;
#define METAL (g_metal >= 0 ? g_metal : (g_metal = gm_on()))

/* n-th (0-based) integer argument word, past r10 from the caller's parameter area */
static reg_t guest_arg(cpu_t *c, int n) {
    return n < 8 ? c->gpr[3 + n] : ldl(ga_of(c->gpr[1]) + WSZ * (6 + (u32)n));
}

/* (ppc64: below 4 GB and where the program itself is mapped, it is a number: a pointer there has its upper half) */
#ifdef PPCX64
#define IS_OFFSET(r) ((r) && (r) < (reg_t)g_exe_hi)
#else
#define IS_OFFSET(r) 0
#endif
/* else an offset into a bound buffer */
static void *host_ptr(reg_t r) {
    ga_t v = ga_of(r);
    return !v ? 0 : !IS_OFFSET(r) && mem_mapped(v, 1) ? (void *)GPTR(v) : (void *)(uintptr_t)v;
}

static void swap_elements(void *dst, const void *src, int n, int esz) {
    int i;
    const u8 *s = (const u8 *)src;
    u8 *t = (u8 *)dst;
    for (i = 0; i < n; i++, s += esz, t += esz) {
        if (esz == 2) {
            u16 v;
            memcpy(&v, s, 2);
            v = __builtin_bswap16(v);
            memcpy(t, &v, 2);
        } else if (esz == 4) {
            u32 v;
            memcpy(&v, s, 4);
            v = __builtin_bswap32(v);
            memcpy(t, &v, 4);
        } else if (esz == 8) {
            u64 v;
            memcpy(&v, s, 8);
            v = __builtin_bswap64(v);
            memcpy(t, &v, 8);
        } else
            memcpy(t, s, (size_t)esz);
    }
}

/* ---- contexts and pixel formats ---- */
/* A_ATTR0 + i: generic vertex attribute i (shaders) */
enum { A_VTX, A_COL, A_NRM, A_SCOL, A_FOG, A_TEX0, A_ATTR0 = A_TEX0 + 8 };

#define NARR (A_ATTR0 + 16)

/* buf: the guest-memory buffer object ptr is an offset into */
typedef struct {
    int en, size, type, stride;
    ga_t ptr;
    int vbo, norm;
    u32 buf;
} arr_t;

/* a context's client arrays (they were each thread's: Flurry sets its arrays up on one thread and draws on another, and
 * drew nothing) */
typedef struct {
    arr_t arr[NARR], arr0[NARR];
    int cat;
    u32 ab, eab, vao;
} carr_t;

#define t_ca (t_cur ? &t_cur->ca : &t_no_arrays)
#define t_arr (t_ca->arr)
#define t_arr0 (t_ca->arr0) /* VAO 0's arrays while another is bound */
#define t_cat (t_ca->cat) /* client active texture unit */
#define t_ab (t_ca->ab) /* the array and element buffers bound (guest-memory buffers) */
#define t_eab (t_ca->eab)
#define t_vao (t_ca->vao) /* the bound VAO's id */

typedef struct glctx {
    carr_t ca;
    u32 g;
    CGLContextObj n;
    CGLPixelFormatObj pf;
    /* CGLRetainContext / CGLReleaseContext count (CGLCreateContext's: 1) */
    int refs;
    /* released for the last time (CGLReleaseContext); threads it is current on */
    int released, cur;
    /* which context this slot holds (a thread's t_cur into a slot reused or freed) */
    u32 gen;
    /* set current once through aglSetCurrentContext: setting it again is nothing */
    int samectx_ok;
    /* off screen: the app's memory; in a window: the size of its GL area */
    ga_t obase;
    u32 ow, oh, orb;
    /* in a window: its id, the guest port, the GL area's place in it; double-buffered */
    ga_t dwid, dport, dsid;
    int dx, dy, dbl;
    GLuint fbo, rbc, rbd;
    int fw, fh;
    int init, gswap_unpack, gswap_pack, gcs; /* gcs: the guest's UNPACK_CLIENT_STORAGE_APPLE */
    /* the accumulation buffer (Metal: acc_op) */
    float *acc, aclr[4];
    int aw, ah;
    /* aglSurfaceTexture: a texture (shared) that takes this context's frames; sdst: the context the texture is in */
    struct glctx *sdst;
    GLuint stex;
    GLenum starget, sifmt;
    int sdirty; /* drawn into since its last copy */
    /* a surface that is not opaque: the window under it, what was put there */
    u8 *under, *shown;
    size_t ulen;
    void *gm; /* its Metal context (glmetal.c) */
    /* frames it presented with a swap (aglSwapBuffers / CGLFlushDrawable) */
    int swaps;
    int flushed; /* context explicitly flushes (glFlush / glFlushRenderAPPLE) */
    /* Metal: drawing into its pbuffer, made the drawable's size (no framebuffer object) */
    int mdraw;
    /* depth glDrawPixels' texture (depth_drawpixels) */
    GLuint dptex;
    int dpw, dph;
    /* emulated AUX buffers (h_glDrawBuffer) */
    GLuint auxfbo[4], auxtex[4], auxdep[4];
    int auxw[4], auxh[4];
    int drawaux, readaux; /* the AUX buffer drawn into / read from, + 1 (0: the drawable) */
    /* AGL_BUFFER_RECT: x, y (from the bottom), width, height in the port */
    int brect[4], brect_set, brect_on;
    /* the guest window made for a full-screen drawable (disposed with it) */
    ga_t fswin;
    /* drawn into since its last presentation (full screen, single-buffered) */
    int fsdirty;
    /* the viewport and scissor box take the full-screen size at the next bind */
    int fsvp;
    /* given a window drawable once (its first sets the viewport: first_viewport) */
    int hadsurf;
    /* the pbuffer it draws into (CGLSetPBuffer): ow x oh, nothing read back */
    u32 pb;
    unsigned pbseq; /* GL calls made while drawing into it (a texture taken from it is stale when this moved) */
    u32 lmcc; /* GL_LIGHT_MODEL_COLOR_CONTROL as set */
    /* Metal: per-unit GL_TEXTURE_RECTANGLE_ARB state */
    u32 rect_en, rect_stk[32], rect_mask[32];
    int rect_sp, active_tu;
    reg_t nsctx; /* CGL parameter 1236 */
    u32 pxb[2]; /* the pixel pack and unpack buffers bound (guest-memory buffers) */
    /* Metal: GL_PACK/UNPACK_ROW_BYTES_APPLE + ClientAttrib stack */
    GLint pack_rb, unpack_rb, prb_stk[32], urb_stk[32];
    u32 ca_mask[32];
    int ca_sp;
    u32 cur_draw_fb, cur_read_fb; /* Metal: currently bound guest FBO IDs (shared FBO mirror) */
    /* gl_gli: keep context bound across glBegin..glEnd (switching flushes gl4es list!) */
    int in_begin;
    struct glctx *gli_prev;
    /* the last read-back into its window, the last frame offered; one held back (off_readback) */
    double rb_last, rb_prev;
    int rb_pend, rb_skips;
    int cgl_held;
    int cgl_waiting; /* threads in CGLLockContext without g_gl_lock: one may have the lock and not be counted in cgl_held */
    pthread_t cgl_owner;
    u32 dev; /* AGL GDHandle from aglChoosePixelFormat (multi-display share) */
    /* direct CGS full-screen wid (when HIToolbox is absent, e.g. Classic) */
    ga_t fswid;
} glctx_t;

typedef struct {
    u32 g;
    CGLPixelFormatObj n;
    int offscreen, refs;
    u32 dev;
} glpf_t;

#define NCTX 64
static glctx_t g_contexts[NCTX];
static glpf_t g_pixel_formats[NCTX];
static pthread_mutex_t g_gl_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread glctx_t *t_cur;
static __thread carr_t t_no_arrays;
static u32 g_hpool, g_hnext;

static u32 handle_new(void) { /* a small zeroed guest object the app can hold */
    u32 a;
    pthread_mutex_lock(&g_gl_lock);
    if (!g_hpool || g_hnext + 64 > 0x10000) {
        g_hpool = (u32)mem_alloc(0, 0x10000, MEM_LOW);
        g_hnext = 0;
    }
    a = g_hpool ? g_hpool + g_hnext : 0;
    g_hnext += 64;
    pthread_mutex_unlock(&g_gl_lock);
    return a;
}

#define SLOT_TAKEN 0xffffffffu /* a table slot being filled: no handle has this value */

static glctx_t *ctx_of(u32 g) {
    int i;
    if (!g) return 0;
    for (i = 0; i < NCTX; i++)
        if (g_contexts[i].g == g) return &g_contexts[i];
    return 0;
}

static glpf_t *pixel_format_of(u32 g) {
    int i;
    if (!g) return 0;
    for (i = 0; i < NCTX; i++)
        if (g_pixel_formats[i].g == g) return &g_pixel_formats[i];
    return 0;
}

/* the off-screen framebuffer of the current context: made (or resized) and bound */
#define HASDRAW(x) ((x)->fbo || (x)->mdraw)

/* Makes sure context x has something to draw into (a Metal drawable, or a framebuffer object with color, depth and
   stencil), of the size of its window or buffer, and binds it. */
static void off_fbo(glctx_t *x) {
    if (!x || (!x->obase && !x->dwid && !x->pb) || !x->ow || !x->oh) return;
    /* (gl4es shares one list of framebuffer objects between shared contexts, whose
       GLES names collide: three contexts drawing into "their" framebuffer 1 drew
       nothing - Build-a-lot 2's black window. The pbuffer is the drawable.) */
    if (METAL) {
        if (!x->mdraw || x->fw != (int)x->ow || x->fh != (int)x->oh) {
            if (!gm_resize(x->gm, (int)x->ow, (int)x->oh)) return;
            x->fw = (int)x->ow;
            x->fh = (int)x->oh;
            x->mdraw = 1;
            gm_fbsize(x->gm, x->fw, x->fh);
            GLTR("[gl] Metal drawable %dx%d\n", x->fw, x->fh);
        }
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        return;
    }
    if (!x->fbo || x->fw != (int)x->ow || x->fh != (int)x->oh) {
        if (!x->fbo) {
            glGenFramebuffersEXT(1, &x->fbo);
            glGenRenderbuffersEXT(1, &x->rbc);
            glGenRenderbuffersEXT(1, &x->rbd);
        }
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, x->rbc);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, (GLsizei)x->ow, (GLsizei)x->oh);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, x->rbd);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, (GLsizei)x->ow, (GLsizei)x->oh);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, x->fbo);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, x->rbc);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, x->rbd);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, x->rbd);
        x->fw = (int)x->ow;
        x->fh = (int)x->oh;
        if (x->gm) gm_fbsize(x->gm, x->fw, x->fh);
        GLTR("[gl] off-screen framebuffer %dx%d -> %#x\n", x->fw, x->fh,
            glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
    }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, x->fbo);
}

/* the off-screen pixels into the app's memory: 32-bit ARGB, the top row first */
int cgs_win_pixels(ga_t wid, ga_t *bits, u32 *rb, int *w, int *h);
void cgs_win_flushed(ga_t wid);
static void surf_apply(glctx_t *x);
static const char *g_rbwhy = "?";
/* A window's frames come faster than a screen shows them: each was read back whole (~5 ms for 1024x768) and
   Build-a-lot 3's side-in transition - 512 steps of two 1-pixel columns, three swaps each - took 20 s instead of
   about 3 (its menu came after the test's 22 s; it chooses one of seven transitions at random: one run in two).
   On the main thread, frames coming in a burst (less than 12 ms apart: faster than a screen shows them) are read
   back at most every 33 ms; the next swap, or the thread's next event pull (gl_present_pending), shows the newest
   held back. A game at 60 frames a second (16.7 ms apart) has each read back as before. A read-back costs ~5-10 ms
   here (ANGLE on the VM's GPU waits for the frame). PPCX_GL_EVERYFRAME=1: each read back, as before. */
static int g_rb_pending;

static int rb_throttle_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_GL_EVERYFRAME");
    return on;
}

static void off_readback_(glctx_t *x, int force);

static void off_readback(glctx_t *x) {
    off_readback_(x, 0);
}

static int rb_hold(glctx_t *x, double t) { /* this frame comes in a burst and the last read-back is recent */
    return x && x->dwid && !x->dsid && rb_throttle_on() && pthread_main_np() && t - x->rb_prev < 0.012 &&
           t - x->rb_last < 0.033;
}

/* (its swap need not flush either) */
static int rb_would_hold(glctx_t *x) {
    return rb_hold(x, CFAbsoluteTimeGetCurrent());
}

static void off_readback_now(glctx_t *x, int force);
/* The read-back and copy buffers below are one set for all threads. On Metal every GL call holds the GL lock; with the
   host's OpenGL two threads could show frames at once, one freeing the buffer the other was reading. */
static pthread_mutex_t g_copy_mu = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static void off_readback_(glctx_t *x, int force) {
    if (METAL) {
        off_readback_now(x, force);
        return;
    }
    pthread_mutex_lock(&g_copy_mu);
    off_readback_now(x, force);
    pthread_mutex_unlock(&g_copy_mu);
}

/* Reads the picture context x has drawn back into the memory of the guest's window, off-screen buffer or surface,
   rows and byte order as the guest has them. force: also when one was read a moment ago. */
static void off_readback_now(glctx_t *x, int force) {
    GLint fb = 0, pbo = 0, al = 4, rl = 0, sp = 0, sr = 0, sw = 0;
    int y, h, w, x0 = 0, clr = 0;
    u8 *dst;
    ga_t base;
    u32 rb;
    int cgs_surface_clear(ga_t wid, u32 sid);
    if (!x || (!x->obase && !x->dwid) || !HASDRAW(x) || x != t_cur || x->released) return;
    if (x->dwid && !x->dsid && rb_throttle_on() && pthread_main_np()) {
        double t = CFAbsoluteTimeGetCurrent();
        int hold = !force && rb_hold(x, t);
        x->rb_prev = t;
        if (hold) {
            x->rb_pend = 1;
            x->rb_skips++;
            g_rb_pending = 1;
            return;
        }
        x->rb_last = t;
        x->rb_pend = 0;
        x->rb_skips = 0;
    }
    /* the window may have changed size since (AppKit adds its title bar after) */
    if (x->dsid) {
        u32 ow = x->ow, oh = x->oh;
        int dy = x->dy;
        surf_apply(x);
        if (ow != x->ow || oh != x->oh) {
            GLint cur = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &cur);
            off_fbo(x);
            if ((GLuint)cur != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)cur);
            return;
        }
        (void)dy;
    }
    w = (int)x->ow;
    h = (int)x->oh;
    /* PPCX_RBLOG=1: each presentation (debugging) */
    {
        static int on = -1;
        if (on < 0) on = getenv("PPCX_RBLOG") != 0;
        if (on) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            fprintf(stderr, "[rb] %ld.%03ld ctx %08x win %llu surf %llu %dx%d swaps %d dbl %d %s\n",
                (long)ts.tv_sec % 1000, ts.tv_nsec / 1000000, x->g, (u64)x->dwid, (u64)x->dsid, w, h, x->swaps, x->dbl,
                g_rbwhy);
            g_rbwhy = "?";
        }
    }
    if (x->dwid) { /* the window's backing store, at the GL area */
        int ww, wh;
        ga_t bits;
        if (cgs_win_pixels(x->dwid, &bits, &rb, &ww, &wh)) return;
        if (x->dx < 0 || x->dy < 0 || x->dx >= ww || x->dy >= wh) return;
        if (w > ww - x->dx) w = ww - x->dx;
        /* (GL rows from the bottom: cut the top) */
        if (h > wh - x->dy) {
            x0 = h - (wh - x->dy);
            h = wh - x->dy;
        }
        base = bits + (u32)x->dy * rb + (u32)x->dx * 4;
    } else {
        base = x->obase;
        rb = x->orb;
        if (rb < (u32)w * 4 || !mem_mapped(base, rb * (u32)h)) return;
    }
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fb);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &al);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &rl);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &sp);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &sr);
    if (!METAL) glGetIntegerv(GL_PACK_SWAP_BYTES, &sw);
    if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->fbo);
    if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, 0);
    dst = (u8 *)GPTR(base);
    /* a surface that is not opaque: what is in the window there now, kept to put the frame over (cgs_surface_clear) */
    clr = x->dwid && x->dsid && cgs_surface_clear(x->dwid, x->dsid);
    if (clr) {
        size_t n = (size_t)w * (size_t)h * 4;
        if (x->ulen != n) {
            free(x->under);
            free(x->shown);
            x->under = malloc(n);
            x->shown = calloc(1, n);
            x->ulen = x->under && x->shown ? n : 0;
            if (x->under)
                for (y = 0; y < h; y++) memcpy(x->under + (size_t)y * w * 4, dst + (size_t)y * rb, (size_t)w * 4);
        }
        if (!x->ulen) clr = 0;
        /* pixels the window drew since (not what was put there last): under it now */
        else
            for (y = 0; y < h; y++) {
                const u32 *d = (const u32 *)(dst + (size_t)y * rb), *s = (const u32 *)(x->shown + (size_t)y * w * 4);
                u32 *u = (u32 *)(x->under + (size_t)y * w * 4);
                int k;
                for (k = 0; k < w; k++)
                    if (d[k] != s[k]) u[k] = d[k];
            }
    }
    if (x->dwid && x->dsid && !ENV_ONCE("PPCX_NO_GLSURF_OVERLAY")) {
        /* Composite CGSSurface GL frames on top of the window IOSurface in blit_locked so AppKit 2D flushes
           (rulers, toolbars, blank NSView backgrounds in Pages/Numbers) never flash over the GL canvas. */
        int cgs_surface_gl_put(ga_t wid, u32 sid, int dx, int dy, int w, int h, const u32 *bgra);
        static u8 *gbuf;
        static u32 *gout;
        static size_t gcap;
        size_t need = (size_t)w * (size_t)h * 4;
        int keep = clr || ENV_ONCE("PPCX_GL_KEEPALPHA");
        if (gcap < need) {
            free(gbuf);
            free(gout);
            gbuf = malloc(need);
            gout = malloc(need);
            gcap = (gbuf && gout) ? need : 0;
        }
        if (gbuf && gout) {
            if (METAL) {
                glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, gbuf);
                e2e_gl_frame(gbuf, w, h);
                for (y = 0; y < h; y++) {
                    const u8 *s = gbuf + (size_t)(h - 1 - y) * (size_t)w * 4;
                    u32 *d = gout + (size_t)y * (size_t)w;
                    int k;
                    for (k = 0; k < w; k++, s += 4)
                        d[k] = ((u32)(keep ? s[3] : 0xffu) << 24) | ((u32)s[0] << 16) | ((u32)s[1] << 8) | (u32)s[2];
                }
            } else {
                glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, gbuf);
                u32 or_a = keep ? 0u : 0xff000000u;
                for (y = 0; y < h; y++) {
                    const u32 *s = (const u32 *)(gbuf + (size_t)(h - 1 - y) * (size_t)w * 4);
                    u32 *d = gout + (size_t)y * (size_t)w;
                    int k;
                    if (!or_a)
                        memcpy(d, s, (size_t)w * 4);
                    else
                        for (k = 0; k < w; k++) d[k] = s[k] | or_a;
                }
            }
            glPixelStorei(GL_PACK_ALIGNMENT, al);
            glPixelStorei(GL_PACK_ROW_LENGTH, rl);
            glPixelStorei(GL_PACK_SKIP_PIXELS, sp);
            glPixelStorei(GL_PACK_SKIP_ROWS, sr);
            if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, sw);
            if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
            if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)fb);
            if (cgs_surface_gl_put(x->dwid, x->dsid, x->dx, x->dy, w, h, gout)) return;
            if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->fbo);
            if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0);
            if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, 0);
        }
    }
    if (METAL) { /* GLES reads RGBA bytes: turned into A R G B, rows reversed */
        static u8 *buf;
        static size_t cap;
        size_t need = (size_t)w * (size_t)h * 4;
        int keep = !x->dwid || clr || ENV_ONCE("PPCX_GL_KEEPALPHA");
        if (cap < need) {
            free(buf);
            buf = malloc(need);
            cap = buf ? need : 0;
        }
        if (buf) {
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
            e2e_gl_frame(buf, w, h);
            if (getenv("PPCX_STEXLOG")) {
                static int n;
                int gm_es_fb(void);
                unsigned gm_es_px(int, int);
                void gm_es_probe(void);
                if (n < 4 && getenv("PPCX_GL_PROBE")) {
                    gm_es_probe();
                    fprintf(stderr, "[probe] after a GLES clear to red: %08x\n", gm_es_px(1, 1));
                }
                if (n < 4)
                    fprintf(stderr,
                        "[present] ctx %08x GLES framebuffer %d, GLES pixel %08x, gl4es pixel %02x%02x%02x%02x\n", x->g,
                        gm_es_fb(), gm_es_px(w * 3 / 4, h / 2), buf[((h / 2) * w + w * 3 / 4) * 4],
                        buf[((h / 2) * w + w * 3 / 4) * 4 + 1], buf[((h / 2) * w + w * 3 / 4) * 4 + 2],
                        buf[((h / 2) * w + w * 3 / 4) * 4 + 3]);
                if (n++ % 50 == 0) {
                    const u8 *m = buf + ((size_t)h / 2 * w + (size_t)w / 2) * 4;
                    size_t q, nz = 0;
                    for (q = 0; q < (size_t)w * h; q++)
                        if (buf[4 * q] | buf[4 * q + 1] | buf[4 * q + 2]) nz++;
                    GLint vp[4] = {0};
                    glGetIntegerv(GL_VIEWPORT, vp);
                    fprintf(stderr,
                        "[present] ctx %08x %dx%d centre %02x%02x%02x%02x fb %d fbo %u: %zu lit, viewport %d %d %d %d, err %#x\n",
                        x->g, w, h, m[0], m[1], m[2], m[3], fb, x->fbo, nz, vp[0], vp[1], vp[2], vp[3], glGetError());
                }
            }
            for (y = 0; y < h; y++) {
                const u8 *s = buf + (size_t)(h - 1 - y) * (size_t)w * 4;
                u8 *d = dst + (size_t)y * rb;
                int k;
                k = 0;
#ifdef __aarch64__
                { /* RGBA -> A R G B, four pixels at a time */
                    static const uint8x16_t idx = {3, 0, 1, 2, 7, 4, 5, 6, 11, 8, 9, 10, 15, 12, 13, 14};
                    const uint8x16_t am = vreinterpretq_u8_u32(vdupq_n_u32(keep ? 0 : 0xffu));
                    for (; k + 4 <= w; k += 4, s += 16, d += 16)
                        vst1q_u8(d, vorrq_u8(vqtbl1q_u8(vld1q_u8(s), idx), am));
                }
#endif
                for (; k < w; k++, s += 4, d += 4) {
                    d[0] = keep ? s[3] : 0xff;
                    d[1] = s[0];
                    d[2] = s[1];
                    d[3] = s[2];
                }
            }
        }
        goto restore;
    }
    if (rb == (u32)w * 4 && !x0) { /* one read, then the rows turned over in place */
        u8 *tmp = malloc((size_t)rb);
        glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8, dst);
        for (y = 0; tmp && y < h / 2; y++) {
            memcpy(tmp, dst + (size_t)y * rb, rb);
            memcpy(dst + (size_t)y * rb, dst + (size_t)(h - 1 - y) * rb, rb);
            memcpy(dst + (size_t)(h - 1 - y) * rb, tmp, rb);
        }
        free(tmp);
    } else {
        static u8 *rbuf;
        static size_t rcap;
        size_t need = (size_t)w * (size_t)h * 4;
        if (rcap < need) {
            free(rbuf);
            rbuf = malloc(need);
            rcap = rbuf ? need : 0;
        }
        if (rbuf) {
            glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8, rbuf);
            for (y = 0; y < h; y++)
                memcpy(dst + (size_t)y * rb, rbuf + (size_t)(h - 1 - y) * (size_t)w * 4, (size_t)w * 4);
        } else
            for (y = 0; y < h; y++)
                glReadPixels(0, h - 1 - y, w, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8, dst + (size_t)y * rb);
    }
    /* a window's GL surface is opaque (10.6's, unless asked for
       AGL_SURFACE_OPACITY 0): Halo draws its menu with alpha writes off over
       a clear to alpha 0, and the window showed black */
    if (x->dwid && !clr && !ENV_ONCE("PPCX_GL_KEEPALPHA")) {
        int xx;
        for (y = 0; y < h; y++) {
            u8 *r = dst + (size_t)y * rb;
            for (xx = 0; xx < w; xx++) r[4 * xx] = 0xff;
        }
    }
restore:
    if (clr)
        for (y = 0; y < h; y++) { /* the frame (premultiplied A R G B) over what is under it */
            u8 *d = dst + (size_t)y * rb, *u = x->under + (size_t)y * w * 4, *s = x->shown + (size_t)y * w * 4;
            int k, j;
            for (k = 0; k < w; k++, d += 4, u += 4, s += 4) {
                unsigned ia = 255u - d[0];
                if (ia)
                    for (j = 0; j < 4; j++) {
                        unsigned v = d[j] + (u[j] * ia + 127u) / 255u;
                        d[j] = (u8)(v > 255 ? 255 : v);
                    }
                memcpy(s, d, 4);
            }
        }
    glPixelStorei(GL_PACK_ALIGNMENT, al);
    glPixelStorei(GL_PACK_ROW_LENGTH, rl);
    glPixelStorei(GL_PACK_SKIP_PIXELS, sp);
    glPixelStorei(GL_PACK_SKIP_ROWS, sr);
    if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, sw);
    if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
    if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)fb);
    if (x->dwid) cgs_win_flushed(x->dwid);
}

/* A context's viewport takes its drawable's size when it is first given one; a full-screen drawable (made by
   CGLSetFullScreen / aglSetFullScreen) is that for a context used before without one. Keynote's slideshow never set
   it: its slide was drawn into an earlier, smaller viewport and the screen stayed black. PPCX_NO_FSVIEWPORT=1 */
static void fs_viewport(glctx_t *x) {
    x->fsvp = 0;
    if (getenv("PPCX_NO_FSVIEWPORT") || !x->ow || !x->oh) return;
    glViewport(0, 0, (GLsizei)x->ow, (GLsizei)x->oh);
    glScissor(0, 0, (GLsizei)x->ow, (GLsizei)x->oh);
    GLTR("[agl] full-screen viewport %ux%u\n", x->ow, x->oh);
}

/* GL: "when a context is first attached to a window, the viewport's width and height are set to that window's".
   gl4es / GLES instead start a context's viewport at the size of the first surface the Metal layer bound, so a
   context that never calls glViewport drew into another context's size: Keynote's QuickTime export (a 1024x768
   offscreen window whose renderer never sets one) took the document canvas's viewport - squashed into 685 of
   768 rows on a laptop-size screen, and less with a smaller document window. The first window drawable of a
   context now sets its viewport and scissor box to the GL area, as fs_viewport does for a full-screen one.
   PPCX_NO_FIRSTVIEWPORT=1: not. */
static void first_viewport(glctx_t *x) {
    if (x->hadsurf || (!x->dwid && !x->dport) || !x->ow || !x->oh || getenv("PPCX_NO_FIRSTVIEWPORT")) return;
    x->hadsurf = 1;
    x->fsvp = 1;
    if (t_cur == x) fs_viewport(x);
}

/* this thread's context was released: gl calls do nothing (gl_call1) */
static __thread int t_ctx_released;
static __thread u32 t_cur_gen; /* the gen of t_cur when it was made current */
static u32 g_ctxgen;
static void ctx_destroy(glctx_t *x);

/* Makes x the calling thread's context (0: none) and gives it its drawable. */
static void ctx_current(glctx_t *x) {
    static int el = -1;
    GLenum e0 = 0, e1 = 0, e2 = 0;
    glctx_t *old = t_cur;
    if (x) t_ctx_released = 0;
    if (el < 0) el = getenv("PPCX_GLERRLOG") ? 1 : 0;
    if (METAL)
        gm_current(x ? x->gm : 0);
    else
        CGLSetCurrentContext(x ? x->n : 0);
    if (old && (old->gen != t_cur_gen || !old->g)) old = 0; /* (destroyed since, on another thread) */
    t_cur = x;
    t_cur_gen = x ? x->gen : 0;
    /* threads each is current on: a released one goes when none has it */
    if (old != x) {
        if (x) __sync_add_and_fetch(&x->cur, 1);
        if (old && __sync_sub_and_fetch(&old->cur, 1) <= 0 && old->released == 1) {
            GLTR("[cgl] released context %08x destroyed\n", old->g);
            ctx_destroy(old);
        }
    }
    if (!x) return;
    if (el) e0 = glGetError();
    if (!x->init) { /* big-endian pixel data: the host swaps it */
        x->init = 1;
        /* (Metal: swapped here, gl_generic) */
        if (!METAL) {
            glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
            glPixelStorei(GL_PACK_SWAP_BYTES, 1);
        }
    }
    off_fbo(x);
    if (el) e1 = glGetError();
    if (x->fsvp) fs_viewport(x);
    if (el) {
        e2 = glGetError();
        if (e0 || e1 || e2)
            fprintf(stderr, "[glerr] make current %08x: before %#x, framebuffer %#x, viewport %#x\n", x->g, e0, e1, e2);
    }
}

/* ---- client vertex arrays: recorded, converted at each draw ---- */
static __thread void *t_array_buf[NARR + 1];
static __thread size_t t_array_buf_size[NARR + 1];

static void *scratch(int k, size_t n) {
    if (t_array_buf_size[k] < n) {
        free(t_array_buf[k]);
        t_array_buf[k] = malloc(n + 64);
        t_array_buf_size[k] = t_array_buf[k] ? n : 0;
    }
    return t_array_buf[k];
}

static int gl_type_size(int type) {
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT: return 2;
    case GL_DOUBLE: return 8;
    default: return 4;
    }
}

static void arr_native_ptr(int k, int size, int type, int stride, const void *p) {
    switch (k) {
    case A_VTX: glVertexPointer(size, (GLenum)type, stride, p); break;
    case A_COL: glColorPointer(size, (GLenum)type, stride, p); break;
    case A_NRM: glNormalPointer((GLenum)type, stride, p); break;
    case A_SCOL: glSecondaryColorPointer(size, (GLenum)type, stride, p); break;
    case A_FOG: glFogCoordPointer((GLenum)type, stride, p); break;
    default:
        if (k >= A_ATTR0) {
            glVertexAttribPointer((GLuint)(k - A_ATTR0), size, (GLenum)type, (GLboolean)t_arr[k].norm, stride, p);
            break;
        }
        glClientActiveTexture(GL_TEXTURE0 + (GLenum)(k - A_TEX0));
        glTexCoordPointer(size, (GLenum)type, stride, p);
        glClientActiveTexture(GL_TEXTURE0 + (GLenum)t_cat);
        break;
    }
}

/* ---- buffer objects: array and element buffers live in guest memory, as the app wrote them (big-endian), and
   draws read them as client arrays (converted at each draw). The host had them unconverted: a game's vertex
   floats in a buffer were drawn byte-swapped, and glMapBuffer gave the guest a 64-bit host pointer cut to 32
   bits (tests/ppc/gl_vbo). Pixel buffers are the same (tests/ppc/gl_pbo; QMPlay2 puts its video's planes there and got
   no memory for them): a pixel call's offset becomes the buffer's guest address (pbo_arg). PPCX_GL_HOSTBUF=1: as
   before. ---- */
typedef struct {
    u32 name;
    ga_t ga, size, cap;
    u32 usage;
    int mapped;
} gbuf_t;

static gbuf_t *g_buffers;
static int g_nbuffers, g_buffers_cap;
static pthread_mutex_t g_bufmu = PTHREAD_MUTEX_INITIALIZER;

static int buf_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("PPCX_GL_HOSTBUF") ? 0 : 1;
    return on;
}

static int is_buffer_target(u32 t) {
    return buf_on() && (t == 0x8892 /* GL_ARRAY_BUFFER */ || t == 0x8893 /* GL_ELEMENT_ARRAY_BUFFER */ || t == 0x88EB ||
                           t == 0x88EC /* GL_PIXEL_(UN)PACK_BUFFER */);
}

static gbuf_t *buf_find(u32 name, int make) { /* (under g_bufmu) */
    int i;
    if (!name) return 0;
    for (i = 0; i < g_nbuffers; i++)
        if (g_buffers[i].name == name) return &g_buffers[i];
    if (!make) return 0;
    if (g_nbuffers == g_buffers_cap) {
        int nc = g_buffers_cap ? g_buffers_cap * 2 : 64;
        gbuf_t *nb = realloc(g_buffers, (size_t)nc * sizeof *nb);
        if (!nb) return 0;
        g_buffers = nb;
        g_buffers_cap = nc;
    }
    memset(&g_buffers[g_nbuffers], 0, sizeof g_buffers[0]);
    g_buffers[g_nbuffers].name = name;
    return &g_buffers[g_nbuffers++];
}

static ga_t buf_addr(u32 name) { /* a buffer's guest address (0: none or empty) */
    gbuf_t *b;
    ga_t a = 0;
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(name, 0)) && b->size) a = b->ga;
    pthread_mutex_unlock(&g_bufmu);
    return a;
}

static u32 *buf_bound(u32 t) {
    static __thread u32 none;
    return t == 0x8892 ? &t_ab : t == 0x8893 ? &t_eab : t_cur ? &t_cur->pxb[t & 1 ? 0 : 1] : &none;
}

static void h_glBindBuffer(cpu_t *c) {
    if (!is_buffer_target(R(3))) {
        glBindBuffer(R(3), R(4));
        return;
    }
    *buf_bound(R(3)) = R(4);
}

static void h_glBufferData(cpu_t *c) { /* (target, size, data, usage) */
    u32 t = R(3);
    ga_t sz = (ga_t)R(4), d = ga_of(R(5));
    gbuf_t *b;
    if (!is_buffer_target(t)) {
        glBufferData(t, (GLsizeiptr)sz, d && mem_mapped(d, sz) ? GPTR(d) : 0, R(6));
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if (!(b = buf_find(*buf_bound(t), 1))) {
        pthread_mutex_unlock(&g_bufmu);
        return;
    }
    if (sz > b->cap) {
        ga_t na = mem_alloc(0, sz, MEM_ANYWHERE);
        if (!na) {
            pthread_mutex_unlock(&g_bufmu);
            return;
        }
        if (b->ga) mem_free(b->ga, b->cap);
        b->ga = na;
        b->cap = (sz + 4095) & ~(ga_t)4095u;
    }
    b->size = sz;
    b->usage = R(6);
    b->mapped = 0;
    if (b->ga) {
        if (d && mem_mapped(d, sz))
            memmove(GPTR(b->ga), GPTR(d), sz);
        else
            memset(GPTR(b->ga), 0, sz);
    }
    pthread_mutex_unlock(&g_bufmu);
}

static void h_glBufferSubData(cpu_t *c) { /* (target, offset, size, data) */
    u32 t = R(3);
    ga_t off = (ga_t)R(4), sz = (ga_t)R(5), d = ga_of(R(6));
    gbuf_t *b;
    if (!is_buffer_target(t)) {
        if (d && mem_mapped(d, sz)) glBufferSubData(t, (GLintptr)off, (GLsizeiptr)sz, GPTR(d));
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(*buf_bound(t), 0)) && b->ga && (u64)off + sz <= b->size && d && mem_mapped(d, sz))
        memmove(GPTR(b->ga + off), GPTR(d), sz);
    pthread_mutex_unlock(&g_bufmu);
}

static void h_glGetBufferSubData(cpu_t *c) {
    u32 t = R(3);
    ga_t off = (ga_t)R(4), sz = (ga_t)R(5), d = ga_of(R(6));
    gbuf_t *b;
    if (!is_buffer_target(t)) {
        if (d && mem_mapped(d, sz)) glGetBufferSubData(t, (GLintptr)off, (GLsizeiptr)sz, GPTR(d));
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(*buf_bound(t), 0)) && b->ga && (u64)off + sz <= b->size && d && mem_mapped(d, sz))
        memmove(GPTR(d), GPTR(b->ga + off), sz);
    pthread_mutex_unlock(&g_bufmu);
}

static void h_glMapBuffer(cpu_t *c) { /* the buffer's guest memory itself: nothing to copy at unmap */
    u32 t = R(3);
    gbuf_t *b;
    ga_t a = 0;
    /* (a host pointer is no use to the guest) */
    if (!is_buffer_target(t)) {
        R(3) = 0;
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(*buf_bound(t), 0)) && b->ga && b->size && !b->mapped) {
        b->mapped = 1;
        a = b->ga;
    }
    pthread_mutex_unlock(&g_bufmu);
    R(3) = a;
}

static void h_glUnmapBuffer(cpu_t *c) {
    u32 t = R(3);
    gbuf_t *b;
    int ok = 0;
    if (!is_buffer_target(t)) {
        R(3) = glUnmapBuffer(t);
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(*buf_bound(t), 0)) && b->mapped) {
        b->mapped = 0;
        ok = 1;
    }
    pthread_mutex_unlock(&g_bufmu);
    R(3) = (u32)ok;
}

static void h_glGetBufferParameteriv(cpu_t *c) { /* (target, pname, params) */
    u32 t = R(3), pn = R(4);
    ga_t out = ga_of(R(5));
    gbuf_t *b;
    GLint v = 0;
    if (!out || !mem_mapped(out, 4)) return;
    if (!is_buffer_target(t)) {
        glGetBufferParameteriv(t, pn, &v);
        st32(out, (u32)v);
        return;
    }
    pthread_mutex_lock(&g_bufmu);
    if ((b = buf_find(*buf_bound(t), 0))) {
        switch (pn) {
        case 0x8764: v = (GLint)b->size; break;
        case 0x8765: v = (GLint)b->usage; break;
        case 0x88BB: v = 0x88BA /* GL_READ_WRITE */; break;
        case 0x88BC: v = b->mapped; break;
        }
    }
    pthread_mutex_unlock(&g_bufmu);
    st32(out, (u32)v);
}

static void h_glGetBufferPointerv(cpu_t *c) {
    u32 t = R(3);
    ga_t out = ga_of(R(5));
    gbuf_t *b;
    ga_t a = 0;
    if (!out || !mem_mapped(out, WSZ)) return;
    if (is_buffer_target(t)) {
        pthread_mutex_lock(&g_bufmu);
        if ((b = buf_find(*buf_bound(t), 0)) && b->mapped) a = b->ga;
        pthread_mutex_unlock(&g_bufmu);
    }
    stp(out, a);
}

static void h_glDeleteBuffers(cpu_t *c) { /* (n, names) */
    int n = (int)R(3), i, k;
    ga_t g = ga_of(R(4));
    GLuint *names;
    if (n <= 0 || !g || !mem_mapped(g, (u32)n * 4) || !(names = malloc((size_t)n * sizeof *names))) return;
    pthread_mutex_lock(&g_bufmu);
    for (i = 0; i < n; i++) {
        gbuf_t *b;
        names[i] = ld32(g + 4 * (u32)i);
        if ((b = buf_find(names[i], 0))) {
            if (b->ga) mem_free(b->ga, b->cap);
            *b = g_buffers[--g_nbuffers];
        }
        if (t_ab == names[i]) t_ab = 0;
        if (t_eab == names[i]) t_eab = 0;
        if (t_cur)
            for (k = 0; k < 2; k++)
                if (t_cur->pxb[k] == names[i]) t_cur->pxb[k] = 0;
    }
    pthread_mutex_unlock(&g_bufmu);
    glDeleteBuffers(n, names);
    free(names);
}

static void h_glGetIntegervBuf(u32 pn, ga_t out) { /* (from the generic glGetIntegerv: the bindings it cannot know) */
    if (!buf_on() || !out || !mem_mapped(out, 4)) return;
    if (pn == 0x8894)
        st32(out, t_ab);
    else if (pn == 0x8895)
        st32(out, t_eab);
    else if ((pn == 0x88ED || pn == 0x88EF) && t_cur)
        st32(out, t_cur->pxb[pn == 0x88EF]);
}

/* a call that reads or writes pixels through its last argument, with a pixel buffer bound: that is an offset into it.
   ponytail: glPushClientAttrib doesn't save the two bindings; add it when a program needs it */
static __thread int t_pbo_offset_added;

static void pbo_arg(cpu_t *c, const oah_glx_ent *e) {
    const char *n = e->name, *p;
    int slot = 0, get;
    ga_t a;
    reg_t v;
    t_pbo_offset_added = 0;
    if (!t_cur || !(t_cur->pxb[0] | t_cur->pxb[1]) || !strncmp(n, "glCopy", 6)) return;
    if (!strstr(n, "TexImage") && !strstr(n, "TexSubImage") && !strstr(n, "Pixels") && strcmp(n, "glBitmap")) return;
    get = !strncmp(n, "glGet", 5) || !strncmp(n, "glRead", 6);
    if (!t_cur->pxb[!get] || !(a = buf_addr(t_cur->pxb[!get]))) return;
    for (p = e->sig; *p; p++) slot += *p == ',';
    if (p[-2] != 'P' && p[-2] != 'Q') return;
    v = guest_arg(c, slot) + a;
    t_pbo_offset_added = 1;
    if (slot < 8)
        c->gpr[3 + slot] = v;
    else
        stl(ga_of(c->gpr[1]) + WSZ * (6 + (u32)slot), v);
}

static void arr_set(int k, int size, int type, int stride, ga_t ptr) {
    GLint vbo = 0;
    arr_t *a = &t_arr[k];
    a->buf = buf_on() ? t_ab : 0; /* (guest-memory buffer: ptr is an offset, read at each draw) */
    if (!buf_on()) glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->ptr = ptr;
    a->vbo = vbo != 0;
    if (gltr_draws()) {
        static int n;
        if (n++ < 400)
            GLTR("[gl] array %d: size %d type %#x stride %d at %08llx%s\n", k, size, type, stride, (u64)ptr,
                a->vbo ? " (buffer)" : "");
    }
    /* an offset: the buffer is the host's */
    if (a->vbo) arr_native_ptr(k, size, type, stride, (const void *)(uintptr_t)ptr);
}

/* the enabled client arrays' vertices lo..hi, byte-swapped into scratch */
static void arrays_setup_ex(int lo, int hi, int rebase) {
    int k, n = hi - lo + 1;
    if (n <= 0) return;
    for (k = 0; k < NARR; k++) {
        arr_t *a = &t_arr[k];
        int ts, esz, st, i, j;
        u8 *buf, *d;
        const u8 *s;
        ga_t ap;
        if (!a->en || a->vbo) continue;
        ap = a->buf ? buf_addr(a->buf) + a->ptr : a->ptr;
        if (!ap || (a->buf && ap == a->ptr)) continue;
        ts = gl_type_size(a->type);
        esz = (k == A_NRM ? 3 : k == A_FOG ? 1 : a->size) * ts;
        st = a->stride ? a->stride : esz;
        if (!mem_mapped(ap + (u32)lo * (u32)st, (u32)((n - 1) * st + esz))) continue;
        buf = d = (u8 *)scratch(k, (size_t)n * esz);
        if (!buf) continue;
        s = (const u8 *)GPTR(ap) + (size_t)lo * st;
        for (i = 0; i < n; i++, s += st, d += esz) {
            if (ts == 1)
                memcpy(d, s, (size_t)esz);
            else
                for (j = 0; j < esz / ts; j++) swap_elements(d + j * ts, s + j * ts, 1, ts);
        }
        arr_native_ptr(k, k == A_NRM ? 3 : k == A_FOG ? 1 : a->size, a->type, 0, rebase ? buf : buf - (size_t)lo * esz);
    }
}

static void arrays_setup(int lo, int hi) {
    arrays_setup_ex(lo, hi, 0);
}

static int arr_index(GLenum cap) {
    switch (cap) {
    case GL_VERTEX_ARRAY: return A_VTX;
    case GL_COLOR_ARRAY: return A_COL;
    case GL_NORMAL_ARRAY: return A_NRM;
    case GL_SECONDARY_COLOR_ARRAY: return A_SCOL;
    case GL_FOG_COORD_ARRAY: return A_FOG;
    case GL_TEXTURE_COORD_ARRAY: return A_TEX0 + t_cat;
    }
    return -1;
}

/* ---- the generic path ---- */
typedef struct {
    int ok, n;
    void *fn;
    ffi_cif cif;
    ffi_type *at[20];
    /* cnt: static element count + 1, 0 unknown, -1 none */
    char kind[20], esz[20], out[20], wide[20];
    signed char cnt[20];
    /* a pixel transfer's "type" argument (-1 none), and whether it packs (reads back) */
    int tyarg, typack;
    signed char iw, ih, idp, ifm, ipx; /* its width, height, depth, format and pixels arguments (-1 none) */
} gent_t;

static gent_t *g_gl_entries;

/* How many values parameter pname of GL call fn has: that many are swapped. */
static int pname_count(const char *fn, u32 pname) {
    switch (pname) {
    case 0x1200:
    case 0x1201:
    case 0x1202:
    case 0x1203:
    case 0x1600:
    case 0x1602:
    case 0x2201:
    case 0x1004:
    case 0x0B66:
    case 0x0B53:
    case 0x2501:
    case 0x2502: return 4;
    case 0x1204:
    case 0x1603: return 3;
    }
    if (!strncmp(fn, "glGet", 5) && !strstr(fn, "TexLevelParameter") && !strstr(fn, "Light") &&
        !strstr(fn, "Material") && !strstr(fn, "TexEnv") && !strstr(fn, "TexParameter") && !strstr(fn, "TexGen")) {
        /* glGet: how many values the state has (liboah oah_gl_getcount, the common ones) */
        switch (pname) {
        case GL_VIEWPORT:
        case GL_SCISSOR_BOX:
        case GL_COLOR_CLEAR_VALUE:
        case GL_COLOR_WRITEMASK:
        case GL_CURRENT_COLOR:
        case GL_CURRENT_TEXTURE_COORDS:
        case GL_CURRENT_RASTER_POSITION:
        case GL_CURRENT_RASTER_COLOR:
        case GL_FOG_COLOR:
        case GL_LIGHT_MODEL_AMBIENT:
        case GL_BLEND_COLOR:
        case GL_ACCUM_CLEAR_VALUE:
        case GL_CURRENT_SECONDARY_COLOR: return 4;
        case GL_MODELVIEW_MATRIX:
        case GL_PROJECTION_MATRIX:
        case GL_TEXTURE_MATRIX:
        case GL_COLOR_MATRIX:
        case GL_TRANSPOSE_MODELVIEW_MATRIX:
        case GL_TRANSPOSE_PROJECTION_MATRIX:
        case GL_TRANSPOSE_TEXTURE_MATRIX: return 16;
        case GL_CURRENT_NORMAL: return 3;
        case GL_DEPTH_RANGE:
        case GL_MAX_VIEWPORT_DIMS:
        case GL_POLYGON_MODE:
        case GL_ALIASED_POINT_SIZE_RANGE:
        case GL_ALIASED_LINE_WIDTH_RANGE:
        case GL_SMOOTH_POINT_SIZE_RANGE:
        case GL_SMOOTH_LINE_WIDTH_RANGE:
        case GL_MAP2_GRID_SEGMENTS: return 2;
        case GL_COMPRESSED_TEXTURE_FORMATS: {
            GLint k = 0;
            glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &k);
            return k > 0 && k < 256 ? k : 64;
        }
        }
        return 1;
    }
    return 1;
}

/* how many elements pointer argument ai points to; vals: the integer arguments so far (0: unknown) */
static int arg_count(const char *fn, const char *argn, int ai, const ga_t *val, int dyn) {
    char names[20][32];
    int nn = 0, i, L = (int)strlen(fn);
    const char *p = argn, *q;
    while (*p && nn < 20) {
        int l;
        q = strchr(p, ',');
        l = q ? (int)(q - p) : (int)strlen(p);
        if (l > 31) l = 31;
        memcpy(names[nn], p, (size_t)l);
        names[nn][l] = 0;
        nn++;
        if (!q) break;
        p = q + 1;
    }
    if (!strncmp(fn, "glUniformMatrix", 15)) {
        int d = fn[15] - '0';
        return dyn && d >= 2 && d <= 4 && fn[16] == 'f' ? (int)val[1] * d * d : 0;
    }
    { /* (the ARB / EXT names too: glUniform2fvARB's floats went to GL unswapped - Keynote's theme chooser, scrolled to
         a theme further down, drew nothing; at the top its offsets were 0, the same either way) */
        int e = L;
        while (e > 9 && fn[e - 1] >= 'A' && fn[e - 1] <= 'Z') e--;
        if (!strncmp(fn, "glUniform", 9) && fn[9] >= '1' && fn[9] <= '4' && fn[e - 1] == 'v')
            return dyn ? (int)val[1] * (fn[9] - '0') : 0;
    }
    if (strstr(fn, "Matrix") && (!strncmp(fn, "glLoad", 6) || !strncmp(fn, "glMult", 6))) return 16;
    {
        char b[64];
        int k = L;
        snprintf(b, sizeof b, "%s", fn);
        while (k > 0 && b[k - 1] >= 'A' && b[k - 1] <= 'Z') k--;
        if (k > 0 && b[k - 1] == 'v') {
            k--;
            while (k > 0 && strchr("bsifdu", b[k - 1])) k--;
            if (k > 0 && b[k - 1] >= '1' && b[k - 1] <= '4') return b[k - 1] - '0';
        }
    }
    for (i = 0; i < nn; i++)
        if (!strcmp(names[i], "pname")) return dyn ? pname_count(fn, val[i]) : 0;
    if (nn >= 2 && !strcmp(names[0], "n") && ai >= 1) return dyn ? (int)val[0] : 0;
    return 0;
}

/* Works out, at the first call, how GL function idx is to be called: its libffi signature, and for each pointer the
   element size and how many elements there are (from its name, "n" or "pname"). */
static int gent_init(u32 idx) {
    const oah_glx_ent *e = &g_glx_tab[idx];
    gent_t *g = &g_gl_entries[idx];
    const char *p = e->sig + 2;
    int ai = 0;
    char names[20][32];
    int nn = 0;
    {
        const char *q, *s = e->argn;
        while (*s && nn < 20) {
            int l;
            q = strchr(s, ',');
            l = q ? (int)(q - s) : (int)strlen(s);
            if (l > 31) l = 31;
            memcpy(names[nn], s, (size_t)l);
            names[nn][l] = 0;
            nn++;
            if (!q) break;
            s = q + 1;
        }
    }
    g->fn = host_gl_sym(e->name);
    while (*p && ai < 20) {
        char k = *p;
        g->kind[ai] = k;
        if (k == 'f') {
            g->at[ai] = &ffi_type_float;
            p++;
        } else if (k == 'd') {
            g->at[ai] = &ffi_type_double;
            p++;
        } else if (k == 'i') {
            /* GLintptr / GLsizeiptr are 64-bit here */
            g->wide[ai] = strstr(e->name, "Buffer") && ai < nn &&
                          (!strcmp(names[ai], "size") || !strcmp(names[ai], "offset") || !strcmp(names[ai], "length"));
            g->at[ai] = g->wide[ai] ? &ffi_type_sint64 : &ffi_type_sint32;
            p++;
        } else {
            g->esz[ai] = (char)(p[1] - '0');
            g->out[ai] = k == 'Q';
            g->at[ai] = &ffi_type_pointer;
            {
                int s = arg_count(e->name, e->argn, ai, 0, 0);
                g->cnt[ai] = s > 0 && s < 127 ? (signed char)(s + 1) : 0;
            }
            p += 2;
        }
        ai++;
        if (*p == ',') p++;
    }
    g->n = ai;
    g->tyarg = -1;
    if (strstr(e->name, "Image") || strstr(e->name, "Pixels")) {
        int i2;
        for (i2 = 0; i2 < nn && i2 < ai; i2++)
            if (!strcmp(names[i2], "type")) g->tyarg = i2;
        g->iw = g->ih = g->idp = g->ifm = g->ipx = -1;
        for (i2 = 0; i2 < nn && i2 < ai; i2++) {
            if (!strcmp(names[i2], "width"))
                g->iw = (signed char)i2;
            else if (!strcmp(names[i2], "height"))
                g->ih = (signed char)i2;
            else if (!strcmp(names[i2], "depth"))
                g->idp = (signed char)i2;
            else if (!strcmp(names[i2], "format"))
                g->ifm = (signed char)i2;
            else if (g->kind[i2] == 'P' || g->kind[i2] == 'Q')
                g->ipx = (signed char)i2;
        }
        g->typack = !strncmp(e->name, "glReadPixels", 12) || !strncmp(e->name, "glGetTex", 8);
    }
    g->ok = g->fn && ffi_prep_cif(&g->cif, FFI_DEFAULT_ABI, (unsigned)ai,
                         e->sig[0] == 'v'   ? &ffi_type_void
                         : e->sig[0] == 'b' ? &ffi_type_uint8
                                            : &ffi_type_sint32,
                         g->at) == FFI_OK
                ? 1
                : -1;
    if (g->ok < 0) fprintf(stderr, "ppcx: [gl] %s: no host function\n", e->name);
    return g->ok;
}

/* Metal: gl4es has no GL_UNPACK/PACK_SWAP_BYTES, which the host's OpenGL did for us (the guest's pixels are
   big-endian): a transfer's pixels are swapped here, unpacking into a copy, packing in place after the read.
   bpp / element size from format and type; rows as the pixel-store state lays them out. */
static int px_esz(u32 ty) {
    switch (ty) {
    case 0x1402:
    case 0x1403:
    case 0x140B:
    case 0x8033:
    case 0x8034:
    case 0x8363:
    case 0x8364:
    case 0x8365:
    case 0x8366:
    case 0x85BA:
    case 0x85BB: return 2;
    case 0x1404:
    case 0x1405:
    case 0x1406:
    case 0x8035:
    case 0x8036:
    case 0x8367:
    case 0x8368:
    case 0x84FA: return 4;
    }
    return 1;
}

static int px_packed(u32 ty) {
    return (ty >= 0x8032 && ty <= 0x8036) || (ty >= 0x8362 && ty <= 0x8368) || ty == 0x84FA || ty == 0x85BA ||
           ty == 0x85BB;
}

static int px_comps(u32 f) {
    switch (f) {
    case 0x1907:
    case 0x80E0: return 3;
    case 0x1908:
    case 0x80E1: return 4;
    case 0x190A: return 2;
    }
    return 1;
}

static void px_swap(int pack, int w, int h, int d, u32 fmt, u32 ty, u8 *data) {
    int esz = px_esz(ty), bpp, al, rl, sr, sp, ih = 0, si = 0, z, y;
    size_t rs, is;
    if (esz == 1 || !data || w <= 0 || h <= 0) return;
    bpp = px_packed(ty) ? esz : px_comps(fmt) * esz;
    glGetIntegerv(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, &al);
    glGetIntegerv(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, &rl);
    glGetIntegerv(pack ? GL_PACK_SKIP_ROWS : GL_UNPACK_SKIP_ROWS, &sr);
    glGetIntegerv(pack ? GL_PACK_SKIP_PIXELS : GL_UNPACK_SKIP_PIXELS, &sp);
    if (d > 1 && !pack) {
        glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &ih);
        glGetIntegerv(GL_UNPACK_SKIP_IMAGES, &si);
    }
    if (al <= 0) al = 4;
    {
        GLint rb = METAL && t_cur ? (pack ? t_cur->pack_rb : t_cur->unpack_rb) : 0;
        rs = rb > 0 ? (size_t)rb : ((size_t)(rl > 0 ? rl : w) * bpp + (size_t)al - 1) / (size_t)al * (size_t)al;
    }
    is = rs * (size_t)(ih > 0 ? ih : h);
    for (z = 0; z < (d > 0 ? d : 1); z++)
        for (y = 0; y < h; y++) {
            u8 *r = data + (size_t)(si + z) * is + (size_t)(sr + y) * rs + (size_t)sp * bpp;
            swap_elements(r, r, w * bpp / esz, esz);
        }
}

/* how much of n bytes at a is mapped, from a up to the first page that is not. px_span's count runs a row past the
   image, so an image at the end of its allocation "was not mapped" and lost the pages from its end in 4 KB steps
   from that count: Pages' template chooser's reflection fade (240x72, 69120 bytes in 17 pages, counted 70080) lost
   its last rows whenever the next page was free - a white line under each template, two launches in five. */
static size_t mapped_prefix(ga_t a, size_t n) {
    u64 p = a & ~(u64)(GPAGE - 1), e = (u64)a + (n ? n : 1);
    for (; p < e; p += GPAGE)
        if (!mem_mapped((ga_t)p, 1)) {
            size_t m;
            if (p <= a) return 0;
            m = (size_t)(p - a);
            return m < n ? m : n;
        }
    return n;
}

static size_t px_span(int w, int h, int d, u32 fmt, u32 ty) { /* how many bytes px_swap may touch (unpack) */
    int esz = px_esz(ty), bpp = px_packed(ty) ? esz : px_comps(fmt) * esz, al, rl, sr, sp, ih = 0, si = 0;
    size_t rs;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
    if (d > 1) {
        glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &ih);
        glGetIntegerv(GL_UNPACK_SKIP_IMAGES, &si);
    }
    if (al <= 0) al = 4;
    rs = (METAL && t_cur && t_cur->unpack_rb > 0)
             ? (size_t)t_cur->unpack_rb
             : ((size_t)(rl > 0 ? rl : w) * bpp + (size_t)al - 1) / (size_t)al * (size_t)al;
    return rs * (size_t)(ih > 0 ? ih : h) * (size_t)(si + (d > 0 ? d : 1)) + rs * (size_t)sr + (size_t)sp * bpp + rs;
}

#define NCTX_DP 16

static void px_count(int k) { /* (PPCX_GLTRACE: pixel copies and glFinish every 5 s) */
    static unsigned n[6];
    static double t0;
    struct timespec ts;
    double t;
    if (g_gltrace <= 0) return;
    n[k]++;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    t = ts.tv_sec + ts.tv_nsec / 1e9;
    if (!t0) t0 = t;
    if (t - t0 >= 5) {
        fprintf(stderr,
            "[gl] per %.0f s: CopyPixels colour %u depth %u, DrawPixels depth %u other %u, glFinish %u, swaps %u\n",
            t - t0, n[0], n[1], n[2], n[3], n[4], n[5]);
        memset(n, 0, sizeof n);
        t0 = t;
    }
}

static int depdp_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_DEPTHDP");
    return v;
}

/* Metal: depth pixel transfers. gl4es refuses glDrawPixels of GL_DEPTH_COMPONENT (GL_INVALID_ENUM, nothing drawn),
   and a depth glCopyPixels out of an emulated AUX buffer was skipped (the AUX framebuffer had no depth), so the
   depth buffer kept whatever the last frame left in it. SimCity 4 keeps its city view in AUX0 and puts it back each
   frame - the colour and the depth with glCopyPixels, or a saved picture with a colour and a 1280x960 float depth
   glDrawPixels - and then draws its cars and other moving things depth-tested against it: they came out cut into
   pieces, and with the tint of its "behind something" pass where nothing was in front. Depth is written here with
   gl_FragDepth by a quad over the image (colour masked off; depth test and mask, scissor and stencil as the app set
   them, as GL's own glDrawPixels fragments go through them): from the values packed 24-bit into an RGBA8 texture
   (glDrawPixels), or from the AUX buffer's depth texture (glCopyPixels; on Metal an AUX buffer's depth is a
   texture). PPCX_NO_DEPTHDP=1: as before. */
static struct {
    const glctx_t *x;
    GLuint prog;
} g_dp[NCTX_DP];

/* The shader program of context x that writes depth from a texture; made at its first use. 0: it doesn't compile
   here. */
static GLuint dp_prog(glctx_t *x) {
    static const char *vs = "varying vec2 uv;\nvoid main() { uv = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n";
    static const char *fs = "uniform sampler2D t;\nvarying vec2 uv;\nvoid main() {\n"
                            "  vec3 c = floor(texture2D(t, uv).rgb * 255.0 + 0.5);\n"
                            "  gl_FragDepth = (c.r * 65536.0 + c.g * 256.0 + c.b) / 16777215.0;\n"
                            "  gl_FragColor = vec4(0.0, 0.0, 0.0, 1.0);\n}\n";
    GLuint p, s1, s2;
    GLint ok = 0;
    int i, fr = -1;
    for (i = 0; i < NCTX_DP; i++) {
        if (g_dp[i].x == x) {
            if (g_dp[i].prog) return g_dp[i].prog;
            fr = i;
            break;
        }
        if (!g_dp[i].x && fr < 0) fr = i;
    }
    s1 = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(s1, 1, &vs, 0);
    glCompileShader(s1);
    s2 = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(s2, 1, &fs, 0);
    glCompileShader(s2);
    p = glCreateProgram();
    glAttachShader(p, s1);
    glAttachShader(p, s2);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char l1[1024], l2[1024], lg[1024];
        GLint c1 = 0, c2 = 0;
        l1[0] = l2[0] = lg[0] = 0;
        glGetShaderiv(s1, GL_COMPILE_STATUS, &c1);
        glGetShaderiv(s2, GL_COMPILE_STATUS, &c2);
        glGetShaderInfoLog(s1, sizeof l1, 0, l1);
        glGetShaderInfoLog(s2, sizeof l2, 0, l2);
        glGetProgramInfoLog(p, sizeof lg, 0, lg);
        fprintf(stderr, "ppcx: [gl] depth program: vertex %d %s / fragment %d %s / link %s\n", c1, l1, c2, l2, lg);
    }
    glDeleteShader(s1);
    glDeleteShader(s2);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    {
        GLint op = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &op);
        glUseProgram(p);
        glUniform1i(glGetUniformLocation(p, "t"), 0);
        glUseProgram((GLuint)op);
    }
    if (fr < 0) fr = (int)(((uintptr_t)x >> 4) % NCTX_DP);
    g_dp[fr].x = x;
    g_dp[fr].prog = p;
    return p;
}

void dp_forget(const glctx_t *x) {
    int i;
    for (i = 0; i < NCTX_DP; i++)
        if (g_dp[i].x == x) memset(&g_dp[i], 0, sizeof g_dp[i]);
}

/* the quad: window rectangle vx,vy vw x vh, texture coordinates u0,v0 - u1,v1 of tex on unit 0 */
static void dp_quad(
    GLuint p, GLuint tex, GLint vx, GLint vy, GLsizei vw, GLsizei vh, float u0, float v0, float u1, float v1) {
    GLboolean dt = glIsEnabled(GL_DEPTH_TEST), odm = 1;
    GLint odf = GL_LESS;
    /* (with the depth test off GL would leave the depth buffer alone; Apple's glDrawPixels / glCopyPixels of depth
       write it all the same - SimCity 4 copies its depth with the test off - as the host path's blit does) */
    if (!dt && !getenv("PPCX_DEPTHDP_STRICT")) {
        glGetIntegerv(GL_DEPTH_FUNC, &odf);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &odm);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glDepthMask(1);
    }
    GLint vp[4], prog = 0, act = 0, otex = 0, pm[2] = {GL_FILL, GL_FILL};
    GLboolean cm[4], cull;
    GLfloat tc[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glGetBooleanv(GL_COLOR_WRITEMASK, cm);
    cull = glIsEnabled(GL_CULL_FACE);
    glGetIntegerv(GL_POLYGON_MODE, pm);
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &otex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glViewport(vx, vy, vw, vh);
    glColorMask(0, 0, 0, 0);
    if (cull) glDisable(GL_CULL_FACE);
    if (pm[0] != GL_FILL || pm[1] != GL_FILL) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glUseProgram(p);
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0);
    glVertex2f(-1, -1);
    glTexCoord2f(u1, v0);
    glVertex2f(1, -1);
    glTexCoord2f(u1, v1);
    glVertex2f(1, 1);
    glTexCoord2f(u0, v1);
    glVertex2f(-1, 1);
    glEnd();
    glUseProgram((GLuint)prog);
    glTexCoord4fv(tc);
    if (pm[0] != GL_FILL || pm[1] != GL_FILL) {
        glPolygonMode(GL_FRONT, pm[0]);
        glPolygonMode(GL_BACK, pm[1]);
    }
    if (cull) glEnable(GL_CULL_FACE);
    glColorMask(cm[0], cm[1], cm[2], cm[3]);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glBindTexture(GL_TEXTURE_2D, (GLuint)otex);
    glActiveTexture((GLenum)act);
    if (!dt && !getenv("PPCX_DEPTHDP_STRICT")) {
        glDepthFunc((GLenum)odf);
        glDepthMask(odm);
        glDisable(GL_DEPTH_TEST);
    }
}

/* glDrawPixels(w, h, GL_DEPTH_COMPONENT, ty, data): data already in host order. 0: not handled (gl4es as before) */
static int depth_drawpixels(glctx_t *x, int w, int h, u32 ty, const u8 *data) {
    GLint al = 4, rl = 0, sr = 0, sp = 0, pbo = 0, otex = 0, act = 0;
    GLfloat rp[4] = {0, 0, 0, 0}, zx = 1, zy = 1;
    GLboolean rpv = 1;
    int esz = ty == GL_FLOAT || ty == GL_UNSIGNED_INT || ty == GL_INT ? 4
              : ty == GL_UNSIGNED_SHORT || ty == GL_SHORT             ? 2
                                                                      : 1,
        y, i;
    size_t rs;
    u32 *buf;
    GLuint p;
    if (!x || w <= 0 || h <= 0 || !data || (size_t)w * h > 16384u * 16384u) return 1;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    if (pbo) return 0;
    glGetFloatv(GL_ZOOM_X, &zx);
    glGetFloatv(GL_ZOOM_Y, &zy);
    if (zx <= 0 || zy <= 0) return 0;
    glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &rpv);
    if (!rpv) return 1;
    if (!(p = dp_prog(x))) return 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
    if (al <= 0) al = 4;
    rs = ((size_t)(rl > 0 ? rl : w) * esz + (size_t)al - 1) / (size_t)al * (size_t)al;
    if (!(buf = malloc((size_t)w * h * 4))) return 1;
    for (y = 0; y < h; y++) {
        const u8 *r = data + (size_t)(sr + y) * rs + (size_t)sp * esz;
        u32 *o = buf + (size_t)y * w;
        if (ty == GL_FLOAT)
            for (i = 0; i < w; i++) { /* (the common case: SimCity 4's) */
                float f;
                u32 q;
                memcpy(&f, r + 4 * i, 4);
                q = f > 0 ? f < 1 ? (u32)(f * 16777215.0f + 0.5f) : 0xffffffu : 0;
                /* bytes R G B A: high, middle, low, 255 */
                o[i] = (q >> 16) | (q & 0xff00) | (q & 0xff) << 16 | 0xff000000u;
            }
        else
            for (i = 0; i < w; i++) {
                double d;
                u32 q;
                switch (ty) {
                case GL_UNSIGNED_INT: {
                    u32 u;
                    memcpy(&u, r + 4 * i, 4);
                    d = u / 4294967295.0;
                    break;
                }
                case GL_INT: {
                    int32_t u;
                    memcpy(&u, r + 4 * i, 4);
                    d = u / 2147483647.0;
                    break;
                }
                case GL_UNSIGNED_SHORT: {
                    uint16_t u;
                    memcpy(&u, r + 2 * i, 2);
                    d = u / 65535.0;
                    break;
                }
                case GL_SHORT: {
                    int16_t u;
                    memcpy(&u, r + 2 * i, 2);
                    d = u / 32767.0;
                    break;
                }
                case GL_BYTE: d = (int8_t)r[i] / 127.0; break;
                default: d = r[i] / 255.0; break;
                }
                if (!(d > 0)) d = 0;
                if (d > 1) d = 1;
                q = (u32)(d * 16777215.0 + 0.5);
                o[i] = (q >> 16) | (q & 0xff00) | (q & 0xff) << 16 | 0xff000000u;
            }
    }
    glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &otex);
    if (!x->dptex) glGenTextures(1, &x->dptex);
    glBindTexture(GL_TEXTURE_2D, x->dptex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    if (x->dpw != w || x->dph != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        x->dpw = w;
        x->dph = h;
    } else
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    glPixelStorei(GL_UNPACK_ALIGNMENT, al);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rl);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, sr);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, sp);
    glBindTexture(GL_TEXTURE_2D, (GLuint)otex);
    glActiveTexture((GLenum)act);
    free(buf);
    dp_quad(p, x->dptex, (GLint)floorf(rp[0]), (GLint)floorf(rp[1]), (GLsizei)lrintf(w * zx), (GLsizei)lrintf(h * zy),
        0, 0, 1, 1);
    {
        static int n;
        if (n++ < 4) {
            GLint df = 0;
            GLboolean dm = 0;
            float mid = 2, mx = -1;
            int zz = 0, yy;
            if (ty == GL_FLOAT)
                for (yy = 0; yy < h; yy += 7)
                    for (i = 0; i < w; i += 7) {
                        float f;
                        memcpy(&f, data + (size_t)(sr + yy) * rs + (size_t)(sp + i) * 4, 4);
                        if (f == 0) zz++;
                        if (f < mid) mid = f;
                        if (f > mx) mx = f;
                    }
            glGetIntegerv(GL_DEPTH_FUNC, &df);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
            GLTR(
                "[gl] depth glDrawPixels %dx%d type %#x at %.0f,%.0f (program %u) draw %d read %d, test %d func %#x mask %d, min %g max %g zeros %d/%d\n",
                w, h, ty, rp[0], rp[1], p, x->drawaux, x->readaux, glIsEnabled(GL_DEPTH_TEST), df, dm, mid, mx, zz,
                ((h + 6) / 7) * ((w + 6) / 7));
        }
    }
    return 1;
}

/* glReadPixels(x, y, w, h, GL_DEPTH_COMPONENT, ty, data) on Metal (glmetal.c gm_es_read_depth). 0: not handled */
static int depth_readpixels(glctx_t *x, int sx, int sy, int w, int h, u32 ty, u8 *data) {
    int gm_es_read_depth(int, int, int, int, int, float *);
    GLint pbo = 0, al = 4;
    int esz = px_esz(ty), fb = -1, i, y;
    float *f;
    size_t rs;
    if (!x || !data || w <= 0 || h <= 0 || w > 16384 || h > 16384) return 0;
    if (ty != GL_FLOAT && ty != GL_UNSIGNED_INT && ty != GL_UNSIGNED_SHORT && ty != GL_UNSIGNED_BYTE) return 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    if (pbo) return 0;
    if (x->readaux) {
        if (!x->auxdep[x->readaux - 1]) return 0;
        fb = (int)x->auxfbo[x->readaux - 1];
    }
    if (!(f = malloc((size_t)w * h * 4))) return 0;
    glFlush(); /* (what gl4es holds back is drawn first) */
    if (!gm_es_read_depth(fb, sx, sy, w, h, f)) {
        free(f);
        return 0;
    }
    glGetIntegerv(GL_PACK_ALIGNMENT, &al);
    if (al <= 0) al = 4;
    rs = ((size_t)w * esz + (size_t)al - 1) / (size_t)al * (size_t)al;
    for (y = 0; y < h; y++)
        for (i = 0; i < w; i++) {
            double d = f[(size_t)y * w + i];
            u8 *o = data + (size_t)y * rs + (size_t)i * esz;
            if (ty == GL_FLOAT)
                memcpy(o, &f[(size_t)y * w + i], 4);
            else if (ty == GL_UNSIGNED_INT) {
                u32 u = (u32)(d * 4294967295.0 + 0.5);
                memcpy(o, &u, 4);
            } else if (ty == GL_UNSIGNED_SHORT) {
                uint16_t u = (uint16_t)(d * 65535.0 + 0.5);
                memcpy(o, &u, 2);
            } else
                *o = (u8)(d * 255.0 + 0.5);
        }
    free(f);
    return 1;
}

/* Metal: GL_APPLE_ycbcr_422 (format GL_YCBCR_422_APPLE 0x85B9) - QuickTime's movie frames as textures: Zoo Tycoon 2's
   and SimCity 4's intro films. gl4es has no such format ("unsupported pixel format 0x85B9", a black picture); the
   frame is converted to RGBA here (ITU-R BT.601, video range). The guest's bytes come as Y0 Cb Y1 Cr with
   UNSIGNED_SHORT_8_8_APPLE (Zoo Tycoon 2's films, SimCity 4's Aspyr and intro films) and Cb Y0 Cr Y1 with
   _REV_APPLE (SimCity 4's EA Games logo, which came out green and magenta when read as the other); the guest's
   GL_UNPACK_SWAP_BYTES swaps the pairs too. PPCX_YCBCR_SWAP=1 swaps them all; PPCX_NO_YCBCR=1: no conversion. */
static u8 *ycbcr_to_rgba(const u8 *src, size_t avail, int w, int h, u32 ty, int gswap) {
    int sw = (getenv("PPCX_YCBCR_SWAP") != 0) ^ (gswap != 0) ^ (ty == 0x85BB);
    GLint al = 4, rl = 0, sr = 0, sp = 0;
    size_t rs;
    int x, y;
    u8 *out;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
    if (al <= 0) al = 4;
    rs = ((size_t)(rl > 0 ? rl : w) * 2 + (size_t)al - 1) / (size_t)al * (size_t)al;
    if (!(out = malloc((size_t)w * h * 4))) return 0;
    if (getenv("PPCX_YCBCR_LOG")) {
        static unsigned long n;
        unsigned long sum = 0, nz = 0;
        size_t i;
        for (i = 0; i < avail; i += 61) {
            sum = sum * 31 + src[i];
            nz += src[i] != 0;
        }
        if (n++ % 15 == 0)
            fprintf(stderr, "[ycbcr] %lu: %dx%d %zu bytes, sum %08lx, %lu/%zu sampled bytes not zero\n", n, w, h, avail,
                sum & 0xffffffff, nz, avail / 61);
    }
    {
        static int said, lw, lh;
        static u32 lty;
        if (w != lw || h != lh || ty != lty) {
            said = 0;
            lw = w;
            lh = h;
            lty = ty;
        }
        if (said++ < 2)
            fprintf(stderr,
                "ppcx: [gl] YCbCr 4:2:2 textures (type %#x, %dx%d, row %d, swap %d) converted to RGBA; first bytes %02x %02x %02x %02x %02x %02x %02x %02x\n",
                ty, w, h, rl, gswap, src[0], src[1], src[2], src[3], src[4], src[5], src[6], src[7]);
    }
    for (y = 0; y < h; y++) {
        size_t off = (size_t)(sr + y) * rs + (size_t)sp * 2;
        const u8 *r = src + off;
        u8 *o = out + (size_t)y * w * 4;
        for (x = 0; x + 1 < w + 1; x += 2) {
            int y0, y1, cb, cr, k;
            if (off + (size_t)x * 2 + 4 > avail) {
                memset(o + x * 4, 0, (size_t)(w - x) * 4);
                break;
            }
            if (!sw) {
                y0 = r[x * 2];
                cb = r[x * 2 + 1];
                y1 = r[x * 2 + 2];
                cr = r[x * 2 + 3];
            } else {
                cb = r[x * 2];
                y0 = r[x * 2 + 1];
                cr = r[x * 2 + 2];
                y1 = r[x * 2 + 3];
            }
            for (k = 0; k < 2 && x + k < w; k++) {
                int yy = (k ? y1 : y0) - 16, d = cb - 128, e = cr - 128;
                int R = (298 * yy + 409 * e + 128) >> 8, G = (298 * yy - 100 * d - 208 * e + 128) >> 8,
                    B = (298 * yy + 516 * d + 128) >> 8;
                u8 *q = o + (x + k) * 4;
                q[0] = (u8)(R < 0 ? 0 : R > 255 ? 255 : R);
                q[1] = (u8)(G < 0 ? 0 : G > 255 ? 255 : G);
                q[2] = (u8)(B < 0 ? 0 : B > 255 ? 255 : B);
                q[3] = 255;
            }
        }
    }
    if (getenv("PPCX_YCBCR_DUMP")) {
        static int n;
        FILE *f;
        char p[512];
        if (n++ % 60 == 30 && n < 1000) {
            snprintf(p, sizeof p, "%s/ycbcr%03d_%dx%d.pam", getenv("PPCX_YCBCR_DUMP"), n, w, h);
            if ((f = fopen(p, "wb"))) {
                fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w, h);
                fwrite(out, 4, (size_t)w * h, f);
                fclose(f);
            }
        }
    }
    return out;
}

/* Metal: client storage (APPLE_client_storage). With it a Mac reads the texture from the app's memory when it
   draws, so an app may fill the memory after glTexImage2D and only draw: Build-a-lot 2 decodes its logos and
   scenes into such memory, and the window stayed black. A level-0 upload made with client storage is
   remembered (texture, guest memory, layout); when the texture is bound again in a later frame and the memory has
   changed (a checksum), it is uploaded again. 4-byte pixels (RGBA/BGRA). PPCX_GL_NOCLIENTSTORAGE=1: off. */
static double now_seconds(void);

/* A texture whose picture stays in the program's memory (GL_UNPACK_CLIENT_STORAGE_APPLE), where the program may change
   it without a call: it is looked at again before drawing. sum: of its pixels, frame and at: when last checked */
typedef struct {
    u32 tex, t; /* its name and target */
    ga_t mem;
    int w, h, row, swap;
    u32 f, ty, sum, frame;
    double at;
} cstex_t;

/* (Build-a-lot 3 keeps over 512 of them: the table was full, the textures noted after went unchecked, and its
   screens' transitions showed a new frame now and then - stills of up to 0.7 s where Apple's renderer animates.
   Now up to NCS, found through a hash of (texture, target).) */
#define NCS 16384
#define NCSH 32768 /* hash slots: 0 empty, -1 deleted, else index + 1 */
static cstex_t g_surface_textures[NCS];
static int g_nsurface_textures;
static u32 g_frame = 1;
static int g_surface_hash[NCSH], g_cstomb;
static pthread_mutex_t g_surface_lock = PTHREAD_MUTEX_INITIALIZER;

static u32 cs_hash(u32 tex, u32 t) {
    return (tex * 2654435761u ^ t * 40503u) & (NCSH - 1);
}

/* the entry's index, or g_nsurface_textures; *slot its hash slot */
static int cs_find(u32 tex, u32 t, int *slot) {
    u32 h = cs_hash(tex, t), k;
    int del = -1;
    for (k = 0; k < NCSH; k++, h = (h + 1) & (NCSH - 1)) {
        int v = g_surface_hash[h];
        if (!v) {
            if (slot) *slot = del >= 0 ? del : (int)h;
            return g_nsurface_textures;
        }
        if (v < 0) {
            if (del < 0) del = (int)h;
            continue;
        }
        if (g_surface_textures[v - 1].tex == tex && g_surface_textures[v - 1].t == t) {
            if (slot) *slot = (int)h;
            return v - 1;
        }
    }
    if (slot) *slot = del;
    return g_nsurface_textures;
}

static void cs_remove(int i) { /* entry i out (the last one moves into its place) */
    int sl, last = g_nsurface_textures - 1;
    if (cs_find(g_surface_textures[i].tex, g_surface_textures[i].t, &sl) == i && sl >= 0) g_surface_hash[sl] = -1;
    if (i != last) {
        g_surface_textures[i] = g_surface_textures[last];
        if (cs_find(g_surface_textures[i].tex, g_surface_textures[i].t, &sl) == last && sl >= 0)
            g_surface_hash[sl] = i + 1;
    }
    g_nsurface_textures--;
    if (++g_cstomb > NCSH / 4 || !g_nsurface_textures) { /* too many tombstones: the index made again */
        int k;
        memset(g_surface_hash, 0, sizeof g_surface_hash);
        g_cstomb = 0;
        for (k = 0; k < g_nsurface_textures; k++) {
            u32 h = cs_hash(g_surface_textures[k].tex, g_surface_textures[k].t);
            while (g_surface_hash[h]) h = (h + 1) & (NCSH - 1);
            g_surface_hash[h] = k + 1;
        }
    }
}

static u32 cs_sum(const cstex_t *e) {
    u64 a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
    int y;
    size_t rb = (size_t)(e->row ? e->row : e->w) * 4, i, n = (size_t)e->w * 4;
    const u8 *base = (const u8 *)GPTR(e->mem);
    for (y = 0; y < e->h; y++) {
        const u8 *r = base + (size_t)y * rb;
        u64 w0, w1;
        for (i = 0; i + 16 <= n; i += 16) {
            memcpy(&w0, r + i, 8);
            memcpy(&w1, r + i + 8, 8);
            a = (a ^ w0) * 0x100000001B3ull;
            b = (b ^ w1) * 0x100000001B3ull;
        }
        /* (a width that is no multiple of 4) */
        for (; i < n; i += 4) {
            u32 w;
            memcpy(&w, r + i, 4);
            a = (a ^ w) * 0x100000001B3ull;
        }
        a ^= (u64)y;
    }
    a ^= b * 31;
    return (u32)(a ^ (a >> 32));
}

static int surface_texture_format_ok(u32 f, u32 ty) {
    return (f == GL_RGBA || f == GL_BGRA) &&
           (ty == GL_UNSIGNED_BYTE || ty == GL_UNSIGNED_INT_8_8_8_8_REV || ty == GL_UNSIGNED_INT_8_8_8_8);
}

static u32 cs_bound(u32 t) {
    GLint tex = 0;
    glGetIntegerv(t == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_RECTANGLE_EXT, &tex);
    return (u32)tex;
}

static void cs_note(u32 t, int w, int h, u32 f, u32 ty, ga_t mem) { /* after a level-0 glTexImage2D */
    u32 tex;
    int i;
    GLint row = 0;
    if (ENV_ONCE("PPCX_GL_NOCLIENTSTORAGE") || (t != GL_TEXTURE_2D && t != GL_TEXTURE_RECTANGLE_EXT) ||
        !(tex = cs_bound(t)))
        return;
    pthread_mutex_lock(&g_surface_lock);
    int slot = -1;
    i = cs_find(tex, t, &slot);
    if (!t_cur || !t_cur->gcs || !mem || w <= 0 || h <= 0 || !surface_texture_format_ok(f, ty)) {
        if (i < g_nsurface_textures) cs_remove(i);
        pthread_mutex_unlock(&g_surface_lock);
        return;
    }
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    if (!mem_mapped(mem, (u32)((row ? row : w) * 4 * h))) {
        pthread_mutex_unlock(&g_surface_lock);
        return;
    }
    if (i == g_nsurface_textures) {
        if (g_nsurface_textures == NCS || slot < 0) {
            static int said;
            if (!said++)
                fprintf(stderr, "ppcx: [gl] more than %d client-storage textures: the rest are not checked\n", NCS);
            pthread_mutex_unlock(&g_surface_lock);
            return;
        }
        g_nsurface_textures++;
        g_surface_hash[slot] = i + 1;
    }
    g_surface_textures[i].tex = tex;
    g_surface_textures[i].t = t;
    g_surface_textures[i].mem = mem;
    g_surface_textures[i].w = w;
    g_surface_textures[i].h = h;
    g_surface_textures[i].row = row;
    g_surface_textures[i].f = f;
    g_surface_textures[i].ty = ty;
    g_surface_textures[i].swap = !t_cur->gswap_unpack && ty != GL_UNSIGNED_BYTE;
    g_surface_textures[i].frame = g_frame;
    g_surface_textures[i].sum = cs_sum(&g_surface_textures[i]);
    if (ENV_ONCE("PPCX_CSLOG"))
        fprintf(stderr, "[cs] texture %u target %#x %dx%d at %08llx noted\n", tex, t, w, h, (u64)mem);
    pthread_mutex_unlock(&g_surface_lock);
}

static void cs_check(u32 t, u32 tex) { /* at a bind: uploaded again if its memory changed */
    int i;
    cstex_t e;
    if (!g_nsurface_textures || !tex) return;
    pthread_mutex_lock(&g_surface_lock);
    i = cs_find(tex, t, 0);
    /* checked once a frame, and again after 50 ms in the same frame: a slideshow presents a frame or two per slide,
       and Keynote's slide was drawn into the memory after the frame's first bind (its slideshow stayed black) */
    {
        struct timespec ts;
        double now;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now = ts.tv_sec + ts.tv_nsec / 1e9;
        {
            static int every = -1;
            if (every < 0) every = getenv("PPCX_CS_EVERYBIND") != 0;
            if (ENV_ONCE("PPCX_CSLOG") &&
                (i == g_nsurface_textures ||
                    (!every && g_surface_textures[i].frame == g_frame && now - g_surface_textures[i].at < 0.05)))
                fprintf(stderr, "[cs] %.3f skip %u frame %u %s\n", now, tex, g_frame,
                    i == g_nsurface_textures ? "untracked" : "recent");
            if (i == g_nsurface_textures ||
                (!every && g_surface_textures[i].frame == g_frame && now - g_surface_textures[i].at < 0.05)) {
                pthread_mutex_unlock(&g_surface_lock);
                return;
            }
        }
        g_surface_textures[i].at = now;
    }
    g_surface_textures[i].frame = g_frame;
    /* (freed since: Halo's) */
    if (!mem_mapped(g_surface_textures[i].mem,
            (u32)((g_surface_textures[i].row ? g_surface_textures[i].row : g_surface_textures[i].w) * 4 *
                  g_surface_textures[i].h))) {
        cs_remove(i);
        pthread_mutex_unlock(&g_surface_lock);
        return;
    }
    {
        u32 sum = cs_sum(&g_surface_textures[i]);
        if (ENV_ONCE("PPCX_CSLOG"))
            fprintf(stderr, "[cs] %.3f check %u frame %u %s\n", now_seconds(), tex, g_frame,
                sum == g_surface_textures[i].sum ? "same" : "changed");
        if (sum == g_surface_textures[i].sum) {
            pthread_mutex_unlock(&g_surface_lock);
            return;
        }
        g_surface_textures[i].sum = sum;
    }
    e = g_surface_textures[i];
    pthread_mutex_unlock(&g_surface_lock);
    {
        size_t rb = (size_t)(e.row ? e.row : e.w) * 4, n = (size_t)e.w * 4;
        int y;
        u8 *buf = malloc(n * (size_t)e.h);
        GLint al = 4, rl = 0, sr = 0, sp = 0;
        if (!buf) return;
        for (y = 0; y < e.h; y++) {
            memcpy(buf + (size_t)y * n, (const u8 *)GPTR(e.mem) + (size_t)y * rb, n);
            if (e.swap) swap_elements(buf + (size_t)y * n, buf + (size_t)y * n, e.w, 4);
        }
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glTexSubImage2D(e.t, 0, 0, 0, e.w, e.h, e.f, e.ty, buf);
        if (ENV_ONCE("PPCX_CSLOG")) fprintf(stderr, "[cs] texture %u uploaded again (%dx%d)\n", e.tex, e.w, e.h);
        glPixelStorei(GL_UNPACK_ALIGNMENT, al);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rl);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, sr);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, sp);
        free(buf);
    }
}

static void fs_present(glctx_t *x);
static const char *g_fswhy;
static int g_rprog_n; /* programs with rectangle samplers noted (rect_prog) */
static int g_npblink;
static void pb_refresh(glctx_t *x, u32 target, u32 tex);
static void pb_refresh_bound(glctx_t *x);
static int acc_on(void);
static void acc_op(glctx_t *x, u32 op, float v);

/* Calls GL function idx by its prototype: arguments from the guest's registers and stack, arrays swapped before and
   after. */
static void gl_generic(cpu_t *c, u32 idx) {
    const oah_glx_ent *e = &g_glx_tab[idx];
    pbo_arg(c, e);
    if (t_cur) t_cur->sdirty = 1;
    if (t_cur && t_cur->fswin) {
        static int lg = -1;
        if (lg < 0) lg = getenv("PPCX_FSLOG") ? 1 : 0;
        if (lg && (!strcmp(e->name, "glClear") || !strncmp(e->name, "glDraw", 6) || !strcmp(e->name, "glBegin") ||
                      !strcmp(e->name, "glEnd")))
            fprintf(stderr, "[gl] fs %s(%llx) dirty %d\n", e->name, (u64)c->gpr[3], t_cur->fsdirty);
        /* only drawing makes the context worth presenting: Keynote's slideshow clears twice before it draws each
           frame, and with every call counting, the second clear presented the first one's black - a black frame
           in three during a transition, and three full-screen read-backs a frame (8 frames a second). A clear or
           a state change does not count. PPCX_FS_ALLDIRTY=1: every call, as before. */
        static signed char drawn[1024];
        static int all = -1;
        if (all < 0) all = getenv("PPCX_FS_ALLDIRTY") ? 1 : 0;
        if (idx < 1024 && !drawn[idx]) {
            const char *n = e->name;
            drawn[idx] = (!strncmp(n, "glDraw", 6) || !strcmp(n, "glBegin") || !strcmp(n, "glEnd") ||
                             !strncmp(n, "glCallList", 10) || !strcmp(n, "glBitmap") || !strcmp(n, "glCopyPixels") ||
                             !strncmp(n, "glRect", 6) || !strncmp(n, "glEvalMesh", 10) || !strcmp(n, "glAccum") ||
                             !strncmp(n, "glMultiDraw", 11))
                             ? 1
                             : -1;
        }
        if (t_cur->fsdirty && !strcmp(e->name, "glClear")) {
            g_fswhy = "clear";
            fs_present(t_cur);
        }
        if (all || idx >= 1024 || drawn[idx] > 0) t_cur->fsdirty = 1;
    }
    gent_t *g;

    union {
        int32_t i;
        int64_t l;
        float f;
        double d;
        void *p;
    } v[20];

    void *av[20];
    ga_t val[20];
    int gr = 0, fr = 1, ai;

    struct {
        ga_t g;
        void *tmp;
        int cnt, esz, out;
    } fx[8];

    int nfx = 0, k;
    u8 stk[8][128];
    ffi_arg ret = 0;
    if (METAL && (R(3) == 0xC30 || R(3) == 0xC31) && R(4) && mem_mapped(R(4), 8) && !strncmp(e->name, "glGet", 5) &&
        !ENV_ONCE("PPCX_NO_RGBAMODE")) {
        /* GL_INDEX_MODE / GL_RGBA_MODE: GLES has neither (gl4es answers nothing); a 10.6 context is RGBA. Coin (iWork's
           3D charts) asks GL_RGBA_MODE of each new context and gave up on it ("Error when setting up the GL context")
         */
        int on = R(3) == 0xC31;
        if (!strcmp(e->name, "glGetBooleanv")) {
            st8(R(4), (u8)on);
            return;
        }
        if (!strcmp(e->name, "glGetIntegerv")) {
            st32(R(4), (u32)on);
            return;
        }
        if (!strcmp(e->name, "glGetFloatv")) {
            float f = (float)on;
            u32 b;
            memcpy(&b, &f, 4);
            st32(R(4), b);
            return;
        }
        if (!strcmp(e->name, "glGetDoublev")) {
            double d = on;
            u64 b;
            memcpy(&b, &d, 8);
            st32(R(4), (u32)(b >> 32));
            st32(R(4) + 4, (u32)b);
            return;
        }
    }
    if (METAL && t_cur && acc_on() && (!strcmp(e->name, "glAccum") || !strcmp(e->name, "glClearAccum"))) {
        /* (the float arguments, as doubles in f1-f4) */
        double f[5];
        int k;
        for (k = 1; k <= 4; k++) memcpy(&f[k], &c->fpr[k], 8);
        if (e->name[7] == 'A')
            acc_op(t_cur, R(3), (float)f[1]);
        else {
            t_cur->aclr[0] = (float)f[1];
            t_cur->aclr[1] = (float)f[2];
            t_cur->aclr[2] = (float)f[3];
            t_cur->aclr[3] = (float)f[4];
        }
        return;
    }
    if (METAL && t_cur && acc_on() && !strcmp(e->name, "glClear") && (R(3) & 0x200)) { /* GL_ACCUM_BUFFER_BIT */
        acc_op(t_cur, 0x200, 0);
        if (!(R(3) &= ~0x200u)) return;
    }
    if (METAL && !ENV_ONCE("PPCX_GL_ENUMERR")) {
        /* state 10.6's GL knows and GLES does not: gl4es raised GL_INVALID_ENUM, and Coin (iWork's 3D charts), finding
           the error at its glue setup ("Error when setting up the GL context"), set up each chart context without its
           extensions. Polygon stipple and the multisample filter hint are not drawn here: taken quietly; the client
           storage and light model colour control queries are answered */
        u32 cap = R(3);
        /* GL_POLYGON_STIPPLE */
        if ((!strcmp(e->name, "glEnable") || !strcmp(e->name, "glDisable")) && cap == 0xB42) return;
        if (!strcmp(e->name, "glIsEnabled") && cap == 0xB42) {
            R(3) = 0;
            return;
        }
        /* gl4es accepts glEnable/glDisable(GL_TEXTURE_RECTANGLE_ARB) but raises GL_INVALID_ENUM on glIsEnabled(0x84F5);
           Quartz Composer (iDVD) queries it to save/restore state and aborts the patch on 0x0500. Track it per-unit. */
        if (t_cur) {
            if (!strcmp(e->name, "glActiveTexture") || !strcmp(e->name, "glActiveTextureARB")) {
                int u = (int)cap - GL_TEXTURE0;
                if (u >= 0 && u < 32) t_cur->active_tu = u;
            } else if (cap == 0x84F5 && !strcmp(e->name, "glEnable"))
                t_cur->rect_en |= 1u << t_cur->active_tu;
            else if (cap == 0x84F5 && !strcmp(e->name, "glDisable"))
                t_cur->rect_en &= ~(1u << t_cur->active_tu);
            else if (cap == 0x84F5 && !strcmp(e->name, "glIsEnabled")) {
                R(3) = (t_cur->rect_en >> t_cur->active_tu) & 1u;
                return;
            } else if (cap == 0x84F5 && !strcmp(e->name, "glGetBooleanv") && R(4) && mem_mapped(R(4), 1)) {
                st8(R(4), (u8)((t_cur->rect_en >> t_cur->active_tu) & 1u));
                return;
            } else if (!strcmp(e->name, "glPushAttrib") && t_cur->rect_sp < 32) {
                t_cur->rect_stk[t_cur->rect_sp] = t_cur->rect_en;
                t_cur->rect_mask[t_cur->rect_sp] = cap;
                t_cur->rect_sp++;
            } else if (!strcmp(e->name, "glPopAttrib") && t_cur->rect_sp > 0) {
                t_cur->rect_sp--;
                if (t_cur->rect_mask[t_cur->rect_sp] & (GL_ENABLE_BIT | GL_TEXTURE_BIT))
                    t_cur->rect_en = t_cur->rect_stk[t_cur->rect_sp];
            } else if (!strcmp(e->name, "glPushClientAttrib") && t_cur->ca_sp < 32) {
                t_cur->prb_stk[t_cur->ca_sp] = t_cur->pack_rb;
                t_cur->urb_stk[t_cur->ca_sp] = t_cur->unpack_rb;
                t_cur->ca_mask[t_cur->ca_sp] = cap;
                t_cur->ca_sp++;
            } else if (!strcmp(e->name, "glPopClientAttrib") && t_cur->ca_sp > 0) {
                t_cur->ca_sp--;
                if (t_cur->ca_mask[t_cur->ca_sp] & GL_CLIENT_PIXEL_STORE_BIT) {
                    t_cur->pack_rb = t_cur->prb_stk[t_cur->ca_sp];
                    t_cur->unpack_rb = t_cur->urb_stk[t_cur->ca_sp];
                }
            }
        }
        /* GL_MULTISAMPLE_FILTER_HINT_NV */
        if (!strcmp(e->name, "glHint") && cap == 0x8534) return;
        if ((cap == 0x85B2 || cap == 0x81F8 || cap == 0x8A15 || cap == 0x8A16 ||
                ((cap == 0x8CA6 || cap == 0x8CAA) && !ENV_ONCE("PPCX_NO_SHAREDFBO"))) &&
            R(4) && mem_mapped(R(4), 8) && !strncmp(e->name, "glGet", 5)) {
            u32 v = cap == 0x81F8   ? (t_cur ? (t_cur->lmcc ? t_cur->lmcc : 0x81F9) : 0x81F9)
                    : cap == 0x8A15 ? (u32)(t_cur ? t_cur->pack_rb : 0)
                    : cap == 0x8A16 ? (u32)(t_cur ? t_cur->unpack_rb : 0)
                    : cap == 0x8CA6 ? (t_cur ? t_cur->cur_draw_fb : 0)
                    /* GL_SINGLE_COLOR / APPLE_row_bytes / shared FBO */
                    : cap == 0x8CAA ? (t_cur ? t_cur->cur_read_fb : 0)
                                    : 0;
            if (!strcmp(e->name, "glGetIntegerv")) {
                st32(R(4), v);
                return;
            }
            if (!strcmp(e->name, "glGetBooleanv")) {
                st8(R(4), (u8)(v != 0));
                return;
            }
            if (!strcmp(e->name, "glGetFloatv")) {
                float f = (float)v;
                u32 b;
                memcpy(&b, &f, 4);
                st32(R(4), b);
                return;
            }
        }
        if (t_cur && cap == 0x81F8 && (!strcmp(e->name, "glLightModeli") || !strcmp(e->name, "glLightModelf")))
            t_cur->lmcc = !strcmp(e->name, "glLightModeli") ? R(4) : 0;
    }
    /* (the uniforms' places are asked again: rect_prog) */
    if (g_rprog_n && !strncmp(e->name, "glLinkProgram", 13)) g_rprog_n = 0;
    if (t_cur && t_cur->pb) t_cur->pbseq++;
    /* (a texture still bound: the draw takes the pbuffer as it is now) */
    if (g_npblink && t_cur && (!strcmp(e->name, "glBegin") || !strncmp(e->name, "glDraw", 6))) pb_refresh_bound(t_cur);
    if (!g_gl_entries || !g_gl_entries[idx].ok) { /* (one thread at a time) */
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&mu);
        if (!g_gl_entries) g_gl_entries = calloc(NGLT, sizeof *g_gl_entries);
        if (g_gl_entries && !g_gl_entries[idx].ok) gent_init(idx);
        pthread_mutex_unlock(&mu);
        if (!g_gl_entries) {
            R(3) = 0;
            return;
        }
    }
    g = &g_gl_entries[idx];
    if (g->ok < 0) {
        R(3) = 0;
        return;
    }
    for (ai = 0; ai < g->n; ai++) {
        char kd = g->kind[ai];
        val[ai] = 0;
        if (kd == 'f' || kd == 'd') {
            double dv = 0;
            if (fr <= 13) memcpy(&dv, &c->fpr[fr], 8);
            if (fr > 13) {
                u32 w0 = (u32)guest_arg(c, gr), w1 = kd == 'd' && WSZ == 4 ? (u32)guest_arg(c, gr + 1) : 0;
                u64 bits = WSZ == 8 ? (u64)guest_arg(c, gr) : (u64)w0 << 32 | w1;
                if (kd == 'd')
                    memcpy(&dv, &bits, 8);
                else {
                    float fv;
                    memcpy(&fv, &w0, 4);
                    dv = fv;
                }
            }
            fr++;
            if (kd == 'f') {
                v[ai].f = (float)dv;
                gr += 1;
            } else {
                v[ai].d = dv;
                gr += 8 / WSZ;
            }
        } else if (kd == 'i') {
            reg_t wr = guest_arg(c, gr++);
            ga_t w = ga_of(wr);
            val[ai] = w;
            if (g->wide[ai])
                v[ai].l = WSZ == 8 ? (int64_t)wr : (int64_t)(int32_t)w;
            else
                v[ai].i = (int32_t)w;
        } else {
            reg_t wr = guest_arg(c, gr++);
            ga_t w = IS_OFFSET(wr) ? 0 : ga_of(wr);
            int esz = g->esz[ai], cnt;
            val[ai] = w;
            v[ai].p = host_ptr(wr);
            if (w && esz > 1 && nfx < 8 && mem_mapped(w, 1)) {
                cnt = g->cnt[ai] > 0 ? g->cnt[ai] - 1 : arg_count(e->name, e->argn, ai, val, 1);
                if (cnt > 0 && cnt < (1 << 22)) {
                    void *t = (size_t)cnt * esz <= sizeof stk[0] ? (void *)stk[nfx] : malloc((size_t)cnt * esz);
                    if (t) {
                        if (mem_mapped(w, (u32)(cnt * esz)))
                            swap_elements(t, GPTR(w), cnt, esz);
                        else
                            memset(t, 0, (size_t)cnt * esz);
                        fx[nfx].g = w;
                        fx[nfx].tmp = t;
                        fx[nfx].cnt = cnt;
                        fx[nfx].esz = esz;
                        fx[nfx].out = g->out[ai];
                        nfx++;
                        v[ai].p = t;
                    }
                }
            }
        }
        av[ai] = &v[ai];
    }
    void *pxcopy = 0;
    int pxpack = 0, ycbcr = 0;
    GLint ycsave[4] = {4, 0, 0, 0};
    if (g->tyarg >= 0 && g->ipx >= 0 && g->iw >= 0 && g->ih >= 0 && g->ifm >= 0 && METAL && t_cur && val[g->ipx] &&
        mem_mapped(val[g->ipx], 1)) {
        int w = (int)val[g->iw], h = (int)val[g->ih], dd = g->idp >= 0 ? (int)val[g->idp] : 1;
        u32 fm = val[g->ifm], ty = val[g->tyarg];
        if (g->typack)
            pxpack = !t_cur->gswap_pack && px_esz(ty) > 1;
        else if (fm == 0x85B9 && w > 0 && h > 0 && !getenv("PPCX_NO_YCBCR")) {
            size_t n = px_span(w, h, dd, fm, ty), m = n;
            m = mapped_prefix(val[g->ipx], n);
            if (m && (pxcopy = ycbcr_to_rgba((const u8 *)GPTR(val[g->ipx]), m, w, h, ty, t_cur->gswap_unpack))) {
                v[g->ipx].p = pxcopy;
                v[g->ifm].i = GL_RGBA;
                v[g->tyarg].i = GL_UNSIGNED_BYTE;
                if (!strcmp(e->name, "glTexImage2D") &&
                    (val[2] == 0x85B9 || val[2] == 2 || val[2] == 3 || val[2] == GL_RGB || val[2] == GL_RGB8))
                    v[2].i = GL_RGBA;
                glGetIntegerv(GL_UNPACK_ALIGNMENT, &ycsave[0]);
                glGetIntegerv(GL_UNPACK_ROW_LENGTH, &ycsave[1]);
                glGetIntegerv(GL_UNPACK_SKIP_ROWS, &ycsave[2]);
                glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &ycsave[3]);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                ycbcr = 1;
            }
        } else if (fm == 0x85B9 && !strcmp(e->name, "glTexImage2D") &&
                   !getenv("PPCX_NO_YCBCR")) { /* (storage only, filled later) */
            v[g->ifm].i = GL_RGBA;
            v[g->tyarg].i = GL_UNSIGNED_BYTE;
            v[2].i = GL_RGBA;
        } else if (t_cur->unpack_rb > 0 && w > 0 && h > 0 && dd == 1) {
            int esz = px_esz(ty), bpp = px_packed(ty) ? esz : px_comps(fm) * esz;
            GLint sr = 0, sp = 0;
            size_t rs = (size_t)t_cur->unpack_rb, rbytes = (size_t)w * (size_t)bpp;
            glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr);
            glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
            if (bpp > 0 && (pxcopy = calloc((size_t)h, rbytes))) {
                int y;
                u8 *dst = (u8 *)pxcopy;
                for (y = 0; y < h; y++) {
                    ga_t src = val[g->ipx] + ga_of(((size_t)(sr + y) * rs + (size_t)sp * (size_t)bpp));
                    size_t avm = mapped_prefix(src, rbytes);
                    if (avm) memcpy(dst + (size_t)y * rbytes, GPTR(src), avm);
                    if (!t_cur->gswap_unpack && esz > 1)
                        swap_elements(dst + (size_t)y * rbytes, dst + (size_t)y * rbytes, w * bpp / esz, esz);
                }
                v[g->ipx].p = pxcopy;
                glGetIntegerv(GL_UNPACK_ALIGNMENT, &ycsave[0]);
                glGetIntegerv(GL_UNPACK_ROW_LENGTH, &ycsave[1]);
                glGetIntegerv(GL_UNPACK_SKIP_ROWS, &ycsave[2]);
                glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &ycsave[3]);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                ycbcr = 1;
            }
        } else if (!t_cur->gswap_unpack && px_esz(ty) > 1 && w > 0 && h > 0) {
            size_t n = px_span(w, h, dd, fm, ty), m = n;
            m = mapped_prefix(val[g->ipx], n); /* (only what is mapped) */
            if (m && (pxcopy = calloc(1, n))) {
                memcpy(pxcopy, GPTR(val[g->ipx]), m);
                px_swap(0, w, h, dd, fm, ty, pxcopy);
                v[g->ipx].p = pxcopy;
            }
        }
    }
    if (METAL && !ycbcr && !strncmp(e->name, "glCompressedTex", 15)) {
        /* gl4es decompresses DXT into a tight buffer and calls glTexImage2D without resetting UNPACK_ROW_LENGTH/SKIP */
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &ycsave[0]);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &ycsave[1]);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &ycsave[2]);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &ycsave[3]);
        if (ycsave[1] || ycsave[2] || ycsave[3]) {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            ycbcr = 1;
        }
    }
    char *arbx = 0;
    if (METAL && !strcmp(e->name, "glProgramStringARB") && val[1] == 0x8875 && val[3] && mem_mapped(val[3], val[2]) &&
        !getenv("PPCX_NO_ARBFIX")) {
        /* gl4es refuses ALIAS, inline state bindings and GLSL keywords as names (Halo's programs: it quit) */
        char *arb_fix(const char *, unsigned);
        arbx = arb_fix((const char *)GPTR(val[3]), val[2]);
        if (arbx) {
            v[2].i = (int32_t)strlen(arbx);
            v[3].p = arbx;
            val[2] = ga_of(strlen(arbx));
        }
    }
    GLint dpvp[4] = {0, 0, 0, 0};
    int dpwide = 0;
    u8 *rptight = 0;
    GLint rprl = 0, rpsr = 0, rpsp = 0, rpal = 4;
    if (METAL && !strcmp(e->name, "glReadPixels") && val[6] && (int)val[2] > 0 && (int)val[3] > 0 &&
        !getenv("PPCX_NO_PACKROWS")) {
        /* gl4es reads tightly whatever GL_PACK_ROW_LENGTH / SKIP say: iWork's 3D chart image (936 wide, rows of 944)
           came out sheared on the canvas. Such a read goes into a tight buffer and is laid out here. */
        GLint pbo = 0;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &rprl);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &rpsr);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &rpsp);
        glGetIntegerv(GL_PACK_ALIGNMENT, &rpal);
        if (!pbo && ((t_cur && t_cur->pack_rb > 0) || (rprl > 0 && rprl != (GLint)val[2]) || rpsr > 0 || rpsp > 0)) {
            int bpp = px_packed(val[5]) ? px_esz(val[5]) : px_comps(val[4]) * px_esz(val[5]);
            if (bpp > 0 && (rptight = malloc((size_t)val[2] * val[3] * (size_t)bpp))) {
                glPixelStorei(GL_PACK_ROW_LENGTH, 0);
                glPixelStorei(GL_PACK_SKIP_ROWS, 0);
                glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                v[6].p = rptight;
            }
        }
    }
    if (METAL && !strcmp(e->name, "glDrawPixels") && !getenv("PPCX_NO_DPVIEWPORT")) {
        /* gl4es draws the pixels as a textured quad in the current viewport, so they were clipped to it - GL's
           glDrawPixels is not. iWork's high-quality 3D chart (936x419) was drawn into the chart window's context
           while its viewport was still the slide thumbnail's: nothing of it arrived, and the canvas showed the
           chart's area empty. The viewport is opened to cover the image for the call (as rhost's r2metal). */
        GLfloat rp[4] = {0, 0, 0, 0}, zx = 1, zy = 1;
        int w = (int)val[0], h = (int)val[1];
        glGetIntegerv(GL_VIEWPORT, dpvp);
        glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
        glGetFloatv(GL_ZOOM_X, &zx);
        glGetFloatv(GL_ZOOM_Y, &zy);
        {
            float x0 = rp[0], y0 = rp[1], x1 = rp[0] + w * zx, y1 = rp[1] + h * zy;
            if (w > 0 && h > 0 && (x0 < dpvp[0] || y0 < dpvp[1] || x1 > dpvp[0] + dpvp[2] || y1 > dpvp[1] + dpvp[3])) {
                int W = (int)ceilf(fmaxf(x1, (float)(dpvp[0] + dpvp[2]))),
                    H = (int)ceilf(fmaxf(y1, (float)(dpvp[1] + dpvp[3])));
                if (x0 >= 0 && y0 >= 0 && W > 0 && H > 0 && W <= 16384 && H <= 16384) {
                    glViewport(0, 0, W, H);
                    dpwide = 1;
                }
                GLTR("[gl] glDrawPixels %dx%d at %.0f,%.0f: viewport %d,%d %dx%d opened to %dx%d\n", w, h, rp[0], rp[1],
                    dpvp[0], dpvp[1], dpvp[2], dpvp[3], W, H);
            }
        }
    }
    if (g_gltrace > 0 && !strcmp(e->name, "glDrawPixels")) px_count(val[2] == GL_DEPTH_COMPONENT ? 2 : 3);
    if (g_gltrace > 0 && !strcmp(e->name, "glDrawPixels") && val[2] == GL_DEPTH_COMPONENT && val[3] == GL_FLOAT &&
        val[4] && mem_mapped(val[4], val[0] * val[1] * 4)) {
        static int n;
        u32 q, z = 0;
        float mn = 9, mx = -9, sc = -1, bi = -1, dr[2] = {-1, -1};
        if (n++ < 6) {
            for (q = 0; q < val[0] * val[1]; q += 37) {
                u32 b = ld32(val[4] + 4 * q);
                float f;
                memcpy(&f, &b, 4);
                if (!b) z++;
                if (f < mn) mn = f;
                if (f > mx) mx = f;
            }
            glGetFloatv(GL_DEPTH_SCALE, &sc);
            glGetFloatv(GL_DEPTH_BIAS, &bi);
            glGetFloatv(GL_DEPTH_RANGE, dr);
            fprintf(stderr,
                "[gl] depth glDrawPixels from %08llx (guest values): min %g max %g, %u zero of %llu; scale %g bias %g range %g-%g\n",
                (u64)val[4], mn, mx, z, (u64)(val[0] * val[1] / 37), sc, bi, dr[0], dr[1]);
        }
    }
    if (METAL && t_cur && !strcmp(e->name, "glDrawPixels") && val[2] == GL_DEPTH_COMPONENT && depdp_on() &&
        depth_drawpixels(t_cur, (int)val[0], (int)val[1], val[3], (const u8 *)v[4].p)) {
        if (dpwide) glViewport(dpvp[0], dpvp[1], dpvp[2], dpvp[3]);
        dpwide = 0;
    } else if (METAL && t_cur && !strcmp(e->name, "glReadPixels") && val[4] == GL_DEPTH_COMPONENT && depdp_on() &&
               depth_readpixels(t_cur, (int)val[0], (int)val[1], (int)val[2], (int)val[3], val[5], v[6].p))
        ;
    else
        ffi_call(&g->cif, FFI_FN(g->fn), &ret, av);
    if (dpwide) glViewport(dpvp[0], dpvp[1], dpvp[2], dpvp[3]);
    if (rptight) {
        int w = (int)val[2], h = (int)val[3], y,
            bpp = px_packed(val[5]) ? px_esz(val[5]) : px_comps(val[4]) * px_esz(val[5]);
        size_t al = rpal > 0 ? (size_t)rpal : 4, rs = (t_cur && t_cur->pack_rb > 0)
                                                          ? (size_t)t_cur->pack_rb
                                                          : ((size_t)(rprl > 0 ? rprl : w) * bpp + al - 1) / al * al;
        ga_t base = val[6] + ga_of((rpsr * rs)) + (u32)(rpsp * bpp);
        for (y = 0; y < h; y++)
            if (mem_mapped(base + ga_of((y * rs)), (u32)(w * bpp)))
                memcpy(GPTR(base + (u32)(y * rs)), rptight + (size_t)y * w * bpp, (size_t)w * bpp);
        glPixelStorei(GL_PACK_ROW_LENGTH, rprl);
        glPixelStorei(GL_PACK_SKIP_ROWS, rpsr);
        glPixelStorei(GL_PACK_SKIP_PIXELS, rpsp);
        glPixelStorei(GL_PACK_ALIGNMENT, rpal);
        free(rptight);
    }
    if (g_npblink && t_cur && !strcmp(e->name, "glBindTexture")) pb_refresh(t_cur, val[0], val[1]);
    if (t_cur && val[1] && !strcmp(e->name, "glBindTexture")) {
        int sw = 0, sh = 0;
        void *hpx = NULL;
        if (iosurf_gl_check_reader(t_cur, val[1], val[0], &sw, &sh, &hpx, NULL, NULL, NULL) && hpx && sw > 0 &&
            sh > 0) {
            GLint old_al = 4, old_rl = 0;
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &old_al);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &old_rl);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            iosurf_gl_lock_px();
            glTexSubImage2D(val[0], 0, 0, 0, sw, sh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, hpx);
            iosurf_gl_unlock_px();
            glPixelStorei(GL_UNPACK_ALIGNMENT, old_al);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, old_rl);
        }
    }
    /* (diagnostic: which call raises an error; it is consumed) */
    {
        static int el = -1;
        if (el < 0) el = getenv("PPCX_GLERRLOG") ? 1 : 0;
        if (el && strcmp(e->name, "glGetError")) {
            GLenum er = glGetError();
            if (er)
                fprintf(stderr, "[glerr] %s(%llx, %llx, %llx, %llx, %llx) -> %#x [ctx %08x]\n", e->name, (u64)val[0],
                    (u64)val[1], (u64)val[2], (u64)val[3], (u64)val[4], er, t_cur ? t_cur->g : 0);
        }
    }
    if (pxcopy) free(pxcopy);
    if (METAL && !strcmp(e->name, "glTexImage2D") && val[0] == 0x84F5) {
        GLint mf = 0, ws = 0, wt = 0;
        glGetTexParameteriv(0x84F5, GL_TEXTURE_MIN_FILTER, &mf);
        if (mf >= 0x2700 && mf <= 0x2703) glTexParameteri(0x84F5, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glGetTexParameteriv(0x84F5, GL_TEXTURE_WRAP_S, &ws);
        if (ws == GL_REPEAT) glTexParameteri(0x84F5, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glGetTexParameteriv(0x84F5, GL_TEXTURE_WRAP_T, &wt);
        if (wt == GL_REPEAT) glTexParameteri(0x84F5, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (g_gltrace > 0 && val[1] && !strcmp(e->name, "glBindTexture")) { /* (diagnostic: a surface texture bound) */
        static int n;
        int q;
        for (q = 0; q < NCTX; q++)
            if (g_contexts[q].g && g_contexts[q].stex == val[1] && n < 60) {
                n++;
                fprintf(stderr,
                    "[gl] glBindTexture(%#llx, %llu): surface texture of context %08x (its target %#x) [ctx %08x]\n",
                    (u64)val[0], (u64)val[1], g_contexts[q].g, g_contexts[q].starget, t_cur ? t_cur->g : 0);
                break;
            }
    }
    if (g_gltrace > 0 && !strcmp(e->name, "glTexImage2D") && val[8] && val[6] == 0x80E1 && val[3] * val[4] &&
        mem_mapped(val[8], val[3] * val[4] * 4)) {
        /* (diagnostic: guest bytes, big-endian 8888_REV = A R G B) */
        u32 q, a = 0, rgb = 0;
        const u8 *b = GPTR(val[8]);
        for (q = 0; q < val[3] * val[4]; q++) {
            if (b[4 * q]) a++;
            if (b[4 * q + 1] | b[4 * q + 2] | b[4 * q + 3]) rgb++;
        }
        fprintf(stderr, "[gl] glTexImage2D %llux%llu BGRA from %08llx: %u with alpha, %u lit [ctx %08x]\n", (u64)val[3],
            (u64)val[4], (u64)val[8], a, rgb, t_cur ? t_cur->g : 0);
        /* (PPCX_TEXDUMP=dir: each such upload as a PAM there) */
        {
            const char *d = getenv("PPCX_TEXDUMP");
            static int k;
            if (d && k < 40) {
                char p[512];
                FILE *f;
                snprintf(p, sizeof p, "%s/tex%02d_%llux%llu.pam", d, k++, (u64)val[3], (u64)val[4]);
                if ((f = fopen(p, "wb"))) {
                    fprintf(f, "P7\nWIDTH %llu\nHEIGHT %llu\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                        (u64)val[3], (u64)val[4]);
                    for (q = 0; q < val[3] * val[4]; q++) {
                        u8 px[4] = {b[4 * q + 1], b[4 * q + 2], b[4 * q + 3], b[4 * q]};
                        fwrite(px, 1, 4, f);
                    }
                    fclose(f);
                }
            }
        }
    }
    if (g_gltrace > 0 && (!strcmp(e->name, "glCompileShaderARB") || !strcmp(e->name, "glLinkProgramARB") ||
                             !strcmp(e->name, "glCompileShader") || !strcmp(e->name, "glLinkProgram"))) {
        GLint ok = -1;
        GLcharARB lg[2048];
        GLsizei n = 0;
        int link = strstr(e->name, "Link") != 0;
        glGetObjectParameterivARB(
            (GLhandleARB)(uintptr_t)val[0], link ? GL_OBJECT_LINK_STATUS_ARB : GL_OBJECT_COMPILE_STATUS_ARB, &ok);
        lg[0] = 0;
        glGetInfoLogARB((GLhandleARB)(uintptr_t)val[0], sizeof lg, &n, lg);
        fprintf(stderr, "[gl] %s %llu: status %d%s%.2000s\n", link ? "link" : "compile", (u64)val[0], ok,
            lg[0] ? ", log: " : "", lg);
    }
    if (METAL && t_cur) {
        if (!strcmp(e->name, "glTexImage2D") && val[1] == 0)
            cs_note(val[0], (int)val[3], (int)val[4], val[6], val[7],
                val[8] && !t_pbo_offset_added && mem_mapped(val[8], 1) ? val[8] : 0);
        else if (!strcmp(e->name, "glBindTexture"))
            cs_check(val[0], val[1]);
        else if (!strcmp(e->name, "glDeleteTextures") && g_nsurface_textures && val[1] &&
                 mem_mapped(val[1], 4 * val[0])) {
            u32 q;
            pthread_mutex_lock(&g_surface_lock);
            for (q = 0; q < val[0] && q < 4096; q++) {
                u32 t = ld32(val[1] + 4 * q);
                int j;
                if ((j = cs_find(t, GL_TEXTURE_2D, 0)) < g_nsurface_textures) cs_remove(j);
                if ((j = cs_find(t, GL_TEXTURE_RECTANGLE_EXT, 0)) < g_nsurface_textures) cs_remove(j);
            }
            pthread_mutex_unlock(&g_surface_lock);
        }
    }
    if (pxpack) px_swap(1, (int)val[g->iw], (int)val[g->ih], 1, val[g->ifm], val[g->tyarg], (u8 *)GPTR(val[g->ipx]));
    if (ycbcr) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, ycsave[0]);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, ycsave[1]);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, ycsave[2]);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, ycsave[3]);
    }
    if (g_gltrace > 0 && !strcmp(e->name, "glReadPixels") && val[6] && mem_mapped(val[6], val[2] * val[3] * 4)) {
        u32 q, nz = 0, wh = 0, n = val[2] * val[3];
        const u8 *b = (const u8 *)GPTR(val[6]);
        for (q = 0; q < n; q++) {
            u32 px;
            memcpy(&px, b + 4 * q, 4);
            if (px & 0xffffff00u && px & 0x00ffffffu) nz++;
            if (px == 0xffffffffu) wh++;
        }
        fprintf(stderr, "[gl] glReadPixels %llux%llu format %#llx type %#llx [ctx %08x pb %08x]: %u lit, %u white\n",
            (u64)val[2], (u64)val[3], (u64)val[4], (u64)val[5], t_cur ? t_cur->g : 0, t_cur ? t_cur->pb : 0, nz, wh);
        if (getenv("PPCX_GL_DUMPREAD") && val[2] >= 100 && val[3] >= 100 && val[5] == GL_UNSIGNED_BYTE &&
            (val[4] == GL_RGBA || val[4] == GL_BGRA)) {
            /* (diagnostic: a PAM of the pixels read, alpha kept) */
            static int k;
            char p[512];
            FILE *f;
            u32 q;
            snprintf(
                p, sizeof p, "%s/read%02d_%llux%llu.pam", getenv("PPCX_GL_DUMPREAD"), k++, (u64)val[2], (u64)val[3]);
            if ((f = fopen(p, "wb"))) {
                fprintf(f, "P7\nWIDTH %llu\nHEIGHT %llu\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                    (u64)val[2], (u64)val[3]);
                for (q = 0; q < n; q++) {
                    const u8 *s = b + 4 * q;
                    u8 o[4] = {s[0], s[1], s[2], s[3]};
                    if (val[4] == GL_BGRA) {
                        o[0] = s[2];
                        o[2] = s[0];
                    }
                    fwrite(o, 1, 4, f);
                }
                fclose(f);
            }
        }
    }
    if (g_gltrace > 0 && !strcmp(e->name, "glProgramStringARB")) { /* (a program the host refuses: where and why) */
        GLint pos = -1;
        glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &pos);
        if (pos >= 0)
            fprintf(stderr, "[gl] program %#llx refused at %d: %s\n%.*s\n", (u64)val[0], pos,
                (const char *)glGetString(GL_PROGRAM_ERROR_STRING_ARB), (int)val[2],
                arbx ? arbx : (const char *)GPTR(val[3]));
    }
    free(arbx);
    for (k = 0; k < nfx; k++) {
        if (fx[k].out && mem_mapped(fx[k].g, (u32)(fx[k].cnt * fx[k].esz)))
            swap_elements(GPTR(fx[k].g), fx[k].tmp, fx[k].cnt, fx[k].esz);
        if ((u8 *)fx[k].tmp < &stk[0][0] || (u8 *)fx[k].tmp >= &stk[0][0] + sizeof stk) free(fx[k].tmp);
    }
    if ((val[0] == 0x8894 || val[0] == 0x8895 || val[0] == 0x88ED || val[0] == 0x88EF) &&
        !strcmp(e->name, "glGetIntegerv"))
        h_glGetIntegervBuf(val[0], val[1]);
    if (val[0] == 0x84E2 && val[1] && mem_mapped(val[1], 4) &&
        (!strcmp(e->name, "glGetIntegerv") || !strcmp(e->name, "glGetFloatv"))) {
        /* GL_MAX_TEXTURE_UNITS: no PowerPC-era Mac had more than 8 fixed-function units, and gl4es reports 16 -
           Zoo Tycoon 2 set up 8 texture stages, then walked 16 (a fault at 0xbbbbbbbb); PPCX_GL_MAXTEXUNITS=n */
        static int cap = -1;
        if (cap < 0) cap = getenv("PPCX_GL_MAXTEXUNITS") ? atoi(getenv("PPCX_GL_MAXTEXUNITS")) : 8;
        if (cap > 0) {
            if (e->name[5] == 'I') {
                if ((int)ld32(val[1]) > cap) st32(val[1], (u32)cap);
            } else {
                float f;
                u32 w = ld32(val[1]);
                memcpy(&f, &w, 4);
                if (f > (float)cap) {
                    f = (float)cap;
                    memcpy(&w, &f, 4);
                    st32(val[1], w);
                }
            }
        }
    }
    if (e->sig[0] == 'b')
        R(3) = ga_of((ret & 0xff));
    else if (e->sig[0] == 'i')
        R(3) = ga_of(ret);
    /* the first PPCX_GLTRACE=n calls of each (1: 3) */
    {
        static int lim = -1;
        if (lim < 0) {
            lim = getenv("PPCX_GLTRACE") ? atoi(getenv("PPCX_GLTRACE"))
                                         : (getenv("PPCX_GLTRACE_FS") ? atoi(getenv("PPCX_GLTRACE_FS")) : 3);
            if (lim <= 1) lim = 3;
            if (lim > 60000) lim = 60000;
        }
        if (g_gltrace != 0 && idx < 1024 && g_trseen[idx] < lim) {
            g_trseen[idx]++;
            GLTR("[gl] %s(%llx, %llx, %llx, %llx, %llx, %llx, %llx, %llx, %llx) -> %llx [ctx %08x]", e->name,
                (u64)val[0], (u64)val[1], (u64)val[2], (u64)val[3], (u64)val[4], (u64)val[5], (u64)val[6], (u64)val[7],
                (u64)val[8], (u64)R(3), t_cur ? t_cur->g : 0);
            if (g_gltrace > 0) {
                if (strchr(e->sig, 'f') || strchr(e->sig, 'd')) {
                    double f[4];
                    int q;
                    for (q = 0; q < 4; q++) memcpy(&f[q], &c->fpr[1 + q], 8);
                    fprintf(stderr, " f %g %g %g %g", f[0], f[1], f[2], f[3]);
                }
                fprintf(stderr, "\n");
            }
        }
    }
}

/* ---- gl* that need more than the generic path ---- */
typedef void (*glh_t)(cpu_t *c);
/* Rectangle textures in GLSL (sampler2DRect, texture2DRect: Keynote's Flame build) - the GLES behind gl4es has
   none. The shader is rewritten to a sampler2D with its coordinates scaled by a uniform (NAME_ppcxRS, 1 / size),
   and at each draw with such a program the uniform is set from the rectangle texture bound to the sampler's unit,
   with GL_TEXTURE_RECTANGLE enabled there for the draw (gl4es then binds that texture for the unit, a plain 2D
   one in GLES). PPCX_NO_GLSLRECT=1: the shader goes as it was (and does not compile). */
#define RECT_NMAX 16
static char g_rect_names[RECT_NMAX][64];
static int g_rect_n;

/* The shader's text with rectangle textures replaced (above); 0 when there are none. The samplers' names go to
   g_rect_names. */
static char *rect_rewrite(const char *src) {
    const char *p;
    size_t cap = strlen(src) * 2 + 1024, o = 0;
    char *out;
    if (!METAL || getenv("PPCX_NO_GLSLRECT") || !strstr(src, "2DRect")) return 0;
    if (!(out = malloc(cap))) return 0;
#define PUT(str, len)                \
    do {                             \
        size_t l_ = (len);           \
        if (o + l_ + 1 >= cap) {     \
            cap = (cap + l_) * 2;    \
            out = realloc(out, cap); \
        }                            \
        memcpy(out + o, (str), l_);  \
        o += l_;                     \
    } while (0)
    for (p = src; *p;) {
        if (!strncmp(p, "#extension GL_ARB_texture_rectangle", 35)) {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (!strncmp(p, "sampler2DRect", 13) && (p == src || !isalnum((unsigned char)p[-1]))) {
            const char *q = p + 13, *nb;
            char nm[64];
            size_t k = 0;
            while (*q == ' ' || *q == '\t') q++;
            nb = q;
            while ((isalnum((unsigned char)*q) || *q == '_') && k < 50) nm[k++] = *q++;
            nm[k] = 0;
            PUT("sampler2D", 9);
            /* Match "uniform [lowp|mediump|highp] sampler2DRect NAME;" (QuartzCore emits "uniform lowp sampler2DRect")
             */
            int is_unif = 0;
            if (k && *q == ';') {
                const char *b = p;
                while (b > src && (b[-1] == ' ' || b[-1] == '\t')) b--;
                if (b >= src + 4 && !strncmp(b - 4, "lowp", 4) && (b - 4 == src || !isalnum((unsigned char)b[-5])))
                    b -= 4;
                else if (b >= src + 5 && !strncmp(b - 5, "highp", 5) &&
                         (b - 5 == src || !isalnum((unsigned char)b[-6])))
                    b -= 5;
                else if (b >= src + 7 && !strncmp(b - 7, "mediump", 7) &&
                         (b - 7 == src || !isalnum((unsigned char)b[-8])))
                    b -= 7;
                while (b > src && (b[-1] == ' ' || b[-1] == '\t')) b--;
                if (b >= src + 7 && !strncmp(b - 7, "uniform", 7) && (b - 7 == src || !isalnum((unsigned char)b[-8])))
                    is_unif = 1;
            }
            if (is_unif) { /* uniform [prec] sampler2DRect NAME; -> also its scale */
                char extra[160];
                int j, have = 0;
                PUT(p + 13, (size_t)(q + 1 - (p + 13)));
                snprintf(extra, sizeof extra, " uniform vec2 %s_ppcxRS;", nm);
                PUT(extra, strlen(extra));
                for (j = 0; j < g_rect_n; j++)
                    if (!strcmp(g_rect_names[j], nm)) have = 1;
                if (!have && g_rect_n < RECT_NMAX) strcpy(g_rect_names[g_rect_n++], nm);
                p = q + 1;
                continue;
            }
            (void)nb;
            p += 13;
            continue;
        }
        /* texture2DRect [ws](S, C) -> texture2D(S, (C) * S_ppcxRS) */
        if (!strncmp(p, "texture2DRect", 13) && (p == src || !isalnum((unsigned char)p[-1]))) {
            const char *lp = p + 13;
            while (*lp == ' ' || *lp == '\t') lp++;
            if (*lp != '(') {
                PUT(p, 1);
                p++;
                continue;
            }
            const char *q = lp + 1, *a0, *a1;
            int depth = 0;
            char nm[64];
            size_t k = 0;
            while (*q == ' ') q++;
            a0 = q;
            while ((isalnum((unsigned char)*q) || *q == '_') && k < 50) nm[k++] = *q++;
            nm[k] = 0;
            while (*q == ' ') q++;
            if (!k || *q != ',') {
                PUT(p, 1);
                p++;
                continue;
            }
            a1 = ++q;
            for (; *q; q++) {
                if (*q == '(')
                    depth++;
                else if (*q == ')') {
                    if (!depth) break;
                    depth--;
                }
            }
            if (!*q) {
                PUT(p, 1);
                p++;
                continue;
            }
            PUT("texture2D(", 10);
            PUT(a0, k);
            PUT(", (", 3);
            PUT(a1, (size_t)(q - a1));
            PUT(") * ", 4);
            PUT(nm, k);
            PUT("_ppcxRS)", 8);
            p = q + 1;
            continue;
        }
        PUT(p, 1);
        p++;
    }
    out[o] = 0;
#undef PUT
    return out;
}

static struct {
    GLuint prog;
    int n;
    GLint sloc[4], rsloc[4];
} g_rprog[64];

static int rect_prog(GLuint prog, int *idx) {
    int i, j;
    for (i = 0; i < g_rprog_n; i++)
        if (g_rprog[i].prog == prog) {
            *idx = i;
            return g_rprog[i].n;
        }
    i = g_rprog_n < 64 ? g_rprog_n++ : (int)(prog % 64);
    g_rprog[i].prog = prog;
    g_rprog[i].n = 0;
    for (j = 0; j < g_rect_n && g_rprog[i].n < 4; j++) {
        char rs[80];
        GLint sl = glGetUniformLocation(prog, g_rect_names[j]), rl;
        snprintf(rs, sizeof rs, "%s_ppcxRS", g_rect_names[j]);
        rl = glGetUniformLocation(prog, rs);
        if (sl >= 0 && rl >= 0) {
            g_rprog[i].sloc[g_rprog[i].n] = sl;
            g_rprog[i].rsloc[g_rprog[i].n] = rl;
            g_rprog[i].n++;
        }
    }
    *idx = i;
    return g_rprog[i].n;
}

/* before a draw: the rectangle samplers' scales, GL_TEXTURE_RECTANGLE on at their units; returns a mask of the
   units to turn it off at again (bit 31: the active unit to put back is in *act) */
static u32 rect_pre(GLint *act) {
    GLint prog = 0, i, n, idx;
    u32 off = 0;
    if (!g_rect_n) return 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    if (!prog || !(n = rect_prog((GLuint)prog, &idx))) return 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, act);
    for (i = 0; i < n; i++) {
        GLint unit = 0, tex = 0, w = 0, h = 0;
        glGetUniformiv((GLuint)prog, g_rprog[idx].sloc[i], &unit);
        if (unit < 0 || unit > 15) continue;
        glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
        glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &tex);
        if (!tex) continue;
        glGetTexLevelParameteriv(GL_TEXTURE_RECTANGLE_ARB, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_RECTANGLE_ARB, 0, GL_TEXTURE_HEIGHT, &h);
        glUniform2f(g_rprog[idx].rsloc[i], w > 0 ? 1.0f / (float)w : 1.0f, h > 0 ? 1.0f / (float)h : 1.0f);
        if (!(METAL ? (t_cur && ((t_cur->rect_en >> unit) & 1u)) : glIsEnabled(GL_TEXTURE_RECTANGLE_ARB))) {
            glEnable(GL_TEXTURE_RECTANGLE_ARB);
            off |= 1u << unit;
        }
    }
    return off | 0x80000000u;
}

static void rect_post(u32 off, GLint act) {
    int u;
    if (!off) return;
    for (u = 0; u < 16; u++)
        if (off & (1u << u)) {
            glActiveTexture(GL_TEXTURE0 + (GLenum)u);
            glDisable(GL_TEXTURE_RECTANGLE_ARB);
        }
    glActiveTexture((GLenum)act);
}

/* glGetTexImage(target, level, format, type, pixels): its pixels swapped for the big-endian guest on the Metal path, as
   glReadPixels' are (the generic path cannot: it has no width and height). Keynote's Flame build reads its text's
   texture back to place its particles. */
static void h_glGetTexImage(cpu_t *c) {
    static const oah_glx_ent e = {"glGetTexImage", "v:i,i,i,i,Q0", 0};
    pbo_arg(c, &e);
    u32 tg = R(3), fm = R(5), ty = R(6);
    ga_t px = ga_of(R(7));
    GLint lv = (GLint)R(4), w = 0, h = 0;
    glGetTexLevelParameteriv(tg, lv, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(tg, lv, GL_TEXTURE_HEIGHT, &h);
    if (!px || w <= 0 || h <= 0 || !mem_mapped(px, ga_of(px_span(w, h, 1, fm, ty)))) {
        GLTR("[gl] glGetTexImage %#x %dx%d: no room\n", tg, w, h);
        return;
    }
    if (METAL && tg == GL_TEXTURE_RECTANGLE_ARB && lv == 0 && !getenv("PPCX_NO_RECTREAD")) {
        /* gl4es reads back GL_TEXTURE_2D only (a rectangle texture's came back as whatever the buffer held: Keynote's
           Flame placed no particles in the slideshow): the texture attached to a framebuffer of our own and read */
        GLint tex = 0, ofb = 0, al = 4, rl = 0;
        GLuint fb = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &tex);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &ofb);
        glGetIntegerv(GL_PACK_ALIGNMENT, &al);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &rl);
        glGenFramebuffersEXT(1, &fb);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        glFramebufferTexture2DEXT(
            GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, (GLuint)tex, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT)
            glReadPixels(0, 0, w, h, fm, ty, GPTR(px));
        else
            GLTR("[gl] glGetTexImage: rectangle texture %d not readable\n", tex);
        glPixelStorei(GL_PACK_ALIGNMENT, al);
        glPixelStorei(GL_PACK_ROW_LENGTH, rl);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)ofb);
        glDeleteFramebuffersEXT(1, &fb);
    } else
        glGetTexImage(tg, lv, fm, ty, GPTR(px));
    if (METAL && t_cur && !t_cur->gswap_pack && px_esz(ty) > 1) px_swap(1, w, h, 1, fm, ty, (u8 *)GPTR(px));
    if (g_gltrace > 0) {
        u32 q, nz = 0;
        const u8 *b = (const u8 *)GPTR(px);
        for (q = 0; q < (u32)(w * h); q++)
            if (b[4 * q]) nz++;
        fprintf(stderr, "[gl] glGetTexImage %#x %dx%d format %#x type %#x: first byte set in %u pixels\n", tg, w, h, fm,
            ty, nz);
    }
}

static void h_glGetUniformLocation(cpu_t *c) { /* (program, const char *name) */
    const char *nm = R(4) ? (const char *)GPTR(R(4)) : "";
    u32 prog = R(3);
    R(3) = (u32)glGetUniformLocation(prog, nm);
    GLTR("[gl] uniform location of %s in program %u: %d\n", nm, prog, (int)R(3));
}

/* (shader, count, const char **strings, const GLint *lengths): guest pointer arrays */
static void h_glShaderSource(cpu_t *c) {
    int n = (int)R(4), i;
    const GLchar **sv;
    GLint *lv = 0;
    char **rw;
    if (n <= 0 || n > 4096 || !R(5)) {
        glShaderSource(R(3), n > 0 ? n : 0, 0, 0);
        return;
    }
    sv = calloc((size_t)n, sizeof *sv);
    rw = calloc((size_t)n, sizeof *rw);
    if (R(6)) lv = calloc((size_t)n, sizeof *lv);
    for (i = 0; i < n; i++) {
        ga_t p = ldp(R(5) + WSZ * (u32)i);
        sv[i] = p ? (const GLchar *)GPTR(p) : "";
        if (lv) lv[i] = (GLint)ld32(R(6) + 4 * (u32)i);
    }
    for (i = 0; i < n; i++) { /* (a source with a length is copied whole first) */
        char *tmp = 0;
        const char *src = sv[i];
        if (lv && lv[i] >= 0) {
            tmp = malloc((size_t)lv[i] + 1);
            if (tmp) {
                memcpy(tmp, sv[i], (size_t)lv[i]);
                tmp[lv[i]] = 0;
                src = tmp;
            }
        }
        if ((rw[i] = rect_rewrite(src))) {
            sv[i] = rw[i];
            if (lv) lv[i] = -1;
            GLTR("[gl] shader %llu: rectangle samplers rewritten\n", (u64)R(3));
        }
        free(tmp);
    }
    if (g_gltrace > 0)
        for (i = 0; i < n; i++) fprintf(stderr, "[gl] shader %llu source %d:\n%s\n", (u64)R(3), i, sv[i]);
    glShaderSource(R(3), n, sv, lv);
    for (i = 0; i < n; i++) free(rw[i]);
    free(sv);
    free(lv);
    free(rw);
}

/* Apple's texture range and shared storage hint let GL read a texture straight from the app's memory, later and
   without the byte swap a PowerPC buffer needs (Keynote's theme thumbnails came out blue): not passed on */
static void h_glTextureRangeAPPLE(cpu_t *c) {
    (void)c;
}

/* GL_TEXTURE_STORAGE_HINT_APPLE */
static void h_glTexParameteri(cpu_t *c) {
    if (R(4) == 0x85BC) return;
    glTexParameteri(R(3), R(4), (GLint)R(5));
}

/* A virtual machine's only OpenGL renderer is Apple's software one. Games of the PowerPC era refuse it by name or
   id (Zoo Tycoon 2: "error:unsupported_graphics_adapter" for a Generic or Software Renderer), though it draws what
   they need: the guest sees an accelerated renderer instead, as Rosetta's (rhost) shows its own - renderer id
   0x00022400, accelerated, "Behistun OpenGL Engine". PPCX_GL_REALRENDERER=1: the host renderer as it is. */
#define SOFT_RID(id)                                                                         \
    (((u32)(id) & 0x00FFFF00u) == 0x00020200u || ((u32)(id) & 0x00FFFF00u) == 0x00020400u || \
        ((u32)(id) & 0x00FFFF00u) == 0x00020600u) /* (the VM's: 0x01020400) */

static int gl_soft_host(void) {
    static int r = -1;
    if (r < 0) {
        CGLRendererInfoObj ri = 0;
        GLint n = 0, id = 0, i, soft = 1;
        if (getenv("PPCX_GL_REALRENDERER"))
            r = 0;
        else if (CGLQueryRendererInfo(0xffffffffu, &ri, &n) || !ri || n <= 0)
            r = 0;
        else {
            for (i = 0; i < n; i++)
                if (!CGLDescribeRenderer(ri, i, kCGLRPRendererID, &id) && !SOFT_RID(id)) soft = 0;
            CGLDestroyRendererInfo(ri);
            r = soft;
        }
    }
    return r;
}

static void h_glGetString(cpu_t *c) { /* a host string, copied into guest memory once */

    static struct {
        ga_t name;
        ga_t g;
    } cache[16];

    static int n;
    const GLubyte *s = glGetString(R(3));
    int i;
    u32 len;
    ga_t a;
    if (!s) {
        GLTR("[gl] glGetString(%#llx) = NULL [ctx %08x, err %#x]\n", (u64)R(3), t_cur ? t_cur->g : 0, glGetError());
        R(3) = 0;
        return;
    }
    if (R(3) == GL_RENDERER && gl_soft_host()) s = (const GLubyte *)"ATI Radeon 9700 PRO OpenGL Engine";
    /* gl4es on ANGLE calls itself "GL4ES wrapping Google Inc. (Apple)", version "2.1 gl4es wrapper 1.1.7": the guest
       sees Apple's vendor and an Apple-style version, as from 10.6's own renderers (Vue 5 Esprit listed the wrapper's
       names in its "video board not qualified" alert). PPCX_GL_REALVENDOR=1: as gl4es says. */
    if (METAL && !getenv("PPCX_GL_REALVENDOR")) {
        if (R(3) == GL_VENDOR)
            s = (const GLubyte *)"Apple Inc.";
        else if (R(3) == GL_VERSION && !strncmp((const char *)s, "2.1 gl4es", 9))
            s = (const GLubyte *)"2.1 APPLE-1.6.37";
    }
    if (R(3) == GL_EXTENSIONS && !getenv("PPCX_GL_NOEXTRAEXT")) { /* (see gm_shim; pbuffers: emulated here) */
        static char *ext;
        if (!ext && (ext = malloc(strlen((const char *)s) + 200))) {
            static const char *add[] = {"GL_APPLE_pixel_buffer", "GL_APPLE_fence", "GL_APPLE_vertex_array_range",
                "GL_APPLE_vertex_array_object", "GL_EXT_texture_rectangle", 0};
            int k;
            strcpy(ext, (const char *)s);
            for (k = 0; add[k]; k++)
                if ((METAL || k == 0 || k == 2) && !strstr(ext, add[k]) && (k || !getenv("PPCX_NO_PBUFFER"))) {
                    strcat(ext, " ");
                    strcat(ext, add[k]);
                }
        }
        if (ext) s = (const GLubyte *)ext;
    }
    {
        static int n;
        if (g_gltrace > 0 && n++ < (getenv("PPCX_GLSTRLOG") ? 100000 : 12))
            fprintf(stderr, "[gl] glGetString(%#llx) = %.60s [ctx %08x]\n", (u64)R(3), (const char *)s,
                t_cur ? t_cur->g : 0);
    }
    for (i = 0; i < n; i++)
        if (cache[i].name == ga_of(R(3)) && !strcmp((const char *)GPTR(cache[i].g), (const char *)s)) {
            R(3) = cache[i].g;
            return;
        }
    len = (u32)strlen((const char *)s) + 1;
    a = mem_alloc(0, len, MEM_ANYWHERE);
    if (!a) {
        R(3) = 0;
        return;
    }
    mem_copyout(a, s, len);
    if (n < 16) {
        cache[n].name = ga_of(R(3));
        cache[n].g = a;
        n++;
    }
    R(3) = a;
}

static void h_glPixelStorei(cpu_t *c) { /* the guest's swap setting is the inverse of ours */
    glctx_t *x = t_cur;
    if (R(3) == GL_UNPACK_SWAP_BYTES) {
        if (x) x->gswap_unpack = R(4) != 0;
        if (!METAL) glPixelStorei(GL_UNPACK_SWAP_BYTES, R(4) ? 0 : 1);
    } else if (R(3) == GL_PACK_SWAP_BYTES) {
        if (x) x->gswap_pack = R(4) != 0;
        if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, R(4) ? 0 : 1);
    }
    /* GL_UNPACK_CLIENT_STORAGE_APPLE: the texture would be read straight from guest memory, big-endian (swap ignored)
     */
    else if (R(3) == 0x85B2) {
        if (x) x->gcs = R(4) != 0;
        if (!METAL) glPixelStorei(R(3), 0);
    }
    /* GL_PACK_ROW_BYTES_APPLE */
    else if (METAL && R(3) == 0x8A15) {
        if (x) x->pack_rb = (GLint)R(4);
    }
    /* GL_UNPACK_ROW_BYTES_APPLE */
    else if (METAL && R(3) == 0x8A16) {
        if (x) x->unpack_rb = (GLint)R(4);
    } else
        glPixelStorei(R(3), (GLint)R(4));
}

/* a single-buffered window context presents at glFlush; one that swaps buffers is double-buffered whatever its
   pixel format said (Halo: a single-buffered format, a glFlush and a swap every frame - two read-backs a frame) */
static int presents_on_flush(glctx_t *x) {
    return x && (x->obase || (x->dwid && !x->dbl && x->swaps < 2));
}

/* A single-buffered full-screen context drew straight to the screen on 10.6: the app need not flush. Keynote's
   slideshow draws its slide, then locks and unlocks the context, and never flushes - it stayed black. Such a
   context is presented when it is locked or unlocked, and before a clear, if it was drawn into. PPCX_NO_FSPRESENT=1 */
static const char *g_fswhy = ""; /* (PPCX_FSLOG: what asked for the presentation) */

static void fs_present(glctx_t *x) {
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_FSPRESENT") ? 1 : 0;
    if (x && x->fswin && getenv("PPCX_FSLOG"))
        fprintf(stderr, "[gl] full-screen present? (%s) ctx %08x current %d dbl %d dirty %d\n", g_fswhy, x->g,
            x == t_cur, x->dbl, x->fsdirty);
    if (off || !x || x != t_cur || !x->fswin || x->dbl || !x->fsdirty) return;
    x->fsdirty = 0;
    off_readback(x);
}

/* ---- the accumulation buffer (Metal) ----
   GLES has none and gl4es ignores glAccum. iWork '09's high-quality 3D chart renderer draws the chart 8 times
   with sub-pixel shifts, GL_LOAD / GL_ACCUM with 0.125 and GL_RETURN, over a clear the accumulation's
   GL_RETURN replaces: the chart came out on an opaque black box. Kept here per context in floats, the size of
   its drawable: LOAD / ACCUM read the framebuffer back (gl4es's glReadPixels), MULT / ADD apply a constant,
   RETURN writes value x accumulation back with GLES directly (glmetal.c gm_write_rgba), and glClear's
   GL_ACCUM_BUFFER_BIT sets it to the glClearAccum colour. Whole drawable; the colour mask is not looked at.
   PPCX_NO_ACCUM=1: ignored as before. */
static int acc_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_ACCUM");
    return v;
}

int gm_write_rgba(const void *rgba, int w, int h);

/* One operation of glAccum on context x's accumulation buffer, which is made when there is none or the drawable's
   size has changed. */
static void acc_op(glctx_t *x, u32 op, float v) {
    int w = x->fw > 0 ? x->fw : (int)x->ow, h = x->fh > 0 ? x->fh : (int)x->oh;
    size_t n, i;
    u8 *b;
    GLint al = 4, rl = 0, sr = 0, sp = 0, pbo = 0;
    if (w <= 0 || h <= 0) return;
    n = (size_t)w * (size_t)h * 4;
    if (!x->acc || x->aw != w || x->ah != h) {
        free(x->acc);
        if (!(x->acc = malloc(n * sizeof(float)))) return;
        x->aw = w;
        x->ah = h;
        for (i = 0; i < n; i++) x->acc[i] = x->aclr[i & 3];
    }
    if (op == 0x200) {
        for (i = 0; i < n; i++) x->acc[i] = x->aclr[i & 3];
        return;
    }
    /* MULT */
    if (op == 0x0103) {
        for (i = 0; i < n; i++) x->acc[i] *= v;
        return;
    }
    /* ADD */
    if (op == 0x0104) {
        for (i = 0; i < n; i++) x->acc[i] += v;
        return;
    }
    if (!(b = malloc(n))) return;
    if (op == 0x0100 || op == 0x0101) { /* ACCUM, LOAD: the framebuffer, scaled */
        glGetIntegerv(GL_PACK_ALIGNMENT, &al);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &rl);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &sr);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &sp);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
        if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, b);
        glPixelStorei(GL_PACK_ALIGNMENT, al);
        glPixelStorei(GL_PACK_ROW_LENGTH, rl);
        glPixelStorei(GL_PACK_SKIP_ROWS, sr);
        glPixelStorei(GL_PACK_SKIP_PIXELS, sp);
        if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
        if (op == 0x0101)
            for (i = 0; i < n; i++) x->acc[i] = v * (b[i] / 255.f);
        else
            for (i = 0; i < n; i++) x->acc[i] += v * (b[i] / 255.f);
    } else if (op == 0x0102) { /* RETURN */
        for (i = 0; i < n; i++) {
            float f = x->acc[i] * v;
            b[i] = f <= 0 ? 0 : f >= 1 ? 255 : (u8)(f * 255.f + 0.5f);
        }
        glFlush(); /* (gl4es's batched drawing first) */
        if (!gm_write_rgba(b, w, h)) {
            static int k;
            if (!k++) fprintf(stderr, "ppcx: [gl] accumulation buffer: GL_RETURN could not be written\n");
        }
    }
    free(b);
    {
        static int k;
        if (k++ < 12) GLTR("[gl] glAccum(%#x, %g) %dx%d [ctx %08x]\n", op, v, w, h, x->g);
    }
}

static void stex_copy(glctx_t *x);
static void iosurf_flush_writer(glctx_t *x);

static void h_glFinish(cpu_t *c) {
    (void)c;
    if (g_gltrace > 0) px_count(4);
    if (!t_cur) return;
    glFinish();
    iosurf_flush_writer(t_cur);
    g_rbwhy = "finish";
    if (presents_on_flush(t_cur)) off_readback(t_cur);
    if (t_cur && t_cur->stex) stex_copy(t_cur);
}

static void h_glFlush(cpu_t *c) {
    (void)c;
    if (!t_cur) return;
    t_cur->flushed = 1;
    glFlush();
    iosurf_flush_writer(t_cur);
    g_rbwhy = "flush";
    if (presents_on_flush(t_cur)) off_readback(t_cur);
    if (t_cur && t_cur->stex) stex_copy(t_cur);
}

static void h_glFlushRenderAPPLE(cpu_t *c) {
    (void)c;
    if (!t_cur) return;
    glFlush();
    iosurf_flush_writer(t_cur);
    g_rbwhy = "flushrender";
    if (!t_cur->flushed && !t_cur->swaps && presents_on_flush(t_cur)) off_readback(t_cur);
    if (t_cur && t_cur->stex) stex_copy(t_cur);
}

/* glFinishObjectAPPLE / glFinishFenceAPPLE wait for the drawing like glFinish, and a single-buffered context's
   picture is there then: Zoo Tycoon 2's intro films (QuickTime frames as textures, one context per film on a
   surface of the window) end each frame with glFinishObjectAPPLE and never flush - only the first film showed,
   the rest stayed black. PPCX_NO_FINISHOBJ_PRESENT=1: not presented.
   A vertex array range's (GL_VERTEX_ARRAY) is not the end of a picture: Zoo Tycoon 2's game context waits on its
   vertex arrays before rewriting them, hundreds of times while it loads and before it first swaps; each was
   presented, and its half-built menu flashed on a blue clear before the title screen. PPCX_VAR_FINISH_PRESENT=1:
   presented as well. */
static void finish_present(cpu_t *c, int var) {
    static int off = -1, varp = -1;
    if (off < 0) {
        off = getenv("PPCX_NO_FINISHOBJ_PRESENT") ? 1 : 0;
        varp = getenv("PPCX_VAR_FINISH_PRESENT") ? 1 : 0;
    }
    (void)c;
    if (!t_cur) return;
    glFinish();
    if ((var || t_cur->flushed || t_cur->swaps) && !varp) return;
    g_rbwhy = "finobj";
    if (!off && presents_on_flush(t_cur)) off_readback(t_cur);
}

/* (GL_VERTEX_ARRAY) */
static void h_glFinishObjectAPPLE(cpu_t *c) {
    finish_present(c, R(3) == 0x8074);
}

static void h_glFinishFenceAPPLE(cpu_t *c) {
    finish_present(c, 0);
}

/* Metal: Mac OS X 10.6 EXT_framebuffer_object shares FBOs across shared CGL contexts (Quartz Composer / iDVD creates
   an FBO in one shared context and binds it in another), whereas ANGLE/GLES3 FBOs are per-context container objects
   and gl4es shares one FBO table across contexts. Mirror each guest FBO to a local FBO in every context that binds it,
   re-attaching the shared textures/renderbuffers whenever attachments change. PPCX_NO_SHAREDFBO=1: off. */
#define MAXGFBO 256

typedef struct {
    u32 att;
    int is_rb;
    u32 target, obj, level;
} gfbo_att_t;

typedef struct {
    u32 gid, ver;
    int used, natts;
    gfbo_att_t atts[8];
    GLuint loc[NCTX];
    u32 loc_ver[NCTX];
} gfbo_t;

static gfbo_t g_guest_fbos[MAXGFBO];
static u32 g_gfbo_next = 1;

static int sfbo_on(void) {
    return METAL && !ENV_ONCE("PPCX_NO_SHAREDFBO");
}

static gfbo_t *gfbo_find(u32 gid, int create) {
    int i, fr = -1;
    if (!gid) return 0;
    for (i = 0; i < MAXGFBO; i++) {
        if (g_guest_fbos[i].used && g_guest_fbos[i].gid == gid) return &g_guest_fbos[i];
        if (!g_guest_fbos[i].used && fr < 0) fr = i;
    }
    if (create && fr >= 0) {
        memset(&g_guest_fbos[fr], 0, sizeof g_guest_fbos[fr]);
        g_guest_fbos[fr].used = 1;
        g_guest_fbos[fr].gid = gid;
        g_guest_fbos[fr].ver = 1;
        return &g_guest_fbos[fr];
    }
    return 0;
}

static void gfbo_forget_ctx(glctx_t *x) {
    int i, ci;
    if (!x) return;
    ci = (int)(x - g_contexts);
    if (ci < 0 || ci >= NCTX) return;
    pthread_mutex_lock(&g_gl_lock);
    for (i = 0; i < MAXGFBO; i++) {
        g_guest_fbos[i].loc[ci] = 0;
        g_guest_fbos[i].loc_ver[ci] = 0;
    }
    pthread_mutex_unlock(&g_gl_lock);
}

static void h_glGenFramebuffersEXT(cpu_t *c) {
    int n = (int)R(3), i;
    ga_t ptr = ga_of(R(4));
    if (n <= 0 || !ptr || !mem_mapped(ptr, (u32)n * 4)) return;
    if (!sfbo_on()) {
        GLuint *tmp = calloc((size_t)n, sizeof *tmp);
        if (!tmp) return;
        glGenFramebuffersEXT((GLsizei)n, tmp);
        for (i = 0; i < n; i++) st32(ptr + 4 * (u32)i, tmp[i]);
        free(tmp);
        return;
    }
    pthread_mutex_lock(&g_gl_lock);
    for (i = 0; i < n; i++) {
        u32 gid = g_gfbo_next++;
        gfbo_find(gid, 1);
        st32(ptr + 4 * (u32)i, gid);
    }
    pthread_mutex_unlock(&g_gl_lock);
}

/* glDeleteFramebuffersEXT, with the framebuffer names that the guest's shared contexts have in common (sfbo_on). */
static void h_glDeleteFramebuffersEXT(cpu_t *c) {
    int n = (int)R(3), i, ci;
    ga_t ptr = ga_of(R(4));
    glctx_t *x = t_cur;
    if (n <= 0 || !ptr || !mem_mapped(ptr, (u32)n * 4)) return;
    if (!sfbo_on()) {
        GLuint *tmp = calloc((size_t)n, sizeof *tmp);
        if (!tmp) return;
        for (i = 0; i < n; i++) tmp[i] = ld32(ptr + 4 * (u32)i);
        glDeleteFramebuffersEXT((GLsizei)n, tmp);
        free(tmp);
        return;
    }
    ci = x ? (int)(x - g_contexts) : -1;
    for (i = 0; i < n; i++) {
        u32 gid = ld32(ptr + 4 * (u32)i);
        GLuint loc = 0;
        pthread_mutex_lock(&g_gl_lock);
        gfbo_t *f = gfbo_find(gid, 0);
        if (f) {
            if (ci >= 0 && ci < NCTX) {
                loc = f->loc[ci];
                f->loc[ci] = 0;
            }
            f->used = 0;
        }
        pthread_mutex_unlock(&g_gl_lock);
        if (loc) glDeleteFramebuffersEXT(1, &loc);
        if (x) {
            if (x->cur_draw_fb == gid) x->cur_draw_fb = 0;
            if (x->cur_read_fb == gid) x->cur_read_fb = 0;
        }
    }
}

static void h_glBindFramebufferEXT(cpu_t *c) { /* framebuffer 0 of an off-screen context is ours */
    u32 target = R(3), gid = R(4);
    glctx_t *x = t_cur;
    if (gltr_draws()) GLTR("[gl] bind framebuffer %u (ours %u)\n", gid, x ? x->fbo : 0);
    if (!sfbo_on() || !x) {
        glBindFramebufferEXT(target, !gid && x && x->fbo ? x->fbo : gid);
        return;
    }
    if (target == 0x8D40 || target == 0x8CA9) x->cur_draw_fb = gid;
    if (target == 0x8D40 || target == 0x8CA8) x->cur_read_fb = gid;
    if (!gid) {
        glBindFramebufferEXT(target, 0);
        return;
    }
    {
        int ci = (int)(x - g_contexts), need = 0, k, natts = 0;
        GLuint loc = 0;
        gfbo_att_t snap[8];
        pthread_mutex_lock(&g_gl_lock);
        gfbo_t *f = gfbo_find(gid, 1);
        if (f && ci >= 0 && ci < NCTX) {
            loc = f->loc[ci];
            if (!loc || f->loc_ver[ci] != f->ver) {
                need = 1;
                natts = f->natts;
                memcpy(snap, f->atts, sizeof snap);
            }
        }
        pthread_mutex_unlock(&g_gl_lock);
        if (!f) {
            glBindFramebufferEXT(target, gid);
            return;
        }
        if (!loc) {
            glGenFramebuffersEXT(1, &loc);
            pthread_mutex_lock(&g_gl_lock);
            if (f->used && f->gid == gid) f->loc[ci] = loc;
            pthread_mutex_unlock(&g_gl_lock);
        }
        glBindFramebufferEXT(target, loc);
        if (need) {
            for (k = 0; k < natts; k++) {
                if (snap[k].is_rb)
                    glFramebufferRenderbufferEXT(target, snap[k].att, snap[k].target, snap[k].obj);
                else
                    glFramebufferTexture2DEXT(target, snap[k].att, snap[k].target, snap[k].obj, (GLint)snap[k].level);
            }
            pthread_mutex_lock(&g_gl_lock);
            if (f->used && f->gid == gid) f->loc_ver[ci] = f->ver;
            pthread_mutex_unlock(&g_gl_lock);
        }
    }
}

static void gfbo_record(glctx_t *x, u32 target, u32 att, int is_rb, u32 objtarget, u32 obj, u32 level) {
    u32 gid;
    int ci, k;
    if (!x) return;
    gid = (target == 0x8CA8) ? x->cur_read_fb : x->cur_draw_fb;
    if (!gid) return;
    ci = (int)(x - g_contexts);
    pthread_mutex_lock(&g_gl_lock);
    gfbo_t *f = gfbo_find(gid, 1);
    if (f) {
        for (k = 0; k < f->natts; k++)
            if (f->atts[k].att == att) break;
        if (k == f->natts && f->natts < 8) f->natts++;
        if (k < 8) {
            f->atts[k].att = att;
            f->atts[k].is_rb = is_rb;
            f->atts[k].target = objtarget;
            f->atts[k].obj = obj;
            f->atts[k].level = level;
        }
        f->ver++;
        if (ci >= 0 && ci < NCTX) f->loc_ver[ci] = f->ver;
    }
    pthread_mutex_unlock(&g_gl_lock);
}

static void h_glFramebufferTexture2DEXT(cpu_t *c) {
    u32 target = R(3), att = R(4), textarget = R(5), tex = R(6), level = R(7);
    if (sfbo_on() && t_cur) gfbo_record(t_cur, target, att, 0, textarget, tex, level);
    glFramebufferTexture2DEXT(target, att, textarget, tex, (GLint)level);
}

static void h_glFramebufferRenderbufferEXT(cpu_t *c) {
    u32 target = R(3), att = R(4), rbtarget = R(5), rb = R(6);
    if (sfbo_on() && t_cur) gfbo_record(t_cur, target, att, 1, rbtarget, rb, 0);
    glFramebufferRenderbufferEXT(target, att, rbtarget, rb);
}

/* AUX buffers (GL_AUX0..3): the guest's pixel format asked for them and 10.6's renderers had them; ours (a
   framebuffer object, or a Metal pbuffer) do not. Each is a framebuffer object of its own here (a colour
   texture, and on the host's GL its own depth buffer, as kCGLPFAAuxDepthStencil gave), bound for drawing or
   reading as glDrawBuffer / glReadBuffer name it, and glCopyPixels between it and the drawable is a blit.
   SimCity 4 keeps its rendered region in AUX0 and copies it back every frame: without it the clouds smeared
   over a region never drawn. PPCX_NO_AUX=1: as before (the calls go to GL as they are). */
static int aux_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_AUX");
    return v;
}

static int aux_idx(GLenum b) {
    return b >= 0x409 && b <= 0x40C ? (int)(b - 0x409) : -1;
}

static GLuint main_fb(glctx_t *x) {
    return METAL ? 0 : x->fbo;
}

/* AUX buffer i of context x as a framebuffer object of the drawable's size; 1 when it is there. */
static int aux_make(glctx_t *x, int i) {
    GLint ot = 0, ofb = 0, orb = 0;
    if (x->auxfbo[i] && x->auxw[i] == x->fw && x->auxh[i] == x->fh) return 1;
    if (!x->fw || !x->fh) return 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &ot);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &ofb);
    if (!x->auxfbo[i]) {
        glGenFramebuffersEXT(1, &x->auxfbo[i]);
        glGenTextures(1, &x->auxtex[i]);
        if (!METAL) glGenRenderbuffersEXT(1, &x->auxdep[i]);
    }
    glBindTexture(GL_TEXTURE_2D, x->auxtex[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, x->fw, x->fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)ot);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, x->auxfbo[i]);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, x->auxtex[i], 0);
    if (METAL && depdp_on()) { /* (Metal: a GLES depth/stencil renderbuffer, glmetal.c) */
        int gm_es_auxdepth(unsigned, int, int, unsigned *);
        if (!gm_es_auxdepth(x->auxfbo[i], x->fw, x->fh, &x->auxdep[i])) x->auxdep[i] = 0;
    } else if (x->auxdep[i]) {
        glGetIntegerv(GL_RENDERBUFFER_BINDING_EXT, &orb);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, x->auxdep[i]);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, x->fw, x->fh);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, (GLuint)orb);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, x->auxdep[i]);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, x->auxdep[i]);
    }
    GLTR("[gl] AUX%d: %dx%d framebuffer %u -> %#x\n", i, x->fw, x->fh, x->auxfbo[i],
        glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)ofb);
    x->auxw[i] = x->fw;
    x->auxh[i] = x->fh;
    return 1;
}

static GLenum fbo_buf(glctx_t *x, GLenum b) {
    if (METAL || !x || !x->fbo || b == GL_NONE || (b >= GL_COLOR_ATTACHMENT0_EXT && b <= GL_COLOR_ATTACHMENT15_EXT))
        return b;
    return GL_COLOR_ATTACHMENT0_EXT;
}

static void h_glDrawBuffer(cpu_t *c) {
    glctx_t *x = t_cur;
    int i = aux_idx(R(3));
    if (!aux_on() || !x || !HASDRAW(x) || (i < 0 && !x->drawaux)) {
        glDrawBuffer(fbo_buf(x, R(3)));
        return;
    }
    if (i >= 0) {
        if (!aux_make(x, i)) return;
        x->drawaux = i + 1;
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, x->auxfbo[i]);
        if (!METAL) glDrawBuffer(GL_COLOR_ATTACHMENT0_EXT);
    } else {
        x->drawaux = 0;
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, main_fb(x));
        glDrawBuffer(fbo_buf(x, R(3)));
    }
}

static void h_glReadBuffer(cpu_t *c) {
    glctx_t *x = t_cur;
    int i = aux_idx(R(3));
    if (!aux_on() || !x || !HASDRAW(x) || (i < 0 && !x->readaux)) {
        glReadBuffer(fbo_buf(x, R(3)));
        return;
    }
    if (i >= 0) {
        if (!aux_make(x, i)) return;
        x->readaux = i + 1;
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->auxfbo[i]);
        if (!METAL) glReadBuffer(GL_COLOR_ATTACHMENT0_EXT);
    } else {
        x->readaux = 0;
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, main_fb(x));
        glReadBuffer(fbo_buf(x, R(3)));
    }
}

static void h_glCopyPixels(cpu_t *c) { /* (x, y, width, height, type) */
    glctx_t *x = t_cur;
    GLint sx = (GLint)R(3), sy = (GLint)R(4), w = (GLint)R(5), h = (GLint)R(6);
    GLenum type = R(7);
    GLfloat rp[4] = {0, 0, 0, 0};
    GLint dx, dy;
    if (g_gltrace > 0) px_count(type == GL_COLOR ? 0 : 1);
    if (!aux_on() || !x || (!x->drawaux && !x->readaux)) {
        glCopyPixels(sx, sy, w, h, type);
        return;
    }
    glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
    dx = (GLint)rp[0];
    dy = (GLint)rp[1];
    /* (gl4es blits only from a texture: the drawable into the AUX texture) */
    if (type == GL_COLOR && METAL && x->drawaux && !x->readaux) {
        GLint ot = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &ot);
        glBindTexture(GL_TEXTURE_2D, x->auxtex[x->drawaux - 1]);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, sx, sy, w, h);
        glBindTexture(GL_TEXTURE_2D, (GLuint)ot);
    } else if (type == GL_COLOR)
        glBlitFramebufferEXT(sx, sy, sx + w, sy + h, dx, dy, dx + w, dy + h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    else if (type == GL_DEPTH && METAL && depdp_on()) { /* (glmetal.c gm_es_blit_depth: GLES copies the depth) */
        int gm_es_blit_depth(unsigned, int, int, int, int, int, int), gm_es_drawfb(void);
        int rfb;
        if (x->readaux)
            rfb = x->auxdep[x->readaux - 1] ? (int)x->auxfbo[x->readaux - 1] : -1;
        else {
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, main_fb(x));
            rfb = gm_es_drawfb();
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, x->auxfbo[x->drawaux - 1]);
        }
        if (rfb >= 0) gm_es_blit_depth((unsigned)rfb, sx, sy, w, h, dx, dy);
    } else if (type == GL_DEPTH && !METAL && !getenv("PPCX_AUX_NODEPTH"))
        glBlitFramebufferEXT(sx, sy, sx + w, sy + h, dx, dy, dx + w, dy + h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    {
        static int n[2];
        if (n[type == GL_COLOR]++ < 4)
            GLTR("[gl] CopyPixels %s %d,%d %dx%d -> %d,%d (read %s%d, draw %s%d)\n",
                type == GL_COLOR ? "colour" : "depth", sx, sy, w, h, dx, dy, x->readaux ? "AUX" : "drawable",
                x->readaux - 1, x->drawaux ? "AUX" : "drawable", x->drawaux - 1);
    }
}

static void h_glVertexPointer(cpu_t *c) {
    arr_set(A_VTX, (int)R(3), (int)R(4), (int)R(5), ga_of(R(6)));
}

static void h_glColorPointer(cpu_t *c) {
    arr_set(A_COL, (int)R(3), (int)R(4), (int)R(5), ga_of(R(6)));
}

static void h_glTexCoordPointer(cpu_t *c) {
    arr_set(A_TEX0 + t_cat, (int)R(3), (int)R(4), (int)R(5), ga_of(R(6)));
}

static void h_glNormalPointer(cpu_t *c) {
    arr_set(A_NRM, 3, (int)R(3), (int)R(4), ga_of(R(5)));
}

static void h_glSecondaryColorPointer(cpu_t *c) {
    arr_set(A_SCOL, (int)R(3), (int)R(4), (int)R(5), ga_of(R(6)));
}

static void h_glFogCoordPointer(cpu_t *c) {
    arr_set(A_FOG, 1, (int)R(3), (int)R(4), ga_of(R(5)));
}

static void h_glClientActiveTexture(cpu_t *c) {
    t_cat = (int)(R(3) - GL_TEXTURE0) & 7;
    glClientActiveTexture(R(3));
}

/* generic vertex attributes (GLSL; Core Animation draws with them): (index, size, type, normalized, stride, pointer) */
static void h_glVertexAttribPointer(cpu_t *c) {
    if (R(3) >= 16) {
        glVertexAttribPointer(R(3), (GLint)R(4), R(5), (GLboolean)R(6), (GLsizei)R(7), (const void *)(uintptr_t)R(8));
        return;
    }
    t_arr[A_ATTR0 + R(3)].norm = (int)(R(6) & 0xff);
    arr_set(A_ATTR0 + (int)R(3), (int)R(4), (int)R(5), (int)R(7), ga_of(R(8)));
}

static void h_glEnableVertexAttribArray(cpu_t *c) {
    if (R(3) < 16) t_arr[A_ATTR0 + R(3)].en = 1;
    glEnableVertexAttribArray(R(3));
}

static void h_glDisableVertexAttribArray(cpu_t *c) {
    if (R(3) < 16) t_arr[A_ATTR0 + R(3)].en = 0;
    glDisableVertexAttribArray(R(3));
}

/* Vertex array objects (APPLE_vertex_array_object): the client arrays above are part of a VAO's state, and the
   draws convert the bound one's. Zoo Tycoon 2 sets each model's arrays once in its own VAO and binds it to draw:
   with one set for all, every model was drawn from the last arrays set (shards across the screen in a zoo). */
typedef struct vao_s {
    u32 id;
    struct vao_s *next;
    arr_t a[NARR];
} vao_t;

static vao_t *g_vertex_arrays[256];
static pthread_mutex_t g_vao_mu = PTHREAD_MUTEX_INITIALIZER;

static vao_t *vao_find(u32 id, int make) {
    vao_t *v;
    for (v = g_vertex_arrays[id & 255]; v; v = v->next)
        if (v->id == id) return v;
    if (!make || !(v = calloc(1, sizeof *v))) return 0;
    v->id = id;
    v->next = g_vertex_arrays[id & 255];
    g_vertex_arrays[id & 255] = v;
    return v;
}

static void h_glBindVertexArrayAPPLE(cpu_t *c) {
    u32 id = R(3);
    vao_t *v;
    glBindVertexArrayAPPLE(id);
    if (ENV_ONCE("PPCX_NO_VAOARRAYS") || id == t_vao) return;
    pthread_mutex_lock(&g_vao_mu);
    if (t_vao) {
        if ((v = vao_find(t_vao, 1))) memcpy(v->a, t_arr, sizeof t_arr);
    } else
        memcpy(t_arr0, t_arr, sizeof t_arr);
    if (id) {
        v = vao_find(id, 1);
        if (v)
            memcpy(t_arr, v->a, sizeof t_arr);
        else
            memset(t_arr, 0, sizeof t_arr);
    } else
        memcpy(t_arr, t_arr0, sizeof t_arr);
    pthread_mutex_unlock(&g_vao_mu);
    t_vao = id;
}

static void h_glDeleteVertexArraysAPPLE(cpu_t *c) {
    int n = (int)R(3), i;
    GLuint *ids;
    if (n <= 0 || n > (1 << 20) || !R(4) || !(ids = malloc((size_t)n * sizeof *ids))) return;
    for (i = 0; i < n; i++) ids[i] = ld32(R(4) + 4 * (u32)i);
    pthread_mutex_lock(&g_vao_mu);
    for (i = 0; i < n; i++) {
        vao_t **pp = &g_vertex_arrays[ids[i] & 255];
        while (*pp && (*pp)->id != ids[i]) pp = &(*pp)->next;
        if (*pp) {
            vao_t *d = *pp;
            *pp = d->next;
            free(d);
        }
        /* (deleting the bound one binds 0) */
        if (ids[i] && ids[i] == t_vao) {
            memcpy(t_arr, t_arr0, sizeof t_arr);
            t_vao = 0;
        }
    }
    pthread_mutex_unlock(&g_vao_mu);
    glDeleteVertexArraysAPPLE(n, ids);
    free(ids);
}

static void h_glEnableClientState(cpu_t *c) {
    int k = arr_index(R(3));
    if (k >= 0) t_arr[k].en = 1;
    if (R(3) == 0x851D || R(3) == 0x8533) return;
    glEnableClientState(R(3));
}

static void h_glDisableClientState(cpu_t *c) {
    int k = arr_index(R(3));
    if (k >= 0) t_arr[k].en = 0;
    if (R(3) == 0x851D || R(3) == 0x8533) return;
    glDisableClientState(R(3));
}

static void h_gl_nop(cpu_t *c) {
    (void)c;
}

/* the current context was drawn into (gl_generic notes it for the calls that go through it) */
static void mark_drawn(void) {
    if (t_cur) t_cur->sdirty = t_cur->fsdirty = 1;
}

static void h_glCallLists(cpu_t *c) {
    GLsizei n = (GLsizei)R(3);
    GLenum ty = R(4);
    ga_t gp = ga_of(R(5));
    if (n <= 0 || !gp || !mem_mapped(gp, 1)) return;
    if (ty == GL_SHORT || ty == GL_UNSIGNED_SHORT) {
        u16 *b = malloc((size_t)n * 2);
        int i;
        if (!b) return;
        for (i = 0; i < n; i++) b[i] = ld16(gp + 2 * (u32)i);
        glCallLists(n, ty, b);
        free(b);
    } else if (ty == GL_INT || ty == GL_UNSIGNED_INT || ty == GL_FLOAT) {
        u32 *b = malloc((size_t)n * 4);
        int i;
        if (!b) return;
        for (i = 0; i < n; i++) b[i] = ld32(gp + 4 * (u32)i);
        glCallLists(n, ty, b);
        free(b);
    } else {
        glCallLists(n, ty, GPTR(gp));
    }
    mark_drawn();
}

/* glDrawArrays: the enabled arrays' vertices are taken from guest memory (swapped) and drawn. */
static void h_glDrawArrays(cpu_t *c) {
    GLint act = 0;
    u32 ro;
    if (gltr_draws()) GLTR("[gl] draw arrays mode %#llx first %lld count %lld\n", (u64)R(3), (u64)R(4), (u64)R(5));
    /* the first vertices, colors, texture coordinates (32-bit floats) */
    if (gltr_draws() && ENV_ONCE("PPCX_GLTRACE_VERTS")) {
        int k, i, q;
        static const int ks[3] = {A_VTX, A_COL, A_TEX0};
        for (k = 0; k < 3; k++) {
            arr_t *a = &t_arr[ks[k]];
            int st = a->stride ? a->stride : a->size * 4;
            if (a->en && a->type == GL_FLOAT && !a->vbo)
                for (i = 0; i < 4 && i < (int)R(5); i++) {
                    fprintf(stderr, "[gl]   %s %d:", k == 0 ? "vertex" : k == 1 ? "color" : "texcoord", i);
                    for (q = 0; q < a->size; q++) {
                        union {
                            u32 u;
                            float f;
                        } v;

                        v.u = __builtin_bswap32(*(u32 *)GPTR(a->ptr + (ga_t)(((int)R(4) + i) * st + q * 4)));
                        fprintf(stderr, " %g", v.f);
                    }
                    fprintf(stderr, "\n");
                }
        }
    }
    arrays_setup((int)R(4), (int)R(4) + (int)R(5) - 1);
    mark_drawn();
    ro = rect_pre(&act);
    glDrawArrays(R(3), (GLint)R(4), (GLsizei)R(5));
    rect_post(ro, act);
}

static void h_glArrayElement(cpu_t *c) {
    arrays_setup((int)R(3), (int)R(3));
    glArrayElement((GLint)R(3));
}

static void draw_elements_impl(GLenum mode, int cnt, GLenum type, ga_t ind, int range, u32 start, u32 end);

static void draw_elements(GLenum mode, int cnt, GLenum type, ga_t ind, int range, u32 start, u32 end) {
    GLint act = 0;
    u32 ro = rect_pre(&act);
    mark_drawn();
    draw_elements_impl(mode, cnt, type, ind, range, start, end);
    rect_post(ro, act);
}

/* glDrawElements and glDrawRangeElements: the indices swapped, the vertices from the lowest to the highest taken
   from guest memory, then drawn. range: start and end were given. */
static void draw_elements_impl(GLenum mode, int cnt, GLenum type, ga_t ind, int range, u32 start, u32 end) {
    GLint ebuf = 0;
    int isz = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4, i, lo = 0x7fffffff, hi = -1;
    u8 *ib;
    if (gltr_draws()) GLTR("[gl] draw elements mode %#x count %d type %#x at %08llx\n", mode, cnt, type, (u64)ind);
    if (gltr_draws() && ENV_ONCE("PPCX_GLTRACE_VERTS") && cnt <= 8 && type == GL_UNSIGNED_SHORT &&
        mem_mapped(ind, (u32)cnt * 2)) {
        /* (PPCX_GLTRACE_VERTS=1: small draws' float attributes, for debugging) */
        int k, j;
        for (j = 0; j < cnt; j++) {
            u32 v = ld16(ind + 2 * (u32)j);
            fprintf(stderr, "   v%u:", v);
            for (k = 0; k < NARR; k++) {
                arr_t *a = &t_arr[k];
                int s, q;
                ga_t p;
                if (!a->en || a->type != GL_FLOAT || a->vbo || !a->ptr) continue;
                s = a->stride ? a->stride : a->size * 4;
                p = a->ptr + v * (u32)s;
                if (!mem_mapped(p, (u32)a->size * 4)) continue;
                fprintf(stderr, " a%d(", k);
                for (q = 0; q < a->size; q++) {
                    u32 bits = ld32(p + 4 * (u32)q);
                    float f;
                    memcpy(&f, &bits, 4);
                    fprintf(stderr, "%s%g", q ? "," : "", f);
                }
                fprintf(stderr, ")");
            }
            fprintf(stderr, "\n");
        }
    }
    if (cnt <= 0) return;
    /* indices in a guest-memory buffer */
    if (buf_on()) {
        if (t_eab) {
            ga_t ba = buf_addr(t_eab);
            if (!ba) return;
            ind += ba;
        }
    } else
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &ebuf);
    if (ebuf || !ind || !mem_mapped(ind, (u32)(cnt * isz))) { /* indices in a buffer: the arrays' range is unknown */
        if (range)
            arrays_setup((int)start, (int)end);
        else
            arrays_setup(0, 0); /* (VBO-backed arrays need nothing) */
        if (range)
            glDrawRangeElements(mode, start, end, cnt, type, (const void *)(uintptr_t)ind);
        else
            glDrawElements(mode, cnt, type, (const void *)(uintptr_t)ind);
        return;
    }
    ib = (u8 *)scratch(NARR, (size_t)cnt * isz);
    if (!ib) return;
    for (i = 0; i < cnt; i++) {
        u32 v2;
        if (isz == 1)
            v2 = ld8(ind + (u32)i);
        else if (isz == 2) {
            v2 = ld16(ind + 2 * (u32)i);
            ((u16 *)ib)[i] = (u16)v2;
        } else {
            v2 = ld32(ind + 4 * (u32)i);
            ((u32 *)ib)[i] = v2;
        }
        if (isz == 1) ib[i] = (u8)v2;
        if ((int)v2 < lo) lo = (int)v2;
        if ((int)v2 > hi) hi = (int)v2;
    }
    {
        int k, any_vbo = 0, reb = 0;
        for (k = 0; k < NARR; k++)
            if (t_arr[k].en && t_arr[k].vbo) {
                any_vbo = 1;
                break;
            }
        if (!any_vbo && lo > 0 && hi >= lo) {
            reb = 1;
            if (isz == 1)
                for (i = 0; i < cnt; i++) ib[i] = (u8)(ib[i] - lo);
            else if (isz == 2)
                for (i = 0; i < cnt; i++) ((u16 *)ib)[i] = (u16)(((u16 *)ib)[i] - lo);
            else
                for (i = 0; i < cnt; i++) ((u32 *)ib)[i] -= (u32)lo;
        }
        arrays_setup_ex(lo, hi, reb);
        if (range)
            glDrawRangeElements(mode, reb ? 0 : (u32)lo, reb ? (u32)(hi - lo) : (u32)hi, cnt, type, ib);
        else
            glDrawElements(mode, cnt, type, ib);
    }
}

static void h_glDrawElements(cpu_t *c) {
    draw_elements(R(3), (int)R(4), R(5), ga_of(R(6)), 0, 0, 0);
}

static void h_glDrawRangeElements(cpu_t *c) {
    draw_elements(R(3), (int)R(6), R(7), ga_of(R(8)), 1, R(4), R(5));
}

/* (mode, const GLint *first, const GLsizei *count, n) / (mode, count, type, const void **indices, n): one draw each */
static void h_glMultiDrawArrays(cpu_t *c) {
    ga_t mode = ga_of(R(3)), f = ga_of(R(4)), k = ga_of(R(5));
    u32 n = R(6), i;
    if (!f || !k || (s32)n <= 0 || n > 1u << 20 || !mem_mapped(f, 4 * n) || !mem_mapped(k, 4 * n)) return;
    for (i = 0; i < n; i++) {
        R(3) = mode;
        R(4) = ld32(f + 4 * i);
        R(5) = ld32(k + 4 * i);
        if ((s32)R(5) > 0) h_glDrawArrays(c);
    }
}

static void h_glMultiDrawElements(cpu_t *c) {
    u32 mode = R(3);
    ga_t k = ga_of(R(4));
    u32 ty = R(5);
    ga_t ind = ga_of(R(6));
    u32 n = R(7), i;
    if (!k || !ind || (s32)n <= 0 || n > 1u << 20 || !mem_mapped(k, 4 * n) || !mem_mapped(ind, WSZ * n)) return;
    for (i = 0; i < n; i++) draw_elements(mode, (int)ld32(k + 4 * i), ty, ldp(ind + WSZ * i), 0, 0, 0);
}

/* (pname, void **): the client arrays' addresses, as the app gave them */
static void h_glGetPointerv(cpu_t *c) {
    u32 pn = R(3);
    ga_t out = ga_of(R(4));
    int k = pn == 0x808E   ? A_VTX
            : pn == 0x808F ? A_NRM
            : pn == 0x8090 ? A_COL
            : pn == 0x8092 ? A_TEX0 + t_cat
            : pn == 0x845D ? A_SCOL
            : pn == 0x8456 ? A_FOG
                           : -1;
    if (out && mem_mapped(out, WSZ)) stp(out, k >= 0 ? t_arr[k].ptr : 0);
}

static void h_glInterleavedArrays(cpu_t *c) { /* (format, stride, pointer): the common formats as separate arrays */
    GLenum f = R(3);
    int st = (int)R(4);
    ga_t p = ga_of(R(5));
    int tex = 0, col = 0, nrm = 0, ctype = GL_FLOAT, csz = 0, vsz = 3, off = 0, es;
    switch (f) {
    case GL_V2F: vsz = 2; break;
    case GL_V3F: break;
    case GL_C4UB_V2F:
        col = 4;
        ctype = GL_UNSIGNED_BYTE;
        vsz = 2;
        break;
    case GL_C4UB_V3F:
        col = 4;
        ctype = GL_UNSIGNED_BYTE;
        break;
    case GL_C3F_V3F: col = 3; break;
    case GL_N3F_V3F: nrm = 1; break;
    case GL_C4F_N3F_V3F:
        col = 4;
        nrm = 1;
        break;
    case GL_T2F_V3F: tex = 2; break;
    case GL_T4F_V4F:
        tex = 4;
        vsz = 4;
        break;
    case GL_T2F_C4UB_V3F:
        tex = 2;
        col = 4;
        ctype = GL_UNSIGNED_BYTE;
        break;
    case GL_T2F_C3F_V3F:
        tex = 2;
        col = 3;
        break;
    case GL_T2F_N3F_V3F:
        tex = 2;
        nrm = 1;
        break;
    case GL_T2F_C4F_N3F_V3F:
        tex = 2;
        col = 4;
        nrm = 1;
        break;
    case GL_T4F_C4F_N3F_V4F:
        tex = 4;
        col = 4;
        nrm = 1;
        vsz = 4;
        break;
    default: return;
    }
    csz = col ? (ctype == GL_UNSIGNED_BYTE ? 4 : col * 4) : 0;
    es = tex * 4 + csz + nrm * 12 + vsz * 4;
    if (!st) st = es;
    t_arr[A_TEX0 + t_cat].en = tex != 0;
    t_arr[A_COL].en = col != 0;
    t_arr[A_NRM].en = nrm != 0;
    t_arr[A_VTX].en = 1;
    if (tex) {
        arr_set(A_TEX0 + t_cat, tex, GL_FLOAT, st, p + (u32)off);
        off += tex * 4;
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    } else
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    if (col) {
        arr_set(A_COL, col, ctype, st, p + (u32)off);
        off += csz;
        glEnableClientState(GL_COLOR_ARRAY);
    } else
        glDisableClientState(GL_COLOR_ARRAY);
    if (nrm) {
        arr_set(A_NRM, 3, GL_FLOAT, st, p + (u32)off);
        off += 12;
        glEnableClientState(GL_NORMAL_ARRAY);
    } else
        glDisableClientState(GL_NORMAL_ARRAY);
    arr_set(A_VTX, vsz, GL_FLOAT, st, p + (u32)off);
    glEnableClientState(GL_VERTEX_ARRAY);
}

/* ---- CGL ---- */
static int cgl_attribs(ga_t ga, CGLPixelFormatAttribute *out, int max, int *offscreen) {
/* valued attributes (they carry a number after them) */
#define VALUED(t)                                                                                          \
    ((t) == 8 || (t) == 9 || (t) == 11 || (t) == 12 || (t) == 13 || (t) == 14 || (t) == 55 || (t) == 56 || \
        (t) == 70 || (t) == 84 || (t) == 96 || (t) == 99 || (t) == 7 || (t) == 89)
    int n = 0;
    u32 t;
    *offscreen = 0;
    for (; ga && (t = ld32(ga)) != 0 && n < max - 3; ga += 4) {
        u32 v = VALUED(t) ? ld32(ga + 4) : 0;
        /* kCGLPFAOffScreen: a framebuffer object here */
        if (t == 53) {
            *offscreen = 1;
            continue;
        }
        /* full screen, window, display mask, renderer ID, compliant, PBuffer, ... */
        if (t == 54 || t == 80 || t == 84 || t == 70 || t == 76 || t == 83 || t == 96) {
            if (VALUED(t)) ga += 4;
            continue;
        }
        out[n++] = (CGLPixelFormatAttribute)t;
        if (VALUED(t)) {
            out[n++] = (CGLPixelFormatAttribute)v;
            ga += 4;
        }
    }
    out[n] = 0;
    return n;
}

/* A native pixel format for the attributes at (n of them): accelerated even if the app didn't ask for that, else as
   it asked, else a plain one with depth and stencil. 0: none. */
static CGLPixelFormatObj choose_pf(CGLPixelFormatAttribute *at, int n) {
    CGLPixelFormatObj pf = 0;
    GLint np = 0;
    int i, acc = 0;
    /* 10.6 apps rarely asked for acceleration and got the GPU; here a format without kCGLPFAAccelerated
       may be the software renderer: asked for first (PPCX_GL_SOFT=1: as the app asks) */
    for (i = 0; i < n; i++)
        if (at[i] == kCGLPFAAccelerated || at[i] == kCGLPFARendererID) acc = 1;
    if (!acc && n < 120 && !getenv("PPCX_GL_SOFT")) {
        CGLPixelFormatAttribute b[128];
        memcpy(b, at, sizeof *at * (size_t)n);
        b[n] = kCGLPFAAccelerated;
        b[n + 1] = 0;
        if (CGLChoosePixelFormat(b, &pf, &np) == kCGLNoError && pf) return pf;
    }
    if (CGLChoosePixelFormat(at, &pf, &np) == kCGLNoError && pf) return pf;
    { /* fall back to a plain accelerated format */
        CGLPixelFormatAttribute d[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, kCGLPFADepthSize,
            24, kCGLPFAStencilSize, 8, 0};
        (void)n;
        if (CGLChoosePixelFormat(d, &pf, &np) == kCGLNoError && pf) return pf;
    }
    { /* no GPU (a VM): the same without acceleration */
        CGLPixelFormatAttribute d[] = {
            kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, kCGLPFADepthSize, 24, kCGLPFAStencilSize, 8, 0};
        CGLChoosePixelFormat(d, &pf, &np);
    }
    return pf;
}

static u32 pf_new(CGLPixelFormatObj n, int off) {
    int i;
    u32 g = handle_new();
    pthread_mutex_lock(&g_gl_lock);
    for (i = 0; i < NCTX && g_pixel_formats[i].g; i++);
    if (g && i < NCTX) {
        g_pixel_formats[i].n = n;
        g_pixel_formats[i].offscreen = off;
        g_pixel_formats[i].refs = 1;
        g_pixel_formats[i].g = g;
    }
    pthread_mutex_unlock(&g_gl_lock);
    if (!g || i == NCTX) {
        CGLReleasePixelFormat(n);
        return 0;
    }
    return g;
}

static void h_CGLChoosePixelFormat(cpu_t *c) { /* (attribs, CGLPixelFormatObj *, GLint *npix) */
    CGLPixelFormatAttribute at[128];
    int off, n = cgl_attribs(ga_of(R(3)), at, 128, &off);
    CGLPixelFormatObj pf = choose_pf(at, n);
    u32 g = pf ? pf_new(pf, off) : 0;
    if (R(4)) stp(R(4), g);
    if (R(5)) st32(R(5), g ? 1 : 0);
    GLTR("[cgl] ChoosePixelFormat (%d attributes, off screen %d) -> %08x\n", n, off, g);
    if (g_gltrace > 0) {
        int i;
        fprintf(stderr, "[cgl]   attributes:");
        for (i = 0; i < n; i++) fprintf(stderr, " %d", (int)at[i]);
        fprintf(stderr, "\n");
    }
    R(3) = g ? kCGLNoError : kCGLBadPixelFormat;
}

/* From 10.6 on a pixel format is counted, and CGLDestroyPixelFormat releases it. (Retain and release did nothing here:
   after 64 formats given back with CGLReleasePixelFormat no new one could be made.) */
static void h_CGLRetainPixelFormat(cpu_t *c) {
    glpf_t *p = pixel_format_of(R(3));
    if (p) p->refs++;
}

static void pf_release(glpf_t *p) {
    if (p && --p->refs <= 0) {
        CGLReleasePixelFormat(p->n);
        memset(p, 0, sizeof *p);
    }
}

static void h_CGLDestroyPixelFormat(cpu_t *c) {
    pf_release(pixel_format_of(R(3)));
    R(3) = 0;
}

static void h_CGLGetPixelFormatRetainCount(cpu_t *c) {
    glpf_t *p = pixel_format_of(R(3));
    R(3) = p ? (u32)p->refs : 0;
}

static void h_CGLDescribePixelFormat(cpu_t *c) { /* (pf, vs, attrib, GLint *value) */
    glpf_t *p = pixel_format_of(R(3));
    GLint v = 0;
    CGLError e;
    if (!p) {
        R(3) = kCGLBadPixelFormat;
        return;
    }
    if (R(5) == 53) {
        v = p->offscreen;
        e = 0;
    } else if (R(5) == 54) {
        v = !p->offscreen && !getenv("PPCX_NO_CGLFS");
        e = 0;
    } else
        e = CGLDescribePixelFormat(p->n, (GLint)R(4), (CGLPixelFormatAttribute)R(5), &v);
    if (!e && gl_soft_host()) {
        if (R(5) == 70 && SOFT_RID(v))
            v = 0x00022400;
        else if (R(5) == 73)
            v = 1;
    }
    if (R(6)) st32(R(6), (u32)v);
    R(3) = (u32)e;
}

/* ---- the guest's view of a CGL context ----
   struct _CGLContextObject { GLIContext rend; GLIFunctionDispatch disp; ... } is public, and CGLMacro users
   (QuartzCore's layers, IKImageBrowserView, GLU) call ctx->disp.fn(ctx->rend, args) directly. A context's
   handle is therefore a shadow object: rend = the handle itself, disp = one guest thunk per entry
   ("li r11,i; host call; blr"), +0xbf4 a zeroed private block (guest AGL reads it), +0xbf8 the stack
   pointer of the thread that made it current (libGL's _gll_cc check). */
#define NGLI6 ((u32)(sizeof g_gli_disp / sizeof g_gli_disp[0]))
#define NGLI5 ((u32)(sizeof g_gli_disp5 / sizeof g_gli_disp5[0]))
#define NGLI         \
    (guest_leopard() \
            ? NGLI5  \
            : NGLI6) /* (10.5's struct has 757 entries, its private block +0xbd8, the stack pointer +0xbdc) */
#define GLI_NAME(i) (guest_leopard() ? g_gli_disp5[i] : g_gli_disp[i])
#define CTX_PRIV (WSZ * (1 + NGLI))
#define CTX_STAK (WSZ * (2 + NGLI))
#define GLI_CALL (GL_BASE + 0xfffu)
static u32 g_gli_thunks;

static u32 shadow_new(void) {
    u32 o, i;
    if (!g_gli_thunks) {
        u32 t = (u32)mem_alloc(0, (NGLI * 12 + 0xfff) & ~0xfffu, MEM_LOW);
        if (!t) return 0;
        for (i = 0; i < NGLI; i++) {
            st32(t + 12 * i, 0x39600000u | i);
            st32(t + 12 * i + 4, 0x04000000u | GLI_CALL);
            st32(t + 12 * i + 8, 0x4e800020u);
        }
        g_gli_thunks = t;
    }
    if (!(o = (u32)mem_alloc(0, 0x3000, MEM_LOW))) return 0;
    stp(o, o);
    for (i = 0; i < NGLI; i++) stp(o + WSZ * (1 + i), g_gli_thunks + 12 * i);
    stp(o + CTX_PRIV, o + 0x2000);
    return o;
}

static int gl_spec_index(const char *nm);
static void gl_spec_run(cpu_t *c, u32 i);

static void gl_gli(cpu_t *c) { /* a dispatch entry: r11 = index, r3 = rend (the context handle) */
    static short idx[1024], isspec[1024];
    u32 i = c->gpr[11], k;
    reg_t save[8], sp = c->gpr[1];
    glctx_t *x = ctx_of(c->gpr[3]), *prev = t_cur;
    const char *nm = i < NGLI ? GLI_NAME(i) : 0;
    if (!nm || i >= 1024) {
        GLTR("[gli] dispatch entry %u has no gl function\n", i);
        c->gpr[3] = 0;
        return;
    }
    if (!idx[i]) {
        int spec = gl_spec_index(nm), found = -1;
        if (spec >= 0) {
            isspec[i] = 1;
            found = spec + 1;
        } else
            for (k = 0; k < NGLT; k++)
                if (!strcmp(g_glx_tab[k].name, nm)) {
                    found = (int)k + 1;
                    break;
                }
        /* (last: another thread may look at the same entry) */
        __atomic_store_n(&idx[i], (short)found, __ATOMIC_RELEASE);
    }
    if (idx[i] < 0) {
        GLTR("[gli] %s: no handler\n", nm);
        c->gpr[3] = 0;
        return;
    }
    if (x && x != t_cur)
        ctx_current(x);
    else
        prev = 0;
    if (x && !strcmp(nm, "glBegin")) {
        x->in_begin = 1;
        if (prev) x->gli_prev = prev;
    }
    /* drop rend: arguments shift down one register, and the parameter area is seen one word on */
    for (k = 0; k < 8; k++) save[k] = c->gpr[3 + k];
    for (k = 3; k < 10; k++) c->gpr[k] = save[k - 2];
    c->gpr[10] = ldl(ga_of(sp) + WSZ * 14);
    c->gpr[1] = sp + WSZ;
    if (isspec[i])
        gl_spec_run(c, (u32)idx[i] - 1);
    else
        gl_generic(c, (u32)idx[i] - 1);
    c->gpr[1] = sp;
    if (x && !strcmp(nm, "glEnd")) {
        glctx_t *gp = x->gli_prev ? x->gli_prev : prev;
        x->in_begin = 0;
        x->gli_prev = 0;
        if (gp && gp != t_cur) ctx_current(gp);
    } else if (prev && (!x || !x->in_begin))
        ctx_current(prev);
}

/* A new GL context with pixel format p that shares its objects with share; the guest's handle, or 0. cgl: a CGL
   context, with the function table that CGL macros call through. */
static u32 ctx_new(glpf_t *p, glctx_t *share, int cgl) {
    CGLContextObj n = 0;
    int i;
    u32 g;
    if (!p || CGLCreateContext(p->n, share ? share->n : 0, &n) != kCGLNoError || !n) return 0;
    pthread_mutex_lock(&g_gl_lock);
    for (i = 0; i < NCTX && g_contexts[i].g; i++);
    /* (two threads making contexts at once took the same slot) */
    if (i < NCTX) {
        memset(&g_contexts[i], 0, sizeof g_contexts[i]);
        g_contexts[i].g = SLOT_TAKEN;
    }
    pthread_mutex_unlock(&g_gl_lock);
    if (i == NCTX) {
        CGLDestroyContext(n);
        return 0;
    }
    if (!(g = cgl && !getenv("PPCX_NO_GLISHADOW") ? shadow_new() : handle_new())) {
        CGLDestroyContext(n);
        g_contexts[i].g = 0;
        return 0;
    }
    g_contexts[i].n = n;
    g_contexts[i].pf = p->n;
    g_contexts[i].dev = p->dev;
    g_contexts[i].gen = __sync_add_and_fetch(&g_ctxgen, 1);
    if (METAL && !(g_contexts[i].gm = gm_ctx_new(share ? share->gm : 0))) {
        CGLDestroyContext(n);
        memset(&g_contexts[i], 0, sizeof g_contexts[i]);
        return 0;
    }
    p->refs++; /* (a context keeps its pixel format: programs give theirs back and ask the context for it) */
    g_contexts[i].g = g;
    return g;
}

static void h_CGLCreateContext(cpu_t *c) { /* (pf, share, CGLContextObj *) */
    u32 g = ctx_new(pixel_format_of(R(3)), ctx_of(R(4)), 1);
    {
        glctx_t *x = g ? ctx_of(g) : 0;
        if (x) x->refs = 1;
    }
    if (R(5)) stp(R(5), g);
    GLTR("[cgl] CreateContext -> %08x\n", g);
    R(3) = g ? kCGLNoError : kCGLBadContext;
}

/* the full-screen window goes with its drawable (it stayed above the
   shield, black, after Keynote's slideshow ended) */
static void fs_dispose(cpu_t *c, glctx_t *x) {
    static u32 fdisp;
    ga_t a[1];
    if (!x) return;
    if (x->fswid) {
        extern u32 cgs_release_window(ga_t);
        cgs_release_window(x->fswid);
        GLTR("[cgl] direct full-screen window %llu released\n", (u64)x->fswid);
        x->fswid = 0;
    }
    if (!x->fswin) return;
    if (!fdisp) fdisp = guest_sym("HIToolbox", "_DisposeWindow");
    if (fdisp && c) {
        a[0] = x->fswin;
        guest_call(c, fdisp, 1, a);
    }
    GLTR("[agl] full-screen window %08llx disposed\n", (u64)x->fswin);
    x->fswin = 0;
}

static glpf_t *pixel_format_of_ctx(const glctx_t *x) {
    int i;
    for (i = 0; x && i < NCTX; i++)
        if (g_pixel_formats[i].g && g_pixel_formats[i].n == x->pf) return &g_pixel_formats[i];
    return 0;
}

static void ctx_destroy(glctx_t *x) {
    if (!x) return;
    x->released = 2; /* (being destroyed: not again from ctx_current) */
    if (t_cur == x) ctx_current(0);
    if (x->gm) gm_ctx_free(x->gm);
    {
        void pb_unlink_ctx(glctx_t *);
        pb_unlink_ctx(x);
    }
    CGLDestroyContext(x->n);
    pf_release(pixel_format_of_ctx(x));
    {
        void dp_forget(const glctx_t *);
        dp_forget(x);
    }
    gfbo_forget_ctx(x);
    free(x->acc);
    free(x->under);
    free(x->shown);
    memset(x, 0, sizeof *x);
}

static void h_CGLDestroyContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    fs_dispose(c, x);
    ctx_destroy(x);
    R(3) = 0;
}

/* The guest's own notion of the current context: CGLMacro-style guest code
   (libGLU, GLUT's gluPerspective) reads libGL's _gll_cc cache - a context whose +0xbf8 holds the stack
   pointer of the thread that last used it - and falls back to pthread_getspecific(30). Never set while
   libGL's calls are answered here: Fractal Explorer read 0->0xbf8 in libGLU at launch. */
static void guest_current(cpu_t *c, glctx_t *x) {
    static u32 gllcc, setspec;
    static int looked;
    u32 g = x ? x->g : 0;
    ga_t a[2];
    if (getenv("PPCX_NO_GLLCC")) return;
    if (!looked) {
        looked = 1;
        gllcc = guest_sym("libGL.dylib", "_gll_cc");
        setspec = guest_sym("libSystem.B.dylib", "_pthread_setspecific");
        GLTR("[cgl] guest _gll_cc at %08x, pthread_setspecific %08x\n", gllcc, setspec);
    }
    if (g && !mem_mapped(g + CTX_STAK, WSZ)) return; /* (a plain handle, no shadow object) */
    if (setspec) {
        a[0] = 30;
        a[1] = g;
        guest_call(c, setspec, 2, a);
    }
    if (g) stl(g + CTX_STAK, c->gpr[1]);
    if (gllcc && mem_mapped(gllcc, WSZ)) stp(gllcc, g);
}

static void h_CGLSetCurrentContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (R(3) && !x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (t_cur && t_cur != x && t_cur->stex) stex_copy(t_cur);
    ctx_current(x);
    guest_current(c, x);
    R(3) = 0;
}

static void h_CGLGetCurrentContext(cpu_t *c) {
    R(3) = t_cur ? t_cur->g : 0;
}

static void h_CGLSetOffScreen(cpu_t *c) { /* (ctx, w, h, rowbytes, base) */
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    x->ow = R(4);
    x->oh = R(5);
    x->orb = R(6);
    x->obase = ga_of(R(7));
    x->pb = 0;
    GLTR("[cgl] SetOffScreen %ux%u rowbytes %u at %08llx\n", x->ow, x->oh, x->orb, (u64)x->obase);
    if (t_cur == x) off_fbo(x);
    R(3) = 0;
}

static void h_CGLGetOffScreen(cpu_t *c) { /* (ctx, w*, h*, rowbytes*, base*) */
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (R(4)) st32(R(4), x->ow);
    if (R(5)) st32(R(5), x->oh);
    if (R(6)) st32(R(6), x->orb);
    if (R(7)) stp(R(7), x->obase);
    R(3) = 0;
}

/* ---- pbuffers (GL_APPLE_pixel_buffer): a context set to one draws into an off-screen drawable of its size (the
   context's own framebuffer, as for CGLSetOffScreen, with nothing read back); CGLTexImagePBuffer copies what the
   last context drawn into it holds into the texture bound in another. iWork's 3D charts (SFC3DOffscreenPBufferContext)
   asserted "could not create pbuffer" and stayed blank. PPCX_NO_PBUFFER=1: creation fails, as without the extension. */
typedef struct {
    u32 g;
    int w, h;
    u32 target, ifmt;
    int maxlev, refs;
    glctx_t *owner;
} glpb_t;

#define NPB 32
static glpb_t g_pbuffers[NPB];

static glpb_t *pbuffer_of(u32 g) {
    int i;
    if (!g) return 0;
    for (i = 0; i < NPB; i++)
        if (g_pbuffers[i].g == g) return &g_pbuffers[i];
    return 0;
}

static u32 pb_create(int w, int h, u32 target, u32 ifmt, int maxlev) {
    int i;
    u32 g;
    if (getenv("PPCX_NO_PBUFFER") || w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0;
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_RECTANGLE_EXT && target != GL_TEXTURE_CUBE_MAP) return 0;
    pthread_mutex_lock(&g_gl_lock);
    for (i = 0; i < NPB && g_pbuffers[i].g; i++);
    if (i < NPB) g_pbuffers[i].g = SLOT_TAKEN;
    pthread_mutex_unlock(&g_gl_lock);
    if (i == NPB) return 0;
    if (!(g = handle_new())) {
        g_pbuffers[i].g = 0;
        return 0;
    }
    g_pbuffers[i].w = w;
    g_pbuffers[i].h = h;
    g_pbuffers[i].target = target;
    g_pbuffers[i].ifmt = ifmt;
    g_pbuffers[i].maxlev = maxlev;
    g_pbuffers[i].refs = 1;
    g_pbuffers[i].owner = 0;
    g_pbuffers[i].g = g;
    GLTR("[cgl] pbuffer %08x: %dx%d target %#x format %#x\n", g, w, h, target, ifmt);
    return g;
}

static void pb_drop(glpb_t *p) {
    int i;
    if (!p || --p->refs > 0) return;
    for (i = 0; i < NCTX; i++)
        if (g_contexts[i].g && g_contexts[i].pb == p->g) g_contexts[i].pb = 0;
    memset(p, 0, sizeof *p);
}

/* (width, height, target, internalFormat, max_level, CGLPBufferObj *) */
static void h_CGLCreatePBuffer(cpu_t *c) {
    u32 g = pb_create((int)R(3), (int)R(4), R(5), R(6), (int)R(7));
    if (R(8)) stp(R(8), g);
    R(3) = g ? kCGLNoError : kCGLBadValue;
}

static void h_CGLDestroyPBuffer(cpu_t *c) {
    glpb_t *p = pbuffer_of(R(3));
    if (!p) {
        R(3) = kCGLBadAddress;
        return;
    }
    p->refs = 1;
    pb_drop(p);
    R(3) = 0;
}

static void h_CGLRetainPBuffer(cpu_t *c) {
    glpb_t *p = pbuffer_of(R(3));
    if (p) p->refs++;
}

static void h_CGLReleasePBuffer(cpu_t *c) {
    pb_drop(pbuffer_of(R(3)));
}

static void h_CGLGetPBufferRetainCount(cpu_t *c) {
    glpb_t *p = pbuffer_of(R(3));
    R(3) = p ? (u32)p->refs : 0;
}

static void h_CGLDescribePBuffer(cpu_t *c) { /* (obj, width*, height*, target*, internalFormat*, mipmap*) */
    glpb_t *p = pbuffer_of(R(3));
    if (!p) {
        R(3) = kCGLBadAddress;
        return;
    }
    if (R(4)) st32(R(4), (u32)p->w);
    if (R(5)) st32(R(5), (u32)p->h);
    if (R(6)) st32(R(6), p->target);
    if (R(7)) st32(R(7), p->ifmt);
    if (R(8)) st32(R(8), (u32)p->maxlev);
    R(3) = 0;
}

static int pb_set(glctx_t *x, glpb_t *p) {
    if (!x || !p) return 0;
    x->obase = 0;
    x->dwid = 0;
    x->dport = 0;
    x->dsid = 0;
    x->pb = p->g;
    x->ow = (u32)p->w;
    x->oh = (u32)p->h;
    x->orb = 0;
    p->owner = x;
    GLTR("[cgl] context %08x draws into pbuffer %08x (%dx%d)\n", x->g, p->g, p->w, p->h);
    if (t_cur == x) {
        off_fbo(x);
        glViewport(0, 0, p->w, p->h);
        if (getenv("PPCX_GLERRLOG")) {
            GLenum er = glGetError();
            if (er) fprintf(stderr, "[glerr] set pbuffer %08x: %#x\n", x->g, er);
        }
    } else
        x->fsvp = 1; /* (its viewport takes the pbuffer's size when next made current) */
    return 1;
}

static void h_CGLSetPBuffer(cpu_t *c) { /* (ctx, pbuffer, face, level, screen) */
    glctx_t *x = ctx_of(R(3));
    glpb_t *p = pbuffer_of(R(4));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (!p) {
        R(3) = kCGLBadAddress;
        return;
    }
    pb_set(x, p);
    R(3) = 0;
}

static void h_CGLGetPBuffer(cpu_t *c) { /* (ctx, pbuffer*, face*, level*, screen*) */
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (R(4)) stp(R(4), x->pb);
    if (R(5)) st32(R(5), 0);
    if (R(6)) st32(R(6), 0);
    if (R(7)) st32(R(7), 0);
    R(3) = 0;
}

static void pb_link(glctx_t *x, glpb_t *p);

static int pb_teximage(glctx_t *x, glpb_t *p) { /* the pbuffer's pixels into the texture bound to its target in x */
    glctx_t *o, *prev = t_cur;
    u8 *buf;
    int ok = 0;
    if (!x || !p || !(o = p->owner) || !o->g) return 0;
    if (!(buf = malloc((size_t)p->w * (size_t)p->h * 4))) return 0;
    if (o != t_cur) ctx_current(o);
    if (METAL && !gm_is_bound(o->gm)) { /* (could not be made current here: in use on another thread) */
        GLTR("[cgl] pbuffer %08x: its context %08x could not be made current\n", p->g, o->g);
        if (prev != t_cur) ctx_current(prev);
        free(buf);
        return 0;
    }
    { /* the app's own pack state (a row length, a pixel pack buffer bound) set aside for the read */
        GLint al = 4, fb = 0, rl = 0, sr = 0, sp = 0, pbo = 0;
        glGetIntegerv(GL_PACK_ALIGNMENT, &al);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fb);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &rl);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &sr);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &sp);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
        if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        if (o->fbo && (GLuint)fb != o->fbo) glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, o->fbo);
        glReadPixels(0, 0, p->w, p->h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        if (o->fbo && (GLuint)fb != o->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)fb);
        glPixelStorei(GL_PACK_ALIGNMENT, al);
        glPixelStorei(GL_PACK_ROW_LENGTH, rl);
        glPixelStorei(GL_PACK_SKIP_ROWS, sr);
        glPixelStorei(GL_PACK_SKIP_PIXELS, sp);
        if (!METAL) glPixelStorei(GL_PACK_SWAP_BYTES, 1);
        if (pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
    }
    if (x != t_cur) ctx_current(x);
    if (METAL && !gm_is_bound(x->gm)) {
        if (prev != t_cur) ctx_current(prev);
        free(buf);
        return 0;
    }
    {
        GLint ua = 4;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &ua);
        GLint pbo = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
        if (pbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        /* the app's unpack state set aside too: with its client storage on (Keynote's), the texture kept
           pointing at our buffer, freed after - the chart came out white */
        GLint url = 0, usr = 0, usp = 0, ucs = 0;
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &url);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &usr);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &usp);
        if (!METAL) {
            glGetIntegerv(GL_UNPACK_CLIENT_STORAGE_APPLE, &ucs);
            glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
            if (ucs) glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, 0);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        while (glGetError()); /* (errors the app left are not ours to report) */
        glTexImage2D(p->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : p->target, 0,
            p->ifmt == GL_RGB ? GL_RGB : GL_RGBA, p->w, p->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        ok = glGetError() == GL_NO_ERROR;
        glPixelStorei(GL_UNPACK_ALIGNMENT, ua);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, url);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, usr);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, usp);
        if (!METAL) {
            glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
            if (ucs) glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, 1);
        }
        if (pbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)pbo);
        pb_link(x, p);
    }
    if (prev != t_cur) ctx_current(prev);
    if (g_gltrace > 0) {
        size_t q, nz = 0, wh = 0, al = 0, n = (size_t)p->w * (size_t)p->h;
        for (q = 0; q < n; q++) {
            if (buf[4 * q] | buf[4 * q + 1] | buf[4 * q + 2]) nz++;
            if ((buf[4 * q] & buf[4 * q + 1] & buf[4 * q + 2]) == 0xff) wh++;
            if (buf[4 * q + 3]) al++;
        }
        fprintf(stderr,
            "[cgl] pbuffer %08x (%zu lit, %zu white, %zu with alpha of %zu) into a texture of context %08x -> %d\n",
            p->g, nz, wh, al, n, x->g, ok);
    }
    free(buf);
    return ok;
}

/* A texture given a pbuffer stays tied to it as on 10.6: iWork's charts take the texture before the pbuffer is drawn
   into (its scene, then its blur), and the copy made then was empty. Re-copied when the texture is next bound after
   the pbuffer was drawn into. PPCX_PB_NOLINK=1: copied once. */
typedef struct {
    glctx_t *x;
    u32 tex, target;
    u32 pbg;
    unsigned seen;
} pblink_t;

static pblink_t g_pblink[64];

static u32 tex_binding(u32 target) {
    GLint b = 0;
    GLenum q = target == GL_TEXTURE_RECTANGLE_EXT ? GL_TEXTURE_BINDING_RECTANGLE_EXT
               : target == GL_TEXTURE_CUBE_MAP    ? GL_TEXTURE_BINDING_CUBE_MAP
                                                  : GL_TEXTURE_BINDING_2D;
    glGetIntegerv(q, &b);
    return (u32)b;
}

/* Notes that the texture bound now in context x shows pbuffer p. */
static void pb_link(glctx_t *x, glpb_t *p) {
    int i, k = -1;
    u32 tex;
    if (getenv("PPCX_PB_NOLINK") || !p->owner) return;
    tex = tex_binding(p->target);
    for (i = 0; i < g_npblink; i++)
        if (g_pblink[i].x == x && g_pblink[i].tex == tex && g_pblink[i].target == p->target) {
            k = i;
            break;
        }
    if (k < 0) {
        for (i = 0; i < g_npblink; i++)
            if (!g_pblink[i].x) {
                k = i;
                break;
            }
    }
    if (k < 0) {
        if (g_npblink >= 64) return;
        k = g_npblink++;
    }
    g_pblink[k].x = x;
    g_pblink[k].tex = tex;
    g_pblink[k].target = p->target;
    g_pblink[k].pbg = p->g;
    g_pblink[k].seen = p->owner->pbseq;
    GLTR("[cgl] texture %u (target %#x) of context %08x tied to pbuffer %08x (drawn by %08x, seq %u)\n", tex, p->target,
        x->g, p->g, p->owner->g, p->owner->pbseq);
}

/* (a context going: its ties, and the pbuffers it drew into lose their drawer) */
void pb_unlink_ctx(glctx_t *x) {
    int i;
    for (i = 0; i < g_npblink; i++)
        if (g_pblink[i].x == x) g_pblink[i].x = 0;
    for (i = 0; i < NPB; i++)
        if (g_pbuffers[i].g && g_pbuffers[i].owner == x) g_pbuffers[i].owner = 0;
}

static void pb_refresh(glctx_t *x, u32 target, u32 tex) {
    int i;
    glpb_t *p;
    for (i = 0; i < g_npblink; i++) {
        pblink_t *l = &g_pblink[i];
        if (l->x != x || l->tex != tex || l->target != target || !tex) continue;
        if (!(p = pbuffer_of(l->pbg)) || !p->owner || !p->owner->g) {
            l->x = 0;
            continue;
        }
        if (p->owner->pbseq == l->seen || p->owner == x) continue;
        GLTR("[cgl] texture %u of context %08x: pbuffer %08x drawn since (seq %u -> %u), copied again\n", tex, x->g,
            p->g, l->seen, p->owner->pbseq);
        pb_teximage(x, p);
    }
}

/* the stale tied textures bound now in x (any unit is not looked at: the active one) */
static void pb_refresh_bound(glctx_t *x) {
    int i;
    glpb_t *p;
    for (i = 0; i < g_npblink; i++) {
        pblink_t *l = &g_pblink[i];
        if (l->x != x || !(p = pbuffer_of(l->pbg)) || !p->owner || p->owner == x || p->owner->pbseq == l->seen)
            continue;
        if (tex_binding(l->target) != l->tex) continue;
        GLTR("[cgl] texture %u of context %08x (bound at a draw): pbuffer %08x drawn since, copied again\n", l->tex,
            x->g, p->g);
        pb_teximage(x, p);
    }
}

extern int iosurf_gl_info(ga_t ref, int *w, int *h, int *bpr, void **host_px);
extern int iosurf_gl_info_by_id(u32 id, ga_t *out_ref, int *w, int *h, int *bpr, void **host_px);
extern int iosurf_gl_bind(ga_t ref, void *ctx, u32 tex, u32 target, void **out_wctx, u32 *out_wtex, u32 *out_wtarget);

/* Context x drew into textures that are IOSurfaces: their pixels are read back to the surfaces' memory, where other
   contexts and the guest find them. */
static void iosurf_flush_writer(glctx_t *x) {
    u32 wtex = 0, wtarget = 0;
    int w = 0, h = 0;
    void *host_px = NULL;
    if (!x || t_cur != x) return;
    for (int idx = 0; (idx = iosurf_gl_writer_info(x, idx, &wtex, &wtarget, &w, &h, &host_px)) >= 0; idx++) {
        GLint old_fb = 0, old_pack_al = 4, old_pack_rl = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &old_fb);
        glGetIntegerv(GL_PACK_ALIGNMENT, &old_pack_al);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &old_pack_rl);
        GLuint tmp_fb = 0;
        glGenFramebuffersEXT(1, &tmp_fb);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, tmp_fb);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, (GLenum)wtarget, (GLuint)wtex, 0);
        if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT) {
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            iosurf_gl_lock_px();
            glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, host_px);
            iosurf_gl_unlock_px();
            static int logged;
            if (logged++ < 8) {
                u32 *p = (u32 *)host_px;
                int lit = 0;
                for (int i = 0; i < w * h; i += 17)
                    if ((p[i] & 0x00ffffffu) != 0) lit++;
                GLTR("[iosurf] flush_writer #%d ctx=%08x tex=%u %dx%d lit_sample=%d\n", logged, x->g, wtex, w, h, lit);
            }
        }
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)old_fb);
        glDeleteFramebuffersEXT(1, &tmp_fb);
        glPixelStorei(GL_PACK_ALIGNMENT, old_pack_al);
        glPixelStorei(GL_PACK_ROW_LENGTH, old_pack_rl);
    }
}

static void h_CGLTexImageIOSurface2D(cpu_t *c) { /* (ctx, target, ifmt, w, h, fmt, type, ioSurface, plane) */
    glctx_t *x = ctx_of(R(3));
    GLenum target = R(4), ifmt = R(5), fmt = R(8), type = R(9);
    GLsizei w = (GLsizei)R(6), h = (GLsizei)R(7);
    ga_t sref = ga_of(R(10));
    int sw = 0, sh = 0, bpr = 0;
    void *host_px = NULL;
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (!iosurf_gl_info(sref, &sw, &sh, &bpr, &host_px) || !host_px) {
        R(3) = kCGLBadAddress;
        return;
    }
    if (w <= 0) w = sw;
    if (h <= 0) h = sh;
    glctx_t *prev = t_cur;
    if (prev != x) ctx_current(x);
    GLenum q = (target == GL_TEXTURE_RECTANGLE_EXT) ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D;
    GLint tex = 0;
    glGetIntegerv(q, &tex);
    void *wctx = NULL;
    u32 wtex = 0, wtarget = 0;
    int is_reader = iosurf_gl_bind(sref, x, (u32)tex, target, &wctx, &wtex, &wtarget);
    GLint old_al = 4, old_rl = 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &old_al);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &old_rl);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    iosurf_gl_lock_px();
    glTexImage2D(target, 0, (GLint)ifmt, w, h, 0, fmt, type, host_px);
    iosurf_gl_unlock_px();
    glPixelStorei(GL_UNPACK_ALIGNMENT, old_al);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, old_rl);
    GLTR("[cgl] TexImageIOSurface2D ctx=%08x tex=%d %dx%d surf=%08llx reader=%d\n", x->g, tex, w, h, (u64)sref,
        is_reader);
    if (prev != x) ctx_current(prev);
    R(3) = 0;
}

static void h_CGLTexImagePBuffer(cpu_t *c) { /* (ctx, pbuffer, source) */
    glctx_t *x = ctx_of(R(3));
    glpb_t *p = pbuffer_of(R(4));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (!p) {
        R(3) = kCGLBadAddress;
        return;
    }
    R(3) = pb_teximage(x, p) || !p->owner ? 0 : kCGLBadState;
}

/* AGL's: the same, GLboolean results */
/* (width, height, target, internalFormat, long max_level, AGLPbuffer *) */
static void h_aglCreatePBuffer(cpu_t *c) {
    u32 g = pb_create((int)R(3), (int)R(4), R(5), R(6), (int)R(7));
    if (R(8)) stp(R(8), g);
    R(3) = g ? 1 : 0;
}

static void h_aglDestroyPBuffer(cpu_t *c) {
    glpb_t *p = pbuffer_of(R(3));
    if (p) {
        p->refs = 1;
        pb_drop(p);
    }
    R(3) = p ? 1 : 0;
}

static void h_aglDescribePBuffer(cpu_t *c) {
    h_CGLDescribePBuffer(c);
    R(3) = R(3) == 0 ? 1 : 0;
}

static void h_aglSetPBuffer(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    R(3) = pb_set(x, pbuffer_of(R(4))) ? 1 : 0;
}

static void h_aglGetPBuffer(cpu_t *c) {
    h_CGLGetPBuffer(c);
    R(3) = R(3) == 0 ? 1 : 0;
}

static void h_aglTexImagePBuffer(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    glpb_t *p = pbuffer_of(R(4));
    R(3) = (x && p && (pb_teximage(x, p) || !p->owner)) ? 1 : 0;
}

static void swap_log(void);

/* CGLFlushDrawable: the picture is finished: shown in its window, or put into the off-screen buffer. */
static void h_CGLFlushDrawable(cpu_t *c) {
    e2e_gl_swap();
    glctx_t *x = ctx_of(R(3));
    swap_log();
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (x->obase || x->dwid) {
        glctx_t *prev = t_cur;
        GLTR("[cgl] flush %08x (current %08x) fbo %u mdraw %d\n", x->g, t_cur ? t_cur->g : 0, x->fbo, x->mdraw != 0);
        if (ENV_ONCE("PPCX_GLFLUSHBT")) { /* who flushed: the guest's back chain */
            extern const char *sys_where(u32, char *, size_t);
            ga_t sp = ga_of(c->gpr[1]);
            u32 k, a = (u32)c->lr;
            char wh[256];
            fprintf(stderr, "[cgl]   from %08x %s\n", a, sys_where(a, wh, sizeof wh));
            for (k = 0; k < 16 && sp && mem_mapped(sp, 3 * WSZ); k++) {
                sp = ldp(sp);
                if (!sp || !mem_mapped(sp + 2 * WSZ, WSZ)) break;
                a = ldp(sp + 2 * WSZ);
                fprintf(stderr, "[cgl]   %08x %s\n", a, sys_where(a, wh, sizeof wh));
            }
        }
        /* (flushed while current on no thread, or another one) */
        if (t_cur != x && x->g && !ENV_ONCE("PPCX_NO_FLUSHOTHER")) {
            ctx_current(x);
            if (METAL && !gm_is_bound(x->gm)) {
                GLTR("[cgl] flush %08x: could not be made current\n", x->g);
                if (prev != t_cur) ctx_current(prev);
                x->swaps++;
                R(3) = 0;
                return;
            }
        }
        if (t_cur == x) {
            glFlush();
            g_rbwhy = "cglflush";
            off_readback(x);
            if (x->stex) stex_copy(x);
        }
        if (prev != t_cur) ctx_current(prev);
        x->swaps++;
        R(3) = 0;
        return;
    }
    if (METAL) {
        if (t_cur == x) glFlush();
        R(3) = 0;
        return;
    }
    R(3) = (u32)CGLFlushDrawable(x->n);
}

int cgs_surface_rect(ga_t wid, u32 sid, int *dx, int *dy, int *w, int *h);

static void surf_apply(glctx_t *x) {
    int dx, dy, w, h;
    if (!x->dsid || cgs_surface_rect(x->dwid, x->dsid, &dx, &dy, &w, &h)) return;
    if (dx == x->dx && dy == x->dy && (u32)w == x->ow && (u32)h == x->oh) return;
    x->dx = dx;
    x->dy = dy;
    x->ow = (u32)(w > 0 ? w : 1);
    x->oh = (u32)(h > 0 ? h : 1);
    GLTR("[cgl] surface %llu of window %llu: GL area %ux%u at %d,%d\n", (u64)x->dsid, (u64)x->dwid, x->ow, x->oh, x->dx,
        x->dy);
}

void gl_surface_moved(ga_t wid, u32 sid) { /* the window server changed a surface's bounds */
    int i;
    for (i = 0; i < NCTX; i++)
        if (g_contexts[i].g && g_contexts[i].dwid == wid && g_contexts[i].dsid == sid) {
            surf_apply(&g_contexts[i]);
            /* (other threads' contexts resize when next made current) */
            if (t_cur == &g_contexts[i]) off_fbo(&g_contexts[i]);
        }
}

static void h_CGLSetSurface(cpu_t *c) { /* (ctx, cid, wid, sid) */
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    x->dport = 0;
    x->dwid = ga_of(R(5));
    x->dsid = ga_of(R(6));
    x->obase = 0;
    x->pb = 0;
    if (x->dsid)
        surf_apply(x);
    else
        x->dwid = 0;
    first_viewport(x);
    {
        GLint v = 0;
        CGLDescribePixelFormat(x->pf, 0, kCGLPFADoubleBuffer, &v);
        x->dbl = v != 0;
    }
    if (t_cur == x) off_fbo(x);
    R(3) = 0;
}

static void h_CGLGetSurface(cpu_t *c) { /* (ctx, cid *, wid *, sid *) */
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (R(4)) st32(R(4), 0);
    if (R(5)) st32(R(5), x->dsid ? x->dwid : 0);
    if (R(6)) st32(R(6), x->dsid);
    R(3) = 0;
}

static void h_CGLClearDrawable(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (x) {
        fs_dispose(c, x);
        x->obase = 0;
        x->dwid = x->dsid = 0;
        x->pb = 0;
        R(3) = 0;
    } else
        R(3) = kCGLBadContext;
}

static void stex_bind(glctx_t *d, glctx_t *s, GLenum target, GLenum ifmt);

static void h_CGLSetParameter(cpu_t *c) { /* (ctx, pname, const GLint *) */
    glctx_t *x = ctx_of(R(3));
    GLint v[4] = {0};
    int i;
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    /* AppKit's NSOpenGLContext, a pointer: [NSOpenGLContext currentContext] */
    if (R(4) == 1236 && mem_mapped(R(5), WSZ)) {
        x->nsctx = ldl(R(5));
        R(3) = 0;
        return;
    }
    if (R(4) == 910 && R(5) && mem_mapped(R(5), 32)) {
        /* QuartzCore CARenderOGL (CA::OGL::CGLContext::update_surface) binds an IOSurface to the current texture via
           CGLSetParameter(ctx, 910, { iosurface_id, target, ifmt, width, height, fmt, type, plane }). */
        u32 sid = ld32(R(5)), target = ld32(R(5) + 4), ifmt = ld32(R(5) + 8);
        GLsizei w = (GLsizei)ld32(R(5) + 12), h = (GLsizei)ld32(R(5) + 16);
        (void)ld32(R(5) + 20);
        (void)ld32(R(5) + 24);
        ga_t sref = 0;
        int sw = 0, sh = 0, bpr = 0;
        void *host_px = NULL;
        if (!iosurf_gl_info_by_id(sid, &sref, &sw, &sh, &bpr, &host_px) || !host_px) {
            R(3) = kCGLBadDrawable;
            return;
        }
        if (w <= 0) w = sw;
        if (h <= 0) h = sh;
        glctx_t *prev = t_cur;
        if (prev != x) ctx_current(x);
        GLenum q = (target == GL_TEXTURE_RECTANGLE_EXT) ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D;
        GLint tex = 0;
        glGetIntegerv(q, &tex);
        void *wctx = NULL;
        u32 wtex = 0, wtarget = 0;
        iosurf_gl_bind(sref, x, (u32)tex, target, &wctx, &wtex, &wtarget);
        GLint old_al = 4, old_rl = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &old_al);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &old_rl);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        iosurf_gl_lock_px();
        glTexImage2D(target, 0, (GLint)ifmt, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, host_px);
        iosurf_gl_unlock_px();
        glPixelStorei(GL_UNPACK_ALIGNMENT, old_al);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, old_rl);
        GLTR("[cgl] SetParam(910) IOSurface id=%u ctx=%08x tex=%d %dx%d target=%#x\n", sid, x->g, tex, w, h, target);
        if (prev != x) ctx_current(prev);
        R(3) = 0;
        return;
    }
    if (R(4) == 999 && R(5) && mem_mapped(R(5), 12) && !getenv("PPCX_NO_CGLSTEX")) {
        /* the private surface texture parameter: { surface id, target, internal format, width, height, type }, from
           -[NSOpenGLContext createTexture:fromView:internalFormat:] (Keynote's 3D charts: the canvas shows the chart's
           offscreen window through it). The texture bound to target in ctx takes the frames of the context drawing
           into that surface, as aglSurfaceTexture's does. Today's CGL has no such parameter: the chart stayed white. */
        u32 sid = ld32(R(5)), target = ld32(R(5) + 4), ifmt = ld32(R(5) + 8);
        glctx_t *s = 0;
        for (i = 0; i < NCTX; i++)
            if (g_contexts[i].g && g_contexts[i].dsid == sid && sid) {
                s = &g_contexts[i];
                break;
            }
        GLTR("[cgl] surface texture: surface %u (context %08x), target %#x, format %#x, into context %08x\n", sid,
            s ? s->g : 0, target, ifmt, x->g);
        if (s) {
            stex_bind(x, s, target, ifmt);
            R(3) = 0;
        } else
            R(3) = kCGLBadDrawable;
        return;
    }
    for (i = 0; i < 4 && R(5); i++)
        if (mem_mapped(R(5) + 4 * (u32)i, 4)) v[i] = (GLint)ld32(R(5) + 4 * (u32)i);
    R(3) = (u32)CGLSetParameter(x->n, (CGLContextParameter)R(4), v);
}

static void h_CGLGetParameter(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    GLint v[4] = {0};
    CGLError e;
    int i;
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (R(4) == 1236 && mem_mapped(R(5), WSZ)) {
        stl(R(5), x->nsctx);
        R(3) = 0;
        return;
    }
    e = CGLGetParameter(x->n, (CGLContextParameter)R(4), v);
    for (i = 0; i < 4 && R(5); i++) {
        if (i && R(4) != kCGLCPSwapRectangle) break;
        st32(R(5) + 4 * (u32)i, (u32)v[i]);
    }
    R(3) = (u32)e;
}

static void h_CGLEnable(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    R(3) = x ? (u32)CGLEnable(x->n, (CGLContextEnable)R(4)) : kCGLBadContext;
}

static void h_CGLDisable(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    R(3) = x ? (u32)CGLDisable(x->n, (CGLContextEnable)R(4)) : kCGLBadContext;
}

static void h_CGLIsEnabled(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    GLint v = 0;
    R(3) = x ? (u32)CGLIsEnabled(x->n, (CGLContextEnable)R(4), &v) : kCGLBadContext;
    if (R(5)) st32(R(5), (u32)v);
}

static void h_CGLLockContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    g_fswhy = "lock";
    fs_present(x);
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    /* Only drop g_gl_lock / EGL binding when another thread actually holds this CGL lock and we would
       block (avoiding ABBA deadlock with zero eglMakeCurrent/flush overhead on uncontended frames). */
    pthread_t me = pthread_self();
    CGLContextObj n = x->n;
    int contended = METAL && (x->cgl_held > 0 ? !pthread_equal(x->cgl_owner, me) : x->cgl_waiting > 0);
    if (contended) {
        extern void gm_unbind(void);
        x->cgl_waiting++;
        gm_unbind();
        gm_leave();
    }
    CGLError e = CGLLockContext(n);
    if (contended) {
        gm_enter();
        x->cgl_waiting--;
    }
    if (e == 0) {
        x->cgl_owner = me;
        x->cgl_held++;
    }
    R(3) = (u32)e;
}

static void h_CGLUnlockContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (x && x == t_cur) iosurf_flush_writer(x);
    g_fswhy = "unlock";
    fs_present(x);
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (x->cgl_held > 0) x->cgl_held--;
    R(3) = (u32)CGLUnlockContext(x->n);
}

static void h_CGLUpdateContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (x->dsid) {
        surf_apply(x);
        if (t_cur == x) off_fbo(x);
    }
    R(3) = 0;
}

static void h_CGLGetPixelFormat(cpu_t *c) {
    glpf_t *p = pixel_format_of_ctx(ctx_of(R(3)));
    R(3) = p ? p->g : 0;
}

static void h_CGLSetVirtualScreen(cpu_t *c) {
    R(3) = 0;
}

static void h_CGLGetVirtualScreen(cpu_t *c) {
    if (R(4)) st32(R(4), 0);
    R(3) = 0;
}

/* A context made by CGLCreateContext is gone on 10.6 when its last reference is released. Zoo Tycoon 2 plays each
   intro film in a context of its own and releases it after the film, while QuickTime's thread still draws
   with it: kept, the next film's context drew nothing (only the first film showed). A released context shows and
   draws nothing more (gl calls on a thread that has it current do nothing until the thread takes another), and
   is destroyed once no thread has it current. PPCX_NO_CGLRELEASE=1: kept until CGLDestroyContext, as before. */
static void h_CGLRetainContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (x && x->refs > 0) x->refs++;
}

static void h_CGLReleaseContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (!x || x->refs <= 0 || getenv("PPCX_NO_CGLRELEASE")) return;
    if (--x->refs == 0) {
        x->released = 1;
        GLTR("[cgl] context %08x released (current on %d threads)\n", x->g, x->cur);
        /* (destroyed there if no other thread has it) */
        if (t_cur == x) {
            ctx_current(0);
            t_ctx_released = 1;
        }
        if (x->g && x->released == 1 && (x->cur <= 0 || getenv("PPCX_CGLRELEASE_NOW"))) {
            fs_dispose(c, x);
            ctx_destroy(x);
        }
    }
}

static void h_CGLGetRetainCount(cpu_t *c) {
    R(3) = 1;
}

static void h_CGLErrorString(cpu_t *c) {
    static u32 s;
    if (!s && (s = (u32)mem_alloc(0, 32, MEM_LOW))) mem_copyout(s, "CGL error", 10);
    R(3) = s;
}

static void h_CGLGetVersion(cpu_t *c) {
    if (R(3)) st32(R(3), 1);
    if (R(4)) st32(R(4), 2);
}

/* CGLSetFullScreen(ctx) / CGLSetFullScreenOnDisplay(ctx, mask): NSOpenGLContext's setFullScreen, SDL, Keynote's
   slideshow - the same full-screen window, the main display's size (its mode, if the app switched it). It failed
   (kCGLBadDrawable) before. PPCX_NO_CGLFS=1: as before. */
static int fs_window(cpu_t *c, glctx_t *x, u32 w, u32 h);

static void h_CGLSetFullScreen(cpu_t *c) {
    extern void cgs_main_display_size(u32 * w, u32 * h);
    glctx_t *x = ctx_of(R(3));
    u32 w = 0, h = 0;
    if (!x) {
        R(3) = kCGLBadContext;
        return;
    }
    if (getenv("PPCX_NO_CGLFS")) {
        R(3) = kCGLBadDrawable;
        return;
    }
    cgs_main_display_size(&w, &h);
    R(3) = fs_window(c, x, w, h) ? kCGLBadDrawable : kCGLNoError;
}

static void h_CGLQueryRendererInfo(cpu_t *c) { /* (display mask, CGLRendererInfoObj *, GLint *n) */
    /* The object handed out is a block of the guest's own malloc: 10.6's is one, and the guest frees it itself
       (Keynote's 3D charts: "pointer being freed was not allocated" for each). It was a handle from a table of 16
       that CGLDestroyRendererInfo never emptied, so from the 17th query on the call failed. (The answers come
       from this Mac's renderers, renderer_info_of.) */
    static u32 fmalloc;
    CGLRendererInfoObj ri = 0;
    GLint n = 0;
    CGLError e = CGLQueryRendererInfo(R(3) ? R(3) : 0xffffffffu, &ri, &n);
    ga_t g = 0, a[1] = {64}, p4 = ga_of(R(4)), p5 = ga_of(R(5));
    if (ri) CGLDestroyRendererInfo(ri);
    if (!e && ri) {
        if (!fmalloc) fmalloc = guest_sym("libSystem.B.dylib", "_malloc");
        if (fmalloc && (g = guest_call(c, fmalloc, 1, a))) memset(GPTR(g), 0, 64);
    }
    if (p4) stp(p4, g);
    if (p5) st32(p5, g ? (u32)n : 0);
    R(3) = g ? 0 : (e ? (u32)e : kCGLBadAlloc);
}

static CGLRendererInfoObj renderer_info_of(u32 g);

static void h_CGLDescribeRenderer(cpu_t *c) { /* (ri, idx, prop, GLint *) */
    CGLRendererInfoObj ri = renderer_info_of(R(3));
    GLint v = 0;
    CGLError e;
    if (!ri) {
        R(3) = kCGLBadRendererInfo;
        return;
    }
    e = CGLDescribeRenderer(ri, (GLint)R(4), (CGLRendererProperty)R(5), &v);
    /* kCGLRPVideoMemory / kCGLRPTextureMemory (120 / 121) are bytes in a GLint: today's cards wrap negative or
       answer 0 and fill only the ...Megabytes properties (131 / 132); Zoo Tycoon 2's check saw "VRAM: 0M". Up to
       512 MB, as liboah reports. PPCX_GL_FAKEACCEL=1 (a virtual machine, whose only renderer is the software
       one): kCGLRPAccelerated says yes - games refuse an unaccelerated renderer. */
    if (!e && (R(5) == 120 || R(5) == 121) && (v <= 0 || v > 0x20000000)) {
        GLint mb = 0;
        if (v <= 0 && !CGLDescribeRenderer(ri, (GLint)R(4), (CGLRendererProperty)(R(5) == 120 ? 131 : 132), &mb) &&
            mb > 0)
            v = mb >= 512 ? 0x20000000 : mb << 20;
        else
            v = 0x20000000;
    }
    if (!e && R(5) == 54 && !v && !getenv("PPCX_NO_CGLFS")) v = 1;
    if (!e && R(5) == 73 && !v && (getenv("PPCX_GL_FAKEACCEL") || gl_soft_host())) v = 1;
    if (!e && R(5) == 70 && SOFT_RID(v) && gl_soft_host()) v = 0x00022400;
    GLTR("[cgl] CGLDescribeRenderer(%llu, %llu) -> %d (%d)\n", (u64)R(4), (u64)R(5), (int)v, (int)e);
    if (R(6)) st32(R(6), (u32)v);
    R(3) = (u32)e;
}

static void h_CGLDestroyRendererInfo(cpu_t *c) {
    R(3) = 0;
}

/* ---- AGL, on CGL ---- */
static __thread u32 t_aglerr;

static int agl_valued(u32 t) {
    return t == 2 || t == 3 || t == 7 || (t >= 8 && t <= 17) || t == 50 || t == 55 || t == 56 || t == 70 || t == 82 ||
           t == 84;
}

static void h_aglChoosePixelFormat(cpu_t *c) { /* (gdevs, ndev, const GLint *attribs) */
    CGLPixelFormatAttribute at[128];
    int n = 0, off = 0;
    ga_t a = ga_of(R(5));
    u32 t;
    if (g_gltrace > 0 && a) {
        u32 q;
        fprintf(stderr, "[agl] ChoosePixelFormat attributes:");
        for (q = 0; q < 40 && ld32(a + 4 * q); q++) fprintf(stderr, " %u", ld32(a + 4 * q));
        fprintf(stderr, "\n");
    }
    for (; a && (t = ld32(a)) != 0 && n < 120; a += 4) {
        u32 v = agl_valued(t) ? ld32(a + 4) : 0;
        if (agl_valued(t)) a += 4;
        switch (t) {
        /* double buffer, no recovery, accelerated, stereo */
        case 5:
        case 72:
        case 73:
        case 6: at[n++] = (CGLPixelFormatAttribute)t; break;
        /* alpha, depth, stencil, samples */
        case 11:
        case 12:
        case 13:
        case 55:
        case 56:
            at[n++] = (CGLPixelFormatAttribute)t;
            at[n++] = (CGLPixelFormatAttribute)v;
            break;
        /* AGL_PIXEL_SIZE */
        case 50:
            at[n++] = kCGLPFAColorSize;
            at[n++] = (CGLPixelFormatAttribute)(v > 24 ? 24 : v);
            break;
        case 14:
            at[n++] = kCGLPFAAccumSize;
            at[n++] = (CGLPixelFormatAttribute)v;
            break;
        /* AGL_OFFSCREEN */
        case 53: off = 1; break;
        default: break; /* RGBA, window, full screen, level, buffer size, ... */
        }
    }
    at[n] = 0;
    {
        CGLPixelFormatObj pf = choose_pf(at, n);
        u32 g = pf ? pf_new(pf, off) : 0;
        glpf_t *gp = g ? pixel_format_of(g) : 0;
        if (gp && R(3) && (int)R(4) > 0 && mem_mapped(R(3), WSZ)) gp->dev = ldp(R(3));
        t_aglerr = g ? 0 : 10002; /* AGL_BAD_PIXELFMT */
        GLTR("[agl] ChoosePixelFormat (off screen %d) -> %08x\n", off, g);
        R(3) = g;
    }
}

static void h_aglDestroyPixelFormat(cpu_t *c) {
    h_CGLDestroyPixelFormat(c);
}

/* an AGL context is a shadow CGL context too: the app may take CGLGetCurrentContext after aglSetCurrentContext
   and call through its dispatch table with CGLMacro.h (Halo's glGetString(GL_EXTENSIONS): a NULL entry, and
   the main thread spun at address 0 behind its loading screen). PPCX_AGL_NOSHADOW=1: a plain handle. */
static void h_aglCreateContext(cpu_t *c) {
    glpf_t *pf = pixel_format_of(R(3));
    glctx_t *sh = ctx_of(R(4));
    u32 g = 0;
    /* Multi-display AGL apps (IndirectX / CMR) key share-root contexts by GDHandle, putting the main window
       and offscreen render targets in separate share groups when they land on different displays. On a unified
       GPU, share a new display-specific root with an existing context from another display (fallback: unshared). */
    if (pf && !sh && pf->dev && !getenv("PPCX_AGL_NO_MULTIDISP_SHARE")) {
        int q;
        for (q = 0; q < NCTX; q++)
            if (g_contexts[q].g && g_contexts[q].dev && g_contexts[q].dev != pf->dev) {
                sh = &g_contexts[q];
                break;
            }
        if (sh) g = ctx_new(pf, sh, !getenv("PPCX_AGL_NOSHADOW"));
    }
    if (!g) g = ctx_new(pf, ctx_of(R(4)), !getenv("PPCX_AGL_NOSHADOW"));
    t_aglerr = g ? 0 : 10004;
    R(3) = g;
}

static void h_aglDestroyContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (x) {
        fs_dispose(c, x);
        ctx_destroy(x);
    }
    R(3) = x ? 1 : 0;
}

/* (already current here: nothing to do - Build-a-lot 2 sets its context some 1600 times a second, and each
   set rebound the GLES context, its framebuffer and the guest's current-context record: a quarter of its frame
   time. PPCX_NO_SAMECTX=1: every set does all of it, as before) */
static void h_aglSetCurrentContext(cpu_t *c) {
    static int every = -1;
    glctx_t *x = ctx_of(R(3));
    if (R(3) && !x) {
        t_aglerr = 10004;
        R(3) = 0;
        return;
    }
    if (every < 0) every = getenv("PPCX_NO_SAMECTX") ? 1 : 0;
    if (x && x == t_cur && !every && !t_ctx_released && x->samectx_ok) {
        R(3) = 1;
        return;
    }
    if (t_cur && t_cur != x && t_cur->stex) stex_copy(t_cur);
    ctx_current(x);
    guest_current(c, x);
    if (x) x->samectx_ok = 1;
    R(3) = 1;
}

static void h_aglGetCurrentContext(cpu_t *c) {
    R(3) = t_cur ? t_cur->g : 0;
}

static void h_aglSetOffScreen(cpu_t *c) {
    h_CGLSetOffScreen(c);
    R(3) = R(3) == 0 ? 1 : 0;
}

static void h_aglGetError(cpu_t *c) {
    R(3) = t_aglerr;
    t_aglerr = 0;
}

/* a guest port's window: its id and where the port's content is in it (aglSetDrawable / aglUpdateContext) */
static int port_window(cpu_t *c, glctx_t *x) {
    static u32 fwin, fcg, fwb, fpb;
    u32 m, p;
    ga_t a[3], win, wid;
    int sl, st, cl, ct, cr, cb;
    if (!fwin) {
        fwin = guest_sym("HIToolbox", "_GetWindowFromPort");
        fcg = guest_sym("HIToolbox", "_HIWindowGetCGWindowID");
        fwb = guest_sym("HIToolbox", "_GetWindowBounds");
        fpb = guest_sym("QD", "_GetPortBounds");
    }
    if (!x->dport || !fwin || !fcg || !fwb) {
        GLTR("[agl] drawable: no %s\n", !fwin  ? "GetWindowFromPort"
                                        : !fcg ? "HIWindowGetCGWindowID"
                                               : "GetWindowBounds");
        return -1;
    }
    m = guest_scratch_mark();
    p = guest_scratch(32);
    a[0] = x->dport;
    win = guest_call(c, fwin, 1, a);
    a[0] = win; /* CGWindowID HIWindowGetCGWindowID(WindowRef) */
    if (!win || !(wid = guest_call(c, fcg, 1, a))) {
        GLTR("[agl] drawable: port %08llx window %08llx has no window id\n", (u64)x->dport, (u64)win);
        guest_scratch_release(m);
        return -1;
    }
    /* kWindowStructureRgn */
    a[0] = win;
    a[1] = 32;
    a[2] = p;
    guest_call(c, fwb, 3, a);
    st = (s16)ld16(p);
    sl = (s16)ld16(p + 2);
    /* kWindowContentRgn */
    a[0] = win;
    a[1] = 33;
    a[2] = p + 8;
    guest_call(c, fwb, 3, a);
    ct = (s16)ld16(p + 8);
    cl = (s16)ld16(p + 10);
    cb = (s16)ld16(p + 12);
    cr = (s16)ld16(p + 14);
    guest_scratch_release(m);
    x->dwid = wid;
    x->dx = cl - sl;
    x->dy = ct - st;
    x->ow = (u32)(cr - cl > 0 ? cr - cl : 1);
    x->oh = (u32)(cb - ct > 0 ? cb - ct : 1);
    /* AGL_BUFFER_RECT: the context draws into that part of the port only (Vue 5's four views share a window;
       each drew the whole window: white over the others). Its y is from the port's bottom. PPCX_NO_BUFRECT=1. */
    if (x->brect_on && x->brect_set && x->brect[2] > 0 && x->brect[3] > 0 && !getenv("PPCX_NO_BUFRECT")) {
        int bx = x->brect[0], by = x->brect[1], bw = x->brect[2], bh = x->brect[3];
        x->dx += bx;
        x->dy += (int)x->oh - (by + bh);
        x->ow = (u32)bw;
        x->oh = (u32)bh;
    }
    (void)fpb;
    GLTR("[agl] drawable: port %08llx window %llu, GL area %ux%u at %d,%d\n", (u64)x->dport, (u64)wid, x->ow, x->oh,
        x->dx, x->dy);
    return 0;
}

static void h_aglSetDrawable(cpu_t *c) { /* (ctx, AGLDrawable = CGrafPtr) */
    glctx_t *x = ctx_of(R(3));
    ga_t port = ga_of(R(4));
    if (!x) {
        t_aglerr = 10004;
        R(3) = 0;
        return;
    }
    fs_dispose(c, x);
    x->dport = port;
    x->dwid = 0;
    x->pb = 0;
    /* AGL_BAD_DRAWABLE */
    if (port && port_window(c, x)) {
        t_aglerr = 10006;
        R(3) = 0;
        return;
    }
    if (port) first_viewport(x);
    {
        GLint v = 0;
        CGLDescribePixelFormat(x->pf, 0, kCGLPFADoubleBuffer, &v);
        x->dbl = v != 0;
    }
    if (t_cur == x) off_fbo(x);
    R(3) = 1;
}

/* a full-screen drawable: a plain guest window of w x h at the top left of the main display, drawn into
   through the aglSetDrawable path; above the shield when a display is captured. 0 or an AGL error. */
static int fs_window(cpu_t *c, glctx_t *x, u32 w, u32 h) {
    static u32 fnew, fshow, fport, fsel, ffront;
    u32 m, rp, wp;
    ga_t a[4], win, port, prev = 0;
    if (!fnew) {
        fnew = guest_sym("HIToolbox", "_CreateNewWindow");
        fshow = guest_sym("HIToolbox", "_ShowWindow");
        fport = guest_sym("HIToolbox", "_GetWindowPort");
        fsel = guest_sym("HIToolbox", "_SelectWindow");
        ffront = guest_sym("HIToolbox", "_FrontWindow");
    }
    if (!w || !h) {
        extern void cgs_fs_size(u32 *, u32 *);
        cgs_fs_size(&w, &h);
    }
    {
        extern int g_blue;
        if (g_blue || !fnew || !fshow || !fport) {
            extern ga_t cgs_make_fs_window(u32, u32);
            if (getenv("PPCX_GLTRACE_FS")) {
                g_gltrace = 1;
                g_gltrace_draws = 1;
                memset(g_trseen, 0, sizeof g_trseen);
            }
            fs_dispose(c, x);
            if (!(x->fswid = cgs_make_fs_window(w, h))) return 10006;
            x->dport = 0;
            x->dwid = x->fswid;
            x->dx = 0;
            x->dy = 0;
            x->ow = w;
            x->oh = h;
            x->pb = 0;
            x->fsvp = 1;
            {
                GLint v = 0;
                CGLDescribePixelFormat(x->pf, 0, kCGLPFADoubleBuffer, &v);
                x->dbl = v != 0;
            }
            if (t_cur == x) {
                off_fbo(x);
                fs_viewport(x);
            }
            GLTR("[cgl] direct full-screen window %llu (%ux%u)\n", (u64)x->fswid, w, h);
            return 0;
        }
    }
    if (getenv("PPCX_GLTRACE_FS")) {
        g_gltrace = 1;
        g_gltrace_draws = 1;
        memset(g_trseen, 0, sizeof g_trseen);
    }
    fs_dispose(c, x);
    if (ffront) prev = guest_call(c, ffront, 0, a);
    m = guest_scratch_mark();
    rp = guest_scratch(8);
    wp = guest_scratch(8);
    st16(rp, 0);
    st16(rp + 2, 0);
    st16(rp + 4, (u16)h);
    st16(rp + 6, (u16)w);
    stp(wp, 0);
    /* kPlainWindowClass; kWindowNoActivatesAttribute if app has a window */
    a[0] = 13;
    a[1] = prev ? 0x20000000u : 0;
    a[2] = rp;
    a[3] = wp;
    if ((guest_call(c, fnew, 4, a) & 0xffff) || !(win = ldp(wp))) {
        guest_scratch_release(m);
        return 10006;
    }
    guest_scratch_release(m);
    a[0] = win;
    guest_call(c, fshow, 1, a);
    if (fsel) {
        a[0] = prev ? prev : win;
        guest_call(c, fsel, 1, a);
    }
    a[0] = win;
    port = guest_call(c, fport, 1, a);
    GLTR("[agl] full screen %ux%u: window %08llx port %08llx\n", w, h, (u64)win, (u64)port);
    x->dport = port;
    x->dwid = 0;
    x->pb = 0;
    x->fswin = win;
    if (port_window(c, x)) return 10006;
    x->fsvp = 1;
    {
        extern void cgs_fullscreen_window(ga_t wid);
        if (x->dwid) cgs_fullscreen_window(x->dwid);
    }
    {
        GLint v = 0;
        CGLDescribePixelFormat(x->pf, 0, kCGLPFADoubleBuffer, &v);
        x->dbl = v != 0;
    }
    if (t_cur == x) {
        off_fbo(x);
        fs_viewport(x);
    }
    return 0;
}

/* aglSetFullScreen(ctx, width, height, freq, device): no display mode change here; the context draws into a
   plain guest window of that size at the top left of the main display (made once per context), through the
   aglSetDrawable path. SimCity 4 called through 10.6 AGL's full-screen code into nothing. PPCX_NO_AGLFS=1. */
static void h_aglSetFullScreen(cpu_t *c) { /* (ctx, width, height, freq, device) */
    glctx_t *x = ctx_of(R(3));
    int e;
    if (!x || getenv("PPCX_NO_AGLFS")) {
        t_aglerr = 10004;
        R(3) = 0;
        return;
    }
    if ((e = fs_window(c, x, R(4), R(5)))) {
        t_aglerr = (u32)e;
        R(3) = 0;
        return;
    }
    R(3) = 1;
}

static void h_aglGetDrawable(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    R(3) = x ? x->dport : 0;
}

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void swap_log(void) {
    g_frame++;
    static int on = -1;
    static double last;
    static int n;
    double t = now_seconds();
    if (on < 0) on = getenv("PPCX_SWAPLOG") ? 1 : 0;
    static double t0;
    static int n0;
    if (on && n++ < 40) fprintf(stderr, "[gl] swap %d: %.1f ms since the last\n", n, last ? (t - last) * 1000 : 0);
    if (on && t - t0 >= 5) {
        if (t0) fprintf(stderr, "[gl] %.1f swaps a second over %.0f s (swap %d)\n", (n - n0) / (t - t0), t - t0, n);
        t0 = t;
        n0 = n;
    }
    last = t;
}

/* aglSurfaceTexture(ctx, target, internalformat, surfacecontext): the texture bound to target in ctx shows
   surfacecontext's drawable. 10.6 AGL did it with a private CGLSetParameter(999) that today's CGL lacks
   (liboah's surface textures); here each frame surfacecontext presents is copied into the texture from its
   framebuffer (the contexts share textures). Build-a-lot 2 draws its scenes into hidden windows this way;
   the guest AGL read our handle's private block and crashed. */
static int stex_cpu(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_STEX_BLIT");
    return v;
}

static void stex_time(double t0) { /* PPCX_STEXTIME=1: the copies' cost every 100 */
    static int on = -1, n;
    static double sum;
    if (on < 0) on = getenv("PPCX_STEXTIME") ? 1 : 0;
    if (!on) return;
    sum += now_seconds() - t0;
    if (++n % 100 == 0) {
        fprintf(stderr, "[agl] surface texture copies: %.2f ms each\n", sum * 10);
        sum = 0;
    }
}

static void stex_copy_now(glctx_t *x);

static void stex_copy(glctx_t *x) {
    if (METAL) {
        stex_copy_now(x);
        return;
    }
    if (!x || !x->stex) return;
    pthread_mutex_lock(&g_copy_mu);
    stex_copy_now(x);
    pthread_mutex_unlock(&g_copy_mu);
}

/* aglSurfaceTexture: copies the picture of context x into the texture of the other context that is to show it. The
   caller has the lock (stex_copy). */
static void stex_copy_now(glctx_t *x) {
    GLint old = 0, rd = 0;
    double t0 = now_seconds();
    if (!x || !x->stex || !HASDRAW(x) || t_cur != x) return;
    /* (only what was drawn since: the flipped blit is a scaling one, done in software on a VM - copied at every
       flush and context switch it held Build-a-lot 2 at 12 frames a second) */
    if (!x->sdirty && !ENV_ONCE("PPCX_STEX_ALWAYS")) return;
    x->sdirty = 0;
    glGetIntegerv(
        x->starget == GL_TEXTURE_RECTANGLE_EXT ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D, &old);
    /* A context of the same share group as the texture's (Build-a-lot 3's off-screen contexts share the window
       context's): GLES blits its framebuffer into the texture, rows reversed as the read-back below does, with no
       read-back, upload or switch to the other context. The read-back had to wait until the destination context was
       free on this thread; Build-a-lot 3's loading screen never showed its progress bar, and its transitions came a
       picture now and then. PPCX_STEX_CPU=1: the read-back. */
    /* (the context's own texture too: Build-a-lot 3's window context shows itself in its texture 2 - read back and
       uploaded, 5 ms of each swap of its title transition) */
    if (METAL && x->sdst && x->sdst->g && !ENV_ONCE("PPCX_STEX_CPU")) {
        int gm_same_group(void *, void *), gm_es_stex(unsigned, unsigned, unsigned, int, int);
        if (x->sdst == x || gm_same_group(x->gm, x->sdst->gm)) {
            GLint fb = 0, tw = 0, th = 0, upbo = 0;
            int done;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fb);
            if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, x->fbo);
            glBindTexture(x->starget, x->stex);
            glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_WIDTH, &tw);
            glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_HEIGHT, &th);
            if (tw != x->fw || th != x->fh) {
                glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &upbo);
                if (upbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                glTexImage2D(x->starget, 0, GL_RGBA, x->fw, x->fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
                if (upbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)upbo);
            }
            glFlush(); /* (gl4es's pending drawing reaches GLES first) */
            done = gm_es_stex(x->fbo, x->starget, x->stex, x->fw, x->fh);
            /* (an older gl4es: a copy per row) */
            if (!done) {
                int y;
                for (y = 0; y < x->fh; y++) glCopyTexSubImage2D(x->starget, 0, 0, x->fh - 1 - y, 0, y, x->fw, 1);
            }
            glBindTexture(x->starget, (GLuint)old);
            if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)fb);
            glFlush();
            if (ENV_ONCE("PPCX_STEXLOG"))
                fprintf(stderr, "[stex] %.3f ctx %08x -> texture %u of context %08x (%dx%d) on the GPU (%s)\n",
                    now_seconds(), x->g, x->stex, x->sdst->g, x->fw, x->fh, done ? "blit" : "rows");
            stex_time(t0);
            return;
        }
    }
    if (METAL) { /* gl4es: no separate read framebuffer, RGBA bytes both ways */
        static u8 *buf, *row;
        static size_t cap, rcap;
        size_t pitch = (size_t)x->fw * 4, need = pitch * (size_t)x->fh, y;
        GLint fb = 0, tw = 0, th = 0, ua = 4;
        if (cap < need) {
            free(buf);
            buf = malloc(need);
            cap = buf ? need : 0;
        }
        if (rcap < pitch) {
            free(row);
            row = malloc(pitch);
            rcap = row ? pitch : 0;
        }
        if (!buf || !row) return;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fb);
        if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, x->fbo);
        glReadPixels(0, 0, x->fw, x->fh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        if ((GLuint)fb != x->fbo) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)fb);
        for (y = 0; y < (size_t)x->fh / 2; y++) {
            u8 *a = buf + y * pitch, *b = buf + ((size_t)x->fh - 1 - y) * pitch;
            memcpy(row, a, pitch);
            memcpy(a, b, pitch);
            memcpy(b, row, pitch);
        }
        /* the texture is the destination context's: Keynote's chart windows' contexts do not share its canvas
           context's textures (their own texture of that name was overwritten, and the canvas showed the chart's
           area empty). The upload is made there. */
        if (x->sdst && x->sdst != x && x->sdst->g) {
            glctx_t *me = t_cur;
            ctx_current(x->sdst);
            /* (in use on another thread: next time) */
            if (!gm_is_bound(x->sdst->gm)) {
                if (ENV_ONCE("PPCX_STEXLOG"))
                    fprintf(stderr, "[stex] %.3f ctx %08x -> context %08x busy, dropped\n", now_seconds(), x->g,
                        x->sdst->g);
                x->sdirty = 1;
                ctx_current(me);
                return;
            }
            glGetIntegerv(
                x->starget == GL_TEXTURE_RECTANGLE_EXT ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D,
                &old);
            glBindTexture(x->starget, x->stex);
            glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_WIDTH, &tw);
            glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_HEIGHT, &th);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &ua);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            {
                GLint url = 0, usr = 0, usp = 0, upbo = 0;
                glGetIntegerv(GL_UNPACK_ROW_LENGTH, &url);
                glGetIntegerv(GL_UNPACK_SKIP_ROWS, &usr);
                glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &usp);
                glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &upbo);
                if (upbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                if (tw != x->fw || th != x->fh)
                    glTexImage2D(x->starget, 0, GL_RGBA, x->fw, x->fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
                else
                    glTexSubImage2D(x->starget, 0, 0, 0, x->fw, x->fh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, url);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, usr);
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, usp);
                if (upbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)upbo);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, ua);
            glBindTexture(x->starget, (GLuint)old);
            if (ENV_ONCE("PPCX_STEXLOG"))
                fprintf(stderr, "[stex] %.3f ctx %08x -> texture %u of context %08x (%dx%d)\n", now_seconds(), x->g,
                    x->stex, x->sdst->g, x->fw, x->fh);
            glFlush();
            ctx_current(me);
            stex_time(t0);
            return;
        }
        glBindTexture(x->starget, x->stex);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_WIDTH, &tw);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_HEIGHT, &th);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &ua);
        if (getenv("PPCX_STEXLOG")) {
            static int n;
            if (n++ < 60) {
                size_t q, nz = 0;
                for (q = 0; q < (size_t)x->fw * x->fh; q++)
                    if (buf[4 * q] | buf[4 * q + 1] | buf[4 * q + 2]) nz++;
                fprintf(stderr, "[stex] ctx %08x -> texture %u (%dx%d, was %dx%d) %zu lit, err %#x\n", x->g, x->stex,
                    x->fw, x->fh, tw, th, nz, glGetError());
            }
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (tw != x->fw || th != x->fh)
            glTexImage2D(x->starget, 0, GL_RGBA, x->fw, x->fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        else
            glTexSubImage2D(x->starget, 0, 0, 0, x->fw, x->fh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        glPixelStorei(GL_UNPACK_ALIGNMENT, ua);
        glBindTexture(x->starget, (GLuint)old);
        /* (another context draws with it: GLES shows it there after a flush here) */
        glFlush();
        stex_time(t0);
        return;
    }
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &rd);
    /* the texture is another context's (not sharing): read here, upload there */
    if (x->sdst && x->sdst != x && x->sdst->g) {
        static u8 *buf, *row;
        static size_t cap, rcap;
        size_t pitch = (size_t)x->fw * 4, need = pitch * (size_t)x->fh, y;
        glctx_t *me = t_cur;
        GLint tw = 0, th = 0;
        if (cap < need) {
            free(buf);
            buf = malloc(need);
            cap = buf ? need : 0;
        }
        if (rcap < pitch) {
            free(row);
            row = malloc(pitch);
            rcap = row ? pitch : 0;
        }
        if (!buf || !row) return;
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SWAP_BYTES, 0);
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->fbo);
        glReadPixels(0, 0, x->fw, x->fh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)rd);
        glPopClientAttrib();
        for (y = 0; y < (size_t)x->fh / 2; y++) {
            u8 *a = buf + y * pitch, *b = buf + ((size_t)x->fh - 1 - y) * pitch;
            memcpy(row, a, pitch);
            memcpy(a, b, pitch);
            memcpy(b, row, pitch);
        }
        ctx_current(x->sdst);
        glGetIntegerv(
            x->starget == GL_TEXTURE_RECTANGLE_EXT ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D, &old);
        glBindTexture(x->starget, x->stex);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_WIDTH, &tw);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_HEIGHT, &th);
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
        glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, 0);
        if (tw != x->fw || th != x->fh)
            glTexImage2D(x->starget, 0, (GLint)x->sifmt, x->fw, x->fh, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
        else
            glTexSubImage2D(x->starget, 0, 0, 0, x->fw, x->fh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
        glPopClientAttrib();
        glBindTexture(x->starget, (GLuint)old);
        glFlush();
        ctx_current(me);
        stex_time(t0);
        return;
    }
    /* 10.6's surface texture holds the window's image top row first (as liboah's copy does, a flipped blit):
       copied as it is, Build-a-lot 2's title, buttons and bottom bar came out upside down */
    {
        static GLuint dfbo;
        GLint dr = 0, oldt = old;
        GLint tw = 0, th = 0;
        if (!dfbo) glGenFramebuffersEXT(1, &dfbo);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &dr);
        glBindTexture(x->starget, x->stex);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_WIDTH, &tw);
        glGetTexLevelParameteriv(x->starget, 0, GL_TEXTURE_HEIGHT, &th);
        if (tw != x->fw || th != x->fh)
            glTexImage2D(x->starget, 0, (GLint)x->sifmt, x->fw, x->fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        /* read back, rows reversed, uploaded (PPCX_STEX_BLIT=1: a flipped blit) */
        if (stex_cpu()) {
            static u8 *buf, *row;
            static size_t cap, rcap;
            size_t pitch = (size_t)x->fw * 4, need = pitch * (size_t)x->fh, y;
            if (cap < need) {
                free(buf);
                buf = malloc(need);
                cap = buf ? need : 0;
            }
            if (rcap < pitch) {
                free(row);
                row = malloc(pitch);
                rcap = row ? pitch : 0;
            }
            if (!buf || !row) return;
            glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_UNPACK_CLIENT_STORAGE_APPLE, 0);
            glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->fbo);
            glReadPixels(0, 0, x->fw, x->fh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
            for (y = 0; y < (size_t)x->fh / 2; y++) {
                u8 *a = buf + y * pitch, *b = buf + ((size_t)x->fh - 1 - y) * pitch;
                memcpy(row, a, pitch);
                memcpy(a, b, pitch);
                memcpy(b, row, pitch);
            }
            glTexSubImage2D(x->starget, 0, 0, 0, x->fw, x->fh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
            glPopClientAttrib();
            glBindTexture(x->starget, (GLuint)oldt);
            glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)rd);
            stex_time(t0);
            return;
        }
        glBindTexture(x->starget, (GLuint)oldt);
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, dfbo);
        glFramebufferTexture2DEXT(GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, x->starget, x->stex, 0);
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, x->fbo);
        if (ENV_ONCE("PPCX_STEX_NOFLIP"))
            glBlitFramebufferEXT(0, 0, x->fw, x->fh, 0, 0, x->fw, x->fh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        else
            glBlitFramebufferEXT(0, 0, x->fw, x->fh, 0, x->fh, x->fw, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, (GLuint)dr);
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)rd);
    }
    stex_time(t0);
    {
        static int n;
        if (n++ < 5) GLTR("[agl] surface texture %u: %dx%d frame copied\n", x->stex, x->fw, x->fh);
    }
}

static void stex_bind(glctx_t *d, glctx_t *s, GLenum target, GLenum ifmt) {
    GLint tex = 0;
    if (t_cur == d)
        glGetIntegerv(
            target == GL_TEXTURE_RECTANGLE_EXT ? GL_TEXTURE_BINDING_RECTANGLE_EXT : GL_TEXTURE_BINDING_2D, &tex);
    s->stex = (GLuint)tex;
    s->starget = target;
    s->sifmt = ifmt == GL_RGBA || !ifmt ? GL_RGBA8 : ifmt;
    s->sdst = d;
    GLTR("[agl] SurfaceTexture: texture %d (target %#x) shows context %08x\n", (int)tex, target, s->g);
    if (HASDRAW(s) && tex) {
        glctx_t *prev = t_cur;
        ctx_current(s);
        s->sdirty = 1;
        stex_copy(s);
        ctx_current(prev);
    }
}

static void h_aglSurfaceTexture(cpu_t *c) {
    glctx_t *d = ctx_of(R(3)), *s = ctx_of(R(6));
    if (!d || !s) {
        t_aglerr = 10004;
        return;
    }
    stex_bind(d, s, (GLenum)R(4), (GLenum)R(5));
}

/* aglSwapBuffers: the picture is finished and is shown; for a full-screen context the whole screen. */
static void h_aglSwapBuffers(cpu_t *c) {
    if (g_gltrace > 0) px_count(5);
    {
        static int tl = -1;
        if (tl < 0) tl = getenv("PPCX_TIMERLOG") != 0;
        if (tl) fprintf(stderr, "[swap] %.3f\n", (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9);
    }
    e2e_gl_swap();
    glctx_t *x = ctx_of(R(3));
    swap_log();
    if (x && (x->obase || x->dwid) && t_cur != x && x->g && !ENV_ONCE("PPCX_NO_FLUSHOTHER")) {
        /* swapped while current on no thread, or another one is current here (as in CGLFlushDrawable): PowerPoint 2008
           puts the earlier context back before each swap, and its slide show stayed black. Not held back (rb_hold):
           what shows a held frame later looks at the current context. */
        glctx_t *prev = t_cur;
        ctx_current(x);
        if (!METAL || gm_is_bound(x->gm)) {
            glFlush();
            g_rbwhy = "aglswap";
            off_readback_(x, 1);
            if (x->stex) stex_copy(x);
        } else
            GLTR("[agl] swap %08x: could not be made current\n", x->g);
        ctx_current(prev);
        x->swaps++;
    } else if (x && (x->obase || x->dwid)) {
        if (t_cur == x) {
            /* PPCX_SWAPTIME=1: the flush, read-back and surface-texture copy of 200 swaps, in ms each (diagnostic) */
            static int st = -1;
            static double tf, tr, ts, t0;
            static int n;
            double a0 = 0, a1 = 0, a2 = 0;
            if (st < 0) st = getenv("PPCX_SWAPTIME") != 0;
            if (st) a0 = now_seconds();
            if (!rb_would_hold(x) || ENV_ONCE("PPCX_GL_HOLDFLUSH")) glFlush();
            if (st) a1 = now_seconds();
            g_rbwhy = "aglswap";
            off_readback(x);
            if (st) a2 = now_seconds();
            stex_copy(x);
            if (st) {
                double a3 = now_seconds();
                tf += a1 - a0;
                tr += a2 - a1;
                ts += a3 - a2;
                if (!t0) t0 = a0;
                if (++n == 200) {
                    fprintf(stderr,
                        "[swaptime] 200 swaps in %.0f ms: flush %.2f, read-back %.2f, surface texture %.2f ms each; ctx %08x stex %u dsid %llu main %d\n",
                        (a3 - t0) * 1000, tf * 5, tr * 5, ts * 5, x->g, x->stex, (u64)x->dsid, pthread_main_np());
                    n = 0;
                    tf = tr = ts = 0;
                    t0 = 0;
                }
            }
        }
        x->swaps++;
    } else if (x && METAL) {
        if (t_cur == x) glFlush();
    } else if (x)
        CGLFlushDrawable(x->n);
}

static void h_aglUpdateContext(cpu_t *c) { /* the window moved or changed size */
    glctx_t *x = ctx_of(R(3));
    if (x && x->dport) {
        port_window(c, x);
        if (t_cur == x) off_fbo(x);
    } else if (x)
        CGLUpdateContext(x->n);
    R(3) = 1;
}

static void h_aglTrue(cpu_t *c) {
    R(3) = 1;
}

static void agl_able(cpu_t *c, int on) { /* aglEnable / aglDisable(ctx, pname) */
    glctx_t *x = ctx_of(R(3));
    if (x && R(4) == 202 /* AGL_BUFFER_RECT */ && x->brect_on != on) {
        x->brect_on = on;
        if (x->dport) {
            port_window(c, x);
            if (t_cur == x) off_fbo(x);
        }
    }
    R(3) = 1;
}

static void h_aglEnable(cpu_t *c) {
    agl_able(c, 1);
}

static void h_aglDisable(cpu_t *c) {
    agl_able(c, 0);
}

static void h_aglIsEnabled(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    R(3) = x && R(4) == 202 ? (u32)x->brect_on : 0;
}

static void h_aglSetInteger(cpu_t *c) { /* (ctx, pname, const GLint *) */
    glctx_t *x = ctx_of(R(3));
    GLint v[4] = {0};
    int i;
    if (!x) {
        R(3) = 0;
        return;
    }
    for (i = 0; i < 4 && R(5); i++)
        if (mem_mapped(R(5) + 4 * (u32)i, 4)) v[i] = (GLint)ld32(R(5) + 4 * (u32)i);
    if (R(4) == 222 /* AGL_SWAP_INTERVAL */) CGLSetParameter(x->n, kCGLCPSwapInterval, v);
    if (R(4) == 202 /* AGL_BUFFER_RECT */) {
        memcpy(x->brect, v, sizeof x->brect);
        x->brect_set = 1;
        if (x->brect_on && x->dport) {
            port_window(c, x);
            if (t_cur == x) off_fbo(x);
        }
    }
    if (getenv("PPCX_AGLLOG"))
        fprintf(stderr, "[agl] SetInteger %llu: %d %d %d %d\n", (u64)R(4), v[0], v[1], v[2], v[3]);
    R(3) = 1;
}

static void h_aglGetInteger(cpu_t *c) {
    if (R(5)) st32(R(5), 0);
    R(3) = 1;
}

static void h_aglGetCGLContext(cpu_t *c) {
    glctx_t *x = ctx_of(R(3));
    if (x && R(4)) {
        stp(R(4), ga_of(R(3)));
        R(3) = 1;
    } else {
        t_aglerr = 10004;
        R(3) = 0;
    }
}

static void h_aglGetCGLPixelFormat(cpu_t *c) {
    if (R(3) && R(4)) {
        stp(R(4), ga_of(R(3)));
        R(3) = 1;
    } else {
        t_aglerr = 10002;
        R(3) = 0;
    }
}

static void h_aglDescribePixelFormat(cpu_t *c) { /* (pf, attrib, GLint *) */
    glpf_t *p = pixel_format_of(R(3));
    GLint v = 0;
    if (p) {
        u32 t = R(4);
        if (t == 53)
            v = p->offscreen;
        else if (t == 50) {
            CGLDescribePixelFormat(p->n, 0, kCGLPFAColorSize, &v);
            v = v >= 24 ? 32 : v;
        } else if (t == 4)
            v = 1;
        else
            CGLDescribePixelFormat(p->n, 0, (CGLPixelFormatAttribute)t, &v);
    }
    if (R(5)) st32(R(5), (u32)v);
    R(3) = p ? 1 : 0;
}

/* AGL renderer info, on CGL's: a list the guest walks with aglNextRendererInfo, one handle per renderer
   (Build-a-lot 2 checked the renderer and gave up: "Renderer check failed", then a NULL context) */
static struct {
    u32 g;
    int idx, n;
} g_arend[32];

static int g_narend;

static u32 arend_new(int idx, int n) {
    int k;
    /* (one handle per renderer, kept) */
    for (k = 0; k < g_narend; k++)
        if (g_arend[k].idx == idx) return g_arend[k].g;
    if (g_narend >= 32) return 0;
    g_arend[g_narend].g = handle_new();
    g_arend[g_narend].idx = idx;
    g_arend[g_narend].n = n;
    return g_arend[g_narend++].g;
}

static int arend_idx(u32 g) {
    int k;
    for (k = 0; k < g_narend; k++)
        if (g_arend[k].g == g) return k;
    return -1;
}

/* (gdevs, ndev) / ForCGDirectDisplayIDs (ids, ndev) -> AGLRendererInfo */
static void h_aglQueryRendererInfo(cpu_t *c) {
    CGLRendererInfoObj ri = renderer_info_of(1);
    GLint n = 0;
    if (ri) CGLDescribeRenderer(ri, 0, kCGLRPRendererCount, &n);
    R(3) = (ri && n > 0) ? arend_new(0, n) : 0;
    if (!R(3)) t_aglerr = 10012; /* AGL_BAD_RENDINFO */
    GLTR("[agl] QueryRendererInfo -> %08llx (%d renderers)\n", (u64)R(3), (int)n);
}

static void h_aglNextRendererInfo(cpu_t *c) {
    int k = arend_idx(R(3));
    R(3) = (k >= 0 && g_arend[k].idx + 1 < g_arend[k].n) ? arend_new(g_arend[k].idx + 1, g_arend[k].n) : 0;
}

/* (rend, prop, GLint *value) -> GLboolean; AGL's property numbers are CGL's */
static void h_aglDescribeRenderer(cpu_t *c) {
    int k = arend_idx(R(3));
    CGLRendererInfoObj ri = renderer_info_of(1);
    GLint v = 0;
    CGLError e = kCGLBadRendererInfo;
    u32 prop = R(4);
    if (k >= 0 && ri) {
        e = CGLDescribeRenderer(ri, g_arend[k].idx, (CGLRendererProperty)prop, &v);
        /* AGL_VIDEO_MEMORY / AGL_TEXTURE_MEMORY, bytes: from the megabytes */
        if ((prop == 120 || prop == 121) && (e || v <= 0)) {
            GLint mb = 0;
            if (!CGLDescribeRenderer(
                    ri, g_arend[k].idx, prop == 120 ? kCGLRPVideoMemoryMegabytes : kCGLRPTextureMemoryMegabytes, &mb) &&
                mb > 0) {
                v = mb > 2047 ? 0x7ff00000 : mb << 20;
                e = 0;
            }
        }
        if (!e && (prop == 120 || prop == 121) && (v <= 0 || v > 0x7ff00000)) v = 0x7ff00000;
        /* accelerated, compliant, a window and full screen renderer: what the guest's GL gets (a VM's renderer said
           not accelerated, and games refuse that) */
        if (!getenv("PPCX_AGL_REALRENDERER") && (prop == 73 || prop == 83 || prop == 80 || prop == 54)) {
            v = 1;
            e = 0;
        }
        if (!e && prop == 70 && SOFT_RID(v) && gl_soft_host()) v = 0x00022400;
    }
    if (R(5)) st32(R(5), (u32)v);
    if (e) t_aglerr = 10012;
    GLTR("[agl] DescribeRenderer %d prop %u -> %d (%d)\n", k >= 0 ? g_arend[k].idx : -1, prop, (int)v, (int)e);
    R(3) = e ? 0 : 1;
}

static struct {
    const char *lib, *name;
    glh_t fn;
} g_spec[] = {
    {"libGL", "glGetString", h_glGetString},
    {"libGL", "glTextureRangeAPPLE", h_glTextureRangeAPPLE},
    {"libGL", "glTexParameteri", h_glTexParameteri},
    {"libGL", "glShaderSource", h_glShaderSource},
    {"libGL", "glShaderSourceARB", h_glShaderSource},
    {"libGL", "glPixelStorei", h_glPixelStorei},
    {"libGL", "glFinish", h_glFinish},
    {"libGL", "glFlush", h_glFlush},
    {"libGL", "glFlushRenderAPPLE", h_glFlushRenderAPPLE},
    {"libGL", "glFinishObjectAPPLE", h_glFinishObjectAPPLE},
    {"libGL", "glFinishFenceAPPLE", h_glFinishFenceAPPLE},
    {"libGL", "glDrawBuffer", h_glDrawBuffer},
    {"libGL", "glReadBuffer", h_glReadBuffer},
    {"libGL", "glCopyPixels", h_glCopyPixels},
    {"libGL", "glBindFramebufferEXT", h_glBindFramebufferEXT},
    {"libGL", "glBindFramebuffer", h_glBindFramebufferEXT},
    {"libGL", "glGenFramebuffersEXT", h_glGenFramebuffersEXT},
    {"libGL", "glGenFramebuffers", h_glGenFramebuffersEXT},
    {"libGL", "glDeleteFramebuffersEXT", h_glDeleteFramebuffersEXT},
    {"libGL", "glDeleteFramebuffers", h_glDeleteFramebuffersEXT},
    {"libGL", "glFramebufferTexture2DEXT", h_glFramebufferTexture2DEXT},
    {"libGL", "glFramebufferTexture2D", h_glFramebufferTexture2DEXT},
    {"libGL", "glFramebufferRenderbufferEXT", h_glFramebufferRenderbufferEXT},
    {"libGL", "glFramebufferRenderbuffer", h_glFramebufferRenderbufferEXT},
    {"libGL", "glVertexPointer", h_glVertexPointer},
    {"libGL", "glColorPointer", h_glColorPointer},
    {"libGL", "glTexCoordPointer", h_glTexCoordPointer},
    {"libGL", "glNormalPointer", h_glNormalPointer},
    {"libGL", "glSecondaryColorPointer", h_glSecondaryColorPointer},
    {"libGL", "glSecondaryColorPointerEXT", h_glSecondaryColorPointer},
    {"libGL", "glFogCoordPointer", h_glFogCoordPointer},
    {"libGL", "glFogCoordPointerEXT", h_glFogCoordPointer},
    {"libGL", "glClientActiveTexture", h_glClientActiveTexture},
    {"libGL", "glClientActiveTextureARB", h_glClientActiveTexture},
    {"libGL", "glVertexAttribPointer", h_glVertexAttribPointer},
    {"libGL", "glVertexAttribPointerARB", h_glVertexAttribPointer},
    {"libGL", "glEnableVertexAttribArray", h_glEnableVertexAttribArray},
    {"libGL", "glEnableVertexAttribArrayARB", h_glEnableVertexAttribArray},
    {"libGL", "glDisableVertexAttribArray", h_glDisableVertexAttribArray},
    {"libGL", "glDisableVertexAttribArrayARB", h_glDisableVertexAttribArray},
    {"libGL", "glBindVertexArrayAPPLE", h_glBindVertexArrayAPPLE},
    {"libGL", "glDeleteVertexArraysAPPLE", h_glDeleteVertexArraysAPPLE},
    {"libGL", "glEnableClientState", h_glEnableClientState},
    {"libGL", "glDisableClientState", h_glDisableClientState},
    {"libGL", "glVertexArrayRangeAPPLE", h_gl_nop},
    {"libGL", "glFlushVertexArrayRangeAPPLE", h_gl_nop},
    {"libGL", "glVertexArrayParameteriAPPLE", h_gl_nop},
    {"libGL", "glDrawArrays", h_glDrawArrays},
    {"libGL", "glCallLists", h_glCallLists},
    {"libGL", "glGetUniformLocation", h_glGetUniformLocation},
    {"libGL", "glGetTexImage", h_glGetTexImage},
    {"libGL", "glArrayElement", h_glArrayElement},
    {"libGL", "glBindBuffer", h_glBindBuffer},
    {"libGL", "glBindBufferARB", h_glBindBuffer},
    {"libGL", "glBufferData", h_glBufferData},
    {"libGL", "glBufferDataARB", h_glBufferData},
    {"libGL", "glBufferSubData", h_glBufferSubData},
    {"libGL", "glBufferSubDataARB", h_glBufferSubData},
    {"libGL", "glGetBufferSubData", h_glGetBufferSubData},
    {"libGL", "glGetBufferSubDataARB", h_glGetBufferSubData},
    {"libGL", "glMapBuffer", h_glMapBuffer},
    {"libGL", "glMapBufferARB", h_glMapBuffer},
    {"libGL", "glUnmapBuffer", h_glUnmapBuffer},
    {"libGL", "glUnmapBufferARB", h_glUnmapBuffer},
    {"libGL", "glGetBufferParameteriv", h_glGetBufferParameteriv},
    {"libGL", "glGetBufferParameterivARB", h_glGetBufferParameteriv},
    {"libGL", "glGetBufferPointerv", h_glGetBufferPointerv},
    {"libGL", "glGetBufferPointervARB", h_glGetBufferPointerv},
    {"libGL", "glDeleteBuffers", h_glDeleteBuffers},
    {"libGL", "glDeleteBuffersARB", h_glDeleteBuffers},
    {"libGL", "glDrawElements", h_glDrawElements},
    {"libGL", "glDrawRangeElements", h_glDrawRangeElements},
    {"libGL", "glMultiDrawArrays", h_glMultiDrawArrays},
    {"libGL", "glMultiDrawArraysEXT", h_glMultiDrawArrays},
    {"libGL", "glMultiDrawElements", h_glMultiDrawElements},
    {"libGL", "glMultiDrawElementsEXT", h_glMultiDrawElements},
    {"libGL", "glGetPointerv", h_glGetPointerv},
    {"libGL", "glDrawRangeElementsEXT", h_glDrawRangeElements},
    {"libGL", "glInterleavedArrays", h_glInterleavedArrays},
    {"OpenGL", "CGLChoosePixelFormat", h_CGLChoosePixelFormat},
    {"OpenGL", "CGLDestroyPixelFormat", h_CGLDestroyPixelFormat},
    {"OpenGL", "CGLDescribePixelFormat", h_CGLDescribePixelFormat},
    {"OpenGL", "CGLCreateContext", h_CGLCreateContext},
    {"OpenGL", "CGLDestroyContext", h_CGLDestroyContext},
    {"OpenGL", "CGLSetCurrentContext", h_CGLSetCurrentContext},
    {"OpenGL", "CGLGetCurrentContext", h_CGLGetCurrentContext},
    {"OpenGL", "CGLSetOffScreen", h_CGLSetOffScreen},
    {"OpenGL", "CGLGetOffScreen", h_CGLGetOffScreen},
    {"OpenGL", "CGLFlushDrawable", h_CGLFlushDrawable},
    {"OpenGL", "CGLClearDrawable", h_CGLClearDrawable},
    {"OpenGL", "CGLSetSurface", h_CGLSetSurface},
    {"OpenGL", "CGLGetSurface", h_CGLGetSurface},
    {"OpenGL", "CGLSetParameter", h_CGLSetParameter},
    {"OpenGL", "CGLGetParameter", h_CGLGetParameter},
    {"OpenGL", "CGLEnable", h_CGLEnable},
    {"OpenGL", "CGLDisable", h_CGLDisable},
    {"OpenGL", "CGLIsEnabled", h_CGLIsEnabled},
    {"OpenGL", "CGLLockContext", h_CGLLockContext},
    {"OpenGL", "CGLUnlockContext", h_CGLUnlockContext},
    {"OpenGL", "CGLUpdateContext", h_CGLUpdateContext},
    {"OpenGL", "CGLGetPixelFormat", h_CGLGetPixelFormat},
    {"OpenGL", "CGLSetVirtualScreen", h_CGLSetVirtualScreen},
    {"OpenGL", "CGLGetVirtualScreen", h_CGLGetVirtualScreen},
    {"OpenGL", "CGLRetainContext", h_CGLRetainContext},
    {"OpenGL", "CGLReleaseContext", h_CGLReleaseContext},
    {"OpenGL", "CGLRetainPixelFormat", h_CGLRetainPixelFormat},
    {"OpenGL", "CGLReleasePixelFormat", h_CGLDestroyPixelFormat},
    {"OpenGL", "CGLGetContextRetainCount", h_CGLGetRetainCount},
    {"OpenGL", "CGLGetPixelFormatRetainCount", h_CGLGetPixelFormatRetainCount},
    {"OpenGL", "CGLErrorString", h_CGLErrorString},
    {"OpenGL", "CGLGetVersion", h_CGLGetVersion},
    {"OpenGL", "CGLSetFullScreen", h_CGLSetFullScreen},
    {"OpenGL", "CGLSetFullScreenOnDisplay", h_CGLSetFullScreen},
    {"OpenGL", "CGLQueryRendererInfo", h_CGLQueryRendererInfo},
    {"OpenGL", "CGLDescribeRenderer", h_CGLDescribeRenderer},
    {"OpenGL", "CGLDestroyRendererInfo", h_CGLDestroyRendererInfo},
    {"AGL", "aglChoosePixelFormat", h_aglChoosePixelFormat},
    {"AGL", "aglDestroyPixelFormat", h_aglDestroyPixelFormat},
    {"AGL", "aglCreateContext", h_aglCreateContext},
    {"AGL", "aglDestroyContext", h_aglDestroyContext},
    {"AGL", "aglSetCurrentContext", h_aglSetCurrentContext},
    {"AGL", "aglGetCurrentContext", h_aglGetCurrentContext},
    {"AGL", "aglSetOffScreen", h_aglSetOffScreen},
    {"AGL", "aglGetError", h_aglGetError},
    {"OpenGL", "CGLCreatePBuffer", h_CGLCreatePBuffer},
    {"OpenGL", "CGLDestroyPBuffer", h_CGLDestroyPBuffer},
    {"OpenGL", "CGLRetainPBuffer", h_CGLRetainPBuffer},
    {"OpenGL", "CGLReleasePBuffer", h_CGLReleasePBuffer},
    {"OpenGL", "CGLGetPBufferRetainCount", h_CGLGetPBufferRetainCount},
    {"OpenGL", "CGLDescribePBuffer", h_CGLDescribePBuffer},
    {"OpenGL", "CGLSetPBuffer", h_CGLSetPBuffer},
    {"OpenGL", "CGLGetPBuffer", h_CGLGetPBuffer},
    {"OpenGL", "CGLTexImagePBuffer", h_CGLTexImagePBuffer},
    {"OpenGL", "CGLTexImageIOSurface2D", h_CGLTexImageIOSurface2D},
    {"AGL", "aglCreatePBuffer", h_aglCreatePBuffer},
    {"AGL", "aglDestroyPBuffer", h_aglDestroyPBuffer},
    {"AGL", "aglDescribePBuffer", h_aglDescribePBuffer},
    {"AGL", "aglSetPBuffer", h_aglSetPBuffer},
    {"AGL", "aglGetPBuffer", h_aglGetPBuffer},
    {"AGL", "aglTexImagePBuffer", h_aglTexImagePBuffer},
    {"AGL", "aglSwapBuffers", h_aglSwapBuffers},
    {"AGL", "aglSetDrawable", h_aglSetDrawable},
    {"AGL", "aglGetDrawable", h_aglGetDrawable},
    {"AGL", "aglUpdateContext", h_aglUpdateContext},
    {"AGL", "aglSetInteger", h_aglSetInteger},
    {"AGL", "aglGetInteger", h_aglGetInteger},
    {"AGL", "aglEnable", h_aglEnable},
    {"AGL", "aglDisable", h_aglDisable},
    {"AGL", "aglIsEnabled", h_aglIsEnabled},
    {"AGL", "aglDescribePixelFormat", h_aglDescribePixelFormat},
    {"AGL", "aglQueryRendererInfo", h_aglQueryRendererInfo},
    {"AGL", "aglQueryRendererInfoForCGDirectDisplayIDs", h_aglQueryRendererInfo},
    {"AGL", "aglNextRendererInfo", h_aglNextRendererInfo},
    {"AGL", "aglDescribeRenderer", h_aglDescribeRenderer},
    {"AGL", "aglDestroyRendererInfo", h_aglTrue},
    {"AGL", "aglGetCGLContext", h_aglGetCGLContext},
    {"AGL", "aglGetCGLPixelFormat", h_aglGetCGLPixelFormat},
    {"AGL", "aglSurfaceTexture", h_aglSurfaceTexture},
    {"AGL", "aglSetFullScreen", h_aglSetFullScreen},
};

#define NSPEC ((u32)(sizeof g_spec / sizeof g_spec[0]))

static CGLRendererInfoObj renderer_info_of(u32 g) {
    (void)g;
    static CGLRendererInfoObj ri;
    GLint n;
    if (!ri) CGLQueryRendererInfo(0xffffffffu, &ri, &n);
    return g ? ri : 0;
}

static void gl_key(const char *file, char *k, size_t kl) {
    char *d;
    snprintf(k, kl, "%s", file);
    if ((d = strstr(k, ".prebridge"))) *d = 0;
    if ((d = strstr(k, ".dylib"))) *d = 0;
}

int gl_wants(const char *file) {
    char k[64];
    gl_key(file, k, sizeof k);
    return !strcmp(k, "libGL") || !strcmp(k, "OpenGL") || !strcmp(k, "AGL");
}

/* While library file is loaded at text: the first instruction of each GL, CGL and AGL function becomes a host call
   to its version here. lookup finds a symbol's offset. */
void gl_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx) {
    char k[64], sym[96];
    u32 i, v, n = 0;
    gl_key(file, k, sizeof k);
    if (strcmp(k, "libGL") && strcmp(k, "OpenGL") && strcmp(k, "AGL")) return;
    if (getenv("PPCX_NO_GL")) return;
    for (i = 0; i < NSPEC; i++) { /* (wherever 10.6 exports it: CGLSetCurrentContext is libGL's) */
        snprintf(sym, sizeof sym, "_%s", g_spec[i].name);
        if (!(v = lookup(ctx, sym))) continue;
        /* (one word: see HC_RET) */
        st32(text + v, 0x04000000u | HC_RET | (SPEC_BASE + i));
        n++;
    }
    if (!strcmp(k, "libGL"))
        for (i = 0; i < NGLT; i++) {
            u32 j;
            int sp = 0;
            for (j = 0; j < NSPEC && !sp; j++)
                if (!strcmp(g_spec[j].name, g_glx_tab[i].name)) sp = 1;
            if (sp) continue;
            snprintf(sym, sizeof sym, "_%s", g_glx_tab[i].name);
            if (!(v = lookup(ctx, sym))) continue;
            st32(text + v, 0x04000000u | HC_RET | (GL_BASE + i));
            n++;
        }
    TR(1, "[gl] %s: %u functions replayed on the host's OpenGL\n", k, n);
}

static int gl_spec_index(const char *nm) {
    u32 i;
    for (i = 0; i < NSPEC; i++)
        if (!strcmp(g_spec[i].name, nm)) return (int)i;
    return -1;
}

static void gl_spec_run(cpu_t *c, u32 i) {
    if (t_cur && g_spec[i].fn != h_glFlush && g_spec[i].fn != h_glFinish && strncmp(g_spec[i].name, "agl", 3) &&
        strncmp(g_spec[i].name, "CGL", 3))
        t_cur->sdirty = 1;
    g_spec[i].fn(c);
    {
        static int el = -1;
        if (el < 0) el = getenv("PPCX_GLERRLOG") ? 1 : 0;
        if (el && t_cur && strcmp(g_spec[i].name, "glGetError")) {
            GLenum er = glGetError();
            if (er) fprintf(stderr, "[glerr] %s -> %#x [ctx %08x]\n", g_spec[i].name, er, t_cur->g);
        }
    }
}

static int gl_call1(cpu_t *c, u32 n);

/* PPCX_GLTIME=1: host time spent in each gl function (and waiting for the GL lock), the busiest printed every
   2 s - where a frame's time goes (diagnostic) */
static void gl_time_add(u32 n, double dt) {
    static double tot[4096];
    static unsigned long cnt[4096];
    static double last, wall0;
    struct timespec ts;
    double now;
    u32 i = n - GL_BASE;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    now = ts.tv_sec + ts.tv_nsec / 1e9;
    if (!wall0) wall0 = now;
    if (i < 4096) {
        tot[i] += dt;
        cnt[i]++;
    }
    if (now - last >= 2.0) {
        int k, best[8] = {-1, -1, -1, -1, -1, -1, -1, -1}, j;
        for (k = 0; k < 4096; k++)
            if (tot[k] > 0)
                for (j = 0; j < 8; j++)
                    if (best[j] < 0 || tot[k] > tot[best[j]]) {
                        memmove(best + j + 1, best + j, (7 - j) * sizeof(int));
                        best[j] = k;
                        break;
                    }
        fprintf(stderr, "[gltime] %.1f s:", now - wall0);
        for (j = 0; j < 8 && best[j] >= 0; j++) {
            u32 m = (u32)best[j] + GL_BASE;
            const char *nm = m < GL_BASE + NGLT
                                 ? g_glx_tab[m - GL_BASE].name
                                 : (m >= SPEC_BASE && m < SPEC_BASE + NSPEC ? g_spec[m - SPEC_BASE].name : "?");
            fprintf(stderr, " %s %.0f ms (%lu)", nm, tot[best[j]] * 1000, cnt[best[j]]);
        }
        fprintf(stderr, "\n");
        memset(tot, 0, sizeof tot);
        memset(cnt, 0, sizeof cnt);
        last = now;
    }
}

int gl_call(cpu_t *c, u32 n) {
    int r;
    static int tm = -1;
    struct timespec t0, t1;
    if (n != GLI_CALL && !(n >= GL_BASE && n < SPEC_BASE + NSPEC)) return -1;
    if (tm < 0) tm = getenv("PPCX_GLTIME") ? 1 : 0;
    if (tm) clock_gettime(CLOCK_MONOTONIC, &t0);
    if (!METAL)
        r = gl_call1(c, n);
    else {
        gm_enter();
        r = gl_call1(c, n);
        gm_leave();
    }
    if (tm && n != GLI_CALL) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        gl_time_add(n, (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
    }
    return r;
}

static int gl_call1(cpu_t *c, u32 n) {
    /* its context destroyed on another thread */
    if (t_cur && (t_cur->gen != t_cur_gen || !t_cur->g)) {
        t_cur = 0;
        t_ctx_released = 1;
    }
    if (n == GLI_CALL) {
        gl_gli(c);
        return 0;
    }
    if (n >= GL_BASE && n < GL_BASE + NGLT) {
        /* a released context current on this thread: let go of it (its GLES context stayed bound to this thread,
           and the next film's context drew nothing), and do nothing until the thread takes another */
        if (t_cur && t_cur->released) {
            ctx_current(0);
            t_ctx_released = 1;
        }
        if (t_ctx_released) {
            R(3) = 0;
            return 0;
        }
        gl_generic(c, n - GL_BASE);
        return 0;
    }
    if (n >= SPEC_BASE && n < SPEC_BASE + NSPEC) {
        {
            static unsigned char seen[256];
            u32 i = n - SPEC_BASE;
            if (i < 256 && seen[i] < 3) {
                seen[i]++;
                GLTR("[gl] %s(%llx, %llx, %llx, %llx)\n", g_spec[i].name, (u64)R(3), (u64)R(4), (u64)R(5), (u64)R(6));
            }
        }
        /* (gl*, not CGL or AGL: as above) */
        if (g_spec[n - SPEC_BASE].name[0] == 'g' && g_spec[n - SPEC_BASE].fn != h_glGetString) {
            if (t_cur && t_cur->released) {
                ctx_current(0);
                t_ctx_released = 1;
            }
            if (t_ctx_released) {
                R(3) = 0;
                return 0;
            }
        }
        g_spec[n - SPEC_BASE].fn(c);
        return 0;
    }
    return -1;
}

/* SIGUSR2 (prof.c): the GL contexts, where they draw */
void gl_ctx_dump(FILE *o) {
    int i;
    for (i = 0; i < NCTX; i++) {
        glctx_t *x = &g_contexts[i];
        if (!x->g) continue;
        fprintf(o,
            "[glctx] %08x: window %llu port %08llx surface %llu at %d,%d size %ux%u (drawable %dx%d) dbl %d swaps %d off %08llx %s\n",
            x->g, (u64)x->dwid, (u64)x->dport, (u64)x->dsid, x->dx, x->dy, x->ow, x->oh, x->fw, x->fh, x->dbl, x->swaps,
            (u64)x->obase,
            x->mdraw ? "metal"
            : x->fbo ? "fbo"
                     : "-");
    }
    /* PPCX_CSDUMP=dir: each client-storage texture's memory as a PPM there (debugging) */
    if (getenv("PPCX_CSDUMP")) {
        pthread_mutex_lock(&g_surface_lock);
        for (i = 0; i < g_nsurface_textures; i++) {
            cstex_t *e = &g_surface_textures[i];
            char fn[512];
            FILE *f;
            int y, xx;
            size_t rb = (size_t)(e->row ? e->row : e->w) * 4;
            if (!mem_mapped(e->mem, ga_of((rb * (size_t)e->h)))) continue;
            snprintf(fn, sizeof fn, "%s/cs_%u_%d.ppm", getenv("PPCX_CSDUMP"), e->tex, getpid());
            if (!(f = fopen(fn, "wb"))) continue;
            fprintf(f, "P6 %d %d 255\n", e->w, e->h);
            for (y = 0; y < e->h; y++)
                for (xx = 0; xx < e->w; xx++) {
                    const u8 *p = (const u8 *)GPTR(e->mem) + (size_t)y * rb + (size_t)xx * 4;
                    u8 rgb[3];
                    /* (big-endian ARGB in memory) */
                    if (e->f == GL_BGRA && e->ty == GL_UNSIGNED_INT_8_8_8_8_REV) {
                        rgb[0] = p[1];
                        rgb[1] = p[2];
                        rgb[2] = p[3];
                    } else {
                        rgb[0] = p[0];
                        rgb[1] = p[1];
                        rgb[2] = p[2];
                    }
                    fwrite(rgb, 1, 3, f);
                }
            fclose(f);
            {
                int amin = 255, amax = 0, bmin = 255, bmax = 0;
                for (y = 0; y < e->h; y += 7)
                    for (xx = 0; xx < e->w; xx += 7) {
                        const u8 *p = (const u8 *)GPTR(e->mem) + (size_t)y * rb + (size_t)xx * 4;
                        if (p[0] < amin) amin = p[0];
                        if (p[0] > amax) amax = p[0];
                        if (p[3] < bmin) bmin = p[3];
                        if (p[3] > bmax) bmax = p[3];
                    }
                fprintf(o, "[cs] texture %u (%dx%d, format %#x type %#x) dumped to %s; byte 0 %d..%d, byte 3 %d..%d\n",
                    e->tex, e->w, e->h, e->f, e->ty, fn, amin, amax, bmin, bmax);
            }
        }
        pthread_mutex_unlock(&g_surface_lock);
    }
}

/* the main thread's next event pull: a frame held back by off_readback is shown (cgs_win.h ev_next_guest) */
void gl_present_pending(void) {
    if (!g_rb_pending) return;
    g_rb_pending = 0;
    if (t_cur && t_cur->rb_pend && !t_cur->released) { /* (as a GL call: under the GL lock, its context bound) */
        if (METAL) gm_enter();
        g_rbwhy = "pending";
        off_readback_(t_cur, 1);
        if (METAL) gm_leave();
    }
}
