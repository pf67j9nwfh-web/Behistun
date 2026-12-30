/* cgs_retina.h - experimental 2x ("Retina") windows (included by cgs_win.h, after win_t and win_bits).

   PPCX_HIDPI=1 on a display with 2 pixels per point (Behistun Launcher: File > Sharp Text on Retina
   Displays) gives each window a backing store with twice the pixels in each direction and a native
   window of resolution 2. The guest's CoreGraphics contexts over the store start with a 2x transform,
   so text and paths drawn through CG are rendered at full resolution, and the blit draws the 2x pixels
   into the native window's 2x context. Ported from the first engine's liboah (oah_cgs.h, OAH_HIDPI).

   Two things need care:
   - QuickDraw and OpenGL read-back write pixels themselves and only know 1x. They get a 1x copy of the
     window (every second pixel of the 2x store, lowres_pull) and what they changed goes back as 2x2
     blocks (lowres_push, before every blit), so CG text drawn before or after keeps its resolution.
   - HIToolbox calls CGContextResetCTM before drawing a window, which drops the 2x transform:
     retina_reset_ctm_ret (a hook on its return) puts it back for contexts over a 2x store.
   CoreUI: with the 2x transform the 10.6 theme looks for 2x artwork it does not have and draws no title
   bar or controls. PPCX_CUISCALE=1 (set with PPCX_HIDPI by the behistun script) asks CoreUI for its 1x
   artwork, drawn through the 2x transform; a window frame is drawn at 1x into a bitmap and that image
   into the window (retina_fix_cuidraw). PPCX_DISPLAY_SCALE=n: assume that display scale (testing on a
   1x display). */

static float display_scale(void) {
    static float scale;
    if (!scale) {
        CGDisplayModeRef m = CGDisplayCopyDisplayMode(CGMainDisplayID());
        scale = 1;
        if (m) {
            if (CGDisplayModeGetWidth(m))
                scale = (float)CGDisplayModeGetPixelWidth(m) / (float)CGDisplayModeGetWidth(m);
            CGDisplayModeRelease(m);
        }
        if (getenv("PPCX_DISPLAY_SCALE")) scale = (float)atof(getenv("PPCX_DISPLAY_SCALE"));
        if (scale < 1) scale = 1;
    }
    return scale;
}

/* the scale new windows get: 2 with PPCX_HIDPI on a 2x display, else 1 (never for a screen saver's
   host, whose pixels go to the saver shim at 1x) */
static int retina_scale(void) {
    static int scale;
    if (!scale) {
        const char *e = getenv("PPCX_HIDPI");
        scale = (e && atoi(e) > 0 && display_scale() >= 1.5f && !getenv("OAH_FRAME_FILE") &&
                    !getenv("OAH_WINDOW_SPACE_LEVEL"))
                    ? 2
                    : 1;
        if (e) CGSLOG("[retina] windows at %dx (display scale %.2f)\n", scale, display_scale());
    }
    return scale;
}

/* ---- the 1x copy for QuickDraw and OpenGL read-back ---- */
/* guest address of the 1x copy's top-left pixel (laid out like a 1x store: the last h rows) */
static ga_t lowres_bits(win_t *w) {
    int h = (int)(w->h + 0.5f);
    if (h > g_rows) h = g_rows;
    if (h < 0) h = 0;
    return w->lowres + (u32)(g_rows - h) * (u32)g_rb;
}

/* the pixels QuickDraw or OpenGL changed in the 1x copy, into the 2x store as 2x2 blocks */
static void lowres_push(win_t *w) {
    int x, y, iw = w->lowres_w, ih = w->lowres_h;
    u8 *store, *copy;
    if (!w->lowres || iw <= 0 || ih <= 0) return;
    /* resized since: the next pull starts again */
    if ((int)(w->h + 0.5f) != ih) {
        w->lowres_h = 0;
        return;
    }
    store = GPTR(win_bits(w));
    copy = GPTR(lowres_bits(w));
    for (y = 0; y < ih; y++) {
        u32 *now = (u32 *)(copy + (size_t)y * g_rb), *was = (u32 *)(w->lowres_shadow + (size_t)y * g_rb), *row0, *row1;
        if (!memcmp(now, was, (size_t)iw * 4)) continue;
        row0 = (u32 *)(store + (size_t)(2 * y) * WIN_ROWBYTES(w));
        row1 = (u32 *)(store + (size_t)(2 * y + 1) * WIN_ROWBYTES(w));
        for (x = 0; x < iw; x++)
            if (now[x] != was[x]) {
                row0[2 * x] = row0[2 * x + 1] = row1[2 * x] = row1[2 * x + 1] = now[x];
                was[x] = now[x];
            }
    }
}

/* fill the 1x copy from the 2x store (every second pixel) and remember it, to see later what changed */
static void lowres_pull(win_t *w) {
    int x, y, iw = (int)(w->w + 0.5f), ih = (int)(w->h + 0.5f);
    const u8 *src;
    u8 *dst;
    if (!w->lowres) {
        w->lowres = mem_alloc(0x10000000u, (u32)g_rows * (u32)g_rb, MEM_ANYWHERE);
        w->lowres_shadow = malloc((size_t)g_rows * (size_t)g_rb);
        if (!w->lowres || !w->lowres_shadow) {
            CGSLOG("[retina] window %llu: no memory for the 1x copy\n", (u64)w->wid);
            return;
        }
    }
    if (iw > g_rb / 4) iw = g_rb / 4;
    if (ih > g_rows) ih = g_rows;
    if (iw <= 0 || ih <= 0) return;
    /* first what was drawn into the copy since it was last handed out */
    lowres_push(w);
    src = GPTR(win_bits(w));
    dst = GPTR(lowres_bits(w));
    for (y = 0; y < ih; y++) {
        const u32 *s = (const u32 *)(src + (size_t)(2 * y) * WIN_ROWBYTES(w));
        u32 *d = (u32 *)(dst + (size_t)y * g_rb);
        for (x = 0; x < iw; x++) d[x] = s[2 * x];
    }
    memcpy(w->lowres_shadow, dst, (size_t)ih * g_rb);
    w->lowres_w = iw;
    w->lowres_h = ih;
    if (++w->lowres_pulls <= 3) CGSLOG("[retina] window %llu: 1x copy handed out (%dx%d)\n", (u64)w->wid, iw, ih);
}

static void lowres_free(win_t *w) {
    if (w->lowres) mem_free(w->lowres, (u32)g_rows * (u32)g_rb);
    free(w->lowres_shadow);
    w->lowres = 0;
    w->lowres_shadow = 0;
    w->lowres_w = w->lowres_h = 0;
}

/* ---- the native window at 2x ---- */
/* resolution 2 for the native window, set before its first context: then the native window context has
   device scale 2 and the blit's 2x image reaches the screen pixel for pixel (macOS 27; on Mojave the
   context stayed 1x, and liboah drew the pixels again into a window server surface through CGL) */
static void retina_window_setup(win_t *w) {
    NSKY(int, CGSSetWindowResolution, (u32, u32, double));
    if (WIN_SCALE(w) < 2 || !p_CGSSetWindowResolution) return;
    CGSLOG("[retina] window %llu resolution 2 -> %d\n", (u64)w->wid, p_CGSSetWindowResolution(cgs_cid(), w->wid, 2.0));
}

/* ---- guest contexts over a 2x store ---- */
/* the window whose 2x store this guest context draws into, if any: one of the contexts made by
   CGWindowContextCreate, or any bitmap context whose pixels lie in such a store (AppKit makes many) */
static win_t *retina_window_of_ctx(cpu_t *c, ga_t ctx) {
    static u32 f_getdata;
    ga_t a[1], data = 0;
    int i, k;
    if (!ctx || retina_scale() < 2) return 0;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (!w->wid || WIN_SCALE(w) < 2) continue;
        for (k = 0; k < w->ngctx; k++)
            if (w->gctx[k] == ctx) return w;
    }
    if (!f_getdata) f_getdata = guest_sym("CoreGraphics", "_CGBitmapContextGetData");
    if (!f_getdata || !pthread_main_np()) return 0; /* (guest calls from a hook: on the main thread only) */
    a[0] = ctx;
    data = guest_call(c, f_getdata, 1, a);
    if (!data) return 0;
    for (i = 0; i < MAXWIN; i++) {
        win_t *w = &g_windows[i];
        if (w->wid && WIN_SCALE(w) > 1 && w->store && data >= w->store &&
            data < w->store + ga_of((WIN_ROWS(w) * WIN_ROWBYTES(w))))
            return w;
    }
    return 0;
}

/* multiply a guest context's transform by the window's scale (CGContextConcatCTM; a CGAffineTransform of
   six floats goes in r4-r9, as Darwin PowerPC passes structures in general registers) */
static void retina_scale_ctm(cpu_t *c, ga_t ctx, int scale) {
    static u32 f_concat;
    double t[6] = {scale, 0, 0, scale, 0, 0};
    ga_t a[7] = {ctx};
    if (!f_concat) f_concat = guest_sym("CoreGraphics", "_CGContextConcatCTM");
    if (!f_concat || scale < 2) return;
    guest_call_f(c, f_concat, 7, a, 1, 6, t);
}

/* hook (guest.c): CGContextResetCTM returned - put the 2x transform back on a context over a 2x store.
   CGContextResetCTM resets to the context's base CTM; if HIToolbox/AppKit saved our 2x scale into the base
   CTM (CGContextSetBaseCTM), the CTM is already 2x on return - concatenating 2x again blew menu drawers up
   to 4x (contents too large and cut off until mouseover redrew them). Check the CTM first. */
void retina_reset_ctm_ret(cpu_t *c, ga_t ctx) {
    win_t *w = retina_window_of_ctx(c, ctx);
    float t[6];
    if (!w) return;
    if (guest_ctm(c, ctx, t) && (t[0] * t[0] + t[1] * t[1] >= 2.25f || t[2] * t[2] + t[3] * t[3] >= 2.25f)) return;
    retina_scale_ctm(c, ctx, WIN_SCALE(w));
}

int retina_on(void) {
    return retina_scale() > 1;
}

/* CUIDraw(ctx in r8, options in r9, ...) with PPCX_CUISCALE: see the top of this file. The window frame is
   drawn at 1x into a bitmap of its size and drawn from there; other widgets get a copy of their options
   with kCUIScaleKey = PPCX_CUISCALE (1), released 32 calls later. Options holding NULL entries (Keynote's)
   are left alone: copying one trapped in CFRetain(NULL). */
static int cui_scale_on(void) {
    static int on = -1;
    if (on < 0) on = retina_scale() > 1 && getenv("PPCX_CUISCALE") && atof(getenv("PPCX_CUISCALE")) > 0;
    return on;
}

/* a CFString value of an options dictionary */
static int retina_cui_string(cpu_t *c, ga_t dict, u32 keysym, char *out, int n) {
    static u32 f_get, f_getcstr;
    ga_t a[4], key, v;
    u32 mark, scratch;
    out[0] = 0;
    if (!f_get) {
        f_get = guest_sym("CoreFoundation", "_CFDictionaryGetValue");
        f_getcstr = guest_sym("CoreFoundation", "_CFStringGetCString");
    }
    if (!f_get || !f_getcstr || !keysym) return 0;
    key = ldp(keysym);
    a[0] = dict;
    a[1] = key;
    v = guest_call(c, f_get, 2, a);
    if (!v) return 0;
    mark = guest_scratch_mark();
    if ((scratch = guest_scratch((u32)n))) {
        /* kCFStringEncodingUTF8 */
        a[0] = v;
        a[1] = scratch;
        a[2] = (u32)n;
        a[3] = 0x08000100u;
        if (guest_call(c, f_getcstr, 4, a)) {
            memcpy(out, GPTR(scratch), (size_t)n);
            out[n - 1] = 0;
        }
    }
    guest_scratch_release(mark);
    return out[0] != 0;
}

/* hook (guest.c): CUIDraw's entry */
void retina_fix_cuidraw(cpu_t *c) {
    static u32 f_get, f_copy, f_set, f_mknum, f_release, f_count, f_keysvals, key_scale_sym, key_widget_sym;
    static u32 f_cs, f_bitmap, f_image, f_draw, f_ctxrel, f_imgrel, f_cuidraw;
    static ga_t colorspace, scale_num, ring[32];
    static int ring_i, in_frame;
    ga_t a[8], opts = ga_of(c->gpr[9]), key, v;
    u32 cnt;
    char widget[48];
    if (!opts || !pthread_main_np() || in_frame) return;
    if (!f_get) {
        f_get = guest_sym("CoreFoundation", "_CFDictionaryGetValue");
        f_copy = guest_sym("CoreFoundation", "_CFDictionaryCreateMutableCopy");
        f_set = guest_sym("CoreFoundation", "_CFDictionarySetValue");
        f_mknum = guest_sym("CoreFoundation", "_CFNumberCreate");
        f_release = guest_sym("CoreFoundation", "_CFRelease");
        f_count = guest_sym("CoreFoundation", "_CFDictionaryGetCount");
        f_keysvals = guest_sym("CoreFoundation", "_CFDictionaryGetKeysAndValues");
        key_scale_sym = guest_sym("CoreUI", "_kCUIScaleKey");
        key_widget_sym = guest_sym("CoreUI", "_kCUIWidgetKey");
        f_cs = guest_sym("CoreGraphics", "_CGColorSpaceCreateDeviceRGB");
        f_bitmap = guest_sym("CoreGraphics", "_CGBitmapContextCreate");
        f_image = guest_sym("CoreGraphics", "_CGBitmapContextCreateImage");
        f_draw = guest_sym("CoreGraphics", "_CGContextDrawImage");
        f_ctxrel = guest_sym("CoreGraphics", "_CGContextRelease");
        f_imgrel = guest_sym("CoreGraphics", "_CGImageRelease");
        f_cuidraw = guest_sym("CoreUI", "_CUIDraw");
    }
    if (!f_get || !f_copy || !f_set || !f_mknum || !f_release || !f_count || !f_keysvals || !key_scale_sym) return;
    key = ldp(key_scale_sym);
    a[0] = opts;
    a[1] = key;
    v = guest_call(c, f_get, 2, a);
    if (v) return; /* the caller chose a scale itself */
    /* a window frame (the title bar's background): drawn at 1x into a bitmap of its size, and that into the window */
    if (retina_cui_string(c, opts, key_widget_sym, widget, sizeof widget) && !strcmp(widget, "kCUIWidgetWindowFrame") &&
        f_cs && f_bitmap && f_image && f_draw && f_ctxrel && f_imgrel && f_cuidraw && !getenv("PPCX_NO_CUIFRAME1X")) {
        ga_t bitmap, img;
        reg_t saved[8];
        CGRect r = arg_rect(c, 1, 1);
        double v4[4];
        int W, H, k;
        /* CUIDraw(renderer r3, CGRect in r4-r7, ctx r8, options r9, r10) */
        for (k = 0; k < 8; k++) saved[k] = c->gpr[3 + k];
        W = (int)(r.size.width + 0.999);
        H = (int)(r.size.height + 0.999);
        if (W > 0 && H > 0 && W <= 8192 && H <= 8192) {
            if (!colorspace) colorspace = guest_call(c, f_cs, 0, a);
            /* premultiplied ARGB */
            a[0] = 0;
            a[1] = gint((u32)W);
            a[2] = gint((u32)H);
            a[3] = 8;
            a[4] = 0;
            a[5] = colorspace;
            a[6] = 2;
            if ((bitmap = guest_call(c, f_bitmap, 7, a))) {
                a[0] = ga_of(saved[0]);
                a[5] = bitmap;
                a[6] = ga_of(saved[6]);
                a[7] = ga_of(saved[7]);
                v4[0] = v4[1] = 0;
                v4[2] = r.size.width;
                v4[3] = r.size.height;
                in_frame = 1;
                guest_call_f(c, f_cuidraw, 8, a, 1, 4, v4);
                in_frame = 0;
                a[0] = bitmap;
                img = guest_call(c, f_image, 1, a);
                if (img) {
                    a[0] = ga_of(saved[5]);
                    a[5] = img;
                    memcpy(v4, &r, sizeof v4);
                    guest_call_f(c, f_draw, 6, a, 1, 4, v4);
                    a[0] = img;
                    guest_call(c, f_imgrel, 1, a);
                }
                a[0] = bitmap;
                guest_call(c, f_ctxrel, 1, a);
                for (k = 0; k < 8; k++) c->gpr[3 + k] = saved[k];
                hook_skip(0);
                return;
            }
        }
        for (k = 0; k < 8; k++) c->gpr[3 + k] = saved[k];
    }
    /* other widgets: the options with the scale set */
    a[0] = opts;
    cnt = guest_call(c, f_count, 1, a);
    if (cnt > 64) return;
    {
        u32 mark = guest_scratch_mark(), kv = guest_scratch(2 * 64 * WSZ), i;
        int has_null = !kv;
        if (kv) {
            a[0] = opts;
            a[1] = kv;
            a[2] = kv + 64 * WSZ;
            guest_call(c, f_keysvals, 3, a);
            for (i = 0; i < cnt; i++)
                if (!ldp(kv + i * WSZ) || !ldp(kv + (64 + i) * WSZ)) has_null = 1;
        }
        guest_scratch_release(mark);
        if (has_null) return;
    }
    if (!scale_num) {
        double want = atof(getenv("PPCX_CUISCALE"));
        u64 bits;
        u32 mark = guest_scratch_mark(), num = guest_scratch(8);
        if (num) {
            /* a big-endian double */
            memcpy(&bits, &want, 8);
            st32(num, (u32)(bits >> 32));
            st32(num + 4, (u32)bits);
            /* kCFNumberDoubleType */
            a[0] = 0;
            a[1] = 13;
            a[2] = num;
            scale_num = guest_call(c, f_mknum, 3, a);
        }
        guest_scratch_release(mark);
        if (!scale_num) return;
    }
    a[0] = 0;
    a[1] = 0;
    a[2] = opts;
    if (!(v = guest_call(c, f_copy, 3, a))) return;
    a[0] = v;
    a[1] = key;
    a[2] = scale_num;
    guest_call(c, f_set, 3, a);
    c->gpr[9] = v;
    /* the copy must outlive this call */
    if (ring[ring_i]) {
        a[0] = ring[ring_i];
        guest_call(c, f_release, 1, a);
    }
    ring[ring_i] = v;
    ring_i = (ring_i + 1) & 31;
}

int retina_cui_on(void) {
    return cui_scale_on();
}
