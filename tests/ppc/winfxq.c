/* winfxq - window effects through the window server: background blur, a Core Image filter on a window, a transition,
   a transform, lists of alphas and brightnesses, the sharing state. argv[1]: seconds to stay at each step (default 0).
   gcc -arch ppc winfxq.c -framework ApplicationServices. To see: a half-clear white window with the desktop behind it
   blurred, then the desktop behind it with its colors inverted, then the window at half its size, then a cube turning.
 */
#include <ApplicationServices/ApplicationServices.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
typedef int C;

typedef struct {
    unsigned ver;
    int type, opt;
    int wid;
    float *bg;
} spec_t;

extern C CGSMainConnectionID(void);
extern int CGSNewRegionWithRect(const CGRect *, void **), CGSNewWindow(C, int, float, float, void *, int *),
    CGSOrderWindow(C, int, int, int), CGSReleaseWindow(C, int), CGSSetWindowOpacity(C, int, int),
    CGSSetWindowLevel(C, int, int), CGSNewCIFilterByName(C, CFStringRef, int *),
    CGSSetCIFilterValuesFromDictionary(C, int, CFDictionaryRef), CGSAddWindowFilter(C, int, int, int),
    CGSRemoveWindowFilter(C, int, int), CGSReleaseCIFilter(C, int), CGSNewTransition(C, const spec_t *, int *),
    CGSInvokeTransition(C, int, float), CGSReleaseTransition(C, int), CGSSetWindowTransform(C, int, CGAffineTransform),
    CGSSetWindowListAlpha(C, const int *, int, float, float),
    CGSSetWindowListBrightness(C, const int *, const float *, int), CGSGetWindowAlpha(C, int, float *),
    CGSSetWindowSharingState(C, int, int), CGSGetWindowSharingState(C, int, int *);
extern CGContextRef CGWindowContextCreate(C, int, CFDictionaryRef);
/* (10.5 on) */
static int secs;
static int (*CGSSetWindowBackgroundBlurRadius)(C, int, int);

static void step(const char *s, int r) {
    printf("%s %d\n", s, r);
    fflush(stdout);
    if (secs) sleep(secs);
}

int main(int argc, char **argv) {
    C c = CGSMainConnectionID();
    void *rg;
    int w = 0, f = 0, t = 0, st = -1, r;
    CGRect b = {{0, 0}, {300, 200}};
    CGContextRef x;
    float a = 0, br = -0.5, bg[3] = {0, 0, 0};
    spec_t sp = {0, 7 /* cube */, 1 | 1 << 7 /* left, clear background */, 0, 0};
    CFNumberRef n;
    CFMutableDictionaryRef d;
    float rad = 4;
    *(void **)&CGSSetWindowBackgroundBlurRadius = dlsym(RTLD_DEFAULT, "CGSSetWindowBackgroundBlurRadius");
    secs = argc > 1 ? atoi(argv[1]) : 0;
    CGSNewRegionWithRect(&b, &rg);
    step("window", CGSNewWindow(c, 2, 100, 100, rg, &w));
    CGSSetWindowOpacity(c, w, 0);
    x = CGWindowContextCreate(c, w, NULL);
    CGContextClearRect(x, b);
    CGContextSetRGBFillColor(x, 1, 1, 1, 0.4);
    CGContextFillRect(x, b);
    CGContextFlush(x);
    CGSOrderWindow(c, w, 1, 0);
    step("blur", CGSSetWindowBackgroundBlurRadius(c, w, 12));
    CGSSetWindowBackgroundBlurRadius(c, w, 0);
    r = CGSNewCIFilterByName(c, CFSTR("CIColorInvert"), &f);
    step("filter", r);
    printf("filter id %s\n", f ? "yes" : "no");
    step("add filter", CGSAddWindowFilter(c, w, f, 1));
    step("remove filter", CGSRemoveWindowFilter(c, w, f));
    step("release filter", CGSReleaseCIFilter(c, f));
    f = 0;
    CGSNewCIFilterByName(c, CFSTR("CIGaussianBlur"), &f);
    n = CFNumberCreate(NULL, kCFNumberFloatType, &rad);
    d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(d, CFSTR("inputRadius"), n);
    step("filter values", CGSSetCIFilterValuesFromDictionary(c, f, d));
    step("add filter", CGSAddWindowFilter(c, w, f, 1));
    CGSRemoveWindowFilter(c, w, f);
    CGSReleaseCIFilter(c, f);
    step("transform", CGSSetWindowTransform(c, w, CGAffineTransformMake(2, 0, 0, 2, -200, -200)));
    step("list brightness", CGSSetWindowListBrightness(c, &w, &br, 1));
    step("list alpha", CGSSetWindowListAlpha(c, &w, 1, 0.5, 0));
    CGSGetWindowAlpha(c, w, &a);
    printf("alpha %.2f\n", a);
    CGSGetWindowSharingState(c, w, &st);
    printf("sharing %d\n", st);
    CGSSetWindowSharingState(c, w, 0);
    CGSGetWindowSharingState(c, w, &st);
    printf("sharing %d\n", st);
    sp.wid = w;
    sp.bg = bg;
    r = CGSNewTransition(c, &sp, &t);
    step("transition", r);
    printf("transition id %s\n", t ? "yes" : "no");
    step("invoke", CGSInvokeTransition(c, t, 1));
    usleep(1200000);
    step("release transition", CGSReleaseTransition(c, t));
    step("release", CGSReleaseWindow(c, w));
    return 0;
}
