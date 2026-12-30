/* idleq: time since the last input event, and secure event input.
   Build (Snow Leopard): gcc-4.0 -arch ppc -O1 -isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4 -o
   idleq idleq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>
extern double CGSSecondsSinceLastInputEvent(unsigned long type);

static const char *fine(double d) {
    return d >= 0 && d < 1e8 ? "sensible" : "not";
}

int main(void) {
    double a, b, m;
    ProcessSerialNumber psn;
    GetCurrentProcess(&psn);
    a = CGSSecondsSinceLastInputEvent(0xffffffffu);
    usleep(400000);
    b = CGSSecondsSinceLastInputEvent(0xffffffffu);
    printf("any input: %s, %s; %s\n", fine(a), fine(b),
        b < a || (b - a > .3 && b - a < 1.5) ? "it counts" : "it does not count");
    m = CGSSecondsSinceLastInputEvent(kCGEventMouseMoved);
    printf("mouse moved: %s, not later than any input %d\n", fine(m), m >= b - .1);
    a = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType);
    usleep(400000);
    b = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType);
    printf("event source: %s, %s; %s\n", fine(a), fine(b),
        b < a || (b - a > .3 && b - a < 1.5) ? "it counts" : "it does not count");
    printf("secure input at the start %d\n", IsSecureEventInputEnabled());
    printf("enable %d", (int)EnableSecureEventInput());
    usleep(200000);
    printf(", then %d\n", IsSecureEventInputEnabled());
    printf("again %d", (int)EnableSecureEventInput());
    printf(", disable %d", (int)DisableSecureEventInput());
    usleep(200000);
    printf(", still %d\n", IsSecureEventInputEnabled());
    printf("disable %d", (int)DisableSecureEventInput());
    usleep(200000);
    printf(", then %d\n", IsSecureEventInputEnabled());
    printf("disable once more %d\n", (int)DisableSecureEventInput());
    return 0;
}
