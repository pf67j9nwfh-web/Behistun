/* textq: text services with fixed inputs - a date in a fixed time zone and locale, numbers, encodings
   (Mac Roman, Shift-JIS, Latin-1 via CFString and the Text Encoding Converter), normalization, case
   mapping, comparison with UCCompareText and CFStringCompare. gcc -arch ppc -o textq textq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static void pr(const char *w, CFStringRef s) {
    char b[512] = "(null)";
    if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s: %s\n", w, b);
}

int main(void) {
    CFLocaleRef en = CFLocaleCreate(0, CFSTR("en_US")), de = CFLocaleCreate(0, CFSTR("de_DE")),
                ja = CFLocaleCreate(0, CFSTR("ja_JP"));
    CFTimeZoneRef tz = CFTimeZoneCreateWithName(0, CFSTR("America/Chicago"), true);
    CFAbsoluteTime t = 312345678.0; /* 2010-11-23 02:41:18 UTC */
    CFLocaleRef ls[3] = {en, de, ja};
    const char *ln[3] = {"en", "de", "ja"};
    int i;
    for (i = 0; i < 3; i++) {
        CFDateFormatterRef f = CFDateFormatterCreate(0, ls[i], kCFDateFormatterFullStyle, kCFDateFormatterLongStyle);
        CFNumberFormatterRef nf = CFNumberFormatterCreate(0, ls[i], kCFNumberFormatterDecimalStyle);
        CFNumberFormatterRef cf = CFNumberFormatterCreate(0, ls[i], kCFNumberFormatterCurrencyStyle);
        double v = 1234567.891;
        char lab[32];
        CFDateFormatterSetProperty(f, kCFDateFormatterTimeZone, tz);
        snprintf(lab, sizeof lab, "date %s", ln[i]);
        pr(lab, CFDateFormatterCreateStringWithAbsoluteTime(0, f, t));
        snprintf(lab, sizeof lab, "number %s", ln[i]);
        pr(lab, CFNumberFormatterCreateStringWithValue(0, nf, kCFNumberDoubleType, &v));
        snprintf(lab, sizeof lab, "currency %s", ln[i]);
        pr(lab, CFNumberFormatterCreateStringWithValue(0, cf, kCFNumberDoubleType, &v));
    }
    /* Mac Roman: a-umlaut o-umlaut sz ... */
    {
        UInt8 mr[] = {0x8A, 0x9A, 0xA7, 0xC9, 0xD2, 0xD3, 0xE1, 0};
        CFStringRef s = CFStringCreateWithCString(0, (char *)mr, kCFStringEncodingMacRoman);
        pr("macroman", s);
        /* Shift-JIS: nihongo */
        UInt8 sj[] = {0x93, 0xFA, 0x96, 0x7B, 0x8C, 0xEA, 0};
        CFStringRef j = CFStringCreateWithCString(0, (char *)sj, kCFStringEncodingShiftJIS);
        pr("shiftjis", j);
        char back[64];
        CFStringGetCString(j, back, sizeof back, kCFStringEncodingShiftJIS);
        printf("shiftjis round trip %s\n", strcmp(back, (char *)sj) ? "differs" : "same");
        CFMutableStringRef m = CFStringCreateMutableCopy(0, 0, CFSTR("\\u00C5ngstr\\u00F6m \\uFB01 \\u2126"));
        CFMutableStringRef u = CFStringCreateMutable(0, 0);
        CFStringAppend(u, CFSTR("Ångström ﬁ Ω"));
        CFStringNormalize(u, kCFStringNormalizationFormD);
        printf("NFD length %ld\n", (long)CFStringGetLength(u));
        CFStringNormalize(u, kCFStringNormalizationFormKC);
        pr("NFKC", u);
        CFMutableStringRef up = CFStringCreateMutableCopy(0, 0, CFSTR("straße ǅ İi"));
        CFStringUppercase(up, en);
        pr("upper", up);
        (void)m;
    }
    {
        TECObjectRef tec;
        TextEncoding from = CreateTextEncoding(kTextEncodingMacRoman, 0, 0),
                     to = CreateTextEncoding(kTextEncodingUnicodeDefault, 0, kUnicodeUTF8Format);
        UInt8 in[] = {0x8A, 0x9A, 0xA7, 0xC9}, out[64];
        ByteCount ir = 0, ol = 0;
        OSStatus e = TECCreateConverter(&tec, from, to);
        if (!e) e = TECConvertText(tec, in, sizeof in, &ir, out, sizeof out, &ol);
        printf("TEC macroman->utf8 %d read %lu wrote %lu:", (int)e, (unsigned long)ir, (unsigned long)ol);
        {
            ByteCount k;
            for (k = 0; k < ol; k++) printf(" %02x", out[k]);
        }
        printf("\n");
    }
    {
        CFStringRef a = CFSTR("resume"), b = CFSTR("résumé"), c = CFSTR("Resume");
        printf("compare nonliteral %ld, diacritic-insensitive %ld, case-insensitive %ld, localized %ld\n",
            (long)CFStringCompare(a, b, 0), (long)CFStringCompare(a, b, kCFCompareDiacriticInsensitive),
            (long)CFStringCompare(a, c, kCFCompareCaseInsensitive),
            (long)CFStringCompareWithOptionsAndLocale(b, CFSTR("rose"), CFRangeMake(0, 6), kCFCompareLocalized, en));
        UniChar x[] = {'a', 0xE4}, y[] = {'a', 'b'};
        SInt32 order = 0;
        Boolean eq = 0;
        CollatorRef col = 0;
        OSStatus e = UCCreateCollator(0, 0, kUCCollateStandardOptions, &col);
        if (!e) e = UCCompareText(col, x, 2, y, 2, &eq, &order);
        printf("UCCompareText %d order %d\n", (int)e, (int)order);
    }
    return 0;
}
