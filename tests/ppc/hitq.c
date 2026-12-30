/* hitq: HIToolbox pieces that need no window on screen: HIShape (rects, union, difference, contains, bounds,
   mutable insets), HIObject subclasses (register, create, receive a custom event, copy class ID), Carbon event
   queue (create, set parameters, post to the main queue, receive by class/kind, retain counts), menus built
   offscreen (items, command IDs, text, marks, submenus, enabling), HIArchive round trip of a CFString,
   theme metrics and HITheme drawing into a bitmap context, GWorld + CopyBits, process info for this process.
   Facts only. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static int g_got;

static OSStatus objhandler(EventHandlerCallRef c, EventRef e, void *ud) {
    UInt32 cl = GetEventClass(e), k = GetEventKind(e);
    if (cl == kEventClassHIObject && k == kEventHIObjectConstruct) {
        HIObjectRef o;
        GetEventParameter(e, kEventParamHIObjectInstance, typeHIObjectRef, NULL, sizeof o, NULL, &o);
        SetEventParameter(e, kEventParamHIObjectInstance, typeVoidPtr, sizeof o, &o);
        return noErr;
    }
    if (cl == kEventClassHIObject && (k == kEventHIObjectInitialize || k == kEventHIObjectDestruct)) {
        if (k == kEventHIObjectInitialize) CallNextEventHandler(c, e);
        return noErr;
    }
    if (cl == 'Bhst') {
        UInt32 v = 0;
        GetEventParameter(e, 'valu', typeUInt32, NULL, sizeof v, NULL, &v);
        g_got = (int)v;
        return noErr;
    }
    return eventNotHandledErr;
}

int main(void) {
    CGRect b, ra = CGRectMake(0, 0, 100, 100), rb2 = CGRectMake(50, 50, 100, 100);
    CGPoint p75 = CGPointMake(75, 75), p25 = CGPointMake(25, 25);
    HIShapeRef r1 = HIShapeCreateWithRect(&ra), r2 = HIShapeCreateWithRect(&rb2);
    HIShapeRef u = HIShapeCreateUnion(r1, r2), d = HIShapeCreateDifference(r1, r2),
               x = HIShapeCreateIntersection(r1, r2);
    HIShapeGetBounds(u, &b);
    printf("union bounds %.0f %.0f %.0f %.0f\n", b.origin.x, b.origin.y, b.size.width, b.size.height);
    HIShapeGetBounds(x, &b);
    printf("intersection %.0f %.0f %.0f %.0f rect %d\n", b.origin.x, b.origin.y, b.size.width, b.size.height,
        HIShapeIsRectangular(x));
    printf("difference contains 75,75 %d 25,25 %d empty %d\n", HIShapeContainsPoint(d, &p75),
        HIShapeContainsPoint(d, &p25), HIShapeIsEmpty(d));
    HIMutableShapeRef m = HIShapeCreateMutableCopy(r1);
    HIShapeInset(m, 10, 20);
    HIShapeGetBounds(m, &b);
    printf("inset %.0f %.0f %.0f %.0f\n", b.origin.x, b.origin.y, b.size.width, b.size.height);
    RgnHandle rg = NewRgn();
    HIShapeGetAsQDRgn(u, rg);
    Rect rb;
    GetRegionBounds(rg, &rb);
    printf("as QD region %d %d %d %d\n", rb.left, rb.top, rb.right, rb.bottom);
    DisposeRgn(rg);

    EventTypeSpec ets[] = {{kEventClassHIObject, kEventHIObjectConstruct},
        {kEventClassHIObject, kEventHIObjectInitialize}, {kEventClassHIObject, kEventHIObjectDestruct}, {'Bhst', 1}};
    HIObjectClassRef cls;
    OSStatus e = HIObjectRegisterSubclass(
        CFSTR("io.github.behistun.hitq"), NULL, 0, NewEventHandlerUPP(objhandler), 4, ets, NULL, &cls);
    printf("HIObjectRegisterSubclass %ld\n", (long)e);
    HIObjectRef obj = NULL;
    e = HIObjectCreate(CFSTR("io.github.behistun.hitq"), NULL, &obj);
    printf("HIObjectCreate %ld obj %d\n", (long)e, obj != NULL);
    if (obj) {
        CFStringRef cid = HIObjectCopyClassID(obj);
        char cb[64] = "";
        if (cid) CFStringGetCString(cid, cb, sizeof cb, kCFStringEncodingUTF8);
        printf("class id %s isOfClass %d\n", cb, HIObjectIsOfClass(obj, CFSTR("io.github.behistun.hitq")));
        EventRef ev;
        CreateEvent(NULL, 'Bhst', 1, 0, 0, &ev);
        UInt32 v = 77;
        SetEventParameter(ev, 'valu', typeUInt32, sizeof v, &v);
        e = SendEventToEventTarget(ev, HIObjectGetEventTarget(obj));
        printf("send to object %ld got %d\n", (long)e, g_got);
        ReleaseEvent(ev);
        if (cid) CFRelease(cid);
        CFRelease(obj);
    }

    EventRef pe;
    CreateEvent(NULL, 'Bhst', 2, GetCurrentEventTime(), kEventAttributeNone, &pe);
    UInt32 val = 1234;
    SetEventParameter(pe, 'valu', typeUInt32, sizeof val, &val);
    printf("retain count %lu\n", (unsigned long)GetEventRetainCount(pe));
    e = PostEventToQueue(GetMainEventQueue(), pe, kEventPriorityStandard);
    printf("post %ld queue count %lu in queue %d\n", (long)e, (unsigned long)GetNumEventsInQueue(GetMainEventQueue()),
        IsEventInQueue(GetMainEventQueue(), pe));
    EventTypeSpec want = {'Bhst', 2};
    EventRef got = NULL;
    e = ReceiveNextEvent(1, &want, 1.0, true, &got);
    UInt32 gv = 0;
    if (got) GetEventParameter(got, 'valu', typeUInt32, NULL, sizeof gv, NULL, &gv);
    printf("receive %ld value %lu same %d\n", (long)e, (unsigned long)gv, got == pe);
    if (got) ReleaseEvent(got);
    ReleaseEvent(pe);
    e = ReceiveNextEvent(1, &want, 0.1, true, &got);
    printf("receive again %ld\n", (long)e);

    MenuRef menu, sub;
    CreateNewMenu(200, 0, &menu);
    CreateNewMenu(201, 0, &sub);
    SetMenuTitleWithCFString(menu, CFSTR("Tools"));
    AppendMenuItemTextWithCFString(menu, CFSTR("First"), 0, 'frst', NULL);
    AppendMenuItemTextWithCFString(menu, CFSTR("Second…"), kMenuItemAttrDisabled, 'scnd', NULL);
    AppendMenuItemTextWithCFString(menu, CFSTR("-"), kMenuItemAttrSeparator, 0, NULL);
    MenuItemIndex subi;
    AppendMenuItemTextWithCFString(menu, CFSTR("More"), 0, 0, &subi);
    SetMenuItemHierarchicalMenu(menu, subi, sub);
    AppendMenuItemTextWithCFString(sub, CFSTR("Deep"), 0, 'deep', NULL);
    SetItemMark(menu, 1, checkMark);
    SetMenuItemCommandKey(menu, 1, false, 'F');
    printf("menu items %d\n", CountMenuItems(menu));
    MenuRef fm;
    MenuItemIndex fi;
    e = GetIndMenuItemWithCommandID(NULL, 'deep', 1, &fm, &fi);
    printf("find deep in a menu not installed %ld\n", (long)e);
    e = GetIndMenuItemWithCommandID(menu, 'deep', 1, &fm, &fi);
    printf("find deep through submenu %ld in sub %d index %d\n", (long)e, fm == sub, fi);
    CFStringRef t2 = NULL;
    CopyMenuItemTextAsCFString(menu, 2, &t2);
    char tb[64] = "";
    if (t2) CFStringGetCString(t2, tb, sizeof tb, kCFStringEncodingUTF8);
    printf("item 2 '%s' enabled %d separator attr %d\n", tb, IsMenuItemEnabled(menu, 2), ({
        MenuItemAttributes a = 0;
        GetMenuItemAttributes(menu, 3, &a);
        (a & kMenuItemAttrSeparator) != 0;
    }));
    CharParameter mk = 0;
    GetItemMark(menu, 1, &mk);
    UInt16 ck = 0;
    GetMenuItemCommandKey(menu, 1, false, &ck);
    printf("mark check %d command key %c\n", mk == checkMark, (char)ck);
    EnableMenuCommand(menu, 'scnd');
    printf("enabled by command %d\n", IsMenuItemEnabled(menu, 2));
    if (t2) CFRelease(t2);
    DisposeMenu(sub);
    DisposeMenu(menu);

    HIArchiveRef ar;
    HIArchiveCreateForEncoding(&ar);
    HIArchiveEncodeCFType(ar, CFSTR("k"), CFSTR("archived value"));
    CFDataRef data = NULL;
    e = HIArchiveCopyEncodedData(ar, &data);
    CFRelease(ar);
    printf("HIArchive encode %ld data %d\n", (long)e, data && CFDataGetLength(data) > 10);
    if (data) {
        HIArchiveRef rd;
        HIArchiveCreateForDecoding(data, 0, &rd);
        CFTypeRef back = NULL;
        e = HIArchiveCopyDecodedCFType(rd, CFSTR("k"), &back);
        printf("HIArchive decode %ld same %d\n", (long)e, back && CFEqual(back, CFSTR("archived value")));
        if (back) CFRelease(back);
        CFRelease(rd);
        CFRelease(data);
    }

    SInt32 metric = 0;
    GetThemeMetric(kThemeMetricCheckBoxHeight, &metric);
    printf("check box height %ld\n", (long)metric);
    GetThemeMetric(kThemeMetricScrollBarWidth, &metric);
    printf("scroll bar width %ld\n", (long)metric);
    GetThemeMetric(kThemeMetricPushButtonHeight, &metric);
    printf("push button height %ld\n", (long)metric);
    unsigned char px[80 * 30 * 4];
    memset(px, 0, sizeof px);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(px, 80, 30, 8, 80 * 4, cs, kCGImageAlphaPremultipliedLast);
    HIThemeButtonDrawInfo bi = {0, kThemeStateActive, kThemePushButton, kThemeButtonOff, kThemeAdornmentNone, {0}};
    HIRect br = CGRectMake(5, 5, 70, 20), lr;
    e = HIThemeDrawButton(&br, &bi, ctx, kHIThemeOrientationNormal, &lr);
    int ink = 0, i;
    for (i = 3; i < (int)sizeof px; i += 4)
        if (px[i]) ink++;
    printf("HIThemeDrawButton %ld some ink %d\n", (long)e, ink > 200);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    GWorldPtr gw;
    Rect gr = {0, 0, 20, 20};
    e = NewGWorld(&gw, 32, &gr, NULL, NULL, 0);
    printf("NewGWorld %ld\n", (long)e);
    if (!e) {
        CGrafPtr sp;
        GDHandle sd;
        GetGWorld(&sp, &sd);
        SetGWorld(gw, NULL);
        LockPixels(GetGWorldPixMap(gw));
        RGBColor red = {0xffff, 0, 0};
        RGBForeColor(&red);
        PaintRect(&gr);
        GWorldPtr g2;
        NewGWorld(&g2, 32, &gr, NULL, NULL, 0);
        LockPixels(GetGWorldPixMap(g2));
        CopyBits(GetPortBitMapForCopyBits(gw), GetPortBitMapForCopyBits(g2), &gr, &gr, srcCopy, NULL);
        SetGWorld(g2, NULL);
        RGBColor c;
        GetCPixel(10, 10, &c);
        printf("CopyBits pixel %04x %04x %04x\n", c.red, c.green, c.blue);
        SetGWorld(sp, sd);
        DisposeGWorld(g2);
        DisposeGWorld(gw);
    }

    ProcessSerialNumber psn = {0, kCurrentProcess};
    FSRef loc;
    printf("GetProcessBundleLocation %ld\n", (long)GetProcessBundleLocation(&psn, &loc));
    CFDictionaryRef pi = ProcessInformationCopyDictionary(&psn, kProcessDictionaryIncludeAllInformationMask);
    printf("process info %d has name %d\n", pi != 0, pi && CFDictionaryGetValue(pi, kCFBundleNameKey) != 0);
    if (pi) CFRelease(pi);
    return 0;
}
