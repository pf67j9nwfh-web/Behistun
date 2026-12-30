/* plugq: loading PowerPC plug-in code at run time, as apps with filters and extensions do - dlopen/dlsym and
   dladdr, the old dyld API (NSCreateObjectFileImageFromFile, NSLinkModule, NSLookupSymbolInModule, NSAddImage,
   _dyld_image_count / name), a CFBundle around the plug-in (CFBundleLoadExecutable,
   CFBundleGetFunctionPointerForName), a constructor that ran, data and functions, a vtable, a callback into
   this program, unloading and loading again. The plug-in is plugq.plug beside this program (plugq_plug.c).
   gcc -arch ppc -O1 -o plugq plugq.c -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <libgen.h>
#include <unistd.h>

typedef struct {
    int (*mul)(int, int);
    const char *(*tag)(void);
} plug_vt;

static int twice(int x) {
    return 2 * x;
}

static char plug[1024];

static void use(const char *how, void *h, void *(*sym)(void *, const char *)) {
    int (*add)(int, int) = sym(h, "plug_add");
    double (*sc)(double) = sym(h, "plug_scale");
    const char *(*nm)(void) = sym(h, "plug_name");
    plug_vt *(*tb)(void) = sym(h, "plug_table");
    int (*cb)(int (*)(int)) = sym(h, "plug_call_back");
    int *cnt = sym(h, "plug_counter");
    printf("%-14s symbols %d%d%d%d%d%d", how, add != 0, sc != 0, nm != 0, tb != 0, cb != 0, cnt != 0);
    if (add && sc && nm && tb && cb && cnt)
        printf(", add %d scale %.2f name '%s' vtable %d '%s' callback %d counter %d", add(2, 3), sc(4), nm(),
            tb()->mul(6, 7), tb()->tag(), cb(twice), *cnt);
    printf("\n");
}

static void *dl_sym(void *h, const char *n) {
    return dlsym(h, n);
}

static void *ns_sym(void *m, const char *n) {
    char u[128];
    NSSymbol s;
    snprintf(u, sizeof u, "_%s", n);
    s = NSLookupSymbolInModule((NSModule)m, u);
    return s ? NSAddressOfSymbol(s) : NULL;
}

static void *cf_sym(void *b, const char *n) {
    CFStringRef s = CFStringCreateWithCString(NULL, n, kCFStringEncodingUTF8);
    void *p = CFBundleGetDataPointerForName((CFBundleRef)b, s);
    if (!strcmp(n, "plug_counter")) {
        CFRelease(s);
        return p;
    }
    p = CFBundleGetFunctionPointerForName((CFBundleRef)b, s);
    CFRelease(s);
    return p;
}

int main(int argc, char **argv) {
    char self[1024];
    void *h;
    uint32_t i, n;
    if (argv[0][0] == '/')
        snprintf(self, sizeof self, "%s", argv[0]);
    else {
        char cwd[900];
        getcwd(cwd, sizeof cwd);
        snprintf(self, sizeof self, "%s/%s", cwd, argv[0]);
    }
    snprintf(plug, sizeof plug, "%s/plugq.plug", dirname(self));
    printf("plug-in present %d\n", access(plug, R_OK) == 0);

    /* dlopen */
    h = dlopen(plug, RTLD_NOW | RTLD_LOCAL);
    printf("dlopen %s%s\n", h ? "ok" : "failed ", h ? "" : dlerror());
    if (h) {
        Dl_info di;
        use("dlsym", h, dl_sym);
        if (dladdr(dlsym(h, "plug_add"), &di))
            printf("dladdr: image %s symbol %s\n", strstr(di.dli_fname, "plugq.plug") ? "plugq.plug" : di.dli_fname,
                di.dli_sname);
        for (n = _dyld_image_count(), i = 0; i < n; i++)
            if (strstr(_dyld_get_image_name(i), "plugq.plug")) break;
        printf("in the image list %d\n", i < n);
        printf("dlsym missing %s\n", dlsym(h, "no_such_symbol") ? "found" : "NULL");
        printf("dlclose %d\n", dlclose(h));
        h = dlopen(plug, RTLD_NOW);
        if (h) {
            use("dlopen again", h, dl_sym);
            dlclose(h);
        }
    }
    printf("dlopen of a missing file: %s\n", dlopen("/tmp/no-such-plugq.plug", RTLD_NOW) ? "opened" : "NULL");

    /* the old dyld API */
    {
        NSObjectFileImage img;
        NSObjectFileImageReturnCode rc = NSCreateObjectFileImageFromFile(plug, &img);
        printf("NSCreateObjectFileImageFromFile %d\n", rc);
        if (rc == NSObjectFileImageSuccess) {
            NSModule m = NSLinkModule(img, plug, NSLINKMODULE_OPTION_PRIVATE | NSLINKMODULE_OPTION_RETURN_ON_ERROR);
            printf("NSLinkModule %s, name %s\n", m ? "ok" : "failed",
                m ? (strstr(NSNameOfModule(m), "plugq.plug") ? "plugq.plug" : NSNameOfModule(m)) : "-");
            if (m) {
                use("NSLookupSymbol", m, ns_sym);
                printf("NSUnLinkModule %d\n", NSUnLinkModule(m, NSUNLINKMODULE_OPTION_NONE));
            }
            NSDestroyObjectFileImage(img);
        }
    }

    /* a CFBundle around it: make plugq.bundle in /tmp */
    {
        char cmd[2048];
        CFURLRef u;
        CFBundleRef b;
        snprintf(cmd, sizeof cmd,
            "rm -rf /tmp/plugq.bundle; mkdir -p /tmp/plugq.bundle/Contents/MacOS && cp '%s' /tmp/plugq.bundle/Contents/MacOS/plugq && "
            "printf '<?xml version=\"1.0\" encoding=\"UTF-8\"?>\\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>plugq</string>"
            "<key>CFBundleIdentifier</key><string>io.github.behistun.plugq</string><key>CFBundlePackageType</key><string>BNDL</string>"
            "<key>PlugqValue</key><integer>7</integer></dict></plist>\\n' > /tmp/plugq.bundle/Contents/Info.plist",
            plug);
        system(cmd);
        u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)"/tmp/plugq.bundle", 17, true);
        b = CFBundleCreate(NULL, u);
        printf("CFBundle %s, id %s\n", b ? "made" : "NULL",
            b && CFBundleGetIdentifier(b) ? "io.github.behistun.plugq" : "-");
        if (b) {
            CFNumberRef v = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("PlugqValue"));
            int iv = 0;
            if (v) CFNumberGetValue(v, kCFNumberIntType, &iv);
            CFArrayRef ar = CFBundleCopyExecutableArchitectures(b);
            int pk = kCFBundleExecutableArchitecturePPC;
            CFNumberRef pn = CFNumberCreate(NULL, kCFNumberIntType, &pk);
            printf("info value %d, architectures %ld (ppc %d), loaded %d\n", iv, ar ? CFArrayGetCount(ar) : -1L,
                ar ? CFArrayContainsValue(ar, CFRangeMake(0, CFArrayGetCount(ar)), pn) : 0,
                CFBundleIsExecutableLoaded(b));
            CFRelease(pn);
            if (ar) CFRelease(ar);
            printf("load %d, loaded %d\n", CFBundleLoadExecutable(b), CFBundleIsExecutableLoaded(b));
            use("CFBundle", b, cf_sym);
            CFBundleUnloadExecutable(b);
            printf("after unload loaded %d\n", CFBundleIsExecutableLoaded(b));
            CFRelease(b);
        }
        CFRelease(u);
        system("rm -rf /tmp/plugq.bundle");
    }
    printf("done\n");
    return 0;
}
