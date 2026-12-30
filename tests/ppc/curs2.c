/* curs2.c - every theme cursor (SetThemeCursor 0..22) in turn, each named on stderr before it is set
   (ppcx with PPCX_CGSTRACE=1: which window server call each one makes; 10.6's com.apple.cursor.N names).
   Build: gcc -arch ppc -mmacosx-version-min=10.4 -o curs2 curs2.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    Rect r = {100, 100, 300, 400};
    WindowRef w;
    int i;
    EventRef ev;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
    ShowWindow(w);
    SelectWindow(w);
    for (i = 0; i < 30; i++) {
        if (ReceiveNextEvent(0, NULL, 0.05, true, &ev) == noErr) {
            SendEventToEventTarget(ev, GetEventDispatcherTarget());
            ReleaseEvent(ev);
        }
        if (i >= 5 && i - 5 <= 22) {
            fprintf(stderr, "theme %d\n", i - 5);
            SetThemeCursor(i - 5);
        }
    }
    return 0;
}
