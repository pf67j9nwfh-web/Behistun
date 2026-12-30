/* keyup KEYCODE...: post a key-up for each (a key a killed test left down), with no modifier flags */
#include <ApplicationServices/ApplicationServices.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int i;
    for (i = 1; i < argc; i++) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)atoi(argv[i]), false);
        CGEventSetFlags(e, 0);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
    }
    return 0;
}
