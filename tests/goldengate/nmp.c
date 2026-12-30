/* nmp [secs]: notify_register_mach_port for kernel mount/unmount, CFMachPort run loop sources; prints each callback */
#include <CoreFoundation/CoreFoundation.h>
#include <notify.h>
#include <stdio.h>
#include <stdlib.h>
#include <mach/mach.h>

static void cb(CFMachPortRef p, void *msg, CFIndex size, void *info) {
    mach_msg_header_t *h = msg;
    printf("callback %s: id %d size %ld\n", (const char *)info, h ? h->msgh_id : -1, (long)size);
    fflush(stdout);
}

static void add(const char *name, const char *tag) {
    mach_port_t port = MACH_PORT_NULL;
    int tok = -1;
    uint32_t s = notify_register_mach_port(name, &port, 0, &tok);
    CFMachPortContext ctx = {0, (void *)tag, 0, 0, 0};
    CFMachPortRef mp;
    CFRunLoopSourceRef src;
    printf("register %s -> status %u port 0x%x token %d\n", name, s, port, tok);
    if (s) return;
    mp = CFMachPortCreateWithPort(NULL, port, cb, &ctx, NULL);
    src = mp ? CFMachPortCreateRunLoopSource(NULL, mp, 0) : NULL;
    if (src) CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode);
    printf("  machport %p source %p\n", (void *)mp, (void *)src);
}

int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 30, i;
    if (secs <= 0) secs = 30;
    add("com.apple.system.kernel.mount", "mount");
    add("com.apple.system.kernel.unmount", "unmount");
    fflush(stdout);
    for (i = 0; i < secs; i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
    printf("done\n");
    return 0;
}
