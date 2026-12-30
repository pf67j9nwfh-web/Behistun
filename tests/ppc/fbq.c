/* fbq - full-screen drawing straight to screen memory (CGDisplayBaseAddress), as SDL 1.2's games did: the display
   captured and switched to 640x480, a picture and a moving square written there for argv[1] seconds (default 2).
   gcc -arch ppc fbq.c -framework ApplicationServices. While it runs: a grey ramp from left to right, red, green and
   blue bars at the top and a white square moving right; nothing else on the screen. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    CGDirectDisplayID d = CGMainDisplayID();
    boolean_t ex = 0;
    int secs = argc > 1 ? atoi(argv[1]) : 2, i, x, y, w = 640, h = 480;
    size_t rb;
    CFDictionaryRef old = CGDisplayCurrentMode(d), m = CGDisplayBestModeForParameters(d, 32, w, h, &ex);
    UInt32 *p;
    printf("mode %s exact %d\n", m ? "found" : "none", ex);
    printf("capture %d\n", CGDisplayCapture(d));
    printf("switch %d\n", CGDisplaySwitchToMode(d, m));
    printf("size %dx%d, %d bits\n", (int)CGDisplayPixelsWide(d), (int)CGDisplayPixelsHigh(d),
        (int)CGDisplayBitsPerPixel(d));
    p = CGDisplayBaseAddress(d);
    rb = CGDisplayBytesPerRow(d);
    printf("address %s, rows long enough %d\n", p ? "yes" : "no", rb >= (size_t)w * 4);
    for (i = 0; p && i < secs * 30; i++) {
        for (y = 0; y < h; y++) {
            UInt32 *r = (UInt32 *)((char *)p + y * rb);
            for (x = 0; x < w; x++) {
                UInt32 g = x * 255 / (w - 1), v = g << 16 | g << 8 | g;
                if (y < 60) v = x < w / 3 ? 0xff0000 : x < 2 * w / 3 ? 0x00ff00 : 0x0000ff;
                if (y >= 200 && y < 260 && x >= i * 4 % (w - 60) && x < i * 4 % (w - 60) + 60) v = 0xffffff;
                r[x] = v;
            }
        }
        usleep(33000);
    }
    if (p)
        printf("read back %06x %06x %06x\n", (unsigned)p[10] & 0xffffff, (unsigned)p[320] & 0xffffff,
            (unsigned)p[630] & 0xffffff);
    CGDisplaySwitchToMode(d, old);
    printf("release %d\n", CGDisplayRelease(d));
    printf("captured %d\n", (int)CGDisplayIsCaptured(d));
    return 0;
}
