/* wintest: a Carbon window drawn with QuickDraw and CoreGraphics, shown for a few seconds while
   the event loop runs; mouse and key events and menu commands are printed. (ppcx window server bring-up)
   Build (10.6): gcc -arch ppc -o wintest wintest.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

static OSStatus draw(EventHandlerCallRef next, EventRef ev, void *ud) {
    CGContextRef cg = 0;
    Rect r;
    (void)next;
    (void)ud;
    WindowRef w = (WindowRef)ud;
    SetPortWindowPort(w);
    GetWindowPortBounds(w, &r);
    RGBColor blue = {0x2000, 0x4000, 0xc000};
    RGBForeColor(&blue);
    PaintRect(&r);
    if (QDBeginCGContext(GetWindowPort(w), &cg) == noErr) {
        CGContextSetRGBFillColor(cg, 1, 0.8, 0, 1);
        CGContextFillRect(cg, CGRectMake(40, 40, 160, 80));
        CGContextSelectFont(cg, "Helvetica", 24, kCGEncodingMacRoman);
        CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
        CGContextShowTextAtPoint(cg, 40, 150, "Hello from ppcx", 15);
        QDEndCGContext(GetWindowPort(w), &cg);
    }
    QDFlushPortBuffer(GetWindowPort(w), NULL);
    printf("drawn\n");
    fflush(stdout);
    return noErr;
}

static OSStatus input(EventHandlerCallRef next, EventRef ev, void *ud) {
    UInt32 cl = GetEventClass(ev), k = GetEventKind(ev);
    (void)ud;
    printf(
        "event class '%c%c%c%c' kind %u\n", (char)(cl >> 24), (char)(cl >> 16), (char)(cl >> 8), (char)cl, (unsigned)k);
    fflush(stdout);
    return CallNextEventHandler(next, ev);
}

static OSStatus command(EventHandlerCallRef next, EventRef ev, void *ud) {
    HICommand hc;
    (void)ud;
    GetEventParameter(ev, kEventParamDirectObject, typeHICommand, NULL, sizeof hc, NULL, &hc);
    printf("command '%c%c%c%c'\n", (char)(hc.commandID >> 24), (char)(hc.commandID >> 16), (char)(hc.commandID >> 8),
        (char)hc.commandID);
    fflush(stdout);
    if (hc.commandID == 'helo') return noErr;
    return CallNextEventHandler(next, ev);
}

static void quit(EventLoopTimerRef t, void *ud) {
    (void)t;
    (void)ud;
    QuitApplicationEventLoop();
}

int main(int argc, char **argv) {
    WindowRef w;
    Rect b = {100, 100, 340, 500};
    EventTypeSpec dt = {kEventClassWindow, kEventWindowDrawContent};
    EventTypeSpec in[] = {{kEventClassMouse, kEventMouseDown}, {kEventClassMouse, kEventMouseUp},
        {kEventClassKeyboard, kEventRawKeyDown}};
    double secs = argc > 1 ? atof(argv[1]) : 5;
    {
        OSStatus e = CreateNewWindow(
            kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &b, &w);
        printf("CreateNewWindow %d\n", (int)e);
        fflush(stdout);
    }
    SetWindowTitleWithCFString(w, CFSTR("ppcx window"));
    InstallWindowEventHandler(w, NewEventHandlerUPP(draw), 1, &dt, w, NULL);
    InstallApplicationEventHandler(NewEventHandlerUPP(input), 3, in, NULL, NULL);
    { /* a menu: "Test" with Hello (Cmd-E) and Other */
        MenuRef m;
        EventTypeSpec cs = {kEventClassCommand, kEventCommandProcess};
        CreateNewMenu(128, 0, &m);
        SetMenuTitleWithCFString(m, CFSTR("Test"));
        AppendMenuItemTextWithCFString(m, CFSTR("Hello"), 0, 'helo', NULL);
        SetMenuItemCommandKey(m, 1, false, 'E');
        AppendMenuItemTextWithCFString(m, CFSTR("Other"), 0, 'othr', NULL);
        InsertMenu(m, 0);
        DrawMenuBar();
        InstallApplicationEventHandler(NewEventHandlerUPP(command), 1, &cs, NULL, NULL);
    }
    ShowWindow(w);
    printf("shown\n");
    fflush(stdout);
    InstallEventLoopTimer(GetMainEventLoop(), secs, 0, NewEventLoopTimerUPP(quit), NULL, NULL);
    RunApplicationEventLoop();
    printf("done\n");
    return 0;
}
