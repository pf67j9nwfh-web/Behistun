/* fseq: FSEvents - a stream on a fresh folder sees a file created in it (path reported, latency 0.2 s) */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
static int hits;
static char dir[128];

static void cb(ConstFSEventStreamRef s, void *i, size_t n, void *paths, const FSEventStreamEventFlags fl[],
    const FSEventStreamEventId ids[]) {
    size_t k;
    for (k = 0; k < n; k++)
        if (strstr(((char **)paths)[k], "fseq.")) hits++;
    CFRunLoopStop(CFRunLoopGetCurrent());
}

static void mk(CFRunLoopTimerRef t, void *i) {
    char p[200];
    int fd;
    snprintf(p, sizeof p, "%s/newfile", dir);
    fd = open(p, O_CREAT | O_WRONLY, 0644);
    write(fd, "x", 1);
    close(fd);
}

int main(void) {
    CFStringRef d;
    CFArrayRef a;
    FSEventStreamRef s;
    char rp[200];
    snprintf(dir, sizeof dir, "/tmp/fseq.%d", (int)getpid());
    mkdir(dir, 0755);
    realpath(dir, rp);
    snprintf(dir, sizeof dir, "%s", rp);
    d = CFStringCreateWithCString(0, dir, kCFStringEncodingUTF8);
    a = CFArrayCreate(0, (const void **)&d, 1, &kCFTypeArrayCallBacks);
    s = FSEventStreamCreate(0, cb, 0, a, kFSEventStreamEventIdSinceNow, 0.2, kFSEventStreamCreateFlagNone);
    FSEventStreamScheduleWithRunLoop(s, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("start %d\n", FSEventStreamStart(s));
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + 0.5, 0, 0, 0, mk, 0),
        kCFRunLoopDefaultMode);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, false);
    printf("event for the folder %s\n", hits ? "yes" : "no");
    FSEventStreamStop(s);
    {
        char p[200];
        snprintf(p, sizeof p, "%s/newfile", dir);
        unlink(p);
    }
    rmdir(dir);
    return 0;
}
