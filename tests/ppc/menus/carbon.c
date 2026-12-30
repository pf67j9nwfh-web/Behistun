/* PowerPC test app for the menus (Carbon). MODE_WNE: WaitNextEvent and MenuSelect, menus adjusted only after the click,
   as many older apps do. Otherwise Carbon events. Every choice and every adjustment goes to $MENULOG (default
   /tmp/menutest.log). */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdarg.h>
static int g_adjust, g_ticks;
static MenuRef g_file, g_live, g_custom, g_ctx;
static WindowRef g_win;

static void tl(const char *f, ...) {
    const char *p = getenv("MENULOG");
    FILE *o = fopen(p ? p : "/tmp/menutest.log", "a");
    va_list a;
    if (!o) return;
    va_start(a, f);
    vfprintf(o, f, a);
    va_end(a);
    fputc('\n', o);
    fclose(o);
}

static MenuRef mk(int id, CFStringRef t) {
    MenuRef m;
    CreateNewMenu(id, 0, &m);
    SetMenuTitleWithCFString(m, t);
    return m;
}

static MenuItemIndex add(MenuRef m, CFStringRef t, MenuItemAttributes a, MenuCommand c) {
    MenuItemIndex i;
    AppendMenuItemTextWithCFString(m, t, a, c, &i);
    return i;
}

static void adjust(const char *why) {
    char b[80];
    CFStringRef s;
    g_adjust++;
    snprintf(b, sizeof b, "Adjusted %d times", g_adjust);
    s = CFStringCreateWithCString(0, b, kCFStringEncodingUTF8);
    SetMenuItemTextWithCFString(g_file, 1, s);
    CFRelease(s);
    if (g_adjust & 1)
        DisableMenuItem(g_file, 2);
    else
        EnableMenuItem(g_file, 2);
    tl("adjust %d (%s)", g_adjust, why);
}

static pascal void mdef(short msg, MenuRef m, Rect *r, Point p, short *w) { /* six colored squares */
    int i;
    RGBColor c;
    Rect q;
    switch (msg) {
    case kMenuSizeMsg:
        SetMenuWidth(m, 120);
        SetMenuHeight(m, 80);
        break;
    case kMenuDrawMsg:
        for (i = 0; i < 6; i++) {
            SetRect(&q, r->left + 40 * (i % 3), r->top + 40 * (i / 3), r->left + 40 * (i % 3) + 38,
                r->top + 40 * (i / 3) + 38);
            c.red = i & 1 ? 65535 : 0;
            c.green = i & 2 ? 65535 : 0;
            c.blue = i & 4 ? 65535 : 20000;
            RGBForeColor(&c);
            PaintRect(&q);
        }
        ForeColor(blackColor);
        break;
    case kMenuFindItemMsg: {
        MenuTrackingData *t = (MenuTrackingData *)w;
        t->itemUnderMouse = t->itemSelected = PtInRect(p, r) ? 1 + (p.h - r->left) / 40 + 3 * ((p.v - r->top) / 40) : 0;
        if (t->itemSelected > 6) t->itemSelected = t->itemUnderMouse = 0;
        break;
    }
    }
}

static OSStatus on(EventHandlerCallRef n, EventRef e, void *u) {
    UInt32 k = GetEventKind(e), cl = GetEventClass(e);
    HICommand h;
    char b[80];
    CFStringRef s;
    if (cl == kEventClassCommand && k == kEventCommandProcess) {
        GetEventParameter(e, kEventParamDirectObject, typeHICommand, 0, sizeof h, 0, &h);
        tl("command %.4s menu %d item %d", (char *)&h.commandID, h.menu.menuRef ? GetMenuID(h.menu.menuRef) : 0,
            h.menu.menuItemIndex);
        return eventNotHandledErr;
    }
    if (cl == kEventClassMenu) {
        MenuRef m;
        GetEventParameter(e, kEventParamDirectObject, typeMenuRef, 0, sizeof m, 0, &m);
        if (k == kEventMenuOpening) tl("opening %d", GetMenuID(m));
        if (k == kEventMenuClosed) tl("closed %d", GetMenuID(m));
        if (k == kEventMenuBeginTracking) tl("begin");
        if (k == kEventMenuEndTracking) tl("end");
        if (k == kEventMenuEnableItems && m == g_file) adjust("enable items");
    }
    if (cl == kEventClassWindow && k == kEventWindowContextualMenuSelect) {
        UInt32 r;
        MenuID id = 0;
        MenuItemIndex i = 0;
        Point p;
        GetGlobalMouse(&p);
        ContextualMenuSelect(g_ctx, p, false, kCMHelpItemNoHelp, 0, 0, &r, (SInt16 *)&id, &i);
        tl("context menu: type %d menu %d item %d", (int)r, id, i);
        return noErr;
    }
    return eventNotHandledErr;
}

static pascal void tick(EventLoopTimerRef t, void *u) {
    char b[40];
    CFStringRef s;
    g_ticks++;
    snprintf(b, sizeof b, "Ticks: %d", g_ticks);
    s = CFStringCreateWithCString(0, b, kCFStringEncodingUTF8);
    SetMenuItemTextWithCFString(g_live, 1, s);
    CFRelease(s);
    if (g_ticks % 4 == 0) add(g_live, CFSTR("New line"), 0, 'newl');
    if (g_ticks % 4 == 2 && CountMenuItems(g_live) > 2) DeleteMenuItem(g_live, CountMenuItems(g_live));
}

int main(void) {
    static const EventTypeSpec ev[] = {{kEventClassCommand, kEventCommandProcess}, {kEventClassMenu, kEventMenuOpening},
        {kEventClassMenu, kEventMenuClosed}, {kEventClassMenu, kEventMenuBeginTracking},
        {kEventClassMenu, kEventMenuEndTracking}, {kEventClassMenu, kEventMenuEnableItems}};
    static const EventTypeSpec wv[] = {{kEventClassWindow, kEventWindowContextualMenuSelect}};
    MenuRef a, v, s, big;
    MenuItemIndex i;
    IconRef ic;
    Rect r = {200, 200, 400, 600};
    MenuDefSpec ds;
    ProcessSerialNumber psn = {0, kCurrentProcess};
    int k;
    char b[40];
    SetFrontProcess(&psn);
    a = mk(1, CFSTR("\x14"));
    add(a, CFSTR("About Menu Test"), 0, 'abou');
    InsertMenu(a, 0);
    g_file = mk(2, CFSTR("File"));
    add(g_file, CFSTR("Adjusted 0 times"), kMenuItemAttrIgnoreMeta, 'adj0');
    add(g_file, CFSTR("On and off"), 0, 'onof');
    i = add(g_file, CFSTR("Open"), 0, 'opnx');
    SetMenuItemCommandKey(g_file, i, false, 'O');
    i = add(g_file, CFSTR("Save"), 0, 'savx');
    SetMenuItemCommandKey(g_file, i, false, 'S');
    i = add(g_file, CFSTR("Save As"), kMenuItemAttrDynamic, 'svas');
    SetMenuItemCommandKey(g_file, i, false, 'S');
    SetMenuItemModifiers(g_file, i, kMenuOptionModifier);
    add(g_file, 0, kMenuItemAttrSeparator, 0);
    i = add(g_file, CFSTR("Page Up (glyph)"), 0, 'pgup');
    SetMenuItemKeyGlyph(g_file, i, kMenuPageUpGlyph);
    i = add(g_file, CFSTR("F5 (glyph)"), 0, 'keF5');
    SetMenuItemKeyGlyph(g_file, i, kMenuF5Glyph);
    SetMenuItemModifiers(g_file, i, kMenuNoCommandModifier);
    InsertMenu(g_file, 0);
    v = mk(3, CFSTR("Looks"));
    i = add(v, CFSTR("Checked"), 0, 'chek');
    CheckMenuItem(v, i, true);
    i = add(v, CFSTR("Dash"), 0, 'dash');
    SetItemMark(v, i, '-');
    i = add(v, CFSTR("Diamond"), 0, 'diam');
    SetItemMark(v, i, diamondMark);
    i = add(v, CFSTR("Icon"), 0, 'icon');
    if (!GetIconRef(kOnSystemDisk, kSystemIconsCreator, kGenericFolderIcon, &ic))
        SetMenuItemIconHandle(v, i, kMenuIconRefType, (Handle)ic);
    i = add(v, CFSTR("Indented"), 0, 'inde');
    SetMenuItemIndent(v, i, 2);
    i = add(v, CFSTR("Bold and italic"), 0, 'bold');
    SetItemStyle(v, i, bold | italic);
    add(v, CFSTR("Header"), kMenuItemAttrSectionHeader, 0);
    add(v, CFSTR("Hidden"), kMenuItemAttrHidden, 'hidn');
    add(v, CFSTR("Disabled"), kMenuItemAttrDisabled, 'disa');
    s = mk(30, CFSTR("Sub"));
    add(s, CFSTR("Inner one"), 0, 'inn1');
    add(s, CFSTR("Inner two"), 0, 'inn2');
    i = add(v, CFSTR("Submenu"), 0, 'subm');
    SetMenuItemHierarchicalMenu(v, i, s);
    InsertMenu(v, 0);
    g_live = mk(4, CFSTR("Live"));
    add(g_live, CFSTR("Ticks: 0"), 0, 'tick');
    add(g_live, CFSTR("Second"), 0, 'seco');
    InsertMenu(g_live, 0);
    ds.defType = kMenuDefProcPtr;
    ds.u.defProc = NewMenuDefUPP(mdef);
    CreateCustomMenu(&ds, 5, 0, &g_custom);
    SetMenuTitleWithCFString(g_custom, CFSTR("Colors"));
    for (k = 0; k < 6; k++) add(g_custom, CFSTR("c"), 0, 'col0' + k);
    InsertMenu(g_custom, 0);
    big = mk(6, CFSTR("Long"));
    for (k = 0; k < 300; k++) {
        snprintf(b, sizeof b, "Line %d", k + 1);
        {
            CFStringRef t = CFStringCreateWithCString(0, b, kCFStringEncodingUTF8);
            add(big, t, 0, 'long');
            CFRelease(t);
        }
    }
    InsertMenu(big, 0);
    g_ctx = mk(7, CFSTR("ctx"));
    add(g_ctx, CFSTR("Context one"), 0, 'ctx1');
    add(g_ctx, CFSTR("Context two"), 0, 'ctx2');
    CreateNewWindow(
        kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &r, &g_win);
    SetWindowTitleWithCFString(g_win, CFSTR("Menu Test"));
    ShowWindow(g_win);
    InstallWindowEventHandler(g_win, NewEventHandlerUPP(on), 1, wv, 0, 0);
    InstallEventLoopTimer(GetMainEventLoop(), 1, 0.5, NewEventLoopTimerUPP(tick), 0, 0);
    DrawMenuBar();
#ifndef MODE_WNE
    InstallApplicationEventHandler(NewEventHandlerUPP(on), 6, ev, 0, 0);
    tl("ready events");
    RunApplicationEventLoop();
#else
    tl("ready wne");
    for (;;) {
        EventRecord e;
        WindowRef w;
        short part;
        long r2;
        if (!WaitNextEvent(everyEvent, &e, 10, 0)) continue;
        if (e.what == kHighLevelEvent) AEProcessAppleEvent(&e);
        if (e.what == keyDown && (e.modifiers & cmdKey)) {
            adjust("key");
            r2 = MenuEvent(&e);
            if (HiWord(r2)) {
                tl("key choice %d %d", HiWord(r2), LoWord(r2));
                if (HiWord(r2) == 1 || (e.message & 255) == 'q') return 0;
                HiliteMenu(0);
            }
        }
        if (e.what != mouseDown) continue;
        part = FindWindow(e.where, &w);
        if (part == inMenuBar) {
            adjust("click");
            r2 = MenuSelect(e.where);
            tl("MenuSelect %d %d", HiWord(r2), LoWord(r2));
            HiliteMenu(0);
        } else if (part == inDrag)
            DragWindow(w, e.where, 0);
        else if (part == inContent) {
            SelectWindow(w);
            tl("content click");
            if (e.modifiers & controlKey) {
                r2 = PopUpMenuSelect(g_ctx, e.where.v, e.where.h, 2);
                tl("PopUpMenuSelect %d %d", HiWord(r2), LoWord(r2));
            }
        }
    }
#endif
    return 0;
}
