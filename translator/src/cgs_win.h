/* cgs_win.h - windows and events of the window server link (included by cgs.c).
   From liboah's oah_cgs.h: each window gets a backing store of its own in guest memory (big-endian
   premultiplied ARGB, the layout QuickDraw and the guest CG use), g_rows rows of g_rb bytes; a
   window h high uses the LAST h rows, so a bitmap context made once over the whole store keeps its
   origin (bottom-left) on the window's bottom row after any resize. QuickDraw reaches the store
   through CGSLockWindowBits, the guest CG through CGWindowContextCreate (a guest bitmap context on
   the store). A flush copies the changed rows into the native window with CoreGraphics.

   Events: a pump thread takes this Mac's events for our connection (CGEventCreateNextEvent on the
   native connection), queues them and pokes the port the guest's HIToolbox listens on (the one it
   got from CGSGetEventPort, in a guest CFMachPort on its run loop). Its handler then calls
   CGEventCreateNextEvent, answered with a guest CGEvent built by the guest CG itself
   (CGEventCreate, its 10.6 CGSEventRecord at +0xc written directly, CGEventSetIntegerValueField). */
#include <IOSurface/IOSurface.h>

typedef struct {
    ga_t wid;
    u32 gcid;
    int type, opaque, ordered, level;
    float x, y, w, h; /* global top-left origin, size */
    ga_t store; /* guest address: g_rows * g_rb bytes */
    CGContextRef nctx; /* native window context */
    void *nswin, *nslayer; /* AppKit NSWindow + CALayer (PPCX_NSWIN=1) */
    /* double-buffered IOSurface for nslayer */
    IOSurfaceRef iosurf[2];
    int iosw, iosh, ioso, ios_cur, ios_d0[2], ios_d1[2];
    /* CGSSetWindowAutofill (resize outlines) */
    int autofill;
    u32 autofill_argb;
    CGRect *shape_rects;
    int nshape_rects;
    int gl_dirty; /* ordered GL surface updated (composited in blit_locked) */
    int upd_dirty; /* deferred blit while CGSDisableUpdate is active */
    int minimized; /* 1: CoreDock minimized, 2: confirmed offscreen */
    /* pre-snap size, restored when dragged away */
    int snapped;
    float snap_ow, snap_oh;
    float drag_vw, drag_vh; /* live visual unsnap size while dragging */
    /* guest bitmap contexts made for it */
    ga_t gctx[8];
    int ngctx;
    /* the last pixels sent */
    u8 *shadow;
    int shw, shh;
    /* guest region handed out by LockWindowVisibleRegion; exposed */
    ga_t visrgn;
    int dirty;
    unsigned long flushes, seq;
    /* ordered out natively while the app is hidden (the guest still sees it in) */
    int app_hidden;
    char title[128]; /* CGSSetWindowTitle (the Dock menu's window list) */
    int grp_below; /* in its ordering group below the parent, not above */
    ga_t parent, move_parent; /* ordering group and movement group parents (sheets, slits) */
    int grp_out; /* ordered out with its group's parent (comes back with it) */
    /* the guest's opaque shape, kept back while the window is opaque */
    CGRect oshape;
    int has_oshape;
    /* the guest's CGSSetWindowAlpha */
    float galpha;
    int galpha_set;
    /* when it was ordered in with its group, kept transparent until its sheet animation starts */
    double animhide;
    double unscaled; /* when its full-screen scaling was taken off (fs_unscale) */
    /* fs_mode: scaled for a kept mode (CGSSetWindowLevel); full screen: its content (fs_cw x fs_ch, at its bottom)
     * scaled to fill the display */
    int fs, fs_mode;
    float fs_cw, fs_ch;
    /* as applied: scale, content's screen origin, content's origin in the window */
    float fs_s, fs_x0, fs_y0, fs_cx, fs_cy;
    /* pixels per point of the store: 2 for a Retina window (cgs_retina.h), else 1 */
    int scale;
    /* Retina: the 1x copy QuickDraw and OpenGL draw into (guest), its state when handed out */
    ga_t lowres;
    u8 *lowres_shadow;
    int lowres_w, lowres_h, lowres_pulls; /*   the size it was filled at; times handed out */
    /* a status item window (1; 2: being removed), its last pixels sent */
    int sitem;
    unsigned sitem_hash;
    /* CGSSetWindowTags / CGSClearWindowTags (64 bits, as the guest numbers them) */
    u32 tags[2];
    /* ordered out natively while the app is in the background (the guest still sees it in) */
    int deact_hidden;
    /* CGSSetWindowLevelsForActivation's active level (3: a floating palette, 8: a modal dialog) */
    int act_level, act_set;
    /* the store read-only since the last compare; written since (store_fault) */
    volatile int wtrack, wdirty;
    /* host pages opened by a write since (each its own fault, up to PG_MAX), their span */
    volatile int pgn, pgmin, pgmax;
    /* the whole store opened by a write (past PG_MAX): the next compare is whole */
    volatile int wall;
    volatile int gen; /* store_arm's count */
    /* (a spin lock between store_fault and the compare's arming: no page noted in between goes unseen) */
    volatile int lk;
    int notrack; /* written by the kernel once (cgs_store_untrack): compared always */
    /* Classic: macOS moved it and Mac OS 9 has it elsewhere (blue_follow): 1 + tries */
    volatile int astray;
} win_t;

/* store geometry: a window's store is WIN_ROWS rows of WIN_ROWBYTES bytes (twice g_rows, g_rb for a 2x window) */
#define WIN_SCALE(w) ((w)->scale > 1 ? (w)->scale : 1)
#define WIN_ROWBYTES(w) ((size_t)g_rb * (size_t)WIN_SCALE(w))
#define WIN_ROWS(w) (g_rows * WIN_SCALE(w))
#define MAXWIN 256
static win_t g_windows[MAXWIN];

/* whether the main display is captured (ours or another app's): deprecated, still the only way to ask */
static inline int main_captured(void) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return CGDisplayIsCaptured(CGMainDisplayID()) != 0;
#pragma clang diagnostic pop
}

static int g_app_hidden; /* (cgs_app_hide) */
static pthread_mutex_t g_blit_mu = PTHREAD_MUTEX_INITIALIZER;
static ga_t g_menubar_wid;
extern volatile int g_mainrl_pending;
extern volatile int g_appkit_on; /* appkit.c: macOS 26+ menu bar through the host's AppKit */
static volatile int g_mb_dirty; /* the guest drew its bar: titles published again (main thread) */
#define FOLLOW_MARK 0x4d4f5645 /* ... of a drag that has Mac OS 9 move its window (blue_follow) */
#define MB_MARK 0x52324d42 /* user data of clicks injected for the native bar */
/* (the event being converted is a native status item's: its guest window) */
static ga_t g_ev_siw;
/* guest bar: centre of native title i's guest title */
static float g_mbg_x[48];
static int g_mbg_n;
static float g_mbg_l[48], g_mbg_r[48]; /* ... and its left and right ends */

/* the guest's bar window stays off screen */
static int mb_native(void) {
    return g_appkit_on && !getenv("PPCX_MB_WINDOW");
}

static win_t *win_find(ga_t wid) {
    int i;
    if (!wid) return 0;
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid == wid) return &g_windows[i];
    return 0;
}

/* ---- full screen without a mode switch: the game's full-screen window is scaled to fill the display ----
   A game asks for 800x600 (CGDisplaySwitchToMode) or makes a full-screen GL context. Today's displays rarely
   have such a mode (this VM accepted the switch and stayed at 1280x696; Apple silicon Macs have no 800x600),
   so the mode is not changed: the window's content is scaled up (aspect kept, centred) by a window server
   transform, and mouse positions are mapped back into the guest's coordinates. PPCX_FS_NOSCALE=1: not scaled;
   PPCX_MODESWITCH=1: the native mode switch as before. */
static ga_t g_fs_wid; /* the scaled window (mouse events go to it) */
/* we captured the display for a full-screen window (released with it) */
static int g_fs_captured;
static int capture_off(void);
static int fb_map(CGPoint *p, int back);
static int g_req_w, g_req_h; /* the mode the guest asked for (not switched) */
static int g_ask_w, g_ask_h, g_ask_mode = -1; /* the last best-mode query: the size asked, the mode answered */

static int fs_scale_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_FS_NOSCALE") ? 0 : 1;
    return v;
}

/* Scales window w of a game that switched the display's resolution so that its content fills the screen in the
   middle: this Mac's display keeps its resolution, and the window server does the scaling. */
static void fs_apply(win_t *w) {
    NSKY(int, CGSSetWindowTransform, (u32, u32, CGAffineTransform));
    CGRect D = CGDisplayBounds(CGMainDisplayID());
    float s, cw = w->fs_cw, ch = w->fs_ch;
    CGAffineTransform t;
    if (!w->fs || !fs_scale_on() || cw <= 0 || ch <= 0 || !p_CGSSetWindowTransform) return;
    s = (float)(D.size.width / cw < D.size.height / ch ? D.size.width / cw : D.size.height / ch);
    w->fs_s = s;
    w->fs_x0 = (float)(D.origin.x + (D.size.width - s * cw) / 2);
    w->fs_y0 = (float)(D.origin.y + (D.size.height - s * ch) / 2);
    /* (the content: the window's bottom part, a title bar above it) */
    w->fs_cx = (w->w - cw) / 2;
    w->fs_cy = w->h - ch;
    /* (a window covering the mode's display: the display's origin) */
    if (w->fs == 2) {
        w->fs_cx = -w->x;
        w->fs_cy = -w->y;
    }
    if (w->fs_cx < 0) w->fs_cx = 0;
    if (w->fs_cy < 0) w->fs_cy = 0;
    /* screen -> window: win = (screen - origin) / s + content offset */
    t = CGAffineTransformMake(1 / s, 0, 0, 1 / s, w->fs_cx - w->fs_x0 / s, w->fs_cy - w->fs_y0 / s);
    p_CGSSetWindowTransform(cgs_cid(), w->wid, t);
    g_fs_wid = w->wid;
    CGSLOG("[cgs] full-screen window %llu: content %gx%g scaled %.3f to %g,%g\n", (u64)w->wid, cw, ch, s, w->fs_x0,
        w->fs_y0);
}

static void fs_mark(win_t *w, float cw, float ch) {
    if (!w || !fs_scale_on() || cw <= 0 || ch <= 0) return;
    if (!w->fs) w->fs = 1;
    w->fs_cw = cw;
    w->fs_ch = ch;
    fs_apply(w);
}

/* while a mode the display kept is in force, a window covering that mode's display (as a game's plain
   full-screen window does: Build-a-lot 2 neither captures nor raises it) is scaled like a full-screen one;
   it goes back to 1:1 once it no longer covers it, or the mode is gone */
static int lvl_native(int l);

/* the transform is taken off where the window server has the window (screen -> window: that origin; the identity put it
   at 0,0, a title bar showed above Zoo Tycoon 2), then the window is moved to its place. The transform for that place
   alone left the server's origin behind: Bejeweled 2's move back there, on leaving full screen, changed nothing, its
   title bar above the screen */
static void fs_unscale(win_t *w) {
    NSKY(int, CGSSetWindowTransform, (u32, u32, CGAffineTransform));
    NSKY(int, CGSGetWindowBounds, (u32, u32, CGRect *));
    NSKY(int, CGSMoveWindow, (u32, u32, const CGPoint *));
    CGRect b;
    CGPoint p = CGPointMake(w->x, w->y);
    if (!p_CGSSetWindowTransform) return;
    w->unscaled = CFAbsoluteTimeGetCurrent();
    if (!p_CGSGetWindowBounds || p_CGSGetWindowBounds(cgs_cid(), w->wid, &b)) b.origin = p;
    p_CGSSetWindowTransform(cgs_cid(), w->wid, CGAffineTransformMakeTranslation(-b.origin.x, -b.origin.y));
    if (w->nswin) {
        void appkit_win_setframe(void *, float, float, float, float);
        appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
    } else if (p_CGSMoveWindow)
        p_CGSMoveWindow(cgs_cid(), w->wid, &p);
}

/* Does window w cover the display of the resolution the guest set (g_req_w x g_req_h)? Then it is shown as a
   full-screen window, on a black display; and no longer when it stops covering it. */
static void fs_cover_check(win_t *w) {
    int covers = g_req_w > 0 && g_req_h > 0 && w->x <= 0 && w->y <= 0 && w->x + w->w >= g_req_w &&
                 w->y + w->h >= g_req_h && w->w <= g_req_w + 64 && w->h <= g_req_h + 64 && !getenv("PPCX_NO_FSCOVER");
    NSKY(int, CGSSetWindowLevel, (u32, u32, int));
    if (covers && !w->fs) {
        w->fs = 2;
        fs_mark(w, (float)g_req_w, (float)g_req_h);
        /* the display beside it is black, as the switched display had nothing else: captured, the window above the
         * shield */
        if (!getenv("PPCX_FS_NOCAPTURE") && !capture_off()) {
            if (!main_captured() && !g_fs_captured && !CGDisplayCapture(CGMainDisplayID())) {
                g_fs_captured = 1;
                CGSLOG("[cgs] display captured for the full-screen window\n");
            }
            {
                int sl = (int)CGShieldingWindowLevel() + 1;
                if (main_captured()) {
                    if (w->nswin) {
                        void appkit_win_setlevel(void *, int);
                        appkit_win_setlevel(w->nswin, sl);
                    }
                    if (p_CGSSetWindowLevel) p_CGSSetWindowLevel(cgs_cid(), w->wid, sl);
                }
            }
        }
    } else if (covers && w->fs == 2)
        fs_apply(w);
    else if (w->fs == 1 && w->fs_mode && !getenv("PPCX_NO_FSMODEFOLLOW")) {
        /* a window scaled for the mode the game asked for, the mode changed in the game: Zoo Tycoon 2 going from a kept
           2304x1252 to the display's own 2560x1392 was drawn at 2560 but still scaled for 2304 (zoomed, cut off) */
        if (g_req_w > 0 && g_req_h > 0) {
            if (w->fs_cw != (float)g_req_w || w->fs_ch != (float)g_req_h) fs_mark(w, (float)g_req_w, (float)g_req_h);
        } else {
            w->fs = 0;
            w->fs_s = 0;
            w->fs_mode = 0;
            fs_unscale(w);
            if (g_fs_wid == w->wid) g_fs_wid = 0;
            CGSLOG("[cgs] window %llu: the display's own mode again, not scaled\n", (u64)w->wid);
        }
    } else if (!covers && w->fs == 2) {
        int i, left = 0;
        w->fs = 0;
        w->fs_s = 0;
        fs_unscale(w);
        {
            int nl = lvl_native(w->level);
            if (w->nswin) {
                void appkit_win_setlevel(void *, int);
                appkit_win_setlevel(w->nswin, nl);
            }
            if (p_CGSSetWindowLevel) p_CGSSetWindowLevel(cgs_cid(), w->wid, nl);
        }
        for (i = 0; i < MAXWIN; i++)
            if (g_windows[i].wid && g_windows[i].fs) left = 1;
        if (!left && g_fs_captured) {
            g_fs_captured = 0;
            CGDisplayRelease(CGMainDisplayID());
            CGSLOG("[cgs] display released: no full-screen window left\n");
        }
        if (g_fs_wid == w->wid) g_fs_wid = 0;
        CGSLOG("[cgs] window %llu no longer full screen\n", (u64)w->wid);
    }
}

static void fs_cover_all(void) {
    int i;
    pthread_mutex_lock(&g_blit_mu);
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid) fs_cover_check(&g_windows[i]);
    pthread_mutex_unlock(&g_blit_mu);
}

/* a screen point -> the guest's coordinates while a window is scaled (1 when mapped) */
int cgs_fs_map(CGPoint *p) {
    win_t *w = g_fs_wid ? win_find(g_fs_wid) : 0;
    float lx, ly;
    /* (the last one scaled is hidden: another one shown, as a game's second buffer) */
    if (!w || !w->fs || !w->ordered) {
        int i;
        w = 0;
        for (i = 0; i < MAXWIN; i++)
            if (g_windows[i].wid && g_windows[i].fs && g_windows[i].fs_s > 0 && g_windows[i].ordered) {
                w = &g_windows[i];
                break;
            }
    }
    /* (screen memory is shown, above any window: the event is in none) */
    if (fb_map(p, 0)) return 0;
    if (!w || !w->fs || w->fs_s <= 0 || !w->ordered) return 0;
    lx = (float)(p->x - w->fs_x0) / w->fs_s + w->fs_cx;
    ly = (float)(p->y - w->fs_y0) / w->fs_s + w->fs_cy;
    p->x = w->x + lx;
    p->y = w->y + ly;
    return (int)w->wid; /* (the window it is in) */
}

/* the other way: a point in the guest's full-screen game (its own screen) to this display's (CGPostMouseEvent,
   CGWarpMouseCursorPosition of a game whose window is scaled to the display) */
int cgs_fs_unmap(CGPoint *p) {
    win_t *w = g_fs_wid ? win_find(g_fs_wid) : 0;
    if (!w || !w->fs || !w->ordered) {
        int i;
        w = 0;
        for (i = 0; i < MAXWIN; i++)
            if (g_windows[i].wid && g_windows[i].fs && g_windows[i].fs_s > 0 && g_windows[i].ordered) {
                w = &g_windows[i];
                break;
            }
    }
    if (fb_map(p, 1)) return 1;
    if (!w || !w->fs || w->fs_s <= 0 || !w->ordered) return 0;
    p->x = (p->x - w->x - w->fs_cx) * w->fs_s + w->fs_x0;
    p->y = (p->y - w->y - w->fs_cy) * w->fs_s + w->fs_y0;
    return 1;
}

static win_t *win_by_ctx(ga_t ctx) {
    int i, j;
    if (!ctx) return 0;
    for (i = 0; i < MAXWIN; i++)
        for (j = 0; j < g_windows[i].ngctx; j++)
            if (g_windows[i].gctx[j] == ctx) return &g_windows[i];
    return 0;
}

static ga_t win_bits(win_t *w) { /* guest address of the window's top-left pixel */
    int h = (int)(w->h + 0.5f);
    if (h > g_rows) h = g_rows;
    if (h < 0) h = 0;
    return w->store + (u32)(WIN_ROWS(w) - h * WIN_SCALE(w)) * (u32)WIN_ROWBYTES(w);
}

#include "cgs_retina.h"

/* CGContextCopyWindowContentsToRect (below) into anything but that window (10.4's AppKit: a pattern color made from an
   image kept in a window, such as the fill of its boxes and tab views, was empty): the window's part is drawn there as
   an image. 1 when done. */
static int wincopy_image(cpu_t *c, win_t *w, ga_t ctx, const float *s, CGRect dest, int up) {
    static const struct {
        const char *lib, *fn;
    } nm[] = {{"CoreGraphics", "_CGContextGetType"}, {"CoreFoundation", "_CFDataCreateMutable"},
        {"CoreFoundation", "_CFDataSetLength"}, {"CoreFoundation", "_CFDataGetMutableBytePtr"},
        {"CoreGraphics", "_CGDataProviderCreateWithCFData"}, {"CoreGraphics", "_CGColorSpaceCreateDeviceRGB"},
        {"CoreGraphics", "_CGImageCreate"}, {"CoreGraphics", "_CGContextDrawImage"}, {"CoreFoundation", "_CFRelease"},
        {"CoreGraphics", "_CGBitmapContextGetData"}};

    static u32 f[10];
    double dv[4];
    ga_t a[11] = {ctx}, data, prov, cs, img, p, top;
    int k, sc = WIN_SCALE(w), rb = (int)WIN_ROWBYTES(w), r;
    int x = (int)lroundf(s[0] * sc), y = (int)lroundf(s[1] * sc), cw = (int)lroundf(s[2] * sc),
        ch = (int)lroundf(s[3] * sc);
    for (k = 0; k < 10; k++)
        if (!f[k] && !(f[k] = guest_sym(nm[k].lib, nm[k].fn))) return 0;
    /* the window itself: a scroll */
    if (guest_call(c, f[0], 1, a) == 4 /* a bitmap */) {
        p = guest_call(c, f[9], 1, a);
        if (p >= w->store && p < w->store + (u32)(WIN_ROWS(w) * rb)) return 0;
    }
    if (x < 0 || y < 0 || cw <= 0 || ch <= 0 || x + cw > (int)(w->w * sc + 0.5f) || y + ch > (int)(w->h * sc + 0.5f))
        return 0;
    a[0] = a[1] = 0;
    data = guest_call(c, f[1], 2, a);
    if (!data) return 0;
    a[0] = data;
    a[1] = gint((u32)cw * 4 * (u32)ch);
    guest_call(c, f[2], 2, a);
    p = guest_call(c, f[3], 1, a);
    top = win_bits(w);
    if (p)
        for (r = 0; r < ch; r++)
            memcpy((u8 *)GPTR(p) + (size_t)r * 4 * (size_t)cw,
                (u8 *)GPTR(top) + (size_t)(y + (up ? r : ch - 1 - r)) * (size_t)rb + 4 * (size_t)x, 4 * (size_t)cw);
    a[0] = data;
    prov = guest_call(c, f[4], 1, a);
    cs = guest_call(c, f[5], 0, a);
    a[0] = (u32)cw;
    a[1] = (u32)ch;
    a[2] = 8;
    a[3] = 32;
    a[4] = gint((u32)cw * 4);
    a[5] = cs;
    a[6] = w->opaque ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst;
    a[7] = prov;
    a[8] = a[9] = a[10] = 0;
    img = p && prov && cs ? guest_call(c, f[6], 11, a) : 0;
    if (img) {
        a[0] = ctx;
        memcpy(dv, &dest, sizeof dv);
        a[5] = img;
        guest_call_f(c, f[7], 6, a, 1, 4, dv);
    }
    {
        ga_t rel[4] = {img, prov, cs, data};
        for (k = 0; k < 4; k++)
            if (rel[k]) guest_call(c, f[8], 1, &rel[k]);
    }
    return img != 0;
}

/* CGContextCopyWindowContentsToRect(ctx, CGRect dest, cid, wid, CGRect src): AppKit's scroll copy (NSCopyBits: a
   scroll view that copies on scroll moves what is already drawn and draws only the uncovered strip). 10.6's asked the
   window server for the window's image; ours has none ("Cannot acquire window image", -> 1000), nothing moved, and the
   Open dialog's sidebar showed its old rows with the new strip drawn over them. The pixels are moved in the window's
   store here: dest in the context's user space (through its CTM), src in window coordinates (points, top-left), both
   to device pixels counted from the store's bottom row. PPCX_NO_WINCOPY=1: as before. */
int cgs_wincopy_on(void) {
    return !getenv("PPCX_NO_WINCOPY");
}

/* CGContextCopyWindowContentsToRect: pixels of one of the guest's windows copied within its own memory. */
void cgs_fix_wincopy(cpu_t *c) {
    extern void hook_skip(ga_t);
    ga_t ctx = ga_of(c->gpr[3]), wid = ga_of(c->gpr[9]);
    float d[4], s[4], t[6];
    int sc, rows, rb, dx, dy, sx, sy, cw, ch, ww, wh;
    win_t *w = win_find(wid);
    CGRect dest, src;
    if (!w || !w->store) return;
    dest = arg_rect(c, 1, 1);
    src = arg_rect(c, 7, 5);
    d[0] = (float)dest.origin.x;
    d[1] = (float)dest.origin.y;
    d[2] = (float)dest.size.width;
    d[3] = (float)dest.size.height;
    s[0] = (float)src.origin.x;
    s[1] = (float)src.origin.y;
    s[2] = (float)src.size.width;
    s[3] = (float)src.size.height;
    if (!guest_ctm(c, ctx, t)) return;
    if (t[1] != 0 || t[2] != 0 || t[0] == 0 || t[3] == 0) return; /* (rotated or empty: left to the guest) */
    if (win_by_ctx(ctx) != w && wincopy_image(c, w, ctx, s, dest, t[3] > 0)) {
        hook_skip(0);
        return;
    }
    sc = WIN_SCALE(w);
    rows = WIN_ROWS(w);
    rb = (int)WIN_ROWBYTES(w);
    ww = (int)(w->w * sc + 0.5f);
    wh = (int)(w->h * sc + 0.5f);
    {
        float x0 = t[0] * d[0] + t[4], x1 = t[0] * (d[0] + d[2]) + t[4], y0 = t[3] * d[1] + t[5],
              y1 = t[3] * (d[1] + d[3]) + t[5];
        dx = (int)lroundf(x0 < x1 ? x0 : x1);
        dy = (int)lroundf(y0 < y1 ? y0 : y1);
        cw = (int)lroundf(x0 < x1 ? x1 - x0 : x0 - x1);
        ch = (int)lroundf(y0 < y1 ? y1 - y0 : y0 - y1);
    }
    /* (src is in the window server's coordinates: top-left origin - scrolls of 5, 4 and 2 notches moved by 100, 80 and
       40 points read that way, all by the window's height minus y minus height) */
    sx = (int)lroundf(s[0] * sc);
    sy = (int)lroundf((w->h - s[1] - s[3]) * sc);
    CGSLOG(
        "[cgs] window %llu copy %d,%d %dx%d -> %d,%d (src %.0f,%.0f %.0fx%.0f, dest %.0f,%.0f %.0fx%.0f, ctm %.2f %.2f %.2f %.2f %.1f %.1f, window h %.0f)\n",
        (u64)wid, sx, sy, cw, ch, dx, dy, s[0], s[1], s[2], s[3], d[0], d[1], d[2], d[3], t[0], t[1], t[2], t[3], t[4],
        t[5], w->h);
    /* clipped to the window, as the window server copies the part that lies in it. A copy partly outside was left to
       the guest's code, which failed ("Cannot acquire window image") and moved nothing: Office 2004's toolbars copy
       4x4 tiles to x -3 and past their right edge. A copy that is all outside does nothing and succeeds.
       PPCX_NO_WINCOPYCLIP=1: left to the guest, as before. */
    if (!getenv("PPCX_NO_WINCOPYCLIP")) {
        if (sx < 0) {
            cw += sx;
            dx -= sx;
            sx = 0;
        }
        if (dx < 0) {
            cw += dx;
            sx -= dx;
            dx = 0;
        }
        if (sy < 0) {
            ch += sy;
            dy -= sy;
            sy = 0;
        }
        if (dy < 0) {
            ch += dy;
            sy -= dy;
            dy = 0;
        }
        if (sx + cw > ww) cw = ww - sx;
        if (dx + cw > ww) cw = ww - dx;
        if (sy + ch > wh) ch = wh - sy;
        if (dy + ch > wh) ch = wh - dy;
        if (cw <= 0 || ch <= 0) {
            hook_skip(0);
            return;
        }
    }
    if (cw <= 0 || ch <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0 || sx + cw > ww || dx + cw > ww || sy + ch > wh ||
        dy + ch > wh)
        return;
    {
        u8 *base = (u8 *)GPTR(w->store);
        int r;
        /* device row y (from the bottom) is store row rows - 1 - y */
        /* (overlapping: moving up, the top row first; down, the bottom row first) */
        if (dy < sy)
            for (r = 0; r < ch; r++)
                memmove(base + (size_t)(rows - 1 - (dy + r)) * (size_t)rb + 4 * (size_t)dx,
                    base + (size_t)(rows - 1 - (sy + r)) * (size_t)rb + 4 * (size_t)sx, 4 * (size_t)cw);
        else
            for (r = ch - 1; r >= 0; r--)
                memmove(base + (size_t)(rows - 1 - (dy + r)) * (size_t)rb + 4 * (size_t)dx,
                    base + (size_t)(rows - 1 - (sy + r)) * (size_t)rb + 4 * (size_t)sx, 4 * (size_t)cw);
    }
    hook_skip(0);
}

/* guest regions */
static int gregion_bounds(cpu_t *c, ga_t rgn, CGRect *r) {
    static u32 fn;
    u32 m, out;
    ga_t a[2];
    if (!rgn) return 0;
    if (!fn) fn = guest_sym("CoreGraphics", "_CGSGetRegionBounds");
    if (!fn) return 0;
    m = guest_scratch_mark();
    out = guest_scratch(4 * WSZ);
    a[0] = rgn;
    a[1] = out;
    guest_call(c, fn, 2, a);
    *r = get_rect(out);
    guest_scratch_release(m);
    return 1;
}

static ga_t gregion_new(cpu_t *c, CGRect r) {
    static u32 fn;
    u32 m, in, out;
    ga_t a[2], g;
    if (!fn) fn = guest_sym("CoreGraphics", "_CGSNewRegionWithRect");
    if (!fn) return 0;
    m = guest_scratch_mark();
    in = guest_scratch(4 * WSZ);
    out = guest_scratch(WSZ);
    put_rect(in, (float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height);
    a[0] = in;
    a[1] = out;
    guest_call(c, fn, 2, a);
    g = ldp(out);
    guest_scratch_release(m);
    return g;
}

static CFTypeRef nregion(CGRect r) {
    NSKY(int, CGSNewRegionWithRect, (const CGRect *, CFTypeRef *));
    CFTypeRef rg = 0;
    if (p_CGSNewRegionWithRect) p_CGSNewRegionWithRect(&r, &rg);
    return rg;
}

/* A guest region as a native one, rectangle by rectangle; b: its bounds (a rectangular region is just that).
   Window shapes were sent as their bounds: HIToolbox's resize outline (ResizeWindow / GrowWindow without live
   resize - AppleWorks 6) is a window shaped as a thin frame, and it stood as a black rectangle over the whole
   window being resized. PPCX_NO_SHAPEREGION=1: bounds, as before. */
static CFTypeRef nregion_guest(cpu_t *c, ga_t rgn, CGRect b) {
    static u32 frect, fenum, fnext, frel;
    static int off = -1;
    NSKY(int, CGSNewRegionWithRectList, (const CGRect *, u32, CFTypeRef *));
    CGRect *v = 0;
    u32 n = 0, cap = 0;
    ga_t e, a[1], p;
    CFTypeRef rg = 0;
    if (off < 0) off = getenv("PPCX_NO_SHAPEREGION") ? 1 : 0;
    if (off || !rgn || !p_CGSNewRegionWithRectList) return nregion(b);
    if (!frect) {
        frect = guest_sym("CoreGraphics", "_CGSRegionIsRectangular");
        fenum = guest_sym("CoreGraphics", "_CGSRegionEnumerator");
        fnext = guest_sym("CoreGraphics", "_CGSNextRect");
        frel = guest_sym("CoreGraphics", "_CGSReleaseRegionEnumerator");
    }
    if (!frect || !fenum || !fnext || !frel) return nregion(b);
    a[0] = rgn;
    if (guest_call(c, frect, 1, a) & 0xff) return nregion(b);
    a[0] = rgn;
    if (!(e = guest_call(c, fenum, 1, a))) return nregion(b);
    for (;;) {
        a[0] = e;
        if (!(p = guest_call(c, fnext, 1, a)) || !mem_mapped(p, 4 * WSZ)) break;
        if (n == cap) {
            CGRect *nv = realloc(v, (cap = cap ? cap * 2 : 16) * sizeof *v);
            if (!nv) break;
            v = nv;
        }
        v[n++] = get_rect(p);
        if (n >= 65536) break;
    }
    a[0] = e;
    guest_call(c, frel, 1, a);
    if (n) p_CGSNewRegionWithRectList(v, n, &rg);
    free(v);
    return rg ? rg : nregion(b);
}

/* Keeps region rgn, a window's shape, as a list of rectangles in w, for the drawing of windows that aren't
   rectangular. b: the region's bounds. */
static void shape_save(cpu_t *c, win_t *w, ga_t rgn, CGRect b) {
    static u32 frect, fenum, fnext, frel;
    ga_t a[1], e, p;
    int n = 0, cap = 0;
    CGRect *v = 0;
    free(w->shape_rects);
    w->shape_rects = 0;
    w->nshape_rects = 0;
    if (!rgn) return;
    if (!frect) {
        frect = guest_sym("CoreGraphics", "_CGSRegionIsRectangular");
        fenum = guest_sym("CoreGraphics", "_CGSRegionEnumerator");
        fnext = guest_sym("CoreGraphics", "_CGSNextRect");
        frel = guest_sym("CoreGraphics", "_CGSReleaseRegionEnumerator");
    }
    if (!frect || !fenum || !fnext || !frel) return;
    a[0] = rgn;
    if (guest_call(c, frect, 1, a) & 0xff) {
        v = malloc(sizeof *v);
        if (v) {
            v[0] = CGRectMake(0, 0, b.size.width, b.size.height);
            w->shape_rects = v;
            w->nshape_rects = 1;
        }
        return;
    }
    a[0] = rgn;
    if (!(e = guest_call(c, fenum, 1, a))) return;
    for (;;) {
        a[0] = e;
        if (!(p = guest_call(c, fnext, 1, a)) || !mem_mapped(p, 4 * WSZ)) break;
        if (n == cap) {
            CGRect *nv = realloc(v, (size_t)(cap = cap ? cap * 2 : 8) * sizeof *v);
            if (!nv) break;
            v = nv;
        }
        v[n++] = CGRectOffset(get_rect(p), -b.origin.x, -b.origin.y);
        if (n >= 4096) break;
    }
    a[0] = e;
    guest_call(c, frel, 1, a);
    w->shape_rects = v;
    w->nshape_rects = n;
}

static void store_open(win_t *w);

/* Clears the window and fills its shape with the color set for it (CGSSetWindowAutofillColor). */
static void autofill_paint(win_t *w) {
    int iw, ih, sc, pw, ph, i, y, x;
    size_t wrb;
    u8 *bits;
    u32 px;
    if (!w || !w->autofill || !w->store) return;
    iw = (int)(w->w + 0.5f);
    ih = (int)(w->h + 0.5f);
    if (iw <= 0 || ih <= 0) return;
    if (iw > g_rb / 4) iw = g_rb / 4;
    if (ih > g_rows) ih = g_rows;
    sc = WIN_SCALE(w);
    pw = iw * sc;
    ph = ih * sc;
    wrb = (size_t)WIN_ROWBYTES(w);
    store_open(w);
    bits = (u8 *)GPTR(win_bits(w));
    for (y = 0; y < ph; y++) memset(bits + (size_t)y * wrb, 0, (size_t)pw * 4);
    px = __builtin_bswap32(w->autofill_argb ? w->autofill_argb : 0xff404040u);
    if (w->nshape_rects > 0 && w->shape_rects) {
        for (i = 0; i < w->nshape_rects; i++) {
            int x0 = (int)(w->shape_rects[i].origin.x * sc + 0.5f);
            int y0 = (int)(w->shape_rects[i].origin.y * sc + 0.5f);
            int x1 = (int)((w->shape_rects[i].origin.x + w->shape_rects[i].size.width) * sc + 0.5f);
            int y1 = (int)((w->shape_rects[i].origin.y + w->shape_rects[i].size.height) * sc + 0.5f);
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > pw) x1 = pw;
            if (y1 > ph) y1 = ph;
            for (y = y0; y < y1; y++) {
                u32 *row = (u32 *)(bits + (size_t)y * wrb);
                for (x = x0; x < x1; x++) row[x] = px;
            }
        }
    }
    w->wdirty = 1;
    w->wall = 1;
}

/* a guest CFString's text (UTF-8) */
static int gcfstr(cpu_t *c, ga_t s, char *out, u32 n) {
    static u32 f;
    u32 m, b;
    ga_t a[4];
    int ok;
    out[0] = 0;
    if (!s) return 0;
    if (!f) f = guest_sym("CoreFoundation", "_CFStringGetCString");
    if (!f) return 0;
    m = guest_scratch_mark();
    b = guest_scratch(n);
    /* kCFStringEncodingUTF8 */
    a[0] = s;
    a[1] = b;
    a[2] = gint(n);
    a[3] = 0x08000100u;
    ok = (guest_call(c, f, 4, a) & 0xff) != 0;
    if (ok) {
        mem_copyin(out, b, n);
        out[n - 1] = 0;
    }
    guest_scratch_release(m);
    return ok;
}

/* Frame relay (screen savers on macOS 14+): loginwindow shows the screen saver above every other window and space,
   so the saver host's own window cannot be seen. With OAH_FRAME_FILE=path (set by the screen saver agent) the first
   big window's pixels go into that file, mapped shared, and the native shim saver draws them:
   a 64-byte header (magic 'RSFR', width, height, rowbytes, seq - odd while a frame is written -, opaque, scale) and
   the rows, 32-bit big-endian premultiplied ARGB. The window itself is made transparent and moved out of sight. */
typedef struct {
    u32 magic, width, height, rowbytes, seq, opaque, scale, pad[9];
} frame_hdr_t;

static int surf_gl_dirty_rows(win_t *w, int sc, int ph, int *y0, int *y1);
static void surf_gl_composite_ios(win_t *w, u8 *base, size_t srb, int pw, int ph, int sc, int fy0, int fy1);

/* For the screen savers: writes the window's picture into the file OAH_FRAME_FILE, from which the native saver
   shows it. 1: done, and the window itself stays unseen. */
static int frame_put(win_t *w, const u8 *bits, size_t wrb, int iw, int ih) {
    static int on = -1, fd = -1;
    static ga_t fwid;
    static u8 *map;
    static size_t maplen;
    frame_hdr_t *h;
    size_t need, rb = (size_t)iw * 4;
    int y;
    if (on < 0) {
        const char *f = getenv("OAH_FRAME_FILE");
        on = f && *f && (fd = open(f, O_RDWR | O_CREAT, 0644)) >= 0;
        if (f) fprintf(stderr, "[frame] relay to %s: %s\n", f, on ? "on" : "off");
    }
    if (!on) return 0;
    if (!fwid) { /* the first big window is the saver's */
        NSKY(int, CGSSetWindowAlpha, (u32, u32, float));
        NSKY(int, CGSMoveWindow, (u32, u32, const CGPoint *));
        if (iw * ih < 200 * 200) return 0;
        fwid = w->wid;
        if (p_CGSSetWindowAlpha) p_CGSSetWindowAlpha(cgs_cid(), w->wid, 0.0f);
        {
            CGPoint far = {-30000, -30000};
            if (p_CGSMoveWindow && !getenv("OAH_FRAME_NOMOVE")) p_CGSMoveWindow(cgs_cid(), w->wid, &far);
        }
        fprintf(stderr, "[frame] window %llu (%dx%d) relayed\n", (u64)w->wid, iw, ih);
    }
    if (w->wid != fwid) return 0;
    need = sizeof(frame_hdr_t) + rb * (size_t)ih;
    if (need != maplen) {
        if (map) munmap(map, maplen);
        map = 0;
        maplen = 0;
        if (ftruncate(fd, (off_t)need)) return 1;
        if ((map = mmap(0, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
            map = 0;
            return 1;
        }
        maplen = need;
    }
    h = (frame_hdr_t *)map;
    h->seq |= 1;
    __sync_synchronize();
    h->magic = 0x52534652u;
    h->width = (u32)iw;
    h->height = (u32)ih;
    h->rowbytes = (u32)rb;
    h->opaque = (u32)w->opaque;
    h->scale = 1;
    for (y = 0; y < ih; y++) memcpy(map + sizeof *h + (size_t)y * rb, bits + (size_t)y * wrb, rb);
    /* OpenGL's frames are kept beside the store (cgs_surface_gl_put), in this Mac's byte order: laid over it here too
       (screen savers that draw with OpenGL were black) */
    {
        int y0 = ih, y1 = 0;
        u32 *px = (u32 *)(map + sizeof *h);
        size_t i, a, b;
        w->gl_dirty = 0;
        if (surf_gl_dirty_rows(w, 1, ih, &y0, &y1) && y0 < y1) {
            a = (size_t)y0 * (size_t)iw;
            b = (size_t)y1 * (size_t)iw;
            for (i = a; i < b; i++) px[i] = __builtin_bswap32(px[i]);
            surf_gl_composite_ios(w, (u8 *)px, rb, iw, ih, 1, y0, y1);
            for (i = a; i < b; i++) px[i] = __builtin_bswap32(px[i]);
        }
    }
    __sync_synchronize();
    h->seq++;
    return 1;
}

/* ---- the blit: the changed band of rows into the native window ---- */
/* Each flush compared the whole store with the pixels last sent, to find the rows that changed. An app that
   flushes when nothing changed paid for it every time: Photoshop CS2, idle, flushes 8 windows ~125 times a second
   (15% of a processor, the compares). Now the store (whole host pages: mem_alloc MEM_ANYWHERE_HPAGE) is made
   read-only once compared; the first write after that - the guest's code, QuickDraw, ppcx's own copies -
   faults once, marks it written and opens it again (store_fault, from cpu.c's fault handler), and a flush with
   nothing written since skips the compare. On by default (PPCX_STORETRACK=0 or PPCX_NO_STORETRACK=1: off); it was off
   for a morning over Build-a-lot 4's loading picture after Build-a-lot 3, which turned out to be the e2e test reading
   a window the game had ordered out. OpenGL's and full-screen windows are not tracked.
   Photoshop's idle CPU with it: 11.6% against 15.5%. */
static int track_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("PPCX_STORETRACK") && !atoi(getenv("PPCX_STORETRACK"))) && !getenv("PPCX_NO_STORETRACK");
    return on;
}

static size_t store_len(win_t *w) {
    size_t hp = (size_t)getpagesize(), n = (size_t)WIN_ROWS(w) * (size_t)WIN_ROWBYTES(w);
    return (n + hp - 1) / hp * hp;
}

static void store_lock(win_t *w);
static void store_unlock(win_t *w);

static void store_open(win_t *w) { /* writable again (before its memory is freed) */
    store_lock(w);
    if (w->wtrack) {
        mprotect(GPTR(w->store), store_len(w), PROT_READ | PROT_WRITE);
        w->wtrack = 0;
    }
    store_unlock(w);
}

/* read-only until written: just before a compare (g_blit_mu & store_lock held) */
static void store_arm(win_t *w) {
    if (!track_on() || !w->store || w->notrack || w->fs || g_fs_captured || g_fs_wid ||
        /* (not a full-screen game's: Build-a-lot 4's title stayed on its loading picture now and then) */
        ((uintptr_t)GPTR(w->store) & (size_t)(getpagesize() - 1))) {
        if (w->wtrack && w->store) {
            mprotect(GPTR(w->store), store_len(w), PROT_READ | PROT_WRITE);
            w->wtrack = 0;
        }
        return;
    }
    w->pgn = 0;
    w->pgmin = 0x7fffffff;
    w->pgmax = -1;
    w->gen++;
    /* (set first: a write right after the mprotect must be known as ours) */
    w->wdirty = 0;
    w->wtrack = 1;
    if (mprotect(GPTR(w->store), store_len(w), PROT_READ)) w->wtrack = 0;
}

/* Writes the kernel makes (no fault: it refuses, or it maps new pages over the store) - guest_copy's page remap
   (CG's vm_copy of a big image into a window: Keynote's slide canvas stayed as it was), read / pread / readv /
   recv into a store: before such a call, a store in that range is opened and kept untracked from then on */
void cgs_store_untrack(ga_t a, ga_t len) {
    extern int g_in_child;
    int i;
    if (g_in_child || !track_on() || !len) return;
    pthread_mutex_lock(&g_blit_mu);
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->store && !w->notrack && a < w->store + ga_of(store_len(w)) && w->store < a + len) {
            w->notrack = 1;
            store_open(w);
            w->wdirty = 1;
            CGSLOG("[cgs] window %llu: its store written by the kernel - compared at every flush from now on\n",
                (u64)w->wid);
        }
    }
    pthread_mutex_unlock(&g_blit_mu);
}

/* A written page is opened alone and noted, so that the compare need look only at the rows of the pages written
   (a pulsing default button, a blinking caret: a few rows of a large window, 30 times a second); past PG_MAX pages
   in one frame the whole store is opened (a full redraw: one fault, not hundreds). PPCX_STOREPAGES=0: the whole
   store at the first write. */
#define PG_MAX 96

static int pages_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_STOREPAGES") || atoi(getenv("PPCX_STOREPAGES"));
    return on;
}

static void amin(volatile int *p, int v) {
    int o;
    while ((o = *p) > v && !__sync_bool_compare_and_swap(p, o, v));
}

static void amax(volatile int *p, int v) {
    int o;
    while ((o = *p) < v && !__sync_bool_compare_and_swap(p, o, v));
}

static void store_lock(win_t *w) {
    while (__sync_lock_test_and_set(&w->lk, 1));
}

static void store_unlock(win_t *w) {
    __sync_lock_release(&w->lk);
}

/* cpu.c's fault handler: a write to a tracked store (any thread, guest or host code). Signal context: no locks */
int cgs_store_fault(ga_t ga) {
    int i;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wtrack && w->store && ga >= w->store && (size_t)(ga - w->store) < store_len(w)) {
            size_t hp = (size_t)getpagesize();
            int pg = (int)((size_t)(ga - w->store) / hp);
            /* (the same page faulting again in one arming: open it all) */
            static __thread ga_t last_ga;
            static __thread int last_gen, again;
            again = (ga / hp == last_ga / hp && w->gen == last_gen) ? again + 1 : 0;
            last_ga = ga;
            last_gen = w->gen;
            store_lock(w);
            /* (opened meanwhile: the access is tried again) */
            if (!w->wtrack) {
                store_unlock(w);
                return 1;
            }
            if (pages_on() && again < 2 && ++w->pgn <= PG_MAX) {
                /* (the page and its neighbours: an access across a page boundary is reported at its first byte,
                   which may lie in a page already open - opening only that one, the access faulted for ever:
                   Photoshop at 100% CPU) */
                int p0 = pg > 0 ? pg - 1 : 0, p1 = pg + 1, np = (int)(store_len(w) / hp);
                if (p1 >= np) p1 = np - 1;
                amin(&w->pgmin, p0);
                amax(&w->pgmax, p1);
                w->wdirty = 1;
                mprotect((u8 *)GPTR(w->store) + (size_t)p0 * hp, (size_t)(p1 - p0 + 1) * hp, PROT_READ | PROT_WRITE);
            } else {
                mprotect(GPTR(w->store), store_len(w), PROT_READ | PROT_WRITE);
                w->wall = 1;
                w->wdirty = 1;
                w->wtrack = 0;
            }
            store_unlock(w);
            return 1;
        }
    }
    return 0;
}

static int g_si_dirty_any;

/* Puts what the guest drew into window w's memory on the screen: the changed rows, brought into the native window
   with its shape, opacity and scale. The caller holds g_blit_mu. */
static void blit_locked(win_t *w) {
    if (w->sitem) g_si_dirty_any = 1;
    NSKY(CGContextRef, CGWindowContextCreate, (u32, u32, CFTypeRef));
    static CGColorSpaceRef cs;
    /* iw x ih: the window in points; pw x ph: its pixels in the store (twice as many each way for a 2x window) */
    int sc = WIN_SCALE(w), iw = (int)(w->w + 0.5f), ih = (int)(w->h + 0.5f), pw, ph, y0 = 0, y1, y, lo = 0, hi = 0;
    size_t rowb, wrb = WIN_ROWBYTES(w);
    const u8 *bits;
    CGDataProviderRef dp;
    CGImageRef img;
    if (!w->store || iw <= 0 || ih <= 0) return;
    if (w->wid == g_menubar_wid && mb_native()) {
        g_mb_dirty = 1;
        g_mainrl_pending = 1;
        return;
    }
    if (iw > g_rb / 4) iw = g_rb / 4;
    if (ih > g_rows) ih = g_rows;
    pw = iw * sc;
    ph = ih * sc;
    if (!w->nslayer && !w->nctx) {
        w->nctx = p_CGWindowContextCreate ? p_CGWindowContextCreate(cgs_cid(), w->wid, 0) : 0;
        CGSLOG("[cgs] native context for window %llu: %p\n", (u64)w->wid, (void *)w->nctx);
        if (!w->nctx) return;
    }
    if (!cs) cs = CGColorSpaceCreateDeviceRGB();
    if (sc > 1) lowres_push(w); /* what QuickDraw or OpenGL drew at 1x */
    bits = (const u8 *)GPTR(win_bits(w));
    rowb = (size_t)pw * 4;
    y1 = ph;
    if (frame_put(w, bits, wrb, pw, ph)) return; /* shown by the saver shim instead */
    /* only what changed: compare with the last pixels sent (rows of pixels) */
    { /* PPCX_TRACKLOG=1: flushes a second skipped (nothing written) and compared, per window, every 5 s */
        static int lg = -1;
        static double t0;
        static unsigned long nsk[MAXWIN], ncmp[MAXWIN];
        int skip = w->shadow && w->shw == pw && w->shh == ph && w->wtrack && !w->wdirty;
        if (lg < 0) lg = getenv("PPCX_TRACKLOG") != 0;
        if (lg) {
            double t = CFAbsoluteTimeGetCurrent();
            int i = (int)(w - g_windows);
            if (skip)
                nsk[i]++;
            else
                ncmp[i]++;
            if (t - t0 >= 5) {
                if (t0)
                    for (i = 0; i < MAXWIN; i++)
                        if (nsk[i] || ncmp[i])
                            fprintf(stderr, "[track] window %llu: %.1f skipped, %.1f compared a second\n",
                                (u64)(g_windows[i].wid), nsk[i] / (t - t0), ncmp[i] / (t - t0));
                memset(nsk, 0, sizeof nsk);
                memset(ncmp, 0, sizeof ncmp);
                t0 = t;
            }
        }
        if (skip && !w->gl_dirty) return; /* (nothing written since the last compare) */
    }
    { /* only some pages written (store_fault): the rows they hold; noted and armed again under the store's lock */
        int band, pmin, pmax;
        lo = 0;
        hi = ph;
        store_lock(w);
        band = w->wtrack && w->wdirty && w->pgmax >= 0 && !w->wall;
        pmin = w->pgmin;
        pmax = w->pgmax;
        w->wall = 0;
        store_arm(w);
        store_unlock(w);
        if (band) {
            size_t hp = (size_t)getpagesize();
            long off0 = (long)((size_t)pmin * hp) - (long)(win_bits(w) - w->store),
                 off1 = (long)((size_t)(pmax + 1) * hp) - (long)(win_bits(w) - w->store);
            lo = off0 <= 0 ? 0 : (int)(off0 / (long)wrb);
            hi = off1 <= 0 ? 0 : (int)((off1 + (long)wrb - 1) / (long)wrb);
            if (hi > ph) hi = ph;
            if (lo > hi) lo = hi;
        }
    }
    if (!w->shadow || w->shw != pw || w->shh != ph) {
        free(w->shadow);
        w->shadow = malloc((size_t)ph * rowb);
        w->shw = w->shadow ? pw : 0;
        w->shh = w->shadow ? ph : 0;
        if (w->shadow)
            for (y = 0; y < ph; y++) memcpy(w->shadow + y * rowb, bits + (size_t)y * wrb, rowb);
    } else {
        for (y0 = lo; y0 < hi && !memcmp(w->shadow + y0 * rowb, bits + (size_t)y0 * wrb, rowb); y0++);
        if (y0 == hi) {
            if (!w->gl_dirty) return;
            y0 = ph;
            y1 = 0;
        } else {
            for (y1 = hi; y1 > y0 && !memcmp(w->shadow + (y1 - 1) * rowb, bits + (size_t)(y1 - 1) * wrb, rowb); y1--);
            for (y = y0; y < y1; y++) memcpy(w->shadow + y * rowb, bits + (size_t)y * wrb, rowb);
        }
    }
    if (w->gl_dirty) {
        surf_gl_dirty_rows(w, sc, ph, &y0, &y1);
        w->gl_dirty = 0;
        if (y0 >= y1) {
            y0 = 0;
            y1 = ph;
        }
    }
    /* whole points: the band is drawn in point coordinates */
    if (sc > 1) {
        y0 -= y0 % sc;
        y1 += (sc - y1 % sc) % sc;
    }
    if (ENV_ONCE("PPCX_BLITDUMP")) { /* diagnostic: the window's pixels as a PPM */
        char fn[128];
        FILE *f;
        int yy, xx;
        snprintf(fn, sizeof fn, "/tmp/ppcx_blit_%llu_%lu.ppm", (u64)w->wid, w->flushes);
        if ((f = fopen(fn, "wb"))) {
            fprintf(f, "P6 %d %d 255\n", pw, ph);
            for (yy = 0; yy < ph; yy++)
                for (xx = 0; xx < pw; xx++) fwrite(bits + (size_t)yy * wrb + (size_t)xx * 4 + 1, 1, 3, f);
            fclose(f);
        }
    }
    { /* a translucent window's opaque shape (kept back from the window server, above): those pixels made
         opaque in a copy of the changed rows (alpha is the first byte). A shape as wide as the window (a titled
         window: the frame less its rounded corners) needs the copy only in the rows of its corners and outside
         it: the rows between are drawn as they are, without their alpha - a document window or a game redrawn
         whole each frame did the copy for every pixel. */
        static u8 *cp;
        static size_t cpn;
        static int pass = -1;
        int ox0, ox1, oy0, oy1;
        static int corner = -1;
        int cr;
        if (pass < 0) pass = getenv("PPCX_OPAQUESHAPE") ? 1 : 0;
        if (corner < 0) corner = getenv("PPCX_OPAQUECORNERS") ? 0 : 6;
        cr = corner * sc;
        if (!w->nslayer && !pass && !w->opaque && w->has_oshape &&
            (ox0 = (int)w->oshape.origin.x * sc) < (ox1 = (int)(w->oshape.origin.x + w->oshape.size.width) * sc) &&
            (oy0 = (int)w->oshape.origin.y * sc) < (oy1 = (int)(w->oshape.origin.y + w->oshape.size.height) * sc) &&
            (cpn >= (size_t)ph * rowb || (cp = realloc(cp, cpn = (size_t)ph * rowb)))) {
            int r[2][2], nr = 0, k, m0 = oy0 + cr, m1 = oy1 - cr;
            if (ox0 < 0) ox0 = 0;
            if (ox1 > pw) ox1 = pw;
            if (m0 < y0) m0 = y0;
            if (m1 > y1) m1 = y1;
            CGContextSetBlendMode(w->nctx, kCGBlendModeCopy);
            /* the middle rows: opaque as they are */
            if (ox0 == 0 && ox1 == pw && m1 > m0 && !getenv("PPCX_NO_BLITBANDS")) {
                dp = CGDataProviderCreateWithData(0, bits + (size_t)m0 * wrb, (size_t)(m1 - m0) * wrb, 0);
                img = CGImageCreate((size_t)pw, (size_t)(m1 - m0), 8, 32, wrb, cs,
                    kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipFirst, dp, 0, 0, kCGRenderingIntentDefault);
                CGContextDrawImage(w->nctx, CGRectMake(0, (float)(ph - m1) / sc, iw, (float)(m1 - m0) / sc), img);
                CGImageRelease(img);
                CGDataProviderRelease(dp);
                if (m0 > y0) {
                    r[nr][0] = y0;
                    r[nr][1] = m0;
                    nr++;
                }
                if (y1 > m1) {
                    r[nr][0] = m1;
                    r[nr][1] = y1;
                    nr++;
                }
            } else {
                r[0][0] = y0;
                r[0][1] = y1;
                nr = 1;
            }
            for (k = 0; k < nr; k++) {
                int a0 = r[k][0], a1 = r[k][1];
                /* (whole points) */
                if (sc > 1) {
                    a0 -= a0 % sc;
                    a1 += (sc - a1 % sc) % sc;
                    if (a1 > ph) a1 = ph;
                }
                for (y = a0; y < a1; y++) {
                    u8 *d = cp + (size_t)(y - a0) * rowb;
                    int x;
                    memcpy(d, bits + (size_t)y * wrb, rowb);
                    /* (but not the shape's corners: 10.6's opaque shape is the window less its rounded corners, of
                       which only the bounds reach us - the corners outside the frame's curve showed black at the top of
                       windows. There the window's own alpha stays; PPCX_OPAQUECORNERS=1: as before) */
                    if (y >= oy0 && y < oy1)
                        for (x = ox0; x < ox1; x++) {
                            if (cr && (y - oy0 < cr || oy1 - 1 - y < cr) && (x - ox0 < cr || ox1 - 1 - x < cr))
                                continue;
                            d[(size_t)x * 4] = 0xff;
                        }
                }
                dp = CGDataProviderCreateWithData(0, cp, (size_t)(a1 - a0) * rowb, 0);
                img = CGImageCreate((size_t)pw, (size_t)(a1 - a0), 8, 32, rowb, cs,
                    kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedFirst, dp, 0, 0, kCGRenderingIntentDefault);
                CGContextDrawImage(w->nctx, CGRectMake(0, (float)(ph - a1) / sc, iw, (float)(a1 - a0) / sc), img);
                CGImageRelease(img);
                CGDataProviderRelease(dp);
            }
            CGContextFlush(w->nctx);
            goto drawn;
        }
    }
    if (w->nslayer) {
        static int no_ios = -1;
        if (no_ios < 0) no_ios = getenv("PPCX_NO_IOSURFACE") ? 1 : 0;
        if (!no_ios) {
            int full = 0;
            if (!w->iosurf[0] || !w->iosurf[1] || w->iosw != pw || w->iosh != ph) {
                int srb = (pw * 4 + 15) & ~15, bpe = 4, pf = 0x42475241 /* BGRA */;
                CFStringRef ks[5] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                    kIOSurfaceBytesPerRow, kIOSurfacePixelFormat};
                CFNumberRef vs[5] = {CFNumberCreate(0, kCFNumberIntType, &pw), CFNumberCreate(0, kCFNumberIntType, &ph),
                    CFNumberCreate(0, kCFNumberIntType, &bpe), CFNumberCreate(0, kCFNumberIntType, &srb),
                    CFNumberCreate(0, kCFNumberIntType, &pf)};
                CFDictionaryRef props = CFDictionaryCreate(0, (const void **)ks, (const void **)vs, 5,
                    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                int ki;
                for (ki = 0; ki < 5; ki++)
                    if (vs[ki]) CFRelease(vs[ki]);
                for (int _bi = 0; _bi < 2; _bi++)
                    if (w->iosurf[_bi]) {
                        CFRelease(w->iosurf[_bi]);
                        w->iosurf[_bi] = 0;
                    }
                if (props) {
                    w->iosurf[0] = IOSurfaceCreate(props);
                    w->iosurf[1] = IOSurfaceCreate(props);
                    CFRelease(props);
                }
                w->iosw = (w->iosurf[0] && w->iosurf[1]) ? pw : 0;
                w->iosh = w->iosw ? ph : 0;
                w->ioso = w->opaque;
                w->ios_cur = 0;
                w->ios_d0[0] = 0;
                w->ios_d1[0] = ph;
                w->ios_d0[1] = 0;
                w->ios_d1[1] = ph;
                full = 1;
            } else if (w->ioso != w->opaque) {
                w->ioso = w->opaque;
                full = 1;
                w->ios_d0[0] = 0;
                w->ios_d1[0] = ph;
                w->ios_d0[1] = 0;
                w->ios_d1[1] = ph;
            }
            if (w->iosurf[0] && w->iosurf[1]) {
                void appkit_win_blit_surf(void *, void *);
                int nxt = w->ios_cur ^ 1;
                /* Union new dirty band [y0,y1) into both buffers so each ping-pong surface stays exact. */
                for (int _bi = 0; _bi < 2; _bi++) {
                    if (full) {
                        w->ios_d0[_bi] = 0;
                        w->ios_d1[_bi] = ph;
                    } else {
                        if (y0 < w->ios_d0[_bi]) w->ios_d0[_bi] = y0;
                        if (y1 > w->ios_d1[_bi]) w->ios_d1[_bi] = y1;
                    }
                }
                int fy0 = w->ios_d0[nxt] < 0 ? 0 : w->ios_d0[nxt];
                int fy1 = w->ios_d1[nxt] > ph ? ph : w->ios_d1[nxt];
                if (IOSurfaceLock(w->iosurf[nxt], 0, NULL) == kIOReturnSuccess) {
                    u8 *base = (u8 *)IOSurfaceGetBaseAddress(w->iosurf[nxt]);
                    size_t srb = IOSurfaceGetBytesPerRow(w->iosurf[nxt]);
                    u32 or_a = w->opaque ? 0xff000000u : 0u;
                    int nonrect =
                        g_blue && w->nshape_rects > 0 &&
                        !(w->nshape_rects == 1 && w->shape_rects[0].origin.x <= 0.5f &&
                            w->shape_rects[0].origin.y <= 0.5f && w->shape_rects[0].size.width >= w->w - 0.5f &&
                            w->shape_rects[0].size.height >= w->h - 0.5f);
                    for (y = fy0; y < fy1; y++) {
                        const u32 *sp = (const u32 *)(bits + (size_t)y * wrb);
                        u32 *dp32 = (u32 *)(base + (size_t)y * srb);
                        int x;
                        if (nonrect) {
                            memset(dp32, 0, (size_t)pw * 4);
                            for (int ri = 0; ri < w->nshape_rects; ri++) {
                                int ry0 = (int)(w->shape_rects[ri].origin.y * sc + 0.5f);
                                int ry1 =
                                    (int)((w->shape_rects[ri].origin.y + w->shape_rects[ri].size.height) * sc + 0.5f);
                                if (y < ry0 || y >= ry1) continue;
                                int rx0 = (int)(w->shape_rects[ri].origin.x * sc + 0.5f);
                                int rx1 =
                                    (int)((w->shape_rects[ri].origin.x + w->shape_rects[ri].size.width) * sc + 0.5f);
                                if (rx0 < 0) rx0 = 0;
                                if (rx1 > pw) rx1 = pw;
                                for (x = rx0; x < rx1; x++) dp32[x] = __builtin_bswap32(sp[x]) | or_a;
                            }
                        } else {
                            for (x = 0; x < pw; x++) dp32[x] = __builtin_bswap32(sp[x]) | or_a;
                        }
                    }
                    surf_gl_composite_ios(w, base, srb, pw, ph, sc, fy0, fy1);
                    IOSurfaceUnlock(w->iosurf[nxt], 0, NULL);
                    w->ios_d0[nxt] = ph;
                    w->ios_d1[nxt] = 0;
                    w->ios_cur = nxt;
                    appkit_win_blit_surf(w->nslayer, w->iosurf[nxt]);
                    goto drawn;
                }
            }
        }
        {
            void appkit_win_blit(void *, CGImageRef);
            const u8 *src = w->shadow ? w->shadow : bits;
            size_t srb = w->shadow ? rowb : wrb;
            dp = CGDataProviderCreateWithData(0, src, (size_t)ph * srb, 0);
            img = CGImageCreate((size_t)pw, (size_t)ph, 8, 32, srb, cs,
                kCGBitmapByteOrder32Big | (w->opaque ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst),
                dp, 0, 0, kCGRenderingIntentDefault);
            appkit_win_blit(w->nslayer, img);
            CGImageRelease(img);
            CGDataProviderRelease(dp);
            goto drawn;
        }
    }
    dp = CGDataProviderCreateWithData(0, bits + (size_t)y0 * wrb, (size_t)(y1 - y0) * wrb, 0);
    img = CGImageCreate((size_t)pw, (size_t)(y1 - y0), 8, 32, wrb, cs,
        kCGBitmapByteOrder32Big | (w->opaque ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst), dp, 0, 0,
        kCGRenderingIntentDefault);
    CGContextSetBlendMode(w->nctx, kCGBlendModeCopy);
    /* in points, bottom-left origin (a 2x window's context has 2 pixels a point) */
    CGContextDrawImage(w->nctx, CGRectMake(0, (float)(ph - y1) / sc, iw, (float)(y1 - y0) / sc), img);
    CGContextFlush(w->nctx);
    CGImageRelease(img);
    CGDataProviderRelease(dp);
drawn:
    if (++w->flushes <= 3 || g_trace)
        CGSLOG("[cgs] flushed window %llu (%dx%d, rows %d-%d)\n", (u64)w->wid, iw, ih, y0, y1);
}

/* PPCX_SWAPLOG=1: window flushes a second (2D drawing), with gl.c's swaps */
static void blit_log(void) {
    static int on = -1;
    static unsigned long n, n0;
    static double t0;
    double t;
    if (on < 0) on = getenv("PPCX_SWAPLOG") ? 1 : 0;
    if (!on) return;
    n++;
    t = CFAbsoluteTimeGetCurrent();
    if (t - t0 >= 5) {
        if (t0) fprintf(stderr, "[cgs] %.1f window flushes a second over %.0f s\n", (n - n0) / (t - t0), t - t0);
        t0 = t;
        n0 = n;
    }
}

static void blit(win_t *w) {
    blit_log();
    pthread_mutex_lock(&g_blit_mu);
    if (w->wid) blit_locked(w);
    pthread_mutex_unlock(&g_blit_mu);
}

/* ---- windows ---- */
static void make_foreground(void);

/* CGSNewWindow: a native window of this shape at x, y with memory for its pixels, noted in g_windows; its number
   goes to widp. The result is the window server's error. */
static u32 new_window(cpu_t *c, int type, float x, float y, ga_t shape, ga_t widp) {
    NSKY(int, CGSNewWindow, (u32, int, float, float, CFTypeRef, u32 *));
    CGRect b;
    CFTypeRef nr;
    ga_t wid = 0;
    int err, i;
    static unsigned long seq;
    cgs_cid();
    desk_init();
    make_foreground(); /* the window server routes events only to foreground apps */
    if (!gregion_bounds(c, shape, &b)) b = CGRectMake(0, 0, 1, 1);
    void *nswin = 0, *nslayer = 0;
    {
        int appkit_new_window(float, float, float, float, ga_t *, void **, void **);
        err = (g_blue && R(3) == cgs_cid()) ? -1
                                            : appkit_new_window(x + (float)b.origin.x, y + (float)b.origin.y,
                                                  (float)b.size.width, (float)b.size.height, &wid, &nswin, &nslayer);
    }
    if (err) {
        nr = nregion(b);
        float hy = y + (g_blue ? (float)g_notch_top : 0.f);
        u32 nw = 0;
        err = p_CGSNewWindow ? p_CGSNewWindow(cgs_cid(), type, x, hy, nr, &nw) : -1;
        /* made buffered */
        if (err && type != 2 && p_CGSNewWindow) err = p_CGSNewWindow(cgs_cid(), 2, x, hy, nr, &nw);
        wid = nw;
        if (nr) CFRelease(nr);
    }
    CGSLOG("[cgs] NewWindow type %d at %.0f,%.0f shape %.0f,%.0f %.0fx%.0f -> err %d wid %llu%s\n", type, x, y,
        b.origin.x, b.origin.y, b.size.width, b.size.height, err, (u64)wid, nswin ? " (NSWindow)" : "");
    if (err || !wid) return err ? (u32)err : 1000;
    for (i = 0; i < MAXWIN && g_windows[i].wid; i++);
    if (i < MAXWIN) {
        win_t *w = &g_windows[i];
        memset(w, 0, sizeof *w);
        w->wid = wid;
        w->gcid = R(3);
        w->type = type;
        w->opaque = 1;
        w->seq = ++seq;
        w->nswin = nswin;
        w->nslayer = nslayer;
        w->x = x + (float)b.origin.x;
        w->y = y + (float)b.origin.y;
        w->w = (float)b.size.width;
        w->h = (float)b.size.height;
        w->scale = (w->w > 3000.f || w->h > 2000.f) ? 1 : retina_scale();
        /* (whole host pages: store_arm) */
        w->store = mem_alloc(0x10000000u, (u32)WIN_ROWS(w) * (u32)WIN_ROWBYTES(w), MEM_ANYWHERE_HPAGE);
        if (!w->store) {
            fprintf(stderr, "ppcx: [cgs] no guest memory for window %llu's store\n", (u64)wid);
            w->wid = 0;
        } else {
            retina_window_setup(w);
            shape_save(c, w, shape, b);
        }
    } else
        fprintf(stderr, "ppcx: [cgs] window table full\n");
    if (widp) st32(widp, wid);
    return 0;
}

/* OAH_WINDOW_SPACE_LEVEL=N (the screen saver agent sets 300 for a PowerPC saver's host): this process's windows
   go into a space of their own at absolute level N - macOS shows the screen saver in a space above every app's
   windows, whatever their level */
static void space_join(u32 wid) {
    static int lvl = -1;
    static uint64_t sp;
    static void *h;
    static uint64_t (*s_create)(int, int, int);
    static void (*s_level)(int, uint64_t, int), (*s_show)(int, CFArrayRef), (*s_add)(int, uint64_t, CFArrayRef, int);
    if (lvl < 0) {
        const char *e = getenv("OAH_WINDOW_SPACE_LEVEL");
        lvl = e ? atoi(e) : 0;
    }
    if (lvl <= 0 || !wid) return;
    if (!h) {
        if (!(h = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY))) {
            lvl = 0;
            return;
        }
        *(void **)&s_create = dlsym(h, "SLSSpaceCreate");
        *(void **)&s_level = dlsym(h, "SLSSpaceSetAbsoluteLevel");
        *(void **)&s_show = dlsym(h, "SLSShowSpaces");
        *(void **)&s_add = dlsym(h, "SLSSpaceAddWindowsAndRemoveFromSpaces");
    }
    if (!s_create || !s_level || !s_show || !s_add) return;
    if (!sp) {
        CFNumberRef n;
        CFArrayRef a;
        if (!(sp = s_create((int)cgs_cid(), 1, 0))) return;
        s_level((int)cgs_cid(), sp, lvl);
        n = CFNumberCreate(0, kCFNumberSInt64Type, &sp);
        a = CFArrayCreate(0, (const void **)&n, 1, &kCFTypeArrayCallBacks);
        s_show((int)cgs_cid(), a);
        CFRelease(a);
        CFRelease(n);
    }
    {
        int wi = (int)wid;
        CFNumberRef n = CFNumberCreate(0, kCFNumberSInt32Type, &wi);
        CFArrayRef a = CFArrayCreate(0, (const void **)&n, 1, &kCFTypeArrayCallBacks);
        s_add((int)cgs_cid(), sp, a, 7);
        CFRelease(a);
        CFRelease(n);
    }
    CGSLOG("[cgs] window %u into a space at level %d\n", wid, lvl);
}

H(CGSNewWindow) { /* (cid, type, float x, float y, shape, wid *) */
    double x, y;
    memcpy(&x, &c->fpr[1], 8);
    memcpy(&y, &c->fpr[2], 8);
    R(3) = new_window(c, (int)R(4), (float)x, (float)y, ga_of(R(7)), ga_of(R(8)));
    if (!R(3) && R(8)) space_join(ld32(R(8)));
}

/* (cid, type, float x, float y, shape, opaqueShape, ?, tags *, tagSize, wid *) */
H(CGSNewWindowWithOpaqueShape) {
    double x, y;
    ga_t widp, oshape = ga_of(R(8));
    CGRect ob;
    win_t *w;
    memcpy(&x, &c->fpr[1], 8);
    memcpy(&y, &c->fpr[2], 8);
    widp = ga_of(arg_w(c, 9)); /* the tenth argument word, on the stack */
    R(3) = new_window(c, (int)R(4), (float)x, (float)y, ga_of(R(7)), widp);
    if (!R(3) && widp) space_join(ld32(widp));
    /* An empty opaque shape: a window that is not opaque (CoreGraphics' own sheet animation windows - the shadow
       under the title bar, 10.6's slit - drawn in translucent gray). Taken as opaque, its pixels went out without
       their alpha: a black bar over the top of every sheet. PPCX_NO_OSHAPEFIX=1: opaque, as before. */
    if (!R(3) && widp && (w = win_find(ld32(widp))) && !getenv("PPCX_NO_OSHAPEFIX") &&
        (!oshape || !gregion_bounds(c, oshape, &ob) || ob.size.width <= 0 || ob.size.height <= 0)) {
        NSKY(int, CGSSetWindowOpacity, (u32, u32, int));
        w->opaque = 0;
        if (p_CGSSetWindowOpacity) p_CGSSetWindowOpacity(cgs_cid(), w->wid, 0);
        CGSLOG("[cgs] window %llu made with an empty opaque shape: not opaque\n", (u64)w->wid);
    }
    /* An opaque shape that is not the whole window: 10.6's titled windows, whose opaque shape is the frame less
       its rounded top corners. The window server showed the window's own alpha outside it; taken as opaque, the
       corners outside the frame's curve were black triangles (Pages). The window is not opaque then, and the shape
       is kept as CGSSetWindowOpaqueShape keeps one (the blit makes it opaque, but for the corners).
       PPCX_NO_OSHAPEFIX=1: opaque, as before. */
    else if (!R(3) && widp && (w = win_find(ld32(widp))) && !getenv("PPCX_NO_OSHAPEFIX")) {
        static u32 isrect;
        ga_t a1[1];
        int rect = 1;
        float lx = (float)ob.origin.x - w->x, ly = (float)ob.origin.y - w->y;
        if (!isrect) isrect = guest_sym("CoreGraphics", "_CGSRegionIsRectangular");
        if (isrect) {
            a1[0] = oshape;
            rect = (guest_call(c, isrect, 1, a1) & 0xff) != 0;
        }
        /* (window-local already) */
        if (lx < -0.5f || ly < -0.5f) {
            lx = (float)ob.origin.x;
            ly = (float)ob.origin.y;
        }
        if (!rect || lx > 0.5f || ly > 0.5f || ob.size.width < w->w - 0.5f || ob.size.height < w->h - 0.5f) {
            NSKY(int, CGSSetWindowOpacity, (u32, u32, int));
            w->opaque = 0;
            w->oshape = CGRectMake(lx, ly, ob.size.width, ob.size.height);
            w->has_oshape = 1;
            if (p_CGSSetWindowOpacity) p_CGSSetWindowOpacity(cgs_cid(), w->wid, 0);
        }
        CGSLOG("[cgs] window %llu made with an opaque shape %g,%g %gx%g (%s; window %g,%g %gx%g): %s\n", (u64)w->wid,
            ob.origin.x, ob.origin.y, ob.size.width, ob.size.height, rect ? "a rectangle" : "not a rectangle", w->x,
            w->y, w->w, w->h, w->opaque ? "opaque" : "not opaque");
    }
}

/* CGSReleaseWindow: the native window, its memory and its record; the display too, if the window had it captured. */
u32 cgs_release_window(ga_t wid) {
    NSKY(int, CGSReleaseWindow, (u32, u32));
    win_t *w;
    pthread_mutex_lock(&g_blit_mu);
    if ((w = win_find(wid))) {
        if (g_fs_wid == w->wid || (w->fs && g_fs_captured)) {
            int i, left = 0;
            for (i = 0; i < MAXWIN; i++)
                if (g_windows[i].wid && g_windows[i].fs && &g_windows[i] != w) left = 1;
            if (g_fs_wid == w->wid) g_fs_wid = 0;
            if (g_fs_captured && !left) {
                g_fs_captured = 0;
                CGDisplayRelease(CGMainDisplayID());
                CGSLOG("[cgs] display released with the full-screen window\n");
            }
        }
        for (int _bi = 0; _bi < 2; _bi++)
            if (w->iosurf[_bi]) {
                CFRelease(w->iosurf[_bi]);
                w->iosurf[_bi] = 0;
            }
        w->iosw = w->iosh = 0;
        if (w->nswin) {
            void appkit_win_release(void *);
            appkit_win_release(w->nswin);
            w->nswin = 0;
            w->nslayer = 0;
        }
        if (w->nctx) CGContextRelease(w->nctx);
        if (w->store) {
            ga_t st;
            size_t sl;
            store_open(w);
            store_lock(w);
            st = w->store;
            sl = store_len(w);
            w->store = 0;
            w->wtrack = 0;
            store_unlock(w);
            if (st) mem_free(st, ga_of(sl));
        }
        lowres_free(w);
        free(w->shadow);
        free(w->shape_rects);
        memset(w, 0, sizeof *w);
    }
    pthread_mutex_unlock(&g_blit_mu);
    {
        void dnd_win_released(ga_t);
        dnd_win_released(wid);
    }
    return p_CGSReleaseWindow ? (u32)p_CGSReleaseWindow(cgs_cid(), wid) : 0;
}

/* ---- the guest's menus under the native bar's titles (macOS 26+). The guest lays its titles out with 10.6's
   font and spacing (Excel's File at x 110), today's bar with its own (File at 173, after a bold "Microsoft Excel"):
   a title clicked natively opened its menu under the guest's title, further left, and once open the guest tracked
   the pointer against its own layout - moving along the native bar opened whichever guest title was under it
   (Word: "menus not lining up with what you clicked"). While a menu opened from the native bar is up, pointer
   events are mapped from the native layout to the guest's (in the bar: native title i -> guest title i; below it:
   shifted by the open title's offset), and the guest's menu windows (level 101) are shown shifted by that offset,
   under the native title and the taller native bar. PPCX_NO_MBMAP=1: as before. ---- */
#define MBLOG(...)                                                                         \
    do {                                                                                   \
        if (getenv("PPCX_EVTRACE") || getenv("PPCX_MB_LOG")) fprintf(stderr, __VA_ARGS__); \
    } while (0)
extern ga_t g_nm_ref[64];
extern int g_nm_nref;
int nm_on(void);
ga_t nm_appmenu(cpu_t *);
void nm_service(cpu_t *);
extern volatile int g_nm_safe;
int nm_hold(void);
static int g_si_dirty; /* status items to show again (status items, below) */
/* kind 0: a bar title, 1: a status item */
static int g_mbm_on, g_mbm_cur, g_mbm_had, g_mbm_kind, g_mbm_dxset;
static double g_mbm_seen;
static int order_window(ga_t, int, u32);
static void ev_window_moved(win_t *);
/* (1: the native item's frame, the guest's window) */
static CGRect g_mbm_frame;
static ga_t g_mbm_siw;
void appkit_menubar_highlight(int);
void appkit_sitem_highlight(unsigned, int);
static float g_mbm_dx, g_mbm_dy;
#define MBM_LEVEL 101 /* kCGPopUpMenuWindowLevel: 10.6's menus */

static double mbm_now(void) {
    return CFAbsoluteTimeGetCurrent();
}

static int mbm_spans(int i, double *h0, double *h1) {
    extern int appkit_menubar_span(int, double *, double *);
    return appkit_menubar_span(i, h0, h1);
}

static float mbm_guest_h(void) {
    win_t *bw = win_find(g_menubar_wid);
    return bw && bw->h > 0 ? bw->h : 22;
}

static float mbm_host_h(void) {
    static int h;
    if (!h) {
        extern int appkit_menubar_height(void);
        h = appkit_menubar_height();
        if (h <= 0) h = 22;
    }
    return (float)h;
}

static CGRect g_mbm_disp;
static float g_mbm_bh;

static int mbm_dx_of(int i, float *dx) { /* native text left - guest text left of title i */
    double h0, h1;
    if (i < 0 || i >= g_mbg_n || g_mbg_l[i] <= 0 || !mbm_spans(i, &h0, &h1)) return 0;
    *dx = (float)(g_mbm_disp.origin.x + h0) - g_mbg_l[i];
    return 1;
}

static void mbm_start(int i) {
    extern void appkit_menubar_display(CGRect *, float *);
    float dx, dy;
    appkit_menubar_display(&g_mbm_disp, &g_mbm_bh);
    if (g_mbm_bh < 18.f) g_mbm_bh = mbm_host_h();
    if (getenv("PPCX_NO_MBMAP") || !mbm_dx_of(i, &dx)) {
        g_mbm_on = 0;
        return;
    }
    g_mbm_on = 1;
    g_mbm_had = 0;
    g_mbm_kind = 0;
    g_mbm_dxset = 1;
    g_mbm_cur = i;
    g_mbm_dx = dx;
    g_mbm_seen = mbm_now();
    if (!getenv("PPCX_MB_NOHL")) appkit_menubar_highlight(i);
    dy = g_mbm_bh - mbm_guest_h();
    if (dy < 0) dy = 0;
    g_mbm_dy = (float)g_mbm_disp.origin.y + dy;
    MBLOG("[ev] menu map: title %d (disp %.0f,%.0f bh %.0f), menus shifted %.0f,%.0f\n", i, g_mbm_disp.origin.x,
        g_mbm_disp.origin.y, g_mbm_bh, g_mbm_dx, g_mbm_dy);
}

/* a session lasts while one of the guest's menus is on screen (and briefly after the click, before it opens, and
   between two menus as the pointer moves along the bar) */
static int mbm_active(void) {
    int i;
    if (!g_mbm_on) return 0;
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid && g_windows[i].ordered && g_windows[i].level == MBM_LEVEL) {
            g_mbm_seen = mbm_now();
            g_mbm_had = 1;
            return 1;
        }
    /* (0.6 s for the first menu to open after the click; 0.15 s between two menus: a click just after a menu closed
       is the guest's, unshifted) */
    if (mbm_now() - g_mbm_seen < (g_mbm_had ? 0.15 : 0.6)) return 1;
    if (g_mbm_kind == 0)
        appkit_menubar_highlight(-1);
    else {
        appkit_sitem_highlight(g_mbm_siw, 0);
        g_si_dirty = 1;
    }
    g_mbm_on = 0;
    MBLOG("[ev] menu map: ended\n");
    return 0;
}

/* the end is noticed by itself: a program that does nothing after its menu closed kept the highlight */
static int g_mbm_watching;

static void mbm_watch(void *p) {
    (void)p;
    g_mbm_watching = mbm_active();
    if (g_mbm_watching)
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC), dispatch_get_main_queue(), 0, mbm_watch);
}

/* the offset a window is shown at natively (0,0 but for the guest's menus during a session) */
static int mbm_offset(const win_t *w, float *dx, float *dy) {
    if (!w || w->level != MBM_LEVEL || !mbm_active()) return 0;
    /* a status item's menu: its first window goes under the native item */
    if (!g_mbm_dxset) {
        g_mbm_dx = (float)g_mbm_frame.origin.x - w->x;
        g_mbm_dy = (float)(g_mbm_frame.origin.y + g_mbm_frame.size.height) - w->y;
        g_mbm_dxset = 1;
        MBLOG("[ev] menu map: status item menu shifted %.0f,%.0f\n", g_mbm_dx, g_mbm_dy);
    }
    *dx = g_mbm_dx;
    *dy = g_mbm_dy;
    return 1;
}

/* a pointer location from the native layout to the guest's */
static void mbm_map(CGPoint *p) {
    float hh = mbm_host_h(), gh = mbm_guest_h();
    int i, n = g_mbg_n;
    if (!mbm_active()) return;
    /* a status item's: on the native item -> on the guest's window; else shifted */
    if (g_mbm_kind == 1) {
        CGRect f = g_mbm_frame;
        win_t *sw = win_find(g_mbm_siw);
        if (sw && p->x >= f.origin.x && p->x < f.origin.x + f.size.width && p->y < f.origin.y + f.size.height) {
            /* (the guest's drawing is centred in the native item, which is wider and taller) */
            p->x = sw->x + sw->w / 2 + (p->x - (f.origin.x + f.size.width / 2));
            if (p->x < sw->x) p->x = sw->x;
            if (p->x > sw->x + sw->w - 1) p->x = sw->x + sw->w - 1;
            p->y = sw->y + (p->y - f.origin.y) * sw->h / (f.size.height > 0 ? f.size.height : 1);
        } else if (g_mbm_dxset) {
            p->x -= g_mbm_dx;
            p->y -= g_mbm_dy;
        }
        return;
    }
    {
        float bh = g_mbm_bh >= 18.f ? g_mbm_bh : hh;
        double lx = p->x - g_mbm_disp.origin.x, ly = p->y - g_mbm_disp.origin.y;
        if (ly >= 0 && ly < bh && (g_mbm_disp.size.width <= 0 || (lx >= 0 && lx < g_mbm_disp.size.width))) {
            double h0, h1, pl = -1, pr = -1;
            int hit = -1;
            for (i = 0; i < n; i++) {
                double a0, a1, b0, b1, lo, hi;
                if (!mbm_spans(i, &h0, &h1) || g_mbg_l[i] <= 0) continue;
                lo = h0;
                hi = h1;
                if (i > 0 && mbm_spans(i - 1, &a0, &a1))
                    lo = (a1 + h0) / 2;
                else
                    lo = h0 - 10;
                if (i + 1 < n && mbm_spans(i + 1, &b0, &b1))
                    hi = (h1 + b0) / 2;
                else
                    hi = h1 + 10;
                if (lx >= lo && lx < hi) {
                    hit = i;
                    pl = h0;
                    pr = h1;
                    break;
                }
            }
            if (hit >= 0) {
                float gl = g_mbg_l[hit], gr = g_mbg_r[hit], x = (float)lx;
                if (x < pl) x = (float)pl;
                if (x > pr) x = (float)pr;
                p->x = gl + (pr > pl ? (x - pl) / (pr - pl) : 0.5) * (gr - gl);
                if (hit != g_mbm_cur) {
                    float dx;
                    MBLOG("[ev] menu map: pointer %.0f,%.0f (bar %.0f high) on title %d\n", lx, ly, bh, hit);
                    if (mbm_dx_of(hit, &dx)) {
                        g_mbm_cur = hit;
                        g_mbm_dx = dx;
                        if (!getenv("PPCX_MB_NOHL")) appkit_menubar_highlight(hit);
                    }
                }
            } else
                p->x -= g_mbm_dx;
            p->y = ly * gh / bh;
            if (p->y > gh - 1) p->y = gh - 1;
        } else {
            p->x -= g_mbm_dx;
            p->y -= g_mbm_dy;
        }
    }
}

void cgs_mbm_map(CGPoint *p) {
    mbm_map(p);
}

static void mbm_start_sitem(ga_t wid, CGRect f) {
    if (getenv("PPCX_NO_MBMAP")) return;
    /* (from one item to another) */
    if (g_mbm_on && g_mbm_kind == 1 && g_mbm_siw != wid) appkit_sitem_highlight(g_mbm_siw, 0);
    g_mbm_on = 1;
    g_mbm_had = 0;
    g_mbm_kind = 1;
    g_mbm_dxset = 0;
    g_mbm_frame = f;
    g_mbm_siw = wid;
    g_mbm_seen = mbm_now();
    appkit_sitem_highlight(wid, 1);
    if (!g_mbm_watching) {
        g_mbm_watching = 1;
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC), dispatch_get_main_queue(), 0, mbm_watch);
    }
    MBLOG("[ev] menu map: status item %llu (native %.0f,%.0f %.0fx%.0f)\n", (u64)wid, f.origin.x, f.origin.y,
        f.size.width, f.size.height);
}

/* ---- status items (10.6's NSStatusBar: CGSRegisterWindowWithSystemStatusBar). 10.6's window server laid the
   items out; today nothing places the guest's window (PPC Menu Bar Only's sat at x -67, off screen). Each is shown
   as a native NSStatusItem (appkit.c) with the window's pixels; clicks on it go to the guest's window and the menu
   it opens is placed under the native item (the menu map above). PPCX_NO_SITEMS=1: as before. ---- */
static CGImageRef store_image(win_t *w, int x0, int y0, int ww, int hh, int ink, int *tmpl) {
    /* the window's pixels (points x0,y0 ww x hh) as an image; ink: dark pixels of an opaque drawing (a bar's title)
       made black with their darkness as alpha. *tmpl: dark on clear (a template image) */
    int sc = WIN_SCALE(w), pw = ww * sc, ph = hh * sc, x, y, dark = 1, any = 0;
    const u8 *src;
    u8 *buf;
    CGColorSpaceRef cs;
    CGContextRef cx;
    CGImageRef im;
    int col = 0;
    if (!w->store || ww <= 0 || hh <= 0 || pw > 4096 || ph > 512) return 0;
    if (!(buf = calloc((size_t)pw * (size_t)ph, 4))) return 0;
    src = (u8 *)GPTR(win_bits(w));
    /* dark ink with at most a light emboss (10.6 drew status text black over a white shadow) and no colour:
       a template image of the ink; colour (an icon in colour) stays as drawn */
    if (!ink) {
        double dk = 0, lt = 0;
        for (y = 0; y < ph && !col; y++)
            for (x = 0; x < pw; x++) {
                const u8 *q = src + (size_t)(y0 * sc + y) * WIN_ROWBYTES(w) + 4 * (size_t)(x0 * sc + x);
                float al = q[0] / 255.0f, r, g, bb, mx, mn;
                if (al < 0.05f) continue;
                r = q[1] / 255.0f / al;
                g = q[2] / 255.0f / al;
                bb = q[3] / 255.0f / al;
                mx = r > g ? (r > bb ? r : bb) : (g > bb ? g : bb);
                mn = r < g ? (r < bb ? r : bb) : (g < bb ? g : bb);
                if (mx - mn > 0.25f) {
                    col = 1;
                    break;
                }
                dk += al * (1 - (0.3 * r + 0.59 * g + 0.11 * bb));
                lt += al * (0.3 * r + 0.59 * g + 0.11 * bb);
            }
        if (!col && dk > 0 && dk > 2 * lt) ink = 1;
    }
    for (y = 0; y < ph; y++)
        for (x = 0; x < pw; x++) {
            const u8 *q = src + (size_t)(y0 * sc + y) * WIN_ROWBYTES(w) + 4 * (size_t)(x0 * sc + x);
            u8 *d = buf + 4 * ((size_t)y * pw + x);
            float al = q[0] / 255.0f, L = al > 0.004f ? (0.3f * q[1] + 0.59f * q[2] + 0.11f * q[3]) / 255.0f / al : 0;
            if (ink) {
                float a2 = al * (1.0f - L) * 1.4f;
                if (a2 < 0.08f) a2 = 0;
                if (a2 > 1) a2 = 1;
                d[0] = (u8)(a2 * 255);
                d[1] = d[2] = d[3] = 0;
                if (a2 > 0) any = 1;
                continue;
            }
            d[0] = q[0];
            d[1] = q[1];
            d[2] = q[2];
            d[3] = q[3];
            if (al > 0.05f) {
                any = 1;
                if (L > 0.35f) dark = 0;
            }
        }
    if (tmpl) *tmpl = ink || (dark && any && !col); /* (a blue dot is dark too, but in colour) */
    cs = CGColorSpaceCreateDeviceRGB();
    cx = CGBitmapContextCreate(
        buf, (size_t)pw, (size_t)ph, 8, (size_t)pw * 4, cs, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
    im = cx ? CGBitmapContextCreateImage(cx) : 0;
    if (cx) CGContextRelease(cx);
    CGColorSpaceRelease(cs);
    free(buf);
    return im;
}

/* Brings the native status items in line with the guest's menu extras: made, removed, or given a new picture. Main
   thread. */
static void si_sync(void) {
    extern int appkit_sitem_set(unsigned, double, CGImageRef, int);
    extern void appkit_sitem_remove(unsigned);
    int i;
    if (!pthread_main_np() || getenv("PPCX_NO_SITEMS")) return;
    g_si_dirty = 0;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (!w->wid || !w->sitem) continue;
        /* while its menu is open the guest draws the item highlighted in 10.6's blue: the native item keeps its picture
           and shows today's pressed state instead (PPCX_SITEM_GUESTHL=1: the guest's) */
        if (g_mbm_on && g_mbm_kind == 1 && g_mbm_siw == w->wid && mbm_active() && w->sitem == 1 && w->ordered &&
            !getenv("PPCX_SITEM_GUESTHL"))
            continue;
        if (w->sitem == 2 || !w->ordered || w->w < 1 || w->h < 1) {
            appkit_sitem_remove(w->wid);
            w->sitem_hash = 0;
            if (w->sitem == 2) w->sitem = 0;
            continue;
        }
        {
            int tm = 0;
            unsigned hsh = 2166136261u;
            CGImageRef im;
            const u8 *src = w->store ? (u8 *)GPTR(win_bits(w)) : 0;
            int y, x, sc = WIN_SCALE(w);
            /* (all of it: a green dot that turns blue) */
            if (src)
                for (y = 0; y < (int)w->h * sc; y++)
                    for (x = 0; x < (int)w->w * sc * 4; x += 4) {
                        unsigned px;
                        memcpy(&px, src + (size_t)y * WIN_ROWBYTES(w) + x, 4);
                        hsh = (hsh ^ px) * 16777619u;
                        hsh ^= hsh >> 15;
                    }
            hsh ^= (unsigned)w->w * 2654435761u;
            if (hsh == w->sitem_hash) continue;
            im = store_image(w, 0, 0, (int)(w->w + 0.5f), (int)(w->h + 0.5f), 0, &tm);
            if (!appkit_sitem_set(w->wid, w->w, im, tm)) w->sitem_hash = hsh;
            if (im) CGImageRelease(im);
            CGSLOG("[cgs] status item window %llu: %gx%g, %s\n", (u64)w->wid, w->w, w->h, tm ? "template" : "colour");
        }
    }
}

/* The guest learns where its item is, as from 10.6's window server: a program that shows a window of its own under its
   item (or asks for the item's frame) had x -67. The guest's window itself is never shown. Main thread */
void cgs_sitem_place(void) {
    extern int appkit_sitem_frame(unsigned, CGRect *);
    int i;
    if (getenv("PPCX_NO_SITEMPLACE")) return;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        CGRect f;
        float x, y;
        if (!w->wid || w->sitem != 1 || !w->ordered || (g_mbm_on && g_mbm_kind == 1 && g_mbm_siw == w->wid) ||
            !appkit_sitem_frame(w->wid, &f))
            continue;
        if (f.size.height < 20 || f.size.height > 60 || f.origin.x <= 0) continue; /* (not laid out yet) */
        x = roundf((float)(f.origin.x + (f.size.width - w->w) / 2));
        y = (float)(f.origin.y + f.size.height) - w->h;
        if (x == w->x && y == w->y) continue;
        w->x = x;
        w->y = y;
        ev_window_moved(w);
        MBLOG("[sitem] window %llu: the guest's is at %.0f,%.0f\n", (u64)w->wid, x, y);
    }
}

H(CGSRegisterWindowWithSystemStatusBar) {
    win_t *w = win_find(ga_of(R(4)));
    if (w) {
        if (w->ordered) {
            order_window(w->wid, 0, 0);
            w->ordered = 1;
        }
        w->sitem = 1;
        w->sitem_hash = 0;
        g_si_dirty = 1;
    }
    R(3) = 0;
    CGSLOG("[cgs] status item window %llu registered\n", (u64)R(4));
}

H(CGSUnregisterWindowWithSystemStatusBar) {
    win_t *w = win_find(ga_of(R(4)));
    if (w && w->sitem) {
        w->sitem = 2;
        g_si_dirty = 1;
    }
    R(3) = 0;
}

H(CGSAdjustSystemStatusBarWindows) {
    g_si_dirty = 1;
    R(3) = 0;
}

/* a menu window ordered in or moved during a session: placed natively at its shifted origin */
static void mbm_place(win_t *w) {
    NSKY(int, CGSMoveWindow, (u32, u32, const CGPoint *));
    float dx, dy;
    if (!mbm_offset(w, &dx, &dy)) return;
    if (w->nswin) {
        void appkit_win_setframe(void *, float, float, float, float);
        appkit_win_setframe(w->nswin, w->x + dx, w->y + dy, w->w, w->h);
        return;
    }
    if (!p_CGSMoveWindow) return;
    {
        CGPoint q = CGPointMake(w->x + dx, w->y + dy);
        p_CGSMoveWindow(cgs_cid(), w->wid, &q);
    }
}

/* A window of an ordering group (a sheet) as a child of its parent's NSWindow. AppKit raises a clicked window itself
   and knew nothing of the group: a click on a window with a sheet put it in front of its sheet, and the app waited for
   the unseen sheet. */
static void group_link(win_t *k) {
    void appkit_win_child(void *, void *, int);
    win_t *p = k && k->parent ? win_find(k->parent) : 0;
    if (k && k->parent)
        CGSLOG("[cgs] group link %llu to %llu: %p %p ordered %d %d\n", (u64)k->wid, (u64)k->parent, p ? p->nswin : 0,
            k->nswin, p ? p->ordered : -1, k->ordered);
    if (p && p != k && p->nswin && k->nswin && p->ordered && k->ordered)
        appkit_win_child(p->nswin, k->nswin, k->grp_below ? -1 : 1);
}

static void group_unlink(win_t *k) {
    void appkit_win_child(void *, void *, int);
    if (k && k->nswin) appkit_win_child(0, k->nswin, 0);
}

static int win_on_active_space(u32 wid), spaces_sliding(void);
extern int appkit_is_active(void);

static int is_blue_mb(const win_t *w) {
    return w && g_blue && w->level >= 20 && w->level <= 25 && w->w >= 300.f && w->y < 5.f;
}

static int g_blue_mb_last = -1;

void cgs_blue_reframe_all(void) {
    void appkit_win_setframe(void *, float, float, float, float);
    int i;
    if (!g_blue) return;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wid && w->nswin && w->ordered && w->w >= 1.f && w->h >= 1.f)
            appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
    }
}

void cgs_blue_mb_set(int act) {
    void appkit_notch_bar(int);
    void appkit_win_order(void *, int, u32);
    int i;
    if (!g_blue) return;
    act = act ? 1 : 0;
    if (act == g_blue_mb_last) return;
    g_blue_mb_last = act;
    appkit_notch_bar(act);
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wid && w->nswin && w->ordered && is_blue_mb(w)) appkit_win_order(w->nswin, act ? 1 : 0, 0);
    }
}

static void blue_mb_sync(int force) {
    static double last_sw, last_sh;
    if (!g_blue) return;
    {
        CGRect sb = CGDisplayBounds(CGMainDisplayID());
        if (sb.size.width != last_sw || sb.size.height != last_sh) {
            void appkit_notch_refresh(void);
            last_sw = sb.size.width;
            last_sh = sb.size.height;
            appkit_notch_refresh();
        }
    }
    if (force) g_blue_mb_last = -1;
    cgs_blue_mb_set(appkit_is_active());
}

/* CGSOrderWindow: window wid in front of (mode 1) or behind (-1) window rel, or off the screen (0). */
static int order_window(ga_t wid, int mode, u32 rel) {
    NSKY(int, CGSOrderWindow, (u32, u32, int, u32));
    win_t *w = win_find(wid);
    int r;
    /* off screen natively */
    if (wid && wid == g_menubar_wid && mb_native()) {
        if (w) w->ordered = mode != 0;
        g_mb_dirty = 1;
        return 0;
    }
    /* the app is hidden: in when it is shown */
    if (w && mode && g_app_hidden) {
        w->ordered = 1;
        w->app_hidden = 1;
        return 0;
    }
    /* held out while in the background (deact_hide) */
    if (w && mode && w->deact_hidden) {
        w->ordered = 1;
        return 0;
    }
    /* (a status item: the native one shows it) */
    if (w && mode && w->sitem == 1) {
        w->ordered = 1;
        g_si_dirty = 1;
        return 0;
    }
    if (w && mode && !w->flushes) blit(w);
    if (w && mode) mbm_place(w); /* (a menu opened from the native bar: under its title) */
    if (w && w->nswin) {
        void appkit_win_order(void *, int, u32);
        if (g_blue && mode && (w->w < 1.f || w->h < 1.f)) appkit_win_order(w->nswin, 0, 0);
        /* already ordered on another Space: avoid Space swoosh ping-pong */
        else if (g_blue && mode && w->ordered && w->level == 0 && (!win_on_active_space(w->wid) || spaces_sliding()))
            ;
        /* (below one that isn't here: stays where it is) */
        else if (g_blue && mode < 0 && rel && w->ordered && !win_on_active_space(rel))
            ;
        else if (mode && is_blue_mb(w) && !appkit_is_active())
            appkit_win_order(w->nswin, 0, 0);
        else
            appkit_win_order(w->nswin, mode, (g_blue && rel && !win_on_active_space(rel)) ? 0 : rel);
        r = 0;
    } else
        r = p_CGSOrderWindow ? p_CGSOrderWindow(cgs_cid(), wid, mode, rel) : 1000;
    /* coming on screen: send its pixels again (what was drawn before is not shown) */
    if (w && mode && !w->ordered && w->flushes) {
        pthread_mutex_lock(&g_blit_mu);
        free(w->shadow);
        w->shadow = 0;
        w->shw = w->shh = 0;
        w->ordered = 1;
        blit_locked(w);
        pthread_mutex_unlock(&g_blit_mu);
    }
    if (w) {
        w->ordered = mode != 0;
        w->grp_out = 0;
        if (mode) w->minimized = 0;
    }
    if (mode) group_link(w);
    if (w && w->sitem) g_si_dirty = 1;
    CGSLOG("[cgs] OrderWindow %llu mode %d rel %u -> %d\n", (u64)wid, mode, rel, r);
    if (w) { /* its ordering group (sheets) goes with it, just above it */
        ga_t kids[16];
        int i, n = 0;
        for (i = 0; i < MAXWIN && n < 16; i++)
            if (g_windows[i].wid && g_windows[i].parent == wid && g_windows[i].wid != wid) kids[n++] = g_windows[i].wid;
        /* (in: only those that went out with it - one the app had put out stays out: xACT's "Encoding..."
           panel came back with its window after Cmd-H and show. PPCX_GROUP_ALLIN=1: all of them, as before) */
        for (i = 0; i < n; i++) {
            win_t *k = win_find(kids[i]);
            if (!k) continue;
            if (!mode && k->ordered) {
                order_window(kids[i], 0, 0);
                k->grp_out = 1;
            } else if (mode && !k->ordered && (k->grp_out || getenv("PPCX_GROUP_ALLIN"))) {
                k->grp_out = 0;
                order_window(kids[i], 1, wid);
            }
        }
    }
    return r;
}

/* hide-on-deactivate (CGSSetHideOnDeact; called from the event pump on a change of the native app's activity): out:
   the app's ordered floating palettes go out natively; in: those come back. On suspend the guest lowers them to
   the normal level and, outside a modal loop, hides them itself; in a modal session (AppleWorks' Open dialog) it
   cannot, and they stayed in front of the next app's windows. */
static int g_hide_on_deact;

/* Takes the app's floating palettes off the screen when it goes to the background (out), as 10.6's window server
   did for windows with that tag, and brings them back. */
static void deact_hide(int out) {
    NSKY(int, CGSOrderWindow, (u32, u32, int, u32));
    ga_t back[MAXWIN];
    int i, nb = 0;
    if (!p_CGSOrderWindow) return;
    pthread_mutex_lock(&g_blit_mu);
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (!w->wid || w->wid == g_menubar_wid || w->sitem) continue;
        /* (floating palettes only: active level above normal and below a modal panel's - the Open dialog is tagged
           0x2 too and stays) */
        if (out && g_hide_on_deact && (w->tags[0] & 2) && w->act_set && w->act_level > 0 && w->act_level < 8 &&
            w->ordered && !w->app_hidden && !w->deact_hidden) {
            if (w->nswin) {
                void appkit_win_order(void *, int, u32);
                appkit_win_order(w->nswin, 0, 0);
            } else
                p_CGSOrderWindow(cgs_cid(), w->wid, 0, 0);
            w->deact_hidden = 1;
            CGSLOG("[cgs] window %llu out while the app is in the background\n", (u64)w->wid);
        } else if (!out && w->deact_hidden) {
            w->deact_hidden = 0;
            if (w->ordered) back[nb++] = w->wid;
        }
    }
    pthread_mutex_unlock(&g_blit_mu);
    for (i = 0; i < nb; i++) {
        win_t *w = win_find(back[i]);
        if (w) w->ordered = 0;
        order_window(back[i], 1, 0);
        CGSLOG("[cgs] window %llu back with the app\n", (u64)back[i]);
    }
}

/* Hiding the app: 10.6's window server hid an app's windows itself; today's leaves it
   to the app's AppKit, so Cmd-H and the Dock's Hide changed nothing. While hidden the guest's windows are
   ordered out natively (the guest still sees them in) and come back on show or the next activation. */
void cgs_app_hide(int hide) {
    NSKY(int, CGSOrderWindow, (u32, u32, int, u32));
    int i;
    ga_t back[MAXWIN];
    int nb = 0;
    static int released; /* the captured display let go while hidden */
    if (getenv("PPCX_NO_APPHIDE") || hide == g_app_hidden || !p_CGSOrderWindow) return;
    g_app_hidden = hide;
    /* a game hidden in full screen (Cmd-H in Build-a-lot): its windows are ordered out, but the display it (or we)
       captured stayed black over everything; let go of it while hidden and capture it again when shown.
       PPCX_NO_HIDERELEASE=1: not. */
    if (hide && main_captured() && !getenv("PPCX_NO_HIDERELEASE")) {
        released = !CGReleaseAllDisplays();
        CGSLOG("[cgs] hidden: captured display released (%d)\n", released);
    }
    pthread_mutex_lock(&g_blit_mu);
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (!w->wid || w->wid == g_menubar_wid) continue;
        if (hide && w->ordered && !w->app_hidden) {
            if (w->nswin) {
                void appkit_win_order(void *, int, u32);
                appkit_win_order(w->nswin, 0, 0);
            } else
                p_CGSOrderWindow(cgs_cid(), w->wid, 0, 0);
            w->app_hidden = 1;
        }
        /* one the guest has out goes out natively too: today's window server shows an ordering group's parent with
           its child, so Build-a-lot 4's out window-mode window (its full-screen one's group parent) stayed on screen,
           blank, after Cmd-H gave up the captured display. PPCX_NO_HIDEALL=1: not. */
        else if (hide && !w->ordered && !getenv("PPCX_NO_HIDEALL")) {
            if (w->nswin) {
                void appkit_win_order(void *, int, u32);
                appkit_win_order(w->nswin, 0, 0);
            } else
                p_CGSOrderWindow(cgs_cid(), w->wid, 0, 0);
        } else if (!hide && w->app_hidden) {
            w->app_hidden = 0;
            if (w->ordered) back[nb++] = w->wid;
        }
    }
    pthread_mutex_unlock(&g_blit_mu);
    if (!hide && released) {
        NSKY(int, CGSSetWindowLevel, (u32, u32, int));
        released = 0;
        if (!CGDisplayCapture(CGMainDisplayID()) && p_CGSSetWindowLevel)
            for (i = 0; i < nb; i++) {
                win_t *w = win_find(back[i]);
                int sl = (int)CGShieldingWindowLevel() + 1;
                if (w && w->fs) {
                    if (w->nswin) {
                        void appkit_win_setlevel(void *, int);
                        appkit_win_setlevel(w->nswin, sl);
                    }
                    p_CGSSetWindowLevel(cgs_cid(), w->wid, sl);
                }
            }
        CGSLOG("[cgs] shown: display captured again\n");
    }
    /* (back in, pixels sent again) */
    for (i = 0; i < nb; i++) {
        win_t *w = win_find(back[i]);
        if (w) w->ordered = 0;
        order_window(back[i], 1, 0);
    }
    { /* Launch Services' flag, so the Dock shows the app as hidden (or not) */
        CFTypeRef (*getasn)(void);
        int (*setitem)(int, CFTypeRef, CFStringRef, CFTypeRef, void *);
        CFStringRef *hk;
        *(void **)&getasn = dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
        *(void **)&setitem = dlsym(RTLD_DEFAULT, "_LSSetApplicationInformationItem");
        hk = (CFStringRef *)dlsym(RTLD_DEFAULT, "_kLSApplicationIsHiddenKey");
        if (getasn && setitem && hk && *hk) {
            CFTypeRef asn = getasn();
            if (asn) setitem(-2, asn, *hk, hide ? kCFBooleanTrue : kCFBooleanFalse, 0);
        }
    }
    if (hide) { /* a hidden app gives up the front */
        /* (only when it has it: Office 2004's Database Daemon, a background application, hides itself as it
           starts, and the front went from PowerPoint, which had started it, to the Finder - its Project
           Gallery stayed behind. PPCX_HIDE_ANYFRONT=1: as before.) */
        int (*bnf)(void), (*gfp)(void *), (*same)(const void *, const void *, unsigned char *);

        struct {
            u32 hi, lo;
        } fr = {0, 0}, me = {0, 2};

        unsigned char s = 1;
        *(void **)&bnf = dlsym(RTLD_DEFAULT, "SLPSBringNextToFront");
        *(void **)&gfp = dlsym(RTLD_DEFAULT, "GetFrontProcess");
        *(void **)&same = dlsym(RTLD_DEFAULT, "SameProcess");
        if (!getenv("PPCX_HIDE_ANYFRONT") && gfp && same && !gfp(&fr) && same(&fr, &me, &s)) s = 1;
        if (!s) CGSLOG("[cgs] hidden while not in front: the front stays\n");
        if (bnf && s) bnf();
    }
    CGSLOG("[cgs] app %s\n", hide ? "hidden" : "shown again");
}

H(CGSOrderWindow) { /* (cid, wid, mode, relativeTo) */
    /* keep the menu bar */
    if (ga_of(R(4)) == g_menubar_wid && (int)R(5) == 0) {
        R(3) = 0;
        return;
    }
    R(3) = (u32)order_window(ga_of(R(4)), (int)R(5), R(6));
}

/* (cid, mode, relativeTo, wid) */
H(CGSOrderPanelIfActive) {
    R(3) = (u32)order_window(ga_of(R(6)), (int)R(4), R(5));
}

H(CGSSetFrontWindow) {
    win_t *w = win_find(ga_of(R(4)));
    if (w && !w->ordered) order_window(ga_of(R(4)), 1, 0);
    R(3) = 0;
}

/* CGSOrderFrontConditionally (cid, wid, ?): Carbon's SelectWindow - the window to the front when the app is active.
   Once ordered in it was left where it was: TextWrangler orders a document it opens behind the front one, then
   selects it - it stayed behind its untitled window, which it drew inactive (its keys went to the hidden one).
   PPCX_NO_FRONTCOND=1: as before (only a window not yet in). */
H(CGSOrderFrontConditionally) {
    extern int appkit_is_active(void);
    win_t *w = win_find(ga_of(R(4)));
    if (w && (!w->ordered || (!getenv("PPCX_NO_FRONTCOND") && !g_app_hidden && appkit_is_active())))
        order_window(ga_of(R(4)), 1, 0);
    R(3) = 0;
}

H(CGSOrderWindowList) { /* (cid, wid[], mode[], rel[], count) */
    u32 i, n = R(7);
    for (i = 0; i < n && i < 256; i++) {
        u32 wid = ld32(R(4) + 4 * i), rel = R(6) ? ld32(R(6) + 4 * i) : 0;
        int mode = (int)ld32(R(5) + 4 * i);
        if (wid == g_menubar_wid && mode == 0) continue;
        order_window(wid, mode, rel);
    }
    R(3) = 0;
}

/* PPCX_WINDUMP=dir: at SIGUSR2, each ordered window's backing store as a PPM there (debugging) */
void cgs_win_dump(FILE *o) {
    const char *d = getenv("PPCX_WINDUMP");
    int i;
    if (!d) return;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        char fn[512];
        FILE *f;
        int iw, ih, y, x;
        if (!w->wid || !w->ordered || !w->store) continue;
        iw = (int)(w->w + 0.5f);
        ih = (int)(w->h + 0.5f);
        if (iw <= 0 || ih <= 0 || iw > g_rb / 4 || ih > g_rows) continue;
        /* (pixels) */
        iw *= WIN_SCALE(w);
        ih *= WIN_SCALE(w);
        snprintf(fn, sizeof fn, "%s/win_%llu_%d.ppm", d, (u64)w->wid, getpid());
        if (!(f = fopen(fn, "wb"))) continue;
        fprintf(f, "P6 %d %d 255\n", iw, ih);
        for (y = 0; y < ih; y++)
            for (x = 0; x < iw; x++) {
                const u8 *p = (const u8 *)GPTR(win_bits(w)) + (size_t)y * WIN_ROWBYTES(w) + (size_t)x * 4;
                fwrite(p + 1, 1, 3, f);
            }
        fclose(f);
        fprintf(
            o, "[win] %llu (%dx%d at %g,%g level %d) dumped to %s\n", (u64)w->wid, iw, ih, w->x, w->y, w->level, fn);
    }
}

/* a display is sliding from one Space to another: which windows are seen is about to change */
static int spaces_sliding(void) {
    NSKY(CFArrayRef, CGSCopyManagedDisplaySpaces, (u32));
    NSKY(Boolean, CGSManagedDisplayIsAnimating, (u32, CFStringRef));
    CFArrayRef a =
        p_CGSCopyManagedDisplaySpaces && p_CGSManagedDisplayIsAnimating ? p_CGSCopyManagedDisplaySpaces(cgs_cid()) : 0;
    CFIndex i;
    int on = 0;
    for (i = 0; a && !on && i < CFArrayGetCount(a); i++) {
        CFStringRef d = CFDictionaryGetValue(CFArrayGetValueAtIndex(a, i), CFSTR("Display Identifier"));
        if (d) on = p_CGSManagedDisplayIsAnimating(cgs_cid(), d);
    }
    if (a) CFRelease(a);
    return on;
}

/* Is the window on the Space its display shows now? 1 also when the window server can't say. */
static int win_on_active_space(u32 wid) {
    NSKY(uint64_t, CGSGetActiveSpace, (u32));
    NSKY(CFArrayRef, CGSCopySpacesForWindows, (u32, int, CFArrayRef));
    uint64_t act;
    CFNumberRef wn;
    CFArrayRef in, sp;
    CFIndex i, n;
    int ok = 0;
    NSKY(CFStringRef, CGSCopyManagedDisplayForWindow, (u32, u32));
    NSKY(uint64_t, CGSManagedDisplayGetCurrentSpace, (u32, CFStringRef));
    CFStringRef d;
    if (!p_CGSGetActiveSpace || !p_CGSCopySpacesForWindows) return 1;
    /* each display has a Space of its own: the one on the window's display, not the one with the active menu bar */
    d = p_CGSCopyManagedDisplayForWindow && p_CGSManagedDisplayGetCurrentSpace
            ? p_CGSCopyManagedDisplayForWindow(cgs_cid(), wid)
            : 0;
    act = d ? p_CGSManagedDisplayGetCurrentSpace(cgs_cid(), d) : p_CGSGetActiveSpace(cgs_cid());
    if (d) CFRelease(d);
    wn = CFNumberCreate(0, kCFNumberSInt32Type, &wid);
    in = CFArrayCreate(0, (const void **)&wn, 1, &kCFTypeArrayCallBacks);
    sp = p_CGSCopySpacesForWindows(cgs_cid(), 7, in);
    CFRelease(in);
    CFRelease(wn);
    if (!sp) return 1;
    n = CFArrayGetCount(sp);
    if (n == 0) {
        CFRelease(sp);
        return 1;
    }
    for (i = 0; i < n; i++) {
        int64_t v = 0;
        CFNumberGetValue(CFArrayGetValueAtIndex(sp, i), kCFNumberSInt64Type, &v);
        if ((uint64_t)v == act) {
            ok = 1;
            break;
        }
    }
    CFRelease(sp);
    return ok;
}

/* Each display has a menu bar, and one of them is the active one. AppKit moves that when a native app's window is used
   on another display; ours are not AppKit's to follow, and that display kept Finder's bar. PPCX_NO_CLICKFRONT=1: not.
 */
static void front_display(u32 wid) {
    typedef struct {
        u32 hi, lo;
    } psn_t;

    NSKY(CFStringRef, CGSCopyManagedDisplayForWindow, (u32, u32));
    NSKY(CFStringRef, SLSCopyActiveMenuBarDisplayIdentifier, (u32));
    NSKY(int, SLSSetActiveMenuBarDisplayIdentifier, (u32, CFStringRef, psn_t));
    static int (*gcp)(psn_t *), (*sf)(const psn_t *, u32, u32);
    psn_t me = {0, 0};
    u32 n = 0;
    CFStringRef d, a;
    if (getenv("PPCX_NO_CLICKFRONT") || CGGetActiveDisplayList(0, 0, &n) || n < 2 ||
        !p_CGSCopyManagedDisplayForWindow || !p_SLSCopyActiveMenuBarDisplayIdentifier ||
        !p_SLSSetActiveMenuBarDisplayIdentifier)
        return;
    if (!sf) {
        *(void **)&gcp = dlsym(RTLD_DEFAULT, "GetCurrentProcess");
        *(void **)&sf = dlsym(RTLD_DEFAULT, "SLPSSetFrontProcessWithOptions");
    }
    d = p_CGSCopyManagedDisplayForWindow(cgs_cid(), wid);
    a = p_SLSCopyActiveMenuBarDisplayIdentifier(cgs_cid());
    if (d && a && !CFEqual(d, a) && gcp && sf && !gcp(&me)) {
        /* (the first makes the app used there last front) */
        int e = p_SLSSetActiveMenuBarDisplayIdentifier(cgs_cid(), d, me), f = sf(&me, wid, 0x200);
        CGSLOG("[cgs] window %u: its display's menu bar is the active one now: %d %d\n", wid, e, f);
    }
    if (d) CFRelease(d);
    if (a) CFRelease(a);
}

H(CGSWindowIsOrderedIn) {
    win_t *w = win_find(ga_of(R(4)));
    u8 oi = w ? (u8)w->ordered : 0;
    if (oi && g_blue && w->nswin && w->level == 0 && w->w >= 1.f && w->h >= 1.f && !win_on_active_space(w->wid)) oi = 0;
    if (R(5)) st8(R(5), oi);
    R(3) = 0;
}

H(CGSMoveWindow) { /* (cid, wid, CGPoint *) */
    NSKY(int, CGSMoveWindow, (u32, u32, const CGPoint *));
    CGPoint p = get_point(ga_of(R(5)));
    win_t *w = win_find(ga_of(R(4)));
    if (w) {
        w->x = (float)p.x;
        w->y = (float)p.y;
        if (w->nswin) {
            void appkit_win_setframe(void *, float, float, float, float);
            appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
        }
    }
    if (g_blue && g_notch_top > 0) p.y += g_notch_top;
    R(3) = p_CGSMoveWindow ? (u32)p_CGSMoveWindow(cgs_cid(), R(4), &p) : 1000;
    if (w) mbm_place(w);
    if (w && w->fs) fs_apply(w);
    CGSLOG("[cgs] MoveWindow %llu to %g,%g -> %d\n", (u64)R(4), p.x, p.y, (int)R(3));
}

/* A sheet comes on screen when it joins its parent's group (above), ~0.7 s before 10.6's CoreGraphics starts its
   slide (the animation's first warp): the whole sheet showed, vanished and slid out. A window ordered in so is kept
   transparent (native alpha 0) until its first warp, or for 2 s at most (a child window that is not animated).
   PPCX_NO_ANIMHIDE=1: shown at once, as before. */
static int g_animhide_n;

static void animhide_end(win_t *w) {
    NSKY(int, CGSSetWindowAlpha, (u32, u32, float));
    if (!w->animhide) return;
    w->animhide = 0;
    g_animhide_n--;
    {
        float a = w->galpha_set ? w->galpha : 1.0f;
        if (w->nswin) {
            void appkit_win_setalpha(void *, float);
            appkit_win_setalpha(w->nswin, a);
        }
        if (p_CGSSetWindowAlpha) p_CGSSetWindowAlpha(cgs_cid(), w->wid, a);
    }
}

void cgs_animhide_check(void) { /* (at each window server call) */
    int i;
    double t;
    if (g_animhide_n <= 0) return;
    t = CFAbsoluteTimeGetCurrent();
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid && g_windows[i].animhide && t - g_windows[i].animhide > 2.0) animhide_end(&g_windows[i]);
}

static void animhide_begin(win_t *w) {
    NSKY(int, CGSSetWindowAlpha, (u32, u32, float));
    static int off = -1;
    if (off < 0) off = getenv("PPCX_NO_ANIMHIDE") || getenv("PPCX_NO_SHEETANIM");
    if (off || w->animhide || !p_CGSSetWindowAlpha) return;
    if (w->nswin) {
        void appkit_win_setalpha(void *, float);
        appkit_win_setalpha(w->nswin, 0.0f);
    }
    p_CGSSetWindowAlpha(cgs_cid(), w->wid, 0.0f);
    w->animhide = CFAbsoluteTimeGetCurrent();
    g_animhide_n++;
}

/* Ordering and movement groups (10.5 sheets and child windows): AppKit adds the sheet to its parent's
   group and orders only the parent, so the sheet came on screen only if the group was kept. */
H(CGSAddWindowToWindowOrderingGroup) { /* (cid, parent, child, ?) */
    NSKY(int, CGSAddWindowToWindowOrderingGroup, (u32, u32, u32, int));
    win_t *p = win_find(ga_of(R(4))), *k = win_find(ga_of(R(5)));
    int how = ((int)R(6) == 1 || (int)R(6) == -1) ? (int)R(6) : 1;
    R(3) =
        p_CGSAddWindowToWindowOrderingGroup ? (u32)p_CGSAddWindowToWindowOrderingGroup(cgs_cid(), R(4), R(5), how) : 0;
    CGSLOG("[cgs] OrderingGroup + %llu under %llu (%d) -> %d\n", (u64)R(5), (u64)R(4), (int)R(6), (int)R(3));
    if (k && R(4) != R(5)) {
        k->parent = ga_of(R(4));
        k->grp_below = how < 0;
        if (p && p->ordered && !k->ordered) {
            if (!p->parent && !(k->tags[0] & 0x200u)) animhide_begin(k);
            order_window(ga_of(R(5)), 1, R(4));
        } else
            group_link(k);
    }
    if (getenv("PPCX_WARPLOG"))
        fprintf(stderr, "[warp] window %llu into %llu's group at %.3f\n", (u64)R(5), (u64)R(4),
            CFAbsoluteTimeGetCurrent() + kCFAbsoluteTimeIntervalSince1970);
    R(3) = 0;
}

H(CGSRemoveWindowFromWindowOrderingGroup) { /* (cid, parent, child) */
    NSKY(int, CGSRemoveFromOrderingGroup, (u32, u32));
    win_t *k = win_find(ga_of(R(5)));
    if (k) {
        k->parent = 0;
        group_unlink(k);
    }
    if (p_CGSRemoveFromOrderingGroup) p_CGSRemoveFromOrderingGroup(cgs_cid(), R(5));
    R(3) = 0;
}

/* 10.6's AppKit also takes a child out of its group directly (CGSRemoveFromOrderingGroup(cid, child): closing
   a child window, a popup or a drawer - Illustrator, Excel, Help Center) and empties a parent's group
   (CGSClearWindowOrderingGroup(cid, parent)). Both went to the unbridged stub: the child stayed in the native
   group and in our record of it, and came back on screen and moved with its old parent. */
H(CGSRemoveFromOrderingGroup) { /* (cid, child) */
    NSKY(int, CGSRemoveFromOrderingGroup, (u32, u32));
    win_t *k = win_find(ga_of(R(4)));
    if (k) {
        k->parent = 0;
        group_unlink(k);
    }
    R(3) = p_CGSRemoveFromOrderingGroup ? (u32)p_CGSRemoveFromOrderingGroup(cgs_cid(), R(4)) : 0;
    CGSLOG("[cgs] OrderingGroup - %llu -> %d\n", (u64)R(4), (int)R(3));
    R(3) = 0;
}

H(CGSClearWindowOrderingGroup) { /* (cid, parent) */
    NSKY(int, CGSClearWindowOrderingGroup, (u32, u32));
    NSKY(int, CGSRemoveFromOrderingGroup, (u32, u32));
    int i;
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid && g_windows[i].parent == ga_of(R(4)) && g_windows[i].wid != ga_of(R(4))) {
            g_windows[i].parent = 0;
            group_unlink(&g_windows[i]);
            if (!p_CGSClearWindowOrderingGroup && p_CGSRemoveFromOrderingGroup)
                p_CGSRemoveFromOrderingGroup(cgs_cid(), g_windows[i].wid);
        }
    R(3) = p_CGSClearWindowOrderingGroup ? (u32)p_CGSClearWindowOrderingGroup(cgs_cid(), R(4)) : 0;
    CGSLOG("[cgs] OrderingGroup of %llu cleared -> %d\n", (u64)R(4), (int)R(3));
    R(3) = 0;
}

H(CGSAddWindowToWindowMovementGroup) { /* (cid, parent, child) */
    NSKY(int, CGSAddWindowToWindowMovementGroup, (u32, u32, u32));
    win_t *p = win_find(ga_of(R(4))), *k = win_find(ga_of(R(5)));
    if (k && R(4) != R(5)) k->move_parent = ga_of(R(4));
    /* For NSWindow-backed parents, moving via setFrame: on top of a native CGS movement group moves children twice;
       move_group_apply() moves move_parent children in lockstep via setFrame: instead. */
    R(3) = (!(p && p->nswin) && p_CGSAddWindowToWindowMovementGroup)
               ? (u32)p_CGSAddWindowToWindowMovementGroup(cgs_cid(), R(4), R(5))
               : 0;
}

H(CGSRemoveWindowFromWindowMovementGroup) {
    NSKY(int, CGSRemoveWindowFromWindowMovementGroup, (u32, u32, u32));
    win_t *p = win_find(ga_of(R(4))), *k = win_find(ga_of(R(5)));
    if (k && k->move_parent == ga_of(R(4))) k->move_parent = 0;
    R(3) = (!(p && p->nswin) && p_CGSRemoveWindowFromWindowMovementGroup)
               ? (u32)p_CGSRemoveWindowFromWindowMovementGroup(cgs_cid(), R(4), R(5))
               : 0;
}

/* Moves window w to p with the windows attached to it. */
static int move_group_apply(win_t *w, CGPoint p) {
    NSKY(int, CGSMoveWindowWithGroup, (u32, u32, const CGPoint *));
    NSKY(int, CGSMoveWindow, (u32, u32, const CGPoint *));
    NSKY(int, CGSGetWindowBounds, (u32, u32, CGRect *));
    float dx = (float)p.x - w->x, dy = (float)p.y - w->y;
    int i, r = 0;
    CGRect nb;
    w->x = (float)p.x;
    w->y = (float)p.y;
    if (w->nswin) {
        void appkit_win_setframe(void *, float, float, float, float);
        appkit_win_setframe(
            w->nswin, w->x, w->y, w->drag_vw > 0 ? w->drag_vw : w->w, w->drag_vh > 0 ? w->drag_vh : w->h);
        for (i = 0; i < MAXWIN; i++)
            if (g_windows[i].wid && g_windows[i].move_parent == w->wid && &g_windows[i] != w) {
                g_windows[i].x += dx;
                g_windows[i].y += dy;
                if (g_windows[i].nswin)
                    appkit_win_setframe(
                        g_windows[i].nswin, g_windows[i].x, g_windows[i].y, g_windows[i].w, g_windows[i].h);
                else if (p_CGSMoveWindow) {
                    CGPoint cp = CGPointMake(g_windows[i].x, g_windows[i].y);
                    p_CGSMoveWindow(cgs_cid(), g_windows[i].wid, &cp);
                }
            }
    } else {
        for (i = 0; i < MAXWIN; i++)
            if (g_windows[i].wid && g_windows[i].parent == w->wid && &g_windows[i] != w) {
                g_windows[i].x += dx;
                g_windows[i].y += dy;
            }
        if (p_CGSMoveWindowWithGroup)
            r = p_CGSMoveWindowWithGroup(cgs_cid(), w->wid, &p);
        else if (p_CGSMoveWindow)
            r = p_CGSMoveWindow(cgs_cid(), w->wid, &p);
        for (i = 0; i < MAXWIN && p_CGSGetWindowBounds; i++)
            if (g_windows[i].wid && g_windows[i].parent == w->wid && &g_windows[i] != w &&
                !p_CGSGetWindowBounds(cgs_cid(), g_windows[i].wid, &nb)) {
                g_windows[i].x = (float)nb.origin.x;
                g_windows[i].y = (float)nb.origin.y;
            }
    }
    return r;
}

H(CGSMoveWindowWithGroup) {
    NSKY(int, CGSMoveWindowWithGroup, (u32, u32, const CGPoint *));
    CGPoint p = get_point(ga_of(R(5)));
    win_t *w = win_find(ga_of(R(4)));
    if (w) {
        R(3) = (u32)move_group_apply(w, p);
        if (w->fs) fs_apply(w);
    } else if (p_CGSMoveWindowWithGroup)
        R(3) = (u32)p_CGSMoveWindowWithGroup(cgs_cid(), R(4), &p);
    else
        h_CGSMoveWindow(c);
}

/* ---- drag regions ----
   AppKit 10.6 tells the window server which parts of a window move it when dragged (CGSAddDragRegion: a textured or
   unified-toolbar window's background and title bar, minus its controls: CGSRemoveDragSubregion) and leaves the move
   to the server - its own mouse-down tracking moves nothing. Those calls were no-ops: Pages', Keynote's and
   Numbers' windows (the template chooser too) could not be moved at all. Kept here as the guest's regions (window
   coordinates); a left drag that starts in one (not on a removed part, Command not held) moves the window with its
   group, the title kept below the menu bar, and AppKit gets a window-moved event (AppKit-defined, subtype 4) at the
   end. PPCX_NO_DRAGREGION=1: as before. PPCX_DRAGLOG=1: the regions, hits and moves. (liboah did the same.) */
#define NDRAGR 24

typedef struct {
    u32 wid;
    ga_t add[NDRAGR], sub[NDRAGR];
    int nadd, nsub;
} dragr_t;

static dragr_t g_dragr[MAXWIN];

static struct {
    ga_t wid;
    int on;
    CGPoint m0;
    float x0, y0;
} g_wdrag;

static int dragr_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_DRAGREGION");
    return v;
}

static int dragr_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_DRAGLOG") != 0;
    return v;
}

static dragr_t *dragr_find(u32 wid, int make) {
    int i;
    dragr_t *f = 0;
    for (i = 0; i < MAXWIN; i++) {
        if (g_dragr[i].wid == wid) return &g_dragr[i];
        if (!f && !g_dragr[i].wid) f = &g_dragr[i];
    }
    if (make && f) {
        memset(f, 0, sizeof *f);
        f->wid = wid;
    }
    return make ? f : 0;
}

static u32 gregion_call1(cpu_t *c, const char *name, ga_t rgn) {
    u32 fn = guest_sym("CoreGraphics", name);
    ga_t a[1];
    if (!fn || !rgn) return 0;
    a[0] = rgn;
    return guest_call(c, fn, 1, a);
}

static void dragr_clear(cpu_t *c, dragr_t *d) {
    int i;
    for (i = 0; i < d->nadd; i++) gregion_call1(c, "_CGSReleaseRegion", d->add[i]);
    for (i = 0; i < d->nsub; i++) gregion_call1(c, "_CGSReleaseRegion", d->sub[i]);
    d->nadd = d->nsub = 0;
}

/* Adds a copy of region rgn to the parts by which window wid can be dragged (sub: to those by which it can't). */
static void dragr_put(cpu_t *c, u32 wid, ga_t rgn, int sub) {
    dragr_t *d;
    ga_t cp;
    if (!dragr_on() || !rgn || !(d = dragr_find(wid, 1))) return;
    /* (a copy: AppKit releases or changes its own) */
    {
        static u32 fcopy;
        u32 m, out;
        ga_t a[2];
        if (!fcopy) fcopy = guest_sym("CoreGraphics", "_CGSCopyRegion");
        if (!fcopy) return;
        m = guest_scratch_mark();
        out = guest_scratch(WSZ);
        stp(out, 0);
        a[0] = rgn;
        a[1] = out;
        guest_call(c, fcopy, 2, a);
        cp = ldp(out);
        guest_scratch_release(m);
    }
    if (!cp) return;
    if (sub ? d->nsub == NDRAGR : d->nadd == NDRAGR) { /* (full: the oldest goes) */
        ga_t *v = sub ? d->sub : d->add;
        int *n = sub ? &d->nsub : &d->nadd;
        gregion_call1(c, "_CGSReleaseRegion", v[0]);
        memmove(v, v + 1, (size_t)(*n - 1) * sizeof *v);
        (*n)--;
    }
    if (sub)
        d->sub[d->nsub++] = cp;
    else
        d->add[d->nadd++] = cp;
    if (dragr_log()) {
        CGRect b;
        if (gregion_bounds(c, cp, &b))
            fprintf(stderr, "[drag] window %u %s %.0f,%.0f %.0fx%.0f\n", wid, sub ? "minus" : "plus", b.origin.x,
                b.origin.y, b.size.width, b.size.height);
    }
}

/* (cid, wid, region) */
H(CGSAddDragRegion) {
    dragr_put(c, R(4), ga_of(R(5)), 0);
    R(3) = 0;
}

/* (cid, wid, region) */
H(CGSRemoveDragSubregion) {
    dragr_put(c, R(4), ga_of(R(5)), 1);
    R(3) = 0;
}

/* (cid, wid) */
H(CGSClearDragRegion) {
    dragr_t *d = dragr_on() ? dragr_find(R(4), 0) : 0;
    if (d) dragr_clear(c, d);
    R(3) = 0;
}

static int dragr_in(cpu_t *c, ga_t rgn, float x, float y) {
    static u32 fn;
    u32 m, pt;
    ga_t a[2];
    u32 r;
    if (!fn) fn = guest_sym("CoreGraphics", "_CGSPointInRegion");
    if (!fn || !rgn) return 0;
    m = guest_scratch_mark();
    pt = guest_scratch(2 * WSZ);
    put_point(pt, x, y);
    a[0] = rgn;
    a[1] = pt;
    r = guest_call(c, fn, 2, a) & 0xff;
    guest_scratch_release(m);
    return r != 0;
}

static void win_move_with_group(ga_t wid, CGPoint p) { /* (as CGSMoveWindowWithGroup) */
    win_t *w = win_find(wid);
    if (!w) return;
    p.x = floor(p.x + 0.5);
    p.y = floor(p.y + 0.5);
    move_group_apply(w, p);
    mbm_place(w);
    if (w->fs) fs_apply(w);
}

static void ev_put_wake(CGEventRef e);
static void ev_window_moved(win_t *w);

/* a mouse event on its way to the guest: a drag in a window's drag region moves the window */
static void dragr_event(cpu_t *c, int type, win_t *w, CGPoint p, CGEventFlags fl) {
    if (!dragr_on()) return;
    /* (not the menu bar's window: the guest's bar gives itself a drag region too, and a click on our bar - mapped to
       it - started a "move" of it: menus chosen with the mouse did nothing, Illustrator's Hide among them) */
    if (type == 1 && w && !g_wdrag.on && !(fl & kCGEventFlagMaskCommand) && w->wid != g_menubar_wid && !g_mbm_on) {
        dragr_t *d = dragr_find(w->wid, 0);
        int i, hit = 0;
        float lx = (float)p.x - w->x, ly = (float)p.y - w->y;
        if (!d || !d->nadd) return;
        for (i = 0; i < d->nadd && !hit; i++) hit = dragr_in(c, d->add[i], lx, ly);
        for (i = 0; i < d->nsub && hit; i++)
            if (dragr_in(c, d->sub[i], lx, ly)) hit = 0;
        if (dragr_log())
            fprintf(stderr, "[drag] down in window %llu at %.0f,%.0f: %s\n", (u64)w->wid, lx, ly,
                hit ? "moves it" : "not in its drag region");
        if (hit) {
            g_wdrag.on = 1;
            g_wdrag.wid = w->wid;
            g_wdrag.m0 = p;
            g_wdrag.x0 = w->x;
            g_wdrag.y0 = w->y;
        }
        return;
    }
    if (!g_wdrag.on) return;
    if (type == 6 || type == 2) {
        extern int appkit_display_at(double, double, CGRect *, CGRect *);
        extern void appkit_snap_preview(CGRect, int, u32);
        extern void appkit_snap_apply(u32, double, double, double, double, CGRect, int, int);
        static int g_snap_on, g_unsnap_pend;
        static CGRect g_snap_rect;
        static float g_unsnap_w, g_unsnap_h;
        CGRect df, dv;
        appkit_display_at(p.x, p.y, &df, &dv);
        float top = (float)dv.origin.y; /* (the title bar stays below this display's menu bar) */
        win_t *u = win_find(g_wdrag.wid);
        /* dragging a snapped window away (>12pt) restores its pre-snap size */
        if (type == 6 && u && u->snapped && !g_unsnap_pend && hypot(p.x - g_wdrag.m0.x, p.y - g_wdrag.m0.y) > 12.0 &&
            u->snap_ow >= 200.f && u->snap_oh >= 150.f) {
            double frac = u->w > 0 ? (g_wdrag.m0.x - g_wdrag.x0) / u->w : 0.5;
            if (frac < 0.1) frac = 0.1;
            if (frac > 0.9) frac = 0.9;
            g_unsnap_w = u->snap_ow;
            g_unsnap_h = u->snap_oh;
            g_unsnap_pend = 1;
            u->snapped = 0;
            u->drag_vw = g_unsnap_w;
            u->drag_vh = g_unsnap_h;
            g_wdrag.x0 = floorf((float)(p.x - frac * g_unsnap_w) - (float)(p.x - g_wdrag.m0.x) + 0.5f);
        }
        CGPoint np = CGPointMake(floorf(g_wdrag.x0 + (float)(p.x - g_wdrag.m0.x) + 0.5f),
            floorf(g_wdrag.y0 + (float)(p.y - g_wdrag.m0.y) + 0.5f));
        if (np.y < top) np.y = top;
        if (u && (np.x != u->x || np.y != u->y)) win_move_with_group(g_wdrag.wid, np);
        if (type == 6 && u && u->level == 0 && u->w >= 200.f && u->h >= 150.f && !getenv("PPCX_NO_SNAP")) {
            int want = 0;
            CGRect sr = CGRectZero;
            double lx = p.x - df.origin.x, ly = p.y - df.origin.y;
            double hw = floor(dv.size.width / 2.0), hh = floor(dv.size.height / 2.0);
            if (lx <= 8.0) {
                want = 1;
                if (ly <= 60.0)
                    sr = CGRectMake(dv.origin.x, dv.origin.y, hw, hh);
                else if (ly >= df.size.height - 60.0)
                    sr = CGRectMake(dv.origin.x, dv.origin.y + hh, hw, dv.size.height - hh);
                else
                    sr = CGRectMake(dv.origin.x, dv.origin.y, hw, dv.size.height);
            } else if (lx >= df.size.width - 8.0) {
                want = 1;
                if (ly <= 60.0)
                    sr = CGRectMake(dv.origin.x + hw, dv.origin.y, dv.size.width - hw, hh);
                else if (ly >= df.size.height - 60.0)
                    sr = CGRectMake(dv.origin.x + hw, dv.origin.y + hh, dv.size.width - hw, dv.size.height - hh);
                else
                    sr = CGRectMake(dv.origin.x + hw, dv.origin.y, dv.size.width - hw, dv.size.height);
            } else if (ly <= 10.0) {
                want = 1;
                sr = dv;
            }
            if (want) {
                if (!g_snap_on || memcmp(&sr, &g_snap_rect, sizeof sr)) {
                    g_snap_on = 1;
                    g_snap_rect = sr;
                    appkit_snap_preview(sr, 1, u->wid);
                }
            } else if (g_snap_on) {
                g_snap_on = 0;
                appkit_snap_preview(CGRectZero, 0, 0);
            }
        }
        if (type == 2) {
            int do_snap = g_snap_on, do_unsnap = g_unsnap_pend;
            CGRect sr = g_snap_rect;
            if (g_snap_on) {
                g_snap_on = 0;
                appkit_snap_preview(CGRectZero, 0, 0);
            }
            g_unsnap_pend = 0;
            g_wdrag.on = 0;
            if (u) {
                u->drag_vw = 0;
                u->drag_vh = 0;
            }
            if (do_snap && u) {
                if (!u->snapped) {
                    u->snap_ow = do_unsnap ? g_unsnap_w : u->w;
                    u->snap_oh = do_unsnap ? g_unsnap_h : u->h;
                    u->snapped = 1;
                }
                appkit_snap_apply(u->wid, u->x, u->y, u->w, u->h, sr, 90, 1);
            } else if (do_unsnap && u) {
                appkit_snap_apply(
                    u->wid, u->x, u->y, u->w, u->h, CGRectMake(u->x, u->y, g_unsnap_w, g_unsnap_h), 90, 1);
            } else if (u && (u->x != g_wdrag.x0 || u->y != g_wdrag.y0))
                ev_window_moved(u); /* AppKit learns where its window is now */
            if (dragr_log())
                fprintf(stderr, "[drag] window %llu moved to %.0f,%.0f%s\n", (u64)g_wdrag.wid, u ? u->x : 0,
                    u ? u->y : 0, do_snap ? " (snapped)" : (do_unsnap ? " (unsnapped)" : ""));
        }
    }
}

/* CGSWindowScrollRegion(cid, wid, region, ?, int dx, int dy): QuickDraw's ScrollRect on a window port asks the
   window server to move what is in the region of the window's backing store by (dx, dy). Unbridged, nothing moved:
   Internet Explorer scrolls a page by moving the part still to be seen and drawing only the rest, so after a page
   down the top of the window kept the old picture (FrogFind's news: the header stayed, lines doubled up). The
   pixels inside the region's bounds (window points, top-left) move here; r6 (another region, it seems) is not
   used. PPCX_NO_SCROLLREGION=1: as before. PPCX_SCROLLLOG=1 logs. */
H(CGSWindowScrollRegion) {
    win_t *w = win_find(ga_of(R(4)));
    CGRect b;
    int sc, rows, rb, ww, wh, x0, y0, x1, y1, dx, dy, r, cx0, cy0, cx1, cy1;
    R(3) = 0;
    if (getenv("PPCX_SCROLLLOG")) {
        CGRect lb = CGRectZero, l6 = CGRectZero;
        gregion_bounds(c, ga_of(R(5)), &lb);
        if (R(6) && mem_mapped(R(6), 4)) gregion_bounds(c, ga_of(R(6)), &l6);
        fprintf(stderr, "[scroll] window %llu (h %.0f) region %.0f,%.0f %.0fx%.0f by %d,%d (r6 %.0f,%.0f %.0fx%.0f)\n",
            (u64)R(4), w ? w->h : 0, lb.origin.x, lb.origin.y, lb.size.width, lb.size.height, (int)R(7), (int)R(8),
            l6.origin.x, l6.origin.y, l6.size.width, l6.size.height);
    }
    if (getenv("PPCX_NO_SCROLLREGION") || !w || !w->store || !gregion_bounds(c, ga_of(R(5)), &b)) return;
    dx = (int)R(7);
    dy = (int)R(8);
    if (dx < -100000 || dx > 100000 || dy < -100000 || dy > 100000 || (!dx && !dy)) return;
    if (WIN_SCALE(w) > 1) lowres_push(w);
    sc = WIN_SCALE(w);
    rows = WIN_ROWS(w);
    rb = (int)WIN_ROWBYTES(w);
    ww = (int)(w->w * sc + 0.5f);
    wh = (int)(w->h * sc + 0.5f);
    x0 = (int)lroundf((float)b.origin.x * sc);
    y0 = (int)lroundf((float)b.origin.y * sc);
    x1 = (int)lroundf((float)(b.origin.x + b.size.width) * sc);
    y1 = (int)lroundf((float)(b.origin.y + b.size.height) * sc);
    dx *= sc;
    dy *= sc;
    /* source: the region's bounds, in the window; destination: the same moved, in the window */
    cx0 = x0 + dx;
    cx1 = x1 + dx;
    cy0 = y0 + dy;
    cy1 = y1 + dy;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > ww) cx1 = ww;
    if (cy1 > wh) cy1 = wh;
    if (cx0 - dx < 0) cx0 = dx;
    if (cy0 - dy < 0) cy0 = dy;
    if (cx1 - dx > ww) cx1 = ww + dx;
    if (cy1 - dy > wh) cy1 = wh + dy;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    {
        u8 *base = (u8 *)GPTR(w->store) + (size_t)(rows - wh) * (size_t)rb;
        size_t n = 4 * (size_t)(cx1 - cx0);
        if (dy > 0)
            for (r = cy1 - 1; r >= cy0; r--)
                memmove(
                    base + (size_t)r * rb + 4 * (size_t)cx0, base + (size_t)(r - dy) * rb + 4 * (size_t)(cx0 - dx), n);
        else
            for (r = cy0; r < cy1; r++)
                memmove(
                    base + (size_t)r * rb + 4 * (size_t)cx0, base + (size_t)(r - dy) * rb + 4 * (size_t)(cx0 - dx), n);
    }
    if (WIN_SCALE(w) > 1) lowres_pull(w);
}

H(CGSSetWindowShape) { /* (cid, wid, float x, float y, shape): also CGSShapeWindow */
    NSKY(int, CGSSetWindowShape, (u32, u32, float, float, CFTypeRef));
    double x, y;
    CGRect b;
    CFTypeRef nr;
    win_t *w;
    memcpy(&x, &c->fpr[1], 8);
    memcpy(&y, &c->fpr[2], 8);
    if (!gregion_bounds(c, ga_of(R(7)), &b)) {
        R(3) = 1001;
        return;
    }
    nr = nregion_guest(c, ga_of(R(7)), b);
    if ((w = win_find(ga_of(R(4))))) shape_save(c, w, ga_of(R(7)), b);
    pthread_mutex_lock(&g_blit_mu);
    R(3) = p_CGSSetWindowShape
               ? (u32)p_CGSSetWindowShape(cgs_cid(), R(4), (float)x, (float)(y + (g_blue ? g_notch_top : 0)), nr)
               : 1000;
    if (nr) CFRelease(nr);
    if ((w = win_find(ga_of(R(4))))) {
        /* the server keeps a reshaped window's pixels at its top-left; our store is bottom-anchored */
        int h0 = (int)(w->h + 0.5f), h1 = (int)(b.size.height + 0.5f), sc = WIN_SCALE(w);
        if (h0 > g_rows) h0 = g_rows;
        if (h1 > g_rows) h1 = g_rows;
        if (w->store && h0 > 0 && h1 > 0 && h0 != h1) { /* (in pixel rows of the store) */
            int keep = (h0 < h1 ? h0 : h1) * sc;
            memmove(GPTR(w->store + (u32)(WIN_ROWS(w) - h1 * sc) * (u32)WIN_ROWBYTES(w)),
                GPTR(w->store + (u32)(WIN_ROWS(w) - h0 * sc) * (u32)WIN_ROWBYTES(w)), (size_t)keep * WIN_ROWBYTES(w));
        }
        int was_empty = (w->w < 1.f || w->h < 1.f);
        w->x = (float)(x + b.origin.x);
        w->y = (float)(y + b.origin.y);
        w->w = (float)b.size.width;
        w->h = (float)b.size.height;
        if (g_cgslog > 0) {
            NSKY(int, CGSGetWindowBounds, (u32, u32, CGRect *));
            CGRect nb = CGRectZero;
            if (p_CGSGetWindowBounds) p_CGSGetWindowBounds(cgs_cid(), R(4), &nb);
            CGSLOG("[cgs] SetWindowShape %llu at %g,%g %gx%g -> %d; native %g,%g %gx%g\n", (u64)R(4), w->x, w->y, w->w,
                w->h, (int)R(3), nb.origin.x, nb.origin.y, nb.size.width, nb.size.height);
        }
        if (w->nswin) {
            void appkit_win_setframe(void *, float, float, float, float);
            void appkit_win_order(void *, int, u32);
            if (g_blue && (w->w < 1.f || w->h < 1.f))
                appkit_win_order(w->nswin, 0, 0);
            else {
                appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
                if (g_blue && w->ordered && was_empty) appkit_win_order(w->nswin, 1, 0);
            }
        }
        if (w->nctx) {
            CGContextRelease(w->nctx);
            w->nctx = 0;
        }
        if (w->fs) fs_apply(w);
        mbm_place(w);
        fs_cover_check(w);
        if (w->autofill) autofill_paint(w);
        /* the server does not keep the pixels: send them all */
        free(w->shadow);
        w->shadow = 0;
        w->shw = w->shh = 0;
        if (w->iosh > 0) {
            w->ios_d0[0] = 0;
            w->ios_d1[0] = w->iosh;
            w->ios_d0[1] = 0;
            w->ios_d1[1] = w->iosh;
        }
        if (w->ordered) blit_locked(w);
    }
    pthread_mutex_unlock(&g_blit_mu);
}

/* (cid, wid, CGRect *): where the window is on screen, global coordinates (10.6's sheet animation asks so for the
   sheet's parent each frame; unbridged, the rect was left as the caller had it - stack leftovers) */
H(CGSGetScreenRectForWindow) {
    win_t *w = win_find(ga_of(R(4)));
    if (!w || !R(5)) {
        R(3) = 1001;
        return;
    }
    put_rect(ga_of(R(5)), w->x, w->y, w->w, w->h);
    R(3) = 0;
}

H(CGSGetWindowBounds) { /* (cid, wid, CGRect *) */
    win_t *w = win_find(ga_of(R(4)));
    if (!w) {
        R(3) = 1001;
        return;
    }
    put_rect(ga_of(R(5)), w->x, w->y, w->w, w->h);
    R(3) = 0;
}

H(CGSGetWindowShape) { /* (cid, wid, CGSRegionRef *) global */
    win_t *w = win_find(ga_of(R(4)));
    if (!w || !R(5)) {
        if (R(5)) stp(R(5), 0);
        R(3) = 1001;
        return;
    }
    stp(R(5), gregion_new(c, CGRectMake(w->x, w->y, w->w, w->h)));
    R(3) = ldp(R(5)) ? 0 : 1000;
}

H(CGSGetWindowTags) {
    win_t *w = win_find(ga_of(R(4)));
    u32 k, n = (R(6) + 31) / 32;
    if (n > 2) n = 2;
    for (k = 0; k < n && R(5); k++) st32(R(5) + 4 * k, w ? w->tags[k] : 0);
    R(3) = 0;
}

H(CGSGetWindowEventMask) {
    if (R(5)) st32(R(5), 0);
    R(3) = 0;
}

/* Classic's Mac OS 9 programs are one process for macOS, with windows on several Spaces. Bringing that process to the
   front with all its windows, or with one on another Space, takes the user there, and the next one back again. So one
   window on this Space comes with it. */
/* the window on another Space the user asked for (CGSSetWorkspace) */
static struct {
    u32 wid;
    double t;
} g_blue_go;

static int blue_front(void) {
    static int (*sf)(const u32 *, u32, u32);
    u32 me[2] = {0, 0}, wid = 0;
    int (*gcp)(u32 *);
    if (!sf) *(void **)&sf = dlsym(RTLD_DEFAULT, "SLPSSetFrontProcessWithOptions");
    *(void **)&gcp = dlsym(RTLD_DEFAULT, "GetCurrentProcess");
    if (!g_blue || !sf || !gcp || gcp(me)) return -1;
    if (g_blue_go.wid && CFAbsoluteTimeGetCurrent() - g_blue_go.t < 1)
        wid = g_blue_go.wid;
    else {
        /* front to back */
        CFArrayRef z = CGWindowListCreate(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        CFIndex q;
        for (q = 0; z && !wid && q < CFArrayGetCount(z); q++) {
            win_t *w = win_find(ga_of((uintptr_t)CFArrayGetValueAtIndex(z, q)));
            if (w && w->ordered && !w->level && w->w > 1.f) wid = w->wid;
        }
        if (z) CFRelease(z);
    }
    {
        int e = sf(me, wid, wid ? 0x200 : 1);
        if (!e) cgs_blue_mb_set(1);
        CGSLOG("[cgs] Classic to the front with window %u: %d\n", wid, e);
        return e;
    }
}

int cgs_blue_front(void) {
    return blue_front();
}

/* A window's Space as a number for the guest: this one's when it is seen here, 0 not shown yet, 1001 on all. */
static int blue_space(u32 wid, uint64_t *id) {
    NSKY(uint64_t, CGSGetActiveSpace, (u32));
    NSKY(CFArrayRef, CGSCopySpacesForWindows, (u32, int, CFArrayRef));
    uint64_t v = p_CGSGetActiveSpace ? p_CGSGetActiveSpace(cgs_cid()) : 1;
    int n = 1;
    if (wid && !win_on_active_space(wid) && p_CGSCopySpacesForWindows) {
        CFNumberRef wn = CFNumberCreate(0, kCFNumberSInt32Type, &wid);
        CFArrayRef in = CFArrayCreate(0, (const void **)&wn, 1, &kCFTypeArrayCallBacks),
                   sp = p_CGSCopySpacesForWindows(cgs_cid(), 7, in);
        n = sp ? (int)CFArrayGetCount(sp) : 0;
        if (n == 1) CFNumberGetValue(CFArrayGetValueAtIndex(sp, 0), kCFNumberSInt64Type, &v);
        if (sp) CFRelease(sp);
        CFRelease(in);
        CFRelease(wn);
    }
    if (id) *id = v;
    return n == 1 ? 1 + (int)(v % 999) : n ? 1001 : 0;
}

/* 0: out */
H(CGSGetWindowWorkspaceIgnoringVisibility) {
    win_t *w = win_find(ga_of(R(4)));
    if (R(5)) st32(R(5), !g_blue || (w && w->ordered));
    R(3) = 0;
}

H(CGSGetWindowWorkspace) {
    win_t *w = win_find(ga_of(R(4)));
    if (R(5)) st32(R(5), g_blue ? (w && w->ordered ? (u32)blue_space(w->wid, 0) : 0) : 1);
    R(3) = 0;
}

H(CGSGetWorkspace) { /* (an error on the way from one to another) */
    if (g_blue && spaces_sliding()) {
        R(3) = 1000;
        return;
    }
    if (R(4)) st32(R(4), g_blue ? (u32)blue_space(0, 0) : 1);
    R(3) = 0;
}

/* (cid, n): to that Space, where Classic has a window, unless the user turned that off for all programs */
H(CGSSetWorkspace) {
    int i, best = -1;
    Boolean ok = 0, v = CFPreferencesGetAppBooleanValue(
                        CFSTR("AppleSpacesSwitchOnActivate"), kCFPreferencesAnyApplication, &ok);
    R(3) = 0;
    if (!g_blue || (ok && !v)) return;
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid && g_windows[i].ordered && !g_windows[i].level && g_windows[i].w > 1.f &&
            blue_space(g_windows[i].wid, 0) == (int)R(4))
            best = i;
    if (best >= 0) {
        g_blue_go.wid = g_windows[best].wid;
        g_blue_go.t = CFAbsoluteTimeGetCurrent();
        blue_front();
    }
}

H(CGSGetBackgroundEventMask) {
    if (R(4)) st32(R(4), 0);
    R(3) = 0;
}

H(CGSGetWindowType) {
    win_t *w = win_find(ga_of(R(4)));
    st32(R(5), w ? (u32)w->type : 2);
    R(3) = w ? 0 : 1001;
}

H(CGSGetWindowOwner) {
    win_t *w = win_find(ga_of(R(4)));
    st32(R(5), (w && w->gcid) ? w->gcid : cgs_cid());
    R(3) = 0;
}

H(CGSSetWindowOpacity) {
    NSKY(int, CGSSetWindowOpacity, (u32, u32, int));
    win_t *w = win_find(ga_of(R(4)));
    if (w) w->opaque = R(5) != 0;
    R(3) = p_CGSSetWindowOpacity ? (u32)p_CGSSetWindowOpacity(cgs_cid(), R(4), R(5) != 0) : 0;
}

H(CGSSetWindowAutofill) {
    win_t *w;
    pthread_mutex_lock(&g_blit_mu);
    if ((w = win_find(ga_of(R(4))))) {
        w->autofill = R(5) != 0;
        if (w->autofill) {
            w->opaque = 0;
            if (!w->autofill_argb) w->autofill_argb = 0xff404040u;
            autofill_paint(w);
            if (w->ordered) blit_locked(w);
        }
    }
    pthread_mutex_unlock(&g_blit_mu);
    R(3) = 0;
}

/* (cid, wid, red, green, blue): the color of what the program has not drawn yet. */
H(CGSSetWindowAutofillColor) {
    win_t *w;
    double rf, gf, bf;
    int ri, gi, bi;
    memcpy(&rf, &c->fpr[1], 8);
    memcpy(&gf, &c->fpr[2], 8);
    memcpy(&bf, &c->fpr[3], 8);
    ri = (int)(rf * 255.0 + 0.5);
    gi = (int)(gf * 255.0 + 0.5);
    bi = (int)(bf * 255.0 + 0.5);
    if (ri < 0)
        ri = 0;
    else if (ri > 255)
        ri = 255;
    if (gi < 0)
        gi = 0;
    else if (gi > 255)
        gi = 255;
    if (bi < 0)
        bi = 0;
    else if (bi > 255)
        bi = 255;
    pthread_mutex_lock(&g_blit_mu);
    if ((w = win_find(ga_of(R(4))))) {
        w->autofill_argb = 0xff000000u | ((u32)ri << 16) | ((u32)gi << 8) | (u32)bi;
        if (w->autofill) {
            autofill_paint(w);
            if (w->ordered) blit_locked(w);
        }
    }
    pthread_mutex_unlock(&g_blit_mu);
    R(3) = 0;
}

H(CGSGetWindowOpacity) {
    win_t *w = win_find(ga_of(R(4)));
    if (R(5)) st8(R(5), w ? (u8)w->opaque : 1);
    R(3) = 0;
}

/* the guest's shielding level and above (10.6's CGShieldingWindowLevel is near INT_MAX, as today's) go just above
   today's shield, so a game's window is seen over its captured display */
static int lvl_native(int l) {
    return l >= 2147483000 && !getenv("PPCX_NO_SHIELDLEVEL") ? (int)CGShieldingWindowLevel() + 1 : l;
}

H(CGSSetWindowLevel) {
    NSKY(int, CGSSetWindowLevel, (u32, u32, int));
    win_t *w = win_find(ga_of(R(4)));
    {
        int nl = (w && w->fs == 2 && main_captured()) ? (int)CGShieldingWindowLevel() + 1 : lvl_native((int)R(5));
        if (w) {
            w->level = (int)R(5);
            if (w->nswin) {
                void appkit_win_setlevel(void *, int);
                appkit_win_setlevel(w->nswin, nl);
            }
        }
        R(3) = p_CGSSetWindowLevel ? (u32)p_CGSSetWindowLevel(cgs_cid(), R(4), nl) : 0;
    }
    /* a window raised to the shielding level after the guest asked for a mode: the game's full-screen window (Halo's)
     */
    if (w && (int)R(5) >= 2147483000 && g_req_w > 0 && w->w >= g_req_w && w->h >= g_req_h && !w->fs) {
        fs_mark(w, (float)g_req_w, (float)g_req_h);
        w->fs_mode = 1;
    } else if (w && w->fs && (int)R(5) < 2147483000 && (int)R(5) != 0) {
    } /* (kept: a level change while shown) */
}

/* (points: CGDisplayPixelsWide is pixels on a Retina display) */
void cgs_main_display_size(u32 *w, u32 *h) {
    CGRect r = CGDisplayBounds(CGMainDisplayID());
    *w = (u32)r.size.width;
    *h = (u32)r.size.height;
}

void cgs_fs_size(u32 *w, u32 *h) {
    if (g_req_w > 0 && g_req_h > 0) {
        *w = (u32)g_req_w;
        *h = (u32)g_req_h;
        return;
    }
    CGRect d = CGDisplayBounds(CGMainDisplayID());
    *w = d.size.width > 0 ? (u32)d.size.width : 1024;
    *h = d.size.height > 0 ? (u32)d.size.height : 768;
}

/* a GL full-screen window (aglSetFullScreen, CGLSetFullScreen): above the shield when a display is captured (the
   app captured it natively: only shield-level windows are seen), else above the menu bar and Dock */
void cgs_fullscreen_window(ga_t wid) {
    NSKY(int, CGSSetWindowLevel, (u32, u32, int));
    int cap0 = main_captured() != 0, cap, l;
    /* a full-screen context takes the whole display, as on 10.6 (SimCity 4 does not capture it itself: the desktop,
       menu bar and Dock showed beside its scaled window). PPCX_FS_NOCAPTURE=1: not. */
    if (!cap0 && !g_fs_captured && !capture_off() && !getenv("PPCX_FS_NOCAPTURE") &&
        !CGDisplayCapture(CGMainDisplayID())) {
        g_fs_captured = 1;
        CGSLOG("[cgs] display captured for the full-screen window\n");
    }
    cap = main_captured() != 0;
    l = cap ? (int)CGShieldingWindowLevel() + 2 : (int)CGWindowLevelForKey(kCGPopUpMenuWindowLevelKey) - 1;
    if (getenv("PPCX_NO_FSLEVEL") || !p_CGSSetWindowLevel) return;
    {
        win_t *w = win_find(wid);
        if (w && w->nswin) {
            void appkit_win_setlevel(void *, int);
            appkit_win_setlevel(w->nswin, l);
        }
    }
    p_CGSSetWindowLevel(cgs_cid(), wid, l);
    CGSLOG("[cgs] full-screen window %llu at level %d%s\n", (u64)wid, l, cap ? " (display captured)" : "");
    {
        win_t *w = win_find(wid);
        if (w) fs_mark(w, w->w, w->h);
    }
    {
        extern void appkit_refront(void);
        appkit_refront();
    }
}

/* direct full-screen window for processes without HIToolbox (e.g. TruBlueEnvironment calling CGLSetFullScreen) */
ga_t cgs_make_fs_window(u32 ww, u32 hh) {
    NSKY(int, CGSNewWindow, (u32, int, float, float, CFTypeRef, u32 *));
    NSKY(int, CGSOrderWindow, (u32, u32, int, u32));
    int appkit_new_window(float, float, float, float, ga_t *, void **, void **);
    void appkit_win_order(void *, int, u32);
    ga_t wid = 0;
    void *nswin = 0, *nslayer = 0;
    int err, i;
    if (!ww || !hh) return 0;
    cgs_cid();
    desk_init();
    make_foreground();
    err = appkit_new_window(0.f, 0.f, (float)ww, (float)hh, &wid, &nswin, &nslayer);
    if (err && p_CGSNewWindow) {
        CFTypeRef nr = nregion(CGRectMake(0, 0, (float)ww, (float)hh));
        u32 nw = 0;
        err = p_CGSNewWindow(cgs_cid(), 2, 0.f, 0.f, nr, &nw);
        wid = nw;
        if (nr) CFRelease(nr);
    }
    if (err || !wid) return 0;
    for (i = 0; i < MAXWIN && g_windows[i].wid; i++);
    if (i >= MAXWIN) {
        cgs_release_window(wid);
        return 0;
    }
    win_t *w = &g_windows[i];
    memset(w, 0, sizeof *w);
    w->wid = wid;
    w->type = 2;
    w->opaque = 1;
    w->nswin = nswin;
    w->nslayer = nslayer;
    w->w = (float)ww;
    w->h = (float)hh;
    w->scale = 1;
    w->ordered = 1;
    w->store = mem_alloc(0x10000000u, (u32)WIN_ROWS(w) * (u32)WIN_ROWBYTES(w), MEM_ANYWHERE_HPAGE);
    if (!w->store) {
        w->wid = 0;
        cgs_release_window(wid);
        return 0;
    }
    cgs_fullscreen_window(wid);
    if (w->nswin)
        appkit_win_order(w->nswin, 1, 0);
    else if (p_CGSOrderWindow)
        p_CGSOrderWindow(cgs_cid(), wid, 1, 0);
    return wid;
}

/* (cid, wid, active, inactive): the active one (the guest sets the inactive one itself on suspend) */
H(CGSSetWindowLevelsForActivation) {
    win_t *w = win_find(ga_of(R(4)));
    u32 r6 = R(6);
    (void)r6;
    if (w) {
        w->act_level = (int)R(5);
        w->act_set = 1;
    }
    CGSLOG("[cgs] window %llu levels for activation: %d / %d\n", (u64)R(4), (int)R(5), (int)R(6));
    c->gpr[5] = R(5);
    h_CGSSetWindowLevel(c);
}

H(CGSGetWindowLevel) {
    win_t *w = win_find(ga_of(R(4)));
    st32(R(5), w ? (u32)w->level : 0);
    R(3) = 0;
}

/* window tags: kept (10.6's window server acted on some itself: hide-on-deactivate, below) */
/* The guest's document tag (bit 0) goes to the window server too: Mission Control and window tiling arrange only
   windows tagged as documents (AppKit's document windows have it), so a PowerPC app's windows stayed where they
   were, full size, in front of Mission Control (user report). The other guest bits are kept here only (bit 1,
   floating, set on a raw window server window turned up as bit 0 there). PPCX_NO_HOSTTAGS=1: none. */
static void host_tags(ga_t wid, u32 bits, int set) {
    NSKY(int, CGSSetWindowTags, (u32, u32, const u32 *, int));
    NSKY(int, CGSClearWindowTags, (u32, u32, const u32 *, int));
    static int off = -1, mn = -1;
    u32 t[2] = {bits & 1u, 0};
    win_t *w = win_find(wid);
    /* no shadow (Classic's windows, menu bar and menus): today's window server ignores the tag, not this */
    if (g_blue && set && w && !w->nswin && (bits & (8u | 0x200u))) {
        NSKY(int, CGSWindowSetShadowProperties, (u32, CFDictionaryRef));
        int z = 0;
        CFNumberRef n = CFNumberCreate(0, kCFNumberIntType, &z);
        CFStringRef k = CFSTR("com.apple.WindowShadowDensity");
        CFDictionaryRef d = CFDictionaryCreate(0, (const void **)&k, (const void **)&n, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (p_CGSWindowSetShadowProperties) p_CGSWindowSetShadowProperties(wid, d);
        CFRelease(d);
        CFRelease(n);
        /* the pointer goes through: the outline of a drag, else nothing could be dropped below it */
        t[0] = bits & 0x200u;
        if (t[0] && p_CGSSetWindowTags) p_CGSSetWindowTags(cgs_cid(), wid, t, 64);
        t[0] = bits & 1u;
    }
    if (off < 0) {
        off = getenv("PPCX_NO_HOSTTAGS") != 0;
        mn = getenv("PPCX_HOSTTAGS_MIN") != 0;
    }
    if (off || !t[0]) return;
    /* (and the rest of what AppKit gives its document windows, 0x0300000000482000 more - TextEdit's window: the
       document bit alone left the windows out of Mission Control, user report. PPCX_HOSTTAGS_MIN=1: bit 0 only) */
    if (!mn) {
        t[0] |= 0x00482000u;
        t[1] |= 0x03000000u;
    }
    if (set && p_CGSSetWindowTags)
        p_CGSSetWindowTags(cgs_cid(), wid, t, 64);
    else if (!set && p_CGSClearWindowTags)
        p_CGSClearWindowTags(cgs_cid(), wid, t, 64);
}

H(CGSSetWindowTags) { /* (cid, wid, int tags[2], maxbits) */
    win_t *w = win_find(ga_of(R(4)));
    if (w && R(5)) {
        u32 t0 = ld32(R(5));
        w->tags[0] |= t0;
        w->tags[1] |= ld32(R(5) + 4);
        host_tags(w->wid, t0, 1);
        if (w->nswin && (t0 & (8u | 0x200u))) {
            void appkit_win_setshadow(void *, int);
            appkit_win_setshadow(w->nswin, 0);
        }
        if (w->nswin && (t0 & 0x200u)) {
            void appkit_win_setignoresmouse(void *, int);
            appkit_win_setignoresmouse(w->nswin, 1);
        }
        CGSLOG(
            "[cgs] window %llu tags %08x %08x (+%08x %08x)\n", (u64)w->wid, w->tags[0], w->tags[1], t0, ld32(R(5) + 4));
    }
    R(3) = 0;
}

H(CGSClearWindowTags) {
    win_t *w = win_find(ga_of(R(4)));
    if (w && R(5)) {
        u32 t0 = ld32(R(5));
        w->tags[0] &= ~t0;
        w->tags[1] &= ~ld32(R(5) + 4);
        host_tags(w->wid, t0, 0);
        if (!g_blue && w->nswin && (t0 & (8u | 0x200u))) {
            void appkit_win_setshadow(void *, int);
            appkit_win_setshadow(w->nswin, 1);
        }
        CGSLOG(
            "[cgs] window %llu tags %08x %08x (-%08x %08x)\n", (u64)w->wid, w->tags[0], w->tags[1], t0, ld32(R(5) + 4));
    }
    R(3) = 0;
}

H(CGSSetHideOnDeact) {
    g_hide_on_deact = R(4) != 0;
    CGSLOG("[cgs] hide on deactivation: %d\n", g_hide_on_deact);
    R(3) = 0;
}

/* A mesh that covers part of the window shows only that part on 10.6 (a sheet sliding out under the title bar:
   its bottom strip, mapped to the top of the window it belongs to). Today's server carries the rest of the window
   along - the whole sheet rose over the toolbar. A mesh whose rows leave out the window's top or bottom gets a row
   more there: the left-out part squeezed to nothing on the mesh's own edge. PPCX_NO_WARPFILL=1: as before. */
static float *warp_fill(win_t *win, const float *m, int w, int *h) {
    static int off = -1;
    int top, bot, n = *h, k;
    float *o;
    if (off < 0) off = getenv("PPCX_NO_WARPFILL") != 0;
    if (off || !win || w <= 0 || n < 2) return 0;
    top = m[1] > 0.5f;
    bot = m[4 * (size_t)w * (size_t)(n - 1) + 1] < win->h - 0.5f;
    if (!top && !bot) return 0;
    if (!(o = malloc(sizeof(float) * 4 * (size_t)w * (size_t)(n + top + bot)))) return 0;
    memcpy(o + 4 * (size_t)w * (size_t)top, m, sizeof(float) * 4 * (size_t)w * (size_t)n);
    if (top)
        for (k = 0; k < w; k++) {
            memcpy(o + 4 * k, m + 4 * k, sizeof(float) * 4);
            o[4 * k + 1] = 0;
        }
    if (bot) {
        float *d = o + 4 * (size_t)w * (size_t)(n + top);
        const float *l = m + 4 * (size_t)w * (size_t)(n - 1);
        for (k = 0; k < w; k++) {
            memcpy(d + 4 * k, l + 4 * k, sizeof(float) * 4);
            d[4 * k + 1] = win->h;
        }
    }
    *h = n + top + bot;
    return o;
}

/* (cid, wid, w, h, CGPointWarp *mesh): a w x h grid of { local, global } points (32-bit floats) that places the
   window's contents on screen (Pages' and Keynote's open-from-template zoom). SkyLight takes the same 32-bit
   layout. (Unbridged, Pages' document window sat transparent where it ended and only the fade showed.) */
H(CGSSetWindowWarp) {
    NSKY(int, CGSSetWindowWarp, (u32, u32, int, int, const void *));
    int w = (int)R(5), h = (int)R(6), i;
    float *m;
    ga_t g = ga_of(R(7));
    if (!p_CGSSetWindowWarp) {
        R(3) = 0;
        return;
    }
    /* (no mesh: unwarped) */
    if (!g || w <= 0 || h <= 0 || w * h > 4096) {
        R(3) = (u32)p_CGSSetWindowWarp(cgs_cid(), R(4), 0, 0, 0);
        return;
    }
    if (!(m = malloc(sizeof(float) * 4 * (size_t)(w * h)))) {
        R(3) = 1000;
        return;
    }
    /* (SkyLight's mesh is still 32-bit floats: only the byte order changes) */
    for (i = 0; i < 4 * w * h; i++) {
        u32 b = ld32(g + 4 * (u32)i);
        memcpy(&m[i], &b, 4);
    }
    /* (debugging: PPCX_WARPPAUSE=secs holds the screen as it is before the first warp) */
    {
        static int paused;
        const char *ps = getenv("PPCX_WARPPAUSE");
        if (ps && !paused++) {
            fprintf(stderr, "[warp] pausing %ss before the first warp (window %llu)\n", ps, (u64)R(4));
            sleep((unsigned)atoi(ps));
        }
    }
    if (getenv("PPCX_WARPLOG")) { /* PPCX_WARPLOG=1: each mesh (local -> global points) */
        fprintf(stderr, "[warp] window %llu %dx%d:", (u64)R(4), w, h);
        for (i = 0; i < w * h; i++)
            fprintf(stderr, " (%g,%g->%g,%g)", m[4 * i], m[4 * i + 1], m[4 * i + 2], m[4 * i + 3]);
        fprintf(stderr, "\n");
    }
    /* (h: rows, with any added) */
    {
        float *f = warp_fill(win_find(ga_of(R(4))), m, w, &h);
        if (f) {
            free(m);
            m = f;
        }
    }
    R(3) = (u32)p_CGSSetWindowWarp(cgs_cid(), R(4), w, h, m);
    /* (its animation has started: warped, it can show) */
    {
        win_t *ww = win_find(ga_of(R(4)));
        if (ww && ww->animhide) animhide_end(ww);
    }
    if (getenv("PPCX_WARPLOG"))
        fprintf(stderr, "[warp] window %llu: %dx%d sent -> %d at %.3f\n", (u64)R(4), w, h, (int)R(3),
            CFAbsoluteTimeGetCurrent() + kCFAbsoluteTimeIntervalSince1970);
    free(m);
}

/* ---- window effects the window server still does: background blur (frosted sheets and panels), Core Image filters on
   a window, transitions (the cube and others over a window or the screen), a window's transform, lists of alphas and
   brightnesses. They had no handler (0, nothing seen). PPCX_NO_WINFX=1: as before. ---- */
static int winfx_on(void) {
    return !ENV_ONCE("PPCX_NO_WINFX");
}

static CFPropertyListRef fx_plist(cpu_t *c, ga_t g) {
    extern CFPropertyListRef svc_nplist(cpu_t *, ga_t);
    return g ? svc_nplist(c, g) : 0;
}

H(CGSSetWindowBackgroundBlurRadius) { /* (cid, wid, int radius) */
    NSKY(int, CGSSetWindowBackgroundBlurRadius, (u32, u32, int));
    R(3) = winfx_on() && p_CGSSetWindowBackgroundBlurRadius
               ? (u32)p_CGSSetWindowBackgroundBlurRadius(cgs_cid(), R(4), (int)R(5))
               : 0;
}

H(CGSNewCIFilterByName) { /* (cid, CFStringRef name, int *filter) */
    NSKY(int, CGSNewCIFilterByName, (u32, CFStringRef, u32 *));
    char n[256];
    CFStringRef s;
    u32 f = 0, e = 1001;
    if (R(5)) st32(R(5), 0);
    if (!winfx_on() || !p_CGSNewCIFilterByName) {
        R(3) = 0;
        return;
    }
    if (gcfstr(c, ga_of(R(4)), n, sizeof n) && (s = CFStringCreateWithCString(0, n, kCFStringEncodingUTF8))) {
        e = (u32)p_CGSNewCIFilterByName(cgs_cid(), s, &f);
        CFRelease(s);
        CGSLOG("[cgs] window filter %s -> %d, %u\n", n, (int)e, f);
    }
    if (R(5)) st32(R(5), f);
    R(3) = e;
}

H(CGSSetCIFilterValuesFromDictionary) { /* (cid, filter, CFDictionaryRef) */
    NSKY(int, CGSSetCIFilterValuesFromDictionary, (u32, u32, CFDictionaryRef));
    CFPropertyListRef d;
    if (!winfx_on() || !p_CGSSetCIFilterValuesFromDictionary) {
        R(3) = 0;
        return;
    }
    d = fx_plist(c, ga_of(R(5)));
    R(3) = d && CFGetTypeID(d) == CFDictionaryGetTypeID()
               ? (u32)p_CGSSetCIFilterValuesFromDictionary(cgs_cid(), R(4), (CFDictionaryRef)d)
               : 1001;
    if (d) CFRelease(d);
}

H(CGSAddWindowFilter) {
    NSKY(int, CGSAddWindowFilter, (u32, u32, u32, u32));
    R(3) = winfx_on() && p_CGSAddWindowFilter ? (u32)p_CGSAddWindowFilter(cgs_cid(), R(4), R(5), R(6)) : 0;
}

H(CGSRemoveWindowFilter) {
    NSKY(int, CGSRemoveWindowFilter, (u32, u32, u32));
    R(3) = winfx_on() && p_CGSRemoveWindowFilter ? (u32)p_CGSRemoveWindowFilter(cgs_cid(), R(4), R(5)) : 0;
}

H(CGSReleaseCIFilter) {
    NSKY(int, CGSReleaseCIFilter, (u32, u32));
    R(3) = winfx_on() && p_CGSReleaseCIFilter ? (u32)p_CGSReleaseCIFilter(cgs_cid(), R(4)) : 0;
}

/* (cid, const CGSTransitionSpec *, int *transition): { version, type, options, window, float *background } */
H(CGSNewTransition) {
    struct {
        u32 ver, type, opt, wid;
        float *bg;
    } sp;

    float bg[4];
    ga_t g = ga_of(R(4)), b;
    u32 t = 0;
    int i;
    NSKY(int, CGSNewTransition, (u32, const void *, u32 *));
    if (R(5)) st32(R(5), 0);
    if (!winfx_on() || !p_CGSNewTransition || !g) {
        R(3) = g ? 0 : 1001;
        return;
    }
    sp.ver = ld32(g);
    sp.type = ld32(g + 4);
    sp.opt = ld32(g + 8);
    sp.wid = ld32(g + 12);
    sp.bg = 0;
    b = ldp(g + 16);
    if (b && mem_mapped(b, 12)) {
        for (i = 0; i < 3; i++) {
            u32 v = ld32(b + 4 * (u32)i);
            memcpy(&bg[i], &v, 4);
        }
        bg[3] = 1;
        sp.bg = bg;
    }
    R(3) = (u32)p_CGSNewTransition(cgs_cid(), &sp, &t);
    CGSLOG("[cgs] transition type %u options %#x window %u -> %d, %u\n", sp.type, sp.opt, sp.wid, (int)R(3), t);
    if (R(5)) st32(R(5), t);
}

H(CGSInvokeTransition) { /* (cid, transition, float seconds) */
    NSKY(int, CGSInvokeTransition, (u32, u32, float));
    double d;
    memcpy(&d, &c->fpr[1], 8);
    R(3) = winfx_on() && p_CGSInvokeTransition ? (u32)p_CGSInvokeTransition(cgs_cid(), R(4), (float)d) : 0;
}

H(CGSReleaseTransition) {
    NSKY(int, CGSReleaseTransition, (u32, u32));
    R(3) = winfx_on() && p_CGSReleaseTransition ? (u32)p_CGSReleaseTransition(cgs_cid(), R(4)) : 0;
}

H(CGSSetWindowTransform) { /* (cid, wid, CGAffineTransform screen -> window) */
    NSKY(int, CGSSetWindowTransform, (u32, u32, CGAffineTransform));
    win_t *w = win_find(ga_of(R(4)));
    double v[6];
    int i;
    /* (a full-screen window: ours) */
    if (!winfx_on() || !p_CGSSetWindowTransform || (w && w->fs)) {
        R(3) = 0;
        return;
    }
    for (i = 0; i < 6; i++) v[i] = WSZ == 8 ? u2d(c->fpr[1 + i]) : cgf_reg(arg_w(c, 2 + i));
    R(3) = (u32)p_CGSSetWindowTransform(cgs_cid(), R(4), CGAffineTransformMake(v[0], v[1], v[2], v[3], v[4], v[5]));
}

H(CGSSetWindowListAlpha) { /* (cid, const wid[], count, float alpha, float seconds) */
    NSKY(int, CGSSetWindowListAlpha, (u32, const u32 *, int, float, float));
    u32 l[MAXWIN];
    int i, n = (int)R(5);
    double a, t;
    win_t *w;
    if (!winfx_on() || !p_CGSSetWindowListAlpha || !R(4) || n <= 0) {
        R(3) = 0;
        return;
    }
    if (n > MAXWIN) n = MAXWIN;
    memcpy(&a, &c->fpr[1], 8);
    memcpy(&t, &c->fpr[2], 8);
    for (i = 0; i < n; i++) {
        l[i] = ld32(R(4) + 4 * (u32)i);
        if ((w = win_find(l[i]))) {
            w->galpha = (float)a;
            w->galpha_set = 1;
        }
    }
    R(3) = (u32)p_CGSSetWindowListAlpha(cgs_cid(), l, n, (float)a, (float)t);
}

H(CGSSetWindowListBrightness) { /* (cid, const wid[], const float[], count) */
    NSKY(int, CGSSetWindowListBrightness, (u32, const u32 *, const float *, int));
    u32 l[MAXWIN];
    float b[MAXWIN];
    int i, n = (int)R(6);
    if (!winfx_on() || !p_CGSSetWindowListBrightness || !R(4) || !R(5) || n <= 0) {
        R(3) = 0;
        return;
    }
    if (n > MAXWIN) n = MAXWIN;
    for (i = 0; i < n; i++) {
        u32 v = ld32(R(5) + 4 * (u32)i);
        l[i] = ld32(R(4) + 4 * (u32)i);
        memcpy(&b[i], &v, 4);
    }
    R(3) = (u32)p_CGSSetWindowListBrightness(cgs_cid(), l, b, n);
}

/* a window kept out of screen shots and screen sharing (0), readable (1), or as usual (2): numbered as on 10.6 */
H(CGSSetWindowSharingState) {
    NSKY(int, CGSSetWindowSharingState, (u32, u32, int));
    R(3) = winfx_on() && p_CGSSetWindowSharingState ? (u32)p_CGSSetWindowSharingState(cgs_cid(), R(4), (int)R(5)) : 0;
}

H(CGSGetWindowSharingState) {
    NSKY(int, CGSGetWindowSharingState, (u32, u32, int *));
    int v = 2;
    if (!winfx_on() || !p_CGSGetWindowSharingState || p_CGSGetWindowSharingState(cgs_cid(), R(4), &v)) v = 2;
    if (R(5)) st32(R(5), (u32)v);
    R(3) = 0;
}

H(CGSSetWindowAlpha) {
    NSKY(int, CGSSetWindowAlpha, (u32, u32, float));
    double a;
    win_t *w = win_find(ga_of(R(4)));
    memcpy(&a, &c->fpr[1], 8);
    /* (kept transparent: the alpha comes with its end) */
    if (w) {
        w->galpha = (float)a;
        w->galpha_set = 1;
        if (w->animhide) {
            R(3) = 0;
            return;
        }
        if (w->nswin) {
            void appkit_win_setalpha(void *, float);
            appkit_win_setalpha(w->nswin, (float)a);
        }
    }
    R(3) = p_CGSSetWindowAlpha ? (u32)p_CGSSetWindowAlpha(cgs_cid(), R(4), (float)a) : 0;
}

H(CGSGetWindowAlpha) {
    NSKY(int, CGSGetWindowAlpha, (u32, u32, float *));
    float a = 1;
    if (!p_CGSGetWindowAlpha || p_CGSGetWindowAlpha(cgs_cid(), R(4), &a)) a = 1;
    if (R(5)) put_float(ga_of(R(5)), a);
    R(3) = 0;
}

H(CGSSetWindowEventMask) {
    NSKY(int, CGSSetWindowEventMask, (u32, u32, u32));
    R(3) = p_CGSSetWindowEventMask ? (u32)p_CGSSetWindowEventMask(cgs_cid(), R(4), R(5)) : 0;
}

H(CGSSetWindowTitle) { /* (cid, wid, CFStringRef guest) */
    NSKY(int, CGSSetWindowTitle, (u32, u32, CFStringRef));
    char t[1024];
    CFStringRef s;
    gcfstr(c, ga_of(R(5)), t, sizeof t);
    {
        win_t *w = win_find(ga_of(R(4)));
        if (w) snprintf(w->title, sizeof w->title, "%s", t);
    }
    s = CFStringCreateWithCString(0, t, kCFStringEncodingUTF8);
    {
        win_t *w = win_find(ga_of(R(4)));
        if (w && w->nswin && s) {
            void appkit_win_settitle(void *, CFStringRef);
            appkit_win_settitle(w->nswin, s);
        }
    }
    R(3) = (p_CGSSetWindowTitle && s) ? (u32)p_CGSSetWindowTitle(cgs_cid(), R(4), s) : 0;
    if (s) CFRelease(s);
}

H(CGSGetWindowTransform) { /* (cid, wid, CGAffineTransform *): global -> window */
    win_t *w = win_find(ga_of(R(4)));
    float t[6] = {1, 0, 0, 1, 0, 0};
    int i;
    if (w) {
        t[4] = -w->x;
        t[5] = -w->y;
    }
    for (i = 0; R(5) && i < 6; i++) stf(R(5) + WSZ * (u32)i, t[i]);
    R(3) = w ? 0 : 1000;
}

H(CGSCopyWindowColorSpace) { /* (cid, wid, CGColorSpaceRef *): a guest device RGB space */
    static u32 f;
    ga_t a[1] = {0}, cs = 0;
    if (!f) f = guest_sym("CoreGraphics", "_CGColorSpaceCreateDeviceRGB");
    if (f) cs = guest_call(c, f, 0, a);
    if (R(5)) stp(R(5), cs);
    R(3) = cs ? 0 : 1000;
}

/* (display, CGColorSpaceRef *): the display's colour space. 10.6 builds it from its own display table, empty here, and
   CGDisplayCopyColorSpace gave NULL (an app that colour-matches to the screen then crashes or skips it). Guest
   ColorSync names sRGB as the display profile (CMGetProfileByAVID) and windows reach the host as device RGB, so: sRGB.
   PPCX_NO_DISPCS: the old NULL. */
H(CGSCopyDisplayColorSpace) {
    static u32 f, fd, name;
    ga_t a[1] = {0}, cs = 0;
    if (!getenv("PPCX_NO_DISPCS")) {
        if (!f) {
            f = guest_sym("CoreGraphics", "_CGColorSpaceCreateWithName");
            fd = guest_sym("CoreGraphics", "_CGColorSpaceCreateDeviceRGB");
            name = guest_sym("CoreGraphics", "_kCGColorSpaceSRGB");
        }
        if (f && name && (a[0] = ldp(name))) cs = guest_call(c, f, 1, a);
        if (!cs && fd) cs = guest_call(c, fd, 0, a);
    }
    if (R(4)) stp(R(4), cs);
    R(3) = cs ? 0 : 1000;
}

/* (cid, wid, -1|0, 1, CGPoint *screen, CGPoint *local, wid *, cid *) */
H(CGSFindWindowAndOwner) {
    ga_t sp = ga_of(R(7)), lp = ga_of(R(8)), widp = ga_of(R(9)), ownp = ga_of(R(10)), found = 0,
         skip = (R(4) && (int)R(5) == -1) ? ga_of(R(4)) : 0;
    float gx = sp ? (float)ldf(sp) : 0, gy = sp ? (float)ldf(sp + WSZ) : 0, lx = 0, ly = 0;
    int best_lvl = -2147483647;
    unsigned long best = 0;
    int i;
    for (i = 0; i < MAXWIN; i++) { /* our windows, highest level then newest on top */
        win_t *w = &g_windows[i];
        if (w->wid && w->wid != skip && w->ordered && !w->app_hidden && !w->deact_hidden && gx >= w->x && gy >= w->y &&
            gx < w->x + w->w && gy < w->y + w->h && (w->level > best_lvl || (w->level == best_lvl && w->seq >= best))) {
            best_lvl = w->level;
            best = w->seq;
            found = w->wid;
            lx = gx - w->x;
            ly = gy - w->y;
        }
        if (w->wid && getenv("PPCX_FWLOG"))
            fprintf(stderr, "[fw] (%g,%g) w%llu ord%d lvl%d seq%lu %g,%g %gx%g\n", gx, gy, (u64)w->wid, w->ordered,
                w->level, w->seq, w->x, w->y, w->w, w->h);
    }
    if (getenv("PPCX_FWLOG")) fprintf(stderr, "[fw] -> %llu\n", (u64)found);
    if (lp) { put_point(lp, lx, ly); }
    if (widp) st32(widp, found);
    if (ownp) st32(ownp, found ? R(3) : 0);
    R(3) = 0;
}

H(CGSGetWindowMouseLocation) { /* (cid, wid, CGPoint *) window-relative */
    CGPoint p = mouse_now();
    win_t *w = win_find(ga_of(R(4)));
    if (w) {
        p.x -= w->x;
        p.y -= w->y;
    }
    if (R(5)) { put_point(ga_of(R(5)), (float)p.x, (float)p.y); }
    R(3) = 0;
}

/* ---- drawing ---- */
/* (cid, wid, CGRect *bounds, int *depth, void **base, int *rowBytes) */
H(CGSLockWindowBits) {
    win_t *w = win_find(ga_of(R(4)));
    if (!w) {
        R(3) = 1001;
        return;
    }
    if (R(5)) { put_rect(ga_of(R(5)), w->x, w->y, w->w, w->h); }
    if (R(6)) st32(R(6), 4); /* 32 bits per pixel (QD table) */
    if (WIN_SCALE(w) > 1) lowres_pull(w); /* QuickDraw draws at 1x: a 1x copy of a 2x window */
    if (R(7)) stp(R(7), WIN_SCALE(w) > 1 && w->lowres ? lowres_bits(w) : win_bits(w));
    if (R(8)) st32(R(8), (u32)g_rb);
    R(3) = 0;
}

/* (cid, wid): QuickDraw is done with a 2x window's 1x copy for now */
H(CGSUnlockWindowBits) {
    win_t *w = win_find(ga_of(R(4)));
    if (w && WIN_SCALE(w) > 1) lowres_push(w);
    R(3) = 0;
}

H(CGSLockWindowRectBits) {
    int a;
    for (a = 6; a <= 10; a++)
        if (c->gpr[a] && !(c->gpr[a] & 3)) {
            st32(c->gpr[a], 0);
            if (a >= 9) st32(c->gpr[a] + 4, 0);
        }
    R(3) = 1000;
}

/* no server backing store to hand out: fail with the outputs cleared */
H(CGSLockWindowBackingStore) {
    int a;
    for (a = 5; a <= 10; a++)
        if (c->gpr[a] && !(c->gpr[a] & 3) && c->gpr[a] > c->gpr[1] && c->gpr[a] - c->gpr[1] < 0x10000)
            st32(c->gpr[a], 0);
    R(3) = 1000;
}

/* The window's new pixels reach the screen when the main run loop next has a pass (Core Animation commits
   there). An app drawing frames in a loop of its own, with no event or window server call between them, kept
   the screen still: Build-a-lot 2's screen transitions (squares, slides, tiles), drawn and swapped in such a
   loop, showed only their last frame; Kid Pix's Start Over effects, drawn with QuickDraw and flushed, showed
   one frame in two seconds. A frame flushed (or read back from OpenGL) on the main thread gives the run loop
   its pass if it has had none for 20 ms. PPCX_NO_FLUSHPASS=1: as before. */
static void flush_pass(u32 wid) {
    extern double g_mainrl_last;
    extern void cgs_mainrl_drain(void);
    static int off = -1;
    g_mainrl_pending = 1;
    if (off < 0) off = getenv("PPCX_NO_FLUSHPASS") ? 1 : 0;
    /* (diagnostic) */
    if (ENV_ONCE("PPCX_FLUSHLOG"))
        fprintf(stderr, "[flush] window %u at %.3f, main thread %d, last run loop pass %.3f s ago\n", wid,
            CFAbsoluteTimeGetCurrent(), pthread_main_np(), CFAbsoluteTimeGetCurrent() - g_mainrl_last);
    if (!off && pthread_main_np() && CFAbsoluteTimeGetCurrent() - g_mainrl_last > 0.02) {
        g_nm_safe = 0;
        cgs_mainrl_drain();
    }
}

H(CGSFlushWindow) { /* (cid, wid, region) */
    win_t *w = win_find(ga_of(R(4)));
    if (w && ENV_ONCE("PPCX_FLUSHSUM") && w->store) { /* (diagnostic: a sum of the window's pixels at each flush) */
        const u32 *b = (const u32 *)GPTR(win_bits(w));
        u32 x, y, s = 0, ww = (u32)w->w, hh = (u32)w->h;
        if (hh > (u32)g_rows) hh = (u32)g_rows;
        if (ww > (u32)g_rb / 4) ww = (u32)g_rb / 4;
        for (y = 0; y < hh; y += 4)
            for (x = 0; x < ww; x += 4) s = s * 31 + b[(size_t)y * (g_rb / 4) + x];
        fprintf(
            stderr, "[flushsum] window %llu %ux%u at %.3f: %08x\n", (u64)R(4), ww, hh, CFAbsoluteTimeGetCurrent(), s);
    }
    if (w) {
        if (g_upd_depth > 0 && !ENV_ONCE("PPCX_NO_DEFERUPD"))
            w->upd_dirty = 1;
        else
            blit(w);
        flush_pass(R(4));
    }
    R(3) = 0;
}

/* (cid, wid, CFDictionaryRef) -> a guest bitmap context on the store */
H(CGWindowContextCreate) {
    static u32 fcs, fbc;
    static ga_t cs;
    win_t *w = win_find(ga_of(R(4)));
    ga_t a[7], ctx = 0;
    if (!fbc) {
        fcs = guest_sym("CoreGraphics", "_CGColorSpaceCreateDeviceRGB");
        fbc = guest_sym("CoreGraphics", "_CGBitmapContextCreate");
    }
    if (w && fbc && fcs) {
        if (!cs) cs = guest_call(c, fcs, 0, a);
        /* big-endian premultiplied ARGB */
        a[0] = w->store;
        a[1] = gint((u32)WIN_ROWBYTES(w) / 4);
        a[2] = gint((u32)WIN_ROWS(w));
        a[3] = 8;
        a[4] = gint((u32)WIN_ROWBYTES(w));
        a[5] = cs;
        a[6] = gint(0x4000 | 2);
        ctx = guest_call(c, fbc, 7, a);
        if (ctx && WIN_SCALE(w) > 1) retina_scale_ctm(c, ctx, WIN_SCALE(w)); /* user space in points */
        if (ctx) {
            if (w->ngctx < 8)
                w->gctx[w->ngctx++] = ctx;
            else {
                memmove(w->gctx, w->gctx + 1, 7 * sizeof w->gctx[0]);
                w->gctx[7] = ctx;
            }
        }
        CGSLOG("[cgs] CGWindowContextCreate(window %llu) -> guest bitmap context %08llx\n", (u64)w->wid, (u64)ctx);
    }
    R(3) = ctx;
}

static void upd_flush_deferred(void) {
    int i;
    for (i = 0; i < (int)(sizeof g_windows / sizeof g_windows[0]); i++) {
        win_t *w = &g_windows[i];
        if (w->wid && w->upd_dirty) {
            w->upd_dirty = 0;
            if (w->ordered) blit(w);
        }
    }
}

H(CGContextFlush) {
    win_t *w = win_by_ctx(ga_of(R(3)));
    if (w) {
        if (g_upd_depth > 0 && !ENV_ONCE("PPCX_NO_DEFERUPD"))
            w->upd_dirty = 1;
        else
            blit(w);
    }
}

/* (window context) -> CGImageRef of the window's pixels: ours are bitmap contexts on its store, which 10.6's
   own call refused ("CGWindowContextCreateImage: invalid context") */
H(CGWindowContextCreateImage) {
    static u32 fimg, fsub, frel;
    win_t *w = win_by_ctx(ga_of(R(3)));
    ga_t a[5], full, img = 0;
    if (!fimg) {
        fimg = guest_sym("CoreGraphics", "_CGBitmapContextCreateImage");
        fsub = guest_sym("CoreGraphics", "_CGImageCreateWithImageInRect");
        frel = guest_sym("CoreGraphics", "_CGImageRelease");
    }
    if (w && fimg && fsub && frel && (full = (a[0] = ga_of(R(3)), guest_call(c, fimg, 1, a)))) {
        int ww = (int)(w->w + 0.5f), wh = (int)(w->h + 0.5f);
        if (ww > g_rb / 4) ww = g_rb / 4;
        if (wh > g_rows) wh = g_rows;
        /* (pixels of the store) */
        {
            int sc = WIN_SCALE(w);
            double r[4] = {0, WIN_ROWS(w) - wh * sc, ww * sc, wh * sc};
            a[0] = full;
            img = guest_call_f(c, fsub, 5, a, 1, 4, r);
        }
        a[0] = full;
        guest_call(c, frel, 1, a);
        CGSLOG("[cgs] CGWindowContextCreateImage(window %llu, %dx%d) -> %08llx\n", (u64)w->wid, ww, wh, (u64)img);
    }
    R(3) = img;
}

H(CGSSetWindowOpaqueShape) { /* (cid, wid, region) */
    NSKY(int, CGSSetWindowOpaqueShape, (u32, u32, CFTypeRef));
    CGRect b;
    CFTypeRef nr;
    win_t *w = win_find(ga_of(R(4)));
    if (!gregion_bounds(c, ga_of(R(5)), &b)) b = CGRectZero;
    /* The opaque shape is kept here, not passed on: the window server filled it behind the contents on every
       flush (CGSWindowDrawOpaqueShapeBehindBufferContents, a third of a game's blit). The blit makes those
       pixels opaque itself (blit_locked). PPCX_OPAQUESHAPE=1: passed on, as before. */
    if (w) {
        w->oshape = b;
        w->has_oshape = 1;
    }
    CGSLOG("[cgs] opaque shape of window %llu: %.0f,%.0f %.0fx%.0f\n", (u64)R(4), b.origin.x, b.origin.y, b.size.width,
        b.size.height);
    if (w && !getenv("PPCX_OPAQUESHAPE")) {
        R(3) = 0;
        return;
    }
    nr = nregion(b);
    R(3) = p_CGSSetWindowOpaqueShape ? (u32)p_CGSSetWindowOpaqueShape(cgs_cid(), R(4), nr) : 0;
    if (nr) CFRelease(nr);
}

static void gregion_release(cpu_t *c, ga_t rgn) {
    static u32 f;
    ga_t a[1];
    if (!f) f = guest_sym("CoreGraphics", "_CGSReleaseRegion");
    if (f && rgn) {
        a[0] = rgn;
        guest_call(c, f, 1, a);
    }
}

H(CGSLockWindowVisibleRegion) { /* (cid, wid, CGSRegionRef *): window-local */
    win_t *w = win_find(ga_of(R(4)));
    ga_t out = ga_of(R(5));
    if (w && w->visrgn) gregion_release(c, w->visrgn);
    if (w) w->visrgn = gregion_new(c, CGRectMake(0, 0, w->w, w->h));
    if (out) stp(out, w ? w->visrgn : 0);
    R(3) = w ? 0 : 1001;
}

H(CGSUnlockWindowVisibleRegion) {
    win_t *w = win_find(ga_of(R(4)));
    if (w && w->visrgn) {
        gregion_release(c, w->visrgn);
        w->visrgn = 0;
    }
    R(3) = 0;
}

H(CGSWindowVisibleRegionSeed) {
    win_t *w = win_find(ga_of(R(4)));
    R(3) = w ? (u32)(w->w * 7 + w->h * 13 + w->ordered) + 1 : 1;
}

H(CGSGetWindowDirtyRegion) { /* (cid, wid, CGSRegionRef *): global */
    win_t *w = win_find(ga_of(R(4)));
    ga_t out = ga_of(R(5));
    CGRect b = (w && w->dirty) ? CGRectMake(w->x, w->y, w->w, w->h) : CGRectZero;
    stp(out, gregion_new(c, b));
    R(3) = 0;
}

H(CGSClearWindowDirtyRegion) {
    win_t *w = win_find(ga_of(R(4)));
    if (w) w->dirty = 0;
    R(3) = 0;
}

/* window lists for this app, from our table (newest first) */
static int win_list(u32 *out, int max, int onscreen, u32 gcid) {
    int idx[MAXWIN], k = 0, i, j;
    for (i = 0; i < MAXWIN; i++)
        if (g_windows[i].wid && (!onscreen || g_windows[i].ordered) &&
            (!gcid || !g_windows[i].gcid || g_windows[i].gcid == gcid))
            idx[k++] = i;
    for (i = 1; i < k; i++)
        for (j = i; j > 0 && g_windows[idx[j]].seq > g_windows[idx[j - 1]].seq; j--) {
            int t = idx[j];
            idx[j] = idx[j - 1];
            idx[j - 1] = t;
        }
    for (i = 0; out && i < k && i < max; i++) out[i] = g_windows[idx[i]].wid;
    return k;
}

H(CGSGetWindowCount) {
    if (R(5)) st32(R(5), (u32)win_list(0, 0, 0, R(4)));
    R(3) = 0;
}

H(CGSGetOnScreenWindowCount) {
    if (R(5)) st32(R(5), (u32)win_list(0, 0, 1, R(4)));
    R(3) = 0;
}

H(CGSGetWindowList) { /* (cid, target, max, int *list, int *n) */
    u32 l[MAXWIN];
    int k = win_list(l, MAXWIN, 0, R(4)), m = k < (int)R(5) ? k : (int)R(5), i;
    for (i = 0; i < m; i++) st32(R(6) + 4 * (u32)i, l[i]);
    if (R(7)) st32(R(7), (u32)(m > 0 ? m : 0));
    R(3) = 0;
}

H(CGSGetOnScreenWindowList) {
    /* (Classic raises all its windows in the order it reads here: with an order still on its way, it put the old one
       back, and the application chosen in the Dock stayed behind another one's window) */
    if (g_blue) {
        void appkit_win_order_wait(void);
        appkit_win_order_wait();
    }
    u32 l[MAXWIN];
    int k = win_list(l, MAXWIN, 1, R(4)), m = k < (int)R(5) ? k : (int)R(5), i;
    /* front to back, as 10.4's to 10.6's window servers list them (l is in the order of creation) */
    if (k > 1) {
        CFArrayRef z = CGWindowListCreate(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        CFIndex q, nz = z ? CFArrayGetCount(z) : 0;
        int at = 0, h;
        for (q = 0; q < nz && at < k; q++) {
            u32 id = (u32)(uintptr_t)CFArrayGetValueAtIndex(z, q);
            for (h = at; h < k && l[h] != id; h++);
            if (h < k) {
                memmove(l + at + 1, l + at, (size_t)(h - at) * sizeof *l);
                l[at++] = id;
            }
        }
        if (z) CFRelease(z);
    }
    for (i = 0; i < m; i++) st32(R(6) + 4 * (u32)i, l[i]);
    if (R(7)) st32(R(7), (u32)(m > 0 ? m : 0));
    R(3) = 0;
}

H(CGSGetWorkspaceWindowCountWithOptionsAndTags) {
    if (R(10)) st32(R(10), (u32)win_list(0, 0, 0, 0));
    R(3) = 0;
}

H(CGSGetWorkspaceWindowListWithOptionsAndTags) { /* (cid, ws, options, max, int *list, int *n, ...) */
    u32 l[MAXWIN];
    int k = win_list(l, MAXWIN, 0, 0), m = k < (int)R(6) ? k : (int)R(6), i;
    for (i = 0; i < m; i++) st32(R(7) + 4 * (u32)i, l[i]);
    if (R(8)) st32(R(8), (u32)(m > 0 ? m : 0));
    R(3) = 0;
}

/* the menu bar: kept on screen at the main menu level (the 10.6 server did that) */
H(CGSRegisterMenuBarWindow) {
    NSKY(int, CGSSetWindowLevel, (u32, u32, int));
    win_t *w = win_find(ga_of(R(4)));
    g_menubar_wid = ga_of(R(4));
    /* AppKit's bar shows the titles (mb_publish); the window stays off screen */
    if (mb_native()) {
        NSKY(int, CGSOrderWindow, (u32, u32, int, u32));
        if (w && w->nswin) {
            void appkit_win_order(void *, int, u32);
            appkit_win_order(w->nswin, 0, 0);
        } else if (p_CGSOrderWindow)
            p_CGSOrderWindow(cgs_cid(), R(4), 0, 0);
        if (w) w->ordered = 1;
        g_mb_dirty = 1;
        CGSLOG("[cgs] menu bar window %llu registered: titles through the host's AppKit\n", (u64)R(4));
        R(3) = 0;
        return;
    }
    if (w && w->nswin) {
        void appkit_win_setlevel(void *, int);
        appkit_win_setlevel(w->nswin, 24);
    }
    if (p_CGSSetWindowLevel) p_CGSSetWindowLevel(cgs_cid(), R(4), 24);
    if (w) {
        w->level = 24;
        if (!w->flushes) blit(w);
    }
    order_window(ga_of(R(4)), 1, 0);
    R(3) = 0;
}

static u32 g_ui_mode, g_ui_opts;

H(GetSystemUIMode) {
    if (R(3)) st32(R(3), g_ui_mode);
    if (R(4)) st32(R(4), g_ui_opts);
}

H(SetSystemUIMode) {
    void appkit_set_ui_mode(u32, u32);
    g_ui_mode = R(3);
    g_ui_opts = R(4);
    appkit_set_ui_mode(g_ui_mode, g_ui_opts);
    if (g_blue) {
        void appkit_notch_refresh(void);
        appkit_notch_refresh();
    }
    R(3) = 0;
}

/* cursors: the system's, by number */
/* (CGSSetSystemDefinedCursor[WithSeed]: below, with the numbers mapped) */
#define CURSOR0(nm)                                 \
    H(nm) {                                         \
        NSKY(int, nm, (u32));                       \
        R(3) = p_##nm ? (u32)p_##nm(cgs_cid()) : 0; \
    }
CURSOR0(CGSHideCursor)
CURSOR0(CGSShowCursor)
CURSOR0(CGSObscureCursor)
CURSOR0(CGSRevealCursor)
/* a cursor from pixels (QuickDraw's SetCursor, color cursors): (cid, data, rowBytes, data2, rowBytes2, 0, 0, CGSize
   size, CGPoint hotSpot, bitsPerPixel, samplesPerPixel, bitsPerSample, int *seed) - big-endian premultiplied ARGB;
   an NSCursor (appkit.c). The second plane (its double-size image, when there is one) is not used.
   PPCX_NO_DATACURSOR=1: ignored. */
void appkit_set_cursor_argb(const unsigned char *argb, int w, int h, int rowbytes, double hx, double hy);
void appkit_set_cursor_named(const char *sel);
static u32 g_curseed = 100;

/* an image set as this app's cursor: registered with the window server under a name of ours
   (CGSRegisterCursorWithImages, CGSSetRegisteredCursor); 0 if done */
static int cursor_register_set(CGImageRef im, double w, double h, double hx, double hy) {
    NSKY(int, CGSRegisterCursorWithImages,
        (u32, const char *, bool, bool, CGSize, CGPoint, unsigned long, double, CFArrayRef, int *));
    NSKY(int, CGSSetRegisteredCursor, (u32, const char *, int *));
    char nm[64];
    int seed = 0, e1, e2;
    CFArrayRef arr;
    if (!im || !p_CGSRegisterCursorWithImages || !p_CGSSetRegisteredCursor || getenv("PPCX_NSCURSOR")) return -1;
    arr = CFArrayCreate(0, (const void **)&im, 1, &kCFTypeArrayCallBacks);
    snprintf(nm, sizeof nm, "com.behistun.ppcx.cursor.%d.%u", (int)getpid(), ++g_curseed);
    e1 = p_CGSRegisterCursorWithImages(
        cgs_cid(), nm, false, true, CGSizeMake(w, h), CGPointMake(hx, hy), 1, 0, arr, &seed);
    e2 = e1 ? -1 : p_CGSSetRegisteredCursor(cgs_cid(), nm, &seed);
    CGSLOG("[cursor] registered %s: %d, set %d\n", nm, e1, e2);
    CFRelease(arr);
    return e1 || e2 ? -1 : 0;
}

/* The program's own cursor picture: made a native cursor, at double resolution where there is such a picture. */
H(CGSSetCursorFromPremultipliedDataWithSeed) {
    u32 i;
    ga_t a[16];
    int w, h, rb;
    double hx, hy;
    CGPoint sz = arg_point(c, 7), hot = arg_point(c, 9);
    for (i = 0; i < 16; i++) a[i] = ga_of(arg_w(c, (int)i));
    CGSLOG("[cursor] from data: %llx %llx %llx %llx %llx %llx %llx %llx | %llx %llx %llx %llx %llx %llx %llx %llx\n",
        (u64)a[0], (u64)a[1], (u64)a[2], (u64)a[3], (u64)a[4], (u64)a[5], (u64)a[6], (u64)a[7], (u64)a[8], (u64)a[9],
        (u64)a[10], (u64)a[11], (u64)a[12], (u64)a[13], (u64)a[14], (u64)a[15]);
    w = (int)sz.x;
    h = (int)sz.y;
    hx = hot.x;
    hy = hot.y;
    rb = (int)a[2];
    if (getenv("PPCX_CURSORDUMP")) { /* both planes, a pixel as AARRGGBB */
        int y, x, pl;
        for (pl = 0; pl < 2; pl++) {
            ga_t b = pl ? a[3] : a[1];
            u32 r = pl ? a[4] : a[2];
            if (!b || !mem_mapped(b, r * (u32)h)) continue;
            fprintf(stderr, "[cursor] plane %d:\n", pl);
            for (y = 0; y < h && y < 32; y++) {
                for (x = 0; x < w && x < 32; x++) fprintf(stderr, "%08x ", ld32(b + (u32)y * r + 4 * (u32)x));
                fprintf(stderr, "\n");
            }
        }
    }
    if (!getenv("PPCX_NO_DATACURSOR") && a[1] && a[11] == 32 && w > 0 && h > 0 && w <= 512 && h <= 512 && rb >= w * 4 &&
        mem_mapped(a[1], (u32)(rb * h))) {
        /* registered with the window server under a name of ours and set; else an NSCursor */
        int ok = 0;
        u8 *px = malloc((size_t)rb * (size_t)h);
        if (!px) {
            R(3) = 0;
            return;
        }
        memcpy(px, GPTR(a[1]), (size_t)rb * (size_t)h);
        if (!getenv("PPCX_NO_CURSORINVERT")) {
            /* A QuickDraw cursor's inverting pixels (data 1, mask 0: classic I-beams) come as alpha 0 with white
               color, which 10.6's window server drew by inverting the screen. Today's draws them as nothing (or
               additive light): they become black, with a white outline where they meet transparent pixels, so
               they show on any background. */
            /* 1 inverting, 2 outline (cursors up to 64x64) */
            int x, y, any = 0;
            u8 mk[64 * 64];
            u8 *m = w * h <= (int)sizeof mk ? mk : 0;
            if (m) {
                memset(m, 0, (size_t)(w * h));
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        u8 *q = px + y * rb + 4 * x;
                        if (!q[0] && (q[1] | q[2] | q[3])) {
                            m[y * w + x] = 1;
                            any = 1;
                        }
                    }
            }
            if (any) {
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        int dx, dy;
                        if (m[y * w + x] != 1) continue;
                        for (dy = -1; dy <= 1; dy++)
                            for (dx = -1; dx <= 1; dx++) {
                                int nx = x + dx, ny = y + dy;
                                u8 *o2;
                                if (nx < 0 || ny < 0 || nx >= w || ny >= h || m[ny * w + nx]) continue;
                                o2 = px + ny * rb + 4 * nx;
                                if (!o2[0] && !o2[1] && !o2[2] && !o2[3]) m[ny * w + nx] = 2;
                            }
                    }
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        u8 *q = px + y * rb + 4 * x;
                        if (m[y * w + x] == 1) {
                            q[0] = 0xff;
                            q[1] = q[2] = q[3] = 0;
                        } else if (m[y * w + x] == 2) {
                            q[0] = q[1] = q[2] = q[3] = 0xff;
                        }
                    }
            }
        }
        {
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CFDataRef d = CFDataCreate(0, px, (CFIndex)rb * h);
            CGDataProviderRef dp = CGDataProviderCreateWithCFData(d);
            CGImageRef im = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)rb, cs,
                kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedFirst, dp, 0, 0, kCGRenderingIntentDefault);
            ok = im && !cursor_register_set(im, w, h, hx, hy);
            if (im) CGImageRelease(im);
            CGDataProviderRelease(dp);
            CFRelease(d);
            CGColorSpaceRelease(cs);
        }
        if (!ok) appkit_set_cursor_argb(px, w, h, rb, hx, hy);
        free(px);
    }
    if (a[14] && mem_mapped(a[14], 4)) st32(a[14], ++g_curseed);
    R(3) = 0;
}

/* a cursor registered by name (HIToolbox's theme cursors: SetThemeCursor) - (cid, const char *name, int *seed): the
   matching NSCursor where there is one, else the arrow */
H(CGSSetRegisteredCursor) {
    char nm[128] = "";
    const char *sel = "arrowCursor";
    ga_t p = ga_of(R(4));
    if (p && mem_mapped(p, 1)) {
        mem_copyin(nm, p, sizeof nm - 1);
        nm[sizeof nm - 1] = 0;
    }
    CGSLOG("[cursor] registered \"%s\"\n", nm);
    if (!strncmp(nm, "com.apple.cursor.", 17)) { /* 10.6's numbers (SetThemeCursor: tests/ppc/curs2) */
        switch (atoi(nm + 17)) {
        case 5: sel = "dragCopyCursor"; break;
        case 2: sel = "dragLinkCursor"; break;
        case 24: sel = "contextualMenuCursor"; break;
        case 20: sel = "crosshairCursor"; break;
        case 11: sel = "closedHandCursor"; break;
        case 12: sel = "openHandCursor"; break;
        case 13: sel = "pointingHandCursor"; break;
        case 17: sel = "resizeLeftCursor"; break;
        case 18: sel = "resizeRightCursor"; break;
        case 19: sel = "resizeLeftRightCursor"; break;
        case 3: sel = "operationNotAllowedCursor"; break;
        case 21: sel = "resizeUpCursor"; break;
        case 22: sel = "resizeDownCursor"; break;
        case 23: sel = "resizeUpDownCursor"; break;
        case 25: sel = "disappearingItemCursor"; break;
        }
    } else if (strstr(nm, "IBeam") || strstr(nm, "ibeam"))
        sel = "IBeamCursor";
    else if (strstr(nm, "Cross") || strstr(nm, "cross"))
        sel = "crosshairCursor";
    else if (strstr(nm, "ClosedHand") || strstr(nm, "closedhand"))
        sel = "closedHandCursor";
    else if (strstr(nm, "OpenHand") || strstr(nm, "openhand"))
        sel = "openHandCursor";
    else if (strstr(nm, "Pointing") || strstr(nm, "pointing"))
        sel = "pointingHandCursor";
    else if (strstr(nm, "Copy") || strstr(nm, "copy"))
        sel = "dragCopyCursor";
    else if (strstr(nm, "Alias") || strstr(nm, "alias"))
        sel = "dragLinkCursor";
    else if (strstr(nm, "NotAllowed") || strstr(nm, "notallowed") || strstr(nm, "Poof"))
        sel = "operationNotAllowedCursor";
    else if (strstr(nm, "ResizeLeftRight") || strstr(nm, "resizeleftright"))
        sel = "resizeLeftRightCursor";
    else if (strstr(nm, "ResizeLeft"))
        sel = "resizeLeftCursor";
    else if (strstr(nm, "ResizeRight"))
        sel = "resizeRightCursor";
    else if (strstr(nm, "ResizeUpDown"))
        sel = "resizeUpDownCursor";
    else if (strstr(nm, "ResizeUp"))
        sel = "resizeUpCursor";
    else if (strstr(nm, "ResizeDown"))
        sel = "resizeDownCursor";
    else if (strstr(nm, "Contextual"))
        sel = "contextualMenuCursor";
    { /* the window server still knows 10.6's names (com.apple.cursor.N); else the NSCursor nearest */
        NSKY(int, CGSSetRegisteredCursor, (u32, const char *, int *));
        int seed = 0, e = -1;
        if (nm[0] && p_CGSSetRegisteredCursor && !getenv("PPCX_NSCURSOR"))
            e = p_CGSSetRegisteredCursor(cgs_cid(), nm, &seed);
        CGSLOG("[cursor] native set \"%s\": %d\n", nm, e);
        if (e && !getenv("PPCX_NO_DATACURSOR")) { /* the NSCursor's image, registered as ours; else NSCursor -set */
            CGImageRef appkit_cursor_image(const char *sel, double *hx, double *hy);
            double hx = 0, hy = 0;
            CGImageRef im = appkit_cursor_image(sel, &hx, &hy);
            if (!im || cursor_register_set(im, (double)CGImageGetWidth(im), (double)CGImageGetHeight(im), hx, hy))
                appkit_set_cursor_named(sel);
            if (im) CGImageRelease(im);
        }
    }
    if (R(5) && mem_mapped(R(5), 4)) st32(R(5), ++g_curseed);
    R(3) = 0;
}

/* QuickDraw's named pixmap cursors (Zoo Tycoon 2's own cursors, its hidden one "Xlib.blank.cursor"):
   QDRegisterNamedPixMapCursor(PixMapHandle image, PixMapHandle mask, Point hotSpot, const char *name) and
   QDSetNamedPixMapCursor(const char *name). 10.6's registered them with its window server by name; the name reached
   today's as unknown (1007), and the arrow showed instead of the game's cursor - also where it hides the cursor.
   Here a 32-bit image (and a 1- or 8-bit mask, else its alpha) is made a CGImage, kept by name, and registered and set
   as ours when the name is set. PPCX_NO_QDCURSOR=1: the guest's own. */
#define QDC_MAX 64

static struct {
    char name[128];
    CGImageRef im;
    int w, h;
    double hx, hy;
} g_qd_cursors[QDC_MAX];

static pthread_mutex_t g_qdc_mu = PTHREAD_MUTEX_INITIALIZER;

int qdcursor_on(void) {
    return !getenv("PPCX_NO_QDCURSOR");
}

void hook_skip(ga_t);

/* A QuickDraw color cursor's pixel map and mask (handles in guest memory) as a CGImage; *ow, *oh: its size. 0 when
   it isn't 32 bits deep. */
static CGImageRef qdc_image(ga_t pixh, ga_t maskh, int *ow, int *oh) {
    u32 pm, mm = 0, base, rb, mbase = 0, mrb = 0, x, y;
    int w, h, ps, mps = 0;
    u8 *buf;
    CGImageRef im;
    if (!pixh || !mem_mapped(pixh, 4) || !(pm = ld32(pixh)) || !mem_mapped(pm, 50)) return 0;
    base = ld32(pm);
    rb = ld16(pm + 4) & 0x3fff;
    ps = (int)ld16(pm + 32);
    h = (int)(short)ld16(pm + 10) - (int)(short)ld16(pm + 6);
    w = (int)(short)ld16(pm + 12) - (int)(short)ld16(pm + 8);
    if (ps != 32 || w <= 0 || h <= 0 || w > 256 || h > 256 || rb < (u32)w * 4 || !mem_mapped(base, rb * (u32)h))
        return 0;
    if (maskh && mem_mapped(maskh, 4) && (mm = ld32(maskh)) && mem_mapped(mm, 50)) {
        mbase = ld32(mm);
        mrb = ld16(mm + 4) & 0x3fff;
        mps = (int)ld16(mm + 32);
        if (mps == 0) mps = 1; /* (a BitMap: no pixelSize) */
        if ((mps != 1 && mps != 8) || !mem_mapped(mbase, mrb * (u32)h)) mps = 0;
    }
    if (!(buf = malloc((size_t)w * h * 4))) return 0;
    for (y = 0; y < (u32)h; y++)
        for (x = 0; x < (u32)w; x++) {
            const u8 *sp = (const u8 *)GPTR(base + y * rb + x * 4);
            u8 *d = buf + ((size_t)y * w + x) * 4;
            u32 a = sp[0];
            if (mps == 1)
                a = (ld8(mbase + y * mrb + x / 8) >> (7 - (x & 7))) & 1 ? 255 : 0;
            else if (mps == 8)
                a = ld8(mbase + y * mrb + x);
            /* premultiplied ARGB */
            d[0] = (u8)a;
            d[1] = (u8)(sp[1] * a / 255);
            d[2] = (u8)(sp[2] * a / 255);
            d[3] = (u8)(sp[3] * a / 255);
        }
    {
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CFDataRef dd = CFDataCreate(0, buf, (CFIndex)w * h * 4);
        CGDataProviderRef dp = CGDataProviderCreateWithCFData(dd);
        im = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs,
            kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedFirst, dp, 0, 0, kCGRenderingIntentDefault);
        CGDataProviderRelease(dp);
        CFRelease(dd);
        CGColorSpaceRelease(cs);
    }
    free(buf);
    *ow = w;
    *oh = h;
    return im;
}

/* (PixMapHandle image, PixMapHandle mask, Point hotSpot (v, h), const char *name) */
void qd_fix_registercursor(cpu_t *c) {
    char nm[128] = "";
    int w = 0, h = 0, k, slot = -1;
    CGImageRef im;
    if (!c->gpr[6] || !mem_mapped(c->gpr[6], 1)) return;
    mem_copyin(nm, c->gpr[6], sizeof nm - 1);
    nm[sizeof nm - 1] = 0;
    if (!(im = qdc_image(ga_of(c->gpr[3]), ga_of(c->gpr[4]), &w, &h))) {
        CGSLOG("[cursor] QD named cursor \"%s\": not a 32-bit image, the guest's\n", nm);
        return;
    }
    pthread_mutex_lock(&g_qdc_mu);
    for (k = 0; k < QDC_MAX; k++) {
        if (!strcmp(g_qd_cursors[k].name, nm)) {
            slot = k;
            break;
        }
        if (slot < 0 && !g_qd_cursors[k].name[0]) slot = k;
    }
    if (slot >= 0) {
        if (g_qd_cursors[slot].im) CGImageRelease(g_qd_cursors[slot].im);
        snprintf(g_qd_cursors[slot].name, sizeof g_qd_cursors[slot].name, "%s", nm);
        g_qd_cursors[slot].im = im;
        g_qd_cursors[slot].w = w;
        g_qd_cursors[slot].h = h;
        g_qd_cursors[slot].hy = (double)(short)(c->gpr[5] >> 16);
        g_qd_cursors[slot].hx = (double)(short)(c->gpr[5] & 0xffff);
        im = 0;
    }
    pthread_mutex_unlock(&g_qdc_mu);
    if (im) CGImageRelease(im);
    CGSLOG("[cursor] QD named cursor \"%s\" %dx%d, hot spot %d,%d\n", nm, w, h, (int)(short)(c->gpr[5] & 0xffff),
        (int)(short)(c->gpr[5] >> 16));
    hook_skip(0);
}

void qd_fix_setcursor(cpu_t *c) { /* (const char *name) */
    char nm[128] = "";
    int k, done = 0;
    if (!c->gpr[3] || !mem_mapped(c->gpr[3], 1)) return;
    mem_copyin(nm, c->gpr[3], sizeof nm - 1);
    nm[sizeof nm - 1] = 0;
    pthread_mutex_lock(&g_qdc_mu);
    for (k = 0; k < QDC_MAX; k++)
        if (g_qd_cursors[k].im && !strcmp(g_qd_cursors[k].name, nm)) {
            done = !cursor_register_set(
                g_qd_cursors[k].im, g_qd_cursors[k].w, g_qd_cursors[k].h, g_qd_cursors[k].hx, g_qd_cursors[k].hy);
            break;
        }
    pthread_mutex_unlock(&g_qdc_mu);
    CGSLOG("[cursor] QD set named cursor \"%s\": %s\n", nm, done ? "set" : "not ours");
    if (done) hook_skip(0);
}

/* (cid, display, bool *): every Mac's window server draws the cursor in hardware here. Unanswered (0), Zoo Tycoon 2
   took its cursors to be drawn by itself. PPCX_NO_HWCURSOR=1: no. */
H(CGSSystemSupportsHardwareCursor) {
    if (R(5) && mem_mapped(R(5), 4)) st32(R(5), getenv("PPCX_NO_HWCURSOR") ? 0 : 1);
    R(3) = 0;
}

/* ---- tracking rects (NSView addTrackingRect:, NSTrackingArea): 10.6's window server sent the app mouse-entered and
   -exited events for the rects it registered; today's knows nothing of them (the calls were answered "done"), so no
   view ever heard the pointer come in: Keynote's and Pages' theme chooser did not show a theme's other slides as the
   pointer moved over it. Kept here per window (window coordinates, top-left origin, as AppKit gives them) and checked
   at each mouse event the pump takes: crossing a rect queues an entered / exited event before it, with the rect's tag
   and user data. Cursor rects (tag -1) are left out. PPCX_NO_TRACKRECTS=1: as before. ---- */
#define TRK_MAX 2048

typedef struct {
    ga_t wid;
    u32 ud;
    int tag, in;
    float x, y, w, h;
} trk_t;

static trk_t g_tracking_rects[TRK_MAX];
static int g_ntracking_rects;
static pthread_mutex_t g_trk_mu = PTHREAD_MUTEX_INITIALIZER;

static int trk_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_TRACKRECTS");
    return v;
}

#define TRKLOG(...)                                       \
    do {                                                  \
        static int tl = -1;                               \
        if (tl < 0) tl = getenv("PPCX_TRACKLOG") ? 1 : 0; \
        if (tl) fprintf(stderr, __VA_ARGS__);             \
    } while (0)

static void trk_add(ga_t wid, int tag, u32 ud, float x, float y, float w, float h, int in) {
    int i, k = -1;
    if (tag == -1 || !trk_on()) return;
    pthread_mutex_lock(&g_trk_mu);
    for (i = 0; i < g_ntracking_rects; i++)
        if (g_tracking_rects[i].wid == wid && g_tracking_rects[i].tag == tag && g_tracking_rects[i].ud == ud) {
            k = i;
            break;
        }
    if (k < 0 && g_ntracking_rects < TRK_MAX) k = g_ntracking_rects++;
    if (k >= 0) {
        g_tracking_rects[k].wid = wid;
        g_tracking_rects[k].tag = tag;
        g_tracking_rects[k].ud = ud;
        g_tracking_rects[k].x = x;
        g_tracking_rects[k].y = y;
        g_tracking_rects[k].w = w;
        g_tracking_rects[k].h = h;
        g_tracking_rects[k].in = in;
    }
    pthread_mutex_unlock(&g_trk_mu);
    TRKLOG("[track] window %llu: rect %d (user data %08x) %.0f,%.0f %.0fx%.0f%s\n", (u64)wid, tag, ud, x, y, w, h,
        in ? " (inside)" : "");
}

static void trk_remove(ga_t wid, int tag, int all) {
    int i;
    pthread_mutex_lock(&g_trk_mu);
    for (i = 0; i < g_ntracking_rects;)
        if (g_tracking_rects[i].wid == wid && (all || g_tracking_rects[i].tag == tag))
            g_tracking_rects[i] = g_tracking_rects[--g_ntracking_rects];
        else
            i++;
    pthread_mutex_unlock(&g_trk_mu);
}

/* (cid, wid, CGRect (four float words r5-r8), int tag (AppKit's, as it returns it), Boolean inside, userData) */
H(CGSAddTrackingRect) {
    CGRect r = arg_rect(c, 2, 1);
    trk_add(ga_of(R(4)), (int)R(9), (u32)arg_w(c, 8), (float)r.origin.x, (float)r.origin.y, (float)r.size.width,
        (float)r.size.height, (R(10) & 0xff) != 0);
    R(3) = 0;
}

/* (cid, wid, CGSRegionRef *shapes, int *tags (out), Boolean *inside, void **userData, int n) */
H(CGSAddTrackingAreas) {
    static int next = 0x7000; /* (the tags out: the server's, unique in the connection) */
    u32 i, n = R(9);
    CGRect b;
    for (i = 0; i < n && i < 4096; i++) {
        ga_t rg = mem_mapped(R(5) + WSZ * i, WSZ) ? ldp(R(5) + WSZ * i) : 0;
        int tag = __sync_add_and_fetch(&next, 1);
        if (R(6) && mem_mapped(R(6) + 4 * i, 4)) st32(R(6) + 4 * i, (u32)tag);
        if (!rg || !gregion_bounds(c, rg, &b)) continue;
        trk_add(ga_of(R(4)), tag, R(8) ? ldp(R(8) + WSZ * i) : 0, (float)b.origin.x, (float)b.origin.y,
            (float)b.size.width, (float)b.size.height, R(7) ? ld8(R(7) + i) != 0 : 0);
    }
    R(3) = 0;
}

H(CGSSetTrackingAreaRect) { /* (cid, wid, tag, CGRect (r6-r9), ...) */
    int i;
    CGRect r = arg_rect(c, 3, 1);
    pthread_mutex_lock(&g_trk_mu);
    for (i = 0; i < g_ntracking_rects; i++)
        if (g_tracking_rects[i].wid == ga_of(R(4)) && g_tracking_rects[i].tag == (int)R(5)) {
            g_tracking_rects[i].x = (float)r.origin.x;
            g_tracking_rects[i].y = (float)r.origin.y;
            g_tracking_rects[i].w = (float)r.size.width;
            g_tracking_rects[i].h = (float)r.size.height;
        }
    pthread_mutex_unlock(&g_trk_mu);
    R(3) = 0;
}

H(CGSRemoveTrackingArea) {
    trk_remove(ga_of(R(4)), (int)R(5), 0);
    R(3) = 0;
}

H(CGSRemoveTrackingAreas) {
    u32 i;
    for (i = 0; i < R(6) && i < 4096; i++)
        if (mem_mapped(R(5) + 4 * i, 4)) trk_remove(ga_of(R(4)), (int)ld32(R(5) + 4 * i), 0);
    R(3) = 0;
}

H(CGSRemoveAllTrackingAreas) {
    trk_remove(ga_of(R(4)), 0, 1);
    R(3) = 0;
}

/* the pump (host thread): a mouse event at global point p - entered / exited events for the rects it crossed, queued
   before it (type 8 / 9, the rect's window in field 51, tag and user data in fields 83 / 84) */
static void ev_enqueue(CGEventRef e);

/* Compares the pointer's place p with the tracking rectangles the guest set and queues the events for those entered
   or left. */
static void trk_check(CGPoint p) {
    int i, n = 0;

    struct {
        u32 wid, ud;
        int tag, type;
    } ev[32];

    if (!g_ntracking_rects || p.x != p.x || p.y != p.y) return;
    {
        static int tv = -1;
        if (tv < 0) tv = getenv("PPCX_TRACKLOG") && atoi(getenv("PPCX_TRACKLOG")) > 1;
        if (tv) {
            int j;
            fprintf(stderr, "[track] check %.0f,%.0f: %d rects\n", p.x, p.y, g_ntracking_rects);
            for (j = 0; j < g_ntracking_rects; j++) {
                win_t *w = win_find(g_tracking_rects[j].wid);
                fprintf(stderr, "[track]   %llu (%s at %.0f,%.0f): %.0f,%.0f %.0fx%.0f\n",
                    (u64)(g_tracking_rects[j].wid), w ? (w->ordered ? "ordered" : "not ordered") : "none",
                    w ? (double)w->x : -1., w ? (double)w->y : -1., g_tracking_rects[j].x, g_tracking_rects[j].y,
                    g_tracking_rects[j].w, g_tracking_rects[j].h);
            }
        }
    }
    pthread_mutex_lock(&g_trk_mu);
    for (i = 0; i < g_ntracking_rects && n < 32; i++) {
        trk_t *t = &g_tracking_rects[i];
        win_t *w = win_find(t->wid);
        float lx, ly;
        int in;
        if (!w || !w->ordered) {
            if (t->in) {
                t->in = 0;
                ev[n].wid = t->wid;
                ev[n].ud = t->ud;
                ev[n].tag = t->tag;
                ev[n++].type = 9;
            }
            continue;
        }
        lx = (float)p.x - w->x;
        ly = (float)p.y - w->y;
        in = lx >= t->x && lx < t->x + t->w && ly >= t->y && ly < t->y + t->h;
        if (in != t->in) {
            t->in = in;
            ev[n].wid = t->wid;
            ev[n].ud = t->ud;
            ev[n].tag = t->tag;
            ev[n++].type = in ? 8 : 9;
        }
    }
    pthread_mutex_unlock(&g_trk_mu);
    /* (exits first, then entries) */
    for (i = 0; i < 2; i++) {
        int k;
        for (k = 0; k < n; k++)
            if (ev[k].type == (i ? 8 : 9)) {
                CGEventRef e = CGEventCreate(0);
                if (!e) continue;
                CGEventSetType(e, (CGEventType)ev[k].type);
                CGEventSetLocation(e, p);
                /* (83 / 84 do not hold on these types) */
                CGEventSetIntegerValueField(e, 51, ev[k].wid);
                CGEventSetIntegerValueField(
                    e, kCGEventSourceUserData, (int64_t)(((u64)(u32)ev[k].tag << 32) | ev[k].ud));
                ev_enqueue(e);
                TRKLOG("[track] %s rect %d of window %u at %.0f,%.0f\n", ev[k].type == 8 ? "entered" : "exited",
                    ev[k].tag, ev[k].wid, p.x, p.y);
            }
    }
}

/* 10.6's system-defined cursors: 0 arrow, 1 I-beam, 2 the inverting I-beam (QuickDraw's classic text cursor:
   AppleWorks' text area), 3 alias, 4 copy, 5 move, 6 contextual menu, 7 wait, 8 empty. Today's window server has
   no 2 and drew a red dot for it: it becomes the I-beam. PPCX_NO_SYSCURSORMAP=1: as given. */
static int syscursor_map(int id) {
    return (id == 2 && !getenv("PPCX_NO_SYSCURSORMAP")) ? 1 : id;
}

H(CGSSetSystemDefinedCursor) {
    NSKY(int, CGSSetSystemDefinedCursor, (u32, int));
    CGSLOG("[cursor] system-defined %d\n", (int)R(4));
    R(3) = p_CGSSetSystemDefinedCursor ? (u32)p_CGSSetSystemDefinedCursor(cgs_cid(), syscursor_map((int)R(4))) : 0;
}

/* CGSGetSystemDefinedCursorData[Size]: a system cursor's picture. HIServices' CoreCursorGetData asks for it when AppKit
   needs a standard cursor's image (-[NSCursor _getImageAndHotSpotFromCoreCursor]). Unbridged they answered 0 with
   nothing filled in, AppKit threw "Expecting ARGB cursor data", and the action that wanted the cursor was cancelled:
   Numbers' Export (Excel, Next...) closed its sheet and never showed the save panel. Answered with this Mac's
   picture of the same cursor (syscursor_map): 32-bit ARGB, 8 bits a component. macOS gives each pixel as a native
   (little-endian) 0xAARRGGBB word; stored big-endian it is the A,R,G,B bytes 10.6's PowerPC code expects.
   PPCX_NO_CURSORDATA=1: unanswered, as before. */
H(CGSGetSystemDefinedCursorDataSize) { /* (cid, cursor, int *size) */
    NSKY(int, CGSGetSystemDefinedCursorDataSize, (u32, int, int *));
    int n = 0, e;
    if (getenv("PPCX_NO_CURSORDATA") || !p_CGSGetSystemDefinedCursorDataSize) {
        R(3) = 0;
        return;
    }
    e = p_CGSGetSystemDefinedCursorDataSize(cgs_cid(), syscursor_map((int)R(4)), &n);
    if (R(5) && mem_mapped(R(5), 4)) st32(R(5), (u32)n);
    CGSLOG("[cursor] data size of system-defined %d: %d (err %d)\n", (int)R(4), n, e);
    R(3) = (u32)e;
}

/* (cid, cursor, data, int *size, int *rowBytes, CGRect *, CGPoint *hot, int *depth, int *components, int *bpc) */
H(CGSGetSystemDefinedCursorData) {
    NSKY(
        int, CGSGetSystemDefinedCursorData, (u32, int, void *, int *, int *, CGRect *, CGPoint *, int *, int *, int *));
    NSKY(int, CGSGetSystemDefinedCursorDataSize, (u32, int, int *));
    /* (the 9th and 10th arguments: the caller's parameter area) */
    ga_t a9 = ga_of(arg_w(c, 8)), a10 = ga_of(arg_w(c, 9));
    int cur = syscursor_map((int)R(4)), n = 0, room, rb = 0, dep = 0, comp = 0, bpc = 0, e, i;
    CGRect r = CGRectZero;
    CGPoint h = CGPointZero;
    u32 *buf;
    if (getenv("PPCX_NO_CURSORDATA") || !p_CGSGetSystemDefinedCursorData) {
        R(3) = 0;
        return;
    }
    room = R(6) && mem_mapped(R(6), 4) ? (int)ld32(R(6)) : 0;
    if (p_CGSGetSystemDefinedCursorDataSize) p_CGSGetSystemDefinedCursorDataSize(cgs_cid(), cur, &n);
    if (n <= 0 || n > (1 << 22)) n = room > 0 ? room : 4;
    if (!(buf = calloc(1, (size_t)n + 4))) {
        R(3) = 1000;
        return;
    }
    e = p_CGSGetSystemDefinedCursorData(cgs_cid(), cur, buf, &n, &rb, &r, &h, &dep, &comp, &bpc);
    /* (the guest's buffer is too small: as the window server said) */
    if (!e && room > 0 && n > room) e = 1001;
    if (!e && R(5) && mem_mapped(R(5), (u32)n))
        for (i = 0; i + 4 <= n; i += 4) st32(R(5) + (u32)i, buf[i / 4]);
    free(buf);
    if (R(6) && mem_mapped(R(6), 4)) st32(R(6), (u32)n);
    if (R(7) && mem_mapped(R(7), 4)) st32(R(7), (u32)rb);
    if (R(8) && mem_mapped(R(8), 4 * WSZ)) {
        put_rect(ga_of(R(8)), (float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height);
    }
    if (R(9) && mem_mapped(R(9), 8)) { put_point(ga_of(R(9)), (float)h.x, (float)h.y); }
    if (R(10) && mem_mapped(R(10), 4)) st32(R(10), (u32)dep);
    if (a9 && mem_mapped(a9, 4)) st32(a9, (u32)comp);
    if (a10 && mem_mapped(a10, 4)) st32(a10, (u32)bpc);
    CGSLOG("[cursor] data of system-defined %d: %d bytes, %d a row, %gx%g, hot %g,%g, %d/%d/%d (err %d)\n", (int)R(4),
        n, rb, r.size.width, r.size.height, h.x, h.y, dep, comp, bpc, e);
    R(3) = (u32)e;
}

/* CGSGetRegisteredCursorDataSize / CGSGetRegisteredCursorData2: a named cursor's picture ("com.apple.cursor.%d":
   AppKit's pointingHandCursor, crosshairCursor ...). Unbridged they too answered 0 with nothing, and AppKit threw. This
   Mac's window server has some of those names; for one it has not, the answer is 1007, and HIServices then reads the
   cursor from its own bundle (setCursorFromBundle), as 10.6 did for a name its server did not know. Pixels as above.
   PPCX_NO_CURSORDATA=1: unanswered, as before. */
static void guest_cstr(ga_t a, char *buf, size_t n) {
    size_t i;
    buf[0] = 0;
    if (!a) return;
    for (i = 0; i + 1 < n && mem_mapped(a + ga_of(i), 1); i++) {
        buf[i] = (char)ld8(a + ga_of(i));
        if (!buf[i]) return;
    }
    buf[i] = 0;
}

/* A "com.apple.cursor.N" this Mac's window server has not registered yet: its own HIServices registers it from its
   cursor bundle when asked for it (CoreCursorGetDataSize), so it is asked first; 1007 only if that fails too.
   (Without it the guest's bundle path ran, registered its picture with CGSRegisterCursorWithImage - not answered
   here - and asked again: the crosshair had no picture on a Mac where nothing had used one yet.) */
static int reg_cursor_size(const char *nm, int *n) {
    NSKY(int, CGSGetRegisteredCursorDataSize, (u32, const char *, int *));
    static int (*ccsize)(u32, int, int *);
    static int tried;
    int num;
    char tail;
    *n = 0;
    if (!p_CGSGetRegisteredCursorDataSize || !nm[0]) return 1007;
    if (!p_CGSGetRegisteredCursorDataSize(cgs_cid(), nm, n) && *n > 0) return 0;
    if (sscanf(nm, "com.apple.cursor.%d%c", &num, &tail) != 1 || getenv("PPCX_NO_HOSTCURSORREG")) return 1007;
    if (!tried) {
        void *h = dlopen(
            "/System/Library/Frameworks/ApplicationServices.framework/Frameworks/HIServices.framework/HIServices",
            RTLD_LAZY);
        tried = 1;
        if (h) *(void **)&ccsize = dlsym(h, "CoreCursorGetDataSize");
    }
    if (!ccsize) return 1007;
    {
        int m = 0, e = ccsize(cgs_cid(), num, &m);
        CGSLOG("[cursor] %s registered by this Mac's HIServices: %d\n", nm, e);
    }
    *n = 0;
    return !p_CGSGetRegisteredCursorDataSize(cgs_cid(), nm, n) && *n > 0 ? 0 : 1007;
}

H(CGSGetRegisteredCursorDataSize) { /* (cid, const char *name, int *size) */
    NSKY(int, CGSGetRegisteredCursorDataSize, (u32, const char *, int *));
    char nm[256];
    int n = 0, e;
    if (getenv("PPCX_NO_CURSORDATA") || !p_CGSGetRegisteredCursorDataSize) {
        R(3) = getenv("PPCX_NO_CURSORDATA") ? 0 : 1007;
        return;
    }
    guest_cstr(ga_of(R(4)), nm, sizeof nm);
    e = reg_cursor_size(nm, &n);
    if (e || n <= 0) {
        e = 1007;
        n = 0;
    }
    if (R(5) && mem_mapped(R(5), 4)) st32(R(5), (u32)n);
    CGSLOG("[cursor] data size of registered %s: %d (err %d)\n", nm, n, e);
    R(3) = (u32)e;
}

/* (cid, name, data, int *size, int *rowBytes, CGSize *image, CGSize *cursor, CGPoint *hot,
   int *bpp, int *spp, int *bps, int *frames, float *frameDuration) */
H(CGSGetRegisteredCursorData2) {
    NSKY(int, CGSGetRegisteredCursorData2,
        (u32, const char *, void *, int *, int *, CGSize *, CGSize *, CGPoint *, int *, int *, int *, int *, void *));
    NSKY(int, CGSGetRegisteredCursorDataSize, (u32, const char *, int *));
    ga_t a9 = ga_of(arg_w(c, 8)), a10 = ga_of(arg_w(c, 9)), a11 = ga_of(arg_w(c, 10)), a12 = ga_of(arg_w(c, 11)),
         a13 = ga_of(arg_w(c, 12));
    char nm[256];
    int n = 0, room, rb = 0, bpp = 0, spp = 0, bps = 0, fr = 0, e, i;
    CGSize is = CGSizeZero, cs = CGSizeZero;
    CGPoint h = CGPointZero;
    unsigned char dur[8] = {0};
    u32 *buf;
    if (getenv("PPCX_NO_CURSORDATA") || !p_CGSGetRegisteredCursorData2) {
        R(3) = getenv("PPCX_NO_CURSORDATA") ? 0 : 1007;
        return;
    }
    guest_cstr(ga_of(R(4)), nm, sizeof nm);
    room = R(6) && mem_mapped(R(6), 4) ? (int)ld32(R(6)) : 0;
    if (!p_CGSGetRegisteredCursorDataSize || reg_cursor_size(nm, &n) || n <= 0 || n > (1 << 24)) {
        CGSLOG("[cursor] registered %s: not on this Mac (1007)\n", nm);
        R(3) = 1007;
        return;
    }
    if (!(buf = calloc(1, (size_t)n + 4))) {
        R(3) = 1000;
        return;
    }
    e = p_CGSGetRegisteredCursorData2(cgs_cid(), nm, buf, &n, &rb, &is, &cs, &h, &bpp, &spp, &bps, &fr, dur);
    if (!e && room > 0 && n > room) e = 1001;
    if (!e && R(5) && mem_mapped(R(5), (u32)n))
        for (i = 0; i + 4 <= n; i += 4) st32(R(5) + (u32)i, buf[i / 4]);
    free(buf);
    if (e) {
        CGSLOG("[cursor] registered %s: err %d\n", nm, e);
        R(3) = (u32)(e == 1001 ? 1001 : 1007);
        return;
    }
    if (R(6) && mem_mapped(R(6), 4)) st32(R(6), (u32)n);
    if (R(7) && mem_mapped(R(7), 4)) st32(R(7), (u32)rb);
    if (R(8) && mem_mapped(R(8), 8)) { put_point(ga_of(R(8)), (float)is.width, (float)is.height); }
    if (R(9) && mem_mapped(R(9), 8)) { put_point(ga_of(R(9)), (float)cs.width, (float)cs.height); }
    if (R(10) && mem_mapped(R(10), 8)) { put_point(ga_of(R(10)), (float)h.x, (float)h.y); }
    if (a9 && mem_mapped(a9, 4)) st32(a9, (u32)bpp);
    if (a10 && mem_mapped(a10, 4)) st32(a10, (u32)spp);
    if (a11 && mem_mapped(a11, 4)) st32(a11, (u32)bps);
    if (a12 && mem_mapped(a12, 4)) st32(a12, (u32)fr);
    /* (a float on 10.6; a double here would leave its high word set) */
    if (a13 && mem_mapped(a13, 4)) {
        float f;
        if (dur[4] | dur[5] | dur[6] | dur[7]) {
            double dd;
            memcpy(&dd, dur, 8);
            f = (float)dd;
        } else
            memcpy(&f, dur, 4);
        put_float(a13, f);
    }
    CGSLOG("[cursor] data of registered %s: %d bytes, %d a row, %gx%g, hot %g,%g, %d/%d/%d, %d frame(s)\n", nm, n, rb,
        is.width, is.height, h.x, h.y, bpp, spp, bps, fr);
    R(3) = 0;
}

H(CGSSetSystemDefinedCursorWithSeed) {
    NSKY(int, CGSSetSystemDefinedCursorWithSeed, (u32, int, int *));
    int seed = 0;
    CGSLOG("[cursor] system-defined %d (seed)\n", (int)R(4));
    R(3) = p_CGSSetSystemDefinedCursorWithSeed
               ? (u32)p_CGSSetSystemDefinedCursorWithSeed(cgs_cid(), syscursor_map((int)R(4)), &seed)
               : 0;
    if (R(5) && mem_mapped(R(5), 4)) st32(R(5), (u32)seed);
}

/* InitCursor: the arrow, and the cursor level back to 0 - shown, however often it was hidden (Inside Macintosh;
   10.6's window server did the same). Zoo Tycoon 2 hides the pointer while it loads a zoo and calls InitCursor
   after: the pointer stayed hidden in the zoo. PPCX_NO_INITSHOW=1: only the arrow. */
H(CGSInitCursor) {
    NSKY(int, CGSSetSystemDefinedCursor, (u32, int));
    NSKY(int, CGSShowCursor, (u32));
    (void)c;
    if (!getenv("PPCX_NO_DATACURSOR")) {
        if (p_CGSSetSystemDefinedCursor)
            p_CGSSetSystemDefinedCursor(cgs_cid(), 0);
        else
            appkit_set_cursor_named("arrowCursor");
    }
    if (!getenv("PPCX_NO_INITSHOW") && p_CGSShowCursor) {
        int n;
        for (n = 0; n < 32 && !CGCursorIsVisible(); n++) p_CGSShowCursor(cgs_cid());
    }
    R(3) = 0;
}

H(CGSCurrentCursorSeed) {
    NSKY(int, CGSCurrentCursorSeed, (void));
    R(3) = p_CGSCurrentCursorSeed ? (u32)p_CGSCurrentCursorSeed() : 0;
}

/* ---- events ---- */
#define EVREC O64(0xc, 0x18) /* the event record in a guest CGEvent, its size, the part that depends on the type */
#define EVREC_LEN O64(0xcc, 0xf0)
#define EVDATA O64(0x6c, 0x88)

/* CGEventSetIntegerValueField (a 64-bit integer: two words, or one) */
static void ev_set_field(cpu_t *c, u32 fn, ga_t ev, int field, u64 v) {
    reg_t a[4] = {ev, (reg_t)field, (reg_t)(WSZ == 8 ? v : v >> 32), (reg_t)v};
    guest_callr(c, fn, WSZ == 8 ? 3 : 4, a);
}

#define EVQ 512
static CGEventRef g_event_queue[EVQ];
static int g_evq_h, g_evq_t, g_ev_pending, g_ev_started;
static pthread_mutex_t g_evq_mu = PTHREAD_MUTEX_INITIALIZER;
static u32 g_ev_gport; /* the guest's wake-up port (our receive right) */
static int g_evtrace = -1;
#define EVLOG(...)                                                     \
    do {                                                               \
        if (g_evtrace < 0) g_evtrace = getenv("PPCX_EVTRACE") ? 1 : 0; \
        if (g_evtrace) fprintf(stderr, __VA_ARGS__);                   \
    } while (0)

static void ev_wake_locked(void) {
    mach_msg_header_t h;
    if (!g_ev_gport || g_ev_pending || g_evq_h == g_evq_t) return;
    memset(&h, 0, sizeof h);
    h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    h.msgh_size = sizeof h;
    /* 'OAHE' */
    h.msgh_remote_port = g_ev_gport;
    h.msgh_id = 0x4f414845;
    if (mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS)
        g_ev_pending = 1;
}

/* The window server's events reach this queue two ways: the pump thread reads them from our connection
   (ev_thread), and AppKit's pass on the main run loop reads others into NSApp's queue, which
   appkit_take_events empties here later. Appended as they came, an older key landed behind newer ones:
   Keynote's slide text, typed at 11 keys a second, read "the quick brmown fox jupsl over the azy dog".
   A keyboard, mouse or scroll event goes in by its time among the input events still queued (an
   event of another kind - activation, a posted one - is a barrier). PPCX_NO_EVORDER=1: appended. */
static int ev_is_input(CGEventRef e) {
    int ty = (int)CGEventGetType(e);
    return (ty >= 1 && ty <= 12) || ty == 22 || ty == 25 || ty == 26 || ty == 27;
}

static void evq_put_locked(CGEventRef e) { /* (g_evq_mu held; room checked) */
    static int off = -1, tr = -1;
    unsigned i, prev;
    CGEventTimestamp ts;
    if (off < 0) {
        off = getenv("PPCX_NO_EVORDER") ? 1 : 0;
        tr = getenv("PPCX_EVTRACE") ? 1 : 0;
    }
    i = g_evq_t;
    g_evq_t = (g_evq_t + 1) % EVQ;
    if (!off && ev_is_input(e) && (ts = CGEventGetTimestamp(e))) {
        while (i != g_evq_h) {
            CGEventRef q;
            CGEventTimestamp qt;
            prev = (i + EVQ - 1) % EVQ;
            q = g_event_queue[prev];
            if (!ev_is_input(q) || !(qt = CGEventGetTimestamp(q)) || qt <= ts) break;
            g_event_queue[i] = q;
            i = prev;
            if (tr)
                fprintf(stderr, "[ev] an older event (type %d) put before a newer one (type %d)\n",
                    (int)CGEventGetType(e), (int)CGEventGetType(q));
        }
    }
    g_event_queue[i] = e;
}

static void ev_enqueue(CGEventRef e) {
    pthread_mutex_lock(&g_evq_mu);
    if ((g_evq_t + 1) % EVQ == g_evq_h)
        CFRelease(e);
    else
        evq_put_locked(e);
    pthread_mutex_unlock(&g_evq_mu);
}

static void ev_put_wake(CGEventRef e) {
    ev_enqueue(e);
}

/* The menu bar gives the press on a status item and its release at once, when the button goes down. A menu chosen from
   by dragging needs the real ones: while the button is down the pointer's moves are made into drags, then the release.
 */
static int g_mbm_hold;

static void mbm_hold_step(void *x) {
    static CGPoint last;
    int down = CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft);
    CGEventRef q = CGEventCreate(0), m;
    CGPoint p = q ? CGEventGetLocation(q) : last;
    (void)x;
    if (q) CFRelease(q);
    if (!down || p.x != last.x || p.y != last.y) {
        last = p;
        if ((m = CGEventCreateMouseEvent(
                 0, down ? kCGEventLeftMouseDragged : kCGEventLeftMouseUp, p, kCGMouseButtonLeft))) {
            CGEventSetIntegerValueField(m, kCGMouseEventClickState, 1);
            ev_put_wake(m);
        }
    }
    g_mbm_hold = down;
    if (down)
        dispatch_after_f(
            dispatch_time(DISPATCH_TIME_NOW, 25 * NSEC_PER_MSEC), dispatch_get_main_queue(), 0, mbm_hold_step);
}

static int mbm_held(void) { /* 1: the release comes later */
    if (!CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft)) return 0;
    if (!g_mbm_hold) {
        g_mbm_hold = 1;
        dispatch_async_f(dispatch_get_main_queue(), 0, mbm_hold_step);
    }
    return 1;
}

/* a window-moved event for the guest's AppKit (which then asks for the window's bounds). macOS 27 keeps fields 83 and
   99 in one place: the subtype is set last, or the guest gets the x coordinate as subtype */
static void ev_window_moved(win_t *w) {
    CGEventRef m = CGEventCreate(NULL);
    if (!m) return;
    CGEventSetType(m, (CGEventType)13);
    CGEventSetIntegerValueField(m, (CGEventField)84, (int64_t)lroundf(w->y));
    CGEventSetIntegerValueField(m, (CGEventField)83, (int64_t)lroundf(w->x));
    CGEventSetIntegerValueField(m, (CGEventField)99, 4);
    CGEventSetIntegerValueField(m, (CGEventField)51, (int64_t)w->wid);
    ev_put_wake(m);
}

/* Classic: macOS's menu bar is higher (30 points) than Mac OS 9's (22) and in front of its windows: a strip of it cut
   off the title of a window right below the menu bar. So it is clear while Classic is in front with a menu bar of its
   own. A thread of its own brings it back, also when Classic hangs; when Classic ends, the window server does. */
static volatile int g_clearbar;

static int blue_bar_front(void) {
    ProcessSerialNumber f, me = {0, 2};
    Boolean same = 0;
    int i;
    static OSErr (*gf)(ProcessSerialNumber *),
        (*sp)(const ProcessSerialNumber *, const ProcessSerialNumber *, Boolean *);
    if (!gf) {
        *(void **)&sp = dlsym(RTLD_DEFAULT, "SameProcess");
        *(void **)&gf = dlsym(RTLD_DEFAULT, "GetFrontProcess");
    }
    if (!gf || !sp || gf(&f) || sp(&f, &me, &same) || !same) return 0;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wid && w->ordered && w->level == 26 && w->w >= 512.f && w->h >= 20.f && w->x == 0.f && w->y == 0.f)
            return 1;
    }
    return 0;
}

static void *blue_bar_thread(void *x) {
    NSKY(int, SLSSetMenuBarInsetAndAlpha, (u32, double, double, float));
    if (p_SLSSetMenuBarInsetAndAlpha) {
        p_SLSSetMenuBarInsetAndAlpha(cgs_cid(), 0, 1, 0);
        do usleep(50000);
        while (blue_bar_front());
        p_SLSSetMenuBarInsetAndAlpha(cgs_cid(), 0, 1, 1);
    }
    g_clearbar = 0;
    return 0;
}

static void blue_bar_sync(void) {
    extern int g_blue;
    static double last;
    double t = CFAbsoluteTimeGetCurrent();
    pthread_t th;
    if (!g_blue || t - last < 0.05) return;
    last = t;
    {
        void appkit_notch_check(void);
        appkit_notch_check();
    }
    if (g_clearbar || !blue_bar_front()) return;
    g_clearbar = 1;
    if (pthread_create(&th, 0, blue_bar_thread, 0))
        g_clearbar = 0;
    else
        pthread_detach(th);
}

/* Mac OS 9 (g_blue) can't be told that a window has moved (dragged to another display in Mission Control): only its
   user moves one. So its title bar is dragged there, with events of our own; the first press may just bring its program
   to the front, the next look drags again. What doesn't follow (no title bar, a display Mac OS 9 doesn't know, a dialog
   in front) is put back, and so is what macOS moved because the displays changed: Mac OS 9 arranges its windows then,
   and behind a game with a resolution of its own they stay as they are. */
/* follow_thread is dragging */
static volatile int g_follow;
/* when the displays last changed */
static double g_disp_new;

static struct {
    ga_t wid;
    CGPoint a, b;
} g_fol;

static void follow_ev(int type, CGPoint p) {
    CGEventRef e =
        CGEventCreateMouseEvent(0, (CGEventType)type, CGPointMake(p.x, p.y + g_notch_top), kCGMouseButtonLeft);
    if (!e) return;
    CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventSetIntegerValueField(e, (CGEventField)91, (int64_t)g_fol.wid);
    CGEventSetIntegerValueField(e, kCGEventSourceUserData, FOLLOW_MARK);
    ev_put_wake(e);
    pthread_mutex_lock(&g_evq_mu);
    ev_wake_locked();
    pthread_mutex_unlock(&g_evq_mu);
}

/* Drags the title bar of a Mac OS 9 window from g_fol.a to g_fol.b with mouse events of our own, so that Mac OS 9
   learns where macOS put its window. */
static void *follow_thread(void *x) {
    void cgs_synth_mouse(int, unsigned, float, float);
    CGPoint a = g_fol.a, b = g_fol.b;
    int k;
    CGEventRef q;
    win_t *w = win_find(g_fol.wid);
    float x0 = w ? w->x : 0, y0 = w ? w->y : 0;
    cgs_synth_mouse(1, 0, (float)a.x, (float)a.y);
    follow_ev(5, a);
    usleep(40000);
    cgs_synth_mouse(1, 1, (float)a.x, (float)a.y);
    follow_ev(1, a);
    usleep(120000);
    for (k = 1; k <= 4; k++) {
        CGPoint p = CGPointMake(floor(a.x + (b.x - a.x) * k / 4), floor(a.y + (b.y - a.y) * k / 4));
        cgs_synth_mouse(1, 1, (float)p.x, (float)p.y);
        follow_ev(6, p);
        usleep(40000);
    }
    usleep(60000);
    cgs_synth_mouse(1, 0, (float)b.x, (float)b.y);
    follow_ev(2, b);
    /* the pointer stays there until the window has come: Mac OS 9 takes its place late, and it went to the real pointer
     */
    for (k = 0; k < 40 && (w = win_find(g_fol.wid)) && w->x == x0 && w->y == y0; k++) usleep(20000);
    usleep(60000);
    cgs_synth_mouse(0, 0, 0, 0);
    /* where the pointer really is */
    if ((q = CGEventCreate(0))) {
        a = CGEventGetLocation(q);
        a.y -= g_notch_top;
        follow_ev(5, a);
        CFRelease(q);
    }
    g_follow = 0;
    return x;
}

static int blue_follow(win_t *w, float nx, float ny) { /* 0: it can't */
    CGRect f[MAXWIN];
    int n = 0, i;
    CFIndex q;
    CFArrayRef z;
    float x;
    pthread_t t;
    if (w->level > 3 || CFAbsoluteTimeGetCurrent() - g_disp_new < 6) return 0; /* (the menu bar, menus) */
    /* later: Classic comes to the front with a click */
    if (g_follow || !appkit_is_active() ||
        CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft))
        return 1;
    if (w->astray > 3) return 0;
    /* front to back: Mac OS 9's windows in front of it */
    z = CGWindowListCreate(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    for (q = 0; z && q < CFArrayGetCount(z); q++) {
        win_t *u = win_find(ga_of((uintptr_t)CFArrayGetValueAtIndex(z, q)));
        if (u == w) break;
        if (u && u->ordered && n < MAXWIN) f[n++] = CGRectMake(u->x, u->y, u->w, u->h);
    }
    if (z) CFRelease(z);
    /* (right of the close box; not the middle, where a Finder window has its icon) */
    for (x = w->x + 26; x < w->x + w->w - 34; x += 6) {
        CGPoint a = CGPointMake(floorf(x), floorf(w->y + 5));
        for (i = 0; i < n && !CGRectContainsPoint(f[i], a); i++);
        if (i < n) continue;
        w->astray++;
        g_fol.wid = w->wid;
        g_fol.a = a;
        g_fol.b = CGPointMake(a.x + nx - w->x, a.y + ny - w->y);
        EVLOG("[ev] window %llu: Mac OS 9 drags it by %g,%g\n", (u64)w->wid, nx - w->x, ny - w->y);
        g_follow = 1;
        if (pthread_create(&t, 0, follow_thread, 0)) {
            g_follow = 0;
            return 0;
        }
        pthread_detach(t);
        return 1;
    }
    return 0;
}

/* Windows macOS itself moved: when the display's size or arrangement changes, it puts native windows elsewhere. The
   guest wasn't told, so its clicks went beside the buttons and the title bar, and the window seemed to hang. A window
   found twice, half a second apart, at the same place that isn't ours stays there and the guest learns it. Main thread.
   PPCX_NO_MOVESYNC=1: not. */
static void win_move_sync(void) {
    extern int g_blue;
    void appkit_win_setframe(void *, float, float, float, float);
    NSKY(int, CGSGetWindowBounds, (u32, u32, CGRect *));

    static struct {
        ga_t wid;
        float gx, gy;
        CGPoint n;
    } seen[MAXWIN];

    static double last;
    static int off = -1;
    double t = CFAbsoluteTimeGetCurrent();
    int i;
    CGRect desk = g_desk;
    if (off < 0) off = getenv("PPCX_NO_MOVESYNC") != 0;
    if (off || !p_CGSGetWindowBounds || g_wdrag.on) return;
    /* the window server tells AppKit of the place a window had as its full-screen scaling went (fs_unscale); AppKit
       takes that after the game has moved it, and puts it back there: it goes where the game has it */
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        CGRect b;
        if (w->wid && w->unscaled && t - w->unscaled > 1) w->unscaled = 0;
        if (w->wid && w->unscaled && w->nswin && !w->fs && !p_CGSGetWindowBounds(cgs_cid(), w->wid, &b) &&
            (b.origin.x != w->x || b.origin.y != w->y))
            appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
    }
    if (t - last < 0.5) return;
    last = t;
    { /* (the displays there are now: g_desk is from the start, and a window on one connected later wasn't seen) */
        static CGRect was[16];
        CGRect now[16];
        CGDirectDisplayID id[16];
        CGDisplayCount n = 0;
        memset(now, 0, sizeof now);
        if (!CGGetActiveDisplayList(16, id, &n))
            for (i = 0; i < (int)n; i++) {
                now[i] = CGDisplayBounds(id[i]);
                desk = i ? CGRectUnion(desk, now[i]) : now[i];
            }
        if (memcmp(now, was, sizeof now)) {
            memcpy(was, now, sizeof now);
            g_disp_new = t;
        }
    }
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        CGRect b;
        double top = g_blue ? g_notch_top : 0;
        if (!w->wid || !w->nswin || !w->ordered || w->app_hidden || w->deact_hidden || w->minimized || w->fs ||
            w->animhide || w->sitem || w->drag_vw > 0 ||
            w->level == MBM_LEVEL || /* (a menu is shown shifted, under its native title or status item) */
            w->wid == g_menubar_wid || p_CGSGetWindowBounds(cgs_cid(), w->wid, &b) || fabs(b.size.width - w->w) > 1 ||
            fabs(b.size.height - w->h) > 1 || (fabs(b.origin.x - w->x) < 1 && fabs(b.origin.y - top - w->y) < 1)) {
            seen[i].wid = 0;
            w->astray = 0;
            continue;
        }
        {
            NSKY(int, CGSGetWindowTransform, (u32, u32, CGAffineTransform *));
            CGAffineTransform tr = CGAffineTransformIdentity;
            CGRect vis = CGRectIntersection(b, desk);
            if ((p_CGSGetWindowTransform && !p_CGSGetWindowTransform(cgs_cid(), w->wid, &tr) &&
                    (fabs(tr.a - 1.0) > 0.01 || fabs(tr.d - 1.0) > 0.01)) ||
                (b.size.width * b.size.height > 0 &&
                    vis.size.width * vis.size.height < b.size.width * b.size.height * 0.4)) {
                seen[i].wid = 0;
                continue;
            }
        }
        if (seen[i].wid != w->wid || seen[i].gx != w->x || seen[i].gy != w->y || seen[i].n.x != b.origin.x ||
            seen[i].n.y != b.origin.y) {
            seen[i].wid = w->wid;
            seen[i].gx = w->x;
            seen[i].gy = w->y;
            seen[i].n = b.origin;
            continue;
        }
        seen[i].wid = 0;
        EVLOG("[ev] window %llu moved by macOS from %g,%g to %g,%g\n", (u64)w->wid, w->x, w->y, b.origin.x, b.origin.y);
        /* AppKit wasn't told either (our pump takes its events): it must know, or it takes the window's old place for
         * the one it has and doesn't move it */
        appkit_win_setframe(w->nswin, (float)b.origin.x, (float)(b.origin.y - top), w->w, w->h);
        if (g_blue) {
            if (!w->astray) w->astray = 1;
            if (!blue_follow(w, (float)b.origin.x, (float)(b.origin.y - top))) {
                EVLOG("[ev] window %llu put back\n", (u64)w->wid);
                w->astray = 0;
                appkit_win_setframe(w->nswin, w->x, w->y, w->w, w->h);
            }
            continue;
        }
        w->x = (float)b.origin.x;
        w->y = (float)b.origin.y;
        ev_window_moved(w);
    }
}

/* an event the app posted to itself (tap.c: CGEventPost without the Accessibility permission, CGEventPostToPSN of
   this process), as CGPostMouseEvent's: into the app's own queue (taken: released here) */
void cgs_post_own(CGEventRef e) {
    pthread_mutex_lock(&g_evq_mu);
    if ((g_evq_t + 1) % EVQ == g_evq_h)
        CFRelease(e);
    else {
        g_event_queue[g_evq_t] = e;
        g_evq_t = (g_evq_t + 1) % EVQ;
    }
    ev_wake_locked();
    pthread_mutex_unlock(&g_evq_mu);
}

/* CGWarpMouseCursorPosition(CGPoint: r3, r4 the floats' bits): it went through the generic integer call, which
   handed the host's (double) CGPoint garbage; a full-screen game's point is mapped to the display's. */
static int g_mouse_assoc = 1;

H(CGAssociateMouseAndMouseCursorPosition) {
    g_mouse_assoc = (R(3) & 0xff) != 0;
    R(3) = (u32)CGAssociateMouseAndMouseCursorPosition(g_mouse_assoc ? true : false);
}

H(CGWarpMouseCursorPosition) {
    CGPoint p, gp;
    int mapped;
    gp = p = arg_point(c, 0);
    mapped = cgs_fs_unmap(&p);
    if (g_blue && g_notch_top > 0) p.y += g_notch_top;
    EVLOG("[ev] CGWarpMouseCursorPosition -> %.0f,%.0f\n", p.x, p.y);
    /* Disassociating around the warp suppresses macOS's 250ms local-event suppression timer (Halo warps every frame).
     */
    CGAssociateMouseAndMouseCursorPosition(false);
    R(3) = (u32)CGWarpMouseCursorPosition(p);
    CGAssociateMouseAndMouseCursorPosition(g_mouse_assoc ? true : false);
    if (mapped && !R(3)) {
        CGEventRef ev = CGEventCreate(0);
        g_warp_host = ev ? CGEventGetLocation(ev) : p;
        if (ev) CFRelease(ev);
        g_warp_guest = gp;
        g_warp_valid = 1;
    } else
        g_warp_valid = 0;
}

/* (connection, float x, float y): Classic, for games that keep the pointer in place */
H(CGSWarpCursorPosition) {
    R(3) = cgf_bits(u2d(c->fpr[1]));
    R(4) = cgf_bits(u2d(c->fpr[2]));
    h_CGWarpMouseCursorPosition(c);
}

H(CGPostKeyboardEvent) { /* (CGCharCode keyChar, CGKeyCode virtualKey, boolean_t keyDown) */
    CGEventRef e = CGEventCreateKeyboardEvent(0, (CGKeyCode)R(4), (R(5) & 0xff) != 0);
    if (e) cgs_post_own(e);
    R(3) = 0;
}

H(CGPostScrollWheelEvent) { /* (uint32_t wheelCount, int32_t wheel1, ...) */
    uint32_t wc = R(3);
    if (wc > 3) wc = 3;
    if (wc >= 1) {
        CGEventRef e = CGEventCreateScrollWheelEvent(
            0, kCGScrollEventUnitLine, wc, (int32_t)R(4), wc >= 2 ? (int32_t)R(5) : 0, wc >= 3 ? (int32_t)R(6) : 0);
        if (e) cgs_post_own(e);
    }
    R(3) = 0;
}

/* CGPostMouseEvent(CGPoint (r3, r4: the floats' bits), updatePosition, buttonCount, button1Down, ...): the
   event goes to the app itself (posting into the system's stream needs an accessibility permission the app
   does not have): button 1 down or up when it changed since the last one posted, else a move (a drag while
   down). The pointer is put there as well: Zoo Tycoon 2 (its SetCursorPos) posts a move to keep the pointer in
   its full-screen picture; a 10.6 game owned the whole display, here the picture is scaled into a larger one
   (cgs_fs_unmap), and without the pointer moved the game asked again for every event it got - thousands a
   second. Unbridged it did nothing. PPCX_NO_POSTMOUSE=1: not. */
H(CGPostMouseEvent) {
    static int down;
    static double last;
    static CGPoint lastp;
    CGPoint p = arg_point(c, 0);
    int d = R(6) >= 1 ? (R(7) & 0xff) != 0 : down;
    CGEventType ty;
    CGEventRef e;
    double now = CFAbsoluteTimeGetCurrent();
    EVLOG("[ev] CGPostMouseEvent %.0f,%.0f update %llu buttons %llu down %llu\n", p.x, p.y, (u64)(R(5) & 0xff),
        (u64)R(6), (u64)(R(7) & 0xff));
    R(3) = 0;
    if (getenv("PPCX_NO_POSTMOUSE")) return;
    cgs_fs_unmap(&p);
    ty = d && !down   ? kCGEventLeftMouseDown
         : !d && down ? kCGEventLeftMouseUp
         : d          ? kCGEventLeftMouseDragged
                      : kCGEventMouseMoved;
    /* (the same move again within 50 ms: once - the pointer is already there) */
    if (ty == kCGEventMouseMoved && p.x == lastp.x && p.y == lastp.y && now - last < 0.05) return;
    last = now;
    lastp = p;
    down = d;
    CGWarpMouseCursorPosition(p);
    CGAssociateMouseAndMouseCursorPosition(true);
    if ((e = CGEventCreateMouseEvent(0, ty, p, kCGMouseButtonLeft))) {
        pthread_mutex_lock(&g_evq_mu);
        if ((g_evq_t + 1) % EVQ == g_evq_h)
            CFRelease(e);
        else {
            g_event_queue[g_evq_t] = e;
            g_evq_t = (g_evq_t + 1) % EVQ;
        }
        ev_wake_locked();
        pthread_mutex_unlock(&g_evq_mu);
    }
}

/* a wake-up for the guest's event loop with nothing queued (HID callbacks owed: svc.c delivers them from the
   guest's next CFRunLoopRunSpecific) */
void cgs_poke_guest(void) {
    mach_msg_header_t h;
    if (!g_ev_gport) return;
    memset(&h, 0, sizeof h);
    h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    h.msgh_size = sizeof h;
    h.msgh_remote_port = g_ev_gport;
    h.msgh_id = 0x4f414845;
    mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
}

/* a title opened in the native bar: a click on that title in the guest's own bar (it opens its menu) */
static int mb_poll(void) {
    extern int appkit_menubar_poll(void);
    int i, k;
    if (!mb_native()) return -1;
    if ((i = appkit_menubar_poll()) < 0) return i;
    {
        CGPoint pt = {i < g_mbg_n && g_mbg_x[i] > 0 ? g_mbg_x[i] : 26, 11};
        EVLOG("[ev] native menu bar: title %d opened -> click at %.0f,%.0f in the guest's bar\n", i, pt.x, pt.y);
        mbm_start(i);
        for (k = 0; k < 2; k++) {
            CGEventRef e =
                CGEventCreateMouseEvent(0, k ? kCGEventLeftMouseUp : kCGEventLeftMouseDown, pt, kCGMouseButtonLeft);
            if (!e) break;
            CGEventSetIntegerValueField(e, kCGEventSourceUserData, MB_MARK);
            ev_enqueue(e);
        }
    }
    return i;
}

void cgs_ev_wake(void);

/* (nmenu.c) */
void cgs_nm_click(void) {
    int k;
    CGPoint pt = {26, 11};
    if (g_mbg_n > 1 && g_mbg_x[1] > 0) pt.x = g_mbg_x[1];
    for (k = 0; k < 2; k++) {
        CGEventRef e =
            CGEventCreateMouseEvent(0, k ? kCGEventLeftMouseUp : kCGEventLeftMouseDown, pt, kCGMouseButtonLeft);
        if (e) {
            CGEventSetIntegerValueField(e, kCGEventSourceUserData, MB_MARK);
            ev_enqueue(e);
        }
    }
    cgs_ev_wake();
}

void cgs_nm_mouseup(void) {
    CGEventRef q = CGEventCreate(0), e = CGEventCreateMouseEvent(0, kCGEventLeftMouseUp,
                                         q ? CGEventGetLocation(q) : CGPointZero, kCGMouseButtonLeft);
    if (q) CFRelease(q);
    if (e) {
        CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
        ev_enqueue(e);
        cgs_ev_wake();
    }
}

int cgs_nm_popup_origin(CGPoint *p) { /* a status item's menu: below the native item */
    if (!(g_mbm_on && g_mbm_kind == 1)) return 0;
    p->x = g_mbm_frame.origin.x;
    p->y = g_mbm_frame.origin.y + g_mbm_frame.size.height + 4;
    g_mbm_seen = mbm_now();
    return 1;
}

static u32 g_app_active; /* the guest was told it is the active app */

int cgs_app_active(void) {
    return g_app_active && !g_app_hidden;
}

/* The event thread: takes this Mac's events from the window server and the native menu bar, turns them into what
   the guest expects and puts them into its queue. */
static void *ev_thread(void *arg) {
    NSKY(CGEventRef, CGEventCreateNextEvent, (u32));
    u32 cid = cgs_cid();
    double last = 0;
    (void)arg;
    for (;;) {
        CGEventRef e;
        int got = 0, mp = mb_poll();
        if (mp >= 0) got = 1;
        while (mp != -2 && p_CGEventCreateNextEvent && (e = p_CGEventCreateNextEvent(cid))) {
            if (g_evtrace > 0) {
                int ty = (int)CGEventGetType(e);
                if (ty != 5 && ty != 6 && ty != 7 && ty != 27) {
                    CGPoint q = CGEventGetLocation(e);
                    fprintf(stderr, "[ev] pump: type %d at %.0f,%.0f\n", ty, q.x, q.y);
                }
            }
            if (g_ntracking_rects) {
                int ty = (int)CGEventGetType(e);
                if ((ty >= 1 && ty <= 7) || ty == 25 || ty == 26 || ty == 27) trk_check(CGEventGetLocation(e));
            }
            /* What 10.4 didn't tell Classic: the moves of its own windows (each step of the one that shows what is
               dragged) and, while CoreDrag runs a drag, those of the pointer. Mac OS 9's queue was full of them after a
               slow drag, the button's release was lost and the next drag didn't start */
            if (g_blue) {
                extern volatile int g_drag_runs;
                int ty = (int)CGEventGetType(e);
                if ((ty == 13 && CGEventGetIntegerValueField(e, 99) == 4) ||
                    (ty == kCGEventLeftMouseDragged && g_drag_runs) || (g_follow && ty >= 1 && ty <= 7)) {
                    CFRelease(e);
                    continue;
                }
            }
            pthread_mutex_lock(&g_evq_mu);
            if ((g_evq_t + 1) % EVQ == g_evq_h) {
                pthread_mutex_unlock(&g_evq_mu);
                CFRelease(e);
                continue;
            }
            evq_put_locked(e);
            pthread_mutex_unlock(&g_evq_mu);
            got = 1;
        }
        { /* already the active app before the guest was told (launched from the Finder or the Dock: the
             activation came before our pump, or not at all): tell it, as the Process Manager did at launch.
             Otherwise it thinks itself in the background - REALbasic then gave its threads almost no time,
             and Mactracker took over a minute to show its window. */
            static double lastchk;
            double t = CFAbsoluteTimeGetCurrent();
            extern int appkit_is_active(void);
            /* hidden by the guest's own Hide (its windows ordered out by us, the native app never hidden):
               the Dock's click or Cmd-Tab only activates the native app, and no show request comes - the
               app stayed hidden (Illustrator CS2's Hide item). Active again after it was seen inactive: shown.
               PPCX_NO_ACTIVATE_SHOW=1: not. */
            static int seen_off;
            static double lasth;
            extern int appkit_is_active(void);
            if (g_app_hidden && t - lasth > 0.3 && !getenv("PPCX_NO_ACTIVATE_SHOW")) {
                int a = appkit_is_active();
                lasth = t;
                if (!a)
                    seen_off = 1;
                else if (seen_off) {
                    CGEventRef ae;
                    seen_off = 0;
                    cgs_app_hide(0);
                    if ((ae = CGEventCreate(0))) {
                        CGEventSetType(ae, (CGEventType)13);
                        CGEventSetIntegerValueField(ae, 99, 1);
                        CGEventSetIntegerValueField(ae, 83, 1);
                        g_app_active = 0;
                        ev_enqueue(ae);
                        got = 1;
                    }
                    EVLOG("[ev] the hidden app was activated: shown again\n");
                }
            } else if (!g_app_hidden)
                seen_off = 0;
            /* and the other way: no longer the active app, and no deactivation came within half a second (another
               app activated by a script: Photoshop CS2 exports its clipboard when told, and its copy never went
               out). PPCX_NO_DEACTIVATE_CHECK=1: not. */
            {
                static double offsince, lastd;
                if (g_app_active && !g_app_hidden && t - lastd > 0.2 && !getenv("PPCX_NO_DEACTIVATE_CHECK")) {
                    lastd = t;
                    if (appkit_is_active())
                        offsince = 0;
                    else if (!offsince)
                        offsince = t;
                    else if (t - offsince > 0.5) {
                        CGEventRef d = CGEventCreate(0);
                        offsince = 0;
                        if (d) {
                            CGEventSetType(d, (CGEventType)13);
                            CGEventSetIntegerValueField(d, 99, 2);
                            CGEventSetIntegerValueField(d, 83, 2);
                            ev_enqueue(d);
                            got = 1;
                            EVLOG("[ev] no longer the active app: deactivation for the guest\n");
                        }
                    }
                } else if (!g_app_active || g_app_hidden)
                    offsince = 0;
            }
            { /* 10.6's window server hid an app's floating windows (tag 0x2) while it was in the background when the
                 app asked (CGSSetHideOnDeact: AppKit does in a modal session - AppleWorks' Open dialog), as the app
                 could not: AppleWorks' button bar stayed over Word. PPCX_NO_HIDEONDEACT=1: not. */
                static double lastha;
                static int wasa = -1;
                if (t - lastha > 0.2 && !g_app_hidden && !getenv("PPCX_NO_HIDEONDEACT")) {
                    int a = appkit_is_active();
                    lastha = t;
                    if (a != wasa) {
                        if (wasa >= 0) deact_hide(!a);
                        wasa = a;
                    }
                }
            }
            if (!g_app_active && !g_app_hidden && t - lastchk > 0.5 && !getenv("PPCX_NO_LAUNCH_ACTIVATE")) {
                lastchk = t;
                if (appkit_is_active()) {
                    CGEventRef a = CGEventCreate(0);
                    if (a) {
                        CGEventSetType(a, (CGEventType)13);
                        CGEventSetIntegerValueField(a, 99, 1);
                        CGEventSetIntegerValueField(a, 83, 1);
                        ev_enqueue(a);
                        got = 1;
                        EVLOG("[ev] the app is active: activation for the guest\n");
                    }
                }
            }
        }
        /* the pointer's moves when the window server sends us none (no window of ours asked for mouse-moved events:
           the theme chooser's thumbnails only have tracking rects): its location, checked against the rects */
        if (g_ntracking_rects && !getenv("PPCX_NO_TRACKPOLL")) {
            static CGPoint lp = {-1e9, -1e9};
            CGPoint p = {NAN, NAN};
            double mx, my;
            extern int appkit_mouse_location(double *, double *);
            if (!appkit_mouse_location(&mx, &my)) {
                p.x = mx;
                p.y = my;
            } else {
                CGEventRef q = CGEventCreate(0);
                if (q) {
                    p = CGEventGetLocation(q);
                    CFRelease(q);
                }
            }
            {
                static double lt;
                double t = CFAbsoluteTimeGetCurrent();
                if (t - lt > 2) {
                    lt = t;
                    TRKLOG("[track] poll: pointer at %.0f,%.0f\n", p.x, p.y);
                }
            }
            if (p.x == p.x && p.y == p.y && (p.x != lp.x || p.y != lp.y)) {
                int t0 = g_evq_t;
                lp = p;
                trk_check(p);
                if (g_evq_t != t0) got = 1;
            }
        }
        pthread_mutex_lock(&g_evq_mu);
        ev_wake_locked();
        pthread_mutex_unlock(&g_evq_mu);
        if (g_blue) {
            static double mbt;
            double t = CFAbsoluteTimeGetCurrent();
            if (t - mbt >= 0.08) {
                mbt = t;
                blue_mb_sync(0);
            }
        }
        {
            double now = CFAbsoluteTimeGetCurrent();
            if (got) last = now;
            usleep(now - last < 1.0 ? 8000 : 50000); /* 8 ms while events flow, 50 ms idle */
        }
    }
    return 0;
}

static void ev_start(void) {
    pthread_t t;
    if (g_ev_started) return;
    g_ev_started = 1;
    cgs_cid();
    pthread_create(&t, 0, ev_thread, 0);
    pthread_detach(t);
    {
        void pad_start(void);
        pad_start();
    }
}

static CGEventRef ev_pop(void) {
    CGEventRef e = 0;
    pthread_mutex_lock(&g_evq_mu);
    if (g_evq_h != g_evq_t) {
        e = g_event_queue[g_evq_h];
        g_evq_h = (g_evq_h + 1) % EVQ;
    } else
        g_ev_pending = 0; /* drained: the next event needs a new wake-up */
    pthread_mutex_unlock(&g_evq_mu);
    return e;
}

/* a native event as a guest CGEvent (0: not passed on) */
static ga_t ev_to_guest(cpu_t *c, CGEventRef e) {
    static u32 fcreate, fseti, fsetuni;
    static const int mouse_f[] = {0, 1, 3, 4, 5, 7, -1}, key_f[] = {8, 9, 10, -1},
                     scroll_f[] = {11, 12, 13, 88, 93, 94, 96, 97, -1}, akd_f[] = {-1}, trk_f[] = {-1};
    const int *fl = 0;
    ga_t ev, rec, a[4], wid;
    int type, i;
    long long sd1 = 0, sd2 = 0;
    CGPoint p;
    win_t *w;
    if (!fcreate) {
        fcreate = guest_sym("CoreGraphics", "_CGEventCreate");
        fseti = guest_sym("CoreGraphics", "_CGEventSetIntegerValueField");
        fsetuni = guest_sym("CoreGraphics", "_CGEventKeyboardSetUnicodeString");
    }
    type = (int)CGEventGetType(e);
    switch (type) {
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
    case 25:
    case 26:
    case 27: fl = mouse_f; break;
    case 10:
    case 11:
    case 12:
        fl = key_f;
        if (type == 10) {
            extern void clip_ring_note(int, int, int);
            clip_ring_note(10, (int)CGEventGetIntegerValueField(e, 9), (int)(CGEventGetFlags(e) >> 16) & 0xff);
        }
        break;
    case 22:
        /* a scroll that moves nothing (a trackpad's phase began / ended, the end of its momentum): not passed on.
           10.6's HID never made one; its HIToolbox turns it into a kEventMouseScroll with no wheel event inside
           (kEventParamEventRef missing), and Zoo Tycoon 2, which reads the wheel delta from that inner event
           unchecked, crashed (an AEGetParamPtr on stack garbage). Snow Leopard gives the same event for a
           zero-delta scroll (tests: ScrollEv). PPCX_ZEROSCROLL=1: passed on. */
        {
            long long d1 = CGEventGetIntegerValueField(e, 11), d2 = CGEventGetIntegerValueField(e, 12),
                      d3 = CGEventGetIntegerValueField(e, 13);
            long long p1 = CGEventGetIntegerValueField(e, 96), p2 = CGEventGetIntegerValueField(e, 97);
            if (!d1 && !d2 && !d3 && !getenv("PPCX_ZEROSCROLL")) {
                if (!p1 && !p2) {
                    EVLOG("[ev] a scroll of nothing not passed on\n");
                    CFRelease(e);
                    return 0;
                }
                /* 10.6 HIToolbox omits the inner kEventMouseWheelMoved when line deltas 11/12/13 are all 0 (crashing
                   Zoo Tycoon 2); synthesize a +/-1 line delta from the non-zero pixel delta so smooth trackpad scrolls
                   stay safe. */
                sd1 = p1 > 0 ? 1 : (p1 < 0 ? -1 : 0);
                sd2 = p2 > 0 ? 1 : (p2 < 0 ? -1 : 0);
            }
        }
        if (g_evtrace > 0) {
            const int *f;
            fprintf(stderr, "[ev] scroll:");
            for (f = scroll_f; *f >= 0; f++)
                fprintf(stderr, " %d=%lld", *f, (long long)CGEventGetIntegerValueField(e, (CGEventField)*f));
            fprintf(stderr, "\n");
        }
        fl = scroll_f;
        break;
    /* (ours: trk_check) */
    case 8:
    case 9: fl = trk_f; break;
    case 13:
    case 14:
    case 21: /* AppKit / system defined, app (de)activation */
        if (type == 21 && CGEventGetIntegerValueField(e, 64) == 16) {
            /* a process request from the window server / Dock (field 70: 2 hide, from the Dock menu's Hide;
               3 show): today's AppKit does it in the app */
            long long req = CGEventGetIntegerValueField(e, 70);
            if (g_evtrace > 0) {
                int f;
                fprintf(stderr, "[ev] process request %lld:", req);
                for (f = 55; f < 120; f++) {
                    long long v = CGEventGetIntegerValueField(e, (CGEventField)f);
                    if (v) fprintf(stderr, " %d=%lld", f, v);
                }
                fprintf(stderr, "\n");
            }
            /* (macOS 27: the request is in field 69, field 70 says 100) */
            {
                long long r2 = CGEventGetIntegerValueField(e, 69);
                if (req == 2 || (req == 100 && r2 == 2))
                    cgs_app_hide(1);
                else if (req == 3 || (req == 100 && r2 == 3))
                    cgs_app_hide(0);
                /* today's codes (100, 101: the request in field 69) mean nothing to 10.6, which took Kid Pix's first
                   one (101, at launch) for something to quit on: done here, not passed on. PPCX_PASS_PROCREQ: as before
                 */
                /* 101 with 3: the server asks the app to come front (a click in its window while it is not the server's
                   active app - SimCity 4 after its full-screen window came up got no clicks or keys): done, as AppKit
                   would. PPCX_NO_PROCREQ_FRONT=1: not. */
                if (req == 101 && r2 == 3 && !getenv("PPCX_NO_PROCREQ_FRONT")) {
                    extern void appkit_refront(void);
                    appkit_refront();
                    EVLOG("[ev] process request 101 (3): made front\n");
                }
                if (req >= 100 && !getenv("PPCX_PASS_PROCREQ")) {
                    EVLOG("[ev] process request %lld (%lld) kept\n", req, r2);
                    CFRelease(e);
                    return 0;
                }
            }
        }
        if (type == 13) {
            long long st = CGEventGetIntegerValueField(e, 99);
            if (g_evtrace > 0) {
                int f;
                fprintf(stderr, "[ev] type 13:");
                for (f = 0; f < 120; f++) {
                    long long v = CGEventGetIntegerValueField(e, (CGEventField)f);
                    if (v) fprintf(stderr, " %d=%lld", f, v);
                }
                fprintf(stderr, "\n");
            }
            if (st == 1 && g_app_hidden) cgs_app_hide(0); /* the Dock or Cmd-Tab brought the hidden app back */
            if (st == 1 || st == 2) { /* pass only real changes of state */
                extern void clip_ring_note(int, int, int);
                clip_ring_note(9, (int)st, (int)g_app_active);
                if ((st == 1) == (long long)g_app_active) {
                    CFRelease(e);
                    return 0;
                }
                g_app_active = st == 1;
                if (st == 1 && !g_app_hidden && !getenv("PPCX_NO_ACTFRONT")) {
                    void appkit_win_order(void *, int, u32);
                    win_t *ord[MAXWIN];
                    int no = 0, a, b;
                    pthread_mutex_lock(&g_blit_mu);
                    for (a = 0; a < MAXWIN; a++) {
                        win_t *u = &g_windows[a];
                        if (u->wid && u->wid != g_menubar_wid && !u->sitem && u->nswin && u->ordered &&
                            !u->app_hidden && !u->deact_hidden)
                            ord[no++] = u;
                    }
                    for (a = 0; a < no; a++)
                        for (b = a + 1; b < no; b++)
                            if (ord[b]->level < ord[a]->level ||
                                (ord[b]->level == ord[a]->level && ord[b]->seq < ord[a]->seq)) {
                                win_t *t = ord[a];
                                ord[a] = ord[b];
                                ord[b] = t;
                            }
                    for (a = 0; a < no; a++) appkit_win_order(ord[a]->nswin, 1, 0);
                    pthread_mutex_unlock(&g_blit_mu);
                }
            }
        }
        fl = akd_f;
        break;
    default:
        EVLOG("[ev] native type %d not passed on\n", type);
        CFRelease(e);
        return 0;
    }
    if (!fcreate || !fseti) {
        CFRelease(e);
        return 0;
    }
    a[0] = 0;
    if (!(ev = guest_call(c, fcreate, 1, a))) {
        CFRelease(e);
        return 0;
    }
    rec = ev + EVREC;
    p = CGEventGetLocation(e);
    if (g_blue && g_notch_top > 0) p.y -= g_notch_top;
    { /* a click on one of our native status items: on the guest's status item window (status items, above) */
        extern unsigned appkit_sitem_hit(long, CGRect *);
        CGRect sf;
        unsigned sw = 0;
        long hw;
        extern unsigned appkit_sitem_at(double, double, CGRect *);
        if (fl == mouse_f && !getenv("PPCX_NO_SITEMS") && !(g_mbm_on && g_mbm_kind == 0)) {
            /* (other items come and go) */
            if (type == 1 || type == 3) {
                extern void appkit_sitem_refresh(int);
                appkit_sitem_refresh(1);
            }
            hw = (long)CGEventGetIntegerValueField(e, 91);
            if (hw) sw = appkit_sitem_hit(hw, &sf);
            if (!sw) sw = appkit_sitem_at(p.x, p.y, &sf); /* (by place: the item's window is the menu bar's) */
        }
        if (fl == mouse_f && (type == 1 || type == 2))
            EVLOG("[ev] mouse %d: window fields 91=%lld 51=%lld -> status item window %u\n", type,
                CGEventGetIntegerValueField(e, 91), CGEventGetIntegerValueField(e, 51), sw);
        if (sw && win_find(sw) && (type == 1 || type == 3)) mbm_start_sitem(sw, sf);
        g_ev_siw = sw && win_find(sw) ? sw : 0;
        if (g_ev_siw && type == 2 && mbm_held()) {
            EVLOG("[ev] the button is still down: released later\n");
            g_ev_siw = 0;
            CFRelease(e);
            return 0;
        }
    }
    /* (into the guest's bar layout) */
    if (fl == mouse_f && CGEventGetIntegerValueField(e, kCGEventSourceUserData) != MB_MARK) {
        CGPoint p0 = p;
        mbm_map(&p);
        if (p.x != p0.x || p.y != p0.y) {
            if (type != 5 && type != 6) EVLOG("[ev] menu map: %.0f,%.0f -> %.0f,%.0f\n", p0.x, p0.y, p.x, p.y);
        }
    }
    if (fl == mouse_f || fl == scroll_f) {
        wid = ga_of(CGEventGetIntegerValueField(e, 91));
        if (!win_find(wid)) wid = ga_of(CGEventGetIntegerValueField(e, 51));
    } else
        wid = ga_of(CGEventGetIntegerValueField(e, 51));
    if (fl == mouse_f && CGEventGetIntegerValueField(e, kCGEventSourceUserData) == MB_MARK && g_menubar_wid)
        wid = g_menubar_wid;
    w = win_find(wid);
    if (!w) wid = 0;
    /* (a native status item's click: its guest window) */
    if (g_ev_siw) {
        wid = g_ev_siw;
        w = win_find(wid);
    }
    /* the window under the pointer (active Space only) */
    if (fl == mouse_f && !wid && g_app_active && (type == 5 || type == 6 || type == 7 || type == 27)) {
        extern int appkit_win_on_active_space(void *);
        unsigned long best = 0;
        for (i = 0; i < MAXWIN; i++) {
            win_t *u = &g_windows[i];
            if (u->wid && u->ordered && u->wid != g_menubar_wid && (!u->nswin || win_on_active_space(u->wid)) &&
                u->seq >= best && p.x >= u->x && p.y >= u->y && p.x < u->x + u->w && p.y < u->y + u->h) {
                best = u->seq;
                wid = u->wid;
                w = u;
            }
        }
    }
    /* a click in one of the app's windows while another app is active makes this app front, as 10.6's HIToolbox
       did with SetFrontProcess (our windows are not AppKit's, so nothing else does: Finder kept the menu bar and
       the keys after a click in Vue 5 Esprit's window). PPCX_NO_CLICKFRONT=1: not. */
    if ((type == 1 || type == 3) && w && wid != g_menubar_wid && !g_app_hidden && !getenv("PPCX_NO_CLICKFRONT") && ({
            extern int guest_is_front(void);
            guest_is_front() == 0;
        })) {
        /* (asked of the server: no deactivation reaches us when another app is clicked) */
        extern void appkit_refront(void);
        EVLOG("[ev] click in window %llu of the inactive app: made front\n", (u64)wid);
        appkit_refront();
    }
    /* (Mac OS 9 would take a click in a window that macOS moved for one in what it has there itself: wait for the
     * window) */
    if (fl == mouse_f && w && w->astray && type != 5 &&
        CGEventGetIntegerValueField(e, kCGEventSourceUserData) != FOLLOW_MARK) {
        CFRelease(e);
        return 0;
    }
    if ((type == 1 || type == 2 || type == 3) && w && wid != g_menubar_wid && !g_blue && !g_app_hidden)
        front_display((u32)wid);
    /* (into the scaled game window) */
    if (fl == mouse_f || fl == scroll_f) {
        int fw = cgs_fs_map(&p);
        if (fw) {
            wid = (u32)fw;
            w = win_find(wid);
        }
    }
    /* (a window moved by its drag region) */
    if (fl == mouse_f && (type == 1 || type == 2 || type == 6)) dragr_event(c, type, w, p, CGEventGetFlags(e));
    st32(rec + 8, (u32)type);
    put_point(rec + O64(0xc, 0x10), (float)p.x, (float)p.y);
    put_point(rec + O64(0x14, 0x20), w ? (float)p.x - w->x : (float)p.x, w ? (float)p.y - w->y : (float)p.y);
    st64(rec + O64(0x1c, 0x30), CGEventGetTimestamp(e));
    st32(rec + O64(0x24, 0x38), (u32)CGEventGetFlags(e));
    st32(rec + O64(0x28, 0x3c), wid);
    st32(rec + O64(0x2c, 0x40), cgs_cid());
    for (i = 0; fl[i] >= 0; i++) {
        long long v = CGEventGetIntegerValueField(e, fl[i]);
        if (fl == scroll_f && fl[i] == 11 && !v && sd1) v = sd1;
        if (fl == scroll_f && fl[i] == 12 && !v && sd2) v = sd2;
        ev_set_field(c, fseti, ev, fl[i], (u64)v);
    }
    if (fl == mouse_f && wid) {
        ev_set_field(c, fseti, ev, 91, wid);
        ev_set_field(c, fseti, ev, 92, wid);
    }
    if (fl == key_f && fsetuni) {
        UniChar u[8];
        UniCharCount n = 0, k;
        u32 m = guest_scratch_mark(), gu = guest_scratch(16);
        CGEventKeyboardGetUnicodeString(e, 8, &n, u);
        EVLOG("[ev] key type %d code %d flags %llx chars %d:%04x %04x\n", type,
            (int)CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode), (unsigned long long)CGEventGetFlags(e),
            (int)n, n > 0 ? u[0] : 0, n > 1 ? u[1] : 0);
        for (k = 0; k < n && k < 8; k++) st16(gu + 2 * (u32)k, u[k]);
        a[0] = ev;
        a[1] = ga_of(n);
        a[2] = gu;
        if (n) guest_call(c, fsetuni, 3, a);
        guest_scratch_release(m);
        /* NX key data at record +0x6c: charSet / charCode in NeXTSTEP encoding (HIToolbox builds kEventRawKeyDown from
         * them) */
        if ((type == 10 || type == 11) && n == 1) {
            ga_t d = rec + EVDATA;
            u16 cs = 0xffff, cc = 0;
            if (u[0] >= 0xf700 && u[0] <= 0xf703) {
                cs = 1;
                cc = (u16)(0xad + (u[0] == 0xf701 ? 2 : u[0] == 0xf702 ? -1 : u[0] == 0xf703 ? 1 : 0));
            } else if (u[0] < 0x80) {
                cs = 0;
                cc = u[0];
            } else if (u[0] < 0xf700) {
                static const CFStringEncoding encs[] = {kCFStringEncodingNextStepLatin, kCFStringEncodingMacRoman,
                    kCFStringEncodingMacHebrew, kCFStringEncodingMacArabic, kCFStringEncodingMacFarsi,
                    kCFStringEncodingMacGreek, kCFStringEncodingMacCyrillic, kCFStringEncodingMacCentralEurRoman,
                    kCFStringEncodingMacTurkish, kCFStringEncodingMacThai, kCFStringEncodingMacDevanagari,
                    kCFStringEncodingMacArmenian, kCFStringEncodingMacGeorgian};
                CFStringRef str = CFStringCreateWithCharacters(NULL, u, 1);
                UInt8 nb = 0;
                int ei;
                if (str) {
                    for (ei = 0; ei < (int)(sizeof encs / sizeof encs[0]); ei++)
                        if (CFStringGetBytes(str, CFRangeMake(0, 1), encs[ei], 0, false, &nb, 1, NULL) == 1) {
                            cs = 0;
                            cc = nb;
                            break;
                        }
                    CFRelease(str);
                }
            }
            if (cs != 0xffff) {
                st16(d, cs);
                st16(d + 4, cs);
                st16(d + 6, cc);
                st16(d + 10, cc);
            }
        }
    }
    /* tracking data at record +0x6c: event number at +2; 10.6's AppKit reads the
       user data at +0x14 and the tracking number at +0x1c (+4 / +8: NX's, as well);
       64-bit: 8 bytes each, at +0x10 and +0x18 */
    if (fl == trk_f) {
        static u32 num;
        ga_t d = rec + EVDATA;
        u32 tn, ud;
        u64 tu = (u64)CGEventGetIntegerValueField(e, kCGEventSourceUserData);
        tn = (u32)(tu >> 32);
        ud = (u32)tu;
        st16(d + 2, (u16)++num);
        st32(d + 4, tn);
        st32(d + 8, ud);
        if (WSZ == 8) {
            st64(d + 0x10, ud);
            st64(d + 0x18, tn);
        } else {
            st32(d + 0x14, ud);
            st32(d + 0x1c, tn);
        }
    }
    if (fl == akd_f) { /* NX compound event at record +0x6c: subtype, data1, data2 */
        ga_t d = rec + EVDATA;
        st16(d + 2, (u16)CGEventGetIntegerValueField(e, 99));
        st32(d + 4, (u32)CGEventGetIntegerValueField(e, 83));
        st32(d + 8, (u32)CGEventGetIntegerValueField(e, 84));
    }
    if (fl == akd_f)
        EVLOG("[ev] appkit-type %d fields 99=%lld 83=%lld 84=%lld (active %u)\n", type,
            CGEventGetIntegerValueField(e, 99), CGEventGetIntegerValueField(e, 83), CGEventGetIntegerValueField(e, 84),
            g_app_active);
    if (type != 5 && type != 6 && type != 7 && type != 27)
        EVLOG("[ev] -> guest event %08llx type %d at %.0f,%.0f window %llu\n", (u64)ev, type, p.x, p.y, (u64)wid);
    CFRelease(e);
    return ev;
}

void aen_dispatch(cpu_t *c);
int aen_pending(void);

/* our window (not the menu bar) that a click at a global point would reach, 0 if it is another program's; for dnd.c.
   The window server knows: Classic lays a window over the whole display while something is dragged, and other programs'
   windows can be in front of ours */
ga_t cgs_window_at(float gx, float gy) {
    unsigned long best = 0;
    ga_t found = 0;
    int i;
    static int (*find)(u32, u32, int, int, CGPoint *, CGPoint *, u32 *, u32 *);
    static int looked;
    if (!looked) {
        looked = 1;
        *(void **)&find = dlsym(RTLD_DEFAULT, "SLSFindWindowAndOwner");
        if (!find) *(void **)&find = dlsym(RTLD_DEFAULT, "CGSFindWindowAndOwner");
    }
    if (find) {
        CGPoint p = CGPointMake(gx, gy), q;
        u32 w = 0, o = 0;
        if (!find(cgs_native_cid(), 0, 1, 0, &p, &q, &w, &o)) return w && w != g_menubar_wid && win_find(w) ? w : 0;
    }
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wid && w->wid != g_menubar_wid && w->ordered && w->seq >= best && gx >= w->x && gy >= w->y &&
            gx < w->x + w->w && gy < w->y + w->h) {
            best = w->seq;
            found = w->wid;
        }
    }
    return found;
}

/* our windows (not the menu bar), for dnd.c */
int cgs_win_list(u32 *out, int max) {
    int i, n = 0;
    for (i = 0; i < MAXWIN && n < max; i++)
        if (g_windows[i].wid && g_windows[i].wid != g_menubar_wid) out[n++] = g_windows[i].wid;
    return n;
}

int cgs_pointer_in_bar(void) {
    extern int appkit_mouse_location(double *, double *);
    double x, y;
    uint32_t n = 0;
    CGDirectDisplayID d;
    if (!g_app_active || g_app_hidden || !pthread_main_np() || appkit_mouse_location(&x, &y)) return 0;
    return !CGGetDisplaysWithPoint(CGPointMake(x, y), 1, &d, &n) && n && y - CGDisplayBounds(d).origin.y < mbm_host_h();
}

static void nm_look(cpu_t *c) { /* is the pointer in a menu bar? */
    void nm_pointer(cpu_t *, int, int);
    if (!nm_on() || !g_app_active || g_app_hidden || !pthread_main_np()) return;
    nm_pointer(c, cgs_pointer_in_bar(), CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft));
}

/* wake the guest's event pull with nothing queued (an Apple Event is waiting: aen.c) */
void cgs_ev_wake(void) {
    mach_msg_header_t h;
    pthread_mutex_lock(&g_evq_mu);
    if (g_ev_gport && !g_ev_pending) {
        memset(&h, 0, sizeof h);
        h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
        h.msgh_size = sizeof h;
        /* 'OAHE' */
        h.msgh_remote_port = g_ev_gport;
        h.msgh_id = 0x4f414845;
        if (mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) ==
            KERN_SUCCESS)
            g_ev_pending = 1;
    }
    pthread_mutex_unlock(&g_evq_mu);
}

/* ---- the Dock menu (appkit.c builds it natively when the Dock asks): the guest's document windows,
   then the app's own Dock menu items (Carbon: GetApplicationDockTileMenu; Cocoa: the delegate's
   applicationDockMenu: or NSApplication's dockMenu). Guest code runs only here, where the main
   thread asks for its next event: the items are fetched again after each time the Dock asked,
   and a chosen window or item is acted on. PPCX_NO_DOCKMENU=1 leaves the Dock's own menu. ---- */
void cgs_dock_windows(CFMutableArrayRef out) { /* [title, wid] of the ordered-in document windows */
    int i;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        CFStringRef t;
        CFNumberRef n;
        const void *v[2];
        CFArrayRef a;
        if (w->wid)
            TR(1, "[dock] window %llu ordered %d level %d title '%s' %dx%d\n", (u64)w->wid, w->ordered, w->level,
                w->title, (int)w->w, (int)w->h);
        if (!w->wid || !w->ordered || w->level != 0 || !w->title[0] || w->w < 64 || w->h < 48) continue;
        if (!(t = CFStringCreateWithCString(0, w->title, kCFStringEncodingUTF8))) continue;
        n = CFNumberCreate(0, kCFNumberSInt32Type, &w->wid);
        v[0] = t;
        v[1] = n;
        a = CFArrayCreate(0, v, 2, &kCFTypeArrayCallBacks);
        CFArrayAppendValue(out, a);
        CFRelease(a);
        CFRelease(t);
        CFRelease(n);
    }
}

/* the guest menu the items came from (Cocoa: retained NSMenu) */
static ga_t g_dk_menu;
static int g_dk_cocoa;

static ga_t guest_objc(cpu_t *c, const char *fn, int n, ga_t a0, ga_t a1, ga_t a2) {
    static u32 f[3];
    static const char *nm[3] = {"_objc_msgSend", "_sel_registerName", "_objc_getClass"};
    int k = !strcmp(fn, "msg") ? 0 : !strcmp(fn, "sel") ? 1 : 2;
    ga_t a[3] = {a0, a1, a2};
    if (!f[k]) f[k] = guest_sym("libobjc.A.dylib", nm[k]);
    return f[k] ? guest_call(c, f[k], n, a) : 0;
}

static ga_t guest_selector(cpu_t *c, const char *s) {
    u32 m = guest_scratch_mark();
    ga_t r = guest_objc(c, "sel", 1, guest_strdup(s), 0, 0);
    guest_scratch_release(m);
    return r;
}

/* Asks the guest for its Dock menu (Carbon's SetApplicationDockTileMenu, Cocoa's applicationDockMenu:) and gives
   its items to the native Dock tile. */
static void dock_fetch(cpu_t *c) {
    extern void appkit_dock_items(CFArrayRef items);
    static u32 fdock, fcount, ftext, fattr, fen, frel;
    CFMutableArrayRef items = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    ga_t menu = 0, a[4];
    u32 m = guest_scratch_mark(), n, i, gp = guest_scratch(16);
    int cocoa = 0;
    if (!fdock) {
        fdock = guest_sym("HIToolbox", "_GetApplicationDockTileMenu");
        fcount = guest_sym("HIToolbox", "_CountMenuItems");
        ftext = guest_sym("HIToolbox", "_CopyMenuItemTextAsCFString");
        fattr = guest_sym("HIToolbox", "_GetMenuItemAttributes");
        fen = guest_sym("HIToolbox", "_IsMenuItemEnabled");
        frel = guest_sym("CoreFoundation", "_CFRelease");
    }
    if (g_dk_cocoa && g_dk_menu) guest_objc(c, "msg", 2, g_dk_menu, guest_selector(c, "release"), 0);
    g_dk_menu = 0;
    g_dk_cocoa = 0;
    /* Cocoa: [[NSApp delegate] applicationDockMenu:NSApp], else NSApp's dockMenu outlet */
    if (guest_sym("AppKit", "_NSApp")) {
        ga_t app = ldp(guest_sym("AppKit", "_NSApp")), del;
        if (app) {
            del = guest_objc(c, "msg", 2, app, guest_selector(c, "delegate"), 0);
            if (del && (guest_objc(c, "msg", 3, del, guest_selector(c, "respondsToSelector:"),
                            guest_selector(c, "applicationDockMenu:")) &
                           0xff))
                menu = guest_objc(c, "msg", 3, del, guest_selector(c, "applicationDockMenu:"), app);
            if (!menu && (guest_objc(c, "msg", 3, app, guest_selector(c, "respondsToSelector:"),
                              guest_selector(c, "_dockMenu")) &
                             0xff))
                menu = guest_objc(c, "msg", 2, app, guest_selector(c, "_dockMenu"), 0);
            if (menu) {
                cocoa = 1;
                guest_objc(c, "msg", 2, menu, guest_selector(c, "retain"), 0);
            }
        }
    }
    if (!menu && fdock) menu = guest_call(c, fdock, 0, a);
    if (menu && cocoa) {
        n = guest_objc(c, "msg", 2, menu, guest_selector(c, "numberOfItems"), 0);
        for (i = 0; i < n && i < 64; i++) {
            ga_t it = guest_objc(c, "msg", 3, menu, guest_selector(c, "itemAtIndex:"), i);
            u32 sep, en;
            ga_t gt;
            CFStringRef t = 0;
            int flags;
            if (!it) continue;
            sep = guest_objc(c, "msg", 2, it, guest_selector(c, "isSeparatorItem"), 0) & 0xff;
            en = guest_objc(c, "msg", 2, it, guest_selector(c, "isEnabled"), 0) & 0xff;
            u32 hid = guest_objc(c, "msg", 2, it, guest_selector(c, "isHidden"), 0) & 0xff;
            ga_t st = guest_objc(c, "msg", 2, it, guest_selector(c, "state"), 0);
            gt = guest_objc(c, "msg", 2, it, guest_selector(c, "title"), 0);
            if (gt) t = guest_cfstring_native(c, gt);
            flags = (sep ? 2 : 0) | (en ? 1 : 0) | (st ? 4 : 0) | (hid ? 8 : 0);
            {
                CFNumberRef fl = CFNumberCreate(0, kCFNumberIntType, &flags);
                const void *v[2] = {t ? (CFTypeRef)t : (CFTypeRef)CFSTR(""), fl};
                CFArrayRef e = CFArrayCreate(0, v, 2, &kCFTypeArrayCallBacks);
                CFArrayAppendValue(items, e);
                CFRelease(e);
                CFRelease(fl);
            }
            if (t) CFRelease(t);
        }
    } else if (menu && fcount && ftext) {
        a[0] = menu;
        n = (u16)guest_call(c, fcount, 1, a);
        for (i = 1; i <= n && i <= 64; i++) {
            CFStringRef t = 0;
            int flags = 0;
            u32 attr = 0;
            stp(gp, 0);
            a[0] = menu;
            a[1] = i;
            a[2] = gp;
            if (!(short)guest_call(c, ftext, 3, a) && ldp(gp)) {
                t = guest_cfstring_native(c, ldp(gp));
                a[0] = ldp(gp);
                guest_call(c, frel, 1, a);
            }
            if (fattr) {
                st32(gp + 8, 0);
                a[0] = menu;
                a[1] = i;
                a[2] = gp + 8;
                guest_call(c, fattr, 3, a);
                attr = ld32(gp + 8);
            }
            if (fen) {
                a[0] = menu;
                a[1] = i;
                flags |= (guest_call(c, fen, 2, a) & 0xff) ? 1 : 0;
            }
            if (attr & 0x40) flags |= 2; /* kMenuItemAttrSeparator */
            if (attr & 0x4000) flags |= 8; /* kMenuItemAttrHidden */
            {
                CFNumberRef fl = CFNumberCreate(0, kCFNumberIntType, &flags);
                const void *v[2] = {t ? (CFTypeRef)t : (CFTypeRef)CFSTR(""), fl};
                CFArrayRef e = CFArrayCreate(0, v, 2, &kCFTypeArrayCallBacks);
                CFArrayAppendValue(items, e);
                CFRelease(e);
                CFRelease(fl);
            }
            if (t) CFRelease(t);
        }
    }
    g_dk_menu = menu;
    g_dk_cocoa = cocoa;
    guest_scratch_release(m);
    appkit_dock_items(items);
    CFRelease(items);
}

static volatile ga_t g_unmin_wid;

void cgs_win_minimized(ga_t wid, int state) {
    win_t *w = win_find(wid);
    if (w) w->minimized = state;
    if (g_unmin_wid == wid) g_unmin_wid = 0;
}

/* Check whether the host Dock restored a minimized window (kCGWindowIsOnscreen 0 -> 1);
   wakes the guest event loop so dock_poll deminiaturizes it in guest AppKit/HIToolbox. */
int cgs_check_minimized(void) {
    int i, any = 0;
    for (i = 0; i < MAXWIN; i++) {
        ga_t wid = g_windows[i].wid;
        int st = g_windows[i].minimized;
        if (!wid || !st) continue;
        any = 1;
        CFArrayRef arr = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, (CGWindowID)wid);
        int on = 0;
        if (arr) {
            if (CFArrayGetCount(arr) > 0) {
                CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(arr, 0);
                CFBooleanRef b = d ? (CFBooleanRef)CFDictionaryGetValue(d, kCGWindowIsOnscreen) : 0;
                on = b == kCFBooleanTrue;
            }
            CFRelease(arr);
        }
        if (st == 1 && !on)
            g_windows[i].minimized = 2;
        else if (st == 2 && on) {
            g_windows[i].minimized = 0;
            g_unmin_wid = wid;
            {
                extern void appkit_refront(void);
                appkit_refront();
            }
            cgs_ev_wake();
        }
    }
    return any;
}

/* A window picked in the Dock menu: brought to the front by the guest itself, out of the Dock if it is there. */
static void dock_select_window(cpu_t *c, ga_t wid) {
    static u32 fhw, fcol, fsel;
    ga_t a[2], w = 0;
    if (!fhw) {
        fhw = guest_sym("HIToolbox", "_HIWindowFromCGWindowID");
        fcol = guest_sym("HIToolbox", "_CollapseWindow");
        fsel = guest_sym("HIToolbox", "_SelectWindow");
    }
    if (guest_sym("AppKit", "_NSApp")) { /* Cocoa: deminiaturize if needed, then makeKeyAndOrderFront: */
        ga_t app = ldp(guest_sym("AppKit", "_NSApp")),
             nw = app ? guest_objc(c, "msg", 3, app, guest_selector(c, "windowWithWindowNumber:"), wid) : 0;
        if (nw) {
            if (guest_objc(c, "msg", 2, nw, guest_selector(c, "isMiniaturized"), 0) & 0xff)
                guest_objc(c, "msg", 3, nw, guest_selector(c, "deminiaturize:"), 0);
            guest_objc(c, "msg", 3, nw, guest_selector(c, "makeKeyAndOrderFront:"), 0);
            return;
        }
    }
    if (fhw) {
        a[0] = wid;
        w = guest_call(c, fhw, 1, a);
        if (w) {
            if (fcol) {
                a[0] = w;
                a[1] = 0;
                guest_call(c, fcol, 2, a);
            }
            if (fsel) {
                a[0] = w;
                guest_call(c, fsel, 1, a);
            }
        }
    }
}

static void dock_restore_window(cpu_t *c, ga_t wid) {
    win_t *rw = win_find(wid);
    if (rw) rw->ordered = 0;
    dock_select_window(c, wid);
}

static void dock_item(cpu_t *c, int i) { /* the guest Dock menu's item i (0-based) chosen */
    static u32 fcmd, fproc;
    if (!g_dk_menu) return;
    if (g_dk_cocoa) { /* [NSApp sendAction:[it action] to:[it target] from:it] */
        ga_t it = guest_objc(c, "msg", 3, g_dk_menu, guest_selector(c, "itemAtIndex:"), (u32)i),
             app = ldp(guest_sym("AppKit", "_NSApp"));
        ga_t act, tgt, a[5];
        if (!it || !app) return;
        act = guest_objc(c, "msg", 2, it, guest_selector(c, "action"), 0);
        tgt = guest_objc(c, "msg", 2, it, guest_selector(c, "target"), 0);
        if (!act) return;
        a[0] = app;
        a[1] = guest_selector(c, "sendAction:to:from:");
        a[2] = act;
        a[3] = tgt;
        a[4] = it;
        guest_call(c, guest_sym("libobjc.A.dylib", "_objc_msgSend"), 5, a);
        return;
    }
    if (!fcmd) {
        fcmd = guest_sym("HIToolbox", "_GetMenuItemCommandID");
        fproc = guest_sym("HIToolbox", "_ProcessHICommand");
    }
    /* ProcessHICommand({ attributes, commandID, menu { menuRef, index } }) */
    if (fcmd && fproc) {
        u32 m = guest_scratch_mark(), hc = guest_scratch(24);
        ga_t a[3];
        a[0] = g_dk_menu;
        a[1] = (u32)i + 1;
        a[2] = hc + 4;
        guest_call(c, fcmd, 3, a);
        st32(hc, 0);
        stp(hc + 8, g_dk_menu);
        st16(hc + 8 + WSZ, (u16)(i + 1));
        a[0] = hc;
        guest_call(c, fproc, 1, a);
        guest_scratch_release(m);
    }
}

static void dock_poll(cpu_t *c) {
    extern int appkit_dock_take(ga_t * wid, int *item, int *asked);
    static double last;
    ga_t wid = 0, uw;
    int item = -1, asked = 0;
    struct timeval tv;
    double now;
    if (!pthread_main_np()) return;
    if ((uw = g_unmin_wid) != 0) {
        g_unmin_wid = 0;
        dock_restore_window(c, uw);
    }
    if (!g_appkit_on || getenv("PPCX_NO_DOCKMENU")) return;
    if (!appkit_dock_take(&wid, &item, &asked) && !asked) {
        gettimeofday(&tv, 0);
        now = tv.tv_sec + tv.tv_usec / 1e6;
        if (last && now - last < 5) return; /* (fetched at start and every 5 s; again after the Dock asked) */
        last = now;
    }
    if (wid) dock_select_window(c, wid);
    if (item >= 0) dock_item(c, item);
    dock_fetch(c);
}

/* One key-down at a time. 10.6's HIToolbox takes every event the window server has into its own queue
   whenever the app looks for one, and its text input works out a typed key's accent (dead keys) as the key
   is posted - or, when key events are still waiting in the queue ahead of it, as it is taken off. On a
   real Mac the app finished each key before the next came; here keys pile up (Pages takes most of a
   second per key, more for a dead key), and the deferred working-out went wrong: Option-U U Y read "üÿ"
   in iWork's text, and after Option-E E a "´" stayed in front of every letter that followed.
   So a key-down is handed over only when every key-down and modifier change handed over before it is
   done with: through the text input (TSMProcessRawKeyEvent returned: cgs_tsm_key_end, guest.c), or -
   for one the app took off HIToolbox's queue (KeyEventDeQueuedObserver: cgs_key_dequeued) and did not
   give the text input within 0.5 s, a key in a list, say - when the app next waits for events
   (cgs_guest_idle). (Pages waits briefly between taking a key and typing it: done at once, a dead key
   still went wrong.) Shortcuts (Command or Control) are not waited for. 5 s at most.
   An app that reads keys without HIToolbox's queue (a game polling GetKeys) is held 150 ms at most until
   it has used the text input once. Key-ups, modifier changes, mouse and other events pass as before.
   Only around a dead key, though (one on this Mac's keyboard layout that types nothing by itself: the key
   after it and the one after that wait): keys one at a time everywhere made Keynote's slide text take ~2 s
   a key, where it otherwise types a burst in one go. PPCX_KEYGATE=all: every key-down waits.
   PPCX_NO_KEYGATE=1: as before. */
#include <Carbon/Carbon.h>
static int g_kd_seq; /* key-downs still to hand over one at a time (after a dead key) */
/* a dead key on this Mac's current keyboard layout: no characters, and a dead-key state after it */
/* (Text Input Sources must be asked on the main thread today - dispatch_assert_queue, a SIGTRAP otherwise:
   Photoshop CS2 takes events on another thread too, its "user cancelled?" checks, and crashed there when a
   key came while the layout was due to be looked at again. Other threads use the layout the main thread
   last read; before it has read one, no key is taken for a dead key.) */
static pthread_mutex_t g_lay_mu = PTHREAD_MUTEX_INITIALIZER;

/* Is this key a dead key (an accent that waits for its letter) in this Mac's keyboard layout? */
static int host_dead_key(CGEventRef e) {
    static CFDataRef lay;
    static double when;
    double t = CFAbsoluteTimeGetCurrent();
    UInt32 dead = 0, mods = 0;
    UniCharCount len = 0;
    UniChar u[8];
    OSStatus st;
    CGEventFlags f = CGEventGetFlags(e);
    int code = (int)CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode);
    CFDataRef l;
    if (code < 0 || code > 127) return 0;
    /* (the layout may change: looked at again every 2 s at most) */
    if (pthread_main_np() && (!lay || t - when > 2)) {
        TISInputSourceRef src = TISCopyCurrentKeyboardLayoutInputSource();
        CFDataRef nl = 0, old;
        when = t;
        if (src) {
            nl = (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData);
            if (nl) CFRetain(nl);
            CFRelease(src);
        }
        pthread_mutex_lock(&g_lay_mu);
        old = lay;
        lay = nl;
        pthread_mutex_unlock(&g_lay_mu);
        if (old) CFRelease(old);
    }
    pthread_mutex_lock(&g_lay_mu);
    l = lay;
    if (l) CFRetain(l);
    pthread_mutex_unlock(&g_lay_mu);
    if (!l) return 0;
    if (f & kCGEventFlagMaskShift) mods |= shiftKey >> 8;
    if (f & kCGEventFlagMaskAlphaShift) mods |= alphaLock >> 8;
    if (f & kCGEventFlagMaskAlternate) mods |= optionKey >> 8;
    if (f & kCGEventFlagMaskControl) mods |= controlKey >> 8;
    if (f & kCGEventFlagMaskCommand) mods |= cmdKey >> 8;
    st = UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(l), (UInt16)code, kUCKeyActionDown, mods,
        (UInt32)CGEventGetIntegerValueField(e, kCGKeyboardEventKeyboardType), 0, &dead, 8, &len, u);
    CFRelease(l);
    return st == noErr && len == 0 && dead != 0;
}

static int g_kd_out; /* key-downs and modifier changes handed over and not done with */
/* of those, taken off HIToolbox's queue and not through the text input yet */
static int g_kd_deq;
static int g_tsm_busy, g_tsm_seen; /* the text input: working on a key now / used at all */
static double g_kd_given_t, g_kd_deq_t; /* (the last handed over / taken off the queue) */

int cgs_kdgate_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_KEYGATE");
    return v;
}

static void kd_check(void) { /* the next key-down may go: the app is woken for it */
    if (g_kd_out || g_tsm_busy) return;
    pthread_mutex_lock(&g_evq_mu);
    if (g_evq_h != g_evq_t && CGEventGetType(g_event_queue[g_evq_h]) == kCGEventKeyDown) {
        g_ev_pending = 0;
        ev_wake_locked();
    }
    pthread_mutex_unlock(&g_evq_mu);
}

void cgs_guest_idle(void) { /* (mach.c: the main thread waits for a message) */
    if (g_tsm_busy || !g_kd_deq || CFAbsoluteTimeGetCurrent() - g_kd_deq_t < 0.5) return;
    g_kd_out -= g_kd_deq;
    if (g_kd_out < 0) g_kd_out = 0;
    g_kd_deq = 0;
    EVLOG("[ev] the app waits: keys it took without the text input done (%d to go)\n", g_kd_out);
    kd_check();
}

void cgs_key_dequeued(void) {
    if (g_kd_deq < g_kd_out) {
        g_kd_deq++;
        g_kd_deq_t = CFAbsoluteTimeGetCurrent();
    }
}

void cgs_tsm_key_begin(void) {
    g_tsm_seen = 1;
    g_tsm_busy++;
}

void cgs_tsm_key_end(void) {
    if (g_tsm_busy > 0) g_tsm_busy--;
    if (g_kd_out > 0) g_kd_out--;
    if (g_kd_deq > 0) g_kd_deq--;
    EVLOG("[ev] text input: a key done (%d to go)\n", g_kd_out);
    kd_check();
}

/* The next event of the queue, or 0; while a key is still being worked on (g_kd_out, g_tsm_busy) later keys stay in
   the queue, so that typed text keeps its order. */
static CGEventRef ev_pop_gated(void) {
    static int all = -1;
    if (all < 0) {
        const char *e = getenv("PPCX_KEYGATE");
        all = e && !strcmp(e, "all");
    }
    /* (a key-down marked as text - textin.c, typed Unicode on key code 0 - goes into the app at once when taken,
       not through its queue: it waits for the keys before it as well, or Pages, still on those, got the text
       first: "Üïöé€日本ncd  abc") */
    int text = 0;
    if (cgs_kdgate_on() && (g_kd_out || g_tsm_busy)) {
        pthread_mutex_lock(&g_evq_mu);
        if (g_evq_h != g_evq_t && CGEventGetType(g_event_queue[g_evq_h]) == kCGEventKeyDown &&
            CGEventGetIntegerValueField(g_event_queue[g_evq_h], kCGEventSourceUserData) == 0x7458544eLL)
            text = 1;
        pthread_mutex_unlock(&g_evq_mu);
    }
    if (cgs_kdgate_on() && (g_kd_seq > 0 || all || text) && (g_kd_out || g_tsm_busy)) {
        int hold = 0;
        pthread_mutex_lock(&g_evq_mu);
        if (g_evq_h != g_evq_t && CGEventGetType(g_event_queue[g_evq_h]) == kCGEventKeyDown) hold = 1;
        pthread_mutex_unlock(&g_evq_mu);
        if (hold) {
            if (CFAbsoluteTimeGetCurrent() - g_kd_given_t < (g_tsm_seen ? 5.0 : 0.15)) {
                EVLOG("[ev] key-down held: %d not done, text input %s\n", g_kd_out, g_tsm_busy ? "busy" : "idle");
                return 0;
            }
            EVLOG("[ev] key-down let through: %d not done, text input %s\n", g_kd_out, g_tsm_busy ? "busy" : "idle");
            g_kd_out = g_kd_deq = 0;
            g_tsm_busy = 0;
        }
    }
    return ev_pop();
}

/* ---- Carbon hot keys (RegisterEventHotKey): 10.6's window server turned a registered key into a hot-key
   event; HIToolbox's calls to set them (CGSSetHotKeyWithExclusion) reach no window server here, so the
   application got the plain key and never kEventHotKeyPressed (tests/ppc/hkq: F6 came as a raw key down).
   While the application is in front, a key down (not a repeat) with exactly a registered hot key's code and
   modifiers is given as kEventHotKeyPressed to its target instead, and its key up as kEventHotKeyReleased.
   (In the background nothing arrives, as before.) PPCX_NO_HOTKEYS=1: as before. ---- */
typedef struct {
    u32 code, mods, sig, id;
    ga_t target, ref;
    int down;
    u32 nid;
    void *nref;
} hotkey_t;

static hotkey_t g_hk[64];
static int g_nhk;
static pthread_mutex_t g_hk_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread ga_t t_hk[6];

int cgs_hotkeys_on(void) {
    return !getenv("PPCX_NO_HOTKEYS");
}

/* RegisterEventHotKey(keyCode, modifiers, EventHotKeyID {signature, id} (r5, r6), target, options, EventHotKeyRef *out)
 */
void cgs_hk_register_fix(cpu_t *c) {
    int k;
    for (k = 0; k < 5; k++) t_hk[k] = ga_of(c->gpr[3 + k]);
    t_hk[5] = ga_of(c->gpr[O64(9, 8)]);
    /* (64-bit: the ID in r5) */
    if (WSZ == 8) {
        t_hk[4] = ga_of(c->gpr[6]);
        t_hk[3] = ga_of(c->gpr[5]);
        t_hk[2] = ga_of(((u64)c->gpr[5] >> 32));
    }
}

/* Global: 10.6's hot keys worked while another application was in front. The same key is also registered with
   this Mac (Carbon RegisterEventHotKey in ppcx itself, which needs no permission); when it fires, its press or
   release goes into the event queue as a plain key event, and hk_take turns that into the guest's hot-key event
   as for a key typed in the app. While the key is registered here, the window server gives it to nobody else,
   the front app included, as on 10.6. PPCX_NO_GLOBALHK=1: only while the app is in front. */
static int hk_global_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_GLOBALHK");
    return v;
}

/* This Mac's handler for hot keys (Carbon events): a key registered for the guest was pressed or let go while
   another app is in front; the guest gets the key event. */
static OSStatus hk_native(EventHandlerCallRef hr, EventRef e, void *u) {
    EventHotKeyID hid;
    int k, down = GetEventKind(e) == kEventHotKeyPressed;
    u32 code = 0, mods = 0, found = 0;
    (void)hr;
    (void)u;
    if (GetEventParameter(e, kEventParamDirectObject, typeEventHotKeyID, NULL, sizeof hid, NULL, &hid) ||
        hid.signature != 'BhHK')
        return eventNotHandledErr;
    pthread_mutex_lock(&g_hk_mu);
    for (k = 0; k < g_nhk; k++)
        if (g_hk[k].nid == hid.id) {
            code = g_hk[k].code;
            mods = g_hk[k].mods;
            found = 1;
            break;
        }
    pthread_mutex_unlock(&g_hk_mu);
    if (!found) return eventNotHandledErr;
    {
        CGEventRef ke = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, down);
        CGEventFlags f = 0;
        if (!ke) return noErr;
        if (mods & 0x100) f |= kCGEventFlagMaskCommand;
        if (mods & 0x200) f |= kCGEventFlagMaskShift;
        if (mods & 0x800) f |= kCGEventFlagMaskAlternate;
        if (mods & 0x1000) f |= kCGEventFlagMaskControl;
        CGEventSetFlags(ke, f);
        pthread_mutex_lock(&g_evq_mu);
        if ((g_evq_t + 1) % EVQ == g_evq_h)
            CFRelease(ke);
        else
            evq_put_locked(ke);
        ev_wake_locked();
        pthread_mutex_unlock(&g_evq_mu);
    }
    EVLOG("[ev] this Mac's hot key %u: key %u %s\n", (unsigned)hid.id, code, down ? "down" : "up");
    return noErr;
}

static void hk_native_register(void *v) { /* (main thread) */
    static int installed;
    u32 nid = (u32)(uintptr_t)v;
    int k;
    u32 code = 0, mods = 0, found = 0;
    EventHotKeyRef r = NULL;
    OSStatus st;
    if (!installed) {
        EventTypeSpec ts[2] = {{kEventClassKeyboard, kEventHotKeyPressed}, {kEventClassKeyboard, kEventHotKeyReleased}};
        installed = InstallApplicationEventHandler(NewEventHandlerUPP(hk_native), 2, ts, NULL, NULL) == noErr ? 1 : -1;
    }
    if (installed < 0) return;
    pthread_mutex_lock(&g_hk_mu);
    for (k = 0; k < g_nhk; k++)
        if (g_hk[k].nid == nid) {
            code = g_hk[k].code;
            mods = g_hk[k].mods;
            found = 1;
            break;
        }
    pthread_mutex_unlock(&g_hk_mu);
    if (!found) return;
    /* not this Mac's own shortcuts: screenshots (Cmd-Shift-3/4/5, with or without Control), Spotlight and input
       sources (Cmd/Control-Space), the app switcher (Cmd-Tab). Zoo Tycoon 2 registers Cmd-Shift-3: taken here, the
       user's screenshots would not work while it runs. Those keep working only while the app is in front. */
    if (((code == 20 || code == 21 || code == 23) && (mods & 0x300) == 0x300) || (code == 49 && (mods & 0x1100)) ||
        (code == 48 && (mods & 0x100))) {
        EVLOG("[ev] hot key %u (code %u modifiers %04x) is a system shortcut: not registered with this Mac\n", nid,
            code, mods);
        return;
    }
    st = RegisterEventHotKey(code, mods & 0x1b00, (EventHotKeyID){'BhHK', nid}, GetApplicationEventTarget(), 0, &r);
    EVLOG("[ev] hot key %u (code %u modifiers %04x) registered with this Mac: %d\n", nid, code, mods, (int)st);
    pthread_mutex_lock(&g_hk_mu);
    for (k = 0; k < g_nhk; k++)
        if (g_hk[k].nid == nid) {
            g_hk[k].nref = st ? NULL : r;
            r = NULL;
            break;
        }
    pthread_mutex_unlock(&g_hk_mu);
    if (r && !st) UnregisterEventHotKey(r); /* (unregistered meanwhile) */
}

static void hk_native_unregister(void *r) {
    UnregisterEventHotKey((EventHotKeyRef)r);
}

/* After the guest's RegisterEventHotKey: notes the key and registers it with this Mac too, so that it works while
   another app is in front. */
void cgs_hk_register_ret(cpu_t *c, ga_t a0) {
    static u32 next_nid = 1;
    u32 nid = 0;
    (void)a0;
    if (c->gpr[3]) return;
    pthread_mutex_lock(&g_hk_mu);
    if (g_nhk < 64) {
        hotkey_t *h = &g_hk[g_nhk++];
        h->code = t_hk[0];
        h->mods = t_hk[1];
        h->sig = t_hk[2];
        h->id = t_hk[3];
        h->target = t_hk[4];
        h->ref = t_hk[5] && mem_mapped(t_hk[5], WSZ) ? ldp(t_hk[5]) : 0;
        h->down = 0;
        h->nref = NULL;
        h->nid = nid = next_nid++;
    }
    pthread_mutex_unlock(&g_hk_mu);
    if (nid && hk_global_on()) {
        if (pthread_main_np())
            hk_native_register((void *)(uintptr_t)nid);
        else
            dispatch_async_f(dispatch_get_main_queue(), (void *)(uintptr_t)nid, hk_native_register);
    }
    EVLOG("[ev] hot key registered: code %llu modifiers %04llx id '%.4s' %llu\n", (u64)t_hk[0], (u64)t_hk[1],
        (const char *)&(u32){htonl(t_hk[2])}, (u64)t_hk[3]);
}

void cgs_hk_unregister_fix(cpu_t *c) { /* UnregisterEventHotKey(EventHotKeyRef) */
    int k;
    pthread_mutex_lock(&g_hk_mu);
    void *nref = NULL;
    for (k = 0; k < g_nhk; k++)
        if (g_hk[k].ref && g_hk[k].ref == ga_of(c->gpr[3])) {
            nref = g_hk[k].nref;
            g_hk[k] = g_hk[--g_nhk];
            break;
        }
    pthread_mutex_unlock(&g_hk_mu);
    if (nref) {
        if (pthread_main_np())
            hk_native_unregister(nref);
        else
            dispatch_async_f(dispatch_get_main_queue(), nref, hk_native_unregister);
    }
}

/* Is this key event one of the guest's hot keys? Then its handler gets kEventHotKeyPressed or kEventHotKeyReleased
   instead of the app the key. 1: taken. */
static int hk_take(cpu_t *c, CGEventRef e, int ty) {
    static u32 fcreate, fset, fpost, fq, frel;
    u32 code = (u32)CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode), mods = 0, sig = 0, id = 0;
    ga_t tgt = 0;
    CGEventFlags f = CGEventGetFlags(e);
    int k, hit = -1;
    if (!g_nhk || !cgs_hotkeys_on()) return 0;
    if (f & kCGEventFlagMaskCommand) mods |= 0x100;
    if (f & kCGEventFlagMaskShift) mods |= 0x200;
    if (f & kCGEventFlagMaskAlternate) mods |= 0x800;
    if (f & kCGEventFlagMaskControl) mods |= 0x1000;
    pthread_mutex_lock(&g_hk_mu);
    for (k = 0; k < g_nhk; k++) {
        hotkey_t *h = &g_hk[k];
        if (h->code != code) continue;
        if (ty == kCGEventKeyDown && (h->mods & 0x1b00) == mods) {
            if (CGEventGetIntegerValueField(e, kCGKeyboardEventAutorepeat)) {
                hit = -2;
                break;
            }
            h->down = 1;
            hit = k;
            break;
        }
        if (ty == kCGEventKeyUp && h->down) {
            h->down = 0;
            hit = k;
            break;
        }
    }
    if (hit >= 0) {
        sig = g_hk[hit].sig;
        id = g_hk[hit].id;
        tgt = g_hk[hit].target;
    }
    pthread_mutex_unlock(&g_hk_mu);
    if (hit == -2) return 1; /* (a repeat of a hot key: dropped, as the window server did) */
    if (hit < 0) return 0;
    if (!fcreate) {
        fcreate = guest_sym("HIToolbox", "_CreateEvent");
        fset = guest_sym("HIToolbox", "_SetEventParameter");
        fpost = guest_sym("HIToolbox", "_PostEventToQueue");
        fq = guest_sym("HIToolbox", "_GetMainEventQueue");
        frel = guest_sym("HIToolbox", "_ReleaseEvent");
    }
    if (!fcreate || !fset || !fpost || !fq || !frel) return 0;
    {
        u32 m = guest_scratch_mark(), out = guest_scratch(WSZ), hid = guest_scratch(8), tp = guest_scratch(WSZ);
        ga_t a[7], ev;
        u64 f1 = c->fpr[1];
        stp(out, 0);
        st32(hid, sig);
        st32(hid + 4, id);
        stp(tp, tgt);
        c->fpr[1] = 0; /* (EventTime when: 0.0, in f1 and shadowed in r6-r7) */
        a[0] = 0;
        a[1] = 'keyb';
        a[2] = ty == kCGEventKeyDown ? 5 /* kEventHotKeyPressed */ : 6 /* kEventHotKeyReleased */;
        a[3] = 0;
        a[4] = 0;
        a[5] = 0;
        a[6] = out;
        if (WSZ == 8) a[5] = out; /* (the time takes one register) */
        if (!guest_call(c, fcreate, 7, a) && (ev = ldp(out))) {
            a[0] = ev;
            a[1] = '----';
            a[2] = 'hkid';
            a[3] = 8;
            a[4] = hid;
            guest_call(c, fset, 5, a);
            if (tgt) {
                a[0] = ev;
                a[1] = 'ptrg';
                a[2] = 'etrg';
                a[3] = WSZ;
                a[4] = tp;
                guest_call(c, fset, 5, a);
            }
            a[0] = guest_call(c, fq, 0, a);
            a[1] = ev;
            a[2] = 1 /* kEventPriorityStandard */;
            guest_call(c, fpost, 3, a);
            a[0] = ev;
            guest_call(c, frel, 1, a);
        }
        c->fpr[1] = f1;
        guest_scratch_release(m);
    }
    EVLOG("[ev] key %u (modifiers %04x) given as hot key %s\n", code, mods,
        ty == kCGEventKeyDown ? "pressed" : "released");
    return 1;
}

/* The next event for the guest's CGEventCreateNextEvent, as a guest event object; 0 when there is none. Before
   that, the work that waits for the guest's main thread: menus, Dock, clipboard, Apple Events, drops. */
static ga_t ev_next_guest(cpu_t *c) {
    CGEventRef e;
    ga_t ev;
    void clip_service(cpu_t *);
    /* (Classic publishes no menu bar: mb_publish) */
    if (g_blue) {
        void clip_start(cpu_t *);
        clip_start(c);
    }
    nm_service(c);
    nm_look(c);
    dock_poll(c);
    clip_service(c);
    aen_dispatch(c);
    if (!g_blue) {
        void dnd_dispatch(cpu_t *);
        dnd_dispatch(c);
    }
    {
        void sr_dispatch(cpu_t *);
        sr_dispatch(c);
    }
    {
        void textin_dispatch(cpu_t *);
        textin_dispatch(c);
    }
    {
        void ax_dispatch(cpu_t *);
        ax_dispatch(c);
    }
    {
        void gl_present_pending(void);
        gl_present_pending();
    }
    while ((e = ev_pop_gated())) {
        int ty = (int)CGEventGetType(e);
        int counted =
            (ty == kCGEventKeyDown && !(CGEventGetFlags(e) & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl))) ||
            ty == kCGEventFlagsChanged;
        int dead = ty == kCGEventKeyDown && cgs_kdgate_on() && host_dead_key(e);
        if ((ty == kCGEventKeyDown || ty == kCGEventKeyUp) && hk_take(c, e, ty)) {
            CFRelease(e);
            continue;
        }
        {
            int textin_cgkey(cpu_t *, CGEventRef);
            if (ty == kCGEventKeyDown && textin_cgkey(c, e)) {
                CFRelease(e);
                continue;
            }
        }
        if ((ev = ev_to_guest(c, e))) {
            if (counted) {
                g_kd_out++;
                g_kd_given_t = CFAbsoluteTimeGetCurrent();
            }
            if (ty == kCGEventKeyDown) {
                if (dead) {
                    g_kd_seq = 2;
                    EVLOG("[ev] a dead key: the next keys one at a time\n");
                } else if (g_kd_seq > 0)
                    g_kd_seq--;
            }
            return ev;
        }
    }
    return 0;
}

/* ---- the menu bar on macOS 26+: the guest's titles to the host's AppKit. Main thread only (guest calls into
 * HIToolbox). ---- */
#define MB_MAXT 40

static CFStringRef mb_app_name(void) {
    static CFStringRef nm;
    if (!nm) {
        const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path, *b = strrchr(p, '/'), *m;
        char s[256];
        snprintf(s, sizeof s, "%s", b ? b + 1 : p);
        if ((m = strrstr(p, ".app/Contents/MacOS/"))) {
            const char *s0 = m;
            while (s0 > p && s0[-1] != '/') s0--;
            snprintf(s, sizeof s, "%.*s", (int)(m - s0), s0);
        }
        nm = CFStringCreateWithCString(0, s, kCFStringEncodingUTF8);
    }
    return nm;
}

/* is this title the application menu's: the app's name, or (10.5, which titles that menu; 10.6 leaves it empty) its
   bundle's or its program's, when the .app was renamed? */
static int mb_is_app_title(CFStringRef s) {
    static CFStringRef bn, xn;
    if (!xn) {
        const char *e = getenv("OAH_GUEST_EXE"), *p = e && *e ? e : g_exe_path, *b = strrchr(p, '/'),
                   *m = strrstr(p, ".app/Contents/MacOS/");
        if (m) {
            CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)p, (CFIndex)(m + 4 - p), true);
            CFDictionaryRef d = u ? CFBundleCopyInfoDictionaryInDirectory(u) : 0;
            CFTypeRef v = d ? CFDictionaryGetValue(d, kCFBundleNameKey) : 0;
            if (v && CFGetTypeID(v) == CFStringGetTypeID()) bn = CFStringCreateCopy(0, v);
            if (d) CFRelease(d);
            if (u) CFRelease(u);
        }
        xn = CFStringCreateWithCString(0, b ? b + 1 : p, kCFStringEncodingUTF8);
        if (!xn) xn = CFSTR("");
    }
    return CFEqual(s, mb_app_name()) || (bn && CFEqual(s, bn)) || CFEqual(s, xn);
}

/* is the root menu a Cocoa program's, [NSApp mainMenu]? The bar shows its submenus' titles, not its items' (Qt 4:
   "&Window"); 10.5 has the application menu there first, whatever its nib calls it (Qt 4: "NewApplication"), after an
   Apple menu or not: the result is its place, 1 or 2 */
static int mb_is_cocoa(cpu_t *c, u32 cnt) {
    u32 p = guest_sym("AppKit", "_NSApp");
    ga_t app = p ? ldp(p) : 0, m = app ? guest_objc(c, "msg", 2, app, guest_selector(c, "mainMenu"), 0) : 0;
    u32 n;
    if (!m) return 0;
    n = guest_objc(c, "msg", 2, m, guest_selector(c, "numberOfItems"), 0);
    return n == cnt ? 1 : n + 1 == cnt ? 2 : 0;
}

/* Reads the guest's menu bar (titles, apple and application menu, state) and shows it as the native one. Main
   thread, from the event loop. */
static void mb_publish(cpu_t *c) {
    extern int appkit_menubar_set(CFArrayRef, u32);
    static u32 fr, fc, fh, ft, fit, frel, frm, fat, fma, fhm, fcid, fti;
    int isicon[MB_MAXT + 1] = {0};
    static int busy, g_mb_pubd;
    int bar_blank = 0;
    ga_t appsub = 0;
#define NM_SUB(v)                    \
    do {                             \
        if (nm_on() && fh) {         \
            a[0] = root;             \
            a[1] = i;                \
            a[2] = gp;               \
            stp(gp, 0);              \
            guest_call(c, fh, 3, a); \
            v = ldp(gp);             \
        }                            \
    } while (0) /* (root item i's menu, for nmenu.c) */
    CFStringRef t[MB_MAXT + 1], helpt = 0;
    int cocoa = 0, n = 0, k, appmenu_seen = 0;
    ga_t a[3], root;
    u32 cnt, i, m, gp;
    CFArrayRef arr;
    if (!g_mb_dirty || busy || !pthread_main_np() || !mb_native()) return;
    g_mb_dirty = 0;
    busy = 1;
    /* (the clipboard sync, once the app has a menu bar) */
    {
        void clip_start(cpu_t *);
        clip_start(c);
    }
    if (!fr) {
        fr = guest_sym("HIToolbox", "_AcquireRootMenu");
        fc = guest_sym("HIToolbox", "_CountMenuItems");
        fh = guest_sym("HIToolbox", "_GetMenuItemHierarchicalMenu");
        ft = guest_sym("HIToolbox", "_CopyMenuTitleAsCFString");
        fit = guest_sym("HIToolbox", "_CopyMenuItemTextAsCFString");
        frel = guest_sym("CoreFoundation", "_CFRelease");
        frm = guest_sym("HIToolbox", "_ReleaseMenu");
        fti = guest_sym("HIToolbox", "_GetMenuTitleIcon");
        fat = guest_sym("HIToolbox", "_GetMenuItemAttributes");
        fma = guest_sym("HIToolbox", "_GetMenuAttributes");
        fhm = guest_sym("HIToolbox", "_HMGetHelpMenu");
        fcid = guest_sym("HIToolbox", "_GetMenuItemCommandID");
    }
    t[n++] = (CFStringRef)CFRetain(mb_app_name());
    if (fr && fc && (root = guest_call(c, fr, 0, a))) {
        a[0] = root;
        cnt = guest_call(c, fc, 1, a) & 0xffff;
        cocoa = mb_is_cocoa(c, cnt);
        m = guest_scratch_mark();
        gp = guest_scratch(32);
        for (i = 1; i <= cnt && n < MB_MAXT; i++) {
            CFStringRef s = 0;
            ga_t gs = 0, sub = 0;
            /* a hidden title (kMenuItemAttrHidden, or kMenuAttrHidden on its menu) is not drawn in the guest's
               bar: it would take a native place, and every title after it would open the next one's menu */
            if (fat && !getenv("PPCX_MB_SHOWHIDDEN")) {
                a[0] = root;
                a[1] = i;
                a[2] = gp;
                stp(gp, 0);
                if (!(short)guest_call(c, fat, 3, a) && (ld32(gp) & 0x20)) continue;
                if (fh && fma) { /* or its menu is (kMenuAttrHidden) */
                    a[0] = root;
                    a[1] = i;
                    a[2] = gp;
                    stp(gp, 0);
                    if (!(short)guest_call(c, fh, 3, a) && (sub = ldp(gp))) {
                        a[0] = sub;
                        a[1] = gp + 8;
                        stp(gp + 8, 0);
                        if (!(short)guest_call(c, fma, 2, a) && (ld32(gp + 8) & 0x10)) continue;
                    }
                    sub = 0;
                }
            }
            stp(gp, 0);
            if (fit) {
                a[0] = root;
                a[1] = i;
                a[2] = gp;
                if (!(short)guest_call(c, fit, 3, a) && (gs = ldp(gp))) s = guest_cfstring_native(c, gs);
            }
            /* (Cocoa: also "NSMenuItem", an item made with a plain -init, only its submenu named, as Tiger Build's) */
            if ((!s || !CFStringGetLength(s) || cocoa) && fh && ft) {
                CFStringRef it = s;
                s = 0;
                if (gs && frel) {
                    a[0] = gs;
                    guest_call(c, frel, 1, a);
                }
                gs = 0;
                a[0] = root;
                a[1] = i;
                a[2] = gp;
                stp(gp, 0);
                if (!(short)guest_call(c, fh, 3, a) && (sub = ldp(gp))) {
                    a[0] = sub;
                    a[1] = gp + 8;
                    stp(gp + 8, 0);
                    if (!(short)guest_call(c, ft, 2, a) && (gs = ldp(gp + 8))) s = guest_cfstring_native(c, gs);
                }
                if (it && (!s || !CFStringGetLength(s))) {
                    if (s) CFRelease(s);
                    s = it;
                } else if (it)
                    CFRelease(it);
            }
            if (gs && frel) {
                a[0] = gs;
                guest_call(c, frel, 1, a);
            }
            if (g_cgslog > 0) {
                char b[64] = "(none)";
                if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
                CGSLOG("[cgs] menu bar: root item %u of %u: \"%s\"%s\n", i, cnt, b, cocoa ? " (Cocoa)" : "");
            }
            if (!s) continue;
            if (cocoa && guest_leopard()) {
                appmenu_seen = 1;
                if (i <= (u32)cocoa) {
                    NM_SUB(appsub);
                    CFRelease(s);
                    continue;
                }
            }
            /* the Apple menu (its title is the apple character, 0x14 in Mac Roman) is AppKit's own */
            /* (Word 2004's Apple menu, the first root item, is titled "X": any one-character first title is taken for
             * it) */
            if (!CFStringGetLength(s) ||
                (CFStringGetLength(s) == 1 && (i == 1 || CFStringGetCharacterAtIndex(s, 0) == 0xf8ff ||
                                                  CFStringGetCharacterAtIndex(s, 0) == 0x14))) {
                if (cocoa) NM_SUB(appsub);
                CFRelease(s);
                continue;
            }
            /* (a nib's _NSAppleMenu may have a title of words: Vue 5 Esprit's is "Vue 4 Professional". The first
               root item whose first item is About ('abou') is the Apple menu: every title after it opened the next
               one's menu.) */
            if (i == 1 && fh && fcid && !getenv("PPCX_MB_NOABOU")) {
                ga_t sub1 = 0;
                a[0] = root;
                a[1] = i;
                a[2] = gp;
                stp(gp, 0);
                if (!(short)guest_call(c, fh, 3, a) && (sub1 = ldp(gp))) {
                    a[0] = sub1;
                    a[1] = 1;
                    a[2] = gp + 8;
                    stp(gp + 8, 0);
                    if (!(short)guest_call(c, fcid, 3, a) && ld32(gp + 8) == 0x61626f75 /* 'abou' */) {
                        if (cocoa) NM_SUB(appsub);
                        CFRelease(s);
                        continue;
                    }
                }
            }
            /* a Cocoa app's root menu has its application menu too: that is AppKit's first title already
               (it was shown twice, and every title after it opened the next one's menu) */
            if (n == 1 && !appmenu_seen) {
                appmenu_seen = 1;
                if (mb_is_app_title(s)) {
                    NM_SUB(appsub);
                    CFRelease(s);
                    continue;
                }
            }
            /* a title drawn as an icon (SetMenuTitleIcon: AppleWorks 6's Scripts menu): the native item shows the
             * guest's drawing */
            if (fti && fh && !getenv("PPCX_MB_NOICONS")) {
                ga_t sub2 = 0;
                a[0] = root;
                a[1] = i;
                a[2] = gp;
                stp(gp, 0);
                if (!(short)guest_call(c, fh, 3, a) && (sub2 = ldp(gp))) {
                    a[0] = sub2;
                    a[1] = gp + 16;
                    a[2] = gp + 24;
                    stp(gp + 16, 0);
                    stp(gp + 24, 0);
                    if (!(short)guest_call(c, fti, 3, a) && ld32(gp + 16) && ldp(gp + 24)) isicon[n] = 1;
                }
            }
            NM_SUB(g_nm_ref[n]);
            t[n++] = s;
        }
        guest_scratch_release(m);
        if (frm) {
            a[0] = root;
            guest_call(c, frm, 1, a);
        }
    }
    { /* where the guest draws its titles: runs of inked columns (gaps under 9 px belong to one title),
         by order: the Apple menu, the application menu, then the menus */
        win_t *bw = win_find(g_menubar_wid);
        int iw = bw ? (int)(bw->w + 0.5f) : 0, ih = bw ? (int)(bw->h + 0.5f) : 0, x = 0, ns = 0, s0[48], s1[48],
            bsc = bw ? WIN_SCALE(bw) : 1;
        const u8 *src = bw && bw->store ? (u8 *)GPTR(win_bits(bw)) : 0;
        if (iw > g_rb / 4) iw = g_rb / 4;
        if (ih > 64) ih = 64;
        while (src && x < iw && ns < 48) {
            int a, b, gap = 0, y, ink;
#define COLINK(X)                                                                               \
    ({                                                                                          \
        int _i = 0;                                                                             \
        for (y = 3; y < ih - 3 && !_i; y++) {                                                   \
            const u8 *p = src + (size_t)(y * bsc) * WIN_ROWBYTES(bw) + 4 * (size_t)((X) * bsc); \
            float al = p[0] / 255.0f, L;                                                        \
            if (al > 0.01f) {                                                                   \
                L = (0.3f * p[1] + 0.59f * p[2] + 0.11f * p[3]) / 255.0f / al;                  \
                if (al * (1.0f - L) > 0.3f) _i = 1;                                             \
            }                                                                                   \
        }                                                                                       \
        _i;                                                                                     \
    })
            while (x < iw && !COLINK(x)) x++;
            if (x >= iw) break;
            a = b = x;
            for (; x < iw; x++) {
                ink = COLINK(x);
                if (ink) {
                    gap = 0;
                    b = x;
                } else if (++gap >= 9)
                    break;
            }
#undef COLINK
            s0[ns] = a;
            s1[ns] = b + 1;
            ns++;
        }
        bar_blank = ns == 0;
        g_mbg_n = 0;
        /* a first span at the far left is the Apple menu */
        {
            int off = ns && s0[0] < 40 ? 1 : 0;
            for (k = 0; k < n && k < 48; k++) {
                g_mbg_x[k] = k + off < ns ? (s0[k + off] + s1[k + off]) / 2.0f : 0;
                g_mbg_l[k] = k + off < ns ? (float)s0[k + off] : 0;
                g_mbg_r[k] = k + off < ns ? (float)s1[k + off] : 0;
            }
        }
        /* the Help menu is not a root item: 10.6's menu bar draws it from HMGetHelpMenu. When the guest's bar
           shows one title more than the root menu gives, that is it (HMGetHelpMenu is asked only then: it
           makes a Help menu when there is none - Word 2004, with a Help menu of its own, got a second one) */
        {
            int off = ns && s0[0] < 40 ? 1 : 0;
            ga_t hm;
            u32 sm2, gp2;
            if (ns - off == n + 1 && n < 47 && fhm && ft && !getenv("PPCX_MB_NOHELP")) {
                /* asked once: HMGetHelpMenu redraws the guest's bar, which marked the bar changed again - the
                   bar was published on every pass of the pump, and Cmd-H no longer hid IE or InDesign CS2 */
                static CFStringRef g_helpt;
                static int g_help_asked;
                if (!g_helpt && g_help_asked < 3) {
                    g_help_asked++;
                    sm2 = guest_scratch_mark();
                    gp2 = guest_scratch(16);
                    a[0] = gp2;
                    a[1] = 0;
                    stp(gp2, 0);
                    if (gp2 && !(s32)guest_call(c, fhm, 2, a) && (hm = ldp(gp2))) {
                        a[0] = hm;
                        a[1] = gp2 + 8;
                        stp(gp2 + 8, 0);
                        if (!(short)guest_call(c, ft, 2, a) && ldp(gp2 + 8)) {
                            ga_t gs = ldp(gp2 + 8);
                            g_helpt = guest_cfstring_native(c, gs);
                            if (frel) {
                                a[0] = gs;
                                guest_call(c, frel, 1, a);
                            }
                        }
                    }
                    guest_scratch_release(sm2);
                }
                helpt = g_helpt ? (CFStringRef)CFRetain(g_helpt) : 0;
                if (helpt && getenv("PPCX_MB_HELPNOADD")) {
                    CFRelease(helpt);
                    helpt = 0;
                }
                if (helpt && CFStringGetLength(helpt)) {
                    g_mbg_x[n] = (s0[n + off] + s1[n + off]) / 2.0f;
                    g_mbg_l[n] = (float)s0[n + off];
                    g_mbg_r[n] = (float)s1[n + off];
                    if (nm_on() && fhm) {
                        sm2 = guest_scratch_mark();
                        gp2 = guest_scratch(16);
                        a[0] = gp2;
                        a[1] = 0;
                        if (!(s32)guest_call(c, fhm, 2, a)) g_nm_ref[n] = ldp(gp2);
                        guest_scratch_release(sm2);
                    }
                    t[n++] = helpt;
                } else if (helpt)
                    CFRelease(helpt);
                helpt = 0;
            }
        }
        g_mbg_n = n < 48 ? n : 48;
        /* while a title's menu is open the guest draws that title inverted in 10.6's blue, which cropped as ink is a
           solid box: the icons keep their pictures until the menu closes (the native bar shows its own highlight) */
        if (!(g_mbm_on && g_mbm_kind == 0 && mbm_active())) {
            extern void appkit_menubar_icons(CGImageRef *, const double *, const int *, int);
            CGImageRef im[64] = {0};
            double wd[64] = {0};
            int tp[64] = {0}, off = ns && s0[0] < 40 ? 1 : 0, any = 0;
            for (k = 0; k < n && k < 64 && bw; k++)
                if (isicon[k] && k + off < ns) {
                    int x0 = s0[k + off] - 4, x1 = s1[k + off] + 4, tm = 0;
                    if (k + off > 0 && x0 < s1[k + off - 1] + 2) x0 = s1[k + off - 1] + 2;
                    if (k + off + 1 < ns && x1 > s0[k + off + 1] - 2) x1 = s0[k + off + 1] - 2;
                    if (x0 < 0) x0 = 0;
                    if (x1 > iw) x1 = iw;
                    if ((im[k] = store_image(bw, x0, 0, x1 - x0, ih, 1, &tm))) {
                        wd[k] = x1 - x0;
                        tp[k] = 1;
                        any = 1;
                        CGSLOG("[cgs] menu bar: title %d is an icon (%d-%d): its picture to AppKit\n", k, x0, x1);
                    }
                }
            appkit_menubar_icons(im, wd, tp, any ? n : 0);
            for (k = 0; k < 64; k++)
                if (im[k]) CGImageRelease(im[k]);
        }
        if (g_cgslog > 0) {
            char b[512];
            int o = 0;
            for (k = 0; k < ns && o < 480; k++) o += snprintf(b + o, sizeof b - (size_t)o, " %d-%d", s0[k], s1[k]);
            b[o] = 0;
            CGSLOG("[cgs] menu bar: %d guest title spans (bar %dx%d):%s\n", ns, iw, ih, b);
        }
    }
    /* a blank guest bar (the app hidden or not yet drawn) cannot show the Help title: the titles stay as they
       were. A new main menu just after Cmd-H (9 titles, then 8 without Help) showed the hidden app again (IE,
       InDesign CS2). The same while the app is hidden. */
    if (g_mb_pubd && (bar_blank || g_app_hidden) && !getenv("PPCX_MB_BLANKPUB")) {
        for (k = 0; k < n; k++) CFRelease(t[k]);
        busy = 0;
        return;
    }
    g_mb_pubd = 1;
    arr = CFArrayCreate(0, (const void **)t, n, &kCFTypeArrayCallBacks);
    for (k = 0; k < n; k++) CFRelease(t[k]);
    if (nm_on()) {
        if (!(g_nm_ref[0] = nm_appmenu(c))) g_nm_ref[0] = appsub;
        g_nm_nref = n;
    }
    if (arr) {
        int r = appkit_menubar_set(arr, 0);
        if (g_cgslog > 0) {
            char b[512] = "";
            CFStringRef d = CFStringCreateByCombiningStrings(0, arr, CFSTR(" | "));
            if (d) {
                CFStringGetCString(d, b, sizeof b, kCFStringEncodingUTF8);
                CFRelease(d);
            }
            CGSLOG("[cgs] menu bar: %d titles to AppKit (%s) -> %d\n", n, b, r);
        }
        CFRelease(arr);
    }
    busy = 0;
}

/* ---- for gl.c: a window's backing store (OpenGL drawn into a window is read back into it) ---- */
int cgs_win_pixels(ga_t wid, ga_t *bits, u32 *rb, int *w, int *h) {
    win_t *x = win_find(wid);
    if (!x || !x->store) return -1;
    /* OpenGL reads back into this store (its own writes, perhaps the GPU's
       through a buffer on it, none faulting): no write tracking for it, as before
       - Build-a-lot 4's title screen stayed on its loading picture */
    if (!x->notrack) {
        store_lock(x);
        x->notrack = 1;
        x->wall = 1;
        x->wdirty = 1;
        if (x->wtrack) {
            x->wtrack = 0;
            mprotect(GPTR(x->store), store_len(x), PROT_READ | PROT_WRITE);
        }
        store_unlock(x);
        CGSLOG("[cgs] window %llu: OpenGL draws into it - its store is compared at every flush\n", (u64)wid);
    }
    *bits = win_bits(x);
    *rb = (u32)g_rb;
    *w = (int)(x->w + 0.5f);
    *h = (int)(x->h + 0.5f);
    /* GL reads back at 1x: into the 1x copy */
    if (WIN_SCALE(x) > 1) {
        lowres_pull(x);
        if (!x->lowres) return -1;
        *bits = lowres_bits(x);
    }
    if (*h > g_rows) *h = g_rows;
    if (*w > g_rb / 4) *w = g_rb / 4;
    return 0;
}

/* Window wid has new pixels (an OpenGL picture was read back into its memory): shown. */
void cgs_win_flushed(ga_t wid) {
    win_t *x = win_find(wid);
    if (!x) return;
    /* (diagnostic: the store a GL surface was read back into, as PAM files) */
    if (getenv("PPCX_WINDUMP") && x->store) {
        static int k;
        char p[300];
        FILE *f;
        int ww = (int)(x->w + 0.5f), wh = (int)(x->h + 0.5f), y, i;
        if (ww > g_rb / 4) ww = g_rb / 4;
        if (wh > g_rows) wh = g_rows;
        snprintf(p, sizeof p, "%s/win%llu_%03d.pam", getenv("PPCX_WINDUMP"), (u64)wid, k++);
        /* (PPCX_WINDUMP_GATE=file: only while that file exists, every 10th read-back, 60 at most) */
        {
            static int seen, kept;
            const char *g = getenv("PPCX_WINDUMP_GATE");
            static int every = -1, most = -1; /* (PPCX_WINDUMP_EVERY=n, PPCX_WINDUMP_MAX=n: 10 and 60 by default) */
            if (every < 0) {
                every = getenv("PPCX_WINDUMP_EVERY") ? atoi(getenv("PPCX_WINDUMP_EVERY")) : 10;
                if (every < 1) every = 1;
                most = getenv("PPCX_WINDUMP_MAX") ? atoi(getenv("PPCX_WINDUMP_MAX")) : 60;
            }
            if (g) {
                if (access(g, 0) || (seen++ % every) || kept >= most) goto nodump;
                kept++;
            }
        }
        if ((k < 200 || getenv("PPCX_WINDUMP_GATE")) && (f = fopen(p, "wb"))) {
            const u8 *b = GPTR(WIN_SCALE(x) > 1 && x->lowres ? lowres_bits(x) : win_bits(x));
            fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", ww, wh);
            for (y = 0; y < wh; y++)
                for (i = 0; i < ww; i++) {
                    const u8 *q = b + (size_t)y * g_rb + 4 * i;
                    u8 o[4] = {q[1], q[2], q[3], q[0]};
                    fwrite(o, 1, 4, f);
                }
            fclose(f);
        }
    }
nodump:
    pthread_mutex_lock(&g_blit_mu);
    if (x->wid) blit_locked(x);
    pthread_mutex_unlock(&g_blit_mu);
    flush_pass(wid);
}

/* ---- surfaces: where an NSOpenGLContext draws in a window (CGLSetSurface in gl.c reads them back
   into the window's store) ---- */
/* clear: not opaque (CGSSetSurfaceOpacity 0);
   bwid: the window bound to it as its backing store (CGSBindSurface), under/shown: what it covers */
typedef struct {
    ga_t wid;
    u32 sid;
    float x, y, w, h;
    int ordered, clear;
    ga_t bwid;
    u8 *under, *shown;
    size_t ulen;
    u32 *glbuf;
    int glw, glh, glx, gly;
    size_t glcap;
} surf_t;

static surf_t g_surf[64];

static surf_t *surf_find(ga_t wid, u32 sid) {
    int i;
    for (i = 0; i < 64; i++)
        if (g_surf[i].sid && g_surf[i].wid == wid && g_surf[i].sid == sid) return &g_surf[i];
    return 0;
}

H(CGSAddSurface) { /* (cid, wid, CGSSurfaceID *) */
    static u32 next = 1;
    int i;
    for (i = 0; i < 64 && g_surf[i].sid; i++);
    if (i == 64 || !R(5)) {
        R(3) = 1000;
        return;
    }
    memset(&g_surf[i], 0, sizeof g_surf[i]);
    g_surf[i].wid = ga_of(R(4));
    g_surf[i].sid = next++;
    st32(R(5), g_surf[i].sid);
    CGSLOG("[cgs] surface %u added to window %llu\n", g_surf[i].sid, (u64)R(4));
    R(3) = 0;
}

void gl_surface_moved(ga_t wid, u32 sid); /* gl.c */

H(CGSSetSurfaceBounds) { /* (cid, wid, sid, CGRect: four floats in r6..r9) */
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    CGRect r;
    if (!s) {
        R(3) = 1000;
        return;
    }
    r = arg_rect(c, 3, 1);
    s->x = (float)r.origin.x;
    s->y = (float)r.origin.y;
    s->w = (float)r.size.width;
    s->h = (float)r.size.height;
    CGSLOG("[cgs] surface %u of window %llu: %.0f,%.0f %.0fx%.0f\n", s->sid, (u64)s->wid, s->x, s->y, s->w, s->h);
    gl_surface_moved(s->wid, s->sid);
    R(3) = 0;
}

/* (cid, wid, sid, CGPoint: two floats in r6, r7) A surface's new place in its window, its size kept. 10.6's
   -[NSSurface setFrame:] moves the surface so when only its origin changed, then posts its frame change, and its
   next sync compares the new origin with CGSGetSurfaceBounds. Unbridged, the surface stayed where it was: every
   sync found it moved and posted again, and Pages' canvas (SFRendering) answered each with -[NSOpenGLContext
   update] - an endless recursion, Pages died of a full stack when its toolbar was hidden. */
H(CGSMoveSurface) {
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (!s) {
        R(3) = 1000;
        return;
    }
    s->x = (float)arg_point(c, 3).x;
    s->y = (float)arg_point(c, 3).y;
    CGSLOG("[cgs] surface %u of window %llu moved to %.0f,%.0f\n", s->sid, (u64)s->wid, s->x, s->y);
    gl_surface_moved(s->wid, s->sid);
    R(3) = 0;
}

H(CGSGetSurfaceBounds) { /* (cid, wid, sid, CGRect *) */
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (!s || !R(6)) {
        R(3) = 1000;
        return;
    }
    put_rect(ga_of(R(6)), s->x, s->y, s->w, s->h);
    R(3) = 0;
}

/* An NSSurface that is not OpenGL's (-[NSSurface _createBackingStore]) draws into a window of its own, bound to the
   surface (CGSBindSurface type 1), and -[NSSurface flush] puts that window's pixels on the surface (CGSFlushSurface).
   Unbridged, nothing it drew reached the screen: the spinner iWork shows on a template while it opens one stayed
   a grey square. Here the bound window's pixels go over the surface's part of the window at each flush (what the
   window drew there kept under them), and what was under comes back when the surface is ordered out or removed.
   PPCX_NO_BINDSURFACE=1: unbridged, as before. */
static void surf_restore(surf_t *s) {
    ga_t bits;
    u32 rb;
    int ww, wh, dx = (int)(s->x + 0.5f), dy = (int)(s->y + 0.5f), w = (int)(s->w + 0.5f), h = (int)(s->h + 0.5f), y;
    if (!s->ulen) return;
    if (!cgs_win_pixels(s->wid, &bits, &rb, &ww, &wh) && dx >= 0 && dy >= 0 && dx < ww && dy < wh) {
        u8 *dst = (u8 *)GPTR(bits) + (size_t)dy * rb + (size_t)dx * 4;
        if (w > ww - dx) w = ww - dx;
        if (h > wh - dy) h = wh - dy;
        if ((size_t)w * (size_t)h * 4 <= s->ulen) {
            for (y = 0; y < h; y++) memcpy(dst + (size_t)y * rb, s->under + (size_t)y * w * 4, (size_t)w * 4);
            cgs_win_flushed(s->wid);
        }
    }
    free(s->under);
    free(s->shown);
    s->under = s->shown = 0;
    s->ulen = 0;
}

/* A surface (CGSAddSurface) that has a window memory of its own as buffer: copied into its window's pixels. */
static void surf_present(surf_t *s) {
    ga_t db;
    u32 drb;
    ga_t sb;
    u32 srb;
    int dw, dh, sw, sh, dx = (int)(s->x + 0.5f), dy = (int)(s->y + 0.5f), w = (int)(s->w + 0.5f),
                        h = (int)(s->h + 0.5f), y, k, j;
    u8 *dst;
    const u8 *src;
    size_t n;
    if (!s->bwid || !s->ordered || w <= 0 || h <= 0) return;
    if (cgs_win_pixels(s->bwid, &sb, &srb, &sw, &sh) || cgs_win_pixels(s->wid, &db, &drb, &dw, &dh)) return;
    if (dx < 0 || dy < 0 || dx >= dw || dy >= dh) return;
    if (w > dw - dx) w = dw - dx;
    if (h > dh - dy) h = dh - dy;
    if (w > sw) w = sw;
    if (h > sh) h = sh;
    dst = (u8 *)GPTR(db) + (size_t)dy * drb + (size_t)dx * 4;
    src = (const u8 *)GPTR(sb);
    n = (size_t)w * (size_t)h * 4;
    if (s->ulen != n) { /* (first frame, or a new size: what is there now is under it) */
        free(s->under);
        free(s->shown);
        s->under = malloc(n);
        s->shown = calloc(1, n);
        s->ulen = s->under && s->shown ? n : 0;
        if (!s->ulen) return;
        for (y = 0; y < h; y++) memcpy(s->under + (size_t)y * w * 4, dst + (size_t)y * drb, (size_t)w * 4);
    } else
        for (y = 0; y < h; y++) { /* pixels the window drew since the last frame: under it now */
            const u32 *d = (const u32 *)(dst + (size_t)y * drb), *o = (const u32 *)(s->shown + (size_t)y * w * 4);
            u32 *u = (u32 *)(s->under + (size_t)y * w * 4);
            for (k = 0; k < w; k++)
                if (d[k] != o[k]) u[k] = d[k];
        }
    for (y = 0; y < h; y++) { /* the frame (premultiplied A R G B) over what is under it */
        const u8 *f = src + (size_t)y * srb, *u = s->under + (size_t)y * w * 4;
        u8 *d = dst + (size_t)y * drb;
        for (k = 0; k < w; k++, f += 4, u += 4, d += 4) {
            unsigned ia = 255u - f[0];
            for (j = 0; j < 4; j++) {
                unsigned v = f[j] + (u[j] * ia + 127u) / 255u;
                d[j] = (u8)(v > 255 ? 255 : v);
            }
        }
        memcpy(s->shown + (size_t)y * w * 4, dst + (size_t)y * drb, (size_t)w * 4);
    }
    cgs_win_flushed(s->wid);
}

/* (cid, wid, sid, type, cid2, wid2): type 1, window wid2 is its store */
H(CGSBindSurface) {
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (!s) {
        R(3) = 1000;
        return;
    }
    if (getenv("PPCX_NO_BINDSURFACE")) {
        R(3) = 0;
        return;
    }
    if (s->bwid != ((int)R(6) == 1 ? ga_of(R(8)) : 0)) surf_restore(s);
    s->bwid = (int)R(6) == 1 ? ga_of(R(8)) : 0;
    CGSLOG("[cgs] surface %u of window %llu: window %llu is its store\n", s->sid, (u64)s->wid, (u64)s->bwid);
    R(3) = 0;
}

H(CGSFlushSurface) { /* (cid, wid, sid, region) and ...WithOptions (..., options) */
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (!s) {
        R(3) = 1000;
        return;
    }
    surf_present(s);
    R(3) = 0;
}

static int surf_gl_dirty_rows(win_t *w, int sc, int ph, int *y0, int *y1) {
    int i, any = 0;
    for (i = 0; i < 64; i++) {
        surf_t *s = &g_surf[i];
        if (!s->sid || s->wid != w->wid || s->ordered <= 0 || !s->glbuf) continue;
        int sy0 = s->gly * sc, sy1 = (s->gly + s->glh) * sc;
        if (sy0 < 0) sy0 = 0;
        if (sy1 > ph) sy1 = ph;
        if (sy0 < *y0) *y0 = sy0;
        if (sy1 > *y1) *y1 = sy1;
        any = 1;
    }
    return any;
}

/* Lays the OpenGL pictures of window w's surfaces into base (pw x ph pixels, rows fy0 to fy1), sc times as large. */
static void surf_gl_composite_ios(win_t *w, u8 *base, size_t srb, int pw, int ph, int sc, int fy0, int fy1) {
    int i;
    for (i = 0; i < 64; i++) {
        surf_t *s = &g_surf[i];
        if (!s->sid || s->wid != w->wid || s->ordered <= 0 || !s->glbuf || s->glw <= 0 || s->glh <= 0) continue;
        int dx = s->glx * sc, dy = s->gly * sc, sw = s->glw, sh = s->glh, y, x;
        int ystart = dy > fy0 ? dy : fy0, yend = dy + sh * sc < fy1 ? dy + sh * sc : fy1;
        if (ystart < 0) ystart = 0;
        if (yend > ph) yend = ph;
        for (y = ystart; y < yend; y++) {
            int sy = (y - dy) / sc;
            if (sy < 0 || sy >= sh) continue;
            const u32 *src = s->glbuf + (size_t)sy * (size_t)sw;
            u32 *dst = (u32 *)(base + (size_t)y * srb);
            if (sc == 1) {
                int x0 = dx < 0 ? 0 : dx, x1 = dx + sw > pw ? pw : dx + sw;
                if (!s->clear) {
                    if (x1 > x0) memcpy(dst + x0, src + (x0 - dx), (size_t)(x1 - x0) * 4);
                } else {
                    for (x = x0; x < x1; x++) {
                        u32 f = src[x - dx], a = f >> 24;
                        if (a == 255)
                            dst[x] = f;
                        else if (a) {
                            u32 d = dst[x], ia = 255 - a;
                            u32 r = ((f >> 16) & 255) + (((d >> 16) & 255) * ia + 127) / 255;
                            u32 g = ((f >> 8) & 255) + (((d >> 8) & 255) * ia + 127) / 255;
                            u32 b = (f & 255) + ((d & 255) * ia + 127) / 255;
                            u32 oa = a + ((d >> 24) * ia + 127) / 255;
                            dst[x] = ((oa > 255 ? 255 : oa) << 24) | ((r > 255 ? 255 : r) << 16) |
                                     ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
                        }
                    }
                }
            } else {
                int x0 = dx < 0 ? 0 : dx, x1 = dx + sw * sc > pw ? pw : dx + sw * sc;
                for (x = x0; x < x1; x++) {
                    u32 f = src[(x - dx) / sc];
                    if (!s->clear)
                        dst[x] = f;
                    else {
                        u32 a = f >> 24;
                        if (a == 255)
                            dst[x] = f;
                        else if (a) {
                            u32 d = dst[x], ia = 255 - a;
                            u32 r = ((f >> 16) & 255) + (((d >> 16) & 255) * ia + 127) / 255;
                            u32 g = ((f >> 8) & 255) + (((d >> 8) & 255) * ia + 127) / 255;
                            u32 b = (f & 255) + ((d & 255) * ia + 127) / 255;
                            u32 oa = a + ((d >> 24) * ia + 127) / 255;
                            dst[x] = ((oa > 255 ? 255 : oa) << 24) | ((r > 255 ? 255 : r) << 16) |
                                     ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
                        }
                    }
                }
            }
        }
    }
}

/* A finished OpenGL picture (w x h, BGRA) for surface sid at dx, dy in window wid: kept with the surface and shown
   with the window. 0: that window or surface can't take it. */
int cgs_surface_gl_put(ga_t wid, u32 sid, int dx, int dy, int w, int h, const u32 *bgra) {
    win_t *win;
    surf_t *s;
    size_t need;
    if (w <= 0 || h <= 0 || !bgra) return 0;
    pthread_mutex_lock(&g_blit_mu);
    win = win_find(wid);
    s = surf_find(wid, sid);
    if (!win || !win->nslayer || !s || s->ordered <= 0) {
        pthread_mutex_unlock(&g_blit_mu);
        return 0;
    }
    need = (size_t)w * (size_t)h * 4;
    if (s->glcap < need) {
        free(s->glbuf);
        s->glbuf = malloc(need);
        s->glcap = s->glbuf ? need : 0;
    }
    if (!s->glbuf) {
        pthread_mutex_unlock(&g_blit_mu);
        return 0;
    }
    memcpy(s->glbuf, bgra, need);
    s->glx = dx;
    s->gly = dy;
    s->glw = w;
    s->glh = h;
    win->gl_dirty = 1;
    if (win->ordered) {
        if (g_upd_depth > 0 && !ENV_ONCE("PPCX_NO_DEFERUPD"))
            win->upd_dirty = 1;
        else
            blit_locked(win);
    }
    pthread_mutex_unlock(&g_blit_mu);
    return 1;
}

/* (cid, wid, sid, mode, relative): shown over the window's own pixels, or taken away. */
H(CGSOrderSurface) {
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (s) {
        int m = (int)R(6);
        s->ordered = m;
        if (!s->ordered) {
            win_t *w = win_find(s->wid);
            pthread_mutex_lock(&g_blit_mu);
            free(s->glbuf);
            s->glbuf = 0;
            s->glcap = 0;
            s->glw = s->glh = 0;
            if (w && w->ordered) {
                w->gl_dirty = 1;
                blit_locked(w);
            }
            pthread_mutex_unlock(&g_blit_mu);
            surf_restore(s);
        }
    }
    R(3) = 0;
} /* (cid, wid, sid, mode, rel) */

H(CGSRemoveSurface) {
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (s) {
        win_t *w = win_find(s->wid);
        pthread_mutex_lock(&g_blit_mu);
        free(s->glbuf);
        s->glbuf = 0;
        s->glcap = 0;
        if (w && w->ordered) {
            w->gl_dirty = 1;
            blit_locked(w);
        }
        pthread_mutex_unlock(&g_blit_mu);
        surf_restore(s);
        memset(s, 0, sizeof *s);
    }
    R(3) = 0;
}

/* A surface that is not opaque shows the window through where its alpha is below 1 (NSOpenGLCPSurfaceOpacity 0):
   the Open window's QuickLook preview draws a document's icon so. It was made opaque, and the icon stood on a
   black box. PPCX_NO_SURFOPACITY=1: every surface opaque, as before. */
H(CGSSetSurfaceOpacity) { /* (cid, wid, sid, bool opaque) */
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (s && !getenv("PPCX_NO_SURFOPACITY")) s->clear = !(R(6) & 0xff);
    CGSLOG("[cgs] surface %llu of window %llu: opaque %llu\n", (u64)R(5), (u64)R(4), (u64)(R(6) & 0xff));
    R(3) = s ? 0 : 1000;
}

H(CGSGetSurfaceOpacity) {
    surf_t *s = surf_find(ga_of(R(4)), R(5));
    if (R(6)) st8(R(6), s && s->clear ? 0 : 1);
    R(3) = s ? 0 : 1000;
}

int cgs_surface_clear(ga_t wid, u32 sid) {
    surf_t *s = surf_find(wid, sid);
    return s && s->clear;
}

/* the surface's place in its window: offset from the window's top-left, size (points) */
int cgs_surface_rect(ga_t wid, u32 sid, int *dx, int *dy, int *w, int *h) {
    surf_t *s = surf_find(wid, sid);
    win_t *x = win_find(wid);
    if (!s || !x) return -1;
    *dx = (int)(s->x + 0.5f);
    *w = (int)(s->w + 0.5f);
    *h = (int)(s->h + 0.5f);
    /* the bounds are from the window's top-left (an NSWindow's content at 0,22) */
    *dy = (int)(s->y + 0.5f);
    return 0;
}

/* A window goes, and what is kept for it here with it. Its drag regions and tracking rects stayed: after 256 windows
   that had drag regions no new window could be moved by its toolbar or background, after 2,048 tracking rects no new
   one was noticed, and there is room for 64 surfaces. */
H(CGSReleaseWindow) {
    win_t *w = win_find(ga_of(R(4)));
    dragr_t *d = R(4) ? dragr_find(R(4), 0) : 0;
    int i;
    if (w && w->visrgn) {
        gregion_release(c, w->visrgn);
        w->visrgn = 0;
    }
    if (d) {
        dragr_clear(c, d);
        d->wid = 0;
    }
    if (R(4)) trk_remove(ga_of(R(4)), 0, 1);
    pthread_mutex_lock(&g_blit_mu);
    for (i = 0; i < 64; i++)
        if (w && g_surf[i].sid && g_surf[i].wid == w->wid) {
            free(g_surf[i].glbuf);
            free(g_surf[i].under);
            free(g_surf[i].shown);
            memset(&g_surf[i], 0, sizeof g_surf[i]);
        }
    pthread_mutex_unlock(&g_blit_mu);
    R(3) = cgs_release_window(ga_of(R(4)));
}

/* properties of a connection: none set here (the out value was left unset: AppKit read garbage) */
/* (cid, target cid, CFStringRef key, CFTypeRef *value) */
H(CGSGetConnectionProperty) {
    if (R(6)) stp(R(6), 0);
    R(3) = 0;
}

H(CGSSetConnectionProperty) {
    R(3) = 0;
}

/* The display's modes as 10.6 described them: today's CG still has the old calls.
   The list is converted once and kept (the caller does not own it); a mode the guest gets back from
   CGDisplayBestModeForParameters or CGDisplayCurrentMode is the guest copy in that list (matched by its
   "Mode" number), and CGDisplaySwitchToMode hands the native one to native CG. Build-a-lot 2 counted
   the modes of a NULL list (CGDisplayAvailableModes unbridged): SIGBUS at launch. */
static CFArrayRef (*n_avail)(CGDirectDisplayID);
static CFDictionaryRef (*n_curmode)(CGDirectDisplayID);
static CFDictionaryRef (*n_best)(CGDirectDisplayID, size_t, size_t, size_t, int *);
static CFDictionaryRef (*n_bestr)(CGDirectDisplayID, size_t, size_t, size_t, double, int *);
static CGError (*n_switch)(CGDirectDisplayID, CFDictionaryRef);

static struct {
    CGDirectDisplayID id;
    CFArrayRef nav;
    ga_t gav;
} g_modes[16];

static int g_nmodes;

static int modes_load(void) {
    static int done;
    if (!done) {
        done = 1;
        n_avail = (CFArrayRef (*)(CGDirectDisplayID))dlsym(RTLD_DEFAULT, "CGDisplayAvailableModes");
        n_curmode = (CFDictionaryRef (*)(CGDirectDisplayID))dlsym(RTLD_DEFAULT, "CGDisplayCurrentMode");
        n_best = (CFDictionaryRef (*)(CGDirectDisplayID, size_t, size_t, size_t, int *))dlsym(
            RTLD_DEFAULT, "CGDisplayBestModeForParameters");
        n_bestr = (CFDictionaryRef (*)(CGDirectDisplayID, size_t, size_t, size_t, double, int *))dlsym(
            RTLD_DEFAULT, "CGDisplayBestModeForParametersAndRefreshRate");
        n_switch = (CGError (*)(CGDirectDisplayID, CFDictionaryRef))dlsym(RTLD_DEFAULT, "CGDisplaySwitchToMode");
    }
    return n_avail != 0;
}

/* whether id is one of this Mac's displays (CGDisplayIsActive answers yes for an unknown ID) */
int cgs_display_known(CGDirectDisplayID id) {
    CGDirectDisplayID l[16];
    uint32_t n = 0, i;
    if (CGGetOnlineDisplayList(16, l, &n)) return 1;
    for (i = 0; i < n; i++)
        if (l[i] == id) return 1;
    return 0;
}

/* a mode of just the size asked for, in the list we hand out: it counts whether or not today's CG calls it usable
   (it answered 1024x556 for 640x480, which it lists), since no mode is switched to and the window is scaled. SDL 1.2
   goes full screen only on an exact answer. PPCX_NO_EXACTMODE=1: today's CG's choice only. */
static CFDictionaryRef mode_exact(int k, int w, int h) {
    CFIndex i, n;
    CFDictionaryRef r = 0;
    if (k < 0 || !g_modes[k].nav || !fs_scale_on() || getenv("PPCX_MODESWITCH") || getenv("PPCX_NO_EXACTMODE"))
        return 0;
    for (i = 0, n = CFArrayGetCount(g_modes[k].nav); i < n && !r; i++) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[k].nav, i);
        int mw = 0, mh = 0;
        CFNumberRef v;
        if ((v = CFDictionaryGetValue(d, CFSTR("Width")))) CFNumberGetValue(v, kCFNumberIntType, &mw);
        if ((v = CFDictionaryGetValue(d, CFSTR("Height")))) CFNumberGetValue(v, kCFNumberIntType, &mh);
        if (mw == w && mh == h) r = d;
    }
    return r;
}

static int modes_set(cpu_t *c, CGDirectDisplayID id) { /* index into g_modes, -1 */
    int k;
    /* a display that is not there is the main one: a game keeps the display ID it saw on its first Mac (Halo's
       0x52440001), found nowhere here, and fell back to a window. PPCX_NO_DISPLAYMAP=1: as before. */
    if (!id || (!cgs_display_known(id) && !getenv("PPCX_NO_DISPLAYMAP"))) id = CGMainDisplayID();
    for (k = 0; k < g_nmodes; k++)
        if (g_modes[k].id == id) return k;
    if (g_nmodes >= 16 || !modes_load()) return -1;
    g_modes[g_nmodes].id = id;
    g_modes[g_nmodes].nav = n_avail(id);
    if (g_modes[g_nmodes].nav) CFRetain(g_modes[g_nmodes].nav);
    if (g_modes[g_nmodes].nav && g_blue) {
        /* TruBlueEnvironment's BAL_aglSetFullScreen skips modes with RefreshRate != 0 when freq == 0
           (2005 LCD modes reported RefreshRate 0; modern displays report 60/120). */
        CFIndex i, n = CFArrayGetCount(g_modes[g_nmodes].nav);
        CFMutableArrayRef a = CFArrayCreateMutable(0, n, &kCFTypeArrayCallBacks);
        int z = 0;
        CFNumberRef zero = CFNumberCreate(0, kCFNumberIntType, &z);
        for (i = 0; i < n; i++) {
            CFDictionaryRef m = (CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[g_nmodes].nav, i);
            CFMutableDictionaryRef mc = CFDictionaryCreateMutableCopy(0, 0, m);
            CFDictionarySetValue(mc, CFSTR("RefreshRate"), zero);
            CFArrayAppendValue(a, mc);
            CFRelease(mc);
        }
        g_modes[g_nmodes].gav = guest_cf_from_native(c, a);
        CFRelease(zero);
        CFRelease(a);
    } else if (g_modes[g_nmodes].nav && CFArrayGetCount(g_modes[g_nmodes].nav) > 0 && fs_scale_on() &&
               !getenv("PPCX_MODESWITCH") && !getenv("PPCX_NO_EXACTMODE")) {
        /* the sizes every display of the time had, where this one lacks them: a game that knows only these found none
           (they are scaled like any other). A copy of the first mode, with a number of its own */
        static const int sz[][2] = {{640, 480}, {800, 600}, {1024, 768}};
        int i, m;
        CGRect D = CGDisplayBounds(id);
        CFMutableArrayRef a = CFArrayCreateMutableCopy(0, 0, g_modes[g_nmodes].nav);
        for (i = 0; i < 3; i++) {
            CFMutableDictionaryRef d;
            int v[4] = {sz[i][0], sz[i][1], sz[i][0] * 4, 0x7f00 + i};
            CFStringRef ks[4] = {CFSTR("Width"), CFSTR("Height"), CFSTR("BytesPerRow"), CFSTR("Mode")};
            if (mode_exact(g_nmodes, sz[i][0], sz[i][1]) || sz[i][0] > D.size.width || sz[i][1] > D.size.height)
                continue;
            d = CFDictionaryCreateMutableCopy(0, 0, (CFDictionaryRef)CFArrayGetValueAtIndex(a, 0));
            for (m = 0; m < 4; m++) {
                CFNumberRef nn = CFNumberCreate(0, kCFNumberIntType, &v[m]);
                if (m != 2 || CFDictionaryContainsKey(d, ks[m])) CFDictionarySetValue(d, ks[m], nn);
                CFRelease(nn);
            }
            CFArrayAppendValue(a, d);
            CFRelease(d);
        }
        g_modes[g_nmodes].nav = a; /* (kept for good) */
        g_modes[g_nmodes].gav = guest_cf_from_native(c, a);
    } else
        /* (kept for good) */
        g_modes[g_nmodes].gav = g_modes[g_nmodes].nav ? guest_cf_from_native(c, g_modes[g_nmodes].nav) : 0;
    CGSLOG("[modes] display %#x: %ld modes -> guest %08llx\n", id,
        g_modes[g_nmodes].nav ? (long)CFArrayGetCount(g_modes[g_nmodes].nav) : 0L, (u64)(g_modes[g_nmodes].gav));
    return g_nmodes++;
}

static int mode_num(CFDictionaryRef d) {
    int v = -1;
    CFNumberRef n = d ? (CFNumberRef)CFDictionaryGetValue(d, CFSTR("Mode")) : 0;
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

static ga_t mode_to_guest(cpu_t *c, int k, CFDictionaryRef nd) { /* the guest copy of a native mode in the list */
    static u32 get;
    CFIndex i, n;
    int want = mode_num(nd);
    if (k < 0 || !nd || !g_modes[k].nav || !g_modes[k].gav) return 0;
    if (!get) get = guest_sym("CoreFoundation", "_CFArrayGetValueAtIndex");
    n = CFArrayGetCount(g_modes[k].nav);
    for (i = 0; get && i < n; i++)
        if (mode_num((CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[k].nav, i)) == want) {
            ga_t a[2] = {g_modes[k].gav, ga_of(i)};
            return guest_call(c, get, 2, a);
        }
    return 0;
}

H(CGDisplayAvailableModes) { /* (display) -> CFArrayRef (not retained) */
    int k = modes_set(c, R(3));
    R(3) = k < 0 ? 0 : g_modes[k].gav;
}

H(CGDisplayBestModeForParameters) { /* (display, bpp, width, height, boolean_t *exact) */
    int k = modes_set(c, R(3)), ex = 0;
    CFDictionaryRef nd = 0;
    ga_t exactp = ga_of(R(7));
    if (k >= 0 && n_best) nd = n_best(g_modes[k].id, R(4), R(5), R(6), &ex);
    if (!ex) {
        CFDictionaryRef xd = mode_exact(k, (int)R(5), (int)R(6));
        if (xd) {
            nd = xd;
            ex = R(4) == 32;
        }
    }
    if (exactp) st32(exactp, (u32)ex);
    /* (the size asked for: what a switch to this mode means) */
    g_ask_w = (int)R(5);
    g_ask_h = (int)R(6);
    g_ask_mode = mode_num(nd);
    R(3) = mode_to_guest(c, k, nd);
    CGSLOG("[modes] best mode for %llu bpp %llux%llu -> mode %d exact %d (guest %08llx)\n", (u64)R(4), (u64)R(5),
        (u64)R(6), mode_num(nd), ex, (u64)R(3));
}

/* (display, bpp, width, height, double rate (f1), boolean_t *exact: r9) */
H(CGDisplayBestModeForParametersAndRefreshRate) {
    int k = modes_set(c, R(3)), ex = 0;
    CFDictionaryRef nd = 0;
    ga_t exactp = ga_of(R(O64(9, 8)));
    double rate;
    u64 fb = c->fpr[1];
    memcpy(&rate, &fb, 8);
    if (k >= 0 && n_bestr) nd = n_bestr(g_modes[k].id, R(4), R(5), R(6), rate, &ex);
    if (!ex) {
        CFDictionaryRef xd = mode_exact(k, (int)R(5), (int)R(6));
        if (xd) {
            nd = xd;
            ex = R(4) == 32;
        }
    }
    if (exactp) st32(exactp, (u32)ex);
    g_ask_w = (int)R(5);
    g_ask_h = (int)R(6);
    g_ask_mode = mode_num(nd);
    R(3) = mode_to_guest(c, k, nd);
}

/* display reconfiguration callbacks (CGDisplayRegisterReconfigurationCallback: HIToolbox's screen bounds, the
   game's own): called as guest code after a mode switch or a release, as 10.6's CG did. Without them HIToolbox
   kept the desktop's size after Halo switched to 800x600 and Halo centred its window for 1280 points. */
static struct {
    ga_t proc, user;
} g_reconfig_callbacks[16];

static int g_nreconfig_callbacks, g_mode_switched;

H(CGDisplayRegisterReconfigurationCallback) { /* (proc, userInfo) */
    if (g_nreconfig_callbacks < 16 && R(3)) {
        g_reconfig_callbacks[g_nreconfig_callbacks].proc = ga_of(R(3));
        g_reconfig_callbacks[g_nreconfig_callbacks].user = ga_of(R(4));
        g_nreconfig_callbacks++;
    }
    R(3) = 0;
}

H(CGDisplayRemoveReconfigurationCallback) {
    int i;
    for (i = 0; i < g_nreconfig_callbacks; i++)
        if (g_reconfig_callbacks[i].proc == ga_of(R(3)) && g_reconfig_callbacks[i].user == ga_of(R(4))) {
            g_reconfig_callbacks[i] = g_reconfig_callbacks[--g_nreconfig_callbacks];
            break;
        }
    R(3) = 0;
}

/* Display d got another resolution: tells the guest's CoreGraphics, QuickDraw and the callbacks of
   CGDisplayRegisterReconfigurationCallback. */
static void display_reconfigured(cpu_t *c, CGDirectDisplayID d) {
    int i, n = g_nreconfig_callbacks;
    ga_t a[3];
    __typeof__(g_reconfig_callbacks) cb;
    if (getenv("PPCX_NO_RECONFCB")) return;
    memcpy(cb, g_reconfig_callbacks, sizeof cb); /* (a callback may register or remove) */
    { /* 10.6's own procs (QuickDraw's GDevices, which HIToolbox and the game read, rebuild on 101) */
        extern void cgs_notify(cpu_t *, u32, const void *, u32);
        u32 dd[2] = {__builtin_bswap32(d), __builtin_bswap32(8 /* kCGDisplaySetModeFlag */)};
        cgs_notify(c, 100, dd, sizeof dd);
        cgs_notify(c, 101, dd, sizeof dd);
    }
    CGSLOG("[modes] display %#x reconfigured: %d callbacks\n", d, n);
    for (i = 0; i < n; i++) {
        a[0] = d;
        a[1] = 1 /* kCGDisplayBeginConfigurationFlag */;
        a[2] = cb[i].user;
        guest_call(c, cb[i].proc, 3, a);
    }
    for (i = 0; i < n; i++) {
        a[0] = d;
        a[1] = 8 /* kCGDisplaySetModeFlag */;
        a[2] = cb[i].user;
        guest_call(c, cb[i].proc, 3, a);
    }
    if (g_blue) {
        void appkit_notch_refresh(void);
        appkit_notch_refresh();
    }
}

/* display capture: native (only shield-level windows are seen: ours are raised there), or with
   PPCX_NO_CAPTURE=1 a success that changes nothing (the game's windows over the desktop) */
static int g_fake_capture;

static int capture_off(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_CAPTURE") ? 1 : 0;
    return v;
}

/* ---- screen memory ----
   Full-screen 2D games of the time (SDL 1.2's, and those using CGDisplayBaseAddress themselves) capture the display and
   write their pixels straight into its memory; nothing is flushed. There is no such memory now: they get a buffer of
   the desktop's size (desk_fb), and while they hold the display a thread compares it with what it last showed, about 60
   times a second, and puts the changed rows into a window over everything, scaled as a full-screen window is
   (fs_apply). The window comes with the first change, so a program that only asks for the address, or draws with OpenGL
   or in a window, never has it. PPCX_NO_SCREENFB=1: not shown, as before. */
static volatile int g_fb_cap; /* the guest holds the display */
static volatile u32 g_fb_wid; /* the window (native), 0: none */
static float g_fb_s, g_fb_x0, g_fb_y0; /* its scale and place on the screen */

static int fb_map(CGPoint *p, int back) {
    if (!g_fb_wid || g_fb_s <= 0) return 0;
    if (back) {
        p->x = p->x * g_fb_s + g_fb_x0;
        p->y = p->y * g_fb_s + g_fb_y0;
    } else {
        p->x = (p->x - g_fb_x0) / g_fb_s;
        p->y = (p->y - g_fb_y0) / g_fb_s;
    }
    return 1;
}

/* the window: made by the main thread, unseen until there is a picture */
static void *g_fb_nw, *g_fb_layer;
static ga_t g_fb_id;

/* The thread that shows the screen memory (above): compares it with the last picture and puts changed ones into the
   window over everything. */
static void *fb_thread(void *arg) {
    void appkit_win_setignoresmouse(void *, int), appkit_win_fbput(void *, CGImageRef);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    u8 *last = 0;
    int w = 0, h = 0, y;
    unsigned long n = 0;
    double t;
    (void)arg;
    for (;;) {
        CGRect D = CGDisplayBounds(CGMainDisplayID());
        int nw, nh, cap = g_fb_cap;
        const u8 *fb = (const u8 *)GPTR(g_fb);
        size_t rb;
        nw = g_req_w > 0 ? g_req_w : (int)D.size.width;
        nh = g_req_h > 0 ? g_req_h : (int)D.size.height;
        if (nw > g_rb / 4) nw = g_rb / 4;
        if (nh > g_rows) nh = g_rows;
        if (!cap || nw != w || nh != h) { /* released, or another mode: from the start, the screen black */
            if (g_fb_wid) {
                g_fb_wid = 0;
                appkit_win_fbput(g_fb_layer, 0);
                appkit_win_setignoresmouse(g_fb_nw, 1);
                CGSLOG("[cgs] screen memory no longer shown (%lu frames)\n", n);
            }
            free(last);
            last = 0;
            w = h = 0;
            if (!cap) {
                usleep(50000);
                continue;
            }
            if (!(last = calloc((size_t)nw * 4, (size_t)nh))) return 0;
            w = nw;
            h = nh;
        }
        rb = (size_t)w * 4;
        t = CFAbsoluteTimeGetCurrent();
        for (y = 0; y < h && !memcmp(last + (size_t)y * rb, fb + (size_t)y * (size_t)g_rb, rb); y++);
        if (y == h) {
            usleep(8000);
            continue;
        }
        for (; y < h; y++) memcpy(last + (size_t)y * rb, fb + (size_t)y * (size_t)g_rb, rb);
        {
            CFDataRef d = CFDataCreate(0, last, (CFIndex)(rb * (size_t)h));
            CGDataProviderRef dp = CGDataProviderCreateWithCFData(d);
            CGImageRef im = CGImageCreate((size_t)w, (size_t)h, 8, 32, rb, cs,
                kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipFirst, dp, 0, 0, kCGRenderingIntentDefault);
            appkit_win_fbput(g_fb_layer, im);
            CGImageRelease(im);
            CGDataProviderRelease(dp);
            CFRelease(d);
        }
        if (!g_fb_wid) {
            float s = (float)(D.size.width / w < D.size.height / h ? D.size.width / w : D.size.height / h);
            g_fb_s = s;
            g_fb_x0 = (float)(D.origin.x + (D.size.width - s * w) / 2);
            g_fb_y0 = (float)(D.origin.y + (D.size.height - s * h) / 2);
            appkit_win_setignoresmouse(g_fb_nw, 0);
            g_fb_wid = g_fb_id;
            n = 0;
            CGSLOG("[cgs] screen memory %dx%d shown in window %llu, scaled %.3f to %g,%g\n", w, h, (u64)g_fb_id, s,
                g_fb_x0, g_fb_y0);
        }
        n++;
        t = CFAbsoluteTimeGetCurrent() - t;
        usleep(t < 0.014 ? (useconds_t)(1e6 * (0.0165 - t)) : 2000);
    }
}

static void fb_watch(void) { /* the address was handed out, or the display captured */
    static int on;
    pthread_t th;
    CGRect D = CGDisplayBounds(CGMainDisplayID());
    int appkit_new_window(float, float, float, float, ga_t *, void **, void **);
    void appkit_win_fbsetup(void *, void *, int);
    if (on || !g_fb || !g_fb_cap || g_blue || !pthread_main_np() || getenv("PPCX_NO_SCREENFB")) return;
    on = 1;
    cgs_cid();
    make_foreground();
    if (appkit_new_window((float)D.origin.x, (float)D.origin.y, (float)D.size.width, (float)D.size.height, &g_fb_id,
            &g_fb_nw, &g_fb_layer))
        return;
    appkit_win_fbsetup(g_fb_nw, g_fb_layer, (int)CGShieldingWindowLevel() + 3);
    if (!pthread_create(&th, 0, fb_thread, 0)) pthread_detach(th);
}

static void fb_capture(int on) {
    if (on == g_fb_cap) return;
    /* (a captured display is black, and what was drawn goes with the release) */
    if (g_fb) memset(GPTR(g_fb), 0, (size_t)g_rows * (size_t)g_rb);
    g_fb_cap = on;
    fb_watch();
}

static int g_cap_atexit;

static void cgs_cap_cleanup(void) {
    CGReleaseAllDisplays();
    /* Only restore ColorSync settings if PPCX_GAMMA_SET actually modified gamma tables;
       on macOS 27, calling CGDisplayRestoreColorSyncSettings() corrupts the Apple LED Cinema Display LUT. */
    if (getenv("PPCX_GAMMA_SET")) CGDisplayRestoreColorSyncSettings();
}

/* (AppKit starts before the capture: its menu bar, first made on a captured display, raised an exception, and the
 * program was gone) */
static void cgs_cap_note(void) {
    if (!g_blue && pthread_main_np() && !getenv("PPCX_NO_SCREENFB")) {
        cgs_cid();
        make_foreground();
    }
    if (!g_cap_atexit) {
        g_cap_atexit = 1;
        atexit(cgs_cap_cleanup);
    }
}

H(CGDisplayCapture) {
    if (capture_off()) {
        g_fake_capture = 1;
        fb_capture(1);
        R(3) = 0;
        return;
    }
    cgs_cap_note();
    R(3) = (u32)CGDisplayCapture(cgs_display_known(R(3)) ? R(3) : CGMainDisplayID());
    if (!R(3)) fb_capture(1);
    CGSLOG("[cgs] display captured -> %lld\n", (u64)R(3));
}

H(CGDisplayCaptureWithOptions) {
    if (capture_off()) {
        g_fake_capture = 1;
        fb_capture(1);
        R(3) = 0;
        return;
    }
    cgs_cap_note();
    R(3) = (u32)CGDisplayCaptureWithOptions(cgs_display_known(R(3)) ? R(3) : CGMainDisplayID(), R(4));
    if (!R(3)) fb_capture(1);
    CGSLOG("[cgs] display captured -> %lld\n", (u64)R(3));
}

/* Capture only the main display even when a game asks for all displays: secondary monitors stay usable
   and cannot be left black if the game exits or crashes. PPCX_CAPTURE_ALL=1 restores capturing all. */
H(CGCaptureAllDisplays) {
    if (capture_off()) {
        g_fake_capture = 1;
        fb_capture(1);
        R(3) = 0;
        return;
    }
    cgs_cap_note();
    R(3) = (u32)(getenv("PPCX_CAPTURE_ALL") ? CGCaptureAllDisplays() : CGDisplayCapture(CGMainDisplayID()));
    if (!R(3)) fb_capture(1);
    CGSLOG("[cgs] all displays -> main captured -> %lld\n", (u64)R(3));
}

H(CGCaptureAllDisplaysWithOptions) {
    if (capture_off()) {
        g_fake_capture = 1;
        fb_capture(1);
        R(3) = 0;
        return;
    }
    cgs_cap_note();
    R(3) = (u32)(getenv("PPCX_CAPTURE_ALL") ? CGCaptureAllDisplaysWithOptions(R(3))
                                            : CGDisplayCaptureWithOptions(CGMainDisplayID(), R(3)));
    if (!R(3)) fb_capture(1);
    CGSLOG("[cgs] all displays -> main captured -> %lld\n", (u64)R(3));
}

H(CGDisplayRelease) { /* (display): the capture's mode goes back with it */
    CGDirectDisplayID d = CGMainDisplayID();
    CGError e = capture_off() ? 0 : CGDisplayRelease(cgs_display_known(R(3)) ? R(3) : d);
    R(3) = (u32)e;
    if (!e) fb_capture(0);
    if (!e && g_mode_switched) {
        g_mode_switched = 0;
        g_req_w = g_req_h = 0;
        fs_cover_all();
        display_reconfigured(c, d);
    }
}

H(CGReleaseAllDisplays) {
    CGError e = capture_off() ? 0 : CGReleaseAllDisplays();
    R(3) = (u32)e;
    if (!e) fb_capture(0);
    if (!e && g_mode_switched) {
        g_mode_switched = 0;
        g_req_w = g_req_h = 0;
        fs_cover_all();
        display_reconfigured(c, CGMainDisplayID());
    }
}

/* (display, CFDictionaryRef mode): the native mode with its number */
H(CGDisplaySwitchToMode) {
    int k = modes_set(c, R(3)), want = -1;
    CFIndex i, n;
    CGError e = kCGErrorIllegalArgument;
    {
        static u32 getv, numget;
        ga_t key, num;
        ga_t a[3];
        if (!getv) getv = guest_sym("CoreFoundation", "_CFDictionaryGetValue");
        if (!numget) numget = guest_sym("CoreFoundation", "_CFNumberGetValue");
        {
            static ga_t gk;
            if (!gk) gk = guest_cf_from_native(c, CFSTR("Mode"));
            key = gk;
        }
        if (getv && numget && key && R(4)) {
            a[0] = ga_of(R(4));
            a[1] = key;
            num = guest_call(c, getv, 2, a);
            if (num) {
                u32 tmp = (u32)mem_alloc(0, 16, MEM_LOW);
                if (tmp) {
                    a[0] = num;
                    a[1] = 9 /* kCFNumberIntType */;
                    a[2] = tmp;
                    if (guest_call(c, numget, 3, a)) want = (int)ld32(tmp);
                    mem_free(tmp, 16);
                }
            }
        }
    }
    /* (not switched: scaled) */
    if (want >= 0 && k >= 0 && g_modes[k].nav && fs_scale_on() && !getenv("PPCX_MODESWITCH")) {
        CFIndex j, nn = CFArrayGetCount(g_modes[k].nav);
        int req0w = g_req_w, req0h = g_req_h;
        for (j = 0; j < nn; j++) {
            CFDictionaryRef md = (CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[k].nav, j);
            if (mode_num(md) == want) {
                CFNumberRef nw = CFDictionaryGetValue(md, CFSTR("Width")),
                            nh = CFDictionaryGetValue(md, CFSTR("Height"));
                int mw = 0, mh = 0;
                if (nw) CFNumberGetValue(nw, kCFNumberIntType, &mw);
                if (nh) CFNumberGetValue(nh, kCFNumberIntType, &mh);
                /* (the nearest mode stood for the size asked) */
                if (want == g_ask_mode && g_ask_w > 0 && g_ask_h > 0) {
                    mw = g_ask_w;
                    mh = g_ask_h;
                }
                {
                    CGRect D = CGDisplayBounds(g_modes[k].id);
                    if ((int)D.size.width == mw && (int)D.size.height == mh)
                        g_req_w = g_req_h = 0;
                    else {
                        g_req_w = mw;
                        g_req_h = mh;
                    }
                }
                break;
            }
        }
        /* (a new mode begins black) */
        if (g_fb && g_fb_cap && (g_req_w != req0w || g_req_h != req0h))
            memset(GPTR(g_fb), 0, (size_t)g_rows * (size_t)g_rb);
        CGSLOG("[modes] mode %d (%dx%d) asked: not switched, full-screen windows scaled\n", want, g_req_w, g_req_h);
        R(3) = 0;
        /* (to a kept mode, or back to the display's own) */
        if ((g_req_w != req0w || g_req_h != req0h) && !getenv("PPCX_NO_VIRTMODE")) {
            g_mode_switched = g_req_w > 0;
            fs_cover_all();
            if (!g_req_w && g_fs_captured) {
                int i, left = 0;
                for (i = 0; i < MAXWIN; i++)
                    if (g_windows[i].wid && g_windows[i].fs) left = 1;
                if (!left) {
                    g_fs_captured = 0;
                    CGDisplayRelease(CGMainDisplayID());
                    CGSLOG("[cgs] display released: back to its own mode\n");
                }
            }
            display_reconfigured(c, g_modes[k].id);
        } /* (the display now reports that size) */
        return;
    }
    if (k >= 0 && g_modes[k].nav && n_switch && want >= 0 && !getenv("PPCX_NO_MODESWITCH")) {
        n = CFArrayGetCount(g_modes[k].nav);
        for (i = 0; i < n; i++)
            if (mode_num((CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[k].nav, i)) == want) {
                e = n_switch(g_modes[k].id, (CFDictionaryRef)CFArrayGetValueAtIndex(g_modes[k].nav, i));
                break;
            }
    } else if (want < 0)
        e = 0;
    CGSLOG("[modes] switch to mode %d -> %d\n", want, e);
    R(3) = (u32)e;
    if (!e && want >= 0 && k >= 0) {
        g_mode_switched = 1;
        display_reconfigured(c, g_modes[k].id);
    }
}

/* the display's current mode as 10.6 described it (a CFDictionary): width, height, depth, rate */
H(CGDisplayCurrentMode) { /* (display) -> CFDictionaryRef (not retained) */
    static ga_t cached;
    {
        int k = modes_set(c, R(3));
        ga_t g = (k >= 0 && n_curmode) ? mode_to_guest(c, k, n_curmode(g_modes[k].id)) : 0;
        if (g) {
            R(3) = g;
            return;
        }
    }
    if (!cached) {
        CFMutableDictionaryRef d =
            CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CGDirectDisplayID id = R(3) ? R(3) : CGMainDisplayID();
        long w = (long)CGDisplayPixelsWide(id), h = (long)CGDisplayPixelsHigh(id), bpp = 32, bps = 8, spp = 3, mode = 0;
        double rate = 60;
        CGDisplayModeRef m = CGDisplayCopyDisplayMode(id);
        if (m) {
            double r = CGDisplayModeGetRefreshRate(m);
            if (r > 0) rate = r;
            CGDisplayModeRelease(m);
        }
#define PUTN(k, t, v)                             \
    do {                                          \
        CFNumberRef n = CFNumberCreate(0, t, &v); \
        CFDictionarySetValue(d, CFSTR(k), n);     \
        CFRelease(n);                             \
    } while (0)
        PUTN("Width", kCFNumberLongType, w);
        PUTN("Height", kCFNumberLongType, h);
        PUTN("BitsPerPixel", kCFNumberLongType, bpp);
        PUTN("BitsPerSample", kCFNumberLongType, bps);
        PUTN("SamplesPerPixel", kCFNumberLongType, spp);
        PUTN("RefreshRate", kCFNumberDoubleType, rate);
        PUTN("Mode", kCFNumberLongType, mode);
        {
            long rb = w * 4;
            PUTN("RowBytes", kCFNumberLongType, rb);
        }
        CFDictionarySetValue(d, CFSTR("UsableForDesktopGUI"), kCFBooleanTrue);
        CFDictionarySetValue(d, CFSTR("IOFlags"), kCFBooleanFalse);
#undef PUTN
        cached = guest_cf_from_native(c, d); /* kept for good: the guest does not release it */
        CFRelease(d);
    }
    R(3) = cached;
}
