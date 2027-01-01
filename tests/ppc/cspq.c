/* cspq: CSSM's own modules - the digests, a cipher, random numbers and keys of Apple's CSP, used directly
   (Office 2008's Setup Assistant, ExtendScript Toolkit CS4). gcc -arch ppc -o cspq cspq.c -framework Security */
#include <Security/Security.h>
#include <stdio.h>
#include <string.h>

static void *m_alloc(CSSM_SIZE n, void *r) { return malloc(n); }
static void m_free(void *p, void *r) { free(p); }
static void *m_realloc(void *p, CSSM_SIZE n, void *r) { return realloc(p, n); }
static void *m_calloc(uint32 k, CSSM_SIZE n, void *r) { return calloc(k, n); }

static void hex(const char *t, const CSSM_DATA *d) {
    CSSM_SIZE i;
    printf("%s:", t);
    for (i = 0; i < d->Length; i++) printf(" %02x", d->Data[i]);
    printf("\n");
}

int main(void) {
    CSSM_VERSION v = {2, 0};
    CSSM_GUID me = {0x7e2a, 1, 2, {3, 4, 5, 6, 7, 8, 9, 10}};
    CSSM_PVC_MODE pvc = CSSM_PVC_NONE;
    CSSM_API_MEMORY_FUNCS mem = {m_alloc, m_free, m_realloc, m_calloc, NULL};
    CSSM_CSP_HANDLE csp = 0;
    CSSM_CC_HANDLE cc;
    CSSM_ALGORITHMS alg[] = {CSSM_ALGID_MD5, CSSM_ALGID_SHA1, CSSM_ALGID_SHA256};
    CSSM_DATA in = {28, (uint8 *)"The quick brown fox jumps ov"}, out, rem;
    CSSM_KEY key;
    uint8 kb[16], ob[64], rb[64];
    CSSM_SIZE n = 0;
    CSSM_CRYPTO_DATA seed;
    int i;
    CSSM_RETURN e;
    printf("init %d\n", (int)CSSM_Init(&v, CSSM_PRIVILEGE_SCOPE_NONE, &me, CSSM_KEY_HIERARCHY_NONE, &pvc, NULL));
    e = CSSM_ModuleLoad(&gGuidAppleCSP, CSSM_KEY_HIERARCHY_NONE, NULL, NULL);
    printf("load %d\n", (int)e);
    if (e) return 1;
    e = CSSM_ModuleAttach(&gGuidAppleCSP, &v, &mem, 0, CSSM_SERVICE_CSP, 0, CSSM_KEY_HIERARCHY_NONE, NULL, 0, NULL, &csp);
    printf("attach %d\n", (int)e);
    if (e) return 1;
    for (i = 0; i < 3; i++) {
        out.Length = sizeof ob;
        out.Data = ob;
        e = CSSM_CSP_CreateDigestContext(csp, alg[i], &cc);
        if (!e) e = CSSM_DigestData(cc, &in, 1, &out);
        printf("digest %d\n", (int)e);
        hex("  ", &out);
        CSSM_DeleteContext(cc);
    }
    memset(&key, 0, sizeof key);
    for (i = 0; i < 16; i++) kb[i] = i * 7;
    key.KeyHeader.HeaderVersion = CSSM_KEYHEADER_VERSION;
    key.KeyHeader.BlobType = CSSM_KEYBLOB_RAW;
    key.KeyHeader.Format = CSSM_KEYBLOB_RAW_FORMAT_OCTET_STRING;
    key.KeyHeader.AlgorithmId = CSSM_ALGID_RC4;
    key.KeyHeader.KeyClass = CSSM_KEYCLASS_SESSION_KEY;
    key.KeyHeader.LogicalKeySizeInBits = 128;
    key.KeyHeader.KeyAttr = CSSM_KEYATTR_EXTRACTABLE;
    key.KeyHeader.KeyUsage = CSSM_KEYUSE_ANY;
    key.KeyData.Length = 16;
    key.KeyData.Data = kb;
    e = CSSM_CSP_CreateSymmetricContext(csp, CSSM_ALGID_RC4, CSSM_ALGMODE_NONE, NULL, &key, NULL, CSSM_PADDING_NONE, NULL, &cc);
    out.Length = sizeof ob;
    out.Data = ob;
    rem.Length = sizeof rb;
    rem.Data = rb;
    if (!e) e = CSSM_EncryptData(cc, &in, 1, &out, 1, &n, &rem);
    out.Length = n;
    printf("rc4 %d %d\n", (int)e, (int)n);
    hex("  ", &out);
    CSSM_DeleteContext(cc);
    memset(&seed, 0, sizeof seed);
    e = CSSM_CSP_CreateRandomGenContext(csp, CSSM_ALGID_APPLE_YARROW, NULL, 16, &cc);
    out.Length = 0;
    out.Data = NULL;
    if (!e) e = CSSM_GenerateRandom(cc, &out);
    printf("random %d %d\n", (int)e, (int)out.Length);
    CSSM_DeleteContext(cc);
    printf("detach %d\n", (int)CSSM_ModuleDetach(csp));
    printf("unload %d\n", (int)CSSM_ModuleUnload(&gGuidAppleCSP, NULL, NULL));
    return 0;
}
