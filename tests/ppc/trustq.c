/* trustq: certificates and trust evaluation done by the program itself (not through SecureTransport):
   a root that both 10.6 and today's macOS trust (DigiCert Global Root CA, to 2031), a self-signed one,
   anchors, and the same root as the only anchor of a trust of its own. */
#include <stdio.h>
#include <Security/Security.h>
#include "dg_der.h"
#include "ss_der.h"

static SecCertificateRef cert(const unsigned char *d, size_t n) {
    CSSM_DATA cd = {n, (uint8 *)d};
    SecCertificateRef c = 0;
    OSStatus st = SecCertificateCreateFromData(&cd, CSSM_CERT_X_509v3, CSSM_CERT_ENCODING_DER, &c);
    if (st) printf("create cert %d\n", (int)st);
    return c;
}

static void eval(const char *what, SecCertificateRef c, CFArrayRef anchors) {
    SecPolicyRef pol = SecPolicyCreateBasicX509();
    SecTrustRef tr = 0;
    SecTrustResultType r = 0;
    OSStatus st;
    CFArrayRef chain = 0;
    CSSM_TP_APPLE_EVIDENCE_INFO *ev = 0;
    st = SecTrustCreateWithCertificates(c, pol, &tr);
    printf("%s: create %d", what, (int)st);
    if (!st && anchors) {
        st = SecTrustSetAnchorCertificates(tr, anchors);
        printf(" anchors set %d", (int)st);
    }
    if (!st) {
        st = SecTrustEvaluate(tr, &r);
        printf(" evaluate %d result %d", (int)st, (int)r);
    }
    if (!st && !SecTrustGetResult(tr, &r, &chain, &ev))
        printf(" chain %ld", chain ? (long)CFArrayGetCount(chain) : -1L);
    printf("\n");
    if (chain) CFRelease(chain);
    if (tr) CFRelease(tr);
    if (pol) CFRelease(pol);
}

int main(void) {
    SecCertificateRef dg = cert(dg_der, sizeof dg_der), ss = cert(ss_der, sizeof ss_der);
    CFStringRef s = 0;
    char b[256];
    setvbuf(stdout, 0, _IONBF, 0);
    if (dg && !SecCertificateCopyCommonName(dg, &s) && s) {
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        printf("common name '%s'\n", b);
        CFRelease(s);
    }
    if (dg) {
        CSSM_DATA d;
        SecCertificateGetData(dg, &d);
        printf("data length %u same %d\n", (unsigned)d.Length,
            d.Length == sizeof dg_der && !memcmp(d.Data, dg_der, d.Length));
    }
    {
        CFArrayRef a = 0;
        OSStatus st = SecTrustCopyAnchorCertificates(&a);
        printf("system anchors %d %s\n", (int)st, a && CFArrayGetCount(a) > 50 ? "many" : "few");
        if (a) CFRelease(a);
    }
    if (dg) eval("digicert root", dg, NULL);
    if (ss) eval("self-signed", ss, NULL);
    if (ss) {
        CFArrayRef one = CFArrayCreate(0, (const void **)&ss, 1, &kCFTypeArrayCallBacks);
        eval("self-signed as its own anchor", ss, one);
        CFRelease(one);
    }
    if (dg) {
        CFArrayRef one = CFArrayCreate(0, (const void **)&ss, 1, &kCFTypeArrayCallBacks);
        eval("digicert with another anchor", dg, one);
        CFRelease(one);
    }
    return 0;
}
