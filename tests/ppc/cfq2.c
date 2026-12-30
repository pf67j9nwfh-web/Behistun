/* cfq2: CoreFoundation beyond the basics - property lists (XML/binary/old-style) both ways, CFPreferences
   (app domain, any-app, synchronize and reread), CFBundle of a framework (resources, Info.plist, loading a
   function), CFUUID, CFStringTransform, encodings, CFDateFormatter/CFNumberFormatter in fixed locales,
   CFCalendar arithmetic, CFAttributedString, CFBitVector, CFStream to a file, CFRunLoopTimer, local
   CFNotificationCenter, CFTree, CFBag/CFSet. Deterministic output. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void ps(const char *l, CFTypeRef s) {
    char b[1024] = "";
    CFStringRef d = s ? (CFGetTypeID(s) == CFStringGetTypeID() ? CFRetain(s) : CFCopyDescription(s)) : CFSTR("(null)");
    CFStringGetCString(d, b, sizeof b, kCFStringEncodingUTF8);
    printf("%s %s\n", l, b);
    if (s) CFRelease(d);
}

static int fires;

static void tcb(CFRunLoopTimerRef t, void *i) {
    (void)t;
    (void)i;
    if (++fires == 3) CFRunLoopStop(CFRunLoopGetCurrent());
}

static int notes;

static void ncb(CFNotificationCenterRef c, void *o, CFStringRef n, const void *ob, CFDictionaryRef ui) {
    (void)c;
    (void)o;
    (void)ob;
    notes++;
    ps("  note", n);
    if (ui) ps("  info", CFDictionaryGetValue(ui, CFSTR("k")));
}

int main(void) {
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int i = 42;
    double x = 2.5;
    CFNumberRef n1 = CFNumberCreate(0, kCFNumberIntType, &i), n2 = CFNumberCreate(0, kCFNumberDoubleType, &x);
    CFStringRef keys[2] = {CFSTR("a"), CFSTR("b")};
    CFTypeRef vals[2] = {CFSTR("x"), kCFBooleanTrue};
    CFDataRef xml, bin;
    CFPropertyListRef back;
    CFStringRef err = 0;
    CFDictionarySetValue(d, CFSTR("int"), n1);
    CFDictionarySetValue(d, CFSTR("real"), n2);
    CFDictionarySetValue(d, CFSTR("str"), CFSTR("h\xc3\xa9llo <&>"));
    CFDictionarySetValue(d, CFSTR("date"), CFDateCreate(0, 300000000.0));
    CFDictionarySetValue(d, CFSTR("data"), CFDataCreate(0, (const UInt8 *)"\x00\x01\x02", 3));
    CFDictionarySetValue(d, CFSTR("arr"), CFArrayCreate(0, (const void **)keys, 2, &kCFTypeArrayCallBacks));
    CFDictionarySetValue(d, CFSTR("dict"),
        CFDictionaryCreate(
            0, (const void **)keys, vals, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    xml = CFPropertyListCreateXMLData(0, d);
    printf("xml plist %ld bytes\n", (long)CFDataGetLength(xml));
    back = CFPropertyListCreateFromXMLData(0, xml, kCFPropertyListImmutable, &err);
    printf("xml round trip equal %d\n", back && CFEqual(back, d));
    {
        CFWriteStreamRef ws = CFWriteStreamCreateWithAllocatedBuffers(0, 0);
        CFWriteStreamOpen(ws);
        CFIndex w = CFPropertyListWriteToStream(d, ws, kCFPropertyListBinaryFormat_v1_0, &err);
        bin = CFWriteStreamCopyProperty(ws, kCFStreamPropertyDataWritten);
        printf("binary plist %ld bytes, header %.8s\n", (long)w, (const char *)CFDataGetBytePtr(bin));
        CFWriteStreamClose(ws);
        {
            CFPropertyListFormat f = 0;
            back = CFPropertyListCreateFromXMLData(0, bin, kCFPropertyListImmutable, &err);
            printf("binary round trip equal %d", back && CFEqual(back, d));
            CFReadStreamRef rs =
                CFReadStreamCreateWithBytesNoCopy(0, CFDataGetBytePtr(bin), CFDataGetLength(bin), kCFAllocatorNull);
            CFReadStreamOpen(rs);
            back = CFPropertyListCreateFromStream(0, rs, 0, kCFPropertyListImmutable, &f, &err);
            printf(" format %d\n", (int)f);
        }
    }
    {
        CFDataRef old = CFDataCreate(0, (const UInt8 *)"{ a = (1, \"two\", <0a0b>); b = \"q\\\"uote\"; }", 41);
        back = CFPropertyListCreateFromXMLData(0, old, kCFPropertyListImmutable, &err);
        ps("old-style plist:", back ? CFDictionaryGetValue(back, CFSTR("b")) : CFSTR("fail"));
    }
    /* preferences */
    {
        CFStringRef app = CFSTR("io.github.behistun.cfq2test");
        CFPropertyListRef v;
        int ok;
        CFPreferencesSetAppValue(CFSTR("Count"), n1, app);
        CFPreferencesSetAppValue(CFSTR("Name"), CFSTR("x\xc3\xa9"), app);
        ok = CFPreferencesAppSynchronize(app);
        v = CFPreferencesCopyAppValue(CFSTR("Name"), app);
        printf("prefs sync %d", ok);
        ps(" Name", v);
        {
            Boolean ex = 0;
            CFIndex c = CFPreferencesGetAppIntegerValue(CFSTR("Count"), app, &ex);
            printf("prefs Count %ld exists %d\n", (long)c, ex);
        }
        {
            CFArrayRef ks = CFPreferencesCopyKeyList(app, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
            printf("prefs keys %ld\n", ks ? (long)CFArrayGetCount(ks) : -1L);
        }
        CFPreferencesSetAppValue(CFSTR("Count"), NULL, app);
        CFPreferencesSetAppValue(CFSTR("Name"), NULL, app);
        CFPreferencesAppSynchronize(app);
        printf("prefs removed %d\n", CFPreferencesCopyAppValue(CFSTR("Name"), app) == NULL);
        v = CFPreferencesCopyValue(
            CFSTR("AppleLocale"), kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
        printf("global AppleLocale present %d\n", v != NULL);
    }
    /* bundles */
    {
        CFURLRef u = CFURLCreateWithFileSystemPath(
            0, CFSTR("/System/Library/Frameworks/CoreServices.framework"), kCFURLPOSIXPathStyle, true);
        CFBundleRef b = CFBundleCreate(0, u);
        ps("bundle id", CFBundleGetIdentifier(b));
        ps("bundle version", CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleShortVersionString")));
        printf("bundle load %d", CFBundleLoadExecutable(b));
        printf(" FSGetVolumeInfo found %d\n", CFBundleGetFunctionPointerForName(b, CFSTR("FSGetVolumeInfo")) != NULL);
        u = CFURLCreateWithFileSystemPath(
            0, CFSTR("/System/Library/Frameworks/AppKit.framework"), kCFURLPOSIXPathStyle, true);
        b = CFBundleCreate(0, u);
        {
            CFURLRef r = CFBundleCopyResourceURL(b, CFSTR("NSCommonBehaviors"), CFSTR("plist"), NULL);
            printf("AppKit resource found %d", r != NULL);
        }
        {
            CFArrayRef l = CFBundleCopyBundleLocalizations(b);
            printf(" localizations>10 %d\n", l && CFArrayGetCount(l) > 10);
        }
    }
    {
        CFUUIDRef u = CFUUIDCreateFromString(0, CFSTR("68753A44-4D6F-1226-9C60-0050E4C00067"));
        CFUUIDBytes ub = CFUUIDGetUUIDBytes(u);
        printf("uuid bytes %02x%02x..%02x\n", ub.byte0, ub.byte1, ub.byte15);
        ps("uuid string", CFUUIDCreateString(0, u));
    }
    {
        CFMutableStringRef s = CFStringCreateMutableCopy(0, 0,
            CFSTR("Stra\xc3\x9f"
                  "e caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac"));
        CFStringTransform(s, NULL, kCFStringTransformStripCombiningMarks, false);
        ps("strip marks:", s);
        CFStringTransform(s, NULL, kCFStringTransformToLatin, false);
        ps("to latin:", s);
        {
            CFMutableStringRef u = CFStringCreateMutableCopy(0, 0,
                CFSTR("Stra\xc3\x9f"
                      "e"));
            CFStringUppercase(u, NULL);
            ps("uppercase:", u);
            CFStringFold(u, kCFCompareCaseInsensitive, NULL);
            ps("fold:", u);
        }
        {
            CFStringRef j = CFStringCreateWithCString(0, "\x93\xfa\x96\x7b", kCFStringEncodingShiftJIS);
            UInt8 b[16];
            CFIndex used = 0;
            CFStringGetBytes(
                j, CFRangeMake(0, CFStringGetLength(j)), kCFStringEncodingEUC_JP, '?', false, b, sizeof b, &used);
            printf("SJIS->EUC-JP %ld:", (long)used);
            for (i = 0; i < used; i++) printf(" %02x", b[i]);
            printf(" mac encoding name");
            ps("", CFStringGetNameOfEncoding(kCFStringEncodingMacJapanese));
        }
    }
    {
        CFLocaleRef l = CFLocaleCreate(0, CFSTR("de_DE"));
        CFDateFormatterRef f = CFDateFormatterCreate(0, l, kCFDateFormatterLongStyle, kCFDateFormatterShortStyle);
        CFTimeZoneRef tz = CFTimeZoneCreateWithName(0, CFSTR("Europe/Berlin"), true);
        CFDateFormatterSetProperty(f, kCFDateFormatterTimeZone, tz);
        ps("de date:", CFDateFormatterCreateStringWithAbsoluteTime(0, f, 300000000.0));
        CFDateFormatterSetFormat(f, CFSTR("EEEE, d. MMMM yyyy HH:mm zzz"));
        ps("de custom:", CFDateFormatterCreateStringWithAbsoluteTime(0, f, 300000000.0));
        {
            CFAbsoluteTime t = 0;
            CFDateFormatterGetAbsoluteTimeFromString(
                f, CFDateFormatterCreateStringWithAbsoluteTime(0, f, 300000000.0), NULL, &t);
            printf("de parse back %.0f\n", t);
        }
        {
            CFNumberFormatterRef nf = CFNumberFormatterCreate(0, l, kCFNumberFormatterCurrencyStyle);
            double v = 1234567.891;
            ps("de currency:", CFNumberFormatterCreateStringWithValue(0, nf, kCFNumberDoubleType, &v));
            nf = CFNumberFormatterCreate(0, CFLocaleCreate(0, CFSTR("en_US")), kCFNumberFormatterSpellOutStyle);
            i = 1234;
            ps("spell out:", CFNumberFormatterCreateStringWithValue(0, nf, kCFNumberIntType, &i));
        }
    }
    {
        CFCalendarRef cal = CFCalendarCreateWithIdentifier(0, kCFGregorianCalendar);
        CFAbsoluteTime t = 0;
        int y, m, dd;
        CFCalendarSetTimeZone(cal, CFTimeZoneCreateWithTimeIntervalFromGMT(0, 0));
        CFCalendarComposeAbsoluteTime(cal, &t, "yMd", 2008, 2, 28);
        CFCalendarAddComponents(cal, &t, 0, "dM", 2, 11);
        CFCalendarDecomposeAbsoluteTime(cal, t, "yMd", &y, &m, &dd);
        printf("calendar 2008-02-28 +2d +11M = %d-%02d-%02d", y, m, dd);
        printf(
            " weekday %ld\n", (long)CFCalendarGetOrdinalityOfUnit(cal, kCFCalendarUnitWeekday, kCFCalendarUnitWeek, t));
    }
    {
        CFMutableAttributedStringRef as = CFAttributedStringCreateMutable(0, 0);
        CFRange eff;
        CFAttributedStringReplaceString(as, CFRangeMake(0, 0), CFSTR("hello world"));
        CFAttributedStringSetAttribute(as, CFRangeMake(6, 5), CFSTR("bold"), kCFBooleanTrue);
        CFAttributedStringGetAttribute(as, 7, CFSTR("bold"), &eff);
        printf("attributed run %ld-%ld", (long)eff.location, (long)eff.length);
        CFAttributedStringGetAttribute(as, 2, CFSTR("bold"), &eff);
        printf(" plain run %ld-%ld\n", (long)eff.location, (long)eff.length);
    }
    {
        CFMutableBitVectorRef bv = CFBitVectorCreateMutable(0, 0);
        CFBitVectorSetCount(bv, 40);
        CFBitVectorSetBitAtIndex(bv, 3, 1);
        CFBitVectorSetBits(bv, CFRangeMake(10, 5), 1);
        printf("bitvector count %ld first %ld last %ld\n", (long)CFBitVectorGetCountOfBit(bv, CFRangeMake(0, 40), 1),
            (long)CFBitVectorGetFirstIndexOfBit(bv, CFRangeMake(0, 40), 1),
            (long)CFBitVectorGetLastIndexOfBit(bv, CFRangeMake(0, 40), 1));
    }
    {
        char path[] = "/tmp/cfq2.XXXXXX";
        int fd = mkstemp(path);
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)path, strlen(path), false);
        CFWriteStreamRef w;
        CFReadStreamRef r;
        UInt8 b[64];
        CFIndex got;
        close(fd);
        w = CFWriteStreamCreateWithFile(0, u);
        CFWriteStreamOpen(w);
        printf("stream write %ld", (long)CFWriteStreamWrite(w, (const UInt8 *)"stream data", 11));
        CFWriteStreamClose(w);
        r = CFReadStreamCreateWithFile(0, u);
        CFReadStreamOpen(r);
        got = CFReadStreamRead(r, b, sizeof b);
        printf(" read %ld '%.*s' status %d\n", (long)got, (int)got, b, (int)CFReadStreamGetStatus(r));
        CFReadStreamClose(r);
        unlink(path);
    }
    {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 0.01, 0.01, 0, 0, tcb, NULL);
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), t, kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.0, false);
        printf("timer fired %d\n", fires);
        CFRunLoopTimerInvalidate(t);
    }
    {
        CFNotificationCenterRef c = CFNotificationCenterGetLocalCenter();
        CFDictionaryRef ui = CFDictionaryCreate(0, (const void **)&keys[0], (const void **)&vals[0], 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *kk = CFSTR("k");
        ui = CFDictionaryCreate(
            0, &kk, (const void **)&keys[1], 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFNotificationCenterAddObserver(
            c, &notes, ncb, CFSTR("cfq2.note"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterPostNotification(c, CFSTR("cfq2.note"), NULL, ui, true);
        CFNotificationCenterPostNotification(c, CFSTR("other"), NULL, NULL, true);
        printf("local notes %d\n", notes);
    }
    {
        const void *v[6] = {CFSTR("x"), CFSTR("y"), CFSTR("x"), CFSTR("z"), CFSTR("x"), CFSTR("y")};
        CFBagRef bag = CFBagCreate(0, v, 6, &kCFTypeBagCallBacks);
        CFSetRef set = CFSetCreate(0, v, 6, &kCFTypeSetCallBacks);
        printf("bag count x %ld total %ld, set %ld\n", (long)CFBagGetCountOfValue(bag, CFSTR("x")),
            (long)CFBagGetCount(bag), (long)CFSetGetCount(set));
    }
    return 0;
}
