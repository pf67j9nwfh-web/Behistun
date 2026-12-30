/* procq: the Process Manager's view (Carbon): our own process, the front one, the process list, information
   dictionaries; one line each, results only as ok / counts in classes (the processes differ by Mac).
   gcc -arch ppc -o procq procq.c -framework ApplicationServices -framework CoreServices */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    ProcessSerialNumber me = {0, kCurrentProcess}, cur, front, p = {0, kNoProcess};
    pid_t pid = 0;
    Boolean same = 0;
    int n = 0, named = 0, withpid = 0;
    ProcessInfoRec ri;
    Str255 nm;
    CFDictionaryRef d;
    CFStringRef s = 0;
    printf("GetCurrentProcess %d\n", GetCurrentProcess(&cur));
    printf("same as kCurrentProcess %d %s\n", SameProcess(&me, &cur, &same), same ? "yes" : "no");
    printf("GetProcessPID %d %s\n", GetProcessPID(&cur, &pid), pid == getpid() ? "ours" : "other");
    printf("GetFrontProcess %d\n", GetFrontProcess(&front));
    while (!GetNextProcess(&p)) {
        pid_t pp = 0;
        n++;
        memset(&ri, 0, sizeof ri);
        ri.processInfoLength = sizeof ri;
        ri.processName = nm;
        if (!GetProcessInformation(&p, &ri) && nm[0]) named++;
        if (!GetProcessPID(&p, &pp) && pp > 0) withpid++;
    }
    printf("processes %s, all named %s, all with pids %s\n",
        n > 2 ? "several"
        : n   ? "few"
              : "none",
        named == n ? "yes" : "no", withpid == n ? "yes" : "no");
    memset(&ri, 0, sizeof ri);
    ri.processInfoLength = sizeof ri;
    ri.processName = nm;
    printf(
        "GetProcessInformation self %d type %s\n", GetProcessInformation(&cur, &ri), ri.processType ? "set" : "zero");
    d = ProcessInformationCopyDictionary(&cur, kProcessDictionaryIncludeAllInformationMask);
    printf("info dictionary %s", d ? "yes" : "no");
    if (d) {
        const char *k[] = {"PSN", "pid", "LSBackgroundOnly", "FileCreator", "FileType", "IsHiddenAttr",
            "CFBundleExecutable", "Flavor", 0};
        int i;
        for (i = 0; k[i]; i++) {
            CFStringRef ks = CFStringCreateWithCString(0, k[i], kCFStringEncodingASCII);
            printf(" %s:%s", k[i], CFDictionaryContainsKey(d, ks) ? "y" : "n");
            CFRelease(ks);
        }
        CFRelease(d);
    }
    printf("\n");
    printf("CopyProcessName %d\n", CopyProcessName(&cur, &s));
    if (s) CFRelease(s);
    printf("IsProcessVisible %s\n", IsProcessVisible(&cur) ? "yes" : "no");
    return 0;
}
