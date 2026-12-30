/* aeq: AppleScript to other (native) applications - Finder (name of the startup disk's class, whether a
   the Finder by bundle id. Results as classes. gcc -arch ppc -o aeq aeq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

static void run(const char *label, const char *src) {
    ComponentInstance osa = OpenDefaultComponent(kOSAComponentType, kAppleScriptSubtype);
    AEDesc s, r;
    OSAID sid = 0, rid = 0;
    OSAError e;
    char buf[256] = "";
    AECreateDesc(typeChar, src, strlen(src), &s);
    e = OSACompile(osa, &s, kOSAModeNull, &sid);
    if (!e) e = OSAExecute(osa, sid, kOSANullScript, kOSAModeNull, &rid);
    if (!e && rid && !OSADisplay(osa, rid, typeChar, kOSAModeNull, &r)) {
        Size n = AEGetDescDataSize(&r);
        if (n > 255) n = 255;
        AEGetDescData(&r, buf, n);
        buf[n] = 0;
    }
    if (e == -1753 && getenv("AEQ_ERRMSG")) {
        AEDesc m;
        char mb[300] = "";
        if (!OSAScriptError(osa, kOSAErrorMessage, typeChar, &m)) {
            Size n = AEGetDescDataSize(&m);
            if (n > 299) n = 299;
            AEGetDescData(&m, mb, n);
            mb[n] = 0;
        }
        fprintf(stderr, "%s: %s\n", label, mb);
    }
    printf("%s: err %d result %s\n", label, (int)e, e ? "-" : buf);
}

int main(void) {
    run("finder disk kind", "tell application \"Finder\" to get class of startup disk");
    run("finder folder exists", "tell application \"Finder\" to exists folder \"Applications\" of startup disk");
    run("system events", "tell application \"System Events\" to exists process \"Finder\"");
    run("arith in finder tell", "tell application \"Finder\" to return 6 * 7");
    return 0;
}
