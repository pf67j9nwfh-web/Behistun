/* gcreg: threads made with pthread_create ask for their NSThread while the collector's own thread runs; each must get
   its own, and keep it. gcc -w -arch ppc64 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -O1
   -fobjc-gc-only -o gcreg gcreg.m -framework Foundation */
#import <Foundation/Foundation.h>
#include <objc/objc-auto.h>
#include <pthread.h>
static volatile int stop, live, ready, go;
static id seen[64];

static void *raw(void *q) {
    while (!go);
    id t = [NSThread currentThread];
    seen[(long)q] = 0;
    NSMakeCollectable(CFRetain(t));
    seen[(long)q] = t;
    __sync_fetch_and_add(&ready, 1);
    while (!stop) usleep(1000);
    if ([NSThread currentThread] != t) fprintf(stderr, "[bad] other thread object\n");
    __sync_fetch_and_sub(&live, 1);
    return 0;
}

int main(int ac, char **av) {
    pthread_t t;
    long i, j;
    int nt = getenv("NT") ? atoi(getenv("NT")) : 16, bad = 0;
    [NSThread currentThread];
    if (!getenv("NOCT")) objc_startCollectorThread();
    live = nt;
    int n = getenv("GCN") ? atoi(getenv("GCN")) : 20;
    for (i = 0; i < nt; i++) pthread_create(&t, 0, raw, (void *)i);
    usleep(20000);
    go = 1;
    while (ready < nt) usleep(100);
    fprintf(stderr, "all ready\n");
    for (i = 0; i < nt; i++)
        for (j = 0; j < i; j++)
            if (seen[i] == seen[j]) {
                bad++;
                fprintf(stderr, "[bad] same object %p\n", seen[i]);
            }
    for (i = 0; i < n; i++) {
        objc_collect(OBJC_FULL_COLLECTION | OBJC_WAIT_UNTIL_DONE);
        usleep(2000);
    }
    fprintf(stderr, "collected\n");
    stop = 1;
    while (live) usleep(10000);
    printf("%s\n", bad ? "WRONG" : "all ok");
    return bad != 0;
}
