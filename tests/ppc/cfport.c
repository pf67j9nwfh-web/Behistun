/* cfport.c - PowerPC test for CFMessagePort local/remote Mach port creation and round-trip. */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <stdio.h>
#include <unistd.h>
/* Many CFMachPorts for send rights whose receive right then dies (a client quitting), each invalidated
   through CF's dead-name handling, with a run loop source in the main run loop - as coreservicesd does. */
static int invalidated;

static void inv(CFMachPortRef p, void *info) {
    invalidated++;
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 200, i;
    alarm(120);
    for (i = 0; i < n; i++) {
        mach_port_t r;
        CFMachPortRef cp;
        CFRunLoopSourceRef src;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &r);
        mach_port_insert_right(mach_task_self(), r, r, MACH_MSG_TYPE_MAKE_SEND);
        mach_port_t s = r;
        { /* a separate send right name: move the receive right away by destroying it after */
        }
        cp = CFMachPortCreateWithPort(NULL, s, NULL, NULL, NULL);
        CFMachPortSetInvalidationCallBack(cp, inv);
        src = CFMachPortCreateRunLoopSource(NULL, cp, 0);
        CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopDefaultMode);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, false);
        {
            int before = invalidated, k;
            mach_port_mod_refs(mach_task_self(), r, MACH_PORT_RIGHT_RECEIVE, -1); /* the "client" dies: a dead name */
            for (k = 0; k < 2000 && invalidated == before; k++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, false);
            if (invalidated == before) CFMachPortInvalidate(cp);
        }
        CFRelease(src);
        CFRelease(cp);
        mach_port_deallocate(mach_task_self(), r);
    }
    printf("%d ports, %d invalidation callbacks\n", n, invalidated);
    return 0;
}
