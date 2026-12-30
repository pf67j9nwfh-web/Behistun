/* curs3.c - a QuickDraw cursor with inverted pixels (data 1, mask 0), as classic I-beams use, then one
   with white (data 0, mask 1) and black (data 1, mask 1) pixels. Build: gcc -arch ppc -o curs3 curs3.c -framework
   Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    Rect r = {100, 100, 300, 400};
    WindowRef w;
    Cursor c;
    int i;
    EventRef ev;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
    ShowWindow(w);
    SelectWindow(w);
    /* a vertical inverting bar */
    for (i = 0; i < 16; i++) {
        c.data[i] = 0x0100;
        c.mask[i] = 0x0000;
    }
    c.data[0] = c.data[15] = 0x0EE0;
    c.hotSpot.h = 7;
    c.hotSpot.v = 8;
    for (i = 0; i < 30; i++) {
        if (ReceiveNextEvent(0, NULL, 0.1, true, &ev) == noErr) {
            SendEventToEventTarget(ev, GetEventDispatcherTarget());
            ReleaseEvent(ev);
        }
        if (i == 5) {
            SetCursor(&c);
            printf("SetCursor invert\n");
            fflush(stdout);
        }
        if (i == 15) {
            int k;
            for (k = 0; k < 16; k++) {
                c.data[k] = 0xFF00;
                c.mask[k] = 0xFFFF;
            }
            SetCursor(&c);
            printf("SetCursor black/white\n");
            fflush(stdout);
        }
    }
    return 0;
}
