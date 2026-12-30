/* cfmp2: CFMachPorts whose other end dies (a client quitting): each wraps a send right, the receive right is then
   destroyed, and CoreFoundation must notice the dead name and invalidate the port (its invalidation callback)
   while the run loop runs; also ports invalidated by hand while messages arrive from another thread. Counts
   only. gcc -arch ppc -O1 -o cfmp2 cfmp2.c -framework CoreFoundation */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static int g_inval, g_msgs, g_nomake, g_silent;

static void inval(CFMachPortRef p, void *info) {
    (void)p;
    (void)info;
    g_inval++;
}

static void cb(CFMachPortRef p, void *msg, CFIndex size, void *info) {
    (void)p;
    (void)msg;
    (void)size;
    (void)info;
    g_msgs++;
}

static mach_port_t g_targets[64];
static volatile int g_ntargets, g_stop;

static void *sender(void *a) {
    (void)a;
    while (!g_stop) {
        int i, n = g_ntargets;
        for (i = 0; i < n; i++) {
            mach_msg_header_t h = {0};
            h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
            h.msgh_size = sizeof h;
            h.msgh_remote_port = g_targets[i];
            h.msgh_id = 77;
            mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        }
        usleep(500);
    }
    return NULL;
}

int main(void) {
    int i, k, round;
    pthread_t t;
    /* 1: dead names */
    for (i = 0; i < 100; i++) {
        mach_port_t r;
        CFMachPortRef p;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &r);
        mach_port_insert_right(mach_task_self(), r, r, MACH_MSG_TYPE_MAKE_SEND);
        /* (the receive right moved to a "client" port set aside: here, a second name holding only the send right) */
        p = CFMachPortCreateWithPort(NULL, r, cb, NULL, NULL);
        CFMachPortSetInvalidationCallBack(p, inval);
        CFMachPortInvalidate(p);
        CFRelease(p);
        mach_port_mod_refs(mach_task_self(), r, MACH_PORT_RIGHT_RECEIVE, -1);
        mach_port_deallocate(mach_task_self(), r);
    }
    printf("invalidated by hand: %d of 100 callbacks\n", g_inval);
    /* 2: receive ports on the run loop, messages from another thread, invalidated while it sends */
    g_inval = 0;
    pthread_create(&t, NULL, sender, NULL);
    for (round = 0; round < 10; round++) {
        CFMachPortRef ps[16];
        CFRunLoopSourceRef ss[16];
        for (k = 0; k < 16; k++) {
            ps[k] = CFMachPortCreate(NULL, cb, NULL, NULL);
            CFMachPortSetInvalidationCallBack(ps[k], inval);
            ss[k] = CFMachPortCreateRunLoopSource(NULL, ps[k], 0);
            CFRunLoopAddSource(CFRunLoopGetCurrent(), ss[k], kCFRunLoopDefaultMode);
            g_targets[k] = CFMachPortGetPort(ps[k]);
        }
        g_ntargets = 16;
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        g_ntargets = 0;
        usleep(2000);
        for (k = 0; k < 16; k++) {
            CFRunLoopSourceInvalidate(ss[k]);
            CFRelease(ss[k]);
            CFMachPortInvalidate(ps[k]);
            CFRelease(ps[k]);
        }
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    }
    g_stop = 1;
    pthread_join(t, NULL);
    printf("run loop ports invalidated: %d of 160 callbacks, messages received: %s\n", g_inval,
        g_msgs > 100 ? "many" : "few");
    /* 3: a send right whose receive right dies */
    g_inval = 0;
    for (i = 0; i < 50; i++) {
        mach_port_t r, s2 = MACH_PORT_NULL;
        CFMachPortRef p;
        CFRunLoopSourceRef src;
        mach_msg_type_name_t got;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &r);
        mach_port_extract_right(mach_task_self(), r, MACH_MSG_TYPE_MAKE_SEND, &s2, &got);
        p = CFMachPortCreateWithPort(NULL, s2, cb, NULL, NULL);
        if (!p) {
            g_nomake++;
            continue;
        }
        {
            int before = g_inval;
            CFMachPortSetInvalidationCallBack(p, inval);
            src = CFMachPortCreateRunLoopSource(NULL, p, 0);
            CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
            mach_port_mod_refs(mach_task_self(), r, MACH_PORT_RIGHT_RECEIVE, -1);
            for (k = 0; k < 200 && CFMachPortIsValid(p); k++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
            if (!CFMachPortIsValid(p)) g_silent++;
            (void)before;
        }
        CFRunLoopSourceInvalidate(src);
        CFRelease(src);
        CFMachPortInvalidate(p);
        CFRelease(p);
    }
    printf("dead send rights noticed: %s\n", g_silent == 50 ? "all 50" : g_silent >= 40 ? "most" : "few");
    fprintf(stderr, "(made %d, invalid in time %d, callbacks %d)\n", 50 - g_nomake, g_silent, g_inval);
    return 0;
}
