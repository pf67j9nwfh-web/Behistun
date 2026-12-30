/* osfq2: more frameworks no other probe touches - OSAKit (compile and run AppleScript), JavaScriptCore (the C
   API), LatentSemanticMapping (train and evaluate a small map), Tcl (an interpreter), ServiceManagement (read
   job dictionaries), PCSC (smart-card context). Read-only; deterministic lines.
   gcc -arch ppc -O1 -o osfq2 osfq2.m -framework Foundation -framework OSAKit -framework JavaScriptCore
       -framework LatentSemanticMapping -framework Tcl -framework ServiceManagement -framework PCSC */
#import <Foundation/Foundation.h>
#import <OSAKit/OSAKit.h>
#import <JavaScriptCore/JavaScriptCore.h>
#import <LatentSemanticMapping/LatentSemanticMapping.h>
#import <Tcl/tcl.h>
#import <ServiceManagement/ServiceManagement.h>
#import <PCSC/winscard.h>

static void osakit(void) {
    NSDictionary *err = nil;
    OSAScript *s = [[OSAScript alloc]
        initWithSource:@"set x to 6\nreturn ((x * 7) as text) & \" \" & ((count of {1, 2, 3}) as text)"];
    BOOL ok = [s compileAndReturnError:&err];
    NSAppleEventDescriptor *r = ok ? [s executeAndReturnError:&err] : nil;
    printf("OSAKit: compiled %d, result %s, language %s\n", ok, r ? [[r stringValue] UTF8String] : "(none)",
        [[[s language] name] UTF8String]);
    [s release];
}

static void jsc(void) {
    JSGlobalContextRef ctx = JSGlobalContextCreate(NULL);
    JSStringRef src = JSStringCreateWithUTF8CString(
        "var a = [3,1,2].sort(); a.join('-') + ' ' + (6*7) + ' ' + JSON.stringify({k:[1,'x']})");
    JSValueRef ex = NULL, v = JSEvaluateScript(ctx, src, NULL, NULL, 1, &ex);
    char buf[256] = "(exception)";
    if (v && !ex) {
        JSStringRef s = JSValueToStringCopy(ctx, v, NULL);
        JSStringGetUTF8CString(s, buf, sizeof buf);
        JSStringRelease(s);
    }
    printf("JavaScriptCore: %s\n", buf);
    JSStringRelease(src);
    { /* a thrown error comes back as the exception */
        JSStringRef bad = JSStringCreateWithUTF8CString("null.x");
        ex = NULL;
        JSEvaluateScript(ctx, bad, NULL, NULL, 1, &ex);
        printf("JavaScriptCore: exception on null.x %s\n", ex ? "yes" : "no");
        JSStringRelease(bad);
    }
    JSGlobalContextRelease(ctx);
}

static void lsm(void) {
    LSMMapRef m = LSMMapCreate(NULL, 0);
    LSMCategory fruit = LSMMapAddCategory(m), tools = LSMMapAddCategory(m);
    const char *ft[] = {"apple banana cherry pear", "banana mango apple grape", "cherry plum pear peach"};
    const char *tt[] = {"hammer wrench screwdriver saw", "drill saw hammer pliers", "wrench pliers drill chisel"};
    int i;
    OSStatus e = 0;
    for (i = 0; i < 3; i++) {
        LSMTextRef t = LSMTextCreate(NULL, m);
        CFStringRef s = CFStringCreateWithCString(NULL, ft[i], kCFStringEncodingUTF8);
        LSMTextAddWords(t, s, NULL, 0);
        e |= LSMMapAddText(m, t, fruit);
        CFRelease(s);
        CFRelease(t);
        t = LSMTextCreate(NULL, m);
        s = CFStringCreateWithCString(NULL, tt[i], kCFStringEncodingUTF8);
        LSMTextAddWords(t, s, NULL, 0);
        e |= LSMMapAddText(m, t, tools);
        CFRelease(s);
        CFRelease(t);
    }
    e |= LSMMapCompile(m);
    {
        LSMTextRef q = LSMTextCreate(NULL, m);
        CFStringRef s = CFSTR("pear apple plum");
        LSMTextAddWords(q, s, NULL, 0);
        LSMResultRef r = LSMResultCreate(NULL, m, q, 2, 0);
        LSMCategory best = r ? LSMResultGetCategory(r, 0) : 0;
        printf("LatentSemanticMapping: built %d, categories %ld, \"pear apple plum\" -> %s\n", e == 0,
            (long)LSMMapGetCategoryCount(m),
            best == fruit   ? "fruit"
            : best == tools ? "tools"
                            : "?");
        if (r) CFRelease(r);
        CFRelease(q);
    }
    CFRelease(m);
}

static void tcl(void) {
    Tcl_Interp *ip = Tcl_CreateInterp();
    int rc = Tcl_Eval(ip, "set l [lsort {c a b}]; format {%s %d %s} [join $l -] [expr {6*7}] [string toupper tcl]");
    printf("Tcl: %s, %s, version %s\n", rc == TCL_OK ? "ok" : "error", Tcl_GetStringResult(ip), TCL_VERSION);
    Tcl_DeleteInterp(ip);
}

static void sm(void) {
    CFArrayRef a = SMCopyAllJobDictionaries(kSMDomainUserLaunchd);
    printf("ServiceManagement: user jobs %s\n", a && CFArrayGetCount(a) > 0 ? "some" : "none");
    if (a && CFArrayGetCount(a) > 0) {
        CFDictionaryRef j0 = CFArrayGetValueAtIndex(a, 0), j1 = NULL;
        CFStringRef l = CFDictionaryGetValue(j0, CFSTR("Label"));
        if (l) j1 = SMJobCopyDictionary(kSMDomainUserLaunchd, l);
        printf("ServiceManagement: first job has a label %d, looked up by it %d, same label %d, has a program %d\n",
            l != NULL, j1 != NULL, j1 && CFEqual(CFDictionaryGetValue(j1, CFSTR("Label")), l),
            j1 && (CFDictionaryGetValue(j1, CFSTR("Program")) || CFDictionaryGetValue(j1, CFSTR("ProgramArguments"))));
        if (j1) CFRelease(j1);
    }
    {
        CFDictionaryRef nj = SMJobCopyDictionary(kSMDomainUserLaunchd, CFSTR("com.behistun.no.such.job"));
        printf("ServiceManagement: unknown job %s\n", nj ? "found" : "NULL");
        if (nj) CFRelease(nj);
    }
    if (a) CFRelease(a);
}

static void pcsc(void) {
    SCARDCONTEXT c = 0;
    int32_t r = SCardEstablishContext(SCARD_SCOPE_SYSTEM, NULL, NULL, &c);
    printf("PCSC: establish %s\n", r == SCARD_S_SUCCESS               ? "ok"
                                   : r == (int32_t)SCARD_E_NO_SERVICE ? "no service"
                                                                      : "error");
    if (r == SCARD_S_SUCCESS) SCardReleaseContext(c);
}

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    osakit();
    jsc();
    lsm();
    tcl();
    sm();
    pcsc();
    printf("done\n");
    [p release];
    return 0;
}
