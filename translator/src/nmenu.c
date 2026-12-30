/* nmenu.c - the guest's menus as this Mac's own. In 10.5 and 10.6 every menu, Cocoa's too, is a HIToolbox menu, and
   HIToolbox can fill one without showing it (__SimulateMenuOpening: the populate, enable and opening events, so a Cocoa
   delegate and validateMenuItem: as well) and take a choice as if it had been made in its own (__SimulateMenuSelection:
   the next MenuSelect or _HandleMenuSelection returns it, with every event of a real one).
   - The menu bar: each native title (appkit.c) has a submenu that knows its MenuRef. AppKit asks for its items as it
   opens (menuNeedsUpdate:): they are read from the guest's. A choice goes back at the guest's next event.
   - Pop-up and contextual menus (__HandlePopUpMenuSelection7, PopUpMenuSelect): a native menu at the same place.
   - While a menu is open the guest's run loop gets its passes in the tracking mode (timers, main-thread calls), and the
   open menus follow what the app changes in them.
   - An app that calls MenuSelect itself brings its menus up to date only once it has the click. It gets one, without a
   menu opening, when the pointer comes into the menu bar (nm_prime).
   - The guest's own menus are used, as before, for one that native items cannot show (a definition of the app's own, a
   view in an item, an item only the app can draw), and when the app is busy: AppKit's tracking ends and the title's
   click goes to the guest. PPCX_GUEST_MENUS=1 (App Settings): always. Main thread only. PPCX_NMENU_LOG=1 logs,
   PPCX_NMENU_DUMP=1 or 2 counts or lists every item once. */
#include "ppcx.h"
#include <dlfcn.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)

/* The selector with this name. */
static SEL S(const char *n) {
    return sel_registerName(n);
}

/* The class with this name. */
static id C(const char *n) {
    return (id)objc_getClass(n);
}

cpu_t *cpu_current(void);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
void hook_skip(ga_t);

static int g_log = -1;
#undef NL
#define NL(...)                                                                       \
    do {                                                                              \
        if (g_log < 0) g_log = getenv("PPCX_NMENU_LOG") || getenv("PPCX_NMENU_DUMP"); \
        if (g_log) fprintf(stderr, "[nmenu] " __VA_ARGS__);                           \
    } while (0)
extern int g_blue;

int nm_on(void) {
    static int v = -1;
    if (v < 0) v = !g_blue && !getenv("PPCX_GUEST_MENUS") && !getenv("PPCX_NOAPPKIT");
    return v;
}

static double now(void) {
    return CFAbsoluteTimeGetCurrent() * 1000;
}

/* the titles' menus (mb_publish) */
ga_t g_nm_ref[64];
int g_nm_nref;
volatile int g_nm_safe; /* the main thread waits for events (mach.c): guest code may run */
void appkit_nm_to_guest(int title); /* appkit.c: AppKit's tracking ends, the guest gets the click */
void cgs_nm_click(void); /* cgs_win.h: a click in the guest's bar */
void cgs_nm_mouseup(void);
int cgs_nm_popup_origin(CGPoint *);
/* the pointer is in the menu bar; the last pass at a safe place */
static int g_bar;
static double g_safe_t;

/* a pass of the main run loop, which may open a menu: not in the middle of the app's code while the pointer is in the
   menu bar, unless the app has been busy for 0.4 s */
int nm_hold(void) {
    int cgs_pointer_in_bar(void);
    if (g_nm_safe) {
        g_safe_t = now();
        return 0;
    }
    return nm_on() && (g_bar || cgs_pointer_in_bar()) && now() - g_safe_t < 400;
}

/* g_nm_safe as the tracking began (all of it runs inside that wait) */
static int g_track_safe;
static int g_track, g_popup; /* AppKit tracks a menu; a pop-up's */
static ga_t g_pick_menu;
static int g_pick_item, g_pick_title; /* (the title it was under, -1: a pop-up menu's) */

enum {
    fCOUNT,
    fATTR,
    fTEXT,
    fSUB,
    fMARK,
    fKEY,
    fMOD,
    fGLYPH,
    fEN,
    fICON,
    fVIEW,
    fMDEF,
    fSTYLE,
    fINDENT,
    fOPEN,
    fCLOSE,
    fSELECT,
    fQUIT,
    fFRONT,
    fWCLASS,
    fBUTTON,
    fGETPORT,
    fSETPORT,
    fHID,
    fMINW,
    fN
};

static u32 guest_func(int k) {
    static const char *const n[fN] = {"_CountMenuItems", "_GetMenuItemAttributes", "_CopyMenuItemTextAsCFString",
        "_GetMenuItemHierarchicalMenu", "_GetItemMark", "_GetMenuItemCommandKey", "_GetMenuItemModifiers",
        "_GetMenuItemKeyGlyph", "_IsMenuItemEnabled", "_GetMenuItemIconHandle", "_HIMenuGetItemView",
        "_GetMenuDefinition", "_GetItemStyle", "_GetMenuItemIndent", "__SimulateMenuOpening", "__SimulateMenuClosed",
        "__SimulateMenuSelection", "_GetIndMenuItemWithCommandID", "_FrontWindow", "_GetWindowClass",
        "_GetCurrentEventButtonState", "_GetPort", "_SetPort", "_GetMenuItemHierarchicalID", "__GetMenuMinimumWidth"};
    static u32 f[fN];
    static int done;
    if (!done) {
        int i;
        done = 1;
        for (i = 0; i < fN; i++)
            if (!(f[i] = guest_sym(i == fGETPORT || i == fSETPORT ? "QD" : "HIToolbox", n[i]))) NL("no %s\n", n[i]);
    }
    return f[k];
}

static ga_t guest_menu_call(cpu_t *c, int k, int n, ga_t a0, ga_t a1, ga_t a2, ga_t a3) {
    ga_t a[4] = {a0, a1, a2, a3};
    return guest_func(k) ? guest_call(c, guest_func(k), n, a) : 0;
}

static void cfrel(cpu_t *c, ga_t o) {
    static u32 f;
    if (!f) f = guest_sym("CoreFoundation", "_CFRelease");
    if (o && f) guest_call(c, f, 1, &o);
}

/* the application menu: the one with Quit */
ga_t nm_appmenu(cpu_t *c) {
    u32 m = guest_scratch_mark(), p = guest_scratch(32);
    ga_t r = 0, a[5] = {0, 0x71756974, 1, p, p + 16};
    if (guest_func(fQUIT) && !(s32)guest_call(c, guest_func(fQUIT), 5, a)) r = ldp(p);
    guest_scratch_release(m);
    return r;
}

/* ---- a native menu and what its items were made from ---- */
/* (title: its place in the bar, else -1) */
typedef struct {
    ga_t ref;
    int title, n, open, fonts;
    unsigned long hash[1024];
    ga_t subref[1024];
} rec_t;

#define MAXIT 1024
static id g_open[16];
static int g_nopen;
static id delegate(void);

static rec_t *menu_record(id m) {
    id d = m ? objc_getAssociatedObject(m, "nm") : 0;
    return d ? (rec_t *)CFDataGetMutableBytePtr((CFMutableDataRef)d) : 0;
}

static void setup(id m, ga_t ref, int title) {
    CFMutableDataRef d = CFDataCreateMutable(0, 0);
    rec_t *r;
    CFDataSetLength(d, sizeof(rec_t));
    r = (rec_t *)CFDataGetMutableBytePtr(d);
    r->ref = ref;
    r->title = title;
    MSG(void, BOOL)(m, S("setAutoenablesItems:"), NO);
    MSG(void, id)(m, S("setDelegate:"), delegate());
    if (class_respondsToSelector(object_getClass(m), S("setAllowsContextMenuPlugIns:")))
        MSG(void, BOOL)(m, S("setAllowsContextMenuPlugIns:"), NO);
    objc_setAssociatedObject(m, "nm", (id)d, OBJC_ASSOCIATION_RETAIN);
    CFRelease(d);
}

static id newmenu(ga_t ref, CFStringRef t) {
    id m = MSG(id, id)(MSG(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), (id)(t ? t : CFSTR("")));
    setup(m, ref, -1);
    return m;
}

void nm_bar_attach(id m, int i) {
    setup(m, i < g_nm_nref && i < 64 ? g_nm_ref[i] : 0, i);
}

/* one item's data */
typedef struct {
    CFStringRef t;
    u32 attr;
    ga_t sub, view, icon;
    int mark, key, mods, glyph, en, icty, style, indent;
} it_t;

/* Reads item i of a guest menu into o: text, attributes, mark, keys, icon, submenu. */
static void read_item(cpu_t *c, ga_t menu, int i, it_t *o) {
    u32 m = guest_scratch_mark(), p = guest_scratch(64);
    memset(o, 0, sizeof *o);
    guest_menu_call(c, fATTR, 3, menu, (ga_t)i, p, 0);
    o->attr = ld32(p);
    if (!(o->attr & 0x40)) { /* (not a separator) */
        stp(p, 0);
        if (!(short)guest_menu_call(c, fTEXT, 3, menu, (ga_t)i, p, 0) && ldp(p)) {
            ga_t g = ldp(p);
            o->t = guest_cfstring_native(c, g);
            cfrel(c, g);
        }
        stp(p, 0);
        if (!(short)guest_menu_call(c, fSUB, 3, menu, (ga_t)i, p, 0)) o->sub = ldp(p);
        st32(p, 0);
        guest_menu_call(c, fMARK, 3, menu, (ga_t)i, p, 0);
        o->mark = ld16(p);
        /* (the submenu's ID is kept there) */
        if (o->sub && o->mark) {
            st32(p, 0);
            guest_menu_call(c, fHID, 3, menu, (ga_t)i, p, 0);
            if (ld16(p) == o->mark) o->mark = 0;
        }
        st32(p, 0);
        guest_menu_call(c, fKEY, 4, menu, (ga_t)i, 0, p);
        o->key = ld16(p);
        st32(p, 0);
        guest_menu_call(c, fGLYPH, 3, menu, (ga_t)i, p, 0);
        o->glyph = ld16(p);
        if (o->key || o->glyph) {
            st32(p, 0);
            guest_menu_call(c, fMOD, 3, menu, (ga_t)i, p, 0);
            o->mods = ld8(p);
        }
        st32(p, 0);
        guest_menu_call(c, fSTYLE, 3, menu, (ga_t)i, p, 0);
        o->style = ld8(p);
        st32(p, 0);
        guest_menu_call(c, fINDENT, 3, menu, (ga_t)i, p, 0);
        o->indent = (int)ld32(p);
        st32(p, 0);
        stp(p + 8, 0);
        if (!(short)guest_menu_call(c, fICON, 4, menu, (ga_t)i, p, p + 8) && (o->icon = ldp(p + 8))) o->icty = ld8(p);
        stp(p, 0);
        if (guest_func(fVIEW) && !(s32)guest_menu_call(c, fVIEW, 4, menu, (ga_t)i, 0, p)) o->view = ldp(p);
        o->en = (guest_menu_call(c, fEN, 2, menu, (ga_t)i, 0, 0) & 0xff) != 0;
    }
    guest_scratch_release(m);
}

static int item_count(cpu_t *c, ga_t menu) {
    int n = (int)(guest_menu_call(c, fCOUNT, 1, menu, 0, 0, 0) & 0xffff);
    return n > MAXIT ? MAXIT : n;
}

/* (the standard one: an error) */
static int own_def(cpu_t *c, ga_t menu) {
    u32 m = guest_scratch_mark(), p = guest_scratch(32);
    int r = guest_func(fMDEF) && !(s32)guest_menu_call(c, fMDEF, 2, menu, p, 0, 0);
    guest_scratch_release(m);
    return r;
}

/* a definition of the app's own over items that have words (the font menus of Word and InDesign): the words will do. (A
   color or pattern palette's items have none, or a letter.) */
static int worded(cpu_t *c, ga_t menu) {
    int i, n = item_count(c, menu), k = 0, w = 0;
    for (i = 1; i <= n; i += n > 60 ? n / 20 : 1) {
        it_t o;
        read_item(c, menu, i, &o);
        if (!(o.attr & 0x60)) {
            k++;
            w += o.t && CFStringGetLength(o.t) > 2;
        }
        if (o.t) CFRelease(o.t);
    }
    return k && w * 4 >= k * 3;
}

/* an item the app draws, off and without words: a gap (the Services menu's) */
static int is_gap(const it_t *o) {
    return (o->attr & 0x800) && !o->en && (!o->t || !CFStringGetLength(o->t));
}

/* only the app can draw this menu itself: a definition of its own without words, a view, or an item it draws that has
   no words. Does not recurse into submenus, so one graphic submenu (e.g. a border or color palette) doesn't force the
   whole top-level menu and menu-bar drag back to the old guest menus. */
static int guest_only(cpu_t *c, ga_t menu, int depth) {
    int i, n;
    (void)depth;
    if (own_def(c, menu) && !worded(c, menu)) return 1;
    n = item_count(c, menu);
    for (i = 1; i <= n; i++) {
        u32 m = guest_scratch_mark(), p = guest_scratch(16), attr;
        ga_t v = 0;
        int bad = 0;
        guest_menu_call(c, fATTR, 3, menu, (ga_t)i, p, 0);
        attr = ld32(p);
        if (!(attr & 0x60)) {
            stp(p, 0);
            if (guest_func(fVIEW) && !(s32)guest_menu_call(c, fVIEW, 4, menu, (ga_t)i, 0, p)) v = ldp(p);
            if (v)
                bad = 1;
            else if (attr & 0x800) {
                it_t o;
                read_item(c, menu, i, &o);
                bad = (!o.t || !CFStringGetLength(o.t)) && !is_gap(&o);
                if (o.t) CFRelease(o.t);
            }
        }
        guest_scratch_release(m);
        if (bad) return 1;
    }
    return 0;
}

/* a submenu only the app can draw (a color or border palette). One with its own definition is filled first. */
static int drawn_sub(cpu_t *c, ga_t sub) {
    int r, own = own_def(c, sub);
    if (own) guest_menu_call(c, fOPEN, 3, sub, 0, 0, 0);
    r = guest_only(c, sub, 0);
    if (own) guest_menu_call(c, fCLOSE, 2, sub, 0, 0, 0);
    return r;
}

/* ---- an item's picture: drawn by the guest into a bitmap ---- */
/* a message to a guest object */
static ga_t guest_send(cpu_t *c, ga_t o, const char *sel, ga_t arg) {
    static u32 fs, fm;
    ga_t a[3];
    u32 m = guest_scratch_mark();
    if (!fs) {
        fs = guest_sym("libobjc.A.dylib", "_sel_registerName");
        fm = guest_sym("libobjc.A.dylib", "_objc_msgSend");
    }
    if (!fs || !fm || !o) return 0;
    a[0] = guest_strdup(sel);
    a[1] = guest_call(c, fs, 1, a);
    a[0] = o;
    a[2] = arg;
    guest_scratch_release(m);
    return guest_call(c, fm, 3, a);
}

/* a Cocoa item's NSImage (icon type 11): as TIFF; the size it is drawn at from "NSSize: {16, 16}" */
static CGImageRef nsimage(cpu_t *c, ga_t im, double *pw, double *ph) {
    static u32 fs;
    u32 m = guest_scratch_mark();
    ga_t a[3], key, d;
    CFStringRef t;
    char b[80] = "", *q;
    CGImageRef best = 0;
    ga_t pool, bytes;
    u32 len;
    static u32 fcls;
    if (!fcls) {
        fcls = guest_sym("libobjc.A.dylib", "_objc_getClass");
        fs = guest_sym("CoreFoundation", "_CFStringCreateWithCString");
    }
    if (!fcls || !fs) return 0;
    a[0] = guest_strdup("NSAutoreleasePool");
    pool = guest_send(c, guest_call(c, fcls, 1, a), "new", 0);
    a[0] = 0;
    a[1] = guest_strdup("size");
    a[2] = 0x600;
    key = guest_call(c, fs, 3, a);
    if ((d = guest_send(c, guest_send(c, im, "valueForKey:", key), "description", 0)) &&
        (t = guest_cfstring_native(c, d))) {
        CFStringGetCString(t, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(t);
    }
    cfrel(c, key);
    guest_scratch_release(m);
    if ((q = strchr(b, '{')) && sscanf(q, "{%lf, %lf}", pw, ph) == 2 && *pw >= 1 && *ph >= 1 && *pw <= 128 &&
        *ph <= 128 && (d = guest_send(c, im, "TIFFRepresentation", 0)) && (bytes = guest_send(c, d, "bytes", 0)) &&
        (len = (u32)guest_send(c, d, "length", 0)) && len < 64u << 20) {
        CFDataRef hd = CFDataCreate(0, GPTR(bytes), len);
        static const void *(*mk)(CFDataRef, CFDictionaryRef);
        static size_t (*cn)(const void *);
        static CGImageRef (*at)(const void *, size_t, CFDictionaryRef);
        if (!mk) {
            void *h = dlopen("/System/Library/Frameworks/ImageIO.framework/ImageIO", RTLD_LAZY);
            *(void **)&mk = dlsym(h, "CGImageSourceCreateWithData");
            *(void **)&cn = dlsym(h, "CGImageSourceGetCount");
            *(void **)&at = dlsym(h, "CGImageSourceCreateImageAtIndex");
        }
        const void *src = mk && cn && at ? mk(hd, 0) : 0;
        size_t k, n = src ? cn(src) : 0;
        for (k = 0; k < n; k++) { /* the smallest one sharp at 2x, else the largest */
            CGImageRef i = at(src, k, 0);
            double w = i ? CGImageGetWidth(i) : 0, bw = best ? CGImageGetWidth(best) : 0;
            if (i && (!best || (bw < *pw * 2 ? w > bw : w >= *pw * 2 && w < bw))) {
                if (best) CGImageRelease(best);
                best = i;
            } else if (i)
                CGImageRelease(i);
        }
        if (src) CFRelease(src);
        CFRelease(hd);
    }
    guest_send(c, pool, "release", 0);
    return best;
}

/* The item's icon as a CGImage, drawn by the guest into a bitmap; *pw, *ph: its size in points. 0: none, or a kind
   that can't be shown. */
static CGImageRef item_picture(cpu_t *c, it_t *o, double *pw, double *ph) {
    static u32 fctx, frel, fcs, fcsr, fdraw, fplot, fw, fh;
    u32 m, r;
    ga_t cs, cx, a[8], buf;
    int w = 16, h = 16, sc = 2;
    CGImageRef im = 0;
    if (o->icty == 11) return nsimage(c, o->icon, pw, ph);
    if (o->icty != 6 && o->icty != 7) return 0; /* IconRef, CGImage */
    if (!fctx) {
        fctx = guest_sym("CoreGraphics", "_CGBitmapContextCreate");
        frel = guest_sym("CoreGraphics", "_CGContextRelease");
        fcs = guest_sym("CoreGraphics", "_CGColorSpaceCreateDeviceRGB");
        fcsr = guest_sym("CoreGraphics", "_CGColorSpaceRelease");
        fdraw = guest_sym("CoreGraphics", "_CGContextDrawImage");
        fw = guest_sym("CoreGraphics", "_CGImageGetWidth");
        fh = guest_sym("CoreGraphics", "_CGImageGetHeight");
        fplot = guest_sym("HIServices", "_PlotIconRefInContext");
    }
    if (!fctx || !frel || !fcs || !fcsr || (o->icty == 7 ? !fdraw || !fw || !fh : !fplot)) return 0;
    if (o->icty == 7) {
        a[0] = o->icon;
        w = (int)guest_call(c, fw, 1, a);
        h = (int)guest_call(c, fh, 1, a);
        sc = 1;
    }
    if (w < 1 || h < 1 || w > 128 || h > 128) return 0;
    {
        int pxw = w * sc, pxh = h * sc, rb = pxw * 4;
        double sizes[4] = {0, 0, pxw, pxh};
        int k;
        m = guest_scratch_mark();
        buf = guest_scratch((u32)(rb * pxh));
        r = guest_scratch(32);
        if (!buf || !r) {
            guest_scratch_release(m);
            return 0;
        }
        cs = guest_call(c, fcs, 0, a);
        a[0] = buf;
        a[1] = (ga_t)pxw;
        a[2] = (ga_t)pxh;
        a[3] = 8;
        a[4] = (ga_t)rb;
        a[5] = cs;
        a[6] = 1 /* premultiplied last */;
        if ((cx = guest_call(c, fctx, 7, a))) {
            double keep[8];
            memcpy(keep, &c->fpr[1], sizeof keep);
            if (WSZ == 8)
                for (k = 0; k < 4; k++) {
                    u64 b;
                    memcpy(&b, &sizes[k], 8);
                    st32(r + 8 * (u32)k, (u32)(b >> 32));
                    st32(r + 8 * (u32)k + 4, (u32)b);
                }
            else
                for (k = 0; k < 4; k++) {
                    float f = (float)sizes[k];
                    u32 b;
                    memcpy(&b, &f, 4);
                    st32(r + 4 * (u32)k, b);
                }
            if (o->icty == 6) {
                a[0] = cx;
                a[1] = r;
                a[2] = 0;
                a[3] = 0;
                a[4] = 0;
                a[5] = 0;
                a[6] = o->icon;
                guest_call(c, fplot, 7, a);
            } else { /* (the rectangle by value: four words, or doubles in f1-f4 as well) */
                reg_t g[6];
                g[0] = g2r(cx);
                g[5] = g2r(o->icon);
                for (k = 0; k < 4; k++) {
                    if (WSZ == 8) {
                        u64 b;
                        memcpy(&b, &sizes[k], 8);
                        g[1 + k] = (reg_t)b;
                        memcpy(&c->fpr[1 + k], &sizes[k], 8);
                    } else
                        g[1 + k] = ld32(r + 4 * (u32)k);
                }
                guest_callr(c, fdraw, 6, g);
            }
            memcpy(&c->fpr[1], keep, sizeof keep);
            {
                CGColorSpaceRef hs = CGColorSpaceCreateDeviceRGB();
                CFDataRef d = CFDataCreate(0, GPTR(buf), rb * pxh);
                CGDataProviderRef dp = CGDataProviderCreateWithCFData(d);
                im = CGImageCreate((size_t)pxw, (size_t)pxh, 8, 32, (size_t)rb, hs,
                    kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big, dp, 0, true, kCGRenderingIntentDefault);
                CGDataProviderRelease(dp);
                CFRelease(d);
                CGColorSpaceRelease(hs);
            }
            a[0] = cx;
            guest_call(c, frel, 1, a);
        }
        a[0] = cs;
        guest_call(c, fcsr, 1, a);
        guest_scratch_release(m);
    }
    *pw = w;
    *ph = h;
    return im;
}

/* ---- keys ---- */
static UniChar glyph_char(int g) { /* Menus.h's kMenu...Glyph -> the character AppKit shows and names */

    static const struct {
        u8 g;
        UniChar u;
    } t[] = {{0x02, 9}, {0x03, 0x19}, {0x04, 3}, {0x09, ' '}, {0x0a, 0x7f}, {0x0b, 13}, {0x0d, 13}, {0x17, 8},
        {0x1b, 27}, {0x1c, 0xf739}, {0x62, 0xf72c}, {0x64, 0xf702}, {0x65, 0xf703}, {0x66, 0xf729}, {0x67, 0xf746},
        {0x68, 0xf700}, {0x69, 0xf72b}, {0x6a, 0xf701}, {0x6b, 0xf72d}, {0x61, ' '}};

    unsigned i;
    if (g >= 0x6f && g <= 0x7a) return (UniChar)(0xf704 + g - 0x6f); /* F1 to F12 */
    if (g >= 0x87 && g <= 0x89) return (UniChar)(0xf710 + g - 0x87); /* F13 to F15 */
    for (i = 0; i < sizeof t / sizeof *t; i++)
        if (t[i].g == g) return t[i].u;
    return 0;
}

static CFStringRef key_of(const it_t *o, unsigned long *mm) {
    UniChar u = o->glyph ? glyph_char(o->glyph) : 0;
    if (!u) u = (UniChar)o->key;
    if (!u || (!o->glyph && u < 32 && u != 8 && u != 9 && u != 13 && u != 27 && u != 28 && u != 29 && u != 30 &&
                  u != 31 && u != 3))
        return 0;
    if (!o->glyph && u >= 28 && u <= 31) u = (UniChar)(u == 28 ? 0xf702 : u == 29 ? 0xf703 : u == 30 ? 0xf700 : 0xf701);
    if (u >= 'A' && u <= 'Z') u += 32;
    *mm = ((o->mods & 8) ? 0 : 1ul << 20) | ((o->mods & 1) ? 1ul << 17 : 0) | ((o->mods & 2) ? 1ul << 19 : 0) |
          ((o->mods & 4) ? 1ul << 18 : 0);
    return CFStringCreateWithCharacters(0, &u, 1);
}

/* ---- the native items brought up to date with the guest's: item i of the one is item i - 1 of the other ---- */
static unsigned long hash_of(const it_t *o) {
    unsigned long h = o->t ? CFHash(o->t) : 7;
    const unsigned long v[] = {o->attr & 0x7f9, o->sub, o->icon, (unsigned long)o->mark, (unsigned long)o->key,
        (unsigned long)o->mods, (unsigned long)o->glyph, (unsigned long)o->en, (unsigned long)o->style,
        (unsigned long)o->indent};
    unsigned i;
    for (i = 0; i < sizeof v / sizeof *v; i++) h = (h ^ v[i]) * 0x100000001b3ul + (h >> 29);
    return h ? h : 1;
}

/* a font menu's item: in its font, if this Mac has it by that name */
static id font_of(CFStringRef t) {
    static CFSetRef fam;
    CFMutableStringRef n;
    id r = 0;
    if (!fam) {
        CFArrayRef a = CTFontManagerCopyAvailableFontFamilyNames();
        CFMutableSetRef m = CFSetCreateMutable(0, 0, &kCFTypeSetCallBacks);
        CFIndex k;
        for (k = 0; a && k < CFArrayGetCount(a); k++) CFSetAddValue(m, CFArrayGetValueAtIndex(a, k));
        if (a) CFRelease(a);
        fam = m;
    }
    n = CFStringCreateMutableCopy(0, 0, t);
    CFStringTrimWhitespace(n);
    /* (only then: a font this Mac does not have is looked for at length) */
    if (CFSetContainsValue(fam, n)) {
        CTFontRef f = CTFontCreateWithName(n, 14, 0);
        CFCharacterSetRef cs = CTFontCopyCharacterSet(f);
        /* (a picture font's name in it says nothing) */
        if (cs && CFCharacterSetIsCharacterMember(cs, 'a') &&
            (CTFontGetSymbolicTraits(f) >> 28) != (kCTFontSymbolicClass >> 28))
            r = (id)f;
        else
            CFRelease(f);
        if (cs) CFRelease(cs);
    }
    CFRelease(n);
    return r;
}

/* Gives native menu item mi what the guest's item o has: title, key, state, icon, style, submenu. */
static void dress_item(cpu_t *c, id mi, it_t *o, rec_t *r, int i) {
    unsigned long mm = 0;
    CFStringRef ks = key_of(o, &mm), t = o->t ? o->t : CFSTR("");
    /* (a drawn submenu: the item is an ordinary one; once it is chosen, the guest draws the menu it is in, with the
       submenu: nm_service, popup) */
    ga_t sub = o->sub && o->en && drawn_sub(c, o->sub) ? 0 : o->sub;
    long state = 0;
    id mark = 0;
    if (sub != o->sub) {
        CFStringRef e = CFStringCreateWithFormat(0, 0, CFSTR("%@\u2026"), t);
        MSG(void, id)(mi, S("setTitle:"), (id)e);
        CFRelease(e);
    } else
        MSG(void, id)(mi, S("setTitle:"), (id)t);
    MSG(void, id)(mi, S("setKeyEquivalent:"), (id)(ks ? ks : CFSTR("")));
    if (ks) {
        MSG(void, unsigned long)(mi, S("setKeyEquivalentModifierMask:"), mm);
        CFRelease(ks);
    }
    MSG(void, BOOL)(mi, S("setEnabled:"), o->en);
    /* (kMenu... 0xd0: Mac Roman's en dash) */
    if (o->mark) state = o->mark == '-' || o->mark == 0x2013 || o->mark == 0xd0 ? -1 : 1;
    MSG(void, long)(mi, S("setState:"), state);
    /* another mark than a check: a diamond, a bullet */
    if (state == 1 && o->mark != 0x12 && o->mark != 0xc3 && o->mark != 0x2713) {
        const char *sym = o->mark == 0x13 || o->mark == 0xd7 ? "diamond.fill" : o->mark == 0xa5 ? "circle.fill" : 0;
        if (sym) {
            CFStringRef sn = CFStringCreateWithCString(0, sym, kCFStringEncodingUTF8);
            mark =
                MSG(id, id, id)(C("NSImage"), S("imageWithSystemSymbolName:accessibilityDescription:"), (id)sn, (id)0);
            CFRelease(sn);
        }
    }
    if (mark || MSG(long)(mi, S("tag")))
        MSG(void, id)(mi, S("setOnStateImage:"),
            mark ? mark : MSG(id, id)(C("NSImage"), S("imageNamed:"), (id)CFSTR("NSMenuOnStateTemplate")));
    MSG(void, long)(mi, S("setIndentationLevel:"), o->indent > 15 ? 15 : o->indent < 0 ? 0 : o->indent);
    MSG(void, BOOL)(mi, S("setHidden:"), (o->attr & 0x20) != 0);
    MSG(void, BOOL)(mi, S("setAlternate:"), (o->attr & 0x18) == 8 && i > 1);
    /* QuickDraw styles: bold, italic, underline */
    {
        id at = 0;
        id ff = r->fonts && o->t ? font_of(o->t) : 0;
        if (ff) {
            const void *k[1] = {CFSTR("NSFont")}, *v[1] = {ff};
            CFDictionaryRef d =
                CFDictionaryCreate(0, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            at = (id)CFAttributedStringCreate(0, t, d);
            CFRelease(d);
            CFRelease((CFTypeRef)ff);
        } else if (o->style & 7) {
            id f = MSG(id, double)(C("NSFont"), S("menuFontOfSize:"), 0.0),
               fm = MSG(id)(C("NSFontManager"), S("sharedFontManager"));
            int u = 1;
            CFNumberRef un = CFNumberCreate(0, kCFNumberIntType, &u);
            if (o->style & 1) f = MSG(id, id, unsigned long)(fm, S("convertFont:toHaveTrait:"), f, 2);
            if (o->style & 2) f = MSG(id, id, unsigned long)(fm, S("convertFont:toHaveTrait:"), f, 1);
            {
                const void *k[2] = {CFSTR("NSFont"), CFSTR("NSUnderline")}, *v[2] = {f, un};
                CFDictionaryRef d = CFDictionaryCreate(
                    0, k, v, (o->style & 4) ? 2 : 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                at = (id)CFAttributedStringCreate(0, t, d);
                CFRelease(d);
            }
            CFRelease(un);
        }
        MSG(void, id)(mi, S("setAttributedTitle:"), at);
        if (at) CFRelease((CFTypeRef)at);
    }
    {
        double w = 0, h = 0;
        CGImageRef im = item_picture(c, o, &w, &h);
        id ni = im ? MSG(id, CGImageRef, CGSize)(
                         MSG(id)(C("NSImage"), S("alloc")), S("initWithCGImage:size:"), im, CGSizeMake(w, h))
                   : 0;
        MSG(void, id)(mi, S("setImage:"), ni);
        if (o->icon) NL("item %d: icon type %d: %s %.0fx%.0f\n", i, o->icty, im ? "picture" : "none", w, h);
        /* (macOS 27 leaves pictures out by default) */
        if (ni && class_respondsToSelector(object_getClass(mi), S("setPreferredImageVisibility:")))
            MSG(void, long)(mi, S("setPreferredImageVisibility:"), 1);
        if (ni) MSG(void)(ni, S("release"));
        if (im) CGImageRelease(im);
    }
    if (r->subref[i - 1] != sub) {
        id sm = sub ? newmenu(sub, t) : 0;
        MSG(void, id)(mi, S("setSubmenu:"), sm);
        if (sm) MSG(void)(sm, S("release"));
        r->subref[i - 1] = sub;
    }
    MSG(void, id)(mi, S("setTarget:"), delegate());
    MSG(void, SEL)(mi, S("setAction:"), sub && !(o->attr & 4) ? (SEL)0 : S("nmPick:"));
    MSG(void, long)(mi, S("setTag:"), i);
    if (sub && !(o->attr & 4)) MSG(void, SEL)(mi, S("setAction:"), S("submenuAction:"));
}

static int sync_items(cpu_t *c, id nm, rec_t *r) { /* how many changed */
    int i, n = item_count(c, r->ref), ch = 0;
    r->fonts = own_def(c, r->ref);
    if (!r->n) MSG(void)(nm, S("removeAllItems")); /* (appkit.c's placeholder) */
    while (r->n > n) {
        MSG(void, long)(nm, S("removeItemAtIndex:"), (long)--r->n);
        ch++;
    }
    for (i = 1; i <= n; i++) {
        it_t o;
        unsigned long h;
        int sep, fresh = 0;
        id mi;
        read_item(c, r->ref, i, &o);
        h = hash_of(&o);
        sep = (o.attr & 0x40) != 0 || is_gap(&o);
        if (i <= r->n && r->hash[i - 1] == h) {
            if (o.t) CFRelease(o.t);
            continue;
        }
        mi = i <= r->n ? MSG(id, long)(nm, S("itemAtIndex:"), (long)i - 1) : 0;
        if (mi && MSG(BOOL)(mi, S("isSeparatorItem")) != sep) {
            MSG(void, long)(nm, S("removeItemAtIndex:"), (long)i - 1);
            mi = 0;
        }
        if (!mi) {
            mi = sep ? MSG(id)(MSG(id)(C("NSMenuItem"), S("separatorItem")), S("retain"))
                     : MSG(id, id, SEL, id)(MSG(id)(C("NSMenuItem"), S("alloc")),
                           S("initWithTitle:action:keyEquivalent:"), (id)CFSTR(""), (SEL)0, (id)CFSTR(""));
            fresh = 1;
            r->subref[i - 1] = 0;
            if (i > r->n) r->n = i;
        }
        if (sep)
            MSG(void, BOOL)(mi, S("setHidden:"), (o.attr & 0x20) != 0);
        else
            dress_item(c, mi, &o, r, i);
        /* (complete: AppKit lays it out as it comes in) */
        if (fresh) {
            MSG(void, id, long)(nm, S("insertItem:atIndex:"), mi, (long)i - 1);
            MSG(void)(mi, S("release"));
        }
        r->hash[i - 1] = h;
        ch++;
        if (o.t) CFRelease(o.t);
    }
    return ch;
}

/* guest code run for a menu must not leave another port current */
static u32 port_save(cpu_t *c) {
    u32 m = guest_scratch_mark(), p = guest_scratch(16);
    ga_t a[1] = {p};
    stp(p, 0);
    if (guest_func(fGETPORT)) guest_call(c, guest_func(fGETPORT), 1, a);
    {
        u32 v = (u32)ldp(p);
        guest_scratch_release(m);
        return v;
    }
}

static void port_back(cpu_t *c, u32 v) {
    ga_t a[1] = {v};
    if (v && guest_func(fSETPORT)) guest_call(c, guest_func(fSETPORT), 1, a);
}

/* the Help title of a Cocoa app: AppKit puts a stand-in without items in the menu bar and fills it only while the guest
   itself tracks the menus. The app's own Help menu, its main menu's last, has the items. Returns that one, else ref. */
static ga_t help_menu(cpu_t *c, ga_t ref) {
    static u32 app, get;
    ga_t m;
    if (!app) {
        app = guest_sym("AppKit", "_NSApp");
        get = guest_sym("AppKit", "__NSGetCarbonMenu");
    }
    if (!app || !get || !(m = ldp(app)) || !(m = guest_send(c, m, "mainMenu", 0)) ||
        !(m = guest_send(c, m, "itemArray", 0)) || !(m = guest_send(c, m, "lastObject", 0)) ||
        !(m = guest_send(c, m, "submenu", 0)) || !guest_send(c, m, "numberOfItems", 0))
        return ref;
    m = guest_call(c, get, 1, &m);
    return m ? m : ref;
}

/* menuNeedsUpdate: - before a menu opens, the guest's opening handlers run and its items are brought up to date. A
   menu that the guest must draw itself is opened by the guest. */
static void d_needs(id self, SEL _c, id m) {
    rec_t *r = menu_record(m);
    cpu_t *c = cpu_current();
    double t0 = now();
    int er, ch;
    u32 port;
    (void)self;
    (void)_c;
    if (!r || !c || (!g_track && !g_popup)) return; /* (asked for a key, or by a search: only what it had) */
    if (!r->ref) {
        if (r->title >= 0) appkit_nm_to_guest(r->title);
        return;
    }
    if (r->title >= 0 && !g_track_safe && !g_popup) {
        NL("title %d: the app is busy: its own menu\n", r->title);
        appkit_nm_to_guest(r->title);
        return;
    }
    {
        int was_safe = g_nm_safe;
        port = port_save(c);
        er = (int)(s32)guest_menu_call(c, fOPEN, 3, r->ref, 0, 0, 0);
        r->open = 1;
        if (r->title > 0 && r->title == g_nm_nref - 1 && !item_count(c, r->ref)) {
            ga_t h = help_menu(c, r->ref);
            if (h != r->ref) {
                guest_menu_call(c, fCLOSE, 2, r->ref, 0, 0, 0);
                r->ref = h;
                er = (int)(s32)guest_menu_call(c, fOPEN, 3, h, 0, 0, 0);
            }
        }
        if (r->title >= 0 && guest_only(c, r->ref, 0)) {
            NL("title %d: only the app can show this menu\n", r->title);
            guest_menu_call(c, fCLOSE, 2, r->ref, 0, 0, 0);
            r->open = 0;
            port_back(c, port);
            g_nm_safe = was_safe;
            appkit_nm_to_guest(r->title);
            return;
        }
        ch = sync_items(c, m, r);
        port_back(c, port);
        g_nm_safe = was_safe;
    }
    NL("menu %llx: %d items, %d new or changed, opening %d, %.1f ms\n", (u64)r->ref, r->n, ch, er, now() - t0);
}

static void d_will(id self, SEL _c, id m) {
    (void)self;
    (void)_c;
    if (menu_record(m) && g_nopen < 16) g_open[g_nopen++] = MSG(id)(m, S("retain"));
}

static void d_close(id self, SEL _c, id m) {
    rec_t *r = menu_record(m);
    cpu_t *c = cpu_current();
    int i;
    (void)self;
    (void)_c;
    for (i = 0; i < g_nopen; i++)
        if (g_open[i] == m) {
            memmove(g_open + i, g_open + i + 1, (size_t)(g_nopen - i - 1) * sizeof *g_open);
            g_nopen--;
            MSG(void)(m, S("release"));
            break;
        }
    if (r && c && r->open) {
        int was_safe = g_nm_safe;
        r->open = 0;
        guest_menu_call(c, fCLOSE, 2, r->ref, 0, 0, 0);
        g_nm_safe = was_safe;
    }
}

static void d_pick(id self, SEL _c, id it) {
    rec_t *r = menu_record(MSG(id)(it, S("menu")));
    (void)self;
    (void)_c;
    if (!r) return;
    g_pick_menu = r->ref;
    g_pick_item = (int)MSG(long)(it, S("tag"));
    for (id m = MSG(id)(it, S("menu")); r; r = menu_record(m = MSG(id)(m, S("supermenu")))) g_pick_title = r->title;
    NL("chosen: item %d of %llx\n", g_pick_item, (u64)g_pick_menu);
    {
        extern volatile int g_mainrl_pending;
        void cgs_ev_wake(void);
        g_mainrl_pending = 1;
        cgs_ev_wake();
    }
}

static id delegate(void) {
    static id d;
    if (!d) {
        Class k = objc_allocateClassPair((Class)C("NSObject"), "PPCXMenuItems", 0);
        class_addMethod(k, S("menuNeedsUpdate:"), (IMP)d_needs, "v@:@");
        class_addMethod(k, S("menuWillOpen:"), (IMP)d_will, "v@:@");
        class_addMethod(k, S("menuDidClose:"), (IMP)d_close, "v@:@");
        class_addMethod(k, S("nmPick:"), (IMP)d_pick, "v@:@");
        objc_registerClassPair(k);
        d = MSG(id)(MSG(id)((id)k, S("alloc")), S("init"));
    }
    return d;
}

/* ---- while a menu is open: the guest's run loop in the tracking mode, and the open menus kept up to date ---- */
static void tracking_tick(CFRunLoopTimerRef t, void *i) {
    static u32 frun;
    static ga_t mode;
    static int busy;
    static double next;
    cpu_t *c = cpu_current();
    double keep, t0;
    int k;
    (void)t;
    (void)i;
    if (!c || busy) return;
    if (!frun) {
        u32 fs = guest_sym("CoreFoundation", "_CFStringCreateWithCString"), m = guest_scratch_mark();
        ga_t a[3] = {0, guest_strdup("NSEventTrackingRunLoopMode"), 0x600};
        frun = guest_sym("CoreFoundation", "_CFRunLoopRunInMode");
        mode = guest_call(c, fs, 3, a);
        guest_scratch_release(m);
    }
    busy = 1;
    {
        int was_safe = g_nm_safe;
        memcpy(&keep, &c->fpr[1], 8);
        memset(&c->fpr[1], 0, 8);
        /* (the double's words; 64-bit: the double has one, then the flag) */
        {
            ga_t a[4] = {mode, 0, 0, 1};
            if (WSZ == 8) a[2] = 1;
            guest_call(c, frun, WSZ == 8 ? 3 : 4, a);
        }
        memcpy(&c->fpr[1], &keep, 8);
        if ((t0 = now()) > next) {
            for (k = 0; k < g_nopen; k++) {
                rec_t *r = menu_record(g_open[k]);
                int ch = r && r->open ? sync_items(c, g_open[k], r) : 0;
                if (ch) {
                    NL("open menu %llx: %d changed\n", (u64)r->ref, ch);
                    MSG(void)(g_open[k], S("update"));
                }
            }
            next = now() + (now() - t0) * 10 + 200; /* (a long menu: less often) */
        }
        g_nm_safe = was_safe;
    }
    busy = 0;
}

void nm_tracking(int on) {
    static CFRunLoopTimerRef b;
    if (on) g_track_safe = g_nm_safe;
    if (g_nm_safe || !on) g_safe_t = now();
    g_track = on;
    if (on && !b) {
        b = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 0.03, 0.03, 0, 0, tracking_tick, 0);
        CFRunLoopAddTimer(CFRunLoopGetMain(), b, CFSTR("NSEventTrackingRunLoopMode"));
    } else if (!on && b) {
        CFRunLoopTimerInvalidate(b);
        CFRelease(b);
        b = 0;
    }
    NL("tracking %d\n", on);
}

u32 guest_image_text(const char *);
/* ---- an app that calls MenuSelect itself: its menus follow a click without a menu ---- */
static int g_calls_menuselect; /* 0: not known, 1: calls MenuSelect, -1: does not */
static double g_prime, g_primed; /* when the click was given; when it was last taken */

static int prime_taken(void) {
    int r = g_prime && now() - g_prime < 1500;
    g_prime = 0;
    if (r) g_primed = now();
    return r;
}

/* (HIToolbox's own handlers call it too: such an app needs no click) */
void nm_fix_menuselect(cpu_t *c) {
    if (!g_calls_menuselect) {
        g_calls_menuselect = (u32)ga_of(c->lr) - guest_image_text("HIToolbox") < 0x330000 ? -1 : 1;
        NL("MenuSelect is called by %s\n", g_calls_menuselect > 0 ? "the app" : "HIToolbox");
    }
    if (prime_taken()) {
        NL("its menus are up to date\n");
        hook_skip(0);
    }
    (void)c;
}

/* _HandleMenuSelection2(root, bar?, event, options, outMenu, outItem) */
void nm_fix_handlesel(cpu_t *c) {
    if (!g_calls_menuselect) g_calls_menuselect = -1;
    if (prime_taken()) {
        if (c->gpr[7]) stp(ga_of(c->gpr[7]), 0);
        if (c->gpr[8]) st16(ga_of(c->gpr[8]), 0);
        hook_skip(gint(-128));
    }
}

static int modal(cpu_t *c) {
    u32 m = guest_scratch_mark(), p = guest_scratch(16);
    ga_t w = guest_menu_call(c, fFRONT, 0, 0, 0, 0, 0);
    int cl = 0;
    if (w && !(s32)guest_menu_call(c, fWCLASS, 2, w, p, 0, 0)) cl = (int)ld32(p);
    /* alert, movable alert, modal, movable modal */
    guest_scratch_release(m);
    return cl >= 1 && cl <= 4;
}

void nm_pointer(cpu_t *c, int in_bar, int down) { /* at each event the guest takes, and while it waits */
    static int was;
    static u32 cocoa;
    int e = in_bar && !was;
    was = g_bar = in_bar;
    if (!e || down || g_calls_menuselect < 0 || g_track || g_popup || g_prime || g_pick_menu ||
        getenv("PPCX_NMENU_NOPRIME"))
        return;
    if (!cocoa) cocoa = guest_sym("AppKit", "_NSApp");
    if (cocoa && ldp(cocoa)) {
        g_calls_menuselect = -1;
        return;
    }
    if (now() - g_primed < 300 || modal(c)) return;
    g_prime = now();
    NL("pointer in the menu bar: a click for the app's menus\n");
    cgs_nm_click();
}

/* ---- the main thread, at the guest's event pull ---- */
static void dump(cpu_t *c);

/* the choice is an item with a drawn submenu (dress_item): not a choice yet */
static int drawn_picked(cpu_t *c, ga_t menu, int item) {
    it_t o;
    read_item(c, menu, item, &o);
    if (o.t) CFRelease(o.t);
    return o.sub && !(o.attr & 4);
}

void nm_service(cpu_t *c) {
    static int dumped;
    static double t;
    if (!nm_on() || g_popup) return;
    if (!dumped && getenv("PPCX_NMENU_DUMP") && g_nm_nref > 1) {
        if (!t)
            t = now();
        else if (now() - t > 5000) {
            dumped = 1;
            dump(c);
        }
    }
    if (g_track || !g_pick_menu) return;
    {
        ga_t m = g_pick_menu;
        int r;
        g_prime = 0;
        g_pick_menu = 0;
        if (drawn_picked(c, m, g_pick_item)) {
            NL("a drawn submenu: title %d to the guest\n", g_pick_title);
            if (g_pick_title >= 0) appkit_nm_to_guest(g_pick_title);
            return;
        }
        r = (int)(s32)guest_menu_call(c, fSELECT, 4, 0, m, (ga_t)g_pick_item, 0);
        NL("choice to the guest: %d\n", r);
    }
}

/* ---- pop-up and contextual menus ---- */
/* 1: nothing chosen; 0: the original goes on (with the choice, or as before) */
static int popup(cpu_t *c, ga_t menu, u32 at, int itemno, int width) {
    CGEventRef e = CGEventCreate(0);
    CGPoint p = e ? CGEventGetLocation(e) : CGPointZero;
    id m, pos = 0;
    rec_t *r;
    int k;
    if (e) CFRelease(e);
    if (!pthread_main_np() || g_popup || g_track || !menu) return 0;
    guest_menu_call(c, fOPEN, 3, menu, 0, 0, 0);
    k = guest_only(c, menu, 0);
    guest_menu_call(c, fCLOSE, 2, menu, 0, 0, 0);
    if (k) {
        NL("pop-up %llx: only the app can show it\n", (u64)menu);
        return 0;
    }
    m = newmenu(menu, 0);
    r = menu_record(m);
    g_popup = 1;
    g_pick_menu = 0;
    if (!cgs_nm_popup_origin(&p) && at) {
        CGPoint q = CGPointMake((short)(at & 0xffff), (short)(at >> 16));
        p = q;
    }
    /* (a Cocoa pop-up button gives its width this way) */
    if (guest_func(fMINW)) {
        u32 mk = guest_scratch_mark(), q = guest_scratch(8);
        st32(q, 0);
        if (!guest_menu_call(c, fMINW, 2, menu, q, 0, 0) && (int)ld32(q) > width && ld32(q) < 4096)
            width = (int)ld32(q);
        guest_scratch_release(mk);
    }
    if (width > 0) MSG(void, double)(m, S("setMinimumWidth:"), (double)width);
    if (itemno > 0) {
        sync_items(c, m, r);
        if (itemno <= r->n) pos = MSG(id, long)(m, S("itemAtIndex:"), (long)itemno - 1);
    }
    NL("pop-up %llx at %.0f,%.0f item %d width %d\n", (u64)menu, p.x, p.y, itemno, width);
    MSG(BOOL, id, CGPoint, id)(m, S("popUpMenuPositioningItem:atLocation:inView:"), pos,
        CGPointMake(p.x, CGDisplayBounds(CGMainDisplayID()).size.height - p.y), (id)0);
    g_popup = 0;
    if (g_track) nm_tracking(0);
    MSG(void)(m, S("release"));
    if (guest_menu_call(c, fBUTTON, 0, 0, 0, 0, 0) & 1) cgs_nm_mouseup(); /* (the release went to AppKit) */
    if (!g_pick_menu) return 1;
    {
        ga_t gm = g_pick_menu;
        g_pick_menu = 0;
        if (drawn_picked(c, gm, g_pick_item)) return 0; /* (the original goes on: the guest draws the menu) */
        k = (int)(s32)guest_menu_call(c, fSELECT, 4, menu, gm, (ga_t)g_pick_item, 0);
        NL("pop-up choice to the guest: %d\n", k);
    }
    return 0;
}

static void copy_args(cpu_t *c, reg_t *r, int put) {
    int i;
    for (i = 0; i < 8; i++)
        if (put)
            c->gpr[3 + i] = r[i];
        else
            r[i] = c->gpr[3 + i];
}

/* (menu, event, options, Point, type, units, bounds, item, ... , outMenu, outItem) */
void nm_fix_popup7(cpu_t *c) {
    reg_t r[8];
    int k, w = 0;
    ga_t b;
    copy_args(c, r, 0);
    b = ga_of(r[6]);
    if (b) w = (short)ld16(b + 6) - (short)ld16(b + 2);
    NL("_HandlePopUpMenuSelection: options %x point %x type %d units %x bounds %d item %d\n", (u32)r[2], (u32)r[3],
        (int)r[4], (u32)r[5], w, (int)(r[7] & 0xffff));
    k = popup(c, ga_of(r[0]), (u32)r[3], (int)(r[7] & 0xffff), w);
    copy_args(c, r, 1);
    if (k) {
        ga_t sp = ga_of(c->gpr[1]) + 6 * WSZ;
        if (ldp(sp + 11 * WSZ)) stp(ldp(sp + 11 * WSZ), 0);
        if (ldp(sp + 12 * WSZ)) st16(ldp(sp + 12 * WSZ), 0);
        hook_skip(gint(-128));
    }
}

void nm_fix_popupsel(cpu_t *c) { /* PopUpMenuSelect(menu, top, left, item) */
    reg_t r[8];
    int k;
    copy_args(c, r, 0);
    k = popup(c, ga_of(r[0]), (u32)(r[1] & 0xffff) << 16 | (u32)(r[2] & 0xffff), (int)(r[3] & 0xffff), 0);
    copy_args(c, r, 1);
    if (k) hook_skip(0);
}

/* ---- PPCX_NMENU_DUMP: every menu read once ---- */
static struct {
    int items, sep, sub, custdraw, nowords, view, mdef, hidden, alt, glyph, styled, menus, icty[16];
} st;

/* Reads a menu and its submenus and counts what they use; verbose: lists each item. */
static void count_menu(cpu_t *c, ga_t menu, int depth, int verbose) {
    int i, n, er, own;
    if (!menu || depth > 6) return;
    er = (int)(s32)guest_menu_call(c, fOPEN, 3, menu, 0, 0, 0);
    n = item_count(c, menu);
    own = own_def(c, menu);
    st.menus++;
    st.mdef += own;
    if (verbose) {
        u32 mk = guest_scratch_mark(), p = guest_scratch(32);
        int e = (int)(s32)guest_menu_call(c, fMDEF, 2, menu, p, 0, 0);
        NL("definition %d: %x %x\n", e, ld32(p), ld32(p + 4));
        guest_scratch_release(mk);
    }
    if (verbose)
        NL("%*smenu %llx: %d items, opening %d%s\n", depth * 2, "", (u64)menu, n, er, own ? ", OWN DEFINITION" : "");
    for (i = 1; i <= n; i++) {
        it_t o;
        char b[120] = "";
        read_item(c, menu, i, &o);
        if (o.t) {
            CFStringGetCString(o.t, b, sizeof b, kCFStringEncodingUTF8);
            CFRelease(o.t);
        }
        st.items++;
        st.sep += (o.attr >> 6) & 1;
        st.sub += o.sub != 0;
        st.custdraw += (o.attr >> 11) & 1;
        st.nowords += ((o.attr >> 11) & 1) && !b[0];
        st.view += o.view != 0;
        st.icty[o.icty & 15]++;
        st.hidden += (o.attr >> 5) & 1;
        st.alt += (o.attr & 0x18) == 8;
        st.glyph += o.glyph != 0;
        st.styled += o.style != 0;
        if (verbose)
            NL("%*s%d '%s' attr %x%s mark %x key %x mods %x glyph %x icon %d:%llx%s%s\n", depth * 2 + 2, "", i, b,
                o.attr, o.en ? "" : " off", o.mark, o.key, o.mods, o.glyph, o.icty, (u64)o.icon, o.view ? " VIEW" : "",
                o.sub ? " >" : "");
        if (verbose && o.icty == 11) {
            ga_t a[1] = {o.icon};
            u32 f = guest_sym("libobjc.A.dylib", "_object_getClassName"),
                f2 = guest_sym("libobjc", "_object_getClassName");
            ga_t nm = (f || f2) ? guest_call(c, f ? f : f2, 1, a) : 0;
            NL("icon: %x %x class %s\n", f, f2, nm ? (char *)GPTR(nm) : "?");
        }
        if (o.sub) count_menu(c, o.sub, depth + 1, verbose);
    }
    guest_menu_call(c, fCLOSE, 2, menu, 0, 0, 0);
}

static void dump(cpu_t *c) {
    int i;
    double t0 = now();
    memset(&st, 0, sizeof st);
    for (i = 0; i < g_nm_nref; i++) {
        double t1 = now();
        int k = st.items;
        count_menu(c, i && i == g_nm_nref - 1 ? help_menu(c, g_nm_ref[i]) : g_nm_ref[i], 0, atoi(getenv("PPCX_NMENU_DUMP")) > 1);
        NL("title %d: menu %llx, %d items in %.1f ms, %s\n", i, (u64)g_nm_ref[i], st.items - k, now() - t1,
            g_nm_ref[i] && guest_only(c, g_nm_ref[i], 0) ? "GUEST ONLY" : "native");
    }
    NL("TOTAL %d titles, %d menus, %d items: %d separators, %d submenus, %d hidden, %d alternates, %d glyph keys, %d styled | drawn by the app %d (%d without words), views %d, own definitions %d | %.0f ms\n",
        g_nm_nref, st.menus, st.items, st.sep, st.sub, st.hidden, st.alt, st.glyph, st.styled, st.custdraw, st.nowords,
        st.view, st.mdef, now() - t0);
    for (i = 1; i < 16; i++)
        if (st.icty[i]) NL("icon type %d: %d\n", i, st.icty[i]);
}
