/* keypair: SecKeyCreatePair in a temporary keychain of its own (the step of secq that crashed under ppcx) */
#include <stdio.h>
#include <unistd.h>
#include <Security/Security.h>

int main(int argc, char **argv) {
    char path[256];
    SecKeychainRef kc = 0;
    OSStatus st;
    SecKeyRef pub = 0, priv = 0;
    int bits = argc > 1 ? atoi(argv[1]) : 1024;
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(path, sizeof path, "/tmp/keypair-%d.keychain", (int)getpid());
    unlink(path);
    st = SecKeychainCreate(path, 4, "test", FALSE, NULL, &kc);
    printf("create %d\n", (int)st);
    {
        SecKeychainStatus k = 0;
        printf("status %d\n", (int)SecKeychainGetStatus(kc, &k));
    }
    st = SecKeyCreatePair(kc, CSSM_ALGID_RSA, bits, 0, CSSM_KEYUSE_ANY,
        CSSM_KEYATTR_EXTRACTABLE | CSSM_KEYATTR_PERMANENT, CSSM_KEYUSE_ANY,
        CSSM_KEYATTR_SENSITIVE | CSSM_KEYATTR_EXTRACTABLE | CSSM_KEYATTR_PERMANENT, NULL, &pub, &priv);
    printf("pair %d\n", (int)st);
    if (!st) {
        const CSSM_KEY *k = 0;
        SecKeyGetCSSMKey(pub, &k);
        printf("bits %u\n", k ? (unsigned)k->KeyHeader.LogicalKeySizeInBits : 0);
        {
            SecKeychainSearchRef sr = 0;
            SecKeychainItemRef x;
            int n = 0;
            SecKeychainSearchCreateFromAttributes(kc, kSecPrivateKeyItemClass, NULL, &sr);
            while (sr && SecKeychainSearchCopyNext(sr, &x) == 0) {
                n++;
                CFRelease(x);
            }
            printf("private keys %d\n", n);
        }
    }
    printf("delete %d\n", (int)SecKeychainDelete(kc));
    return 0;
}
