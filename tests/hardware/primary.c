/* primary: prints the number of the main display; primary N: makes display N the main one, the others moved along
   (until the next login) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) {
    CGDirectDisplayID d[16], to = c > 1 ? (CGDirectDisplayID)atoi(v[1]) : 0;
    uint32_t n = 0, i;
    CGDisplayConfigRef r;
    CGRect b, a = CGDisplayBounds(to);
    if (c < 2) return printf("%u\n", CGMainDisplayID()) < 0;
    if (!CGDisplayIsActive(to) || CGGetActiveDisplayList(16, d, &n) || CGBeginDisplayConfiguration(&r)) return 1;
    for (i = 0; i < n; i++) {
        b = CGDisplayBounds(d[i]);
        CGConfigureDisplayOrigin(r, d[i], (int32_t)(b.origin.x - a.origin.x), (int32_t)(b.origin.y - a.origin.y));
    }
    return CGCompleteDisplayConfiguration(r, kCGConfigureForSession) != 0;
}
