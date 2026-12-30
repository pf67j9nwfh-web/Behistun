/* arbfix.c - ARB program text gl4es takes (Metal path, glmetal.c): the same rewrites as liboah's oah_gl.h, from
   which these functions are taken (ALIAS spelled out, implicit state bindings as PARAMs, GLSL keywords renamed). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ARB programs: "ALIAS oPos = result.position;" (Halo's vertex programs) is refused by gl4es,
   which aliases only declared variables ("Cannot alias to inexistant variable"), and Halo
   then freed a bad pointer and quit. The ALIAS lines are dropped and each alias name is replaced
   by what it stands for (whole words outside comments), which is what ALIAS means. NULL when
   the program has no ALIAS. OAH_NO_ARBALIAS=1 leaves programs alone. */
static int oah_arb_idch(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

/* The program text with its ALIAS and OUTPUT lines taken out and each name they define written as what it stands
   for. A new string (malloc), or NULL when there is nothing to change. */
static char *oah_arb_unalias(const char *src, unsigned int len) {
    enum { NA = 32 };

    char name[NA][48], val[NA][96], *out, *o;
    int na = 0, k, cap;
    const char *p, *e, *line, *nl;
    if (!src || !len || len > 0x40000) return NULL;
    e = src + len;
    int has_kw = 0;
    for (p = src; p + 5 <= e; p++) {
        if (!memcmp(p, "ALIAS", 5) && (p == src || !oah_arb_idch(p[-1])) && (p + 5 == e || !oah_arb_idch(p[5]))) {
            has_kw = 1;
            break;
        }
        if (p + 6 <= e && !memcmp(p, "OUTPUT", 6) && (p == src || !oah_arb_idch(p[-1])) &&
            (p + 6 == e || !oah_arb_idch(p[6]))) {
            has_kw = 1;
            break;
        }
    }
    if (!has_kw) return NULL;
    cap = (int)len * 4 + 64;
    if (!(out = (char *)malloc(cap))) return NULL;
    o = out;
    for (line = src; line < e; line = nl) {
        const char *q = line, *cm;
        nl = memchr(line, '\n', e - line);
        nl = nl ? nl + 1 : e;
        while (q < nl && (*q == ' ' || *q == '\t')) q++;
        int kwlen = (nl - q > 6 && !memcmp(q, "ALIAS", 5) && (q[5] == ' ' || q[5] == '\t'))    ? 5
                    : (nl - q > 7 && !memcmp(q, "OUTPUT", 6) && (q[6] == ' ' || q[6] == '\t')) ? 6
                                                                                               : 0;
        if (kwlen && na < NA) {
            /* ALIAS/OUTPUT name = binding ; (gl4es VARTYPE_OUTPUT rejects result.texcoord[N]) */
            const char *n0, *n1, *v0, *v1;
            q += kwlen;
            while (q < nl && (*q == ' ' || *q == '\t')) q++;
            n0 = q;
            while (q < nl && oah_arb_idch(*q)) q++;
            n1 = q;
            while (q < nl && (*q == ' ' || *q == '\t')) q++;
            if (q < nl && *q == '=' && n1 > n0 && n1 - n0 < 47) {
                q++;
                while (q < nl && (*q == ' ' || *q == '\t')) q++;
                v0 = q;
                while (q < nl && *q != ';' && *q != '#' && *q != '\n') q++;
                v1 = q;
                while (v1 > v0 && (v1[-1] == ' ' || v1[-1] == '\t' || v1[-1] == '\r')) v1--;
                if (v1 > v0 && v1 - v0 < 95) {
                    memcpy(name[na], n0, n1 - n0);
                    name[na][n1 - n0] = 0;
                    memcpy(val[na], v0, v1 - v0);
                    val[na][v1 - v0] = 0;
                    na++;
                    *o++ = '\n';
                    continue;
                }
            }
        }
        /* copy the line with the aliases replaced up to a comment */
        cm = memchr(line, '#', nl - line);
        if (!cm) cm = nl;
        for (q = line; q < nl;) {
            if (q < cm && oah_arb_idch(*q) && (q == line || !oah_arb_idch(q[-1]))) {
                const char *w = q;
                while (w < cm && oah_arb_idch(*w)) w++;
                for (k = 0; k < na; k++)
                    if ((size_t)(w - q) == strlen(name[k]) && !memcmp(q, name[k], w - q)) break;
                if (k < na && (q == line || q[-1] != '.')) {
                    size_t vl = strlen(val[k]);
                    if (o + vl + (nl - w) + 8 >= out + cap) {
                        free(out);
                        return NULL;
                    }
                    memcpy(o, val[k], vl);
                    o += vl;
                    q = w;
                    continue;
                }
                if (o + (w - q) + 8 >= out + cap) {
                    free(out);
                    return NULL;
                }
                memcpy(o, q, w - q);
                o += w - q;
                q = w;
                continue;
            }
            if (o + 8 >= out + cap) {
                free(out);
                return NULL;
            }
            *o++ = *q++;
        }
    }
    *o = 0;
    return out;
}

/* gl4es also refuses a state binding written straight into an instruction ("MUL
   result.fogcoord.x, r8.z, state.fog.params.z;": "Invalid value (implicit param?)"). Each such
   binding gets a PARAM of its own, declared before the first instruction that is not a
   declaration, and the instruction uses that. NULL when there is nothing to change. */
static char *oah_arb_implicit(const char *src) {
    enum { NP = 24 };

    char bind[NP][96], *out, *o;
    int nb = 0, k, cap, len = (int)strlen(src);
    const char *line, *nl, *e = src + len, *ins = NULL;
    /* the state bindings used in instructions */
    for (line = src; line < e; line = nl) {
        const char *q = line, *cm;
        nl = strchr(line, '\n');
        nl = nl ? nl + 1 : e;
        cm = memchr(line, '#', nl - line);
        if (!cm) cm = nl;
        while (q < cm && (*q == ' ' || *q == '\t')) q++;
        if (cm - q >= 5 &&
            (!memcmp(q, "PARAM", 5) || !memcmp(q, "ATTRIB", 6) || !memcmp(q, "TEMP", 4) || !memcmp(q, "OUTPUT", 6) ||
                !memcmp(q, "ADDRESS", 7) || !memcmp(q, "ALIAS", 5) || !memcmp(q, "OPTION", 6) || !memcmp(q, "!!", 2)))
            continue;
        if (q >= cm || *q == '\n' || *q == '\r') continue;
        if (!ins) ins = line;
        for (; q + 6 <= cm; q++) {
            const char *w, *sw;
            if (memcmp(q, "state.", 6) || (q > line && (oah_arb_idch(q[-1]) || q[-1] == '.'))) continue;
            w = q;
            while (w < cm && (oah_arb_idch(*w) || *w == '.' || *w == '[' || *w == ']')) w++;
            sw = w; /* a trailing ".xyzw" swizzle is not part of the binding */
            {
                const char *d = w;
                while (d > q && d[-1] != '.') d--;
                if (d > q && w - d >= 1 && w - d <= 4 && strspn(d, "xyzw") >= (size_t)(w - d)) sw = d - 1;
            }
            if (sw - q >= 95) continue;
            for (k = 0; k < nb; k++)
                if (strlen(bind[k]) == (size_t)(sw - q) && !memcmp(bind[k], q, sw - q)) break;
            if (k == nb && nb < NP) {
                memcpy(bind[nb], q, sw - q);
                bind[nb][sw - q] = 0;
                nb++;
            }
            q = w - 1;
        }
    }
    if (!nb || !ins) return NULL;
    cap = len * 2 + nb * 128 + 64;
    if (!(out = (char *)malloc(cap))) return NULL;
    o = out;
    for (line = src; line < e;) {
        if (line == ins)
            for (k = 0; k < nb; k++) o += sprintf(o, "PARAM oahst%d = %s;\n", k, bind[k]);
        nl = strchr(line, '\n');
        nl = nl ? nl + 1 : e;
        if (line >= ins) {
            const char *q = line, *cm = memchr(line, '#', nl - line);
            if (!cm) cm = nl;
            while (q < nl) {
                if (q < cm && q + 6 <= cm && !memcmp(q, "state.", 6) &&
                    !(q > line && (oah_arb_idch(q[-1]) || q[-1] == '.'))) {
                    for (k = 0; k < nb; k++) {
                        size_t bl = strlen(bind[k]);
                        if (q + bl <= cm && !memcmp(q, bind[k], bl) && !(oah_arb_idch(q[bl]) || q[bl] == '[')) break;
                    }
                    if (k < nb) {
                        o += sprintf(o, "oahst%d", k);
                        q += strlen(bind[k]);
                        continue;
                    }
                }
                if (o + 16 >= out + cap) {
                    free(out);
                    return NULL;
                }
                *o++ = *q++;
            }
        } else {
            memcpy(o, line, nl - line);
            o += nl - line;
        }
        line = nl;
    }
    *o = 0;
    return out;
}

/* gl4es writes the program's own names into the GLSL it makes, so a name that is a GLSL keyword
   ("PARAM const = {0.0, 0.5, 1.0, 2.0};" in Halo's fragment programs) failed the compile
   ("Error with Compile shader") and nothing was drawn: a black screen with sound. Such names
   (whole words outside comments, not after a '.') get an "oah_" prefix. NULL when none is used. */
static int oah_arb_glslword(const char *w, size_t n) {
    static const char *const kw[] = {"const", "in", "out", "inout", "uniform", "attribute", "varying", "int", "float",
        "bool", "void", "struct", "if", "else", "for", "while", "do", "break", "continue", "return", "discard", "true",
        "false", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4", "bvec2", "bvec3", "bvec4", "mat2", "mat3", "mat4",
        "sampler1D", "sampler2D", "sampler3D", "samplerCube", "precision", "highp", "mediump", "lowp", "invariant",
        "asm", "class", "union", "enum", "typedef", "template", "this", "packed", "goto", "switch", "default", "inline",
        "noinline", "volatile", "public", "static", "extern", "external", "interface", "long", "short", "double",
        "half", "fixed", "unsigned", "input", "output", "hvec2", "hvec3", "hvec4", "dvec2", "dvec3", "dvec4", "fvec2",
        "fvec3", "fvec4", "sizeof", "cast", "namespace", "using", "main", "flat", "smooth", "centroid", "layout",
        "case", "filter", NULL};
    int k;
    if (n > 3 && !memcmp(w, "gl_", 3)) return 1;
    for (k = 0; kw[k]; k++)
        if (strlen(kw[k]) == n && !memcmp(kw[k], w, n)) return 1;
    return 0;
}

/* The program text with names changed that are keywords in the shading language gl4es translates to. A new string
   (malloc), or NULL when there is nothing to change. */
static char *oah_arb_rename(const char *src) {
    const char *p = src, *line = src, *cm = NULL;
    char *out, *o;
    int hit = 0, len = (int)strlen(src);
    for (; *p; p++) { /* any? */
        if (p == line) {
            cm = strchr(line, '#');
            {
                const char *nl = strchr(line, '\n');
                if (cm && nl && cm > nl) cm = NULL;
            }
        }
        if (*p == '\n') {
            line = p + 1;
            continue;
        }
        if ((cm && p >= cm) || !oah_arb_idch(*p) || (p > src && (oah_arb_idch(p[-1]) || p[-1] == '.'))) continue;
        {
            const char *w = p;
            while (oah_arb_idch(*w)) w++;
            if (oah_arb_glslword(p, w - p)) {
                hit = 1;
                break;
            }
            p = w - 1;
        }
    }
    if (!hit || !(out = (char *)malloc(len * 3 + 64))) return NULL; /* (at worst "do;": 3 characters become 7) */
    o = out;
    line = src;
    cm = NULL;
    for (p = src; *p;) {
        if (p == line) {
            cm = strchr(line, '#');
            {
                const char *nl = strchr(line, '\n');
                if (cm && nl && cm > nl) cm = NULL;
            }
        }
        if (*p == '\n') {
            *o++ = *p++;
            line = p;
            continue;
        }
        if (!(cm && p >= cm) && oah_arb_idch(*p) && !(p > src && (oah_arb_idch(p[-1]) || p[-1] == '.'))) {
            const char *w = p;
            while (oah_arb_idch(*w)) w++;
            if (oah_arb_glslword(p, w - p) && (o - out) + (w - p) + 8 < len * 3 + 64) {
                memcpy(o, "oah_", 4);
                o += 4;
            }
            memcpy(o, p, w - p);
            o += w - p;
            p = w;
            continue;
        }
        *o++ = *p++;
    }
    *o = 0;
    return out;
}

/* the rewrites; NULL when the program needs none */
static char *oah_arb_fix(const char *src, unsigned int len) {
    char *a = oah_arb_unalias(src, len), *b, *t = NULL, *cur;
    if (!a) {
        if (!src || !len || len > 0x40000 || !(t = (char *)malloc(len + 1))) return NULL;
        memcpy(t, src, len);
        t[len] = 0;
    }
    cur = a ? a : t;
    if ((b = oah_arb_implicit(cur))) {
        free(cur);
        cur = b;
        a = cur;
        t = NULL;
    }
    if ((b = oah_arb_rename(cur))) {
        free(cur);
        cur = b;
        a = cur;
        t = NULL;
    }
    if (t) {
        free(t);
        return NULL;
    }
    return a;
}

char *arb_fix(const char *src, unsigned int len) {
    return oah_arb_fix(src, len);
}
