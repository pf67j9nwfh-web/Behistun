/* CFMachPort invalidation when the port dies: a CFMachPort on a send right whose receive right is
   destroyed, and one on a child process's task port when the child exits. */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>

static int g_inval;

static void inval(CFMachPortRef p, void *info) {
    (void)p;
    g_inval += (int)(long)info;
}

int main(void) {
    mach_port_t task = mach_task_self(), r;
    CFMachPortRef mp;
    int i;
    /* 1: a send right whose receive right goes away */
    mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &r);
    mach_port_insert_right(task, r, r, MACH_MSG_TYPE_MAKE_SEND);
    mach_port_mod_refs(task, r, MACH_PORT_RIGHT_SEND, 1);
    mp = CFMachPortCreateWithPort(NULL, r, NULL, &(CFMachPortContext){0, (void *)1, 0, 0, 0}, NULL);
    CFMachPortSetInvalidationCallBack(mp, inval);
    {
        CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, mp, 0);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
        CFRelease(src);
    }
    mach_port_mod_refs(task, r, MACH_PORT_RIGHT_RECEIVE, -1);
    for (i = 0; i < 40 && !g_inval; i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    printf("send right, receive destroyed: invalidated %d, valid %d\n", g_inval == 1, (int)CFMachPortIsValid(mp));
    /* 2: a child's task port, the child exits */
    {
        pid_t pid = fork();
        mach_port_t ct = MACH_PORT_NULL;
        if (pid == 0) {
            usleep(300000);
            _exit(0);
        }
        if (task_for_pid(task, pid, &ct) != KERN_SUCCESS) {
            printf("child task port: task_for_pid not allowed\n");
        } else {
            CFMachPortRef cp =
                CFMachPortCreateWithPort(NULL, ct, NULL, &(CFMachPortContext){0, (void *)2, 0, 0, 0}, NULL);
            CFMachPortSetInvalidationCallBack(cp, inval);
            CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, cp, 0);
            CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
            CFRelease(src);
            for (i = 0; i < 60 && g_inval < 3; i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
            printf("child task port: invalidated %d\n", g_inval == 3);
        }
        waitpid(pid, NULL, 0);
    }
    return 0;
}
