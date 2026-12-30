/* sr.c - the Speech Recognition Manager (10.6's SpeechRecognition.framework, Carbon) on this Mac's speech
   recognition.

   10.6's SR Manager was a client of SpeechRecognitionServer, which is Intel-only, and today's macOS has no
   such server: SROpenRecognitionSystem said kSRComponentNotFound (-5102). Here the whole API is answered
   natively (bridge.c): language objects (models, paths, phrases, words) are kept by ppcx, recognition is this
   Mac's Speech framework (srhost.m), and what it heard is matched against the phrases the application's
   language model can produce. The result is handed over as 10.6 did - a callback (kSRCallBackParam) or a
   kAESpeechSuite / kAESpeechDone Apple Event - on the main thread, at the application's event pull (or in
   SRIdle); its language-model form is the parse: the top model holding the path or phrase heard, an embedded
   model holding the alternative heard, refcons as set.
   Sources: kSRCanned22kHzSpeechSource reads the AIFF file given with kSRReadAudioURL / kSRReadAudioFSSpec;
   the others listen to the microphone. There is no feedback window: SRDrawText draws nothing, SRSpeakText
   speaks. PPCX_NO_SR=1: the guest's own (unworking) framework; PPCX_SRLOG=1 logs; PPCX_SR_FEED=file.aiff: that file
   instead of the microphone (tests). */
#include "ppcx.h"
#include <pthread.h>
#include <ctype.h>
#include <CoreFoundation/CoreFoundation.h>

#define R(n) (c->gpr[n])

static int srlog(void) {
    static int t = -1;
    if (t < 0) t = getenv("PPCX_SRLOG") ? 1 : 0;
    return t;
}

int sr_on(void) {
    return !getenv("PPCX_NO_SR");
}

typedef void (*srh_cb)(void *ctx, int final, int n, const char **alts);
int srh_status(void);
void *srh_file(const char *path, const char **ctxs, int nctx, srh_cb cb, void *ctx);
void *srh_live(const char **ctxs, int nctx, srh_cb cb, void *ctx, int (*gate)(void));
void srh_stop(void *h);
void srh_speak(const char *utf8);
int srh_speaking(void);
void srh_stop_speech(void);
void cgs_ev_wake(void);
int appkit_is_active(void);

enum {
    kSRNotAvailable = -5100,
    kSRNotASpeechObject = -5104,
    kSRBadParameter = -5105,
    kSRBufferTooSmall = -5108,
    kSRNotARecSystem = -5109,
    kSRCantSetProperty = -5111,
    kSRCantGetProperty = -5112,
    kSRAlreadyListening = -5114,
    kSRNotListeningState = -5115,
    kSRNoClientLanguageModel = -5117,
    kSRHasNoSubItems = -5122,
    kSRSubItemNotFound = -5123,
    kSRCantAdd = -5131,
    kSRCantReadLanguageObject = -5133
};

enum { K_SYS = 1, K_REC, K_LM, K_PATH, K_PHRASE, K_WORD, K_RESULT };

static const u32 g_kind_type[] = {0, 0, 0, 'lmob', 'path', 'phra', 'word', 0};

#define MAXOBJ 8192

typedef struct {
    u32 sel;
    ga_t n;
    u8 *d;
} prop_t;

typedef struct {
    int kind, refs;
    char *text; /* the spelling (words, phrase) or name (model), Mac Roman as given */
    ga_t refcon;
    int optional, enabled, repeatable, rejectable;
    u16 rejlevel;
    int *kids, nkids, capkids;
    prop_t *props;
    int nprops;
    /* recognizer */
    int lm, listening, sys;
    u32 source, notif, cb_upp;
    ga_t cb_ref;
    char *audio;
    void *task;
    int cancel, gen;
    int pending, continued; /* a result held after kSRNotifyRecognitionBeginning until SRContinueRecognition */
    int isparse; /* a copy made for a result's parse */
    /* result */
    int parse;
    char *rtext;
    int rstatus;
} obj_t;

static obj_t g_obj[MAXOBJ];
static u32 g_tokbase;
static int g_rejword = -1;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* the queue of what was heard */

static u32 object_token(int i) {
    return i < 0 ? 0 : g_tokbase + 16u * (u32)i;
}

static int object_index(u32 t) {
    u32 k;
    if (!g_tokbase || t < g_tokbase || (t - g_tokbase) % 16) return -1;
    k = (t - g_tokbase) / 16;
    return k < MAXOBJ && g_obj[k].kind ? (int)k : -1;
}

static int new_obj(int kind) {
    int i;
    if (!g_tokbase && !(g_tokbase = (u32)mem_alloc(0, 16u * MAXOBJ, MEM_LOW))) return -1;
    for (i = 0; i < MAXOBJ; i++)
        if (!g_obj[i].kind) {
            memset(&g_obj[i], 0, sizeof g_obj[i]);
            g_obj[i].kind = kind;
            g_obj[i].refs = 1;
            g_obj[i].enabled = 1;
            g_obj[i].rejlevel = 50;
            g_obj[i].lm = -1;
            g_obj[i].parse = -1;
            g_obj[i].sys = -1;
            g_obj[i].pending = -1;
            return i;
        }
    return -1;
}

static void release(int i);
static prop_t *pfind(obj_t *o, u32 sel);
extern volatile int g_appkit_on;

/* (a program without windows: always) */
static int sr_gate(void) {
    return !g_appkit_on || appkit_is_active();
}

static void retain(int i) {
    if (i >= 0) g_obj[i].refs++;
}

static void stop_rec(int i);

static void release(int i) {
    obj_t *o;
    int k;
    if (i < 0 || !g_obj[i].kind || --g_obj[i].refs > 0) return;
    o = &g_obj[i];
    if (o->kind == K_REC) stop_rec(i);
    for (k = 0; k < o->nkids; k++) release(o->kids[k]);
    for (k = 0; k < o->nprops; k++) free(o->props[k].d);
    if (o->lm >= 0) release(o->lm);
    if (o->parse >= 0) release(o->parse);
    if (o->pending >= 0) release(o->pending);
    free(o->kids);
    free(o->props);
    free(o->text);
    free(o->audio);
    free(o->rtext);
    memset(o, 0, sizeof *o);
}

static void add_kid(int base, int kid) {
    obj_t *o = &g_obj[base];
    if (o->nkids == o->capkids) {
        o->capkids = o->capkids ? 2 * o->capkids : 8;
        o->kids = realloc(o->kids, sizeof(int) * (size_t)o->capkids);
    }
    o->kids[o->nkids++] = kid;
    retain(kid);
}

static char *gtext(ga_t ga, s32 n) { /* a guest text (Mac Roman bytes) as a C string */
    char *s;
    if (n < 0) n = 0;
    if (n > 4096) n = 4096;
    s = malloc((size_t)n + 1);
    if (n && ga) mem_copyin(s, ga, (size_t)n);
    s[n] = 0;
    return s;
}

static char *utf8_of(const char *mr) { /* Mac Roman -> UTF-8 */
    CFStringRef s = CFStringCreateWithCString(0, mr, kCFStringEncodingMacRoman);
    char *u;
    CFIndex n;
    if (!s) return strdup(mr);
    n = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    u = malloc((size_t)n);
    if (!CFStringGetCString(s, u, n, kCFStringEncodingUTF8)) strcpy(u, mr);
    CFRelease(s);
    return u;
}

static void add_words(int ph, const char *text) { /* a phrase's words, split at spaces */
    const char *p = text;
    while (*p) {
        const char *q;
        int w;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        q = p;
        while (*q && *q != ' ' && *q != '\t') q++;
        if ((w = new_obj(K_WORD)) >= 0) {
            g_obj[w].text = strndup(p, (size_t)(q - p));
            add_kid(ph, w);
            release(w);
        }
        p = q;
    }
}

static int new_phrase(const char *text, ga_t refcon) {
    int ph = new_obj(K_PHRASE);
    if (ph < 0) return -1;
    g_obj[ph].refcon = refcon;
    add_words(ph, text);
    return ph;
}

/* the spelling: a word's text, the words of a phrase or path, a model's name */
static void spelling(int i, char *out, size_t n) {
    obj_t *o = &g_obj[i];
    int k;
    size_t l;
    out[0] = 0;
    if (o->kind == K_WORD || o->kind == K_LM) {
        snprintf(out, n, "%s", o->text ? o->text : "");
        return;
    }
    if (o->kind == K_RESULT) {
        snprintf(out, n, "%s", o->rtext ? o->rtext : "");
        return;
    }
    for (k = 0; k < o->nkids; k++) {
        char sub[1024];
        int kid = o->kids[k];
        /* (a parse: the alternative heard) */
        if (g_obj[kid].kind == K_LM && g_obj[kid].isparse && g_obj[kid].nkids == 1) kid = g_obj[kid].kids[0];
        spelling(kid, sub, sizeof sub);
        if (!*sub) continue;
        l = strlen(out);
        snprintf(out + l, n - l, "%s%s", l ? " " : "", sub);
    }
}

/* ---- matching: the word sequences a model can produce, with their parse ---- */
typedef struct pnode {
    int obj;
    int nk;
    struct pnode **k;
} pnode;

typedef struct {
    char **w;
    int nw;
    pnode *p;
} cand;

typedef struct {
    cand *c;
    int n, cap;
} cands;

#define MAXCAND 20000

/* memory for one recognition, freed together at its end */
typedef struct block {
    struct block *next;
    void *align;
    char data[];
} block_t;

static block_t *g_blocks;

static void *arena_alloc(size_t n) {
    block_t *b = calloc(1, sizeof *b + n);
    if (!b) abort();
    b->next = g_blocks;
    g_blocks = b;
    return b->data;
}

static void afree(void) {
    block_t *b;
    while ((b = g_blocks)) {
        g_blocks = b->next;
        free(b);
    }
}

static char *arena_utf8(const char *text) {
    char *u = utf8_of(text), *r = arena_alloc(u ? strlen(u) + 1 : 1);
    if (u) strcpy(r, u);
    free(u);
    return r;
}

static void cpush(cands *cs, char **w, int nw, pnode *p) {
    if (cs->n >= MAXCAND) return;
    if (cs->n == cs->cap) {
        cs->cap = cs->cap ? 2 * cs->cap : 16;
        cs->c = realloc(cs->c, sizeof(cand) * (size_t)cs->cap);
    }
    cs->c[cs->n].w = w;
    cs->c[cs->n].nw = nw;
    cs->c[cs->n].p = p;
    cs->n++;
}

static char **phrase_join(char **a, int na, char **b, int nb) {
    char **w = arena_alloc(sizeof(char *) * (size_t)(na + nb + 1));
    memcpy(w, a, sizeof(char *) * (size_t)na);
    memcpy(w + na, b, sizeof(char *) * (size_t)nb);
    return w;
}

/* Adds to out every sequence of words that language object i can stand for (a word, a phrase, a path, a language
   model), with the objects it is made of. */
static void add_candidates(int i, cands *out, int depth) {
    obj_t *o = &g_obj[i];
    int k;
    if (depth > 24 || !o->enabled) return;
    if (o->kind == K_WORD) {
        char **w = arena_alloc(sizeof(char *));
        pnode *p = arena_alloc(sizeof *p);
        w[0] = arena_utf8(o->text ? o->text : "");
        p->obj = i;
        cpush(out, w, 1, p);
        return;
    }
    if (o->kind == K_PHRASE) {
        char **w = arena_alloc(sizeof(char *) * (size_t)(o->nkids + 1));
        int n = 0;
        pnode *p = arena_alloc(sizeof *p);
        for (k = 0; k < o->nkids; k++)
            if (g_obj[o->kids[k]].text) w[n++] = arena_utf8(g_obj[o->kids[k]].text);
        p->obj = i;
        cpush(out, w, n, p);
        return;
    }
    if (o->kind == K_LM) {
        for (k = 0; k < o->nkids && out->n < MAXCAND; k++) {
            cands sub = {0, 0, 0};
            int j;
            add_candidates(o->kids[k], &sub, depth + 1);
            for (j = 0; j < sub.n; j++) {
                pnode *p = arena_alloc(sizeof *p);
                p->obj = i;
                p->nk = 1;
                p->k = arena_alloc(sizeof(pnode *));
                p->k[0] = sub.c[j].p;
                cpush(out, sub.c[j].w, sub.c[j].nw, p);
            }
            free(sub.c);
        }
        return;
    }
    if (o->kind == K_PATH) {
        cands cur = {0, 0, 0};
        pnode *p0 = arena_alloc(sizeof *p0);
        p0->obj = i;
        p0->k = arena_alloc(sizeof(pnode *) * (size_t)(o->nkids + 1));
        cpush(&cur, 0, 0, p0);
        for (k = 0; k < o->nkids; k++) {
            cands sub = {0, 0, 0}, nxt = {0, 0, 0};
            int a, b;
            obj_t *e = &g_obj[o->kids[k]];
            add_candidates(o->kids[k], &sub, depth + 1);
            for (a = 0; a < cur.n; a++) {
                if (e->optional || !e->enabled) { /* left out */
                    pnode *p = arena_alloc(sizeof *p);
                    *p = *cur.c[a].p;
                    p->k = arena_alloc(sizeof(pnode *) * (size_t)(o->nkids + 1));
                    memcpy(p->k, cur.c[a].p->k, sizeof(pnode *) * (size_t)p->nk);
                    cpush(&nxt, cur.c[a].w, cur.c[a].nw, p);
                }
                for (b = 0; b < sub.n && nxt.n < MAXCAND; b++) {
                    pnode *p = arena_alloc(sizeof *p);
                    *p = *cur.c[a].p;
                    p->k = arena_alloc(sizeof(pnode *) * (size_t)(o->nkids + 1));
                    memcpy(p->k, cur.c[a].p->k, sizeof(pnode *) * (size_t)p->nk);
                    p->k[p->nk++] = sub.c[b].p;
                    cpush(&nxt, phrase_join(cur.c[a].w, cur.c[a].nw, sub.c[b].w, sub.c[b].nw),
                        cur.c[a].nw + sub.c[b].nw, p);
                }
            }
            free(sub.c);
            free(cur.c);
            cur = nxt;
        }
        for (k = 0; k < cur.n; k++) cpush(out, cur.c[k].w, cur.c[k].nw, cur.c[k].p);
        free(cur.c);
    }
}

/* words as compared: lower case, letters, digits and apostrophes; numbers as words */
static const char *g_ones[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
    "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
static const char *g_tens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

/* Splits s into at most max words for comparing (above); how many. */
static int split_words(const char *s, char toks[][32], int max) {
    int n = 0;
    char cur[32];
    int l = 0;
    const char *p;
    for (p = s;; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch && (isalnum(ch) || ch == '\'' || ch >= 0x80)) {
            if (l < 31) cur[l++] = (char)tolower(ch);
            continue;
        }
        if (l) {
            cur[l] = 0;
            l = 0;
            if (isdigit((unsigned char)cur[0]) && strlen(cur) <= 3 && n < max) {
                int v = atoi(cur);
                if (v >= 100) {
                    snprintf(toks[n++], 32, "%s", g_ones[v / 100 % 10 < 20 ? v / 100 : 0]);
                    if (n < max) snprintf(toks[n++], 32, "hundred");
                    v %= 100;
                    if (!v) goto next;
                }
                if (v < 20)
                    snprintf(toks[n++], 32, "%s", g_ones[v]);
                else {
                    snprintf(toks[n++], 32, "%s", g_tens[v / 10]);
                    if (v % 10 && n < max) snprintf(toks[n++], 32, "%s", g_ones[v % 10]);
                }
            } else if (n < max)
                snprintf(toks[n++], 32, "%s", cur);
        }
    next:
        if (!ch) break;
    }
    return n;
}

static int word_distance(char a[][32], int na, char b[][32], int nb) {
    int d[65][65], i, j;
    if (na > 64) na = 64;
    if (nb > 64) nb = 64;
    for (i = 0; i <= na; i++) d[i][0] = i;
    for (j = 0; j <= nb; j++) d[0][j] = j;
    for (i = 1; i <= na; i++)
        for (j = 1; j <= nb; j++) {
            int s = d[i - 1][j - 1] + (strcmp(a[i - 1], b[j - 1]) ? 1 : 0), x = d[i - 1][j] + 1, y = d[i][j - 1] + 1;
            d[i][j] = s < x ? (s < y ? s : y) : (x < y ? x : y);
        }
    return d[na][nb];
}

/* the parse as language objects: copies of the model's objects (kind, spelling, refcon, flags) holding what was heard
 */
static int copy_obj(int src) {
    int n = new_obj(g_obj[src].kind);
    if (n < 0) return -1;
    g_obj[n].text = g_obj[src].text ? strdup(g_obj[src].text) : 0;
    g_obj[n].refcon = g_obj[src].refcon;
    g_obj[n].optional = g_obj[src].optional;
    g_obj[n].repeatable = g_obj[src].repeatable;
    g_obj[n].rejectable = g_obj[src].rejectable;
    g_obj[n].enabled = g_obj[src].enabled;
    g_obj[n].rejlevel = g_obj[src].rejlevel;
    g_obj[n].isparse = 1;
    return n;
}

static int deep_copy(int src) {
    int n = copy_obj(src), k;
    if (n < 0) return -1;
    for (k = 0; k < g_obj[src].nkids; k++) {
        int c2 = deep_copy(g_obj[src].kids[k]);
        if (c2 >= 0) {
            add_kid(n, c2);
            release(c2);
        }
    }
    return n;
}

static int build(pnode *p) {
    int n, k;
    if (g_obj[p->obj].kind == K_WORD || g_obj[p->obj].kind == K_PHRASE) return deep_copy(p->obj);
    if ((n = copy_obj(p->obj)) < 0) return -1;
    for (k = 0; k < p->nk; k++) {
        int c2 = build(p->k[k]);
        if (c2 >= 0) {
            add_kid(n, c2);
            release(c2);
        }
    }
    return n;
}

/* ---- what was heard: queued by srhost.m's thread, handed over on the main thread ---- */
typedef struct heard {
    int rec, gen, n;
    char *alts[16];
    struct heard *next;
} heard;

static heard *g_heard_queue;
static volatile int g_continuous;

static void on_heard(void *ctx, int final, int n, const char **alts) {
    long v = (long)ctx;
    int rec = (int)(v & 0xffff), gen = (int)(v >> 16), i;
    heard *h = calloc(1, sizeof *h), **pp;
    if (!final) {
        free(h);
        return;
    }
    h->rec = rec;
    h->gen = gen;
    h->n = n > 16 ? 16 : n;
    for (i = 0; i < h->n; i++) h->alts[i] = strdup(alts[i] ? alts[i] : "");
    pthread_mutex_lock(&g_lock);
    for (pp = &g_heard_queue; *pp; pp = &(*pp)->next);
    *pp = h;
    pthread_mutex_unlock(&g_lock);
    cgs_ev_wake();
}

static void stop_rec(int i) {
    obj_t *o = &g_obj[i];
    if (o->task) {
        srh_stop(o->task);
        o->task = 0;
    }
    o->listening = 0;
    o->gen++;
}

static int g_rejected_word(void);

static u32 speech_symbol(const char *lib, const char *s) {
    return guest_sym(lib, s);
}

/* the notification, by callback or Apple Event */
static int notify(cpu_t *c, int rec, u32 what, int result, int status) { /* the Apple Event's error, 0 */
    int err = 0;
    obj_t *o = &g_obj[rec];
    u32 m = guest_scratch_mark();
    if (o->cb_upp) {
        /* (packed to 2 bytes) */
        u32 p = guest_scratch(O64(24, 32));
        ga_t a[1];
        u32 q = p + 4 + 2 * WSZ;
        st32(p, what);
        stp(p + 4, object_token(result));
        stp(p + 4 + WSZ, object_token(rec));
        st16(q, (u16)status);
        st16(q + 2, 0);
        stp(q + 4, o->cb_ref);
        a[0] = p;
        if (srlog())
            fprintf(stderr, "[sr] callback %08x what %u result %08x status %d\n", o->cb_upp, what, object_token(result),
                status);
        guest_call(c, o->cb_upp, 1, a);
    } else {
        static u32 fdesc, fev, fput, fsend, fdis;
        u32 tgt = guest_scratch(4 + WSZ), ev = guest_scratch(4 + WSZ), rep = guest_scratch(4 + WSZ),
            psn = guest_scratch(8), v = guest_scratch(8);
        ga_t a[7];
        if (!fdesc) {
            fdesc = speech_symbol("AE", "_AECreateDesc");
            fev = speech_symbol("AE", "_AECreateAppleEvent");
            fput = speech_symbol("AE", "_AEPutParamPtr");
            fsend = speech_symbol("AE", "_AESendMessage");
            fdis = speech_symbol("AE", "_AEDisposeDesc");
        }
        if (fdesc && fev && fput && fsend && fdis) {
            /* kCurrentProcess */
            st32(psn, 0);
            st32(psn + 4, 2);
            a[0] = 'psn ';
            a[1] = psn;
            a[2] = 8;
            a[3] = tgt;
            guest_call(c, fdesc, 4, a);
            a[0] = 'sprc';
            a[1] = what == 1 ? 'srbd' : 'srsd';
            a[2] = tgt;
            a[3] = (u32)-1;
            a[4] = 0;
            a[5] = ev;
            if (!(s16)guest_call(c, fev, 6, a)) {
                stp(v, object_token(rec));
                a[0] = ev;
                a[1] = 'krec';
                a[2] = 'trec';
                a[3] = v;
                a[4] = WSZ;
                guest_call(c, fput, 5, a);
                if (what != 1) {
                    stp(v, object_token(result));
                    a[0] = ev;
                    a[1] = 'kspr';
                    a[2] = 'tspr';
                    a[3] = v;
                    a[4] = WSZ;
                    guest_call(c, fput, 5, a);
                    st16(v, (u16)status);
                    a[0] = ev;
                    a[1] = 'ksst';
                    a[2] = 'shor';
                    a[3] = v;
                    a[4] = 2;
                    guest_call(c, fput, 5, a);
                }
                st32(rep, 'null');
                stp(rep + 4, 0);
                a[0] = ev;
                a[1] = rep;
                a[2] = 1 /* kAENoReply */;
                a[3] = (u32)-1;
                {
                    s16 e = (s16)guest_call(c, fsend, 4, a);
                    err = e;
                    if (srlog())
                        fprintf(stderr, "[sr] Apple Event %s result %08x status %d -> %d\n",
                            what == 1 ? "srbd" : "srsd", object_token(result), status, e);
                }
                a[0] = ev;
                guest_call(c, fdis, 1, a);
            }
            a[0] = tgt;
            guest_call(c, fdis, 1, a);
        }
    }
    guest_scratch_release(m);
    return err;
}

static void send_result(cpu_t *c, int rec, int res);

/* Something was heard: finds the phrase of the recognizer's language model that comes nearest and gives the guest
   the result. */
static void handle_heard(cpu_t *c, heard *h) {
    obj_t *o = &g_obj[h->rec];
    cands cs = {0, 0, 0};
    int best = -1, i, j, res = -1;
    double bs = -1;
    char toks[64][32], ct[64][32];
    if (!o->kind || o->kind != K_REC || !o->listening || o->gen != h->gen || o->lm < 0) return;
    add_candidates(o->lm, &cs, 0);
    for (j = 0; j < h->n; j++) {
        int nt = split_words(h->alts[j], toks, 64);
        for (i = 0; i < cs.n; i++) {
            int nc = 0, k, d, mx;
            for (k = 0; k < cs.c[i].nw && nc < 64; k++) {
                char tmp[16][32];
                int m2 = split_words(cs.c[i].w[k], tmp, 16), q;
                for (q = 0; q < m2 && nc < 64; q++) strcpy(ct[nc++], tmp[q]);
            }
            d = word_distance(toks, nt, ct, nc);
            mx = nt > nc ? nt : nc;
            {
                double s = mx ? 1.0 - (double)d / mx : 0;
                if (s > bs) {
                    bs = s;
                    best = i;
                }
            }
        }
    }
    /* (level 50: 0.6) */
    {
        double need = 0.35 + 0.5 * g_obj[o->lm].rejlevel / 100.0;
        if (srlog())
            fprintf(stderr, "[sr] heard '%s': %d phrases, best %d (%.2f, need %.2f)\n", h->n ? h->alts[0] : "", cs.n,
                best, bs, need);
        if (best >= 0 && bs >= need) {
            char sp[1024] = "";
            int k;
            size_t l;
            res = new_obj(K_RESULT);
            for (k = 0; k < cs.c[best].nw; k++) {
                l = strlen(sp);
                snprintf(sp + l, sizeof sp - l, "%s%s", l ? " " : "", cs.c[best].w[k]);
            }
            if (res >= 0) {
                CFStringRef s = CFStringCreateWithCString(0, sp, kCFStringEncodingUTF8);
                char mr[1024];
                if (s && CFStringGetCString(s, mr, sizeof mr, kCFStringEncodingMacRoman))
                    g_obj[res].rtext = strdup(mr);
                else
                    g_obj[res].rtext = strdup(sp);
                if (s) CFRelease(s);
                g_obj[res].parse = build(cs.c[best].p);
            }
        } else if (g_obj[o->lm].rejectable && (res = new_obj(K_RESULT)) >= 0) {
            int rw = g_rejected_word(), lm = copy_obj(o->lm);
            g_obj[res].rtext = strdup(rw >= 0 && g_obj[rw].text ? g_obj[rw].text : "???");
            if (lm >= 0 && rw >= 0) {
                add_kid(lm, rw);
                g_obj[res].parse = lm;
            }
        }
    }
    free(cs.c);
    afree();
    if (res < 0) return; /* nothing of the model: no notification, as a noise was not one */
    o->cancel = 0;
    o->continued = 0;
    if (o->notif & 1) { /* kSRNotifyRecognitionBeginning: the client continues or cancels */
        /* (no handler for kAESpeechDetected: nobody to continue) */
        if (notify(c, h->rec, 1, -1, 0) == -1708) o->continued = 1;
        if (o->cancel || !o->listening) {
            release(res);
            return;
        }
        if (!o->continued) {
            if (o->pending >= 0) release(o->pending);
            o->pending = res;
            return;
        }
    }
    send_result(c, h->rec, res);
}

static void send_result(cpu_t *c, int rec, int res) {
    obj_t *o = &g_obj[rec];
    /* (the last few results keep a reference of ours: Apple's SRLanguageModeler, with callbacks, releases a
       result in its callback and reads it afterwards) */
    {
        static int ring[8], at;
        if (ring[at % 8]) release(ring[at % 8] - 1);
        retain(res);
        ring[at % 8] = res + 1;
        at++;
    }
    /* kSRNotifyRecognitionDone: the result is the application's to release */
    if (o->notif & 2)
        notify(c, rec, 2, res, 0);
    else
        release(res);
}

/* On the guest's main thread, from its event loop: delivers what was heard, one after the other. */
void sr_dispatch(cpu_t *c) {
    static int busy;
    heard *h;
    if ((!g_heard_queue && !g_continuous) || busy || !pthread_main_np()) return;
    g_continuous = 0;
    busy = 1;
    /* results the client has continued */
    {
        int i;
        ga_t r3 = ga_of(c->gpr[3]), r4 = ga_of(c->gpr[4]);
        for (i = 0; i < MAXOBJ; i++)
            if (g_obj[i].kind == K_REC && g_obj[i].pending >= 0 && g_obj[i].continued) {
                int res = g_obj[i].pending;
                g_obj[i].pending = -1;
                send_result(c, i, res);
            }
        c->gpr[3] = r3;
        c->gpr[4] = r4;
    }
    for (;;) {
        pthread_mutex_lock(&g_lock);
        h = g_heard_queue;
        if (h) g_heard_queue = h->next;
        pthread_mutex_unlock(&g_lock);
        if (!h) break;
        {
            ga_t r3 = ga_of(c->gpr[3]), r4 = ga_of(c->gpr[4]);
            int i;
            handle_heard(c, h);
            c->gpr[3] = r3;
            c->gpr[4] = r4;
            for (i = 0; i < h->n; i++) free(h->alts[i]);
            free(h);
        }
    }
    busy = 0;
}

/* ---- the API ---- */
#define OBJ(n, var)                                                                                 \
    int var = object_index(R(n));                                                                   \
    if (var < 0) {                                                                                  \
        if (srlog()) fprintf(stderr, "[sr] %s: %08llx is no speech object\n", __func__, (u64)R(n)); \
        R(3) = (u32)kSRNotASpeechObject;                                                            \
        return;                                                                                     \
    }
static int g_sys = -1;
static short g_fbmodes = 1;

static int g_rejected_word(void) {
    if (g_rejword < 0 && (g_rejword = new_obj(K_WORD)) >= 0) g_obj[g_rejword].text = strdup("???");
    return g_rejword;
}

void sr_SROpenRecognitionSystem(cpu_t *c) { /* (SRRecognitionSystem *, OSType) */
    int s;
    if (g_sys >= 0 && g_obj[g_sys].kind == K_SYS) {
        retain(g_sys);
        s = g_sys;
    } else if ((s = g_sys = new_obj(K_SYS)) < 0) {
        R(3) = (u32)-5103;
        return;
    }
    g_rejected_word();
    if (R(3)) stp(R(3), object_token(s));
    if (srlog()) fprintf(stderr, "[sr] recognition system %08x\n", object_token(s));
    R(3) = 0;
}

void sr_SRCloseRecognitionSystem(cpu_t *c) {
    int s = object_index(R(3)), i;
    if (s < 0 || g_obj[s].kind != K_SYS) {
        R(3) = (u32)kSRNotARecSystem;
        return;
    }
    for (i = 0; i < MAXOBJ; i++)
        if (g_obj[i].kind == K_REC && g_obj[i].sys == s) stop_rec(i);
    release(s);
    R(3) = 0;
}

void sr_SRNewRecognizer(cpu_t *c) { /* (system, SRRecognizer *, OSType source) */
    int s = object_index(R(3)), r;
    if (s < 0 || g_obj[s].kind != K_SYS) {
        R(3) = (u32)kSRNotARecSystem;
        return;
    }
    if ((r = new_obj(K_REC)) < 0) {
        R(3) = (u32)-5103;
        return;
    }
    /* kSRNotifyRecognitionDone */
    g_obj[r].sys = s;
    g_obj[r].source = R(5);
    g_obj[r].notif = 2;
    if (R(4)) stp(R(4), object_token(r));
    if (srlog())
        fprintf(stderr, "[sr] recognizer %08x on source '%.4s'\n", object_token(r),
            R(5) ? (char[5]){(char)(R(5) >> 24), (char)(R(5) >> 16), (char)(R(5) >> 8), (char)R(5), 0} : "dflt");
    R(3) = 0;
}

void sr_SRGetSpeechSource(cpu_t *c) {
    OBJ(3, r);
    if (R(4)) st32(R(4), g_obj[r].source);
    R(3) = 0;
}

/* SRStartListening: the native recognizer listens, with the language model's phrases as hints. */
static int start_listening(cpu_t *c, int r) {
    obj_t *o = &g_obj[r];
    cands cs = {0, 0, 0};
    const char *ctx[100];
    int n = 0, i, k;
    void *ctxp;
    if (srh_status() < 0) return kSRNotAvailable;
    add_candidates(o->lm, &cs, 0);
    for (i = 0; i < cs.n && n < 100; i++) {
        char sp[512] = "";
        size_t l;
        int dup = 0;
        for (k = 0; k < cs.c[i].nw; k++) {
            l = strlen(sp);
            snprintf(sp + l, sizeof sp - l, "%s%s", l ? " " : "", cs.c[i].w[k]);
        }
        for (k = 0; k < n; k++)
            if (!strcmp(ctx[k], sp)) dup = 1;
        if (!dup && *sp) ctx[n++] = strdup(sp);
    }
    free(cs.c);
    afree();
    o->gen++;
    ctxp = (void *)(long)(r | (o->gen << 16));
    if (o->source == 'ca22') o->task = o->audio ? srh_file(o->audio, ctx, n, on_heard, ctxp) : 0;
    /* (tests: a file for the microphone) */
    else if (getenv("PPCX_SR_FEED"))
        o->task = srh_file(getenv("PPCX_SR_FEED"), ctx, n, on_heard, ctxp);
    else { /* kSRForegroundOnly (default true): the microphone only while the app is in front */
        prop_t *fg = pfind(o, 'fgon');
        o->task = srh_live(ctx, n, on_heard, ctxp, fg && fg->n && !fg->d[0] ? 0 : sr_gate);
    }
    if (srlog()) fprintf(stderr, "[sr] listening (%d phrases for context): %s\n", n, o->task ? "started" : "failed");
    if (srlog())
        for (i = 0; i < n && i < 12; i++) fprintf(stderr, "[sr]   '%s'\n", ctx[i]);
    for (i = 0; i < n; i++) free((void *)ctx[i]);
    if (!o->task) return o->source == 'ca22' && !o->audio ? kSRBadParameter : kSRNotAvailable;
    o->listening = 1;
    return 0;
}

void sr_SRStartListening(cpu_t *c) {
    OBJ(3, r);
    if (g_obj[r].kind != K_REC) {
        R(3) = (u32)kSRBadParameter;
        return;
    }
    if (g_obj[r].listening) {
        R(3) = (u32)kSRAlreadyListening;
        return;
    }
    if (g_obj[r].lm < 0) {
        R(3) = (u32)kSRNoClientLanguageModel;
        return;
    }
    R(3) = (u32)(s32)start_listening(c, r);
}

void sr_SRStopListening(cpu_t *c) {
    OBJ(3, r);
    if (!g_obj[r].listening) {
        R(3) = (u32)kSRNotListeningState;
        return;
    }
    stop_rec(r);
    R(3) = 0;
}

void sr_SRSetLanguageModel(cpu_t *c) {
    OBJ(3, r);
    OBJ(4, lm);
    if (g_obj[r].kind != K_REC || g_obj[lm].kind != K_LM) {
        R(3) = (u32)kSRBadParameter;
        return;
    }
    retain(lm);
    if (g_obj[r].lm >= 0) release(g_obj[r].lm);
    g_obj[r].lm = lm;
    R(3) = 0;
}

void sr_SRGetLanguageModel(cpu_t *c) {
    OBJ(3, r);
    if (g_obj[r].lm < 0) {
        R(3) = (u32)kSRNoClientLanguageModel;
        return;
    }
    retain(g_obj[r].lm);
    if (R(4)) stp(R(4), object_token(g_obj[r].lm));
    R(3) = 0;
}

void sr_SRContinueRecognition(cpu_t *c) {
    OBJ(3, r);
    g_obj[r].continued = 1;
    /* (the result goes out at the next event pull) */
    if (g_obj[r].pending >= 0) {
        g_continuous = 1;
        cgs_ev_wake();
    }
    R(3) = 0;
}

void sr_SRCancelRecognition(cpu_t *c) {
    OBJ(3, r);
    g_obj[r].cancel = 1;
    if (g_obj[r].pending >= 0) {
        release(g_obj[r].pending);
        g_obj[r].pending = -1;
    }
    R(3) = 0;
}

void sr_SRIdle(cpu_t *c) {
    sr_dispatch(c);
    R(3) = 0;
}

void sr_SRNewLanguageModel(cpu_t *c) { /* (system, SRLanguageModel *, name, len) */
    int lm = new_obj(K_LM);
    if (lm < 0) {
        R(3) = (u32)-5103;
        return;
    }
    g_obj[lm].text = gtext(ga_of(R(5)), (s32)R(6));
    if (R(4)) stp(R(4), object_token(lm));
    R(3) = 0;
}

void sr_SRNewPath(cpu_t *c) {
    int p = new_obj(K_PATH);
    if (p < 0) {
        R(3) = (u32)-5103;
        return;
    }
    if (R(4)) stp(R(4), object_token(p));
    R(3) = 0;
}

void sr_SRNewPhrase(cpu_t *c) {
    char *t = gtext(ga_of(R(5)), (s32)R(6));
    int p = new_phrase(t, 0);
    free(t);
    if (p < 0) {
        R(3) = (u32)-5103;
        return;
    }
    if (R(4)) stp(R(4), object_token(p));
    R(3) = 0;
}

void sr_SRNewWord(cpu_t *c) {
    int w = new_obj(K_WORD);
    if (w < 0) {
        R(3) = (u32)-5103;
        return;
    }
    g_obj[w].text = gtext(ga_of(R(5)), (s32)R(6));
    if (R(4)) stp(R(4), object_token(w));
    R(3) = 0;
}

void sr_SRAddText(cpu_t *c) { /* (base, text, len, refcon) */
    OBJ(3, b);
    char *t = gtext(ga_of(R(4)), (s32)R(5));
    if (g_obj[b].kind == K_LM || g_obj[b].kind == K_PATH) {
        int p = new_phrase(t, ga_of(R(6)));
        if (p >= 0) {
            add_kid(b, p);
            release(p);
        }
    } else if (g_obj[b].kind == K_PHRASE)
        add_words(b, t);
    else {
        free(t);
        R(3) = (u32)kSRCantAdd;
        return;
    }
    free(t);
    R(3) = 0;
}

void sr_SRAddLanguageObject(cpu_t *c) {
    OBJ(3, b);
    OBJ(4, a);
    if (g_obj[b].kind == K_WORD || g_obj[b].kind > K_WORD || g_obj[a].kind < K_LM || g_obj[a].kind > K_WORD ||
        (g_obj[b].kind == K_PHRASE && g_obj[a].kind != K_WORD)) {
        R(3) = (u32)kSRCantAdd;
        return;
    }
    add_kid(b, a);
    R(3) = 0;
}

void sr_SRRemoveLanguageObject(cpu_t *c) {
    OBJ(3, b);
    OBJ(4, a);
    int k;
    for (k = 0; k < g_obj[b].nkids; k++)
        if (g_obj[b].kids[k] == a) {
            memmove(&g_obj[b].kids[k], &g_obj[b].kids[k + 1], sizeof(int) * (size_t)(g_obj[b].nkids - k - 1));
            g_obj[b].nkids--;
            release(a);
            R(3) = 0;
            return;
        }
    R(3) = (u32)kSRSubItemNotFound;
}

static int container(int i) {
    int k = g_obj[i].kind;
    return k == K_LM || k == K_PATH || k == K_PHRASE;
}

void sr_SRCountItems(cpu_t *c) {
    OBJ(3, b);
    if (!container(b)) {
        R(3) = (u32)kSRHasNoSubItems;
        return;
    }
    if (R(4)) stl(R(4), (u32)g_obj[b].nkids);
    R(3) = 0;
}

void sr_SRGetIndexedItem(cpu_t *c) { /* (container, SRSpeechObject *, index from 0) */
    OBJ(3, b);
    s32 i = (s32)R(5);
    if (!container(b)) {
        R(3) = (u32)kSRHasNoSubItems;
        return;
    }
    /* kSRParamOutOfRange, as 10.6 */
    if (i < 0 || i >= g_obj[b].nkids) {
        R(3) = (u32)-5106;
        return;
    }
    retain(g_obj[b].kids[i]);
    if (R(4)) stp(R(4), object_token(g_obj[b].kids[i]));
    R(3) = 0;
}

void sr_SRSetIndexedItem(cpu_t *c) {
    OBJ(3, b);
    OBJ(4, a);
    s32 i = (s32)R(5);
    if (!container(b)) {
        R(3) = (u32)kSRHasNoSubItems;
        return;
    }
    /* kSRParamOutOfRange, as 10.6 */
    if (i < 0 || i >= g_obj[b].nkids) {
        R(3) = (u32)-5106;
        return;
    }
    retain(a);
    release(g_obj[b].kids[i]);
    g_obj[b].kids[i] = a;
    R(3) = 0;
}

void sr_SRRemoveIndexedItem(cpu_t *c) {
    OBJ(3, b);
    s32 i = (s32)R(4);
    int a;
    if (!container(b)) {
        R(3) = (u32)kSRHasNoSubItems;
        return;
    }
    /* kSRParamOutOfRange, as 10.6 */
    if (i < 0 || i >= g_obj[b].nkids) {
        R(3) = (u32)-5106;
        return;
    }
    a = g_obj[b].kids[i];
    memmove(&g_obj[b].kids[i], &g_obj[b].kids[i + 1], sizeof(int) * (size_t)(g_obj[b].nkids - i - 1));
    g_obj[b].nkids--;
    release(a);
    R(3) = 0;
}

void sr_SREmptyLanguageObject(cpu_t *c) {
    OBJ(3, b);
    int k;
    for (k = 0; k < g_obj[b].nkids; k++) release(g_obj[b].kids[k]);
    g_obj[b].nkids = 0;
    R(3) = 0;
}

void sr_SRChangeLanguageObject(cpu_t *c) {
    OBJ(3, b);
    char *t = gtext(ga_of(R(4)), (s32)R(5));
    int k;
    if (g_obj[b].kind == K_PHRASE) {
        for (k = 0; k < g_obj[b].nkids; k++) release(g_obj[b].kids[k]);
        g_obj[b].nkids = 0;
        add_words(b, t);
        free(t);
    } else {
        free(g_obj[b].text);
        g_obj[b].text = t;
    }
    R(3) = 0;
}

void sr_SRGetReference(cpu_t *c) {
    OBJ(3, b);
    retain(b);
    if (R(4)) stp(R(4), object_token(b));
    R(3) = 0;
}

void sr_SRReleaseObject(cpu_t *c) {
    OBJ(3, b);
    release(b);
    R(3) = 0;
}

/* ---- properties ---- */
static prop_t *pfind(obj_t *o, u32 sel) {
    int k;
    for (k = 0; k < o->nprops; k++)
        if (o->props[k].sel == sel) return &o->props[k];
    return 0;
}

static void pstore(obj_t *o, u32 sel, ga_t ga, ga_t n) {
    prop_t *p = pfind(o, sel);
    if (n > 4096) n = 4096;
    if (!p) {
        o->props = realloc(o->props, sizeof(prop_t) * (size_t)(o->nprops + 1));
        p = &o->props[o->nprops++];
        p->sel = sel;
        p->d = 0;
    }
    free(p->d);
    p->d = malloc(n ? n : 1);
    p->n = n;
    if (n) mem_copyin(p->d, ga, n);
}

static char *guest_url_path(cpu_t *c, ga_t url) { /* a guest CFURLRef's file path */
    static u32 f;
    u32 m = guest_scratch_mark(), b = guest_scratch(1024);
    ga_t a[4];
    char *r = 0;
    if (!f) f = guest_sym("CoreFoundation", "_CFURLGetFileSystemRepresentation");
    a[0] = url;
    a[1] = 1;
    a[2] = b;
    a[3] = 1024;
    if (f && url && (guest_call(c, f, 4, a) & 0xff)) {
        r = malloc(1025);
        mem_copyin(r, b, 1024);
        r[1024] = 0;
    }
    guest_scratch_release(m);
    return r;
}

static char *guest_fsspec_path(cpu_t *c, ga_t spec) {
    static u32 f1, f2;
    u32 m = guest_scratch_mark(), ref = guest_scratch(80), b = guest_scratch(1024);
    ga_t a[3];
    char *r = 0;
    if (!f1) {
        f1 = guest_sym("CarbonCore", "_FSpMakeFSRef");
        f2 = guest_sym("CarbonCore", "_FSRefMakePath");
    }
    a[0] = spec;
    a[1] = ref;
    if (f1 && f2 && !(s16)guest_call(c, f1, 2, a)) {
        a[0] = ref;
        a[1] = b;
        a[2] = 1024;
        if (!(s16)guest_call(c, f2, 3, a)) {
            r = malloc(1025);
            mem_copyin(r, b, 1024);
            r[1024] = 0;
        }
    }
    guest_scratch_release(m);
    return r;
}

/* SRSetProperty(object, selector, const void *property, Size length) */
void sr_SRSetProperty(cpu_t *c) {
    u32 sel = R(4);
    ga_t pa = ga_of(R(5)), n = (ga_t)R(6);
    int i;
    obj_t *o;
    if ((i = object_index(R(3))) < 0) {
        R(3) = (u32)kSRNotASpeechObject;
        return;
    }
    o = &g_obj[i];
    if (srlog())
        fprintf(stderr, "[sr] set %08llx '%c%c%c%c' (%llu bytes)\n", (u64)R(3), (char)(sel >> 24), (char)(sel >> 16),
            (char)(sel >> 8), (char)sel, (u64)n);
    if (!pa && n) {
        R(3) = (u32)kSRBadParameter;
        return;
    }
    switch (sel) {
    case 'refc': o->refcon = ldp(pa); break;
    case 'optl': o->optional = ld8(pa) != 0; break;
    case 'enbl': o->enabled = ld8(pa) != 0; break;
    case 'rptb': o->repeatable = ld8(pa) != 0; break;
    case 'rjbl': o->rejectable = ld8(pa) != 0; break;
    case 'rjct': o->rejlevel = ld16(pa); break;
    case 'spel':
        if (o->kind == K_WORD || o->kind == K_LM) {
            free(o->text);
            o->text = gtext(pa, (s32)n);
        } else {
            R(3) = (u32)kSRCantSetProperty;
            return;
        }
        break;
    case 'lmtp': R(3) = (u32)kSRCantSetProperty; return;
    case 'noti': o->notif = ld32(pa); break;
    case 'call':
        o->cb_upp = ldp(pa);
        o->cb_ref = ldp(pa + WSZ);
        break;
    case 'fbwn': g_fbmodes = (short)ld16(pa); break;
    case 'aurl':
        free(o->audio);
        o->audio = guest_url_path(c, ldp(pa));
        if (srlog()) fprintf(stderr, "[sr] audio file %s\n", o->audio ? o->audio : "(none)");
        break;
    case 'aurd':
        free(o->audio);
        o->audio = guest_fsspec_path(c, ldp(pa));
        if (srlog()) fprintf(stderr, "[sr] audio file %s\n", o->audio ? o->audio : "(none)");
        break;
    case 'volu':
    case 'stat': R(3) = (u32)kSRCantSetProperty; return;
    default: break;
    }
    pstore(o, sel, pa, n);
    R(3) = 0;
}

/* SRGetProperty(object, selector, void *property, Size *length) */
static void put_bytes(cpu_t *c, const void *d, ga_t n) {
    ga_t pa = ga_of(R(5)), lp = ga_of(R(6)), have = lp ? ga_of(ldl(lp)) : n;
    if (lp) stl(lp, n);
    /* (10.6: nothing, length 0) */
    if (have < n) {
        if (lp) stl(lp, 0);
        R(3) = (u32)kSRBufferTooSmall;
        return;
    }
    if (pa && n) mem_copyout(pa, d, n);
    R(3) = 0;
}

static void put_u32(cpu_t *c, u32 v) {
    u8 b[4] = {(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v};
    put_bytes(c, b, 4);
}

static void put_ref(cpu_t *c, ga_t v) {
    if (WSZ == 8) {
        u8 b[8];
        u64 w = __builtin_bswap64((u64)g2r(v));
        memcpy(b, &w, 8);
        put_bytes(c, b, 8);
    } else
        put_u32(c, v);
}

static void put_u16(cpu_t *c, u32 v) {
    u8 b[2] = {(u8)(v >> 8), (u8)v};
    put_bytes(c, b, 2);
}

static void put_bool(cpu_t *c, int v) {
    u8 b = v ? 1 : 0;
    put_bytes(c, &b, 1);
}

/* SRGetProperty(object, selector, result, &size). */
void sr_SRGetProperty(cpu_t *c) {
    u32 sel = R(4);
    int i;
    obj_t *o;
    prop_t *p;
    if ((i = object_index(R(3))) < 0) {
        if (srlog())
            fprintf(stderr, "[sr] get '%.4s': %08llx is no speech object\n",
                (char[5]){(char)(sel >> 24), (char)(sel >> 16), (char)(sel >> 8), (char)sel, 0}, (u64)R(3));
        R(3) = (u32)kSRNotASpeechObject;
        return;
    }
    o = &g_obj[i];
    switch (sel) {
    case 'spel': {
        char sp[2048];
        if (o->kind < K_LM) break;
        spelling(i, sp, sizeof sp);
        put_bytes(c, sp, ga_of(strlen(sp)));
        return;
    }
    case 'lmtp':
        if (o->kind >= K_LM && o->kind <= K_WORD) {
            put_u32(c, g_kind_type[o->kind]);
            return;
        }
        break;
    case 'refc': put_ref(c, o->refcon); return;
    case 'optl': put_bool(c, o->optional); return;
    case 'enbl': put_bool(c, o->enabled); return;
    case 'rptb': put_bool(c, o->repeatable); return;
    case 'rjbl': put_bool(c, o->rejectable); return;
    case 'rjct': put_u16(c, o->rejlevel); return;
    case 'noti':
        if (o->kind == K_REC) {
            put_u32(c, o->notif);
            return;
        }
        break;
    /* kSRIdleRecognizer, kSRSearchInProgress, kSRSearchWaitForAllClients */
    case 'stat':
        if (o->kind == K_REC) {
            put_u32(c, !o->listening ? 1 : o->pending >= 0 ? 2 | 4 : 2);
            return;
        }
        break;
    case 'volu':
        if (o->kind == K_REC) {
            put_u16(c, 0);
            return;
        }
        break;
    case 'fbwn': put_u16(c, (u32)(u16)g_fbmodes); return;
    case 'rejq': {
        int w = g_rejected_word();
        if (w < 0) break;
        retain(w);
        put_ref(c, object_token(w));
        return;
    }
    case 'TEXT':
        if (o->kind == K_RESULT) {
            put_bytes(c, o->rtext ? o->rtext : "", o->rtext ? ga_of(strlen(o->rtext)) : 0);
            return;
        }
        break;
    case 'lmfm':
        if (o->kind == K_RESULT && o->parse >= 0) {
            retain(o->parse);
            put_ref(c, object_token(o->parse));
            return;
        }
        break;
    case 'lmph':
    case 'lmpt':
        if (o->kind == K_RESULT) {
            int n = new_obj(sel == 'lmph' ? K_PHRASE : K_PATH);
            if (n < 0) break;
            add_words(n, o->rtext ? o->rtext : "");
            put_ref(c, object_token(n));
            return;
        }
        break;
    }
    if ((p = pfind(o, sel))) {
        put_bytes(c, p->d, p->n);
        return;
    }
    /* default true */
    {
        static const u32 btrue[] = {'fgon', 'txfb', 'dfbr', 'caso', 'clup', 0};
        int k;
        for (k = 0; btrue[k]; k++)
            if (btrue[k] == sel) {
                put_bool(c, 1);
                return;
            }
        if (sel == 'blbg' || sel == 'blmd') {
            put_bool(c, 0);
            return;
        }
    }
    R(3) = (u32)kSRCantGetProperty;
}

/* ---- language objects to and from handles and files: 10.6's format ('fllm', read from SRPutLanguageObjectIntoHandle
   on the Snow Leopard Mac, big-endian there too). A 16-byte header: total size, 'fllm', 0x300, 0. Each object:
   its type, refcon, the length of an extra block, a word (0x10000 for words and phrases, | 0x80000 when disabled),
   a zero word, the extra block (10.6 adds one of 24 bytes, with the rejection level, once that property has been
   asked for; we write none and skip it on reading - 10.6's reader drops it too: levels read back are 0), flags
   (2, | 4 rejectable, 0x10 optional, 0x20 repeatable), its number of children and the children; then a word's
   spelling (length, bytes padded to 4) or a model's name (length, a zero word, bytes padded to 4). ---- */
static void wr32(u8 **b, u32 *n, u32 *cap, u32 v) {
    if (*n + 4 > *cap) {
        *cap = (*n + 4) * 2;
        *b = realloc(*b, *cap);
    }
    (*b)[*n] = (u8)(v >> 24);
    (*b)[*n + 1] = (u8)(v >> 16);
    (*b)[*n + 2] = (u8)(v >> 8);
    (*b)[*n + 3] = (u8)v;
    *n += 4;
}

static void wrtext(u8 **b, u32 *n, u32 *cap, const char *t) {
    u32 l = t ? (u32)strlen(t) : 0, pad = (l + 3) & ~3u;
    if (*n + pad > *cap) {
        *cap = (*n + pad) * 2 + 4;
        *b = realloc(*b, *cap);
    }
    memset(*b + *n, 0, pad);
    if (l) memcpy(*b + *n, t, l);
    *n += pad;
}

static void serialize_object(int i, u8 **b, u32 *n, u32 *cap) {
    obj_t *o = &g_obj[i];
    int k;
    wr32(b, n, cap, g_kind_type[o->kind]);
    wr32(b, n, cap, o->refcon);
    wr32(b, n, cap, 0);
    wr32(b, n, cap, (o->kind == K_WORD || o->kind == K_PHRASE ? 0x10000u : 0) | (o->enabled ? 0 : 0x80000u));
    wr32(b, n, cap, 0);
    wr32(b, n, cap, 2u | (o->rejectable ? 4u : 0) | (o->optional ? 0x10u : 0) | (o->repeatable ? 0x20u : 0));
    wr32(b, n, cap, o->kind == K_WORD ? 0 : (u32)o->nkids);
    if (o->kind != K_WORD)
        for (k = 0; k < o->nkids; k++) serialize_object(o->kids[k], b, n, cap);
    if (o->kind == K_WORD) {
        wr32(b, n, cap, o->text ? (u32)strlen(o->text) : 0);
        wrtext(b, n, cap, o->text);
    }
    if (o->kind == K_LM) {
        wr32(b, n, cap, o->text ? (u32)strlen(o->text) : 0);
        wr32(b, n, cap, 0);
        wrtext(b, n, cap, o->text);
    }
}

static u8 *serialize(int o, u32 *len) {
    u8 *b = malloc(64);
    u32 n = 0, cap = 64;
    wr32(&b, &n, &cap, 0);
    wr32(&b, &n, &cap, 'fllm');
    wr32(&b, &n, &cap, 0x300);
    wr32(&b, &n, &cap, 0);
    serialize_object(o, &b, &n, &cap);
    b[0] = (u8)(n >> 24);
    b[1] = (u8)(n >> 16);
    b[2] = (u8)(n >> 8);
    b[3] = (u8)n;
    *len = n;
    return b;
}

static u32 rd32(const u8 *p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/* Reads a language object, with those inside it, from the format in which SRPutLanguageObjectIntoHandle and speech
   resources keep them; *at moves behind it. The object's number, or -1. */
static int parse_object(const u8 *b, u32 n, u32 *at, int depth) {
    u32 type, refcon, extra, w2, flags, cnt, k;
    int o, kind;
    if (depth > 32 || *at + 20 > n) return -1;
    type = rd32(b + *at);
    refcon = rd32(b + *at + 4);
    extra = rd32(b + *at + 8);
    w2 = rd32(b + *at + 12);
    if (extra > 4096 || *at + 28 + extra > n) return -1;
    *at += extra; /* (the extra block, between the zero word and the flags) */
    flags = rd32(b + *at + 20);
    cnt = rd32(b + *at + 24);
    kind = type == 'lmob' ? K_LM : type == 'path' ? K_PATH : type == 'phra' ? K_PHRASE : type == 'word' ? K_WORD : 0;
    if (!kind || cnt > 100000) return -1;
    if ((o = new_obj(kind)) < 0) return -1;
    g_obj[o].refcon = refcon;
    g_obj[o].enabled = !(w2 & 0x80000);
    g_obj[o].rejectable = (flags & 4) != 0;
    g_obj[o].repeatable = (flags & 0x20) != 0;
    g_obj[o].optional = (flags & 0x10) != 0;
    g_obj[o].rejlevel = 0;
    *at += 28;
    if (kind != K_WORD)
        for (k = 0; k < cnt; k++) {
            int ch = parse_object(b, n, at, depth + 1);
            if (ch < 0) {
                release(o);
                return -1;
            }
            add_kid(o, ch);
            release(ch);
        }
    if (kind == K_WORD || kind == K_LM) {
        u32 l, skip = kind == K_LM ? 8 : 4;
        if (*at + skip > n) {
            release(o);
            return -1;
        }
        l = rd32(b + *at);
        *at += skip;
        if (l > 4096 || *at + l > n) {
            release(o);
            return -1;
        }
        g_obj[o].text = strndup((const char *)b + *at, l);
        *at += (l + 3) & ~3u;
    }
    return o;
}

static int parse_lm(const u8 *b, u32 n) {
    u32 at = 16;
    if (n < 16 || rd32(b + 4) != 'fllm') return -1;
    if (rd32(b) < n) n = rd32(b);
    return parse_object(b, n, &at, 0);
}

void sr_SRPutLanguageObjectIntoHandle(cpu_t *c) { /* (object, Handle) */
    OBJ(3, o);
    u32 n;
    u8 *b = serialize(o, &n);
    static u32 fset;
    ga_t a[2], h = ga_of(R(4));
    if (!fset) fset = guest_sym("CarbonCore", "_SetHandleSize");
    a[0] = h;
    a[1] = gint(n);
    if (!h || !fset || (guest_call(c, fset, 2, a), !ldp(h))) {
        free(b);
        R(3) = (u32)-108;
        return;
    }
    mem_copyout(ldp(h), b, n);
    free(b);
    R(3) = 0;
}

void sr_SRNewLanguageObjectFromHandle(cpu_t *c) { /* (system, SRLanguageObject *, Handle) */
    static u32 fsz;
    ga_t h = ga_of(R(5)), a[1];
    u32 n;
    u8 *b;
    int o;
    if (!fsz) fsz = guest_sym("CarbonCore", "_GetHandleSize");
    if (!h || !fsz || !ldp(h)) {
        R(3) = (u32)kSRBadParameter;
        return;
    }
    a[0] = h;
    n = guest_call(c, fsz, 1, a);
    b = malloc(n ? n : 1);
    if (n) mem_copyin(b, ldp(h), n);
    o = parse_lm(b, n);
    free(b);
    if (o < 0) {
        R(3) = (u32)kSRCantReadLanguageObject;
        return;
    }
    if (R(4)) stp(R(4), object_token(o));
    R(3) = 0;
}

/* data files: at the file's current mark, through the guest File Manager (FSRead / FSWrite on the refnum) */
static int guest_file_io(cpu_t *c, int wr, s16 ref, ga_t ga, u32 n) {
    static u32 frd, fwr;
    u32 m = guest_scratch_mark(), cp = guest_scratch(WSZ);
    ga_t a[3];
    int e;
    if (!frd) {
        frd = guest_sym("CarbonCore", "_FSRead");
        fwr = guest_sym("CarbonCore", "_FSWrite");
    }
    stl(cp, n);
    a[0] = (u32)(s32)ref;
    a[1] = cp;
    a[2] = ga;
    e = (wr ? fwr : frd) ? (s16)guest_call(c, wr ? fwr : frd, 3, a) : -50;
    if (!e && (u32)ldl(cp) != n) e = -39;
    guest_scratch_release(m);
    return e;
}

void sr_SRPutLanguageObjectIntoDataFile(cpu_t *c) { /* (object, short fRefNum) */
    OBJ(3, o);
    u32 n;
    ga_t g;
    u8 *b = serialize(o, &n);
    int e;
    if (!(g = mem_alloc(0, n, MEM_ANYWHERE))) {
        free(b);
        R(3) = (u32)-108;
        return;
    }
    mem_copyout(g, b, n);
    free(b);
    /* (from the start, as 10.6) */
    {
        static u32 fpos;
        ga_t a[3];
        if (!fpos) fpos = guest_sym("CarbonCore", "_SetFPos");
        if (fpos) {
            a[0] = (u32)(s32)(s16)R(4);
            a[1] = 1 /* fsFromStart */;
            a[2] = 0;
            guest_call(c, fpos, 3, a);
        }
    }
    e = guest_file_io(c, 1, (s16)R(4), g, n);
    mem_free(g, n);
    R(3) = (u32)(s32)e;
}

void sr_SRNewLanguageObjectFromDataFile(cpu_t *c) { /* (system, SRLanguageObject *, short fRefNum) */
    u32 g = (u32)mem_alloc(0, 4096, MEM_LOW), n;
    int e, o = -1;
    u8 *b = 0;
    if (!g) {
        R(3) = (u32)-108;
        return;
    }
    if (!(e = guest_file_io(c, 0, (s16)R(5), g, 16)) && ld32(g + 4) == 'fllm' && (n = ld32(g)) >= 16 &&
        n < (16u << 20)) {
        ga_t g2 = mem_alloc(0, n, MEM_ANYWHERE);
        if (g2) {
            mem_copyout(g2, GPTR(g), 16);
            if (!(e = guest_file_io(c, 0, (s16)R(5), g2 + 16, n - 16))) {
                b = malloc(n);
                mem_copyin(b, g2, n);
                o = parse_lm(b, n);
                free(b);
            }
            mem_free(g2, n);
        }
    }
    mem_free(g, 4096);
    if (o < 0) {
        R(3) = (u32)kSRCantReadLanguageObject;
        return;
    }
    if (R(4)) stp(R(4), object_token(o));
    R(3) = 0;
}

/* ---- feedback and speaking ---- */
static void speak(cpu_t *c, ga_t ga, s32 n) {
    char *t = gtext(ga, n), *u = utf8_of(t);
    srh_speak(u);
    free(t);
    free(u);
}

void sr_SRDrawText(cpu_t *c) {
    R(3) = 0;
}

void sr_SRDrawRecognizedText(cpu_t *c) {
    R(3) = 0;
}

void sr_SRSpeakText(cpu_t *c) {
    speak(c, ga_of(R(4)), (s32)R(5));
    R(3) = 0;
}

void sr_SRSpeakAndDrawText(cpu_t *c) {
    speak(c, ga_of(R(4)), (s32)R(5));
    R(3) = 0;
}

void sr_SRSpeakAndDrawCFString(cpu_t *c) { /* (recognizer, CFStringRef, CFDictionaryRef) */
    CFStringRef guest_cfstring_native(cpu_t *, ga_t);
    CFStringRef s = R(4) ? guest_cfstring_native(c, ga_of(R(4))) : 0;
    char u[2048];
    if (s && CFStringGetCString(s, u, sizeof u, kCFStringEncodingUTF8)) srh_speak(u);
    if (s) CFRelease(s);
    R(3) = 0;
}

void sr_SRStopSpeech(cpu_t *c) {
    srh_stop_speech();
    R(3) = 0;
}

void sr_SRSpeechBusy(cpu_t *c) {
    R(3) = (u32)srh_speaking();
}

void sr_SRProcessBegin(cpu_t *c) {
    R(3) = 0;
}

void sr_SRProcessEnd(cpu_t *c) {
    R(3) = 0;
}
