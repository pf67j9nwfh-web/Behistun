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
typedef struct { unsigned long location, length; } rng_t;   /* (NSRange) */
#define TEXTIN_MARK 0x7458544eLL                  /* ('tXTN', the event's user data) */
static int tinlog(void) { static int v = -1; if (v < 0) v = getenv("PPCX_TEXTINLOG") != 0; return v; }
int textin_on(void) { static int v = -1; if (v < 0) v = !getenv("PPCX_NO_TEXTIN"); return v; }

/* ---- the queue: host main thread -> guest event pull ---- */
typedef struct tin { struct tin *next; int fixed; int n; UniChar u[1]; } tin_t;
static tin_t *g_head, **g_tail = &g_head;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_marked_len;                           /* (host side: the composition's length now) */
static void enqueue(CFStringRef s, int fixed) {
    CFIndex n = s ? CFStringGetLength(s) : 0; tin_t *t = calloc(1, sizeof *t + (size_t)(n ? n : 1) * sizeof(UniChar));
    void cgs_ev_wake(void);
    if (!t) return;
    t->n = (int)n; t->fixed = fixed;
    if (n) CFStringGetCharacters(s, CFRangeMake(0, n), t->u);
    pthread_mutex_lock(&g_mx); *g_tail = t; g_tail = &t->next; pthread_mutex_unlock(&g_mx);
    if (tinlog()) { char b[256] = ""; if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8); fprintf(stderr, "[textin] %s \"%s\" (%ld)\n", fixed ? "commit" : "composing", b, (long)n); }
    cgs_ev_wake();
}
static CFStringRef str_of(id x) {                  /* NSString or NSAttributedString -> a retained CFString */
    if (!x) return NULL;
    if (MSG(BOOL, Class)(x, S("isKindOfClass:"), (Class)C("NSAttributedString"))) x = MSG(id)(x, S("string"));
    return x ? CFStringCreateCopy(NULL, (CFStringRef)x) : NULL;
}

/* ---- the client (NSTextInputClient) ---- */
static void c_insertText(id self, SEL _cmd, id text, rng_t r) { CFStringRef s = str_of(text); (void)self; (void)_cmd; (void)r; enqueue(s, 1); g_marked_len = 0; if (s) CFRelease(s); }
static void c_insertText1(id self, SEL _cmd, id text) { c_insertText(self, _cmd, text, (rng_t){ 0x7fffffffffffffffUL, 0 }); }
static void c_setMarked(id self, SEL _cmd, id text, rng_t sel, rng_t rep) {
    CFStringRef s = str_of(text); (void)self; (void)_cmd; (void)sel; (void)rep;
    g_marked_len = s ? (int)CFStringGetLength(s) : 0;
    enqueue(s, 0); if (s) CFRelease(s);
}
static void c_unmark(id self, SEL _cmd) { (void)self; (void)_cmd; if (g_marked_len) { g_marked_len = 0; enqueue(NULL, 0); } }
static rng_t c_selRange(id self, SEL _cmd) { (void)self; (void)_cmd; return (rng_t){ 0, 0 }; }
static rng_t c_markedRange(id self, SEL _cmd) { (void)self; (void)_cmd; return g_marked_len ? (rng_t){ 0, (unsigned long)g_marked_len } : (rng_t){ 0x7fffffffffffffffUL, 0 }; }
static BOOL c_hasMarked(id self, SEL _cmd) { (void)self; (void)_cmd; return g_marked_len > 0; }
static id c_attrSub(id self, SEL _cmd, rng_t r, rng_t *actual) { (void)self; (void)_cmd; (void)r; if (actual) *actual = (rng_t){ 0x7fffffffffffffffUL, 0 }; return nil; }
static id c_validAttrs(id self, SEL _cmd) { (void)self; (void)_cmd; return MSG(id)(C("NSArray"), S("array")); }
static CGRect c_firstRect(id self, SEL _cmd, rng_t r, rng_t *actual) {   /* (the candidate window: below the pointer) */
    CGEventRef e = CGEventCreate(NULL); CGPoint p = e ? CGEventGetLocation(e) : CGPointZero; CGRect rc;
    double h = 0; id scr = MSG(id)(C("NSScreen"), S("mainScreen"));
    (void)self; (void)_cmd; (void)r;
    if (e) CFRelease(e);
    if (actual) *actual = r;
    if (scr) { CGRect f = MSG(CGRect)(scr, S("frame")); h = f.size.height; }
    rc = CGRectMake(p.x, h - p.y - 20, 1, 18);     /* (screen coordinates from the bottom) */
    return rc;
}
static unsigned long c_charIndex(id self, SEL _cmd, CGPoint p) { (void)self; (void)_cmd; (void)p; return 0x7fffffffffffffffUL; }
static void c_doCommand(id self, SEL _cmd, SEL cmd) { (void)self; (void)_cmd; if (tinlog()) fprintf(stderr, "[textin] command %s (not passed on)\n", sel_getName(cmd)); }

static id g_ctx, g_client; static int g_active;
static id ctx(void) {
    if (!g_ctx && textin_on() && C("NSTextInputContext")) {
        Class k = objc_allocateClassPair((Class)C("NSObject"), "PPCXTextInputClient", 0);
        Protocol *pr = objc_getProtocol("NSTextInputClient");
        if (k) {
            class_addMethod(k, S("insertText:replacementRange:"), (IMP)c_insertText, "v@:@{_NSRange=QQ}");
            class_addMethod(k, S("insertText:"), (IMP)c_insertText1, "v@:@");
            class_addMethod(k, S("setMarkedText:selectedRange:replacementRange:"), (IMP)c_setMarked, "v@:@{_NSRange=QQ}{_NSRange=QQ}");
            class_addMethod(k, S("unmarkText"), (IMP)c_unmark, "v@:");
            class_addMethod(k, S("selectedRange"), (IMP)c_selRange, "{_NSRange=QQ}@:");
            class_addMethod(k, S("markedRange"), (IMP)c_markedRange, "{_NSRange=QQ}@:");
            class_addMethod(k, S("hasMarkedText"), (IMP)c_hasMarked, "c@:");
            class_addMethod(k, S("attributedSubstringForProposedRange:actualRange:"), (IMP)c_attrSub, "@@:{_NSRange=QQ}^{_NSRange=QQ}");
            class_addMethod(k, S("validAttributesForMarkedText"), (IMP)c_validAttrs, "@@:");
            class_addMethod(k, S("firstRectForCharacterRange:actualRange:"), (IMP)c_firstRect, "{CGRect={CGPoint=dd}{CGSize=dd}}@:{_NSRange=QQ}^{_NSRange=QQ}");
            class_addMethod(k, S("characterIndexForPoint:"), (IMP)c_charIndex, "Q@:{CGPoint=dd}");
            class_addMethod(k, S("doCommandBySelector:"), (IMP)c_doCommand, "v@::");
            if (pr) class_addProtocol(k, pr);
            objc_registerClassPair(k);
        } else k = objc_getClass("PPCXTextInputClient");
        g_client = MSG(id)(MSG(id)((id)k, S("alloc")), S("init"));
        g_ctx = MSG(id, id)(MSG(id)(C("NSTextInputContext"), S("alloc")), S("initWithClient:"), g_client);
        if (tinlog()) fprintf(stderr, "[textin] input context %p\n", (void *)g_ctx);
    }
    return g_ctx;
}
/* the app became active / inactive (appkit.c, main thread) */
/* PPCX_TEXTIN_TEST="~にほ|~日本|=日本|..." (a test without an input method): 5 s after the first activation, one
   step a second through the client's own methods - "~text" a composition (setMarkedText:), "=text" committed
   (insertText:), "-" the composition dropped (unmarkText) */
static void *tin_test(void *arg) {
    char *spec = arg, *save = 0, *step;
    sleep(5);
    for (step = strtok_r(spec, "|", &save); step; step = strtok_r(0, "|", &save)) {
        CFStringRef str = CFStringCreateWithCString(0, step + (*step ? 1 : 0), kCFStringEncodingUTF8);
        if (*step == '~' && str) c_setMarked(0, 0, (id)str, (rng_t){ (unsigned long)CFStringGetLength(str), 0 }, (rng_t){ 0x7fffffffffffffffUL, 0 });
        else if (*step == '=' && str) c_insertText((id)0, 0, (id)str, (rng_t){ 0x7fffffffffffffffUL, 0 });
        else if (*step == '-') c_unmark(0, 0);
        if (str) CFRelease(str);
        sleep(1);
    }
    free(spec);
    return 0;
}
void textin_activate(int on) {
    id x = ctx(); static int tested;
    if (!x || on == g_active) return;
    g_active = on;
    MSG(void)(x, S(on ? "activate" : "deactivate"));
    if (tinlog()) fprintf(stderr, "[textin] %s\n", on ? "activated" : "deactivated");
    if (on && !tested && getenv("PPCX_TEXTIN_TEST")) { pthread_t t; tested = 1; if (!pthread_create(&t, 0, tin_test, strdup(getenv("PPCX_TEXTIN_TEST")))) pthread_detach(t); }
}
/* an input method (not a keyboard layout) selected now */
static int ime_selected(void) {
    TISInputSourceRef s = TISCopyCurrentKeyboardInputSource(); int r = 0;
    if (s) {
        CFStringRef t = TISGetInputSourceProperty(s, kTISPropertyInputSourceType);
        r = t && (CFEqual(t, kTISTypeKeyboardInputMode) || CFEqual(t, kTISTypeKeyboardInputMethodWithoutModes) || CFEqual(t, kTISTypeKeyboardInputMethodModeEnabled));
        CFRelease(s);
    }
    return r;
}
/* a key event from AppKit's queue (appkit.c, main thread): 1 when the input method took it, 2 when it goes on
   to the guest's queue as text (textin_cgkey) */
static unsigned char g_taken[128];
int textin_key(id ev, long type) {
    id x; unsigned short kc;
    if (!textin_on() || (type != 10 && type != 11)) return 0;
    kc = MSG(unsigned short)(ev, S("keyCode"));
    if (type == 11) { if (kc < 128 && g_taken[kc]) { g_taken[kc] = 0; return 1; } return 0; }
    if (MSG(unsigned long)(ev, S("modifierFlags")) & (1UL << 20)) return 0;   /* (Command: a shortcut, the app's) */
    if (kc == 0 && !(MSG(unsigned long)(ev, S("modifierFlags")) & (1UL << 18)) && !getenv("PPCX_NO_UNIKEY")) {
        /* Text sent as Unicode on key code 0 (typing tools, Keyboard Viewer clicks of keys with no code): a
           10.6 app reads the key code ("a"). The real A key ignores its modifiers to "a"/"A"; anything else
           goes to the guest as committed text, like an input method's. */
        id u = MSG(id)(ev, S("charactersIgnoringModifiers")), c = MSG(id)(ev, S("characters"));
        CFStringRef us = (CFStringRef)u, cs = (CFStringRef)c;
        if (us && cs && CFStringGetLength(cs) > 0 && CFStringCompare(us, CFSTR("a"), kCFCompareCaseInsensitive) != kCFCompareEqualTo) {
            /* (marked here, sent as text where the guest takes it from its event queue - in order with the keys
               around it: sent at once, ahead of keys still queued, Pages got "Üïöé€日本ncd  abc") */
            if (tinlog()) fprintf(stderr, "[textin] key code 0 with text: passed as text\n");
            g_taken[0] = 1; return 2;
        }
    }
    if (!ime_selected() || !(x = ctx())) return 0;
    textin_activate(1);
    if (MSG(BOOL, id)(x, S("handleEvent:"), ev)) { if (kc < 128) g_taken[kc] = 1; if (tinlog()) fprintf(stderr, "[textin] key %u taken by the input method\n", kc); return 1; }
    return 0;
}

/* ---- guest side: at the event pull ---- */
static u32 sym(const char *n) { u32 a = guest_sym("HIToolbox", n); return a; }
/* one character for an app without a TSM document (above) */
static u32 raw_key(cpu_t *c, u32 kind, UniChar u, unsigned char mac) {
    static u32 f_create, f_setp;
    u32 b[7], evp = guest_scratch(4), pc = guest_scratch(4), pk = guest_scratch(4), pm = guest_scratch(4), pt = guest_scratch(4), pu = guest_scratch(4), err;
    if (!f_create) { f_create = sym("_CreateEvent"); f_setp = sym("_SetEventParameter"); }
    if (!f_create || !f_setp) return 0;
    b[0] = 0; b[1] = kEventClassKeyboard; b[2] = kind; b[3] = 0; b[4] = 0; b[5] = kEventAttributeUserEvent; b[6] = evp;
    {   u64 f1 = c->fpr[1]; c->fpr[1] = 0; err = guest_call(c, f_create, 7, b); c->fpr[1] = f1; }
    if (err || !ld32(evp)) { if (tinlog()) fprintf(stderr, "[textin] key event: CreateEvent -> %d\n", (int)err); return 0; }
    st32(pc, 0); st8(pc, mac); st32(pk, 0); st32(pm, 0); st32(pt, 40);   /* (ANSI) */ st16(pu, u);
    b[0] = ld32(evp); b[1] = kEventParamKeyMacCharCodes; b[2] = typeChar; b[3] = 1; b[4] = pc; guest_call(c, f_setp, 5, b);
    b[0] = ld32(evp); b[1] = kEventParamKeyCode; b[2] = typeUInt32; b[3] = 4; b[4] = pk; guest_call(c, f_setp, 5, b);
    b[0] = ld32(evp); b[1] = kEventParamKeyModifiers; b[2] = typeUInt32; b[3] = 4; b[4] = pm; guest_call(c, f_setp, 5, b);
    b[0] = ld32(evp); b[1] = kEventParamKeyboardType; b[2] = typeUInt32; b[3] = 4; b[4] = pt; guest_call(c, f_setp, 5, b);
    b[0] = ld32(evp); b[1] = kEventParamKeyUnicodes; b[2] = typeUnicodeText; b[3] = 2; b[4] = pu; guest_call(c, f_setp, 5, b);
    return ld32(evp);
}
static void send_as_key(cpu_t *c, UniChar u) {
    static u32 f_create, f_setp, f_send, f_rel, f_post, f_q;
    u32 m, a[6], ev, kd, evp, err, ke; unsigned char mac = 0; CFIndex used = 0;
    CFStringRef s = CFStringCreateWithCharacters(0, &u, 1);
    if (s) { CFStringGetBytes(s, CFRangeMake(0, 1), kCFStringEncodingMacRoman, 0, false, &mac, 1, &used); CFRelease(s); }
    if (!f_create) { f_create = sym("_CreateEvent"); f_setp = sym("_SetEventParameter"); f_send = sym("_SendTextInputEvent"); f_rel = sym("_ReleaseEvent");
                     f_post = sym("_PostEventToQueue"); f_q = sym("_GetMainEventQueue"); }
    if (!f_create || !f_setp || !f_send || !f_rel || !f_post || !f_q) { if (tinlog()) fprintf(stderr, "[textin] key event: no HIToolbox\n"); return; }
    m = guest_scratch_mark();
    if (!(kd = raw_key(c, kEventRawKeyDown, u, used == 1 ? mac : '?'))) { guest_scratch_release(m); return; }
    /* kEventTextInputUnicodeForKeyEvent (the text, and the key event it stands for) */
    evp = guest_scratch(4); ke = guest_scratch(4); err = eventNotHandledErr;
    {   u32 b[7] = { 0, kEventClassTextInput, kEventTextInputUnicodeForKeyEvent, 0, 0, kEventAttributeUserEvent, evp };
        u64 f1 = c->fpr[1]; c->fpr[1] = 0; ev = guest_call(c, f_create, 7, b) ? 0 : ld32(evp); c->fpr[1] = f1; }
    if (ev) {
        u32 pu = guest_scratch(4), z = guest_scratch(4), e1; st16(pu, u); st32(ke, kd); st32(z, 0);
        a[0] = ev; a[1] = kEventParamTextInputSendText; a[2] = typeUnicodeText; a[3] = 2; a[4] = pu; guest_call(c, f_setp, 5, a);
        a[0] = ev; a[1] = kEventParamTextInputSendKeyboardEvent; a[2] = typeEventRef; a[3] = 4; a[4] = ke; guest_call(c, f_setp, 5, a);
        a[0] = ev; a[1] = kEventParamTextInputSendComponentInstance; a[2] = typeComponentInstance; a[3] = 4; a[4] = z; guest_call(c, f_setp, 5, a);
        a[0] = ev; a[1] = kEventParamTextInputSendRefCon; a[2] = typeSInt32; a[3] = 4; a[4] = z; guest_call(c, f_setp, 5, a);
        a[0] = ev; e1 = err = guest_call(c, f_send, 1, a);
        if ((int)err != noErr) {
            /* (to its queue: the event dispatcher sends it to the focus, where the standard handler makes the keyDown
               from the key event's character code) */
            u32 q = guest_call(c, f_q, 0, a);
            a[0] = q; a[1] = ev; a[2] = kEventPriorityStandard; err = guest_call(c, f_post, 3, a);
        }
        if (tinlog()) fprintf(stderr, "[textin] U+%04X (Mac Roman %s): UnicodeForKeyEvent sent -> %d, posted -> %d\n", u, used == 1 ? "yes" : "no", (int)e1, (int)err);
        a[0] = ev; guest_call(c, f_rel, 1, a);
    }
    a[0] = kd; guest_call(c, f_rel, 1, a);
    guest_scratch_release(m);
}
static void send_text(cpu_t *c, const UniChar *u, int n, int fixed) {
    static u32 f_create, f_setp, f_send, f_rel;
    u32 m, evp, a[6], ev, txt, fix, sl, err; int k;
    if (!f_create) { f_create = sym("_CreateEvent"); f_setp = sym("_SetEventParameter"); f_send = sym("_SendTextInputEvent"); f_rel = sym("_ReleaseEvent"); }
    if (!f_create || !f_setp || !f_send || !f_rel) return;
    m = guest_scratch_mark();
    evp = guest_scratch(4); txt = guest_scratch((u32)n * 2 + 2); fix = guest_scratch(4); sl = guest_scratch(4);
    if (!evp || !txt || !fix || !sl) { guest_scratch_release(m); return; }
    /* (CreateEvent(allocator, class, kind, EventTime (double: f1, shadowed in r6-r7), attributes, EventRef *)) */
    {   u32 b[7] = { 0, kEventClassTextInput, kEventTextInputUpdateActiveInputArea, 0, 0, kEventAttributeUserEvent, evp };
        u64 f1 = c->fpr[1]; c->fpr[1] = 0;             /* (when: 0.0, in f1) */
        err = guest_call(c, f_create, 7, b);
        c->fpr[1] = f1; }
    ev = ld32(evp);
    if (!err && ev) {
        for (k = 0; k < n; k++) st16(txt + 2 * (u32)k, u[k]);
        st32(fix, fixed ? (u32)n * 2 : 0);
        st16(sl, smUnicodeScript); st16(sl + 2, 0);   /* (langEnglish) */
        a[0] = ev; a[1] = kEventParamTextInputSendText; a[2] = typeUnicodeText; a[3] = (u32)n * 2; a[4] = txt; guest_call(c, f_setp, 5, a);
        a[0] = ev; a[1] = kEventParamTextInputSendFixLen; a[2] = typeSInt32; a[3] = 4; a[4] = fix; guest_call(c, f_setp, 5, a);
        a[0] = ev; a[1] = kEventParamTextInputSendSLRec; a[2] = typeIntlWritingCode; a[3] = 4; a[4] = sl; guest_call(c, f_setp, 5, a);
        a[0] = ev; err = guest_call(c, f_send, 1, a);
        if (tinlog()) fprintf(stderr, "[textin] to the guest: %d characters, fixed %d -> %d\n", n, fixed, (int)err);
        a[0] = ev; guest_call(c, f_rel, 1, a);
        if (((int)err == eventNotHandledErr || (int)err == eventParameterNotFoundErr) && fixed && !getenv("PPCX_NO_TEXTKEYS")) for (k = 0; k < n; k++) send_as_key(c, u[k]);
    } else if (tinlog()) fprintf(stderr, "[textin] CreateEvent -> %d\n", (int)err);
    guest_scratch_release(m);
}
void textin_dispatch(cpu_t *c) {
    tin_t *t;
    if (!g_head) return;
    for (;;) {
        pthread_mutex_lock(&g_mx); t = g_head; if (t) { g_head = t->next; if (!g_head) g_tail = &g_head; } pthread_mutex_unlock(&g_mx);
        if (!t) break;
        send_text(c, t->u, t->n, t->fixed);
        free(t);
    }
}
/* a key event popped from the guest's queue (cgs_win.h ev_next_guest): 1 when it was marked as text (above) and
   went as text */
int textin_cgkey(cpu_t *c, CGEventRef e) {
    UniChar u[32]; UniCharCount n = 0;
    if (CGEventGetType(e) != kCGEventKeyDown || CGEventGetIntegerValueField(e, kCGEventSourceUserData) != TEXTIN_MARK) return 0;
    CGEventKeyboardGetUnicodeString(e, 32, &n, u);
    if (n) send_text(c, u, (int)n, 1);
    return 1;
}
