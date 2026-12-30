/* dataq: data-processing libraries with deterministic outputs - zlib, bzip2, CommonCrypto digests/HMAC/AES,
   iconv, POSIX regex, libxml2 parse + XPath, CFPropertyList XML/binary round trip, CFStringTransform,
   CFStringNormalize, CFCharacterSet, CFDateFormatter in a fixed zone/locale.
   gcc -arch ppc -o dataq dataq.c -I/usr/include/libxml2 -lz -lbz2 -lxml2 -liconv -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonCryptor.h>
#include <zlib.h>
#include <bzlib.h>
#include <iconv.h>
#include <regex.h>
#include <libxml/parser.h>
#include <libxml/xpath.h>
#include <stdio.h>
#include <string.h>

static void hex(const char *n, const unsigned char *p, int len) {
    int i;
    printf("%s ", n);
    for (i = 0; i < len; i++) printf("%02x", p[i]);
    printf("\n");
}

static void cfp(const char *n, CFStringRef s) {
    char b[512];
    CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s %s\n", n, b);
}

int main(void) {
    static char src[20000];
    int i;
    unsigned char out[30000], back[20000];
    uLongf ol, bl;
    unsigned int bol, bbl;
    for (i = 0; i < (int)sizeof src; i++) src[i] = "the quick brown fox jumps over the lazy dog "[i % 44] ^ (i / 1000);
    ol = sizeof out;
    compress2(out, &ol, (Bytef *)src, sizeof src, 9);
    bl = sizeof back;
    uncompress(back, &bl, out, ol);
    printf("zlib %lu -> %lu back %lu same %d crc32 %08lx adler %08lx\n", (unsigned long)sizeof src, (unsigned long)ol,
        (unsigned long)bl, !memcmp(src, back, sizeof src), crc32(0, (Bytef *)src, sizeof src),
        adler32(1, (Bytef *)src, sizeof src));
    bol = sizeof out;
    BZ2_bzBuffToBuffCompress((char *)out, &bol, src, sizeof src, 9, 0, 0);
    bbl = sizeof back;
    BZ2_bzBuffToBuffDecompress((char *)back, &bbl, (char *)out, bol, 0, 0);
    printf("bzip2 -> %u back %u same %d\n", bol, bbl, !memcmp(src, back, sizeof src));
    {
        unsigned char d[64];
        CC_MD5(src, sizeof src, d);
        hex("md5", d, 16);
        CC_SHA1(src, sizeof src, d);
        hex("sha1", d, 20);
        CC_SHA256(src, sizeof src, d);
        hex("sha256", d, 32);
        CC_SHA512(src, sizeof src, d);
        hex("sha512", d, 64);
        CCHmac(kCCHmacAlgSHA1, "key", 3, src, 100, d);
        hex("hmac-sha1", d, 20);
        {
            unsigned char key[16] = "0123456789abcdef", iv[16] = {0}, enc[128], dec[128];
            size_t el = 0, dl = 0;
            CCCrypt(kCCEncrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, src, 100, enc, sizeof enc, &el);
            hex("aes128-cbc", enc, (int)el);
            CCCrypt(kCCDecrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, enc, el, dec, sizeof dec, &dl);
            printf("aes back %d same %d\n", (int)dl, !memcmp(dec, src, 100));
        }
    }
    {
        iconv_t cd = iconv_open("UTF-16BE", "MACINTOSH");
        char in[] = "caf\x8e \xa5 na\x8fve", *ip = in, ob[64], *op = ob;
        size_t il = strlen(in), oleft = sizeof ob;
        iconv(cd, &ip, &il, &op, &oleft);
        iconv_close(cd);
        hex("iconv mac->utf16be", (unsigned char *)ob, (int)(sizeof ob - oleft));
    }
    {
        regex_t re;
        regmatch_t m[3];
        const char *s = "date: 2009-08-28 build 10A432";
        regcomp(&re, "([0-9]{4})-([0-9]{2})", REG_EXTENDED);
        i = regexec(&re, s, 3, m, 0);
        printf("regex %d %.*s %.*s\n", i, (int)(m[1].rm_eo - m[1].rm_so), s + m[1].rm_so,
            (int)(m[2].rm_eo - m[2].rm_so), s + m[2].rm_so);
        regfree(&re);
    }
    {
        const char *x =
            "<?xml version=\"1.0\"?><lib><book id=\"1\"><t>Dune</t></book><book id=\"2\"><t>Emma</t></book></lib>";
        xmlDocPtr doc = xmlReadMemory(x, (int)strlen(x), "x.xml", 0, 0);
        xmlXPathContextPtr ctx = xmlXPathNewContext(doc);
        xmlXPathObjectPtr o = xmlXPathEvalExpression((xmlChar *)"//book[@id='2']/t/text()", ctx);
        printf("libxml2 %s nodes %d text %s\n", LIBXML_DOTTED_VERSION, o->nodesetval ? o->nodesetval->nodeNr : -1,
            o->nodesetval && o->nodesetval->nodeNr ? (char *)o->nodesetval->nodeTab[0]->content : "-");
        xmlXPathFreeObject(o);
        xmlXPathFreeContext(ctx);
        xmlFreeDoc(doc);
    }
    {
        CFMutableDictionaryRef d =
            CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        int n = 42;
        double f = 2.5;
        CFNumberRef cn = CFNumberCreate(0, kCFNumberIntType, &n), cf = CFNumberCreate(0, kCFNumberDoubleType, &f);
        CFDateRef dt = CFDateCreate(0, 273000000.0);
        CFDictionarySetValue(d, CFSTR("int"), cn);
        CFDictionarySetValue(d, CFSTR("real"), cf);
        CFDictionarySetValue(d, CFSTR("date"), dt);
        CFDictionarySetValue(d, CFSTR("str"), CFSTR("héllo"));
        CFDictionarySetValue(d, CFSTR("bool"), kCFBooleanTrue);
        CFDataRef xml = CFPropertyListCreateXMLData(0, d);
        CFWriteStreamRef ws = CFWriteStreamCreateWithAllocatedBuffers(0, 0);
        CFDataRef bin;
        CFStringRef err = 0;
        CFPropertyListRef p1, p2;
        CFWriteStreamOpen(ws);
        CFPropertyListWriteToStream(d, ws, kCFPropertyListBinaryFormat_v1_0, &err);
        bin = CFWriteStreamCopyProperty(ws, kCFStreamPropertyDataWritten);
        p1 = CFPropertyListCreateFromXMLData(0, xml, 0, 0);
        p2 = CFPropertyListCreateFromXMLData(0, bin, 0, 0);
        printf("plist xml %ld bin %ld equal %d %d\n", (long)CFDataGetLength(xml), (long)CFDataGetLength(bin),
            CFEqual(p1, d), CFEqual(p2, d));
    }
    {
        CFMutableStringRef s = CFStringCreateMutableCopy(0, 0, CFSTR("Straße Ångström Αθήνα"));
        CFMutableStringRef t = CFStringCreateMutableCopy(0, 0, s);
        CFStringTransform(t, 0, kCFStringTransformToLatin, 0);
        CFStringTransform(t, 0, kCFStringTransformStripCombiningMarks, 0);
        cfp("transform", t);
        CFStringNormalize(s, kCFStringNormalizationFormD);
        printf("NFD length %ld\n", (long)CFStringGetLength(s));
        CFStringUppercase(s, 0);
        CFStringNormalize(s, kCFStringNormalizationFormC);
        cfp("upper NFC", s);
    }
    {
        CFTimeZoneRef tz = CFTimeZoneCreateWithName(0, CFSTR("America/Chicago"), 1);
        CFLocaleRef loc = CFLocaleCreate(0, CFSTR("de_DE"));
        CFDateFormatterRef f = CFDateFormatterCreate(0, loc, kCFDateFormatterFullStyle, kCFDateFormatterLongStyle);
        CFDateFormatterSetProperty(f, kCFDateFormatterTimeZone, tz);
        cfp("date de_DE", CFDateFormatterCreateStringWithAbsoluteTime(0, f, 273000000.0));
        CFDateFormatterSetFormat(f, CFSTR("yyyy-MM-dd'T'HH:mm:ss ZZZ EEEE"));
        cfp("date fmt", CFDateFormatterCreateStringWithAbsoluteTime(0, f, 273000000.0));
        printf("dst %d offset %.0f\n", CFTimeZoneIsDaylightSavingTime(tz, 273000000.0),
            CFTimeZoneGetSecondsFromGMT(tz, 273000000.0));
    }
    return 0;
}
