/* kc2.c - keychain round trip: add, find with data, search, modify, find, delete (ppcx test) */
#include <Security/Security.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    const char *svc = "ppcx-kc-test", *acc = "tester";
    SecKeychainItemRef it = NULL, it2 = NULL;
    UInt32 len = 0;
    void *d = NULL;
    OSStatus e;
    e = SecKeychainAddGenericPassword(NULL, strlen(svc), svc, strlen(acc), acc, 6, "secret", &it);
    printf("Add -> %d item %s\n", (int)e, it ? "yes" : "no");
    e = SecKeychainFindGenericPassword(NULL, strlen(svc), svc, strlen(acc), acc, &len, &d, &it2);
    printf("Find -> %d len %u data %.*s\n", (int)e, (unsigned)len, (int)len, d ? (char *)d : "");
    if (d) SecKeychainItemFreeContent(NULL, d);
    d = NULL;
    {
        SecKeychainAttribute a = {kSecServiceItemAttr, strlen(svc), (void *)svc};
        SecKeychainAttributeList l = {1, &a};
        SecKeychainSearchRef s = NULL;
        SecKeychainItemRef f = NULL;
        int n = 0;
        e = SecKeychainSearchCreateFromAttributes(NULL, kSecGenericPasswordItemClass, &l, &s);
        while (!e && !SecKeychainSearchCopyNext(s, &f)) {
            n++;
            CFRelease(f);
        }
        printf("Search -> %d found %d\n", (int)e, n);
        if (s) CFRelease(s);
    }
    {
        SecKeychainAttribute a = {kSecAccountItemAttr, 0, NULL};
        SecKeychainAttributeList l = {1, &a};
        SecItemClass cls = 0;
        e = SecKeychainItemCopyContent(it2, &cls, &l, &len, &d);
        printf("CopyContent -> %d class %.4s acct %.*s data %.*s\n", (int)e, (char *)&cls, (int)a.length,
            a.data ? (char *)a.data : "", (int)len, d ? (char *)d : "");
        SecKeychainItemFreeContent(&l, d);
        d = NULL;
    }
    e = SecKeychainItemModifyAttributesAndData(it2, NULL, 7, "changed");
    printf("Modify -> %d\n", (int)e);
    e = SecKeychainFindGenericPassword(NULL, strlen(svc), svc, strlen(acc), acc, &len, &d, NULL);
    printf("Find2 -> %d data %.*s\n", (int)e, (int)len, d ? (char *)d : "");
    if (d) SecKeychainItemFreeContent(NULL, d);
    e = SecKeychainItemDelete(it2);
    printf("Delete -> %d\n", (int)e);
    e = SecKeychainFindGenericPassword(NULL, strlen(svc), svc, strlen(acc), acc, NULL, NULL, NULL);
    printf("Find3 -> %d (want -25300)\n", (int)e);
    return 0;
}
