/* libq: system libraries with fixed inputs - CommonCrypto digests and HMAC, AES-128 CBC, zlib, sqlite3 (in memory),
   libxml2, CFPropertyList XML/binary round trips, CFUUID's format, CFBase64-free hex. Compute-heavy translated code.
   gcc -arch ppc -o libq libq.c -framework CoreFoundation -lz -lsqlite3 -lxml2 -I/usr/include/libxml2 */
#include <CoreFoundation/CoreFoundation.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonCryptor.h>
#include <zlib.h>
#include <sqlite3.h>
#include <libxml/parser.h>
#include <libxml/xpath.h>
#include <stdio.h>
#include <string.h>

static void hex(const char *w, const unsigned char *p, int n) {
    int i;
    printf("%s ", w);
    for (i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}

static int cb(void *u, int n, char **v, char **c) {
    int i;
    (void)u;
    printf("sqlite row:");
    for (i = 0; i < n; i++) printf(" %s=%s", c[i], v[i] ? v[i] : "NULL");
    printf("\n");
    return 0;
}

int main(void) {
    static unsigned char big[1 << 20];
    unsigned char d[64];
    unsigned i;
    const char *msg = "The quick brown fox jumps over the lazy dog";
    for (i = 0; i < sizeof big; i++) big[i] = (unsigned char)(i * 2654435761u >> 24);
    CC_MD5(msg, strlen(msg), d);
    hex("md5", d, 16);
    CC_SHA1(msg, strlen(msg), d);
    hex("sha1", d, 20);
    CC_SHA256(msg, strlen(msg), d);
    hex("sha256", d, 32);
    CC_SHA512(big, sizeof big, d);
    hex("sha512 1MB", d, 64);
    CCHmac(kCCHmacAlgSHA256, "key", 3, msg, strlen(msg), d);
    hex("hmac-sha256", d, 32);
    {
        unsigned char key[16] = "0123456789abcdef", iv[16] = {0}, out[64], back[64];
        size_t n = 0, m = 0;
        CCCryptorStatus s = CCCrypt(
            kCCEncrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, msg, strlen(msg), out, sizeof out, &n);
        printf("aes encrypt %d len %zu\n", (int)s, n);
        hex("aes", out, (int)n);
        s = CCCrypt(kCCDecrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, out, n, back, sizeof back, &m);
        printf("aes decrypt %d %s\n", (int)s, m == strlen(msg) && !memcmp(back, msg, m) ? "same" : "differs");
    }
    {
        static unsigned char z[1 << 21], u[1 << 20];
        uLongf zl = sizeof z, ul = sizeof u;
        int e = compress2(z, &zl, big, sizeof big, 9);
        printf("zlib compress %d %lu bytes crc %08lx adler %08lx\n", e, (unsigned long)zl, crc32(0, big, sizeof big),
            adler32(1, big, sizeof big));
        e = uncompress(u, &ul, z, zl);
        printf("zlib uncompress %d %s\n", e, ul == sizeof big && !memcmp(u, big, ul) ? "same" : "differs");
    }
    {
        sqlite3 *db;
        char *err = 0;
        sqlite3_open(":memory:", &db);
        sqlite3_exec(db,
            "create table t(a integer, b text, c real); insert into t values(1,'one',1.5); insert into t values(2,'two',2.25); insert into t values(3,'three',-0.125);"
            "create index i on t(b);",
            0, 0, &err);
        sqlite3_exec(
            db, "select a, upper(b) as b, c*2 as c2, length(b) as l from t where a >= 2 order by b desc;", cb, 0, &err);
        sqlite3_exec(db, "select count(*) as n, sum(a) as s, round(avg(c),4) as av, group_concat(b,'|') as g from t;",
            cb, 0, &err);
        printf("sqlite version %s\n", sqlite3_libversion() ? "present" : "missing");
        sqlite3_close(db);
    }
    {
        const char *x = "<root><item id='1'>alpha</item><item id='2'>beta &amp; gamma</item><n>42</n></root>";
        xmlDocPtr doc = xmlReadMemory(x, (int)strlen(x), "t.xml", 0, 0);
        xmlXPathContextPtr ctx = xmlXPathNewContext(doc);
        xmlXPathObjectPtr r = xmlXPathEvalExpression((const xmlChar *)"string(//item[@id='2'])", ctx);
        printf("xpath %s\n", r && r->stringval ? (char *)r->stringval : "(none)");
        r = xmlXPathEvalExpression((const xmlChar *)"sum(//n) + count(//item)", ctx);
        printf("xpath number %g\n", r ? r->floatval : -1);
    }
    {
        const void *k[3] = {CFSTR("name"), CFSTR("n"), CFSTR("list")};
        int n = 7;
        double f = 3.25;
        const void *lv[2];
        CFNumberRef nn = CFNumberCreate(0, kCFNumberIntType, &n);
        CFNumberRef ff = CFNumberCreate(0, kCFNumberDoubleType, &f);
        lv[0] = ff;
        lv[1] = CFSTR("x");
        CFArrayRef l = CFArrayCreate(0, lv, 2, &kCFTypeArrayCallBacks);
        const void *v[3] = {CFSTR("caf\\u00e9"), nn, l};
        CFDictionaryRef dct =
            CFDictionaryCreate(0, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDataRef xml = CFPropertyListCreateXMLData(0, dct),
                  bin = CFPropertyListCreateData(0, dct, kCFPropertyListBinaryFormat_v1_0, 0, 0);
        CFPropertyListRef a = CFPropertyListCreateWithData(0, xml, 0, 0, 0),
                          b = CFPropertyListCreateWithData(0, bin, 0, 0, 0);
        printf("plist xml %ld bytes, binary %ld bytes, round trips %s %s\n", (long)CFDataGetLength(xml),
            (long)CFDataGetLength(bin), CFEqual(a, dct) ? "equal" : "differ", CFEqual(b, dct) ? "equal" : "differ");
    }
    {
        CFUUIDRef u = CFUUIDCreate(0);
        CFStringRef s = CFUUIDCreateString(0, u);
        char b[64];
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingASCII);
        printf("uuid format %s\n", strlen(b) == 36 && b[8] == '-' && b[14] == '4' ? "v4 ok" : b);
    }
    return 0;
}
