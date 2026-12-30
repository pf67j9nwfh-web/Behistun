/* fontq: font lookup and metrics for the classic Mac fonts - CoreText's PostScript name, ascent, descent and the
   advance of a fixed string at 12 pt (rounded to 1/100 pt), and ATSUI's width of the same string.
   gcc -arch ppc -o fontq fontq.c -framework ApplicationServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <math.h>

int main(void) {
    const char *fn[] = {"LucidaGrande", "Helvetica", "Helvetica-Bold", "Times-Roman", "Courier", "Geneva", "Monaco",
        "Charcoal", "Chicago", "AppleGothic", "HiraKakuPro-W3", "Zapfino", "Symbol", "ZapfDingbatsITC",
        "Optima-Regular", "Palatino-Roman", "AmericanTypewriter", 0};
    CFStringRef txt = CFSTR("Hello, World! 0123 \\u00e9");
    int i;
    for (i = 0; fn[i]; i++) {
        CFStringRef n = CFStringCreateWithCString(0, fn[i], kCFStringEncodingASCII);
        CTFontRef f = CTFontCreateWithName(n, 12.0, 0);
        CFStringRef ps = f ? CTFontCopyPostScriptName(f) : 0;
        char psn[128] = "?";
        CFDictionaryRef at;
        CFAttributedStringRef as;
        CTLineRef ln;
        double w;
        if (ps) CFStringGetCString(ps, psn, sizeof psn, kCFStringEncodingUTF8);
        at = CFDictionaryCreate(0, (const void **)&kCTFontAttributeName, (const void **)&f, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        as = CFAttributedStringCreate(0, txt, at);
        ln = CTLineCreateWithAttributedString(as);
        w = CTLineGetTypographicBounds(ln, 0, 0, 0);
        printf("%-20s ps %-24s asc %.2f desc %.2f width %.2f\n", fn[i], psn, CTFontGetAscent(f), CTFontGetDescent(f),
            floor(w * 100 + 0.5) / 100);
        CFRelease(ln);
        CFRelease(as);
        CFRelease(at);
        if (ps) CFRelease(ps);
        CFRelease(f);
        CFRelease(n);
    }
    {
        ATSUStyle st;
        ATSUTextLayout lay;
        ATSUFontID fid = 0;
        Fixed sz = Long2Fix(12);
        UniChar u[] = {'H', 'e', 'l', 'l', 'o', ',', ' ', 'W', 'o', 'r', 'l', 'd', '!'};
        ATSUAttributeTag tg[2] = {kATSUFontTag, kATSUSizeTag};
        ByteCount bc[2] = {sizeof fid, sizeof sz};
        ATSUAttributeValuePtr vp[2] = {&fid, &sz};
        ATSUTextMeasurement a, b, asc, desc;
        OSStatus e;
        e = ATSUFindFontFromName(
            "Helvetica", 9, kFontFullName, kFontNoPlatformCode, kFontNoScriptCode, kFontNoLanguageCode, &fid);
        printf("ATSUFindFontFromName Helvetica %d %s\n", (int)e, fid ? "found" : "none");
        ATSUCreateStyle(&st);
        ATSUSetAttributes(st, 2, tg, bc, vp);
        ATSUCreateTextLayoutWithTextPtr(u, 0, 13, 13, 1, (UniCharCount[]){13}, &st, &lay);
        e = ATSUGetUnjustifiedBounds(lay, 0, 13, &a, &b, &asc, &desc);
        printf(
            "ATSUI Helvetica 12 width %.2f asc %.2f desc %.2f (%d)\n", Fix2X(b - a), Fix2X(asc), Fix2X(desc), (int)e);
    }
    return 0;
}
