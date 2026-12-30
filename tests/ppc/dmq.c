/* dmq: display mode queries games make (no switching) - CGDisplayAvailableModes / CurrentMode / BestModeFor-
   Parameters (10.5 dictionaries), CGDisplayCopyAllDisplayModes / CopyDisplayMode (10.6 objects), bits per pixel,
   refresh, CGDisplayIsMain / IsActive / IsOnline, gamma table, UpdateSystemActivity.
   gcc -arch ppc -o dmq dmq.c -framework ApplicationServices -framework CoreServices */
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <stdio.h>

static long num(CFDictionaryRef d, CFStringRef k) {
    long v = -1;
    CFNumberRef n = d ? CFDictionaryGetValue(d, k) : 0;
    if (n) CFNumberGetValue(n, kCFNumberLongType, &v);
    return v;
}

int main(void) {
    CGDirectDisplayID m = CGMainDisplayID();
    CFArrayRef modes = CGDisplayAvailableModes(m);
    CFDictionaryRef cur = CGDisplayCurrentMode(m), best;
    boolean_t exact = 0;
    printf("available modes %s current %s width matches %d bpp %ld\n",
        modes ? (CFArrayGetCount(modes) > 0 ? "some" : "empty") : "NULL", cur ? "yes" : "NULL",
        cur ? num(cur, kCGDisplayWidth) == (long)CGDisplayPixelsWide(m) : -1, num(cur, kCGDisplayBitsPerPixel));
    best = CGDisplayBestModeForParameters(m, 32, 640, 480, &exact);
    printf(
        "best for 640x480x32 %s width>=640 %d\n", best ? "yes" : "NULL", best ? num(best, kCGDisplayWidth) >= 640 : -1);
    {
        CFArrayRef all = CGDisplayCopyAllDisplayModes(m, NULL);
        CGDisplayModeRef cm = CGDisplayCopyDisplayMode(m);
        CFStringRef enc = cm ? CGDisplayModeCopyPixelEncoding(cm) : 0;
        printf("all modes %s current mode %s width matches %d encoding %s\n",
            all ? (CFArrayGetCount(all) ? "some" : "empty") : "NULL", cm ? "yes" : "NULL",
            cm ? CGDisplayModeGetWidth(cm) == CGDisplayPixelsWide(m) : -1,
            enc ? (CFStringFind(enc, CFSTR("RRRRRRRR"), 0).length ? "32-bit" : "other") : "NULL");
    }
    printf("main %d active %d online %d bpp %ld\n", CGDisplayIsMain(m), CGDisplayIsActive(m), CGDisplayIsOnline(m),
        (long)CGDisplayBitsPerPixel(m));
    {
        CGGammaValue r[256], g[256], b[256];
        uint32_t n = 0;
        CGError e = CGGetDisplayTransferByTable(m, 256, r, g, b, &n);
        printf("gamma table %d entries %s\n", e, n ? "some" : "none");
    }
    printf("UpdateSystemActivity %d\n", UpdateSystemActivity(UsrActivity));
    return 0;
}
