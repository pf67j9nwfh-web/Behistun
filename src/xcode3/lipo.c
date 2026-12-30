/* lipo - for Xcode 3 in the 32-bit PowerPC subsystem. Xcode 3.1 used the system's own lipo, and Snow Leopard's has no
   PowerPC code; this Mac's needs today's Xcode. What gcc, Xcode, libtool and makefiles ask of it:
   lipo FILE... [-arch ARCH FILE]... -create | -thin A | -extract A | -extract_family A | -remove A | -replace A FILE
        [-segalign A N] -output OUT;  lipo FILE... -info | -detailed_info;  lipo FILE -verify_arch A...            */
#include <libkern/OSByteOrder.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#define A64 0x01000000u

static const struct {
    const char *n;
    unsigned t, s;
} AR[] = {{"ppc", 18, 0}, {"ppc64", 18 | A64, 0}, {"i386", 7, 3}, {"x86_64", 7 | A64, 3}, {"ppc601", 18, 1},
    {"ppc603", 18, 3}, {"ppc603e", 18, 4}, {"ppc603ev", 18, 5}, {"ppc604", 18, 6}, {"ppc604e", 18, 7},
    {"ppc750", 18, 9}, {"ppc7400", 18, 10}, {"ppc7450", 18, 11}, {"ppc970", 18, 100}, {"ppc970-64", 18 | A64, 100},
    {"i486", 7, 4}, {"i586", 7, 5}, {"pentpro", 7, 22}, {"arm", 12, 0}, {"armv4t", 12, 5}, {"armv6", 12, 6},
    {"armv7", 12, 9}, {"arm64", 12 | A64, 0}, {"arm64e", 12 | A64, 2}};

#define NAR (sizeof AR / sizeof *AR)

typedef struct {
    const unsigned char *p;
    size_t n;
    unsigned t, s, al, off;
} slice;

static slice g_slices[64];
static int g_nslices;
static char *g_input_names[256];
static int g_input_is_fat[256], g_first_slice[257], g_ninputs;

static void die(const char *a, const char *b) {
    fprintf(stderr, "lipo: %s%s%s\n", a, b ? ": " : "", b ? b : "");
    exit(1);
}

static const char *name(unsigned t, unsigned s) {
    static char u[4][48];
    static int k;
    size_t i;
    s &= 0xffffff;
    for (i = 0; i < NAR; i++)
        if (AR[i].t == t && AR[i].s == s) return AR[i].n;
    snprintf(u[k = (k + 1) & 3], 48, "(cputype (%u) cpusubtype (%u))", t, s);
    return u[k];
}

static int arch_by_name(const char *a, unsigned *t, unsigned *s) {
    size_t i;
    for (i = 0; i < NAR; i++)
        if (!strcmp(AR[i].n, a)) {
            *t = AR[i].t;
            *s = AR[i].s;
            return 1;
        }
    die("unknown architecture specification flag", a);
    return 0;
}

static unsigned be(const unsigned char *p) {
    return OSReadBigInt32(p, 0);
}

/* the architecture of a Mach-O file, or of a library's first object */
static int arch_of(const unsigned char *p, size_t n, unsigned *t, unsigned *s) {
    if (n >= 28) {
        if ((be(p) | 1) == 0xfeedfacf) {
            *t = be(p + 4);
            *s = be(p + 8);
            return 1;
        }
        if ((OSReadLittleInt32(p, 0) | 1) == 0xfeedfacf) {
            *t = OSReadLittleInt32(p, 4);
            *s = OSReadLittleInt32(p, 8);
            return 1;
        }
    }
    if (n > 8 && !memcmp(p, "!<arch>\n", 8)) {
        size_t o = 8;
        while (o + 60 <= n) {
            size_t sz = strtoul((const char *)p + o + 48, 0, 10),
                   ex = !memcmp(p + o, "#1/", 3) ? strtoul((const char *)p + o + 3, 0, 10) : 0;
            if (sz > n - o - 60 || ex > sz) return 0;
            if (arch_of(p + o + 60 + ex, sz - ex, t, s)) return 1;
            o += 60 + sz + (sz & 1);
        }
    }
    return 0;
}

static void add_slice(const unsigned char *p, size_t n, unsigned t, unsigned s, unsigned al) {
    if (g_nslices == 64) die("too many architectures", 0);
    g_slices[g_nslices++] = (slice){p, n, t, s, al, 0};
}

/* Reads an input file and notes each architecture in it. want: the one named with -arch, or 0. */
static void load_input(char *f, const char *want) {
    struct stat st;
    int fd = open(f, O_RDONLY), n0 = g_nslices;
    unsigned char *p = 0;
    unsigned t, s, i, nf, wt = 0, ws = 0;
    if (fd < 0 || fstat(fd, &st)) die("can't open input file", f);
    if (st.st_size < 8 || (p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0)) == MAP_FAILED)
        die("can't figure out the architecture type of", f);
    close(fd);
    if (g_ninputs == 256) die("too many files", 0);
    if (want) arch_by_name(want, &wt, &ws);
    if (be(p) == 0xcafebabe && (nf = be(p + 4)) < 64) {
        if (8 + 20 * (size_t)nf > (size_t)st.st_size) die("truncated or malformed fat file", f);
        for (i = 0; i < nf; i++) {
            const unsigned char *a = p + 8 + 20 * i;
            size_t o = be(a + 8), n = be(a + 12);
            if (o + n > (size_t)st.st_size) die("truncated or malformed fat file", f);
            add_slice(p + o, n, be(a), be(a + 4), be(a + 16));
            g_slices[g_nslices - 1].off = (unsigned)o;
        }
        g_input_is_fat[g_ninputs] = 1;
    } else if (arch_of(p, (size_t)st.st_size, &t, &s)) {
        add_slice(p, (size_t)st.st_size, t, s, *p == '!' ? 2 : 12);
        if (want && t != wt) die("specified architecture type does not match its cputype for file", f);
    } else if (want)
        add_slice(p, (size_t)st.st_size, wt, ws, 2);
    else
        die("can't figure out the architecture type of", f);
    g_first_slice[g_ninputs] = n0;
    g_input_names[g_ninputs++] = f;
}

static int same(const slice *a, unsigned t, unsigned s) {
    return a->t == t && (a->s & 0xffffff) == s;
}

/* Reads the arguments, picks the architectures the operation asks for, and writes them to a new file that takes the
   output's place when it is complete. */
int main(int c, char **v) {
    enum { NONE, CREATE, THIN, EXTRACT, FAMILY, REMOVE, REPLACE, INFO, DETAIL, VERIFY } op = NONE;

    char *out = 0, *ar[64], *rf[64];
    int na = 0, i, j, k, fd, asfat = 1;
    struct stat st;
    char tmp[1200];
    static unsigned char hdr[4096];
    size_t o;

    struct {
        unsigned t, s, al;
    } sa[64];

    int nsa = 0;
#define ARG (i + 1 < c ? v[++i] : (die("missing argument to", v[i]), (char *)0))
    for (i = 1; i < c; i++) {
        char *a = v[i];
        if (na == 64 || nsa == 64) die("too many arguments", 0);
        if (*a != '-')
            load_input(a, 0);
        else if (!strcmp(a, "-arch")) {
            char *w = ARG;
            load_input(ARG, w);
        } else if (!strcmp(a, "-create"))
            op = CREATE;
        else if (!strcmp(a, "-info"))
            op = INFO;
        else if (!strcmp(a, "-detailed_info"))
            op = DETAIL;
        else if (!strcmp(a, "-output") || !strcmp(a, "-o"))
            out = ARG;
        else if (!strcmp(a, "-thin")) {
            op = THIN;
            ar[na++] = ARG;
        } else if (!strcmp(a, "-extract")) {
            op = EXTRACT;
            ar[na++] = ARG;
        } else if (!strcmp(a, "-extract_family")) {
            op = FAMILY;
            ar[na++] = ARG;
        } else if (!strcmp(a, "-remove")) {
            op = REMOVE;
            ar[na++] = ARG;
        } else if (!strcmp(a, "-replace")) {
            op = REPLACE;
            ar[na] = ARG;
            rf[na++] = ARG;
        } else if (!strcmp(a, "-segalign")) {
            char *w = ARG;
            unsigned n = (unsigned)strtoul(ARG, 0, 16);
            arch_by_name(w, &sa[nsa].t, &sa[nsa].s);
            for (sa[nsa].al = 0; n > 1; n >>= 1) sa[nsa].al++;
            nsa++;
        } else if (!strcmp(a, "-verify_arch")) {
            op = VERIFY;
            while (i + 1 < c && na < 64) ar[na++] = v[++i];
        } else
            die("unknown flag", a);
    }
    if (!g_ninputs) die("no input files specified", 0);
    if (op == NONE)
        die("one of -create, -thin, -extract, -remove, -replace, -verify_arch, -info or -detailed_info must be specified",
            0);
    g_first_slice[g_ninputs] = g_nslices;
    if (op == VERIFY) {
        for (k = 0; k < na; k++) {
            unsigned t, s;
            arch_by_name(ar[k], &t, &s);
            for (j = 0; j < g_nslices && !same(&g_slices[j], t, s); j++) {}
            if (j == g_nslices) return 1;
        }
        return 0;
    }
    if (op == INFO) {
        for (k = 0; k < g_ninputs; k++)
            if (g_input_is_fat[k]) {
                printf("Architectures in the fat file: %s are: ", g_input_names[k]);
                for (j = g_first_slice[k]; j < g_first_slice[k + 1]; j++)
                    printf("%s ", name(g_slices[j].t, g_slices[j].s));
                printf("\n");
            }
        for (k = 0; k < g_ninputs; k++)
            if (!g_input_is_fat[k])
                printf("%s%s%sNon-fat file: %s is architecture: %s\n", g_ninputs == 1 ? "input file " : "",
                    g_ninputs == 1 ? g_input_names[k] : "", g_ninputs == 1 ? " is not a fat file\n" : "",
                    g_input_names[k], name(g_slices[g_first_slice[k]].t, g_slices[g_first_slice[k]].s));
        return 0;
    }
    if (op == DETAIL) {
        for (k = 0; k < g_ninputs; k++)
            if (g_input_is_fat[k]) {
                printf("Fat header in: %s\nfat_magic 0xcafebabe\nnfat_arch %d\n", g_input_names[k],
                    g_first_slice[k + 1] - g_first_slice[k]);
                for (j = g_first_slice[k]; j < g_first_slice[k + 1]; j++)
                    printf(
                        "architecture %s\n    cputype %u\n    cpusubtype %u\n    offset %u\n    size %zu\n    align 2^%u (%u)\n",
                        name(g_slices[j].t, g_slices[j].s), g_slices[j].t, g_slices[j].s & 0xffffff, g_slices[j].off,
                        g_slices[j].n, g_slices[j].al, 1u << g_slices[j].al);
            } else
                printf("input file %s is not a fat file\nNon-fat file: %s is architecture: %s\n", g_input_names[k],
                    g_input_names[k], name(g_slices[g_first_slice[k]].t, g_slices[g_first_slice[k]].s));
        return 0;
    }
    if (!out) die("no output file specified", 0);
    if (op != CREATE) {
        char hit[64] = {0};
        slice N[64];
        int nn = 0, n0 = g_nslices;
        if (g_ninputs != 1) die("only one input file allowed for this", 0);
        if (!g_input_is_fat[0] && op != REPLACE) die("input file must be a fat file", g_input_names[0]);
        for (k = 0; k < na; k++) {
            unsigned t, s;
            int f = 0;
            arch_by_name(ar[k], &t, &s);
            for (j = 0; j < n0; j++)
                if (same(&g_slices[j], t, s) || (op == FAMILY && g_slices[j].t == t)) {
                    hit[j] = 1;
                    f = 1;
                    if (op == FAMILY) continue;
                    if (op == REPLACE) {
                        int q = g_nslices;
                        load_input(rf[k], ar[k]);
                        if (g_nslices != q + 1) die("replacement file is a fat file", rf[k]);
                        g_slices[j] = g_slices[q];
                    }
                    break;
                }
            if (!f) die("fat input file does not contain the specified architecture", ar[k]);
        }
        for (j = 0; j < n0; j++)
            if (op == REPLACE || hit[j] == (op != REMOVE)) N[nn++] = g_slices[j];
        if (!nn) die("no architectures left", g_input_names[0]);
        memcpy(g_slices, N, sizeof N[0] * (size_t)nn);
        g_nslices = nn;
        if (op == THIN || (op == FAMILY && nn == 1)) asfat = 0;
    }
    for (j = 0; j < g_nslices; j++)
        for (k = 0; k < j; k++)
            if (same(&g_slices[j], g_slices[k].t, g_slices[k].s & 0xffffff)) {
                fprintf(stderr, "lipo: two input files have the same architecture (%s)\n",
                    name(g_slices[j].t, g_slices[j].s));
                return 1;
            }
    if (stat(g_input_names[0], &st)) die("can't stat", g_input_names[0]);
    if (snprintf(tmp, sizeof tmp, "%s.lipoXXXXXX", out) >= (int)sizeof tmp || (fd = mkstemp(tmp)) < 0)
        die("can't create output file", out);
    OSWriteBigInt32(hdr, 0, 0xcafebabe);
    OSWriteBigInt32(hdr, 4, (unsigned)g_nslices);
    o = asfat ? 8 + 20 * (size_t)g_nslices : 0;
    k = 0;
    for (j = 0; j < g_nslices; j++) {
        unsigned char *h = hdr + 8 + 20 * j;
        for (i = 0; i < nsa; i++)
            if (same(&g_slices[j], sa[i].t, sa[i].s)) g_slices[j].al = sa[i].al;
        if (g_slices[j].al > 15) g_slices[j].al = 15;
        if (asfat) o = (o + ((size_t)1 << g_slices[j].al) - 1) & ~(((size_t)1 << g_slices[j].al) - 1);
        if (asfat && o + g_slices[j].n > 0xffffffffu) {
            unlink(tmp);
            die("too large for a fat file", out);
        }
        OSWriteBigInt32(h, 0, g_slices[j].t);
        OSWriteBigInt32(h, 4, g_slices[j].s);
        OSWriteBigInt32(h, 8, (unsigned)o);
        OSWriteBigInt32(h, 12, (unsigned)g_slices[j].n);
        OSWriteBigInt32(h, 16, g_slices[j].al);
        if (pwrite(fd, g_slices[j].p, g_slices[j].n, (off_t)o) != (ssize_t)g_slices[j].n) k = 1;
        o += g_slices[j].n;
    }
    if (asfat && pwrite(fd, hdr, 8 + 20 * (size_t)g_nslices, 0) != 8 + 20 * g_nslices) k = 1;
    if (fchmod(fd, st.st_mode & 0777) || close(fd) || k || rename(tmp, out)) {
        unlink(tmp);
        die("can't write output file", out);
    }
    return 0;
}
