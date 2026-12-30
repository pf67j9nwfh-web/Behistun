/* hkq2 (control-option-K; can be pressed with another app in front): a Carbon application with a window registers F6 as
   a hot key (RegisterEventHotKey) and reports kEventHotKeyPressed / kEventRawKeyDown for it; it quits on the hot key or
   after 25 s. GUI test: press F6. */
#include <Carbon/Carbon.h>
#include <stdio.h>
static int g_hot, g_raw;

static OSStatus hk(EventHandlerCallRef h, EventRef e, void *u) {
    EventHotKeyID id;
    GetEventParameter(e, kEventParamDirectObject, typeEventHotKeyID, NULL, sizeof id, NULL, &id);
    printf("hot key pressed: sig %.4s id %u\n", (char *)&id.signature, (unsigned)id.id);
    fflush(stdout);
    g_hot++;
    QuitApplicationEventLoop();
    return noErr;
}

static OSStatus raw(EventHandlerCallRef h, EventRef e, void *u) {
    UInt32 k = 0;
    GetEventParameter(e, kEventParamKeyCode, typeUInt32, NULL, sizeof k, NULL, &k);
    printf("raw key down %u\n", (unsigned)k);
    fflush(stdout);
    g_raw++;
    return eventNotHandledErr;
}

static void tmo(EventLoopTimerRef t, void *u) {
    printf("timed out\n");
    fflush(stdout);
    QuitApplicationEventLoop();
}

int main(void) {
    EventTypeSpec hs = {kEventClassKeyboard, kEventHotKeyPressed}, rs = {kEventClassKeyboard, kEventRawKeyDown};
    EventHotKeyID id = {'BhHk', 6};
    EventHotKeyRef ref = NULL;
    WindowRef w;
    Rect r = {100, 100, 300, 400};
    OSStatus e;
    ProcessSerialNumber psn = {0, kCurrentProcess};
    TransformProcessType(&psn, kProcessTransformToForegroundApplication);
    SetFrontProcess(&psn);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &r, &w);
    SetWindowTitleWithCFString(w, CFSTR("hkq2: press control-option-K"));
    ShowWindow(w);
    SelectWindow(w);
    InstallApplicationEventHandler(NewEventHandlerUPP(hk), 1, &hs, NULL, NULL);
    InstallApplicationEventHandler(NewEventHandlerUPP(raw), 1, &rs, NULL, NULL);
    e = RegisterEventHotKey(kVK_ANSI_K, controlKey | optionKey, id, GetApplicationEventTarget(), 0, &ref);
    printf("RegisterEventHotKey %d\n", (int)e);
    fflush(stdout);
    InstallEventLoopTimer(GetMainEventLoop(), 25, 0, NewEventLoopTimerUPP(tmo), NULL, NULL);
    RunApplicationEventLoop();
    printf("hot %d raw %d\n", g_hot, g_raw);
    if (ref) UnregisterEventHotKey(ref);
    return 0;
}
