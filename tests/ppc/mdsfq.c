/* mdsfq: an MDQuery set up as an Open window's "Search For" item sets one up (DesktopServicesPriv's TNodeQuery:
   matches-support-files, the private matches-only-Finder-files, max count), executed synchronously, then its
   first result's path and FSRef. Under ppcx the query is the host's, the guest's query a dictionary: the private
   calls stored into it (SIGBUS in CFDictionarySetValue, Pages died on Search For > Today). Facts only. */
#include <CoreServices/CoreServices.h>
#include <dlfcn.h>
#include <stdio.h>
extern void MDQuerySetMatchesSupportFiles(MDQueryRef, Boolean);

int main(void) {
    MDQueryRef q =
        MDQueryCreate(NULL, CFSTR("(kMDItemContentModificationDate >= $time.today(-30)) && (true)"), NULL, NULL);
    CFStringRef sc[1] = {kMDQueryScopeHome};
    CFArrayRef scope = CFArrayCreate(NULL, (const void **)sc, 1, &kCFTypeArrayCallBacks);
    void (*onlyfinder)(MDQueryRef, Boolean) =
        (void (*)(MDQueryRef, Boolean))dlsym(RTLD_DEFAULT, "_MDQuerySetMatchesOnlyFinderFiles");
    if (!q) {
        printf("query: none\n");
        return 0;
    }
    MDQuerySetSearchScope(q, scope, 0);
    MDQuerySetMatchesSupportFiles(q, false);
    printf("private call: %s\n", onlyfinder ? "found" : "missing");
    if (onlyfinder) onlyfinder(q, true);
    MDQuerySetMaxCount(q, 100);
    printf("set up: ok\n");
    printf("execute: %s\n", MDQueryExecute(q, kMDQuerySynchronous) ? "ok" : "failed");
    printf("results: %s\n", MDQueryGetResultCount(q) > 0 ? "some" : "none");
    if (MDQueryGetResultCount(q) > 0) {
        MDItemRef it = (MDItemRef)MDQueryGetResultAtIndex(q, 0);
        CFStringRef p = it ? MDItemCopyAttribute(it, kMDItemPath) : NULL;
        FSRef r;
        char b[1024];
        printf("first path: %s\n", p ? "yes" : "none");
        if (p && CFStringGetFileSystemRepresentation(p, b, sizeof b))
            printf("its FSRef: %s\n", FSPathMakeRef((const UInt8 *)b, &r, NULL) == noErr ? "ok" : "failed");
        if (p) CFRelease(p);
    }
    printf("stopped: %s\n", MDQueryIsStopped(q) ? "yes" : "no");
    MDQueryStop(q);
    CFRelease(q);
    CFRelease(scope);
    return 0;
}
