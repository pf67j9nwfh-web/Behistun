/* carbq2: Carbon managers - Alias Manager (create, resolve after rename/move, minimal alias, alias record data),
   Folder Manager (FSFindFolder for many types/domains), Memory Manager handles, Text Encoding Converter and
   Unicode Converter, Date/Time utilities, Gestalt, Multiprocessing Services tasks/queues/semaphores, Thread
   Manager cooperative threads, Collection Manager, Internet Config, string utilities. Deterministic output. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void ppath(const char *l, const FSRef *r) {
    char p[1024] = "?";
    FSRefMakePath(r, (UInt8 *)p, sizeof p);
    printf("%s %s\n", l, p);
}

static OSStatus mptask(void *p) {
    MPQueueID q = (MPQueueID)p;
    int k;
    long sum = 0;
    for (k = 1; k <= 100; k++) sum += k;
    MPNotifyQueue(q, (void *)sum, (void *)2, (void *)3);
    return noErr;
}

static int tcount;

static voidPtr thr(void *p) {
    int k;
    for (k = 0; k < 3; k++) {
        tcount += (int)(long)p;
        YieldToAnyThread();
    }
    return (voidPtr)(long)tcount;
}

int main(void) {
    char dir[] = "/tmp/carbq2.XXXXXX", p1[1200], p2[1200];
    FSRef ref, r2;
    AliasHandle al = NULL;
    Boolean changed;
    OSErr e;
    mkdtemp(dir);
    snprintf(p1, sizeof p1, "%s/orig.txt", dir);
    close(open(p1, O_CREAT | O_WRONLY, 0644));
    FSPathMakeRef((UInt8 *)p1, &ref, NULL);
    e = FSNewAlias(NULL, &ref, &al);
    printf("FSNewAlias %d size>0 %d\n", e, al && GetHandleSize((Handle)al) > 0);
    snprintf(p2, sizeof p2, "%s/sub", dir);
    mkdir(p2, 0755);
    snprintf(p2, sizeof p2, "%s/sub/renamed.txt", dir);
    rename(p1, p2);
    e = FSResolveAlias(NULL, al, &r2, &changed);
    printf("resolve after move+rename %d", e);
    {
        char p[1024];
        FSRefMakePath(&r2, (UInt8 *)p, sizeof p);
        printf(" -> ...%s\n", strstr(p, "/sub/") ? strstr(p, "/sub/") : p);
    }
    {
        HFSUniStr255 nm;
        FSAliasInfoBitmap w;
        FSAliasInfo info;
        e = FSCopyAliasInfo(al, &nm, NULL, NULL, &w, &info);
        printf("FSCopyAliasInfo %d isDirectory %d bootvol %d persistentIDs %d sig %.2s\n", e, info.isDirectory,
            info.volumeIsBootVolume, info.volumeHasPersistentFileIDs, (char *)&info.signature);
    }
    {
        AliasHandle m = NULL;
        FSPathMakeRef((UInt8 *)p2, &ref, NULL);
        e = FSNewAliasMinimal(&ref, &m);
        printf("minimal alias %d", e);
        e = FSResolveAliasWithMountFlags(NULL, m, &r2, &changed, kResolveAliasFileNoUI);
        printf(" resolve %d\n", e);
    }
    {
        AliasHandle m = NULL;
        CFStringRef s = NULL;
        e = FSNewAliasFromPath(NULL, p2, 0, &m, &changed);
        printf("FSNewAliasFromPath %d", e);
        e = FSCopyAliasInfo(m, NULL, NULL, &s, NULL, NULL);
        {
            char b[1024] = "";
            if (s) CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
            printf(" path ends %s\n", strstr(b, "/sub/renamed.txt") ? "ok" : b);
        }
    }
    {
        static const struct {
            OSType t;
            const char *n;
        } F[] = {{kPreferencesFolderType, "prefs"}, {kApplicationSupportFolderType, "appsupport"},
            {kTemporaryFolderType, "temp"}, {kDesktopFolderType, "desktop"}, {kDocumentsFolderType, "documents"},
            {kFontsFolderType, "fonts"}, {kSystemFolderType, "system"}, {kApplicationsFolderType, "apps"},
            {kCachedDataFolderType, "caches"}, {kTrashFolderType, "trash"}, {kSharedUserDataFolderType, "shared"},
            {kUsersFolderType, "users"}};

        int k;
        char home[512];
        snprintf(home, sizeof home, "%s", getenv("HOME"));
        for (k = 0; k < (int)(sizeof F / sizeof F[0]); k++) {
            short doms[2] = {kUserDomain, kLocalDomain};
            int d;
            for (d = 0; d < 2; d++) {
                FSRef fr;
                char p[1024] = "";
                e = FSFindFolder(doms[d], F[k].t, kDontCreateFolder, &fr);
                if (!e) FSRefMakePath(&fr, (UInt8 *)p, sizeof p);
                if (!strncmp(p, home, strlen(home))) {
                    memmove(p + 1, p + strlen(home), strlen(p + strlen(home)) + 1);
                    p[0] = '~';
                }
                if (!strncmp(p, "/private/var/folders/", 21) || !strncmp(p, "/var/folders/", 13))
                    strcpy(p, "<var/folders>");
                printf("%s%s/%s %d %s", d ? " | " : "", F[k].n, d ? "local" : "user", e, p);
            }
            printf("\n");
        }
    }
    {
        Handle h = NewHandle(16);
        Size s;
        strcpy(*h, "handle data");
        SetHandleSize(h, 4096);
        s = GetHandleSize(h);
        printf("handle size %ld keeps '%s' err %d", (long)s, *h, MemError());
        HLock(h);
        printf(" locked %d", (HGetState(h) & 0x80) != 0);
        HUnlock(h);
        {
            Handle c = h;
            HandToHand(&c);
            printf(" HandToHand same %d", !strcmp(*c, *h));
            DisposeHandle(c);
        }
        PtrAndHand("+tail", h, 5);
        printf(" size %ld", (long)GetHandleSize(h));
        {
            Ptr p = NewPtrClear(32);
            printf(" ptr cleared %d size %ld\n", p[31] == 0, (long)GetPtrSize(p));
            DisposePtr(p);
        }
        DisposeHandle(h);
    }
    {
        TECObjectRef tec;
        TextEncoding mr = CreateTextEncoding(kTextEncodingMacRoman, 0, 0),
                     u8 = CreateTextEncoding(kTextEncodingUnicodeDefault, 0, kUnicodeUTF8Format);
        UInt8 out[64];
        ByteCount in_r = 0, out_l = 0;
        e = TECCreateConverter(&tec, mr, u8);
        e = TECConvertText(tec, (ConstTextPtr) "\x8e\x8f\xa5", 3, &in_r, out, sizeof out, &out_l);
        printf("TEC MacRoman->UTF8 %d:", e);
        {
            ByteCount k;
            for (k = 0; k < out_l; k++) printf(" %02x", out[k]);
        }
        printf("\n");
        TECDisposeConverter(tec);
        {
            TextEncoding tj;
            UInt8 j[16];
            e = TECGetTextEncodingFromInternetName(&tj, "\pShift_JIS");
            printf("internet name Shift_JIS %d base %lu", e, (unsigned long)GetTextEncodingBase(tj));
        }
        {
            Str255 nm;
            TextEncoding enc = CreateTextEncoding(kTextEncodingISOLatin1, 0, 0);
            TECGetTextEncodingInternetName(enc, nm);
            printf(" latin1 name %.*s\n", nm[0], nm + 1);
        }
    }
    {
        UnicodeToTextInfo ui;
        UniChar uc[] = {0x65e5, 0x672c, 0x0041};
        UInt8 o[32];
        ByteCount ir = 0, ol = 0;
        UnicodeMapping m = {
            kTextEncodingUnicodeDefault, CreateTextEncoding(kTextEncodingMacJapanese, 0, 0), kUnicodeUseLatestMapping};
        e = CreateUnicodeToTextInfo(&m, &ui);
        e = ConvertFromUnicodeToText(ui, sizeof uc, uc, 0, 0, NULL, NULL, NULL, sizeof o, &ir, &ol, o);
        printf("Unicode->MacJapanese %d:", e);
        {
            ByteCount k;
            for (k = 0; k < ol; k++) printf(" %02x", o[k]);
        }
        printf("\n");
    }
    {
        Str255 s;
        DateTimeRec dt;
        unsigned long secs = 3000000000UL;
        LongDateTime ld;
        LongDateRec lr;
        SecondsToDate(secs, &dt);
        printf("SecondsToDate %d-%02d-%02d %02d:%02d:%02d dow %d", dt.year, dt.month, dt.day, dt.hour, dt.minute,
            dt.second, dt.dayOfWeek);
        {
            unsigned long b = 0;
            DateToSeconds(&dt, &b);
            printf(" back %lu", b);
        }
        ld = 3000000000LL;
        LongSecondsToDate(&ld, &lr);
        printf(" long %d\n", lr.ld.year);
        DateString(secs, longDate, s, NULL);
        printf("DateString long '%.*s'", s[0], s + 1);
        TimeString(secs, true, s, NULL);
        printf(" TimeString '%.*s'\n", s[0], s + 1);
    }
    {
        SInt32 v = 0;
        e = Gestalt(gestaltSystemVersion, &v);
        printf("Gestalt sysv %d 0x%lx", e, (long)v);
        e = Gestalt(gestaltSystemVersionMajor, &v);
        printf(" major %ld", (long)v);
        e = Gestalt(gestaltPhysicalRAMSizeInMegabytes, &v);
        printf(" ram>0 %d", v > 0);
        e = Gestalt(gestaltNativeCPUtype, &v);
        printf(" cputype %ld", (long)v);
        e = Gestalt(gestaltProcClkSpeed, &v);
        printf(" clk>0 %d", v > 0);
        e = Gestalt('quiz', &v);
        printf(" unknown sel %d\n", e);
    }
    {
        MPQueueID q;
        MPTaskID t;
        void *a, *b, *c;
        MPSemaphoreID sem;
        OSStatus st;
        printf("MP available %d processors %ld", MPLibraryIsLoaded(), (long)MPProcessors() > 0);
        MPCreateQueue(&q);
        st = MPCreateTask(mptask, q, 0, 0, 0, 0, 0, &t);
        st = MPWaitOnQueue(q, &a, &b, &c, kDurationForever);
        printf(" task result %ld %ld %ld (%ld)", (long)a, (long)b, (long)c, (long)st);
        MPCreateSemaphore(2, 1, &sem);
        printf(" sem wait %ld", (long)MPWaitOnSemaphore(sem, kDurationImmediate));
        printf(" again %ld", (long)MPWaitOnSemaphore(sem, kDurationImmediate));
        MPSignalSemaphore(sem);
        printf(" after signal %ld\n", (long)MPWaitOnSemaphore(sem, kDurationImmediate));
    }
    {
        ThreadID t1, t2;
        voidPtr r1 = 0, r2 = 0;
        NewThread(kCooperativeThread, thr, (void *)1, 0, kCreateIfNeeded, &r1, &t1);
        NewThread(kCooperativeThread, thr, (void *)10, 0, kCreateIfNeeded, &r2, &t2);
        {
            int k;
            for (k = 0; k < 10; k++) YieldToAnyThread();
        }
        printf("cooperative threads total %d\n", tcount);
    }
    {
        Collection col = NewCollection();
        long v = 7, sz;
        AddCollectionItem(col, 'num ', 1, sizeof v, &v);
        AddCollectionItem(col, 'num ', 2, 5, "abcd");
        AddCollectionItem(col, 'txt ', 1, 3, "xyz");
        printf("collection count %ld tagged %ld", CountCollectionItems(col), CountTaggedCollectionItems(col, 'num '));
        sz = 0;
        GetCollectionItem(col, 'num ', 2, &sz, NULL);
        printf(" item size %ld\n", sz);
        DisposeCollection(col);
    }
    {
        ICInstance ic;
        OSStatus st = ICStart(&ic, 'Btst');
        ICAttr at;
        Str255 v;
        long sz = sizeof v;
        printf("ICStart %ld", (long)st);
        st = ICGetPref(ic, kICWebSearchPagePrefs, &at, v, &sz);
        printf(" get WebSearch %s", st == noErr || st == icPrefNotFoundErr ? "ok" : "fail");
        {
            ICMapEntry me;
            st = ICMapFilename(ic, "\pphoto.jpg", &me);
            printf(" map .jpg %ld type %.4s\n", (long)st, st ? "----" : (char *)&me.fileType);
        }
        ICStop(ic);
    }
    {
        Str255 s;
        long n;
        NumToString(-12345, s);
        StringToNum("\p6789", &n);
        printf("NumToString '%.*s' StringToNum %ld", s[0], s + 1, n);
        {
            char c[32] = "Hello";
            UppercaseText(c, 5, smSystemScript);
            printf(" Uppercase '%s'", c);
        }
        printf(" RelString %d EqualString %d\n", RelString("\pabc", "\pABD", false, true),
            EqualString("\pabc", "\pABC", false, true));
    }
    {
        char cmd[1300];
        snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
        system(cmd);
    }
    return 0;
}
