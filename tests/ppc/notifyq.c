/* notifyq: Darwin notifications (libnotify / notifyd) - check, file descriptor, Mach port and signal delivery
   of a name this process posts, state values, suspend/resume, a system name (clock change), and
   CFNotificationCenterGetDarwinNotifyCenter delivering on a run loop. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <notify.h>
#include <mach/mach.h>
#include <sys/select.h>
#include <CoreFoundation/CoreFoundation.h>
static volatile int sigs, cfhits;

static void onsig(int s) {
    sigs++;
}

static void cfcb(CFNotificationCenterRef c, void *o, CFStringRef n, const void *obj, CFDictionaryRef i) {
    cfhits++;
}

int main(void) {
    int tc, tf, tm, ts, fd, chk = 0, r, tok2;
    mach_port_t mp = MACH_PORT_NULL;
    uint64_t st = 0;
    char name[64];
    setvbuf(stdout, 0, _IONBF, 0);
    snprintf(name, sizeof name, "io.github.behistun.notifyq.%d", (int)getpid());
    r = notify_register_check(name, &tc);
    printf("register_check %d", r);
    notify_check(tc, &chk);
    printf(" first check %d", chk);
    notify_check(tc, &chk);
    printf(" second %d\n", chk);
    r = notify_register_file_descriptor(name, &fd, 0, &tf);
    printf("register_fd %d\n", r);
    r = notify_register_mach_port(name, &mp, 0, &tm);
    printf("register_mach_port %d\n", r);
    signal(SIGUSR1, onsig);
    r = notify_register_signal(name, SIGUSR1, &ts);
    printf("register_signal %d\n", r);
    r = notify_post(name);
    printf("post %d\n", r);
    usleep(200000);
    notify_check(tc, &chk);
    printf("check after post %d\n", chk);
    {
        fd_set f;
        struct timeval tv = {1, 0};
        int tok = -1;
        FD_ZERO(&f);
        FD_SET(fd, &f);
        r = select(fd + 1, &f, 0, 0, &tv);
        if (r > 0) read(fd, &tok, 4);
        printf("fd readable %d token matches %d\n", r, (int)ntohl(tok) == tf);
    }
    {
        struct {
            mach_msg_header_t h;
            char pad[64];
        } m;

        memset(&m, 0, sizeof m);
        r = mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m, mp, 1000, MACH_PORT_NULL);
        printf("mach message %d id matches %d\n", r, m.h.msgh_id == tm);
    }
    printf("signals %d\n", sigs);
    r = notify_set_state(tc, 0x123456789ull);
    notify_get_state(tc, &st);
    printf("state set %d get %llx\n", r, (unsigned long long)st);
    notify_suspend(tc);
    notify_post(name);
    usleep(100000);
    notify_check(tc, &chk);
    printf("suspended check %d", chk);
    notify_resume(tc);
    usleep(100000);
    notify_check(tc, &chk);
    printf(" after resume %d\n", chk);
    r = notify_register_check("com.apple.system.clock_set", &tok2);
    printf("system name register %d\n", r);
    printf("cancel %d\n", notify_cancel(tc));
    {
        CFNotificationCenterRef dc = CFNotificationCenterGetDarwinNotifyCenter();
        CFStringRef n = CFStringCreateWithCString(0, name, kCFStringEncodingUTF8);
        int k;
        CFNotificationCenterAddObserver(
            dc, (void *)1, cfcb, n, NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterPostNotification(dc, n, NULL, NULL, true);
        for (k = 0; k < 20 && !cfhits; k++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, true);
        printf("darwin notify center delivered %d\n", cfhits);
    }
    return 0;
}
