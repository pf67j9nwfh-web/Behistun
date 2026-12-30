/* curs.c - a custom QuickDraw cursor (SetCursor with a 1-bit Cursor record), a theme cursor (SetThemeCursor) and
   InitCursor, in a window; prints what it did. ppcx: PPCX_CGSTRACE=1 shows the window server calls ("[cursor]").
   Build: gcc -arch ppc -mmacosx-version-min=10.4 -o curs curs.c -framework Carbon */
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
    for (i = 0; i < 16; i++) {
        c.data[i] = (i & 1) ? 0xAAAA : 0x5555;
        c.mask[i] = 0xFFFF;
    }
    c.hotSpot.h = 8;
    c.hotSpot.v = 8;
    for (i = 0; i < 40; i++) {
        if (ReceiveNextEvent(0, NULL, 0.1, true, &ev) == noErr) {
            SendEventToEventTarget(ev, GetEventDispatcherTarget());
            ReleaseEvent(ev);
        }
        if (i == 5) {
            SetCursor(&c);
            printf("SetCursor custom\n");
            fflush(stdout);
        }
        if (i == 20) {
            SetThemeCursor(kThemeCrossCursor);
            printf("SetThemeCursor cross\n");
            fflush(stdout);
        }
        if (i == 30) {
            InitCursor();
            printf("InitCursor\n");
            fflush(stdout);
        }
    }
    return 0;
}
