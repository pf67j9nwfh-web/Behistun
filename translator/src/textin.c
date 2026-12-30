/* textin.c - this Mac's input methods and Character Viewer for the PowerPC app.

   The guest's windows are window-server windows of their own, not NSWindows: there is no text view of this Mac's
   in the process, so the Character Viewer (Edit > Emoji & Symbols, Special Characters) inserted nothing and an
   input method (Japanese, Chinese, Korean) never saw the keys - the app got the raw keys of the layout under it.
   Here an NSTextInputContext with a client of ours stands for the app's text:
     - it is made current while the app is active, so the Character Viewer's characters arrive at its insertText:;
     - while an input method (not a plain keyboard layout) is selected, key-down events go to it first
       (handleEvent:); the keys it takes are not passed on as keys.
   What arrives - committed text (insertText:) and the composition in progress (setMarkedText:) - goes to the guest
   on its main thread at its event pull as a Text Services Manager event, as a 10.6 input method sent it:
   kEventTextInputUpdateActiveInputArea with the text (fixed length: all of it when committed, 0 for the
   composition), through TSM's SendTextInputEvent, which hands it to the focused document (Cocoa's text views,
   MLTE, HIView text). An app with no TSM document (AppleWorks 6: eventParameterNotFoundErr, the text was lost) gets
   committed text character by character as 10.6's TSM gave it to such an app: a kEventTextInputUnicodeForKeyEvent
   carrying a raw key event with the character's Mac Roman code (? outside Mac Roman), posted to its event queue -
   the standard handler makes WaitNextEvent's keyDown from that code. (Sent with SendTextInputEvent it was refused
   the same way; a raw key event posted alone went through TSM again and came out as its key code's "a".)
   PPCX_NO_TEXTIN=1 turns it off; PPCX_TEXTINLOG=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <Carbon/Carbon.h>

#define MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define C(n) ((id)objc_getClass(n))
#define S(n) sel_registerName(n)

/* (NSRange) */
typedef struct {
    unsigned long location, length;
} rng_t;

#define TEXTIN_MARK 0x7458544eLL /* ('tXTN', the event's user data) */

static int tinlog(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_TEXTINLOG") != 0;
    return v;
}

int textin_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("PPCX_NO_TEXTIN");
    return v;
}

/* ---- the queue: host main thread -> guest event pull ---- */
typedef struct tin {
    struct tin *next;
    int fixed;
    int n;
    UniChar u[1];
} tin_t;

static tin_t *g_head, **g_tail = &g_head;
static pthread_mutex_t g_textin_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_marked_len; /* (host side: the composition's length now) */

static void enqueue(CFStringRef s, int fixed) {
    CFIndex n = s ? CFStringGetLength(s) : 0;
    tin_t *t = calloc(1, sizeof *t + (size_t)(n ? n : 1) * sizeof(UniChar));
    void cgs_ev_wake(void);
    if (!t) return;
    t->n = (int)n;
    t->fixed = fixed;
    if (n) CFStringGetCharacters(s, CFRangeMake(0, n), t->u);
    pthread_mutex_lock(&g_textin_lock);
    *g_tail = t;
    g_tail = &t->next;
    pthread_mutex_unlock(&g_textin_lock);
    if (tinlog()) {
        char b[256] = "";
        if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        fprintf(stderr, "[textin] %s \"%s\" (%ld)\n", fixed ? "commit" : "composing", b, (long)n);
    }
    cgs_ev_wake();
}

static CFStringRef str_of(id x) { /* NSString or NSAttributedString -> a retained CFString */
    if (!x) return NULL;
    if (MSG(BOOL, Class)(x, S("isKindOfClass:"), (Class)C("NSAttributedString"))) x = MSG(id)(x, S("string"));
    return x ? CFStringCreateCopy(NULL, (CFStringRef)x) : NULL;
}

/* ---- the client (NSTextInputClient) ---- */
static void c_insertText(id self, SEL _cmd, id text, rng_t r) {
    CFStringRef s = str_of(text);
    (void)self;
    (void)_cmd;
    (void)r;
    enqueue(s, 1);
    g_marked_len = 0;
    if (s) CFRelease(s);
}

static void c_insertText1(id self, SEL _cmd, id text) {
    c_insertText(self, _cmd, text, (rng_t){0x7fffffffffffffffUL, 0});
}

static void c_setMarked(id self, SEL _cmd, id text, rng_t sel, rng_t rep) {
    CFStringRef s = str_of(text);
    (void)self;
    (void)_cmd;
    (void)sel;
    (void)rep;
    g_marked_len = s ? (int)CFStringGetLength(s) : 0;
    enqueue(s, 0);
    if (s) CFRelease(s);
}

static void c_unmark(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    if (g_marked_len) {
        g_marked_len = 0;
        enqueue(NULL, 0);
    }
}

static rng_t c_selRange(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return (rng_t){0, 0};
}

static rng_t c_markedRange(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return g_marked_len ? (rng_t){0, (unsigned long)g_marked_len} : (rng_t){0x7fffffffffffffffUL, 0};
}

static BOOL c_hasMarked(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return g_marked_len > 0;
}

static id c_attrSub(id self, SEL _cmd, rng_t r, rng_t *actual) {
    (void)self;
    (void)_cmd;
    (void)r;
    if (actual) *actual = (rng_t){0x7fffffffffffffffUL, 0};
    return nil;
}

static id c_validAttrs(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return MSG(id)(C("NSArray"), S("array"));
}

static CGRect c_firstRect(id self, SEL _cmd, rng_t r, rng_t *actual) { /* (the candidate window: below the pointer) */
    CGEventRef e = CGEventCreate(NULL);
    CGPoint p = e ? CGEventGetLocation(e) : CGPointZero;
    CGRect rc;
    double h = 0;
    id scr = MSG(id)(C("NSScreen"), S("mainScreen"));
    (void)self;
    (void)_cmd;
    (void)r;
    if (e) CFRelease(e);
    if (actual) *actual = r;
    if (scr) {
        CGRect f = MSG(CGRect)(scr, S("frame"));
        h = f.size.height;
    }
    rc = CGRectMake(p.x, h - p.y - 20, 1, 18); /* (screen coordinates from the bottom) */
    return rc;
}

static unsigned long c_charIndex(id self, SEL _cmd, CGPoint p) {
    (void)self;
    (void)_cmd;
    (void)p;
    return 0x7fffffffffffffffUL;
}

static void c_doCommand(id self, SEL _cmd, SEL cmd) {
    (void)self;
    (void)_cmd;
    if (tinlog()) fprintf(stderr, "[textin] command %s (not passed on)\n", sel_getName(cmd));
}

static id g_ctx, g_client;
static int g_active;

/* The NSTextInputContext that this Mac's input methods talk to, made at the first call; its client is an object of
   ours. 0: none. */
static id input_context(void) {
    if (!g_ctx && textin_on() && C("NSTextInputContext")) {
        Class k = objc_allocateClassPair((Class)C("NSObject"), "PPCXTextInputClient", 0);
        Protocol *pr = objc_getProtocol("NSTextInputClient");
        if (k) {
            class_addMethod(k, S("insertText:replacementRange:"), (IMP)c_insertText, "v@:@{_NSRange=QQ}");
            class_addMethod(k, S("insertText:"), (IMP)c_insertText1, "v@:@");
            class_addMethod(k, S("setMarkedText:selectedRange:replacementRange:"), (IMP)c_setMarked,
                "v@:@{_NSRange=QQ}{_NSRange=QQ}");
            class_addMethod(k, S("unmarkText"), (IMP)c_unmark, "v@:");
            class_addMethod(k, S("selectedRange"), (IMP)c_selRange, "{_NSRange=QQ}@:");
            class_addMethod(k, S("markedRange"), (IMP)c_markedRange, "{_NSRange=QQ}@:");
            class_addMethod(k, S("hasMarkedText"), (IMP)c_hasMarked, "c@:");
            class_addMethod(k, S("attributedSubstringForProposedRange:actualRange:"), (IMP)c_attrSub,
                "@@:{_NSRange=QQ}^{_NSRange=QQ}");
            class_addMethod(k, S("validAttributesForMarkedText"), (IMP)c_validAttrs, "@@:");
            class_addMethod(k, S("firstRectForCharacterRange:actualRange:"), (IMP)c_firstRect,
                "{CGRect={CGPoint=dd}{CGSize=dd}}@:{_NSRange=QQ}^{_NSRange=QQ}");
            class_addMethod(k, S("characterIndexForPoint:"), (IMP)c_charIndex, "Q@:{CGPoint=dd}");
            class_addMethod(k, S("doCommandBySelector:"), (IMP)c_doCommand, "v@::");
            if (pr) class_addProtocol(k, pr);
            objc_registerClassPair(k);
        } else
            k = objc_getClass("PPCXTextInputClient");
        g_client = MSG(id)(MSG(id)((id)k, S("alloc")), S("init"));
        g_ctx = MSG(id, id)(MSG(id)(C("NSTextInputContext"), S("alloc")), S("initWithClient:"), g_client);
        if (tinlog()) fprintf(stderr, "[textin] input context %p\n", (void *)g_ctx);
    }
    return g_ctx;
}

/* PPCX_TEXTIN_TEST="~にほ|~日本|=日本|..." (a test without an input method): 5 s after the first activation, one
   step a second through the client's own methods - "~text" a composition (setMarkedText:), "=text" committed
   (insertText:), "-" the composition dropped (unmarkText) */
static void *tin_test(void *arg) {
    char *spec = arg, *save = 0, *step;
    sleep(5);
    for (step = strtok_r(spec, "|", &save); step; step = strtok_r(0, "|", &save)) {
        CFStringRef str = CFStringCreateWithCString(0, step + (*step ? 1 : 0), kCFStringEncodingUTF8);
        if (*step == '~' && str)
            c_setMarked(
                0, 0, (id)str, (rng_t){(unsigned long)CFStringGetLength(str), 0}, (rng_t){0x7fffffffffffffffUL, 0});
        else if (*step == '=' && str)
            c_insertText((id)0, 0, (id)str, (rng_t){0x7fffffffffffffffUL, 0});
        else if (*step == '-')
            c_unmark(0, 0);
        if (str) CFRelease(str);
        sleep(1);
    }
    free(spec);
    return 0;
}

/* the app became active / inactive (appkit.c, main thread) */
void textin_activate(int on) {
    id x = input_context();
    static int tested;
    if (!x || on == g_active) return;
    g_active = on;
    MSG(void)(x, S(on ? "activate" : "deactivate"));
    if (tinlog()) fprintf(stderr, "[textin] %s\n", on ? "activated" : "deactivated");
    if (on && !tested && getenv("PPCX_TEXTIN_TEST")) {
        pthread_t t;
        tested = 1;
        if (!pthread_create(&t, 0, tin_test, strdup(getenv("PPCX_TEXTIN_TEST")))) pthread_detach(t);
    }
}

/* an input method (not a keyboard layout) selected now */
static int ime_selected(void) {
    if (pthread_main_np()) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
    TISInputSourceRef s = TISCopyCurrentKeyboardInputSource();
    int r = 0;
    if (s) {
        CFStringRef t = TISGetInputSourceProperty(s, kTISPropertyInputSourceType);
        r = t && (CFEqual(t, kTISTypeKeyboardInputMode) || CFEqual(t, kTISTypeKeyboardInputMethodWithoutModes) ||
                     CFEqual(t, kTISTypeKeyboardInputMethodModeEnabled));
        CFRelease(s);
    }
    return r;
}

static volatile int g_layout_synced;
int g_in_layout_sync;
static volatile UniChar g_kc0_ch = 'a'; /* unmodified UniChar for keyCode 0 on the host's current layout */
/* a key event from AppKit's queue (appkit.c, main thread): 1 when the input method took it, 2 when it goes on
   to the guest's queue as text (textin_cgkey) */
static unsigned char g_taken[128];

/* See g_taken above. type: 10 key down, 11 key up. */
int textin_key(id ev, long type) {
    id x;
    unsigned short kc;
    if (!textin_on() || (type != 10 && type != 11)) return 0;
    kc = MSG(unsigned short)(ev, S("keyCode"));
    if (type == 11) {
        if (kc < 128 && g_taken[kc]) {
            g_taken[kc] = 0;
            return 1;
        }
        return 0;
    }
    if (MSG(unsigned long)(ev, S("modifierFlags")) & (1UL << 20)) return 0; /* (Command: a shortcut, the app's) */
    if (!(MSG(unsigned long)(ev, S("modifierFlags")) & (1UL << 18)) && !getenv("PPCX_NO_UNIKEY")) {
        /* Text sent as Unicode on key code 0 (typing tools, Keyboard Viewer clicks of keys with no code):
           compare against the host layout's real keyCode 0 character (e.g. "a" on US, "ש" on Hebrew) so
           the real physical A key passes through to 10.6's synced keyboard layout. If 10.6 does not have
           the host's layout (g_layout_synced == 0), also pass non-ASCII layout keys as text. */
        id u = MSG(id)(ev, S("charactersIgnoringModifiers")), c = MSG(id)(ev, S("characters"));
        CFStringRef us = (CFStringRef)u, cs = (CFStringRef)c;
        if (us && cs && CFStringGetLength(cs) > 0) {
            UniChar u0 = CFStringGetLength(us) > 0 ? CFStringGetCharacterAtIndex(us, 0) : 0;
            UniChar c0 = CFStringGetCharacterAtIndex(cs, 0);
            if (kc == 0 && pthread_main_np()) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
                TISInputSourceRef ts = TISCopyCurrentKeyboardLayoutInputSource();
                if (ts) {
                    CFDataRef uc = (CFDataRef)TISGetInputSourceProperty(ts, kTISPropertyUnicodeKeyLayoutData);
                    if (uc && CFDataGetLength(uc) > 0) {
                        UInt32 dead = 0;
                        UniChar uu[4] = {0};
                        UniCharCount nn = 0;
                        if (!UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(uc), 0, kUCKeyActionDown, 0,
                                LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &nn, uu) &&
                            nn > 0)
                            g_kc0_ch = uu[0];
                    }
                    CFRelease(ts);
                }
            }
            UniChar k0 = g_kc0_ch;
            int is_real_kc0 = (u0 == k0) || (k0 >= 'a' && k0 <= 'z' && (u0 == k0 || u0 == (UniChar)(k0 - 32))) ||
                              (k0 >= 'A' && k0 <= 'Z' && (u0 == k0 || u0 == (UniChar)(k0 + 32)));
            int kc0_uni = kc == 0 && !is_real_kc0;
            int non_ascii_fallback = !g_layout_synced && u0 >= 0x80 && u0 < 0xf700 && c0 < 0xf700;
            if (kc0_uni || non_ascii_fallback) {
                /* (marked here, sent as text where the guest takes it from its event queue - in order with the keys
                   around it: sent at once, ahead of keys still queued, Pages got "Üïöé€日本ncd  abc") */
                if (tinlog()) fprintf(stderr, "[textin] key %u (U+%04X): passed as text\n", kc, c0);
                if (kc < 128) g_taken[kc] = 1;
                return 2;
            }
        }
    }
    if (!ime_selected() || !(x = input_context())) return 0;
    textin_activate(1);
    if (MSG(BOOL, id)(x, S("handleEvent:"), ev)) {
        if (kc < 128) g_taken[kc] = 1;
        if (tinlog()) fprintf(stderr, "[textin] key %u taken by the input method\n", kc);
        return 1;
    }
    return 0;
}

/* ---- guest side: at the event pull ---- */
static u32 hitoolbox_symbol(const char *n) {
    u32 a = guest_sym("HIToolbox", n);
    return a;
}

/* CreateEvent(allocator, class, kind, EventTime (0.0 in f1, shadowed in r6-r7; 64-bit: r6), attributes, EventRef *) */
static u32 create_event(cpu_t *c, u32 fn, u32 class, u32 kind, u32 evp) {
    ga_t b[7] = {0, class, kind, 0, 0, kEventAttributeUserEvent, evp};
    u32 err;
    u64 f1 = c->fpr[1];
    if (WSZ == 8) {
        b[4] = kEventAttributeUserEvent;
        b[5] = evp;
    }
    c->fpr[1] = 0;
    err = guest_call(c, fn, O64(7, 6), b);
    c->fpr[1] = f1;
    return err;
}

/* one character for an app without a TSM document (above) */
static ga_t raw_key(cpu_t *c, u32 kind, UniChar u, unsigned char mac) {
    static u32 f_create, f_setp;
    ga_t b[7];
    u32 evp = guest_scratch(WSZ), pc = guest_scratch(4), pk = guest_scratch(4), pm = guest_scratch(4),
        pt = guest_scratch(4), pu = guest_scratch(4), err;
    if (!f_create) {
        f_create = hitoolbox_symbol("_CreateEvent");
        f_setp = hitoolbox_symbol("_SetEventParameter");
    }
    if (!f_create || !f_setp) return 0;
    err = create_event(c, f_create, kEventClassKeyboard, kind, evp);
    if (err || !ldp(evp)) {
        if (tinlog()) fprintf(stderr, "[textin] key event: CreateEvent -> %d\n", (int)err);
        return 0;
    }
    st32(pc, 0);
    st8(pc, mac);
    st32(pk, 0);
    st32(pm, 0);
    st32(pt, 40); /* (ANSI) */
    st16(pu, u);
    b[0] = ldp(evp);
    b[1] = kEventParamKeyMacCharCodes;
    b[2] = typeChar;
    b[3] = 1;
    b[4] = pc;
    guest_call(c, f_setp, 5, b);
    b[0] = ldp(evp);
    b[1] = kEventParamKeyCode;
    b[2] = typeUInt32;
    b[3] = 4;
    b[4] = pk;
    guest_call(c, f_setp, 5, b);
    b[0] = ldp(evp);
    b[1] = kEventParamKeyModifiers;
    b[2] = typeUInt32;
    b[3] = 4;
    b[4] = pm;
    guest_call(c, f_setp, 5, b);
    b[0] = ldp(evp);
    b[1] = kEventParamKeyboardType;
    b[2] = typeUInt32;
    b[3] = 4;
    b[4] = pt;
    guest_call(c, f_setp, 5, b);
    b[0] = ldp(evp);
    b[1] = kEventParamKeyUnicodes;
    b[2] = typeUnicodeText;
    b[3] = 2;
    b[4] = pu;
    guest_call(c, f_setp, 5, b);
    return ldp(evp);
}

/* Sends character u to the guest as a key press, for programs that don't take text events. */
static void send_as_key(cpu_t *c, UniChar u) {
    static u32 f_create, f_setp, f_send, f_rel, f_post, f_q;
    u32 m;
    ga_t a[6], ev, kd;
    u32 evp, err, ke;
    unsigned char mac = 0;
    CFIndex used = 0;
    CFStringRef s = CFStringCreateWithCharacters(0, &u, 1);
    if (s) {
        static const CFStringEncoding encs[] = {
            kCFStringEncodingMacRoman,
            kCFStringEncodingMacHebrew,
            kCFStringEncodingMacArabic,
            kCFStringEncodingMacFarsi,
            kCFStringEncodingMacCyrillic,
            kCFStringEncodingMacGreek,
            kCFStringEncodingMacCentralEurRoman,
            kCFStringEncodingMacTurkish,
            kCFStringEncodingMacThai,
            kCFStringEncodingMacDevanagari,
            kCFStringEncodingMacArmenian,
            kCFStringEncodingMacGeorgian,
            kCFStringEncodingMacTibetan,
            kCFStringEncodingMacVietnamese,
        };
        size_t i;
        for (i = 0; i < sizeof encs / sizeof encs[0]; i++)
            if (CFStringGetBytes(s, CFRangeMake(0, 1), encs[i], 0, false, &mac, 1, &used) == 1 && used == 1) break;
        CFRelease(s);
    }
    if (!f_create) {
        f_create = hitoolbox_symbol("_CreateEvent");
        f_setp = hitoolbox_symbol("_SetEventParameter");
        f_send = hitoolbox_symbol("_SendTextInputEvent");
        f_rel = hitoolbox_symbol("_ReleaseEvent");
        f_post = hitoolbox_symbol("_PostEventToQueue");
        f_q = hitoolbox_symbol("_GetMainEventQueue");
    }
    if (!f_create || !f_setp || !f_send || !f_rel || !f_post || !f_q) {
        if (tinlog()) fprintf(stderr, "[textin] key event: no HIToolbox\n");
        return;
    }
    m = guest_scratch_mark();
    if (!(kd = raw_key(c, kEventRawKeyDown, u, used == 1 ? mac : '?'))) {
        guest_scratch_release(m);
        return;
    }
    /* kEventTextInputUnicodeForKeyEvent (the text, and the key event it stands for) */
    evp = guest_scratch(WSZ);
    ke = guest_scratch(WSZ);
    err = eventNotHandledErr;
    ev = create_event(c, f_create, kEventClassTextInput, kEventTextInputUnicodeForKeyEvent, evp) ? 0 : ldp(evp);
    if (ev) {
        u32 pu = guest_scratch(4), z = guest_scratch(WSZ), e1;
        st16(pu, u);
        stp(ke, kd);
        stp(z, 0);
        a[0] = ev;
        a[1] = kEventParamTextInputSendText;
        a[2] = typeUnicodeText;
        a[3] = 2;
        a[4] = pu;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        a[1] = kEventParamTextInputSendKeyboardEvent;
        a[2] = typeEventRef;
        a[3] = WSZ;
        a[4] = ke;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        a[1] = kEventParamTextInputSendComponentInstance;
        a[2] = typeComponentInstance;
        a[3] = WSZ;
        a[4] = z;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        a[1] = kEventParamTextInputSendRefCon;
        a[2] = typeSInt32;
        a[3] = 4;
        a[4] = z;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        e1 = err = guest_call(c, f_send, 1, a);
        if ((int)err != noErr) {
            /* (to its queue: the event dispatcher sends it to the focus, where the standard handler makes the keyDown
               from the key event's character code) */
            ga_t q = guest_call(c, f_q, 0, a);
            a[0] = q;
            a[1] = ev;
            a[2] = kEventPriorityStandard;
            err = guest_call(c, f_post, 3, a);
        }
        if (tinlog())
            fprintf(stderr, "[textin] U+%04X (Mac Roman %s): UnicodeForKeyEvent sent -> %d, posted -> %d\n", u,
                used == 1 ? "yes" : "no", (int)e1, (int)err);
        a[0] = ev;
        guest_call(c, f_rel, 1, a);
    }
    a[0] = kd;
    guest_call(c, f_rel, 1, a);
    guest_scratch_release(m);
}

/* Sends n characters to the guest as a text input event (fixed: of these are final; the others are still being
   composed). */
static void send_text(cpu_t *c, const UniChar *u, int n, int fixed) {
    static u32 f_create, f_setp, f_send, f_rel;
    u32 m, evp;
    ga_t a[6], ev;
    u32 txt, fix, sl, err;
    int k;
    if (!f_create) {
        f_create = hitoolbox_symbol("_CreateEvent");
        f_setp = hitoolbox_symbol("_SetEventParameter");
        f_send = hitoolbox_symbol("_SendTextInputEvent");
        f_rel = hitoolbox_symbol("_ReleaseEvent");
    }
    if (!f_create || !f_setp || !f_send || !f_rel) return;
    m = guest_scratch_mark();
    evp = guest_scratch(WSZ);
    txt = guest_scratch((u32)n * 2 + 2);
    fix = guest_scratch(4);
    sl = guest_scratch(4);
    if (!evp || !txt || !fix || !sl) {
        guest_scratch_release(m);
        return;
    }
    err = create_event(c, f_create, kEventClassTextInput, kEventTextInputUpdateActiveInputArea, evp);
    ev = ldp(evp);
    if (!err && ev) {
        for (k = 0; k < n; k++) st16(txt + 2 * (u32)k, u[k]);
        st32(fix, fixed ? (u32)n * 2 : 0);
        /* (langEnglish) */
        st16(sl, smUnicodeScript);
        st16(sl + 2, 0);
        a[0] = ev;
        a[1] = kEventParamTextInputSendText;
        a[2] = typeUnicodeText;
        a[3] = (u32)n * 2;
        a[4] = txt;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        a[1] = kEventParamTextInputSendFixLen;
        a[2] = typeSInt32;
        a[3] = 4;
        a[4] = fix;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        a[1] = kEventParamTextInputSendSLRec;
        a[2] = typeIntlWritingCode;
        a[3] = 4;
        a[4] = sl;
        guest_call(c, f_setp, 5, a);
        a[0] = ev;
        err = guest_call(c, f_send, 1, a);
        if (tinlog()) fprintf(stderr, "[textin] to the guest: %d characters, fixed %d -> %d\n", n, fixed, (int)err);
        a[0] = ev;
        guest_call(c, f_rel, 1, a);
        if (((int)err == eventNotHandledErr || (int)err == eventParameterNotFoundErr) && fixed &&
            !getenv("PPCX_NO_TEXTKEYS"))
            for (k = 0; k < n; k++) send_as_key(c, u[k]);
    } else if (tinlog())
        fprintf(stderr, "[textin] CreateEvent -> %d\n", (int)err);
    guest_scratch_release(m);
}

/* Sync the guest's 10.6 HIToolbox keyboard layout to this Mac's current keyboard layout (TISSelectInputSource),
   so non-US / non-Latin layouts (Hebrew, Arabic, Russian, Greek, German, French, ...) work natively in both
   Unicode Carbon/Cocoa apps and legacy WaitNextEvent/MacScript apps like FreeHand MX. PPCX_NO_LAYOUTSYNC=1: off. */
static int try_guest_layout(cpu_t *c, const char *lid) {
    static u32 f_list, f_en, f_sel, p_kid, f_cstr, f_dict, f_cnt, f_idx, f_rel, p_kcb, p_vcb;
    static int init;
    ga_t gkey, gstr, gdict, garr, gsrc;
    u32 m, kp, vp;
    ga_t a[6];
    int ok = 0;
    if (!init) {
        init = 1;
        f_list = hitoolbox_symbol("_TISCreateInputSourceList");
        f_en = hitoolbox_symbol("_TISEnableInputSource");
        f_sel = hitoolbox_symbol("_TISSelectInputSource");
        p_kid = hitoolbox_symbol("_kTISPropertyInputSourceID");
        f_cstr = guest_sym("CoreFoundation", "_CFStringCreateWithCString");
        f_dict = guest_sym("CoreFoundation", "_CFDictionaryCreate");
        f_cnt = guest_sym("CoreFoundation", "_CFArrayGetCount");
        f_idx = guest_sym("CoreFoundation", "_CFArrayGetValueAtIndex");
        f_rel = guest_sym("CoreFoundation", "_CFRelease");
        p_kcb = guest_sym("CoreFoundation", "_kCFTypeDictionaryKeyCallBacks");
        p_vcb = guest_sym("CoreFoundation", "_kCFTypeDictionaryValueCallBacks");
    }
    if (!f_list || !f_en || !f_sel || !p_kid || !f_cstr || !f_dict || !f_cnt || !f_idx || !f_rel) return 0;
    gkey = ldp(p_kid);
    if (!gkey) return 0;
    m = guest_scratch_mark();
    kp = guest_scratch(WSZ);
    vp = guest_scratch(WSZ);
    {
        u32 gl = guest_scratch((u32)strlen(lid) + 1);
        if (!kp || !vp || !gl) {
            guest_scratch_release(m);
            return 0;
        }
        mem_copyout(gl, lid, strlen(lid) + 1);
        a[0] = 0;
        a[1] = gl;
        a[2] = 0x08000100u /* kCFStringEncodingUTF8 */;
        gstr = guest_call(c, f_cstr, 3, a);
    }
    if (gstr) {
        stp(kp, gkey);
        stp(vp, gstr);
        a[0] = 0;
        a[1] = kp;
        a[2] = vp;
        a[3] = 1;
        a[4] = p_kcb;
        a[5] = p_vcb;
        gdict = guest_call(c, f_dict, 6, a);
        if (gdict) {
            a[0] = gdict;
            a[1] = 1 /* includeAllInstalled */;
            garr = guest_call(c, f_list, 2, a);
            if (garr) {
                a[0] = garr;
                if (guest_call(c, f_cnt, 1, a) > 0) {
                    a[0] = garr;
                    a[1] = 0;
                    gsrc = guest_call(c, f_idx, 2, a);
                    if (gsrc) {
                        /* Suppress host CFMessagePortSendRequest IPC in mach.c so TIS stays process-local (avoids
                         * EXC_GUARD) */
                        g_in_layout_sync = 1;
                        a[0] = gsrc;
                        guest_call(c, f_en, 1, a);
                        a[0] = gsrc;
                        ok = (guest_call(c, f_sel, 1, a) == 0);
                        g_in_layout_sync = 0;
                    }
                }
                a[0] = garr;
                guest_call(c, f_rel, 1, a);
            }
            a[0] = gdict;
            guest_call(c, f_rel, 1, a);
        }
        a[0] = gstr;
        guest_call(c, f_rel, 1, a);
    }
    guest_scratch_release(m);
    return ok;
}

/* Brings the guest's keyboard layout in line with this Mac's, looked at twice a second at most. */
static void textin_sync_layout(cpu_t *c) {
    static char last_id[128];
    static uint64_t last_t;
    uint64_t now;
    TISInputSourceRef src;
    CFStringRef sid;
    CFDataRef uchr;
    char hid[128] = "";
    if (getenv("PPCX_NO_LAYOUTSYNC") || !pthread_main_np()) return;
    now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (last_t && now - last_t < 500000000ull) return;
    last_t = now;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
    if (!(src = TISCopyCurrentKeyboardLayoutInputSource())) return;
    sid = (CFStringRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceID);
    if (sid) CFStringGetCString(sid, hid, sizeof hid, kCFStringEncodingUTF8);
    if (hid[0] && strcmp(hid, last_id)) {
        /* Update host keyCode 0 unmodified character for textin_key */
        uchr = (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData);
        if (uchr && CFDataGetLength(uchr) > 0) {
            UInt32 dead = 0;
            UniChar u[4] = {0};
            UniCharCount n = 0;
            if (!UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(uchr), 0, kUCKeyActionDown, 0,
                    LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &n, u) &&
                n > 0)
                g_kc0_ch = u[0];
        }
        static const char *const aliases[][2] = {{"com.apple.keylayout.ABC", "com.apple.keylayout.US"},
            {"com.apple.keylayout.ABC-India", "com.apple.keylayout.US"},
            {"com.apple.keylayout.ABC-AZERTY", "com.apple.keylayout.French"},
            {"com.apple.keylayout.ABC-QWERTZ", "com.apple.keylayout.German"},
            {"com.apple.keylayout.Hebrew-QWERTY", "com.apple.keylayout.Hebrew-Qwerty"},
            {"com.apple.keylayout.ArabicPC", "com.apple.keylayout.Arabic-PC"},
            {"com.apple.keylayout.ArabicPC", "com.apple.keylayout.Arabic"},
            {"com.apple.keylayout.GreekPolytonic", "com.apple.keylayout.Greek"},
            {"com.apple.keylayout.LatinAmerican", "com.apple.keylayout.Spanish-ISO"},
            {"com.apple.keylayout.LatinAmerican", "com.apple.keylayout.Spanish"},
            {"com.apple.keylayout.CanadianFrench-PC", "com.apple.keylayout.French"}, {0, 0}};
        int ok = try_guest_layout(c, hid);
        for (int ai = 0; !ok && aliases[ai][0]; ai++)
            if (!strcmp(hid, aliases[ai][0])) ok = try_guest_layout(c, aliases[ai][1]);
        if (!ok) {
            const char *dash = strchr(hid + (strncmp(hid, "com.apple.keylayout.", 20) ? 0 : 20), '-');
            if (dash) {
                char base[128];
                size_t bl = (size_t)(dash - hid);
                if (bl < sizeof base) {
                    memcpy(base, hid, bl);
                    base[bl] = 0;
                    ok = try_guest_layout(c, base);
                }
            }
        }
        g_layout_synced = ok;
        snprintf(last_id, sizeof last_id, "%s", hid);
        if (tinlog())
            fprintf(stderr, "[textin] layout sync %s -> %s (kc0=U+%04X)\n", hid, ok ? "ok" : "not in 10.6", g_kc0_ch);
    }
    CFRelease(src);
}

void textin_dispatch(cpu_t *c) {
    tin_t *t;
    textin_sync_layout(c);
    if (!g_head) return;
    for (;;) {
        pthread_mutex_lock(&g_textin_lock);
        t = g_head;
        if (t) {
            g_head = t->next;
            if (!g_head) g_tail = &g_head;
        }
        pthread_mutex_unlock(&g_textin_lock);
        if (!t) break;
        send_text(c, t->u, t->n, t->fixed);
        free(t);
    }
}

/* a key event popped from the guest's queue (cgs_win.h ev_next_guest): 1 when it was marked as text (above) and
   went as text */
int textin_cgkey(cpu_t *c, CGEventRef e) {
    UniChar u[32];
    UniCharCount n = 0;
    if (CGEventGetType(e) != kCGEventKeyDown || CGEventGetIntegerValueField(e, kCGEventSourceUserData) != TEXTIN_MARK)
        return 0;
    CGEventKeyboardGetUnicodeString(e, 32, &n, u);
    if (n) send_text(c, u, (int)n, 1);
    return 1;
}
