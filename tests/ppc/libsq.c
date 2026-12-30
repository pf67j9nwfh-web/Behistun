/* libsq: Snow Leopard's own libraries apps link against - zlib, bzip2, libxml2 (parse, XPath, write), sqlite3,
   libcrypto (MD5, SHA1, AES, BN), CommonCrypto (SHA256, HMAC, AES), iconv, ncurses terminfo. Deterministic. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include <bzlib.h>
#include <iconv.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>
#include <sqlite3.h>
#include <openssl/md5.h>
#include <openssl/sha.h>
#include <openssl/aes.h>
#include <openssl/bn.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonCryptor.h>
#include <curses.h>
#include <term.h>

static void hex(const char *l, const unsigned char *d, int n) {
    int i;
    printf("%s ", l);
    for (i = 0; i < n; i++) printf("%02x", d[i]);
    printf("\n");
}

static int cb(void *u, int n, char **v, char **c) {
    int i;
    (void)u;
    for (i = 0; i < n; i++) printf("%s%s=%s", i ? " " : "  row ", c[i], v[i] ? v[i] : "NULL");
    printf("\n");
    return 0;
}

int main(void) {
    static const char text[] =
        "The quick brown fox jumps over the lazy dog. The quick brown fox jumps over the lazy dog. 0123456789";
    unsigned char out[1024], back[1024], md[64];
    uLongf ol = sizeof out, bl = sizeof back;
    unsigned int bo = sizeof out, bb = sizeof back;
    int r;
    printf("zlib %s compress %d", zlibVersion(), compress2(out, &ol, (const Bytef *)text, sizeof text, 9));
    printf(" len %lu", (unsigned long)ol);
    r = uncompress(back, &bl, out, ol);
    printf(" uncompress %d same %d crc32 %08lx adler %08lx\n", r, bl == sizeof text && !memcmp(back, text, bl),
        crc32(0, (const Bytef *)text, sizeof text), adler32(1, (const Bytef *)text, sizeof text));
    {
        z_stream z;
        memset(&z, 0, sizeof z);
        deflateInit2(&z, 6, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY);
        z.next_in = (Bytef *)text;
        z.avail_in = sizeof text;
        z.next_out = out;
        z.avail_out = sizeof out;
        r = deflate(&z, Z_FINISH);
        printf("gzip deflate %d total %lu", r, z.total_out);
        deflateEnd(&z);
        memset(&z, 0, sizeof z);
        inflateInit2(&z, 47);
        z.next_in = out;
        z.avail_in = sizeof out;
        z.next_out = back;
        z.avail_out = sizeof back;
        r = inflate(&z, Z_FINISH);
        printf(" inflate %d same %d\n", r, !memcmp(back, text, sizeof text));
        inflateEnd(&z);
    }
    r = BZ2_bzBuffToBuffCompress((char *)out, &bo, (char *)text, sizeof text, 9, 0, 0);
    printf("bzip2 %d len %u", r, bo);
    r = BZ2_bzBuffToBuffDecompress((char *)back, &bb, (char *)out, bo, 0, 0);
    printf(" decompress %d same %d\n", r, bb == sizeof text && !memcmp(back, text, bb));
    {
        iconv_t cd = iconv_open("UTF-8", "MACINTOSH");
        char in[] = "caf\x8e \xa5 \xd0", o[64], *ip = in, *op = o;
        size_t il = strlen(in), oL = sizeof o;
        r = (int)iconv(cd, &ip, &il, &op, &oL);
        *op = 0;
        hex("iconv MacRoman->UTF-8", (unsigned char *)o, (int)(op - o));
        iconv_close(cd);
        cd = iconv_open("SHIFT_JIS", "UTF-8");
        {
            char j[] = "\xe6\x97\xa5\xe6\x9c\xac";
            ip = j;
            il = strlen(j);
            op = o;
            oL = sizeof o;
            iconv(cd, &ip, &il, &op, &oL);
            hex("iconv UTF-8->SJIS", (unsigned char *)o, (int)(op - o));
            iconv_close(cd);
        }
        cd = iconv_open("UTF-16BE", "ISO-8859-1");
        {
            char j[] = "\xe9t\xe9";
            ip = j;
            il = strlen(j);
            op = o;
            oL = sizeof o;
            iconv(cd, &ip, &il, &op, &oL);
            hex("iconv Latin1->UTF-16BE", (unsigned char *)o, (int)(op - o));
            iconv_close(cd);
        }
    }
    {
        static const char xml[] =
            "<?xml version=\"1.0\"?><lib><book id=\"1\"><t>A</t><p>9.5</p></book><book id=\"2\"><t>B &amp; C</t><p>12</p></book></lib>";
        xmlDocPtr d = xmlReadMemory(xml, sizeof xml - 1, "x.xml", NULL, 0);
        xmlXPathContextPtr x = xmlXPathNewContext(d);
        xmlXPathObjectPtr o = xmlXPathEvalExpression((const xmlChar *)"//book[p>10]/t", x);
        xmlChar *s = o && o->nodesetval && o->nodesetval->nodeNr ? xmlNodeGetContent(o->nodesetval->nodeTab[0]) : 0;
        printf("libxml2 %s parse %s xpath '%s'", LIBXML_DOTTED_VERSION, d ? "ok" : "fail", s ? (char *)s : "-");
        o = xmlXPathEvalExpression((const xmlChar *)"sum(//p)", x);
        printf(" sum %g", o ? o->floatval : -1.0);
        {
            xmlChar *mem;
            int n;
            xmlNewChild(xmlDocGetRootElement(d), NULL, (const xmlChar *)"note", (const xmlChar *)"\xc3\xa9t\xc3\xa9");
            xmlDocDumpMemoryEnc(d, &mem, &n, "ISO-8859-1");
            printf(" dump %d bytes, has latin1 e-acute %d\n", n, strstr((char *)mem, "\xe9t\xe9") != 0);
            xmlFree(mem);
        }
        xmlFreeDoc(d);
    }
    {
        sqlite3 *db;
        char *err = 0;
        sqlite3_stmt *st;
        printf("sqlite %s open %d\n", sqlite3_libversion(), sqlite3_open(":memory:", &db));
        sqlite3_exec(db,
            "create table t(id integer primary key, name text, v real, b blob); insert into t(name,v) values('alpha',1.5); insert into t(name,v) values('beta',2.25); insert into t(name,v) values('gamma',NULL);",
            0, 0, &err);
        sqlite3_exec(db, "select id,name,v,typeof(v) from t order by name desc;", cb, 0, &err);
        sqlite3_prepare_v2(db, "insert into t(name,b) values(?,?)", -1, &st, 0);
        sqlite3_bind_text(st, 1, "\xc3\xa9t\xc3\xa9", -1, SQLITE_STATIC);
        sqlite3_bind_blob(st, 2, "\x00\x01\xff", 3, SQLITE_STATIC);
        r = sqlite3_step(st);
        sqlite3_finalize(st);
        printf("  bind step %d", r);
        sqlite3_exec(db,
            "select name, hex(b), length(name), upper('abc'), round(sum(v),2), count(*) from t where b is not null or 1;",
            cb, 0, &err);
        sqlite3_exec(db,
            "create table f(x); insert into f values(1e308*10); insert into f values(-0.0); insert into f values(1.0/3); select x from f;",
            cb, 0, &err);
        if (err) printf("  err %s\n", err);
        sqlite3_close(db);
    }
    MD5((const unsigned char *)text, strlen(text), md);
    hex("MD5", md, 16);
    SHA1((const unsigned char *)text, strlen(text), md);
    hex("SHA1", md, 20);
    {
        AES_KEY k;
        unsigned char key[16] = "0123456789abcdef", blk[16] = "sixteen byte blk", enc[16], dec[16];
        AES_set_encrypt_key(key, 128, &k);
        AES_encrypt(blk, enc, &k);
        hex("AES-128 ECB", enc, 16);
        AES_set_decrypt_key(key, 128, &k);
        AES_decrypt(enc, dec, &k);
        printf("AES round trip %d\n", !memcmp(dec, blk, 16));
    }
    {
        BIGNUM *a = BN_new(), *b = BN_new(), *m = BN_new(), *res = BN_new();
        BN_CTX *cx = BN_CTX_new();
        char *s;
        BN_dec2bn(&a, "123456789012345678901234567890");
        BN_dec2bn(&b, "65537");
        BN_dec2bn(&m, "1000000007");
        BN_mod_exp(res, a, b, m, cx);
        s = BN_bn2dec(res);
        printf("BN modexp %s", s);
        CRYPTO_free(s);
        BN_mul(res, a, a, cx);
        s = BN_bn2hex(res);
        printf(" square %s\n", s);
        CRYPTO_free(s);
    }
    CC_SHA256(text, (CC_LONG)strlen(text), md);
    hex("CC_SHA256", md, 32);
    CCHmac(kCCHmacAlgSHA1, "key", 3, text, strlen(text), md);
    hex("CCHmac SHA1", md, 20);
    {
        char key[16] = "0123456789abcdef", iv[16] = {0};
        unsigned char enc[128];
        size_t n = 0;
        CCCryptorStatus cs =
            CCCrypt(kCCEncrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, text, 40, enc, sizeof enc, &n);
        printf("CCCrypt AES-CBC %d len %zu", (int)cs, n);
        hex("", enc, 16);
    }
    {
        int e = 0;
        r = setupterm("vt100", 1, &e);
        printf("setupterm vt100 %d cols %d", r, tigetnum("cols"));
        {
            char *s = tigetstr("clear");
            printf(" clear has ESC[ %d\n", s && s != (char *)-1 && strstr(s, "\033[") != 0);
        }
    }
    return 0;
}
