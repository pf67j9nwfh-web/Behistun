/* carbq: older Carbon services PowerPC apps lean on - Thread Manager cooperative threads (YieldToThread,
   SetThreadState), Time Manager tasks (InstallXTimeTask / PrimeTimeTask), async File Manager reads with a
   completion routine (PBReadForkAsync), Memory Manager handles (resize, lock, HandToHand, Munger),
   Gestalt selectors, Process Manager self info, Microseconds monotonic, Delay, TickCount progress.
   gcc -arch ppc -o carbq carbq.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
static int order[16], no;
static ThreadID t1, t2;

static voidPtr th(void *p) {
    long id = (long)p;
    int i;
    for (i = 0; i < 3; i++) {
        order[no++] = (int)(id * 10 + i);
        YieldToAnyThread();
    }
    return 0;
}

static volatile int fired;
static TMTask tm;

static void tmproc(TMTaskPtr t) {
    fired++;
    if (fired < 3) PrimeTimeTask((QElemPtr)t, 5);
}

static volatile int done;
static OSErr doneErr;
static ByteCount doneCount;

static void comp(ParmBlkPtr pb) {
    done = 1;
    doneErr = pb->ioParam.ioResult;
    doneCount = ((FSForkIOParam *)pb)->actualCount;
}

int main(void) {
    long g = 0;
    int i;
    NewThread(kCooperativeThread, th, (void *)1, 0, kCreateIfNeeded, 0, &t1);
    NewThread(kCooperativeThread, th, (void *)2, 0, kCreateIfNeeded, 0, &t2);
    for (i = 0; i < 6 && no < 6; i++) YieldToAnyThread();
    while (no < 6) YieldToAnyThread();
    printf("threads order");
    for (i = 0; i < no; i++) printf(" %d", order[i]);
    printf("\n");
    tm.tmAddr = NewTimerUPP(tmproc);
    InstallXTimeTask((QElemPtr)&tm);
    PrimeTimeTask((QElemPtr)&tm, 5);
    {
        UInt32 t0 = TickCount();
        while (fired < 3 && TickCount() - t0 < 120) { Delay(1, 0); }
    }
    RemoveTimeTask((QElemPtr)&tm);
    printf("time manager fired %d\n", fired);
    {
        FSRef ref;
        FSForkIOParam pb;
        SInt16 fork;
        static char buf[4096];
        HFSUniStr255 dn;
        FSGetDataForkName(&dn);
        FSPathMakeRef((const UInt8 *)"/etc/hosts", &ref, 0);
        FSOpenFork(&ref, dn.length, dn.unicode, fsRdPerm, &fork);
        memset(&pb, 0, sizeof pb);
        pb.forkRefNum = fork;
        pb.positionMode = fsFromStart;
        pb.positionOffset = 0;
        pb.requestCount = 16;
        pb.buffer = buf;
        pb.ioCompletion = NewIOCompletionUPP((IOCompletionProcPtr)comp);
        PBReadForkAsync(&pb);
        {
            UInt32 t0 = TickCount();
            while (!done && TickCount() - t0 < 300) {
                YieldToAnyThread();
                Delay(1, 0);
            }
        }
        printf("async read done %d err %d count %lu\n", done, doneErr, (unsigned long)doneCount);
        FSCloseFork(fork);
    }
    {
        Handle h = NewHandle(10), h2;
        char *s;
        strcpy(*h, "abcdefghi");
        SetHandleSize(h, 4000);
        HLock(h);
        s = *h;
        printf("handle size %ld err %d data %s locked %d\n", (long)GetHandleSize(h), MemError(), s,
            (HGetState(h) & 0x80) != 0);
        HUnlock(h);
        h2 = h;
        HandToHand(&h2);
        Munger(h2, 0, "cde", 3, "XY", 2);
        printf("munger %.8s size %ld\n", *h2, (long)GetHandleSize(h2));
    }
    Gestalt(gestaltSystemVersion, &g);
    printf("gestalt sysv %lx", g);
    Gestalt(gestaltPhysicalRAMSizeInMegabytes, &g);
    printf(" ram>0 %d", g > 0);
    Gestalt(gestaltNativeCPUtype, &g);
    printf(" cpu %lx", g);
    printf(" altivec %d",
        Gestalt(gestaltPowerPCProcessorFeatures, &g) == 0 && (g & (1 << gestaltPowerPCHasVectorInstructions)) != 0);
    printf("\n");
    {
        ProcessSerialNumber psn;
        ProcessInfoRec pi;
        Str255 nm;
        GetCurrentProcess(&psn);
        memset(&pi, 0, sizeof pi);
        pi.processInfoLength = sizeof pi;
        pi.processName = nm;
        printf("process info %d name %.*s type %.4s\n", GetProcessInformation(&psn, &pi), nm[0], nm + 1,
            (char *)&pi.processType);
    }
    {
        UnsignedWide a, b;
        Microseconds(&a);
        Delay(3, 0);
        Microseconds(&b);
        printf("microseconds monotonic %d >=40ms %d\n", b.lo - a.lo > 0, (b.lo - a.lo) >= 40000);
    }
    return 0;
}
