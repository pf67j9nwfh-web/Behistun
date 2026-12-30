/* locq: the C library locales (ported Unix programs, command-line tools) - setlocale for several locales, (gcc -arch
   ppc -o locq locq.c -liconv) localeconv, strtod/printf with a decimal comma, strftime day and month names,
   nl_langinfo, strcoll / strxfrm, wide characters (mbstowcs, towupper, wcwidth), the newlocale/uselocale (_l) calls,
   and iconv between charsets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>
#include <langinfo.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>
#include <xlocale.h>
#include <iconv.h>

int main(void) {
    const char *locs[] = {"C", "en_US.UTF-8", "de_DE.UTF-8", "fr_FR.ISO8859-1", "ja_JP.UTF-8", "ru_RU.KOI8-R",
        "sv_SE.UTF-8", "pt_BR.UTF-8"};
    struct tm t;
    time_t when = 1234567890;
    char b[256];
    int i;
    setvbuf(stdout, 0, _IONBF, 0);
    gmtime_r(&when, &t);
    for (i = 0; i < 8; i++) {
        const char *r = setlocale(LC_ALL, locs[i]);
        struct lconv *lc;
        printf("%-16s set %s", locs[i], r ? "ok" : "no");
        if (!r) {
            printf("\n");
            continue;
        }
        lc = localeconv();
        printf(" point '%s' sep '%s' currency '%s'", lc->decimal_point, lc->thousands_sep, lc->currency_symbol);
        snprintf(b, sizeof b, "%.2f", 1234.5);
        printf(" printf %s", b);
        printf(" strtod(\"2,5\") %g", strtod("2,5", NULL));
        strftime(b, sizeof b, "%A %d %B %Y", &t);
        printf(" date '%s'", b);
        printf(" codeset %s", nl_langinfo(CODESET));
        printf(" yes '%s'\n", nl_langinfo(YESEXPR));
    }
    setlocale(LC_ALL, "de_DE.UTF-8");
    {
        const char *w[] = {"Zebra", "\xc3\xa4pfel", "Apfel",
            "\xc3\x9f"
            "e",
            "apfel", "Ofen", "\xc3\x96l"};
        int k, j;
        const char *tmp;
        for (k = 0; k < 7; k++)
            for (j = k + 1; j < 7; j++)
                if (strcoll(w[j], w[k]) < 0) {
                    tmp = w[k];
                    w[k] = w[j];
                    w[j] = tmp;
                }
        printf("de collation:");
        for (k = 0; k < 7; k++) printf(" %s", w[k]);
        printf("\n");
        printf("strxfrm len %lu\n", (unsigned long)strxfrm(NULL, "\xc3\xa4pfel", 0));
    }
    setlocale(LC_ALL, "en_US.UTF-8");
    {
        wchar_t wb[32];
        size_t n = mbstowcs(wb, "na\xc3\xafve \xe6\x97\xa5\xe6\x9c\xac", 32);
        int k;
        printf("mbstowcs %lu:", (unsigned long)n);
        for (k = 0; k < (int)n; k++) printf(" %04x", (unsigned)wb[k]);
        printf("\n");
        printf("towupper %04x %04x iswalpha %d wcwidth %d %d\n", (unsigned)towupper(0xef), (unsigned)towupper(0x3c3),
            iswalpha(0x65e5) != 0, wcwidth(0x65e5), wcwidth(L'a'));
        n = wcstombs((char *)b, wb, sizeof b);
        printf("wcstombs %lu '%s'\n", (unsigned long)n, b);
    }
    {
        locale_t fr = newlocale(LC_ALL_MASK, "fr_FR.UTF-8", NULL);
        char *e;
        printf("newlocale %d", fr != NULL);
        if (fr) {
            double d = strtod_l("3,25", &e, fr);
            snprintf_l(b, sizeof b, fr, "%.3f", 1.5);
            printf(" strtod_l %g printf_l %s", d, b);
            strftime_l(b, sizeof b, "%a %b", &t, fr);
            printf(" strftime_l '%s'", b);
            freelocale(fr);
        }
        printf("\n");
    }
    {
        const char *pairs[][2] = {{"ISO-8859-1", "UTF-8"}, {"UTF-8", "MACINTOSH"}, {"UTF-8", "SHIFT_JIS"},
            {"UTF-8", "UTF-16BE"}, {"WINDOWS-1251", "UTF-8"}};
        const char *in[] = {"caf\xe9", "caf\xc3\xa9", "\xe6\x97\xa5\xe6\x9c\xac", "A\xc3\xa9", "\xcf\xf0\xe8"};
        int k;
        for (k = 0; k < 5; k++) {
            iconv_t cd = iconv_open(pairs[k][1], pairs[k][0]);
            char out[64], *ip = (char *)in[k], *op = out;
            size_t il = strlen(in[k]), ol = sizeof out;
            int j;
            printf("iconv %s->%s", pairs[k][0], pairs[k][1]);
            if (cd == (iconv_t)-1) {
                printf(" open failed\n");
                continue;
            }
            iconv(cd, &ip, &il, &op, &ol);
            printf(" left %lu out", (unsigned long)il);
            for (j = 0; j < op - out; j++) printf(" %02x", (unsigned char)out[j]);
            printf("\n");
            iconv_close(cd);
        }
    }
    return 0;
}
