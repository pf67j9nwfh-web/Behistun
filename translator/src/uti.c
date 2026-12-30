/* uti.c - Uniform Type Identifiers the app declares itself.

   The guest's LaunchServices database never registered the PowerPC app being run (today's Launch
   Services does not register PowerPC apps, and the guest's database is not told of them), so the types
   in the app's own Info.plist (UTExportedTypeDeclarations, UTImportedTypeDeclarations) were unknown:
   iWeb asked UTTypeCopyPreferredTagWithClass(com.apple.iWeb.sites2, public.filename-extension), got
   NULL, stopped with "Assertion failure: Method: domainFilenameExtension" and showed no window.
   When the guest's answer is empty (NULL, a dynamic dyn.* identifier, false), it is taken from those
   declarations instead. PPCX_NO_UTIFALLBACK=1 turns it off; PPCX_UTITRACE=1 logs. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>

CFDictionaryRef appkit_guest_info(char *contents, size_t n);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);
ga_t guest_cf_bool(int v);

int uti_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_NO_UTIFALLBACK") ? 0 : 1;
    return v;
}

static int uti_trace_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("PPCX_UTITRACE") ? 1 : 0;
    return v;
}

static CFArrayRef declared_types(void) {
    static CFMutableArrayRef all;
    static int done;
    CFDictionaryRef gi;
    int k;
    if (done) return all;
    done = 1;
    if (!(gi = appkit_guest_info(0, 0))) return 0;
    all = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    {
        CFStringRef keys[2] = {CFSTR("UTExportedTypeDeclarations"), CFSTR("UTImportedTypeDeclarations")};
        for (k = 0; k < 2; k++) {
            CFTypeRef v = CFDictionaryGetValue(gi, keys[k]);
            if (v && CFGetTypeID(v) == CFArrayGetTypeID())
                CFArrayAppendArray(all, (CFArrayRef)v, CFRangeMake(0, CFArrayGetCount((CFArrayRef)v)));
        }
    }
    CFRelease(gi);
    if (uti_trace_on())
        fprintf(stderr, "[uti] %ld type declaration(s) in the app's Info.plist\n", (long)CFArrayGetCount(all));
    if (!CFArrayGetCount(all)) {
        CFRelease(all);
        all = 0;
    }
    return all;
}

static CFDictionaryRef declaration_of(CFStringRef uti) {
    CFArrayRef a = declared_types();
    CFIndex i;
    if (!a || !uti) return 0;
    for (i = 0; i < CFArrayGetCount(a); i++) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(a, i);
        CFTypeRef id;
        if (CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
        id = CFDictionaryGetValue(d, CFSTR("UTTypeIdentifier"));
        if (id && CFGetTypeID(id) == CFStringGetTypeID() &&
            CFStringCompare((CFStringRef)id, uti, kCFCompareCaseInsensitive) == 0)
            return d;
    }
    return 0;
}

static CFArrayRef tags_of(CFDictionaryRef d, CFStringRef cls) { /* retained */
    CFDictionaryRef spec = d ? (CFDictionaryRef)CFDictionaryGetValue(d, CFSTR("UTTypeTagSpecification")) : 0;
    CFTypeRef v = (spec && cls && CFGetTypeID(spec) == CFDictionaryGetTypeID()) ? CFDictionaryGetValue(spec, cls) : 0;
    if (!v) return 0;
    if (CFGetTypeID(v) == CFArrayGetTypeID()) return (CFArrayRef)CFRetain(v);
    if (CFGetTypeID(v) == CFStringGetTypeID()) return CFArrayCreate(0, &v, 1, &kCFTypeArrayCallBacks);
    return 0;
}

static CFMutableArrayRef ids_for_tag(CFStringRef cls, CFStringRef tag) { /* retained, maybe empty */
    CFArrayRef a = declared_types();
    CFIndex i, j;
    CFMutableArrayRef out = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
    for (i = 0; a && cls && tag && i < CFArrayGetCount(a); i++) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(a, i);
        CFArrayRef t;
        CFTypeRef id;
        if (CFGetTypeID(d) != CFDictionaryGetTypeID() || !(t = tags_of(d, cls))) continue;
        id = CFDictionaryGetValue(d, CFSTR("UTTypeIdentifier"));
        for (j = 0; j < CFArrayGetCount(t); j++) {
            CFTypeRef x = CFArrayGetValueAtIndex(t, j);
            if (id && CFGetTypeID(x) == CFStringGetTypeID() &&
                CFStringCompare((CFStringRef)x, tag, kCFCompareCaseInsensitive) == 0) {
                CFArrayAppendValue(out, id);
                break;
            }
        }
        CFRelease(t);
    }
    return out;
}

/* The app registered with the guest's Launch Services (LSRegisterURL), once, at its first type question:
   its document types and declarations then answer everywhere the guest looks (GarageBand's new project was
   named "My Song.com.apple.garageband.project" - NSDocumentController found no extension for the type - and
   then "could not be handled because GarageBand cannot open files of this type"). PPCX_LSREGISTER=1: try it. */
ga_t guest_cf_str(cpu_t *c, const char *s);

/* PPCX_LSREGISTER (experiment): registers the running app with the guest's Launch Services. */
static void ls_register_self(cpu_t *c) {
    static int done;
    char contents[1100], *p;
    CFDictionaryRef gi;
    u32 f1, f2, f3;
    ga_t s, u, a[4];
    u32 i;
    reg_t r[8];
    if (done) return;
    done = 1;
    /* (not yet working: _LSFindOrRegisterBundleNode answers -10822, kLSServerCommunicationErr) */
    if (!getenv("PPCX_LSREGISTER") || !(gi = appkit_guest_info(contents, sizeof contents))) return;
    CFRelease(gi);
    if ((p = strrstr(contents, ".app/Contents")))
        p[4] = 0;
    else
        return;
    f1 = guest_sym("CoreFoundation", "_CFURLCreateWithFileSystemPath");
    f2 = guest_sym("LaunchServices", "_LSRegisterURL");
    f3 = guest_sym("CoreFoundation", "_CFRelease");
    if (!f1 || !f2 || !f3) return;
    for (i = 0; i < 8; i++) r[i] = c->gpr[3 + i];
    if ((s = guest_cf_str(c, contents))) {
        a[0] = 0;
        a[1] = s;
        a[2] = 0 /* kCFURLPOSIXPathStyle */;
        a[3] = 1;
        if ((u = guest_call(c, f1, 4, a))) {
            /* Launch Services is local here (guest.c sc_fix_create: no server), so LSRegisterURL (a server
               request) fails with -10822: register into this process's own database as _LSRegisterSelf does
               (_LSContextInit, _LSFindOrRegisterBundleNode with its flags 0x24, _LSContextDestroy) */
            u32 fn = guest_sym("LaunchServices", "_FSNodeCreateWithURL"),
                ci = guest_sym("LaunchServices", "__LSContextInit"),
                fr = guest_sym("LaunchServices", "__LSFindOrRegisterBundleNode"),
                cd = guest_sym("LaunchServices", "__LSContextDestroy"), rr = guest_sym("CarbonCore", "_CSRefRelease");
            u32 e = 1, m = guest_scratch_mark(), sc = guest_scratch(128);
            memset(GPTR(sc), 0, 128);
            if (fn && ci && fr && cd) {
                /* node at sc */
                a[0] = u;
                a[1] = 0;
                a[2] = 0;
                a[3] = sc;
                e = guest_call(c, fn, 4, a);
                if (uti_trace_on())
                    fprintf(stderr, "[uti] FSNodeCreateWithURL -> %d node %08x\n", (int)(s32)e, ld32(sc));
                if (!e && ld32(sc)) {
                    a[0] = sc + 16; /* the context at sc+16 */
                    e = guest_call(c, ci, 1, a);
                    if (uti_trace_on()) fprintf(stderr, "[uti] _LSContextInit -> %d\n", (int)(s32)e);
                    if (!e) {
                        ga_t b[6];
                        b[0] = sc + 16;
                        b[1] = ld32(sc);
                        b[2] = 0x24;
                        b[3] = 0;
                        b[4] = sc + 8;
                        b[5] = sc + 12;
                        e = guest_call(c, fr, 6, b);
                        a[0] = sc + 16;
                        guest_call(c, cd, 1, a);
                    }
                    if (rr) {
                        a[0] = ld32(sc);
                        guest_call(c, rr, 1, a);
                    }
                }
            } else {
                a[0] = u;
                a[1] = 0;
                e = guest_call(c, f2, 2, a);
            }
            guest_scratch_release(m);
            if (uti_trace_on())
                fprintf(stderr, "[uti] %s registered with the guest's Launch Services -> %d\n", contents, (int)(s32)e);
            a[0] = u;
            guest_call(c, f3, 1, a);
        }
        a[0] = s;
        guest_call(c, f3, 1, a);
    }
    for (i = 0; i < 8; i++) c->gpr[3 + i] = r[i];
}

/* the arguments at entry, for the return hooks (the functions call one another: one slot each) */
static __thread ga_t t_entry_args[8][2];
#define ENTRY(k)                        \
    static void uti_fix##k(cpu_t *c) {  \
        ls_register_self(c);            \
        t_entry_args[k][0] = c->gpr[3]; \
        t_entry_args[k][1] = c->gpr[4]; \
    }

ENTRY(0)
ENTRY(1)
ENTRY(2)
ENTRY(3)
ENTRY(4)
ENTRY(5)
ENTRY(6)
ENTRY(7)

void uti_fix_tag(cpu_t *c) {
    uti_fix0(c);
}

void uti_fix_id(cpu_t *c) {
    uti_fix1(c);
}

void uti_fix_allids(cpu_t *c) {
    uti_fix2(c);
}

void uti_fix_conforms(cpu_t *c) {
    uti_fix3(c);
}

void uti_fix_desc(cpu_t *c) {
    uti_fix4(c);
}

void uti_fix_decl(cpu_t *c) {
    uti_fix5(c);
}

void uti_fix_alltags(cpu_t *c) {
    uti_fix6(c);
}

void uti_fix_status(cpu_t *c) {
    uti_fix7(c);
}

static void trace(const char *fn, CFStringRef a, CFStringRef b, CFTypeRef r) {
    char s0[160] = "", s1[160] = "", so[160] = "";
    if (!uti_trace_on()) return;
    if (a) CFStringGetCString(a, s0, sizeof s0, kCFStringEncodingUTF8);
    if (b) CFStringGetCString(b, s1, sizeof s1, kCFStringEncodingUTF8);
    if (r && CFGetTypeID(r) == CFStringGetTypeID())
        CFStringGetCString((CFStringRef)r, so, sizeof so, kCFStringEncodingUTF8);
    else if (r)
        snprintf(so, sizeof so, "(%s)", CFGetTypeID(r) == CFArrayGetTypeID() ? "array" : "dict");
    fprintf(stderr, "[uti] %s(%s, %s): from the app's declarations -> %s\n", fn, s0, s1, so);
}

static __thread int t_inner; /* a guest call of ours: no fallbacks */

static int guest_is_dyn(cpu_t *c, ga_t s) {
    CFStringRef n = guest_cfstring_native(c, s);
    int d = n && CFStringHasPrefix(n, CFSTR("dyn."));
    if (n) CFRelease(n);
    return d;
}

/* a guest CFArray of type identifiers that are all dynamic (dyn.*): the guest's Launch Services knew none.
   GarageBand's new project "My Song.band": the extension's types were [dyn.age80e2psqu], none conformed
   to com.apple.garageband.project, and the save panel added another ".band". */
static int guest_array_all_dyn(cpu_t *c, ga_t arr) {
    static u32 fcount, fget;
    ga_t a[2];
    u32 n, i;
    reg_t sv[8];
    int all = 1, j;
    if (!fcount) {
        fcount = guest_sym("CoreFoundation", "_CFArrayGetCount");
        fget = guest_sym("CoreFoundation", "_CFArrayGetValueAtIndex");
    }
    if (!fcount || !fget) return 0;
    for (j = 0; j < 8; j++) sv[j] = c->gpr[3 + j];
    a[0] = arr;
    n = guest_call(c, fcount, 1, a);
    for (i = 0; i < n && all; i++) {
        a[0] = arr;
        a[1] = i;
        all = guest_is_dyn(c, guest_call(c, fget, 2, a));
    }
    for (j = 0; j < 8; j++) c->gpr[3 + j] = sv[j];
    return all;
}

/* After a UTType function (k: which one): an answer the guest hasn't, or one it made up (dyn...), is replaced by
   this Mac's. */
static void fix_answer(cpu_t *c, int k, const char *fn) {
    CFStringRef a0, a1;
    CFTypeRef r = 0;
    CFMutableArrayRef ids;
    CFArrayRef t;
    CFDictionaryRef d;
    ga_t r3 = ga_of(c->gpr[3]);
    if (t_inner) return;
    if (getenv("PPCX_UTITRACE") && atoi(getenv("PPCX_UTITRACE")) > 1) { /* every call, with the guest's answer */
        CFStringRef x = guest_cfstring_native(c, t_entry_args[k][0]),
                    y = k <= 3 ? guest_cfstring_native(c, t_entry_args[k][1]) : 0,
                    z = (k != 3 && r3 && k != 2 && k != 5) ? guest_cfstring_native(c, r3) : 0;
        char s0[160] = "", s1[160] = "", s2[160] = "";
        if (x) {
            CFStringGetCString(x, s0, sizeof s0, kCFStringEncodingUTF8);
            CFRelease(x);
        }
        if (y) {
            CFStringGetCString(y, s1, sizeof s1, kCFStringEncodingUTF8);
            CFRelease(y);
        }
        if (z) {
            CFStringGetCString(z, s2, sizeof s2, kCFStringEncodingUTF8);
            CFRelease(z);
        }
        fprintf(stderr, "[uti] %s(%s, %s) -> guest %08llx %s\n", fn, s0, s1, (u64)r3, s2);
    }
    if (!declared_types()) return;
    if (k == 3 ? (r3 & 0xff) != 0 : (r3 && k != 2 && !(k == 1 && guest_is_dyn(c, r3)))) return; /* the guest knew */
    /* (only dynamic ones: the app's own declaration answers) */
    if (k == 2 && r3 && !guest_array_all_dyn(c, r3)) return;
    a0 = guest_cfstring_native(c, t_entry_args[k][0]);
    a1 = (k <= 3 || k == 6) ? guest_cfstring_native(c, t_entry_args[k][1]) : 0;
    switch (k) {
    case 0:
        if ((t = tags_of(declaration_of(a0), a1))) {
            if (CFArrayGetCount(t)) r = CFRetain(CFArrayGetValueAtIndex(t, 0));
            CFRelease(t);
        }
        break;
    case 6: r = tags_of(declaration_of(a0), a1); break;
    case 1:
        ids = ids_for_tag(a0, a1);
        if (CFArrayGetCount(ids)) r = CFRetain(CFArrayGetValueAtIndex(ids, 0));
        CFRelease(ids);
        break;
    case 2:
        ids = ids_for_tag(a0, a1);
        if (CFArrayGetCount(ids))
            r = ids;
        else
            CFRelease(ids);
        break;
    case 4:
        if ((d = declaration_of(a0)) && CFDictionaryGetValue(d, CFSTR("UTTypeDescription")))
            r = CFRetain(CFDictionaryGetValue(d, CFSTR("UTTypeDescription")));
        break;
    case 5:
        if ((d = declaration_of(a0))) r = CFRetain(d);
        break;
    case 3:
        if (a1 && (d = declaration_of(a0))) {
            CFTypeRef cf = CFDictionaryGetValue(d, CFSTR("UTTypeConformsTo"));
            CFIndex i;
            int out = 0;
            if (cf && CFGetTypeID(cf) == CFStringGetTypeID())
                out = CFStringCompare((CFStringRef)cf, a1, kCFCompareCaseInsensitive) == 0;
            else if (cf && CFGetTypeID(cf) == CFArrayGetTypeID())
                for (i = 0; i < CFArrayGetCount((CFArrayRef)cf) && !out; i++)
                    out = CFStringCompare((CFStringRef)CFArrayGetValueAtIndex((CFArrayRef)cf, i), a1,
                              kCFCompareCaseInsensitive) == 0;
            if (out) {
                c->gpr[3] = 1;
                trace(fn, a0, a1, CFSTR("true"));
            }
        }
        break;
    }
    if (r) {
        ga_t g = guest_cf_from_native(c, r);
        /* (a dyn.* answer of the guest's is left to leak) */
        if (g) {
            c->gpr[3] = g;
            trace(fn, a0, a1, r);
        }
        CFRelease(r);
    }
    if (a0) CFRelease(a0);
    if (a1) CFRelease(a1);
}

void uti_ret_tag(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 0, "UTTypeCopyPreferredTagWithClass");
}

void uti_ret_id(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 1, "UTTypeCreatePreferredIdentifierForTag");
}

void uti_ret_allids(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 2, "UTTypeCreateAllIdentifiersForTag");
}

void uti_ret_conforms(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 3, "UTTypeConformsTo");
}

void uti_ret_desc(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 4, "UTTypeCopyDescription");
}

void uti_ret_decl(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 5, "UTTypeCopyDeclaration");
}

void uti_ret_alltags(cpu_t *c, ga_t a0) {
    (void)a0;
    fix_answer(c, 6, "UTTypeCopyAllTagsWithClass");
}

/* A file's own type (LSCopyItemInfoForRef, -[NSWorkspace typeOfFile:]) is made by the private
   _UTTypeCreateDynamicIdentifierForFileInfo when the guest's Launch Services knows no type for it: a dyn.*
   identifier that spells out what was known, "?0=10:1=band" - "a", then those bytes in 5-bit letters
   (abcdefghkmnpqrstuvwxyz0123456789, high bits first); tag 1 is the filename extension. GarageBand's new
   project (bh-gb-test.band, a package) was dyn.ah62d4qmuhk2x42xbr3wa, which none of its document types
   matched: "could not be handled because GarageBand cannot open files of this type". When the extension is
   one the app declares a type for, that type is the answer. */
static CFStringRef dyn_extension(CFStringRef dyn) { /* retained, or 0 */
    static const char al[] = "abcdefghkmnpqrstuvwxyz0123456789";
    char s[200], out[160];
    const char *q;
    unsigned acc = 0;
    int nb = 0, n = 0;
    if (!dyn || !CFStringGetCString(dyn, s, sizeof s, kCFStringEncodingASCII) || strncmp(s, "dyn.a", 5)) return 0;
    for (q = s + 5; *q && n < (int)sizeof out - 1; q++) {
        const char *x = strchr(al, *q);
        if (!x) return 0;
        acc = (acc << 5) | (unsigned)(x - al);
        nb += 5;
        if (nb >= 8) {
            nb -= 8;
            out[n++] = (char)((acc >> nb) & 0xff);
        }
    }
    out[n] = 0;
    {
        char *t = out[0] == '?' ? out + 1 : out, *e;
        for (; t && *t; t = e ? e + 1 : 0) {
            e = strchr(t, ':');
            if (e) *e = 0;
            if (t[0] == '1' && t[1] == '=' && t[2]) return CFStringCreateWithCString(0, t + 2, kCFStringEncodingUTF8);
            if (!e) break;
        }
    }
    return 0;
}

/* the guest's own type for an extension (CoreTypes knows .pages as com.apple.iwork.pages.pages): when there is
   one, a file of that extension keeps the guest's answer. (Pages declares com.apple.iWork.Pages.pages itself;
   answered with that, its Open panel greyed out its own documents: the panel's types are CoreTypes'.) */
ga_t guest_cf_str(cpu_t *c, const char *s);

static int guest_knows_extension(cpu_t *c, CFStringRef ext) {
    static u32 fn;
    ga_t a[3], r;
    int known;
    if (!fn) fn = guest_sym("LaunchServices", "_UTTypeCreatePreferredIdentifierForTag");
    if (!fn) return 0;
    a[0] = guest_cf_str(c, "public.filename-extension");
    a[1] = guest_cf_from_native(c, ext);
    a[2] = 0;
    if (!a[0] || !a[1]) return 0;
    t_inner = 1;
    r = guest_call(c, fn, 3, a);
    t_inner = 0;
    known = r && !guest_is_dyn(c, r);
    return known; /* (the guest strings are left to leak: a few bytes a file) */
}

void uti_fix_dynfile(cpu_t *c) {
    (void)c;
}

void uti_ret_dynfile(cpu_t *c, ga_t a0) {
    CFStringRef d, ext;
    CFMutableArrayRef ids;
    (void)a0;
    if (t_inner || !c->gpr[3] || !declared_types() || getenv("PPCX_NO_UTIDYNFILE")) return;
    if (!(d = guest_cfstring_native(c, ga_of(c->gpr[3])))) return;
    if ((ext = dyn_extension(d)) && guest_knows_extension(c, ext)) {
        CFRelease(ext);
        ext = 0;
    }
    if (ext) {
        ids = ids_for_tag(CFSTR("public.filename-extension"), ext);
        if (CFArrayGetCount(ids)) {
            ga_t g = guest_cf_from_native(c, CFArrayGetValueAtIndex(ids, 0));
            /* (the dyn.* string is left to leak) */
            if (g) {
                c->gpr[3] = g;
                trace("_UTTypeCreateDynamicIdentifierForFileInfo", d, ext, CFArrayGetValueAtIndex(ids, 0));
            }
        }
        CFRelease(ids);
        CFRelease(ext);
    }
    CFRelease(d);
}

/* _UTTypeGetStatus (10.6, private): 0 for a type the guest's Launch Services does not know, 1 for a
   declared one. AppKit's save panel took an unknown type for a file name extension: GarageBand named its
   new projects "My Song.com.apple.garageband.project". A type the app declares is declared. */
void uti_ret_status(cpu_t *c, ga_t a0) {
    CFStringRef t;
    (void)a0;
    if (c->gpr[3] || !declared_types()) return;
    if ((t = guest_cfstring_native(c, t_entry_args[7][0]))) {
        if (declaration_of(t)) {
            c->gpr[3] = 1;
            trace("_UTTypeGetStatus", t, 0, CFSTR("declared"));
        }
        CFRelease(t);
    }
}
