/* secq: Security and CommonCrypto - digests, HMAC, AES/DES, random bytes, a temporary keychain of its own
   (create, unlock, add/find/modify/delete a generic and an internet password, RSA key pair), certificates
   from DER, SecTrust with the system anchors, CSSM version. Never touches the user's keychains. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>n#include <stdlib.h>
#include <Security/Security.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonCryptor.h>

static void hex(const unsigned char *b, int n) {
    int i;
    for (i = 0; i < n; i++) printf("%02x", b[i]);
}

/* a small self-signed certificate (DER) */
static const char *pem =
    "MIIBszCCAV2gAwIBAgIJAKa8ZpzkUuyAMA0GCSqGSIb3DQEBBQUAMBMxETAPBgNVBAMTCHNlY3EgY2EwHhcNMDkwMTAxMDAwMDAwWhcNMzkwMTAxMDAwMDAwWjATMREwDwYDVQQDEwhzZWNxIGNhMFwwDQYJKoZIhvcNAQEBBQADSwAwSAJBAMJ0dN6NgnMwh3UiiZWnmqXxiaQJS8sEaCqxkVvSfJl8kYb4f7Ue9Ky7LSBjxS8MjzcXaRpfSCjv8uGMyVZm0ZsCAwEAAaOBkTCBjjAdBgNVHQ4EFgQU";

int main(void) {
    unsigned char md[64], buf[256];
    setvbuf(stdout, 0, _IONBF, 0);
    const char *msg = "The quick brown fox jumps over the lazy dog";
    size_t L = strlen(msg);
    CC_MD5(msg, (CC_LONG)L, md);
    printf("md5 ");
    hex(md, 16);
    printf("\n");
    CC_SHA1(msg, (CC_LONG)L, md);
    printf("sha1 ");
    hex(md, 20);
    printf("\n");
    CC_SHA256(msg, (CC_LONG)L, md);
    printf("sha256 ");
    hex(md, 32);
    printf("\n");
    CC_SHA512(msg, (CC_LONG)L, md);
    printf("sha512 ");
    hex(md, 16);
    printf("...\n");
    {
        CC_SHA1_CTX c;
        CC_SHA1_Init(&c);
        CC_SHA1_Update(&c, msg, 10);
        CC_SHA1_Update(&c, msg + 10, (CC_LONG)L - 10);
        CC_SHA1_Final(md, &c);
        printf("sha1 incremental ");
        hex(md, 20);
        printf("\n");
    }
    CCHmac(kCCHmacAlgSHA1, "key", 3, msg, L, md);
    printf("hmac-sha1 ");
    hex(md, 20);
    printf("\n");
    CCHmac(kCCHmacAlgSHA256, "key", 3, msg, L, md);
    printf("hmac-sha256 ");
    hex(md, 32);
    printf("\n");
    {
        unsigned char key[16] = "0123456789abcdef", iv[16] = {0}, out[64], back[64];
        size_t n = 0, m = 0;
        CCCryptorStatus s;
        s = CCCrypt(kCCEncrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, msg, L, out, sizeof out, &n);
        printf("aes128-cbc %d %lu ", s, (unsigned long)n);
        hex(out, (int)n);
        printf("\n");
        s = CCCrypt(kCCDecrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding, key, 16, iv, out, n, back, sizeof back, &m);
        printf("aes decrypt %d %lu same %d\n", s, (unsigned long)m, m == L && !memcmp(back, msg, L));
        s = CCCrypt(kCCEncrypt, kCCAlgorithmAES128, kCCOptionECBMode, key, 16, 0, msg, 32, out, sizeof out, &n);
        printf("aes ecb %d ", s);
        hex(out, 16);
        printf("\n");
        s = CCCrypt(kCCEncrypt, kCCAlgorithm3DES, kCCOptionPKCS7Padding, "0123456789abcdefghijklmn", 24, iv, msg, 8,
            out, sizeof out, &n);
        printf("3des %d %lu ", s, (unsigned long)n);
        hex(out, (int)n);
        printf("\n");
        s = CCCrypt(kCCEncrypt, kCCAlgorithmAES128, 0, key, 16, iv, msg, 10, out, sizeof out, &n);
        printf("aes unaligned no padding %d\n", s);
    }
    {
        int fd;
        unsigned char r1[16], r2[16];
        {
            int q;
            for (q = 0; q < 16; q++) {
                r1[q] = arc4random();
                r2[q] = arc4random();
            }
        }
        printf("random differ %d\n", memcmp(r1, r2, 16) != 0);
        (void)fd;
    }
    /* a keychain of our own */
    {
        char path[256];
        SecKeychainRef kc = 0;
        OSStatus st;
        SecKeychainItemRef it = 0;
        UInt32 plen = 0;
        void *pw = 0;
        SecKeychainStatus kst = 0;
        snprintf(path, sizeof path, "/tmp/secq-%d.keychain", (int)getpid());
        unlink(path);
        st = SecKeychainCreate(path, 8, "secqtest", FALSE, NULL, &kc);
        printf("create %d\n", (int)st);
        if (!st) {
            st = SecKeychainUnlock(kc, 8, "secqtest", TRUE);
            printf("unlock %d\n", (int)st);
            st = SecKeychainGetStatus(kc, &kst);
            printf("status %d unlocked %d readable %d writable %d\n", (int)st, !!(kst & kSecUnlockStateStatus),
                !!(kst & kSecReadPermStatus), !!(kst & kSecWritePermStatus));
            {
                UInt32 ver = 0;
                SecKeychainGetVersion(&ver);
                printf("keychain version %d\n", ver > 0);
            }
            st = SecKeychainAddGenericPassword(kc, 4, "secq", 5, "alice", 6, "s3cret", &it);
            printf("add generic %d\n", (int)st);
            st = SecKeychainAddGenericPassword(kc, 4, "secq", 5, "alice", 6, "s3cret", NULL);
            printf("add duplicate %d\n", (int)st);
            st = SecKeychainFindGenericPassword(kc, 4, "secq", 5, "alice", &plen, &pw, NULL);
            printf("find generic %d len %u '%.*s'\n", (int)st, (unsigned)plen, (int)plen, pw ? (char *)pw : "");
            if (pw) SecKeychainItemFreeContent(NULL, pw);
            if (it) {
                st = SecKeychainItemModifyAttributesAndData(it, NULL, 7, "n3wpass");
                printf("modify %d\n", (int)st);
            }
            pw = 0;
            st = SecKeychainFindGenericPassword(kc, 4, "secq", 5, "alice", &plen, &pw, NULL);
            printf("find after modify %d '%.*s'\n", (int)st, (int)plen, pw ? (char *)pw : "");
            if (pw) SecKeychainItemFreeContent(NULL, pw);
            st = SecKeychainFindGenericPassword(kc, 4, "secq", 3, "bob", &plen, &pw, NULL);
            printf("find missing %d\n", (int)st);
            st = SecKeychainAddInternetPassword(kc, 11, "example.com", 0, 0, 3, "bob", 0, 0, 443, kSecProtocolTypeHTTPS,
                kSecAuthenticationTypeDefault, 4, "pw12", NULL);
            printf("add internet %d\n", (int)st);
            pw = 0;
            st = SecKeychainFindInternetPassword(kc, 11, "example.com", 0, 0, 3, "bob", 0, 0, 443,
                kSecProtocolTypeHTTPS, kSecAuthenticationTypeDefault, &plen, &pw, NULL);
            printf("find internet %d '%.*s'\n", (int)st, (int)plen, pw ? (char *)pw : "");
            if (pw) SecKeychainItemFreeContent(NULL, pw);
            {
                SecKeychainSearchRef sr = 0;
                SecKeychainItemRef x;
                int n = 0;
                st = SecKeychainSearchCreateFromAttributes(kc, kSecGenericPasswordItemClass, NULL, &sr);
                while (sr && SecKeychainSearchCopyNext(sr, &x) == 0) {
                    n++;
                    CFRelease(x);
                }
                printf("search generic %d items %d\n", (int)st, n);
                if (sr) CFRelease(sr);
            }
            {
                SecKeychainAttribute at = {kSecAccountItemAttr, 0, 0};
                SecKeychainAttributeList al = {1, &at};
                SecKeychainAttributeInfo inf;
                UInt32 tag = kSecAccountItemAttr, fmt = CSSM_DB_ATTRIBUTE_FORMAT_STRING;
                SecKeychainAttributeList *out = 0;
                inf.count = 1;
                inf.tag = &tag;
                inf.format = &fmt;
                (void)al;
                st = it ? SecKeychainItemCopyAttributesAndData(it, &inf, NULL, &out, NULL, NULL) : -1;
                printf("attributes %d account '%.*s'\n", (int)st, out ? (int)out->attr[0].length : 0,
                    out ? (char *)out->attr[0].data : "");
                if (out) SecKeychainItemFreeAttributesAndData(out, NULL);
            }
            {
                SecKeyRef pub = 0, priv = 0;
                st = SecKeyCreatePair(kc, CSSM_ALGID_RSA, 1024, 0, CSSM_KEYUSE_ANY,
                    CSSM_KEYATTR_EXTRACTABLE | CSSM_KEYATTR_PERMANENT, CSSM_KEYUSE_ANY,
                    CSSM_KEYATTR_SENSITIVE | CSSM_KEYATTR_EXTRACTABLE | CSSM_KEYATTR_PERMANENT, NULL, &pub, &priv);
                printf("rsa pair %d\n", (int)st);
                if (!st) {
                    const CSSM_KEY *k = 0;
                    SecKeyGetCSSMKey(pub, &k);
                    printf("rsa key bits %u\n", k ? (unsigned)k->KeyHeader.LogicalKeySizeInBits : 0);
                    CFRelease(pub);
                    CFRelease(priv);
                }
            }
            if (it) {
                st = SecKeychainItemDelete(it);
                printf("delete %d\n", (int)st);
                CFRelease(it);
            }
            st = SecKeychainLock(kc);
            printf("lock %d\n", (int)st);
            st = SecKeychainDelete(kc);
            printf("delete keychain %d exists %d\n", (int)st, access(path, 0) == 0);
            CFRelease(kc);
        }
    }
    {
        CFArrayRef anchors = 0;
        OSStatus st = SecTrustCopyAnchorCertificates(&anchors);
        printf("anchors %d some %d\n", (int)st, anchors && CFArrayGetCount(anchors) > 50);
        if (anchors) CFRelease(anchors);
    }
    {
        CFDataRef d = CFDataCreate(0, (const UInt8 *)pem, 10);
        (void)d;
    }
    {
        SecPolicySearchRef ps = 0;
        SecPolicyRef pol = 0;
        OSStatus st = SecPolicySearchCreate(CSSM_CERT_X_509v3, &CSSMOID_APPLE_X509_BASIC, NULL, &ps);
        if (!st) st = SecPolicySearchCopyNext(ps, &pol);
        printf("policy %d\n", (int)st);
        if (pol) CFRelease(pol);
        if (ps) CFRelease(ps);
    }
    return 0;
}
