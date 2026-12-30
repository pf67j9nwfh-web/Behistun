/* daej.c - PowerPC test for DiskArbitration disk-eject callbacks and session lifecycle. */
#include <DiskArbitration/DiskArbitration.h>
#include <stdio.h>
#include <unistd.h>
static int done;

static void cb(DADiskRef d, DADissenterRef dis, void *ctx) {
    printf("%s callback: disk %s dissenter %s status %#x\n", (char *)ctx,
        DADiskGetBSDName(d) ? DADiskGetBSDName(d) : "?", dis ? "yes" : "no",
        dis ? (unsigned)DADissenterGetStatus(dis) : 0);
    done = 1;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

int main(int argc, char **argv) {
    DASessionRef s;
    DADiskRef d;
    if (argc < 3) {
        fprintf(stderr, "usage: daej unmount|eject diskNsM\n");
        return 2;
    }
    alarm(60);
    s = DASessionCreate(NULL);
    if (!s) {
        printf("no session\n");
        return 1;
    }
    DASessionScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    d = DADiskCreateFromBSDName(NULL, s, argv[2]);
    if (!d) {
        printf("no disk\n");
        return 1;
    }
    if (argv[1][0] == 'e')
        DADiskEject(d, kDADiskEjectOptionDefault, cb, "eject");
    else
        DADiskUnmount(d, kDADiskUnmountOptionDefault, cb, "unmount");
    if (!done) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 30, false);
    printf("done %d\n", done);
    return 0;
}
