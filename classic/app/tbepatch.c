/* tbepatch <TruBlueEnvironment of 10.4> <out>: imports that later systems' libraries don't have are looked up
 * dynamically (bhost.dylib and tbeshim.dylib have them). Nothing else changes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static int bad(const char *s) {
    fprintf(stderr, "tbepatch: %s\n", s);
    return 1;
}

/* tbepatch IN OUT: copies TruBlueEnvironment, and in the copy has four functions looked up in any library (which
   lets tbeshim supply them). Writes OUT only if all four were found. */
int main(int c, char **v) {
    static const char *want[] = {
        "__CFTimeZoneGetNextDSTSwitch", "_CGSRetainGenericObj", "__FSSetBlueBoxVolume", "_CPLAddPrinterToClassic"};
    uint8_t *b;
    size_t n, off = 28;
    FILE *f;
    unsigned i, k, e, found = 0;
    char t[1100];
    if (c != 3 || !(f = fopen(v[1], "rb"))) return bad("usage: tbepatch <TruBlueEnvironment> <out>");
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    b = malloc(n + 1);
    b[n] = 0;
    if (fread(b, 1, n, f) != n) return bad("can't be read");
    fclose(f);
    if (n < 28 || r32(b) != 0xfeedface || r32(b + 4) != 18) return bad("not a PowerPC program");
    for (i = r32(b + 16); i && off + 24 <= n; i--) {
        if (r32(b + off) == 2) { /* LC_SYMTAB */
            size_t sym = r32(b + off + 8), ns = r32(b + off + 12), str = r32(b + off + 16);
            if (sym + 12 * ns > n) return bad("damaged");
            for (e = 0; e < ns; e++) {
                uint8_t *s = b + sym + 12 * e;
                size_t q = str + r32(s);
                /* DYNAMIC_LOOKUP_ORDINAL */
                if (q < n && !(s[4] & 0x0e))
                    for (k = 0; k < 4; k++)
                        if (!strcmp((char *)b + q, want[k])) {
                            s[6] = 0xfe;
                            found |= 1 << k;
                        }
            }
        }
        off += r32(b + off + 4);
    }
    if (found != 15) return bad("imports not found");
    snprintf(t, sizeof t, "%s.new", v[2]);
    if (!(f = fopen(t, "wb")) || fwrite(b, 1, n, f) != n || fclose(f) || chmod(t, 0755) || rename(t, v[2]))
        return bad("can't be written");
    return 0;
}
