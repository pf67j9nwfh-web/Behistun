/* osaq: AppleScript in the process through the OSA API - compile and run small scripts (arithmetic, strings,
   lists, records, do shell script, current date class, path to temporary items), the result as text.
   gcc -arch ppc -o osaq osaq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

static void run(ComponentInstance as, const char *src) {
    AEDesc s, r;
    OSAID id = kOSANullScript, res = kOSANullScript;
    OSAError e;
    char buf[512] = "";
    AECreateDesc(typeChar, src, strlen(src), &s);
    e = OSACompile(as, &s, kOSAModeNull, &id);
    if (!e) e = OSAExecute(as, id, kOSANullScript, kOSAModeNull, &res);
    if (!e && res != kOSANullScript && !OSADisplay(as, res, typeChar, kOSAModeNull, &r)) {
        Size n = AEGetDescDataSize(&r);
        if (n > 500) n = 500;
        AEGetDescData(&r, buf, n);
        buf[n] = 0;
        AEDisposeDesc(&r);
    }
    printf("%-55s -> %d %s\n", src, (int)e, buf);
    if (id != kOSANullScript) OSADispose(as, id);
    if (res != kOSANullScript) OSADispose(as, res);
    AEDisposeDesc(&s);
}

int main(void) {
    ComponentInstance as = OpenDefaultComponent(kOSAComponentType, kAppleScriptSubtype);
    printf("AppleScript component %s\n", as ? "open" : "missing");
    if (!as) return 1;
    run(as, "return 2 + 3 * 4");
    run(as, "return \"ab\" & \"cd\" & (count of \"hello\")");
    run(as, "return {1, 2, \"three\"} & {4}");
    run(as, "set r to {name:\"x\", n:5}\nreturn n of r");
    run(as, "return (do shell script \"echo hello from sh\")");
    run(as, "return class of (current date)");
    run(as, "return (offset of \"c\" in \"abcdef\")");
    run(as, "return ASCII character 65 & (ASCII number \"a\")");
    run(as, "return text item 2 of \"a,b,c\" as string");
    run(as, "set AppleScript's text item delimiters to \",\"\nreturn text item 2 of \"a,b,c\"");
    run(as, "return 10 div 3 & 10 mod 3 & 2 ^ 10");
    run(as, "error \"boom\" number 42");
    run(as, "return (path to temporary items) as string is not \"\"");
    return 0;
}
