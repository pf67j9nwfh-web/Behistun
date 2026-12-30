/* mdq: Spotlight metadata - MDItemCreate / MDItemCopyAttribute on a file, MDQuery (synchronous) for
   applications and for a name, MDSchema. Prints facts, not machine-specific values. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static const char *s(CFStringRef v) {
    static char b[256];
    if (!v || CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, b, sizeof b, kCFStringEncodingUTF8))
        return "(none)";
    return b;
}

static void q(const char *label, CFStringRef qs) {
    MDQueryRef m = MDQueryCreate(0, qs, NULL, NULL);
    Boolean ok;
    CFIndex n;
    if (!m) {
        printf("%s: no query\n", label);
        return;
    }
    ok = MDQueryExecute(m, kMDQuerySynchronous);
    n = MDQueryGetResultCount(m);
    printf("%s: run %d results %s\n", label, ok, n > 0 ? "some" : "none");
    if (n > 0) {
        MDItemRef it = (MDItemRef)MDQueryGetResultAtIndex(m, 0);
        CFTypeRef p = it ? MDItemCopyAttribute(it, kMDItemPath) : NULL;
        printf("%s: first has a path %d\n", label, p != NULL);
        if (p) CFRelease(p);
    }
    CFRelease(m);
}

int main(void) {
    FILE *f = fopen("/tmp/mdq-probe.txt", "w");
    MDItemRef it;
    CFTypeRef v;
    if (f) {
        fputs("hello spotlight\n", f);
        fclose(f);
    }
    it = MDItemCreate(0, CFSTR("/tmp/mdq-probe.txt"));
    printf("MDItemCreate %s\n", it ? "ok" : "NULL");
    if (it) {
        v = MDItemCopyAttribute(it, kMDItemContentType);
        printf("content type %s\n", s(v));
        if (v) CFRelease(v);
        v = MDItemCopyAttribute(it, kMDItemFSName);
        printf("fs name %s\n", s(v));
        if (v) CFRelease(v);
        v = MDItemCopyAttribute(it, kMDItemContentTypeTree);
        printf("type tree %s\n", v && CFGetTypeID(v) == CFArrayGetTypeID() && CFArrayGetCount(v) > 0 ? "some" : "none");
        if (v) CFRelease(v);
        v = MDItemCopyAttributeNames(it);
        printf("attribute names %s\n", v && CFArrayGetCount(v) > 0 ? "some" : "none");
        if (v) CFRelease(v);
        CFRelease(it);
    }
    it = MDItemCreate(0, CFSTR("/Applications"));
    if (it) {
        v = MDItemCopyAttribute(it, kMDItemContentType);
        printf("folder type %s\n", s(v));
        if (v) CFRelease(v);
        CFRelease(it);
    } else
        printf("folder item NULL\n");
    q("apps query", CFSTR("kMDItemContentType == 'com.apple.application-bundle'"));
    q("name query", CFSTR("kMDItemFSName == 'Finder.app'"));
    v = MDSchemaCopyDisplayNameForAttribute(kMDItemContentType);
    printf("schema name %s\n", v ? "some" : "none");
    if (v) CFRelease(v);
    unlink("/tmp/mdq-probe.txt");
    return 0;
}
