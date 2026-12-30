/* glmetal.c - hardware OpenGL for ppcx on Macs whose OpenGL has no accelerated renderer (a macOS virtual
   machine: Metal reaches the host GPU through the paravirtual device, OpenGL there is Apple's software
   renderer only). The same libraries as rhost's r2metal.c, built for arm64: gl4es (OpenGL 1.x/2.x and
   fixed function on OpenGL ES) on ANGLE's Metal backend (libEGL / libGLESv2), from PPCX_GL_DIR (default
   /Library/Behistun/gl/arm64). gl.c's own design stays: every guest context draws into an off-screen
   framebuffer that is read back into its window or memory, so a context here needs only a small pbuffer to be
   current on.

   PPCX_GL=metal forces this path, PPCX_GL=host turns it off; unset, it is used when the host's OpenGL has no
   hardware renderer and the libraries load. PPCX_GL_ES=2: GLES 2 contexts (default 3).

   Threads (as r2metal): CGL lets an app use one context from several threads; EGL binds a context to one
   thread at a time and gl4es keeps one global state. So the GL calls are serialised under g_gl_lock (gm_enter /
   gm_leave around gl_call), the caller's gl4es state is activated on the way in, and a context bound on
   another thread is handed over: the waiter counts itself in want, and that thread lets go at the end of its
   current call (or at its next system call, gm_idle). */
#include "ppcx.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;
typedef int EGLint;
#define EGL_NONE 0x3038

static struct {
    EGLDisplay (*getPlatformDisplay)(int, void *, const EGLint *);
    unsigned (*initialize)(EGLDisplay, EGLint *, EGLint *);
    unsigned (*chooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLSurface (*createPbuffer)(EGLDisplay, EGLConfig, const EGLint *);
    unsigned (*destroySurface)(EGLDisplay, EGLSurface);
    EGLContext (*createContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    unsigned (*destroyContext)(EGLDisplay, EGLContext);
    unsigned (*makeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLint (*getError)(void);
    void *(*getProcAddress)(const char *);
} egl;

static struct {
    void *(*NewGLState)(void *shared, int es2only);
    void (*ActivateGLState)(void *);
    void (*DeleteGLState)(void *);
    void (*set_getprocaddress)(void *(*)(const char *));
    void (*set_getmainfbsize)(void (*)(int *, int *));
    void (*initialize)(void);
    void *(*proc)(const char *);
} g4;

static void (*es_flush)(void);

typedef struct gm_ctx {
    /* cur_pb: the surface EGL has bound with it */
    EGLContext ctx;
    EGLSurface pb, cur_pb;
    void *gst;
    pthread_t owner; /* the thread EGL has it current on */
    int want; /* threads waiting for it */
    int fbw, fbh; /* the size gl.c draws at (gl4es's "main framebuffer") */
    int dbg; /* PPCX_GL_DEBUG: ANGLE's messages hooked up */
    int synced; /* GLES's viewport made gl4es's (sync_viewport) */
    /* its share group (a number: a freed context's address may come again) */
    unsigned group;
} gm_ctx;

static int g_state = -1; /* -1 not tried, 0 off, 1 on */
static EGLDisplay g_display;
static EGLConfig g_config;
static pthread_mutex_t g_init = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_gl_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_bigcv = PTHREAD_COND_INITIALIZER;
static gm_ctx *g_g4cur; /* whose gl4es state is active */
static __thread gm_ctx *t_want, *t_bound; /* this thread's current context; the one EGL has current here */
static __thread int t_depth, t_counted, t_seen;
/* threads that ever bound a context; set once two did (or a bind waited): idle threads let go */
static int g_binders, g_multi;
static int g_threads;

static void angle_msg(unsigned src, unsigned type, unsigned id, unsigned sev, int len, const char *msg, const void *u) {
    /* (msg is not NUL-terminated) */
    (void)src;
    (void)id;
    fprintf(stderr, "ppcx: [angle] ctx %p type %#x sev %#x: %.*s\n", u, type, sev, len > 0 ? len : 0, msg);
}

static int gm_trace_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_GMTRACE") != 0;
    return v;
}

static void *load_symbol(void *h, const char *n) {
    void *f = h ? dlsym(h, n) : 0;
    if (!f) fprintf(stderr, "ppcx: [metal] missing %s\n", n);
    return f;
}

static void *gles_proc(const char *n) {
    return egl.getProcAddress(n);
}

static void fbsize(int *w, int *h) {
    gm_ctx *c = t_want;
    *w = c && c->fbw ? c->fbw : 16;
    *h = c && c->fbh ? c->fbh : 16;
}

static int gles_version(void) {
    const char *e = getenv("PPCX_GL_ES");
    return e && atoi(e) == 2 ? 2 : 3;
}

static void *g_libgl4es; /* libgl4es (gm_es_stex's name lookups) */

static int gm_load(void) {
    const char *dir = getenv("PPCX_GL_DIR") ? getenv("PPCX_GL_DIR") : "/Library/Behistun/gl/arm64";
    char p[1024];
    void *hes, *hegl, *hg4;
    snprintf(p, sizeof p, "%s/libGLESv2.dylib", dir);
    hes = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    snprintf(p, sizeof p, "%s/libEGL.dylib", dir);
    hegl = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    snprintf(p, sizeof p, "%s/libgl4es.dylib", dir);
    hg4 = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    g_libgl4es = hg4;
    if (!hes || !hegl || !hg4) {
        if (getenv("PPCX_GL")) fprintf(stderr, "ppcx: [metal] libraries missing in %s (%s)\n", dir, dlerror());
        return 0;
    }
    *(void **)&egl.getPlatformDisplay = load_symbol(hegl, "eglGetPlatformDisplayEXT");
    *(void **)&egl.initialize = load_symbol(hegl, "eglInitialize");
    *(void **)&egl.chooseConfig = load_symbol(hegl, "eglChooseConfig");
    *(void **)&egl.createPbuffer = load_symbol(hegl, "eglCreatePbufferSurface");
    *(void **)&egl.destroySurface = load_symbol(hegl, "eglDestroySurface");
    *(void **)&egl.createContext = load_symbol(hegl, "eglCreateContext");
    *(void **)&egl.destroyContext = load_symbol(hegl, "eglDestroyContext");
    *(void **)&egl.makeCurrent = load_symbol(hegl, "eglMakeCurrent");
    *(void **)&egl.getError = load_symbol(hegl, "eglGetError");
    *(void **)&egl.getProcAddress = load_symbol(hegl, "eglGetProcAddress");
    *(void **)&g4.NewGLState = load_symbol(hg4, "NewGLState");
    *(void **)&g4.ActivateGLState = load_symbol(hg4, "ActivateGLState");
    *(void **)&g4.DeleteGLState = load_symbol(hg4, "DeleteGLState");
    *(void **)&g4.set_getprocaddress = load_symbol(hg4, "set_getprocaddress");
    *(void **)&g4.set_getmainfbsize = load_symbol(hg4, "set_getmainfbsize");
    *(void **)&g4.initialize = load_symbol(hg4, "initialize_gl4es");
    *(void **)&g4.proc = load_symbol(hg4, "gl4es_glXGetProcAddress");
    return egl.getPlatformDisplay && egl.initialize && egl.chooseConfig && egl.createPbuffer && egl.createContext &&
           egl.makeCurrent && egl.getProcAddress && g4.NewGLState && g4.ActivateGLState && g4.proc && g4.initialize;
}

static int gm_init(void) {
    EGLint da[] = {0x3203 /* PLATFORM_ANGLE_TYPE */, 0x3489 /* METAL */, EGL_NONE};
    EGLint ca[] = {0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3025, 24, 0x3026, 8, 0x3033, 0x0001 /* PBUFFER */,
        0x3040, 0x0004 /* ES2 */, EGL_NONE};
    EGLint ma, mi, n = 0;
    if (!gm_load()) return 0;
    g_display = egl.getPlatformDisplay(0x3202 /* PLATFORM_ANGLE */, 0, da);
    if (!g_display || !egl.initialize(g_display, &ma, &mi)) {
        fprintf(stderr, "ppcx: [metal] ANGLE's Metal display did not initialize (%#x)\n",
            egl.getError ? egl.getError() : 0);
        return 0;
    }
    if (!egl.chooseConfig(g_display, ca, &g_config, 1, &n) || !n) {
        fprintf(stderr, "ppcx: [metal] no RGBA8/D24S8 pbuffer config\n");
        return 0;
    }
    *(void **)&es_flush = egl.getProcAddress("glFlush");
    { /* gl4es probes the GLES it runs on once, with a context current (that context stays: gl4es's default
         state was made with it) */
        EGLint pa[] = {0x3057, 16, 0x3056, 16, EGL_NONE}, cx[] = {0x3098, gles_version(), EGL_NONE};
        EGLSurface s = egl.createPbuffer(g_display, g_config, pa);
        EGLContext c = egl.createContext(g_display, g_config, 0, cx);
        if (!s || !c || !egl.makeCurrent(g_display, s, s, c)) {
            fprintf(stderr, "ppcx: [metal] bootstrap context failed (%#x)\n", egl.getError());
            return 0;
        }
        if (!getenv("LIBGL_NOBANNER")) setenv("LIBGL_NOBANNER", "1", 0);
        g4.set_getprocaddress(gles_proc);
        g4.set_getmainfbsize(fbsize);
        g4.initialize();
        {
            const char *(*gs)(unsigned) = (const char *(*)(unsigned))g4.proc("glGetString");
            const char *(*es)(unsigned) = (const char *(*)(unsigned))egl.getProcAddress("glGetString");
            if (getenv("PPCX_GLTRACE") || getenv("PPCX_GL"))
                fprintf(stderr, "ppcx: [metal] OpenGL through gl4es on ANGLE/Metal: %s | %s (%s)\n",
                    gs ? gs(0x1F01) : "?", gs ? gs(0x1F02) : "?", es ? es(0x1F01) : "?");
        }
        egl.makeCurrent(g_display, 0, 0, 0);
    }
    return 1;
}

static int host_accelerated(void) {
    void *h = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY);
    int (*q)(unsigned, void **, int *), (*d)(void *, int, int, int *), (*x)(void *);
    void *ri = 0;
    int n = 0, i, acc = 0;
    if (!h) return 1;
    *(void **)&q = dlsym(h, "CGLQueryRendererInfo");
    *(void **)&d = dlsym(h, "CGLDescribeRenderer");
    *(void **)&x = dlsym(h, "CGLDestroyRendererInfo");
    if (!q || !d || q(0xffffffffu, &ri, &n) || !ri) return 1;
    for (i = 0; i < n; i++) {
        int v = 0;
        if (!d(ri, i, 73 /* kCGLRPAccelerated */, &v) && v) acc = 1;
    }
    if (x) x(ri);
    return acc;
}

int gm_on(void) {
    if (g_state < 0) {
        pthread_mutex_lock(&g_init);
        if (g_state < 0) {
            const char *m = getenv("PPCX_GL");
            int want = m ? !strcmp(m, "metal") : !host_accelerated();
            g_state = want ? gm_init() : 0;
            if (want && !g_state && m)
                fprintf(stderr, "ppcx: [metal] falling back to the host's OpenGL\n");
            else if (g_state && !m)
                fprintf(stderr,
                    "ppcx: [metal] the host's OpenGL has no hardware renderer: OpenGL goes through Metal (PPCX_GL=host turns this off)\n");
        }
        pthread_mutex_unlock(&g_init);
    }
    return g_state;
}

void *gm_proc(const char *n) {
    return g4.proc ? g4.proc(n) : 0;
}

unsigned gm_es_px(int x, int y) {
    static void (*rp)(int, int, int, int, unsigned, unsigned, void *);
    unsigned v = 0;
    if (!rp) *(void **)&rp = egl.getProcAddress("glReadPixels");
    if (rp) rp(x, y, 1, 1, 0x1908, 0x1401, &v);
    return v;
}

void gm_es_probe(void) {
    static void (*cc)(float, float, float, float), (*cl)(unsigned);
    if (!cc) {
        *(void **)&cc = egl.getProcAddress("glClearColor");
        *(void **)&cl = egl.getProcAddress("glClear");
    }
    cc(1, 0, 0, 1);
    cl(0x4000);
}

void *gm_es_cur(void) {
    static void *(*gc)(void);
    if (!gc) *(void **)&gc = dlsym(RTLD_DEFAULT, "eglGetCurrentContext");
    return gc ? gc() : 0;
}

int gm_es_fb(void) {
    static void (*gi)(unsigned, int *);
    int v = -1;
    if (!gi) *(void **)&gi = egl.getProcAddress("glGetIntegerv");
    if (gi) gi(0x8CA6, &v);
    return v;
}

void *gm_ctx_new(void *share) {
    gm_ctx *s = share, *c = calloc(1, sizeof *c);
    EGLint pa[] = {0x3057, 16, 0x3056, 16, EGL_NONE}, cx[] = {0x3098, gles_version(), EGL_NONE};
    if (!c) return 0;
    c->pb = egl.createPbuffer(g_display, g_config, pa);
    c->ctx = egl.createContext(g_display, g_config, s ? s->ctx : 0, cx);
    c->gst = g4.NewGLState(s && !getenv("PPCX_GL_NOSHARESTATE") ? s->gst : 0, 0);
    if (gm_trace_on())
        fprintf(stderr, "[gm] new %p (ctx %p pb %p state %p, share %p)\n", (void *)c, c->ctx, c->pb, c->gst, (void *)s);
    if (!c->pb || !c->ctx || !c->gst) {
        fprintf(stderr, "ppcx: [metal] context failed (%#x)\n", egl.getError());
        free(c);
        return 0;
    }
    {
        static unsigned groups;
        c->group = s && !getenv("PPCX_GL_NOSHARESTATE") ? s->group : __sync_add_and_fetch(&groups, 1);
    }
    return c;
}

int gm_same_group(void *a, void *b) {
    gm_ctx *x = a, *y = b;
    return x && y && x->group == y->group;
}

/* gl4es keeps the viewport and scissor box it believes GLES has (a new state takes the "main framebuffer" size)
   and skips a glViewport that matches; GLES set them to the surface at the context's first eglMakeCurrent, on
   its 16x16 placeholder. So a second context's guest glViewport(0, 0, w, h) was skipped and it drew into a
   16x16 corner (nothing where it was read back: Build-a-lot 2's black window). After a context is first bound,
   and when its surface changes, GLES gets what gl4es believes. */
static void sync_viewport(void) {
    static void (*g_gi)(unsigned, int *), (*e_vp)(int, int, int, int), (*e_sc)(int, int, int, int);
    int v[4] = {0}, b[4] = {0};
    if (!g_gi) {
        *(void **)&g_gi = g4.proc("glGetIntegerv");
        *(void **)&e_vp = egl.getProcAddress("glViewport");
        *(void **)&e_sc = egl.getProcAddress("glScissor");
    }
    if (!g_gi || !e_vp || !e_sc) return;
    g_gi(0x0BA2, v);
    g_gi(0x0C10, b);
    if (v[2] > 0 && v[3] > 0) e_vp(v[0], v[1], v[2], v[3]);
    if (b[2] > 0 && b[3] > 0) e_sc(b[0], b[1], b[2], b[3]);
}

/* Makes c the calling thread's GLES context (0: none). One that another thread has is waited for, half a second at
   most. */
static void ctx_bind(gm_ctx *c) {
    pthread_t me = pthread_self();
    if (t_bound == c && (!c || (c->owner == me && c->cur_pb == c->pb))) goto st;
    if (c && c->owner && c->owner != me) { /* current on another thread: wait for it to let go */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 500000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        c->want++;
        while (c->owner && c->owner != me)
            if (pthread_cond_timedwait(&g_bigcv, &g_gl_lock, &ts)) break;
        c->want--;
        if (c->owner && c->owner != me) g_multi = 1;
        if (c->owner && c->owner != me) {
            static int n;
            if (n++ < 20)
                fprintf(stderr, "ppcx: [metal] context %p: waited 500 ms for another thread (%p) to let go\n",
                    (void *)c, (void *)c->owner);
        }
    }
    if (!c) {
        egl.makeCurrent(g_display, 0, 0, 0);
        if (t_bound && t_bound->owner == me) {
            t_bound->owner = 0;
            pthread_cond_broadcast(&g_bigcv);
        }
        t_bound = 0;
        return;
    }
    if (gm_trace_on()) fprintf(stderr, "[gm] bind %p (ctx %p pb %p state %p)\n", (void *)c, c->ctx, c->pb, c->gst);
    if (!egl.makeCurrent(g_display, c->pb, c->pb, c->ctx)) {
        static int n;
        if (n++ < 20) fprintf(stderr, "ppcx: [metal] eglMakeCurrent failed %#x\n", egl.getError());
        goto st;
    }
    if (t_bound && t_bound != c && t_bound->owner == me) {
        t_bound->owner = 0;
        pthread_cond_broadcast(&g_bigcv);
    }
    c->owner = me;
    t_bound = c;
    c->cur_pb = c->pb;
    if (!t_seen) {
        t_seen = 1;
        if (__sync_add_and_fetch(&g_binders, 1) > 1) g_multi = 1;
    }
    if (!c->dbg && getenv("PPCX_GL_DEBUG")) {
        void (*cb)(void *, const void *) =
            (void (*)(void *, const void *))egl.getProcAddress("glDebugMessageCallbackKHR");
        void (*en)(unsigned) = (void (*)(unsigned))egl.getProcAddress("glEnable");
        c->dbg = 1;
        if (cb && en) {
            en(0x92E0);
            en(0x8242);
            cb((void *)angle_msg, c);
        }
    }
st:
    if (c && g_g4cur != c) {
        if (gm_trace_on()) fprintf(stderr, "[gm] activate %p\n", (void *)c);
        g4.ActivateGLState(c->gst);
        g_g4cur = c;
    }
    if (c && !c->synced && t_bound == c) {
        c->synced = 1;
        sync_viewport();
    }
}

/* Frees a context with its gl4es state, layer and buffers. */
void gm_ctx_free(void *p) {
    gm_ctx *c = p;
    if (!c) return;
    if (t_want == c) t_want = 0;
    if (t_bound == c) ctx_bind(0);
    if (g_g4cur == c) g_g4cur = 0;
    if (c->owner && c->owner != pthread_self()) return; /* (current on another thread: kept) */
    /* gl4es frees the state's textures, programs and buffers with GLES calls - in the GLES context current then.
       With another context's bound there (the next film's, on the same thread), its texture 1 and its shaders
       went: Zoo Tycoon 2's films after the first drew nothing. The state is freed in its own GLES context;
       the thread's binding is made again at its next call. */
    {
        gm_ctx *keep = t_bound;
        int own = egl.makeCurrent(g_display, c->pb, c->pb, c->ctx);
        if (own) g4.ActivateGLState(c->gst);
        if (own || getenv("PPCX_GM_FREE_ANYWHERE")) g4.DeleteGLState(c->gst);
        g_g4cur = 0;
        egl.makeCurrent(g_display, 0, 0, 0);
        if (keep && keep != c && keep->owner == pthread_self()) {
            if (egl.makeCurrent(g_display, keep->cur_pb, keep->cur_pb, keep->ctx)) {
                g4.ActivateGLState(keep->gst);
                g_g4cur = keep;
            }
        } else {
            t_bound = 0;
        }
    }
    egl.destroyContext(g_display, c->ctx);
    egl.destroySurface(g_display, c->pb);
    free(c);
}

/* the context's pbuffer made w x h (gl.c draws into it): a new one, bound if the context is current here */
int gm_resize(void *p, int w, int h) {
    gm_ctx *c = p;
    EGLint pa[] = {0x3057, w, 0x3056, h, EGL_NONE};
    EGLSurface old, nb;
    if (!c || w <= 0 || h <= 0) return 0;
    old = c->pb;
    if (!(nb = egl.createPbuffer(g_display, g_config, pa))) {
        fprintf(stderr, "ppcx: [metal] pbuffer %dx%d failed %#x\n", w, h, egl.getError());
        return 0;
    }
    c->pb = nb;
    if (t_bound == c && c->owner == pthread_self() && egl.makeCurrent(g_display, nb, nb, c->ctx)) {
        c->cur_pb = nb;
        if (g_g4cur == c) sync_viewport();
    }
    if (gm_trace_on())
        fprintf(stderr, "[gm] resize %p to %dx%d: pb %p (bound %d)\n", (void *)c, w, h, nb, c->cur_pb == nb);
    else if (c->owner && c->owner != pthread_self()) { /* (bound elsewhere: takes the new one at its next bind) */
    }
    if (old && c->cur_pb != old) egl.destroySurface(g_display, old); /* (still bound on another thread: kept) */
    return 1;
}

/* a thread that ends with a context current lets go of it (else a thread waiting for that context waited
   500 ms at every bind: Vue 5 Esprit's views after a render thread ended) */
static pthread_key_t g_exitkey;

static void gm_thread_gone(void *v) {
    (void)v;
    pthread_mutex_lock(&g_gl_lock);
    if (t_bound && t_bound->owner == pthread_self()) {
        egl.makeCurrent(g_display, 0, 0, 0);
        t_bound->owner = 0;
        pthread_cond_broadcast(&g_bigcv);
    }
    t_bound = 0;
    t_want = 0;
    if (t_counted) {
        t_counted = 0;
        __sync_fetch_and_sub(&g_threads, 1);
    }
    pthread_mutex_unlock(&g_gl_lock);
}

static void gm_exitkey_make(void) {
    pthread_key_create(&g_exitkey, gm_thread_gone);
}

void gm_current(void *p) { /* (called inside gm_enter) */
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (p && !getenv("PPCX_GM_NOEXITKEY")) {
        pthread_once(&once, gm_exitkey_make);
        if (!pthread_getspecific(g_exitkey)) pthread_setspecific(g_exitkey, (void *)1);
    }
    t_want = p;
    ctx_bind(t_want);
}

/* (made current on this thread) */
int gm_is_bound(void *p) {
    return p && t_bound == (gm_ctx *)p && ((gm_ctx *)p)->owner == pthread_self();
}

void gm_fbsize(void *p, int w, int h) {
    gm_ctx *c = p;
    if (c) {
        c->fbw = w;
        c->fbh = h;
    }
}

void gm_enter(void) {
    if (t_depth++) return;
    if (pthread_mutex_trylock(&g_gl_lock)) { /* (busy: its holder may wait for this thread's GPU work) */
        if (t_bound && t_bound->owner == pthread_self() && es_flush) es_flush();
        pthread_mutex_lock(&g_gl_lock);
    }
    if (t_want && (t_bound != t_want || t_want->owner != pthread_self() || t_want->cur_pb != t_want->pb))
        ctx_bind(t_want);
    else if (t_want && g_g4cur != t_want) {
        g4.ActivateGLState(t_want->gst);
        g_g4cur = t_want;
    }
}

/* Unbind the current thread's EGL context (called while holding g_gl_lock) without clearing t_want,
   so a thread blocking in CGLLockContext or releasing via CGLUnlockContext never leaves c->owner
   pinned across threads (preventing 500 ms ctx_bind stalls and EGL_BAD_ACCESS 0x3002). */
void gm_unbind(void) {
    if (t_bound && t_bound->owner == pthread_self()) {
        if (es_flush) es_flush();
        egl.makeCurrent(g_display, 0, 0, 0);
        t_bound->owner = 0;
        t_bound = 0;
        pthread_cond_broadcast(&g_bigcv);
    }
}

void gm_leave(void) {
    if (--t_depth) return;
    if (t_want && !t_counted) {
        t_counted = 1;
        __sync_fetch_and_add(&g_threads, 1);
    }
    if (t_bound && t_bound->want > 0 && t_bound->owner == pthread_self()) { /* another thread waits for it */
        egl.makeCurrent(g_display, 0, 0, 0);
        t_bound->owner = 0;
        t_bound = 0;
        pthread_cond_broadcast(&g_bigcv);
    }
    pthread_mutex_unlock(&g_gl_lock);
}

/* a thread about to block in a system call lets go of its context once several threads use GL (its pending
   GPU work flushed first, without g_gl_lock: a holder may be waiting for that work). */
void gm_idle(void) {
    gm_ctx *c = t_bound;
    {
        static int lg = -1;
        if (lg < 0) lg = getenv("PPCX_GMIDLE_LOG") ? 1 : 0;
        if (lg && c)
            fprintf(stderr, "[gm] idle %p: ctx %p owner %p depth %d threads %d want %d multi %d\n",
                (void *)pthread_self(), (void *)c, (void *)c->owner, t_depth, g_threads, c->want, g_multi);
    }
    if (g_state != 1 || !c || t_depth || !(g_threads > 1 || c->want > 0 || (g_multi && !getenv("PPCX_GM_NOMULTI"))))
        return;
    if (c->owner == pthread_self() && es_flush) es_flush();
    /* (waits for the lock: GL calls under it never wait for guest threads, and a bind waiting for this
       context lets go of it. A trylock missed while the main thread drew, and Vue 5 Esprit's main thread
       then waited 500 ms per call for a context left on a thread blocked in mach_msg.) */
    if (getenv("PPCX_GM_IDLETRY") ? pthread_mutex_trylock(&g_gl_lock) != 0 : pthread_mutex_lock(&g_gl_lock) != 0)
        return;
    if (t_bound == c && c->owner == pthread_self()) {
        egl.makeCurrent(g_display, 0, 0, 0);
        c->owner = 0;
        t_bound = 0;
        pthread_cond_broadcast(&g_bigcv);
    }
    pthread_mutex_unlock(&g_gl_lock);
}

/* the accumulation buffer's GL_RETURN (gl.c): a tight RGBA8 image written into the draw framebuffer GLES has
   bound, at 0,0, through a texture and a framebuffer blit made with GLES directly, so none of gl4es's state is
   touched (the GLES bindings it caches are put back). Honours the scissor box, as glBlitFramebuffer does;
   the colour mask is not looked at. 0 if it could not be done. */
int gm_write_rgba(const void *rgba, int w, int h) {
    static void (*gi)(unsigned, int *), (*gen)(int, unsigned *), (*dt)(int, const unsigned *),
        (*dfb)(int, const unsigned *), (*bt)(unsigned, unsigned),
        (*ti)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
    static void (*tp)(unsigned, unsigned, int), (*gfb)(int, unsigned *), (*bfb)(unsigned, unsigned),
        (*ft)(unsigned, unsigned, unsigned, unsigned, int);
    static void (*blit)(int, int, int, int, int, int, int, int, unsigned, unsigned), (*at)(unsigned),
        (*ps)(unsigned, int), (*bb)(unsigned, unsigned);
    /* (made for each call: names kept from one context may be the app's own in another) */
    unsigned tex = 0, fb = 0;
    static int ok;
    int otex = 0, oat = 0, ofb = 0, ual = 4, url = 0, usr = 0, usp = 0, upbo = 0;
    if (!ok) {
        *(void **)&gi = egl.getProcAddress("glGetIntegerv");
        *(void **)&gen = egl.getProcAddress("glGenTextures");
        *(void **)&bt = egl.getProcAddress("glBindTexture");
        *(void **)&ti = egl.getProcAddress("glTexImage2D");
        *(void **)&tp = egl.getProcAddress("glTexParameteri");
        *(void **)&gfb = egl.getProcAddress("glGenFramebuffers");
        *(void **)&bfb = egl.getProcAddress("glBindFramebuffer");
        *(void **)&ft = egl.getProcAddress("glFramebufferTexture2D");
        *(void **)&blit = egl.getProcAddress("glBlitFramebuffer");
        *(void **)&at = egl.getProcAddress("glActiveTexture");
        *(void **)&ps = egl.getProcAddress("glPixelStorei");
        *(void **)&bb = egl.getProcAddress("glBindBuffer");
        *(void **)&dt = egl.getProcAddress("glDeleteTextures");
        *(void **)&dfb = egl.getProcAddress("glDeleteFramebuffers");
        ok = dt && dfb && gi && gen && bt && ti && tp && gfb && bfb && ft && blit && at && ps && bb ? 1 : -1;
    }
    if (ok < 0 || !rgba || w <= 0 || h <= 0) return 0;
    gen(1, &tex);
    gfb(1, &fb);
    gi(0x84E0 /* ACTIVE_TEXTURE */, &oat);
    at(0x84C0);
    gi(0x8069 /* TEXTURE_BINDING_2D */, &otex);
    gi(0x8CAA /* READ_FRAMEBUFFER_BINDING */, &ofb);
    gi(0x0CF5, &ual);
    gi(0x0CF2, &url);
    gi(0x0CF3, &usr);
    gi(0x0CF4, &usp);
    gi(0x88EF /* PIXEL_UNPACK_BUFFER_BINDING */, &upbo);
    ps(0x0CF5, 1);
    ps(0x0CF2, 0);
    ps(0x0CF3, 0);
    ps(0x0CF4, 0);
    if (upbo) bb(0x88EC, 0);
    bt(0x0DE1, tex);
    tp(0x0DE1, 0x2801, 0x2600);
    tp(0x0DE1, 0x2800, 0x2600);
    ti(0x0DE1, 0, 0x8058 /* RGBA8 */, w, h, 0, 0x1908, 0x1401, rgba);
    bfb(0x8CA8 /* READ_FRAMEBUFFER */, fb);
    ft(0x8CA8, 0x8CE0, 0x0DE1, tex, 0);
    blit(0, 0, w, h, 0, 0, w, h, 0x4000, 0x2600);
    bfb(0x8CA8, (unsigned)ofb);
    bt(0x0DE1, (unsigned)otex);
    at((unsigned)oat);
    dfb(1, &fb);
    dt(1, &tex);
    ps(0x0CF5, ual);
    ps(0x0CF2, url);
    ps(0x0CF3, usr);
    ps(0x0CF4, usp);
    if (upbo) bb(0x88EC, (unsigned)upbo);
    return 1;
}

/* Depth for the emulated AUX buffers (gl.c aux_make / h_glCopyPixels), with GLES directly: gl4es copies no depth
   (its glBlitFramebuffer is colour only), so an AUX framebuffer gets a DEPTH24_STENCIL8 renderbuffer - the
   drawable's depth format, so that GLES can blit depth between them - and glCopyPixels(GL_DEPTH) is a GLES depth
   blit from read framebuffer rfb into the framebuffer bound for drawing. gl4es keeps GL_FRAMEBUFFER bound to its
   draw framebuffer in GLES; that binding is put back. */
static struct {
    void (*gi)(unsigned, int *), (*bfb)(unsigned, unsigned), (*grb)(int, unsigned *), (*brb)(unsigned, unsigned);
    void (*rbs)(unsigned, unsigned, int, int), (*frb)(unsigned, unsigned, unsigned, unsigned);
    void (*blit)(int, int, int, int, int, int, int, int, unsigned, unsigned);
    unsigned (*err)(void);
    int ok;
} es;

static int es_load(void) {
    if (!es.ok) {
        *(void **)&es.gi = egl.getProcAddress("glGetIntegerv");
        *(void **)&es.bfb = egl.getProcAddress("glBindFramebuffer");
        *(void **)&es.grb = egl.getProcAddress("glGenRenderbuffers");
        *(void **)&es.brb = egl.getProcAddress("glBindRenderbuffer");
        *(void **)&es.rbs = egl.getProcAddress("glRenderbufferStorage");
        *(void **)&es.frb = egl.getProcAddress("glFramebufferRenderbuffer");
        *(void **)&es.blit = egl.getProcAddress("glBlitFramebuffer");
        *(void **)&es.err = egl.getProcAddress("glGetError");
        es.ok = es.gi && es.bfb && es.grb && es.brb && es.rbs && es.frb && es.blit && es.err ? 1 : -1;
    }
    return es.ok > 0;
}

int gm_es_auxdepth(unsigned fbo, int w, int h, unsigned *rb) { /* 1: fbo has a w x h depth/stencil renderbuffer *rb */
    int ofb = 0, orb = 0;
    unsigned e;
    if (!es_load() || !fbo || w <= 0 || h <= 0) return 0;
    while (es.err());
    es.gi(0x8CA6 /* DRAW_FRAMEBUFFER_BINDING */, &ofb);
    es.gi(0x8CA7 /* RENDERBUFFER_BINDING */, &orb);
    if (!*rb) es.grb(1, rb);
    es.brb(0x8D41, *rb);
    es.rbs(0x8D41, 0x88F0 /* DEPTH24_STENCIL8 */, w, h);
    es.bfb(0x8D40, fbo);
    es.frb(0x8D40, 0x821A /* DEPTH_STENCIL_ATTACHMENT */, 0x8D41, *rb);
    es.bfb(0x8D40, (unsigned)ofb);
    es.brb(0x8D41, (unsigned)orb);
    e = es.err();
    if (e) fprintf(stderr, "ppcx: [gl] AUX depth renderbuffer: GLES error %#x\n", e);
    return !e;
}

/* A surface texture filled on the GPU (gl.c stex_copy): GLES blits gl4es framebuffer fb into gl4es texture tex
   (w x h, allocated), rows reversed, through a framebuffer made for the copy. gl4es's GLES names come from
   behistun_gles_texture / _framebuffer (third_party/gl4es/behistun.patch). 0: not done (an older gl4es). */
int gm_es_stex(unsigned fb, unsigned target, unsigned tex, int w, int h) {
    static unsigned (*gtex)(unsigned, unsigned), (*gfbo)(unsigned);
    static void (*gfb)(int, unsigned *), (*dfb)(int, const unsigned *),
        (*ft)(unsigned, unsigned, unsigned, unsigned, int);
    static int ok;
    int ord = 0, odr = 0;
    unsigned e, sf, st, mine = 0;
    if (!ok) {
        *(void **)&gtex = g_libgl4es ? dlsym(g_libgl4es, "behistun_gles_texture") : 0;
        *(void **)&gfbo = g_libgl4es ? dlsym(g_libgl4es, "behistun_gles_framebuffer") : 0;
        *(void **)&gfb = egl.getProcAddress("glGenFramebuffers");
        *(void **)&dfb = egl.getProcAddress("glDeleteFramebuffers");
        *(void **)&ft = egl.getProcAddress("glFramebufferTexture2D");
        ok = gtex && gfbo && gfb && dfb && ft && es_load() ? 1 : -1;
    }
    if (ok < 0 || w <= 0 || h <= 0) return 0;
    /* (framebuffer 0: the context's own pbuffer, GLES's 0 too - Build-a-lot 3's off-screen contexts; without it the
       copy went a row at a time, 768 copies, 5 ms of each of its title transition's 1500 swaps) */
    sf = fb ? gfbo(fb) : 0;
    st = gtex(target, tex);
    if ((fb && !sf) || !st) {
        static int n;
        if (n++ < 4)
            fprintf(stderr,
                "ppcx: [gl] surface texture on the GPU: framebuffer %u -> %u, texture %#x/%u -> %u: no GLES name\n", fb,
                sf, target, tex, st);
        return 0;
    }
    while (es.err());
    es.gi(0x8CAA /* READ_FRAMEBUFFER_BINDING */, &ord);
    es.gi(0x8CA6 /* DRAW_FRAMEBUFFER_BINDING */, &odr);
    gfb(1, &mine);
    es.bfb(0x8CA9 /* DRAW */, mine);
    ft(0x8CA9, 0x8CE0, 0x0DE1, st, 0);
    es.bfb(0x8CA8 /* READ */, sf);
    es.blit(0, 0, w, h, 0, h, w, 0, 0x4000, 0x2600);
    e = es.err();
    es.bfb(0x8CA9, (unsigned)odr);
    es.bfb(0x8CA8, (unsigned)ord);
    dfb(1, &mine);
    if (e) {
        static int n;
        if (n++ < 4)
            fprintf(stderr, "ppcx: [gl] surface texture on the GPU (framebuffer %u -> texture %u): GLES error %#x\n",
                sf, st, e);
    }
    return !e;
}

/* glReadPixels(GL_DEPTH_COMPONENT): GLES reads no depth (gl4es passes the call on and it fails: the value stayed what
   the app had there - Leopard's Chess finds the square under the pointer with it, and no piece could be picked up). The
   depth is blitted into a texture and drawn, as the bits of its floats, into an R32UI picture, which GLES does read.
   fb: the GLES framebuffer to read, -1: the one bound. out: w x h floats, the bottom row first. gl4es keeps track
   of the GLES state, so all that is changed here is put back. */
int gm_es_read_depth(int fb, int x, int y, int w, int h, float *out) {
    static void (*gfb)(int, unsigned *), (*dfb)(int, const unsigned *),
        (*ft)(unsigned, unsigned, unsigned, unsigned, int), (*gt)(int, unsigned *), (*dt)(int, const unsigned *),
        (*bt)(unsigned, unsigned), (*ts)(unsigned, int, unsigned, int, int), (*tp)(unsigned, unsigned, int),
        (*at)(unsigned), (*en)(unsigned), (*di)(unsigned), (*cm)(u8, u8, u8, u8), (*gb)(unsigned, u8 *),
        (*vp)(int, int, int, int), (*up)(unsigned), (*bva)(unsigned), (*gva)(int, unsigned *),
        (*dva)(int, const unsigned *), (*da)(unsigned, int, int), (*rp)(int, int, int, int, unsigned, unsigned, void *),
        (*ss)(unsigned, int, const char *const *, const int *), (*cs)(unsigned), (*as)(unsigned, unsigned),
        (*lp)(unsigned), (*gpi)(unsigned, unsigned, int *), (*dp)(unsigned), (*ds)(unsigned), (*bb)(unsigned, unsigned),
        (*ps)(unsigned, int);
    static unsigned (*mksh)(unsigned), (*mkp)(void);
    static u8 (*isen)(unsigned);
    static int ok;
    static const char *const vs =
        "#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
    static const char *const fs =
        "#version 300 es\nprecision highp float; precision highp int; uniform highp sampler2D t; out uint o;\n"
        "void main() { o = floatBitsToUint(texelFetch(t, ivec2(gl_FragCoord.xy), 0).r); }\n";
    static const unsigned caps[] = {0x0C11 /* SCISSOR_TEST */, 0x0B71 /* DEPTH_TEST */, 0x0B90 /* STENCIL_TEST */,
        0x0BE2 /* BLEND */, 0x0B44 /* CULL_FACE */, 0x8C89 /* RASTERIZER_DISCARD */};
    unsigned f[2] = {0, 0}, t[2] = {0, 0}, va = 0, p, s1, s2, e, k, *px;
    u8 on[6], mask[4];
    int ord = 0, odr = 0, oat = 0, otex = 0, oprog = 0, ova = 0, opb = 0, opk[4], ovp[4], lk = 0;
    size_t i;
    if (!ok) {
#define ES(v, n) (*(void **)&v = egl.getProcAddress(n))
        ok = es_load() && ES(gfb, "glGenFramebuffers") && ES(dfb, "glDeleteFramebuffers") &&
                     ES(ft, "glFramebufferTexture2D") && ES(gt, "glGenTextures") && ES(dt, "glDeleteTextures") &&
                     ES(bt, "glBindTexture") && ES(ts, "glTexStorage2D") && ES(tp, "glTexParameteri") &&
                     ES(at, "glActiveTexture") && ES(en, "glEnable") && ES(di, "glDisable") && ES(cm, "glColorMask") &&
                     ES(gb, "glGetBooleanv") && ES(vp, "glViewport") && ES(up, "glUseProgram") &&
                     ES(bva, "glBindVertexArray") && ES(gva, "glGenVertexArrays") && ES(dva, "glDeleteVertexArrays") &&
                     ES(da, "glDrawArrays") && ES(rp, "glReadPixels") && ES(ss, "glShaderSource") &&
                     ES(cs, "glCompileShader") && ES(as, "glAttachShader") && ES(lp, "glLinkProgram") &&
                     ES(gpi, "glGetProgramiv") && ES(dp, "glDeleteProgram") && ES(ds, "glDeleteShader") &&
                     ES(bb, "glBindBuffer") && ES(ps, "glPixelStorei") && ES(mksh, "glCreateShader") &&
                     ES(mkp, "glCreateProgram") && ES(isen, "glIsEnabled")
                 ? 1
                 : -1;
#undef ES
    }
    if (ok < 0 || w <= 0 || h <= 0 || w > 16384 || h > 16384 || !(px = malloc((size_t)w * (size_t)h * 16))) return 0;
    while (es.err());
    es.gi(0x8CAA, &ord);
    es.gi(0x8CA6, &odr);
    es.gi(0x84E0, &oat);
    es.gi(0x8B8D, &oprog);
    es.gi(0x85B5, &ova);
    es.gi(0x88ED, &opb);
    es.gi(0x0BA2, ovp);
    gb(0x0C23, mask);
    at(0x84C0);
    es.gi(0x8069, &otex);
    for (k = 0; k < 6; k++)
        if ((on[k] = isen(caps[k]))) di(caps[k]);
    /* ponytail: a program made and dropped for each read; keep one per share group if an app reads depth every frame */
    s1 = mksh(0x8B31);
    ss(s1, 1, &vs, 0);
    cs(s1);
    s2 = mksh(0x8B30);
    ss(s2, 1, &fs, 0);
    cs(s2);
    p = mkp();
    as(p, s1);
    as(p, s2);
    lp(p);
    gpi(p, 0x8B82, &lk);
    ds(s1);
    ds(s2);
    gt(2, t);
    gfb(2, f);
    gva(1, &va);
    for (k = 0; k < 2; k++) {
        bt(0x0DE1, t[k]);
        ts(0x0DE1, 1, k ? 0x8236 /* R32UI */ : 0x88F0 /* DEPTH24_STENCIL8 */, w, h);
        tp(0x0DE1, 0x2801, 0x2600);
        tp(0x0DE1, 0x2800, 0x2600);
        es.bfb(0x8CA9, f[k]);
        ft(0x8CA9, k ? 0x8CE0 : 0x821A, 0x0DE1, t[k], 0);
        if (!k) {
            if (fb >= 0) es.bfb(0x8CA8, (unsigned)fb);
            es.blit(x, y, x + w, y + h, 0, 0, w, h, 0x100, 0x2600);
        }
    }
    bt(0x0DE1, t[0]);
    up(p);
    bva(va);
    cm(1, 1, 1, 1);
    vp(0, 0, w, h);
    da(4, 0, 3);
    es.bfb(0x8CA8, f[1]);
    bb(0x88EB, 0);
    /* PACK_ALIGNMENT ROW_LENGTH SKIP_ROWS SKIP_PIXELS */
    {
        static const unsigned pk[4] = {0x0D05, 0x0D02, 0x0D03, 0x0D04};
        for (k = 0; k < 4; k++) {
            es.gi(pk[k], &opk[k]);
            ps(pk[k], k ? 0 : 4);
        }
        rp(0, 0, w, h, 0x8D99 /* RGBA_INTEGER */, 0x1405, px);
        for (k = 0; k < 4; k++) ps(pk[k], opk[k]);
    }
    e = es.err();
    bb(0x88EB, (unsigned)opb);
    vp(ovp[0], ovp[1], ovp[2], ovp[3]);
    cm(mask[0], mask[1], mask[2], mask[3]);
    bva((unsigned)ova);
    up((unsigned)oprog);
    es.bfb(0x8CA9, (unsigned)odr);
    es.bfb(0x8CA8, (unsigned)ord);
    bt(0x0DE1, (unsigned)otex);
    at((unsigned)oat);
    for (k = 0; k < 6; k++)
        if (on[k]) en(caps[k]);
    dva(1, &va);
    dfb(2, f);
    dt(2, t);
    dp(p);
    if (!e && lk)
        for (i = 0; i < (size_t)w * (size_t)h; i++) memcpy(&out[i], &px[4 * i], 4);
    else {
        static int n;
        if (n++ < 4)
            fprintf(stderr, "ppcx: [gl] depth read (%d,%d %dx%d): GLES error %#x, program %d\n", x, y, w, h, e, lk);
    }
    free(px);
    return !e && lk;
}

int gm_es_drawfb(void) {
    int v = -1;
    if (es_load()) es.gi(0x8CA6, &v);
    return v;
}

int gm_es_blit_depth(unsigned rfb, int sx, int sy, int w, int h, int dx, int dy) {
    int dfb = 0;
    unsigned e;
    if (!es_load() || w <= 0 || h <= 0) return 0;
    while (es.err());
    es.gi(0x8CA6, &dfb);
    es.bfb(0x8CA8 /* READ_FRAMEBUFFER */, rfb);
    es.bfb(0x8CA9 /* DRAW_FRAMEBUFFER */, (unsigned)dfb);
    es.blit(sx, sy, sx + w, sy + h, dx, dy, dx + w, dy + h, 0x100 /* DEPTH_BUFFER_BIT */, 0x2600);
    e = es.err();
    es.bfb(0x8D40, (unsigned)dfb);
    if (e) {
        static int n;
        if (n++ < 4) fprintf(stderr, "ppcx: [gl] depth copy (framebuffer %u -> %d): GLES error %#x\n", rfb, dfb, e);
    }
    return !e;
}
