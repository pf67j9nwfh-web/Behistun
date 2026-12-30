/* hivq: Carbon UI objects in a window that is never shown - HIView controls (push button, check box, static
   text, edit text, slider, popup), values and best sizes, HIViewFindByID, the view hierarchy, an offscreen
   image of the content view; MLTE (TXNCreateObject): text in, lines, find, style runs, undo; the Menu Manager
   (items, command IDs, marks, enabling, submenus) without a menu bar.
   gcc -arch ppc -O1 -o hivq hivq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>

static void cf(const char *w, CFStringRef s) {
    char b[256] = "";
    if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s '%s'\n", w, b);
}

int main(void) {
    WindowRef win;
    Rect wr = {100, 100, 400, 500};
    OSStatus e;
    HIViewRef content, v;
    int i;
    e = CreateNewWindow(
        kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowCompositingAttribute, &wr, &win);
    printf("window %d visible %d\n", (int)e, IsWindowVisible(win));
    SetWindowTitleWithCFString(win, CFSTR("hivq"));
    {
        CFStringRef t = NULL;
        CopyWindowTitleAsCFString(win, &t);
        cf("title", t);
        if (t) CFRelease(t);
    }
    HIViewFindByID(HIViewGetRoot(win), kHIViewWindowContentID, &content);
    printf("content view %d\n", content != NULL);

    /* controls */
    {
        ControlRef b, cb, st, et, sl, pop;
        Rect r;
        HIViewID id = {'hivq', 0};
        SetRect(&r, 10, 10, 110, 30);
        e = CreatePushButtonControl(win, &r, CFSTR("Push"), &b);
        printf("push button %d\n", (int)e);
        SetRect(&r, 10, 40, 150, 58);
        e = CreateCheckBoxControl(win, &r, CFSTR("Check me"), 1, true, &cb);
        printf("check box %d value %d\n", (int)e, (int)GetControl32BitValue(cb));
        SetControl32BitValue(cb, 0);
        printf("check box set 0 -> %d\n", (int)GetControl32BitValue(cb));
        SetRect(&r, 10, 70, 200, 86);
        e = CreateStaticTextControl(win, &r, CFSTR("Label text"), NULL, &st);
        printf("static text %d\n", (int)e);
        SetRect(&r, 10, 100, 200, 116);
        e = CreateEditUnicodeTextControl(win, &r, CFSTR("editable"), false, NULL, &et);
        printf("edit text %d\n", (int)e);
        {
            CFStringRef s = NULL;
            Size got;
            SetControlData(et, kControlEntireControl, kControlEditTextCFStringTag, sizeof(CFStringRef),
                &(CFStringRef){CFSTR("changed text")});
            GetControlData(et, kControlEntireControl, kControlEditTextCFStringTag, sizeof s, &s, &got);
            cf("edit text now", s);
            if (s) CFRelease(s);
        }
        SetRect(&r, 10, 130, 210, 150);
        e = CreateSliderControl(win, &r, 25, 0, 100, kControlSliderPointsDownOrRight, 0, false, NULL, &sl);
        SetControl32BitValue(sl, 140);
        printf("slider %d value clamped %d min %d max %d\n", (int)e, (int)GetControl32BitValue(sl),
            (int)GetControl32BitMinimum(sl), (int)GetControl32BitMaximum(sl));
        {
            MenuRef pm;
            CreateNewMenu(200, 0, &pm);
            AppendMenuItemTextWithCFString(pm, CFSTR("Small"), 0, 0, NULL);
            AppendMenuItemTextWithCFString(pm, CFSTR("Medium"), 0, 0, NULL);
            AppendMenuItemTextWithCFString(pm, CFSTR("Large"), 0, 0, NULL);
            SetRect(&r, 10, 160, 160, 180);
            e = CreatePopupButtonControl(win, &r, CFSTR("Size:"), -12345, false, 0, 0, 0, &pop);
            SetControlData(pop, 0, kControlPopupButtonMenuRefTag, sizeof pm, &pm);
            SetControl32BitMaximum(pop, 3);
            SetControl32BitValue(pop, 2);
            printf(
                "popup %d value %d of %d\n", (int)e, (int)GetControl32BitValue(pop), (int)GetControl32BitMaximum(pop));
        }
        id.id = 7;
        SetControlID(cb, &id);
        {
            HIViewRef f = NULL;
            HIViewFindByID(content, id, &f);
            printf("find by id %s\n", f == cb ? "check box" : "other");
        }
        {
            HIRect best;
            float base;
            HIViewGetOptimalBounds(b, &best, &base);
            printf("push button optimal %.0fx%.0f baseline %s\n", best.size.width, best.size.height,
                base != 0 ? "set" : "0");
        }
        printf("subviews:");
        for (v = HIViewGetFirstSubview(content), i = 0; v; v = HIViewGetNextView(v), i++) {
            ControlKind k;
            GetControlKind(v, &k);
            printf(" %.4s", (char *)&k.kind);
        }
        printf(" (%d)\n", i);
        HIViewSetVisible(st, false);
        printf("static text visible %d, enabled %d\n", HIViewIsVisible(st), HIViewIsEnabled(b, NULL));
        DisableControl(b);
        printf("push button after disable: enabled %d active %d\n", IsControlEnabled(b), IsControlActive(b));
        {
            CGImageRef im = NULL;
            HIRect fr;
            HIViewGetFrame(content, &fr);
            e = HIViewCreateOffscreenImage(content, 0, &fr, &im);
            printf("offscreen image %d %s %zux%zu\n", (int)e, im ? "made" : "none", im ? CGImageGetWidth(im) : 0,
                im ? CGImageGetHeight(im) : 0);
            if (im) CGImageRelease(im);
        }
    }

    /* MLTE */
    {
        TXNObject t = NULL;
        Rect r = {200, 10, 280, 300};
        TXNFrameID fid = 0;
        ItemCount lines = 0;
        e = TXNNewObject(NULL, win, &r, kTXNWantVScrollBarMask | kTXNAlwaysWrapAtViewEdgeMask,
            kTXNTextEditStyleFrameType, kTXNTextFile, kTXNSystemDefaultEncoding, &t, &fid, NULL);
        printf("TXNNewObject %d\n", (int)e);
        if (!e) {
            const char *s =
                "MLTE line one. The quick brown fox jumps over the lazy dog, twice: the quick brown fox jumps over the lazy dog.\rSecond paragraph.";
            UniChar u[256];
            int n = (int)strlen(s);
            Handle h = NULL;
            TXNOffset so, eo;
            for (i = 0; i < n; i++) u[i] = s[i];
            e = TXNSetData(t, kTXNUnicodeTextData, u, n * 2, kTXNStartOffset, kTXNEndOffset);
            printf("set data %d, size %lu\n", (int)e, (unsigned long)TXNDataSize(t) / 2);
            TXNRecalcTextLayout(t);
            TXNGetLineCount(t, &lines);
            printf("lines %s\n", lines >= 3 ? "3 or more (wrapped)" : "fewer than 3");
            {
                TXNMatchTextRecord m = {"lazy", 4, kTextEncodingMacRoman};
                TXNOffset fs, fe;
                e = TXNFind(t, &m, kTXNTextData, kTXNEntireWordMask, 0, kTXNEndOffset, NULL, 0, &fs, &fe);
                printf("find 'lazy' %d at %lu-%lu\n", (int)e, (unsigned long)fs, (unsigned long)fe);
            }
            {
                TXNTypeAttributes a;
                a.tag = kTXNQDFontStyleAttribute;
                a.size = kTXNQDFontStyleAttributeSize;
                a.data.dataValue = bold;
                e = TXNSetTypeAttributes(t, 1, &a, 0, 4);
                ItemCount runs = 0;
                TXNCountRunsInRange(t, 0, n, &runs);
                printf("bold 0-4 %d, style runs %lu\n", (int)e, (unsigned long)runs);
            }
            TXNSetSelection(t, 5, 9);
            e = TXNSetData(t, kTXNUnicodeTextData, (UniChar[]){'L', 'I', 'N', 'E'}, 8, kTXNUseCurrentSelection,
                kTXNUseCurrentSelection);
            {
                Boolean can = TXNCanUndo(t, NULL);
                TXNGetSelection(t, &so, &eo);
                e = TXNGetDataEncoded(t, 0, 14, &h, kTXNTextData);
                printf("replaced %d, text '%.*s', selection %lu-%lu, can undo %d\n", (int)e,
                    h ? (int)GetHandleSize(h) : 0, h ? *h : "", (unsigned long)so, (unsigned long)eo, can);
                if (h) DisposeHandle(h);
                h = NULL;
                if (can) {
                    TXNUndo(t);
                    TXNGetDataEncoded(t, 0, 14, &h, kTXNTextData);
                    printf("after undo '%.*s'\n", h ? (int)GetHandleSize(h) : 0, h ? *h : "");
                    if (h) DisposeHandle(h);
                }
            }
            TXNDeleteObject(t);
        }
    }

    /* Menu Manager */
    {
        MenuRef m, sub;
        MenuItemIndex ix;
        MenuRef found;
        CreateNewMenu(300, 0, &m);
        SetMenuTitleWithCFString(m, CFSTR("Tools"));
        AppendMenuItemTextWithCFString(m, CFSTR("Alpha"), 0, 'alph', NULL);
        AppendMenuItemTextWithCFString(m, CFSTR("Beta..."), 0, 'beta', NULL);
        AppendMenuItemTextWithCFString(m, NULL, kMenuItemAttrSeparator, 0, NULL);
        AppendMenuItemTextWithCFString(m, CFSTR("More"), 0, 0, &ix);
        CreateNewMenu(301, 0, &sub);
        AppendMenuItemTextWithCFString(sub, CFSTR("Deep"), 0, 'deep', NULL);
        SetMenuItemHierarchicalMenu(m, ix, sub);
        SetMenuItemCommandKey(m, 1, false, 'A');
        SetItemMark(m, 1, checkMark);
        DisableMenuItem(m, 2);
        printf("menu items %d\n", CountMenuItems(m));
        e = GetIndMenuItemWithCommandID(m, 'deep', 1, &found, &ix);
        printf("command 'deep' %d in %s item %d\n", (int)e, found == sub ? "submenu" : "other", ix);
        {
            CharParameter mk;
            UInt16 key;
            GetItemMark(m, 1, &mk);
            GetMenuItemCommandKey(m, 1, false, &key);
            printf("item 1 mark %s key %c enabled %d, item 2 enabled %d\n", mk == checkMark ? "check" : "none", key,
                IsMenuItemEnabled(m, 1), IsMenuItemEnabled(m, 2));
        }
        {
            CFStringRef t = NULL;
            CopyMenuItemTextAsCFString(m, 2, &t);
            cf("item 2", t);
            if (t) CFRelease(t);
        }
        {
            MenuAttributes a;
            MenuItemAttributes ia;
            GetMenuAttributes(m, &a);
            GetMenuItemAttributes(m, 3, &ia);
            printf("item 3 separator %d\n", (ia & kMenuItemAttrSeparator) != 0);
        }
        DeleteMenuItem(m, 1);
        printf("after delete %d\n", CountMenuItems(m));
        {
            CFStringRef t = NULL;
            CopyMenuItemTextAsCFString(m, 1, &t);
            cf("first item", t);
            if (t) CFRelease(t);
        }
        DisposeMenu(sub);
        DisposeMenu(m);
    }

    DisposeWindow(win);
    printf("done\n");
    return 0;
}
