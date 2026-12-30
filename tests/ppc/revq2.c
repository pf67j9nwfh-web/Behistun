/* revq2: more faults found in the 1.2.0 code review: tables that filled up, and an Apple event handler that asks another
   program. Without an argument every check runs in a process of its own; "revq2 NAME" runs one.
   gcc -arch ppc -o revq2 revq2.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static const char *g_self;

/* 700 threads one after another, each with exception ports of its own: the next ones still get theirs, and a new thread
   starts with none */
static int g_set, g_got, g_clean;

static void *with_ports(void *port) {
    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_msg_type_number_t n = EXC_TYPES_COUNT, i;
    exception_handler_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    mach_port_t p = *(mach_port_t *)port, me = mach_thread_self();
    int any = 0;
    if (!thread_get_exception_ports(me, EXC_MASK_ALL & ~EXC_MASK_RPC_ALERT, masks, &n, ports, behaviors, flavors))
        for (i = 0; i < n; i++) any |= ports[i] == p;
    g_clean += !any;
    g_set += !thread_set_exception_ports(me, EXC_MASK_ARITHMETIC, p, EXCEPTION_DEFAULT, THREAD_STATE_NONE);
    n = EXC_TYPES_COUNT;
    if (!thread_get_exception_ports(me, EXC_MASK_ARITHMETIC, masks, &n, ports, behaviors, flavors) && n == 1)
        g_got += ports[0] == p;
    mach_port_deallocate(mach_task_self(), me);
    return 0;
}

static void t_exc(void) {
    mach_port_t p;
    int i;
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
    mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND);
    for (i = 0; i < 700; i++) {
        pthread_t t;
        if (pthread_create(&t, 0, with_ports, &p)) break;
        pthread_join(t, 0);
    }
    printf("exception ports: %d threads, new ones without %d, set %d, read back %d\n", i, g_clean, g_set, g_got);
}

/* 40 pasteboards with a promise keeper: the last one's promise is kept, and the first one's */
static int g_kept;

static OSStatus keep(PasteboardRef pb, PasteboardItemID item, CFStringRef flavor, void *context) {
    CFDataRef d = CFDataCreate(0, (const UInt8 *)context, 4);
    OSStatus e = PasteboardPutItemFlavor(pb, item, flavor, d, 0);
    CFRelease(d);
    g_kept++;
    return e;
}

static void t_pb(void) {
    PasteboardRef pb[40];
    char names[40][8];
    int i, made = 0, right = 0;
    for (i = 0; i < 40; i++) {
        sprintf(names[i], "p%03d", i);
        if (PasteboardCreate(kPasteboardUniqueName, &pb[i])) break;
        PasteboardClear(pb[i]);
        PasteboardSetPromiseKeeper(pb[i], keep, names[i]);
        made += !PasteboardPutItemFlavor(pb[i], (PasteboardItemID)1, CFSTR("com.example.revq2"), kPasteboardPromisedData, 0);
    }
    for (i = 39; i >= 0; i -= 13) {
        CFDataRef d = 0;
        if (!PasteboardCopyItemFlavorData(pb[i], (PasteboardItemID)1, CFSTR("com.example.revq2"), &d) && d)
            right += CFDataGetLength(d) == 4 && !memcmp(CFDataGetBytePtr(d), names[i], 4);
    }
    printf("pasteboards made %d, promises kept %d, right %d of 4\n", made, g_kept, right);
}

/* 700 windows one after another, with a tracking area */
static void t_win(void) {
    int i, made = 0, tracked = 0, moved = 0;
    for (i = 0; i < 700; i++) {
        Rect r = {100, 100, 200, 300}, q;
        WindowRef w;
        HIViewRef content = 0;
        HIViewTrackingAreaRef area;
        if (CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowCompositingAttribute |
                    kWindowStandardHandlerAttribute | kWindowMetalAttribute, &r, &w)) break;
        made++;
        HIViewFindByID(HIViewGetRoot(w), kHIViewWindowContentID, &content);
        tracked += !HIViewNewTrackingArea(content, 0, i, &area);
        OffsetRect(&r, 50, 60);
        SetWindowBounds(w, kWindowContentRgn, &r);
        GetWindowBounds(w, kWindowContentRgn, &q);
        moved += q.left == 150 && q.top == 160;
        DisposeWindow(w);
    }
    printf("windows %d, moved %d, tracking areas %d\n", made, moved, tracked);
}

/* 600 drags with an item each (these calls are 32-bit only) */
static void t_drag(void) {
#ifndef __LP64__
    int i, drags = 0;
    for (i = 0; i < 600; i++) {
        DragRef d;
        Size n = 4;
        char b[5] = "";
        if (NewDrag(&d)) break;
        if (!AddDragItemFlavor(d, 1, 'TEXT', "abcd", 4, 0) && !GetFlavorData(d, 1, 'TEXT', b, &n, 0)) drags += !strcmp(b, "abcd");
        DisposeDrag(d);
    }
    printf("drags %d\n", drags);
#endif
}

/* Three programs: "ask" sends an event to "middle", whose handler asks "last" and adds one to its answer. */
static int g_last;

static OSErr ask(pid_t pid, SInt32 *out, long ticks) {
    AEDesc to = {typeNull, 0};
    AppleEvent ev = {typeNull, 0}, rep = {typeNull, 0};
    ProcessSerialNumber psn;
    OSErr e = GetProcessForPID(pid, &psn);
    if (!e) e = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &to);
    if (!e) e = AECreateAppleEvent('RVq2', 'askn', &to, kAutoGenerateReturnID, kAnyTransactionID, &ev);
    if (!e) e = AESendMessage(&ev, &rep, kAEWaitReply | kAENeverInteract, ticks);
    if (!e) e = AEGetParamPtr(&rep, keyDirectObject, typeSInt32, 0, out, 4, 0);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&rep);
    AEDisposeDesc(&to);
    return e;
}

static OSErr answer(const AppleEvent *ev, AppleEvent *rep, long refcon) {
    SInt32 v = 41;
    OSErr e = 0;
    if (g_last) {
        e = ask(g_last, &v, 600);
        v = e ? e : v + 1;
    }
    AEPutParamPtr(rep, keyDirectObject, typeSInt32, &v, 4);
    return 0;
}

static void serve(int last) {
    ProcessSerialNumber psn = {0, kCurrentProcess};
    g_last = last;
    TransformProcessType(&psn, kProcessTransformToForegroundApplication);
    AEInstallEventHandler('RVq2', 'askn', NewAEEventHandlerUPP(answer), 0, false);
    alarm(40);
    RunApplicationEventLoop();
}

static pid_t start(const char *what, pid_t arg) {
    char num[20];
    char *av[] = {(char *)g_self, (char *)what, num, 0};
    pid_t p = 0;
    sprintf(num, "%d", (int)arg);
    posix_spawn(&p, g_self, 0, 0, av, environ);
    return p;
}

static void t_ae(void) {
    ProcessSerialNumber psn;
    pid_t last, middle;
    SInt32 v = 0;
    OSErr e;
    int i, right = 0;
    GetCurrentProcess(&psn);
    last = start("serve", 0);
    middle = start("serve", last);
    for (i = 0; i < 100 && (GetProcessForPID(last, &psn) || GetProcessForPID(middle, &psn)); i++) usleep(100000);
    sleep(2);
    for (i = 0; i < 5; i++) {
        v = 0;
        e = ask(middle, &v, 1200);
        right += !e && v == 42;
    }
    printf("asked through a handler: %d of 5 right", right);
    if (right < 5) printf(" (error %d, answer %d)", e, (int)v);
    printf("\n");
    kill(middle, SIGKILL);
    kill(last, SIGKILL);
    waitpid(middle, 0, 0);
    waitpid(last, 0, 0);
}

static const struct {
    const char *name;
    void (*run)(void);
} g_checks[] = {{"exc", t_exc}, {"pb", t_pb}, {"win", t_win}, {"drag", t_drag}, {"ae", t_ae}};

int main(int argc, char **argv) {
    unsigned i;
    g_self = argv[0];
    setvbuf(stdout, 0, _IOLBF, 0);
    if (argc > 2 && !strcmp(argv[1], "serve")) serve(atoi(argv[2]));
    for (i = 0; i < sizeof g_checks / sizeof *g_checks; i++) {
        if (argc > 1) {
            if (!strcmp(argv[1], g_checks[i].name)) g_checks[i].run();
        } else {
            char *av[] = {argv[0], (char *)g_checks[i].name, 0};
            pid_t p;
            int st = 0;
            if (posix_spawn(&p, argv[0], 0, 0, av, environ)) continue;
            waitpid(p, &st, 0);
            if (st) printf("%s ended with %d\n", g_checks[i].name, st);
        }
    }
    return 0;
}
