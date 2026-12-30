/* oldq: older Carbon services: Multiprocessing Services (critical regions, events, queues, semaphores,
   MPAllocateAligned, MPDelayUntil, task weights), Memory Manager (TempNewHandle, MaxBlock, HGetState/HSetState,
   HandToHand, Munger, PtrAndHand), Code Fragment Manager (GetSharedLibrary, FindSymbol, CountSymbols,
   CloseConnection), File Manager
   parameter blocks (PBGetCatInfoSync, PBHGetVolParmsSync, PBDirCreateSync, PBHDeleteSync). Facts only. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static MPCriticalRegionID g_cr;
static MPEventID g_ev;
static MPQueueID g_q;
static MPSemaphoreID g_sem;
static volatile long g_count;

static OSStatus task(void *arg) {
    int i;
    for (i = 0; i < 1000; i++) {
        MPEnterCriticalRegion(g_cr, kDurationForever);
        g_count++;
        MPExitCriticalRegion(g_cr);
    }
    MPSetEvent(g_ev, 1u << (long)arg);
    MPNotifyQueue(g_q, arg, (void *)(long)(i * 2), (void *)3);
    MPSignalSemaphore(g_sem);
    return (OSStatus)(long)arg;
}

static long adder(long a, long b) {
    return a + b;
}

int main(void) {
    OSStatus s;
    int i;
    printf("MPLibraryIsLoaded %d processors some %d\n", MPLibraryIsLoaded(), MPProcessors() > 0);
    MPCreateCriticalRegion(&g_cr);
    MPCreateEvent(&g_ev);
    MPCreateQueue(&g_q);
    MPCreateSemaphore(10, 0, &g_sem);
    MPQueueID term;
    MPCreateQueue(&term);
    MPTaskID t[3];
    for (i = 0; i < 3; i++) {
        s = MPCreateTask(task, (void *)(long)(i + 1), 0, term, (void *)(long)(100 + i), 0, 0, &t[i]);
        if (s) printf("MPCreateTask %ld\n", (long)s);
    }
    for (i = 0; i < 3; i++) printf("semaphore wait %ld\n", (long)MPWaitOnSemaphore(g_sem, kDurationForever));
    void *p1, *p2, *p3;
    long sum = 0;
    for (i = 0; i < 3; i++) {
        MPWaitOnQueue(g_q, &p1, &p2, &p3, kDurationForever);
        sum += (long)p1 * 100 + (long)p2 + (long)p3;
    }
    printf("queue sum %ld\n", sum);
    MPEventFlags f = 0;
    s = MPWaitForEvent(g_ev, &f, kDurationImmediate);
    printf("event %ld flags %lx\n", (long)s, (unsigned long)f);
    s = MPWaitForEvent(g_ev, &f, kDurationImmediate);
    printf("event again %ld\n", (long)s);
    long tsum = 0;
    for (i = 0; i < 3; i++) {
        MPWaitOnQueue(term, &p1, &p2, &p3, kDurationForever);
        tsum += (long)p1 * 10 + (long)p2;
    }
    printf("termination sum %ld count %ld\n", tsum, g_count);
    printf("semaphore timeout %ld\n", (long)MPWaitOnSemaphore(g_sem, 10 * kDurationMillisecond));
    void *al = MPAllocateAligned(1000, kMPAllocate4096ByteAligned, kMPAllocateClearMask);
    printf("MPAllocateAligned %d aligned %d clear %d\n", al != 0, ((unsigned long)al & 4095) == 0,
        al && ((char *)al)[999] == 0);
    MPFree(al);
    AbsoluteTime now = UpTime(), later = AddDurationToAbsolute(50 * kDurationMillisecond, now);
    MPDelayUntil(&later);
    Duration took = AbsoluteDeltaToDuration(UpTime(), now);
    if (took < 0) took = -took / 1000;
    printf("MPDelayUntil 50 ms ok %d\n", took >= 45 && took < 1000);
    printf("MPCurrentTaskID %d\n", MPCurrentTaskID() != 0);
    MPDeleteCriticalRegion(g_cr);
    MPDeleteEvent(g_ev);
    MPDeleteQueue(g_q);
    MPDeleteSemaphore(g_sem);
    MPDeleteQueue(term);

    OSErr e;
    Handle th = TempNewHandle(1000, &e);
    printf("TempNewHandle %d %d size %ld\n", e, th != 0, th ? (long)GetHandleSize(th) : -1L);
    printf("MaxBlock some %d FreeMem some %d\n", MaxBlock() > 0, FreeMem() > 0);
    Handle h = NewHandle(10);
    memcpy(*h, "0123456789", 10);
    SInt8 st = HGetState(h);
    HLock(h);
    SInt8 locked = HGetState(h);
    HSetState(h, st);
    printf("HGetState locked bit %d restored %d\n", (locked & 0x80) != 0, HGetState(h) == st);
    Handle h2 = h;
    e = HandToHand(&h2);
    printf("HandToHand %d copy %d same %d\n", e, h2 != h, memcmp(*h2, *h, 10) == 0);
    long m = Munger(h, 0, "345", 3, "ab", 2);
    printf("Munger %ld size %ld text %.9s\n", m, (long)GetHandleSize(h), *h);
    e = PtrAndHand("XY", h, 2);
    printf("PtrAndHand %d size %ld end %.2s\n", e, (long)GetHandleSize(h), *h + GetHandleSize(h) - 2);
    printf("RecoverHandle same %d\n", RecoverHandle(*h) == h);
    DisposeHandle(h);
    DisposeHandle(h2);
    if (th) DisposeHandle(th);

    CFragConnectionID conn = 0;
    Ptr main = 0;
    Str255 err;
    e = GetSharedLibrary("\pCarbonLib", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err);
    printf("GetSharedLibrary CarbonLib %d conn %d\n", e, conn != 0);
    if (!e) {
        CFragSymbolClass cls;
        Ptr sym = 0;
        long n = 0;
        e = FindSymbol(conn, "\pTickCount", &sym, &cls);
        printf("FindSymbol TickCount %d found %d class %d\n", e, sym != 0, cls);
        e = FindSymbol(conn, "\pNoSuchFunctionHere", &sym, &cls);
        printf("FindSymbol missing %d\n", e);
        CountSymbols(conn, &n);
        printf("CountSymbols some %d\n", n > 100);
        CloseConnection(&conn);
    }
    e = GetSharedLibrary("\pNoSuchLibraryHere", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err);
    printf("GetSharedLibrary missing %d\n", e);

    FSRef tmp;
    FSCatalogInfo ci;
    FSSpec spec;
    FSPathMakeRef((const UInt8 *)"/tmp", &tmp, NULL);
    FSGetCatalogInfo(&tmp, kFSCatInfoNodeID | kFSCatInfoVolume, &ci, NULL, &spec, NULL);
    CInfoPBRec pb;
    Str255 name;
    memset(&pb, 0, sizeof pb);
    memcpy(name, spec.name, spec.name[0] + 1);
    pb.dirInfo.ioNamePtr = name;
    pb.dirInfo.ioVRefNum = spec.vRefNum;
    pb.dirInfo.ioDrDirID = spec.parID;
    pb.dirInfo.ioFDirIndex = 0;
    e = PBGetCatInfoSync(&pb);
    printf("PBGetCatInfo /tmp %d dir %d same id %d\n", e, (pb.dirInfo.ioFlAttrib & 0x10) != 0,
        (UInt32)pb.dirInfo.ioDrDirID == ci.nodeID);
    char nm[64];
    snprintf(nm, sizeof nm, "oldq%d", getpid());
    Str255 pn;
    pn[0] = strlen(nm);
    memcpy(pn + 1, nm, pn[0]);
    HFileParam hp;
    memset(&hp, 0, sizeof hp);
    hp.ioNamePtr = pn;
    hp.ioVRefNum = spec.vRefNum;
    hp.ioDirID = ci.nodeID;
    e = PBDirCreateSync((HParmBlkPtr)&hp);
    printf("PBDirCreate %d new id %d\n", e, hp.ioDirID != (long)ci.nodeID && hp.ioDirID != 0);
    memset(&hp, 0, sizeof hp);
    hp.ioNamePtr = pn;
    hp.ioVRefNum = spec.vRefNum;
    hp.ioDirID = ci.nodeID;
    e = PBHDeleteSync((HParmBlkPtr)&hp);
    printf("PBHDelete %d again %d\n", e, PBHDeleteSync((HParmBlkPtr)&hp));
    GetVolParmsInfoBuffer vp;
    HParamBlockRec vpb;
    memset(&vpb, 0, sizeof vpb);
    vpb.ioParam.ioVRefNum = spec.vRefNum;
    vpb.ioParam.ioBuffer = (Ptr)&vp;
    vpb.ioParam.ioReqCount = sizeof vp;
    e = PBHGetVolParmsSync(&vpb);
    printf("PBHGetVolParms %d version some %d\n", e, vp.vMVersion > 0);
    return 0;
}
