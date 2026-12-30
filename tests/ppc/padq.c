/* a game controller as a keyboard: PPCX_PADKEYS=1 PPCX_PADTEST=12 padq  (see padq.expected.txt; Snow Leopard has
 * nothing like it; a key counts as held for 150 ms, so also just after it is let go) */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    EventTypeSpec t[] = {{kEventClassKeyboard, kEventRawKeyDown}, {kEventClassKeyboard, kEventRawKeyUp},
        {kEventClassKeyboard, kEventRawKeyModifiersChanged}};
    EventRef e;
    int n = 0;
    KeyMap k;
    EventTime end = GetCurrentEventTime() + 20;
    setvbuf(stdout, 0, _IONBF, 0);
    while (n < 6 && GetCurrentEventTime() < end) {
        UInt32 c = 0, m = 0, kd;
        char ch = 0;
        if (ReceiveNextEvent(3, t, 0.5, 1, &e)) continue;
        kd = GetEventKind(e);
        GetEventParameter(e, kEventParamKeyCode, typeUInt32, 0, 4, 0, &c);
        GetEventParameter(e, kEventParamKeyModifiers, typeUInt32, 0, 4, 0, &m);
        GetEventParameter(e, kEventParamKeyMacCharCodes, typeChar, 0, 1, 0, &ch);
        GetKeys(k);
        if (kd == kEventRawKeyModifiersChanged) c = 55;
        printf("%s key %d char %d modifiers %x held %d command %d\n",
            kd == kEventRawKeyDown ? "down"
            : kd == kEventRawKeyUp ? "up"
                                   : "modifiers",
            (int)c, ch, (int)(m & 0xff00), (((UInt8 *)k)[c >> 3] >> (c & 7)) & 1,
            (GetCurrentKeyModifiers() & cmdKey) != 0);
        ReleaseEvent(e);
        n++;
    }
    return 0;
}
