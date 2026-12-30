/* ichatq: a PowerPC program asking iChat things by Apple event (iChat's signature fez!) - nothing is sent to
   anybody: the application's name and version, how many services (accounts) there are, their service types;
   and where Launch Services finds iChat. On Behistun these go to Messages, iChat's successor. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static void ask(const char *label, AEEventClass cl, AEEventID id, const char *params) {
    AppleEvent ev, rep;
    OSErr e;
    char buf[256] = "";
    Size sz = 0;
    DescType t;
    long n = 0;
    e = AEBuildAppleEvent(
        cl, id, typeApplSignature, "fez!", 4, kAutoGenerateReturnID, kAnyTransactionID, &ev, NULL, params);
    if (e) {
        printf("%s: build %d\n", label, e);
        return;
    }
    e = AESendMessage(&ev, &rep, kAEWaitReply | kAENeverInteract, 60 * 30);
    if (e) {
        printf("%s: send %d\n", label, e);
        AEDisposeDesc(&ev);
        return;
    }
    if (!AEGetParamPtr(&rep, keyErrorNumber, typeSInt32, &t, &n, 4, &sz))
        printf("%s: error %ld\n", label, n);
    else if (!AEGetParamPtr(&rep, keyDirectObject, typeUTF8Text, &t, buf, sizeof buf - 1, &sz)) {
        buf[sz] = 0;
        printf("%s: \"%s\"\n", label, buf);
    } else if (!AEGetParamPtr(&rep, keyDirectObject, typeSInt32, &t, &n, 4, &sz))
        printf("%s: %ld\n", label, n);
    else {
        AEDesc d;
        long cnt = 0;
        if (!AEGetParamDesc(&rep, keyDirectObject, typeAEList, &d)) {
            AECountItems(&d, &cnt);
            printf("%s: a list of %ld\n", label, cnt);
            AEDisposeDesc(&d);
        } else
            printf("%s: no result\n", label);
    }
    AEDisposeDesc(&ev);
    AEDisposeDesc(&rep);
}

int main(void) {
    FSRef r;
    CFURLRef u = NULL;
    OSStatus e;
    char path[1024] = "";
    setvbuf(stdout, 0, _IONBF, 0);
    e = LSFindApplicationForInfo('fez!', NULL, NULL, &r, &u);
    if (!e && u) {
        CFURLGetFileSystemRepresentation(u, true, (UInt8 *)path, sizeof path);
        CFRelease(u);
    }
    printf("find fez!: %d %s\n", (int)e, path);
    ask("name", 'core', 'getd', "'----':obj{want:type(prop), form:prop, seld:type(pnam), from:null()}");
    ask("version", 'core', 'getd', "'----':obj{want:type(prop), form:prop, seld:type(vers), from:null()}");
    ask("services", 'core', 'cnte', "'----':null(), kocl:type(icsv)");
    ask("service types", 'core', 'getd',
        "'----':obj{want:type(prop), form:prop, seld:type(styp), from:obj{want:type(icsv), form:indx, seld:abso('all '), from:null()}}");
    ask("buddies", 'core', 'cnte', "'----':null(), kocl:type(pres)");
    return 0;
}
