/* keystate: keys and buttons this Mac thinks are down (combined session and HID states), and the modifier flags */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(void) {
    int k;
    printf("flags session %#llx hid %#llx\n",
        (unsigned long long)CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState),
        (unsigned long long)CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState));
    for (k = 0; k < 128; k++) {
        int s = CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, (CGKeyCode)k),
            h = CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, (CGKeyCode)k);
        if (s || h) printf("key %d down (session %d hid %d)\n", k, s, h);
    }
    for (k = 0; k < 5; k++)
        if (CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, (CGMouseButton)k))
            printf("button %d down\n", k);
    return 0;
}
