/* gcthr: threads of a garbage collected 64-bit program make, keep and drop objects while the collector runs; none in
   use may go. gcc -w -arch ppc64 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -O1 -fobjc-gc-only
   -o gcthr gcthr.m -framework Foundation */
#import <Foundation/Foundation.h>
#include <objc/objc-auto.h>
#include <pthread.h>
static volatile int live, stop, bad, rounds;
static int fin;
static NSMutableDictionary *shared;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
@interface Node : NSObject {
  @public
    Node *next;
    long v, w;
}
@end
@implementation Node

- (void)finalize {
    v = 0;
    w = 0;
    __sync_fetch_and_add(&fin, 1);
    [super finalize];
}

@end

__attribute__((noinline)) static int one(long s) {
    int i, wrong = 0;
    Node *h = nil;
    NSMutableArray *a = [NSMutableArray array];
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    for (i = 0; i < 300; i++) {
        Node *x = [[Node alloc] init];
        x->v = s + i;
        x->w = ~x->v;
        x->next = h;
        h = x;
        [a addObject:[NSString stringWithFormat:@"%ld", s + i]];
        [d setObject:[a lastObject] forKey:[NSNumber numberWithLong:i]];
    }
    for (i = 299; h; h = h->next, i--) wrong += h->v != s + i || h->w != ~h->v;
    for (i = 0; i < 300; i++) {
        wrong += [[a objectAtIndex:i] intValue] != s + i;
        wrong += [d objectForKey:[NSNumber numberWithLong:i]] != [a objectAtIndex:i];
    }
    {
        CFURLRef u = CFURLCreateWithFileSystemPath(0, (CFStringRef)[NSString stringWithFormat:@"/tmp/x%ld", s], 0, 0);
        NSData *p = [NSPropertyListSerialization dataFromPropertyList:a
                                                               format:NSPropertyListBinaryFormat_v1_0
                                                     errorDescription:0];
        NSArray *b = [NSPropertyListSerialization propertyListFromData:p
                                                      mutabilityOption:0
                                                                format:0
                                                      errorDescription:0];
        wrong += ![a isEqual:b];
        wrong += ![[(NSURL *)u path] isEqual:[NSString stringWithFormat:@"/tmp/x%ld", s]];
        CFMakeCollectable(u);
    }
    pthread_mutex_lock(&mu);
    [shared setObject:a forKey:[NSNumber numberWithLong:s % 50]];
    a = [shared objectForKey:[NSNumber numberWithLong:(s / 7) % 50]];
    pthread_mutex_unlock(&mu);
    if (a) wrong += [[a objectAtIndex:299] intValue] != [[a objectAtIndex:0] intValue] + 299;
    return wrong;
}

static void *thr(void *q) {
    long n = (long)q * 1000000;
    while (!stop) {
        NSAutoreleasePool *p = [NSAutoreleasePool new];
        int w = one(n += 301);
        if (w) { __sync_fetch_and_add(&bad, w); }
        __sync_fetch_and_add(&rounds, 1);
        [p drain];
    }
    return 0;
}

/* a thread the collector does not know (CarbonCore's own): it holds CF objects by their count alone */
static void *raw(void *q) {
    if (getenv("REG")) [NSThread currentThread];
    long n = (long)q * 1000000;
    while (!stop) {
        int i, w = 0;
        CFMutableArrayRef a = CFArrayCreateMutable(0, 0, &kCFTypeArrayCallBacks);
        CFMutableDictionaryRef d =
            CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        n += 301;
        for (i = 0; i < 100; i++) {
            long v = n + i;
            CFNumberRef k = CFNumberCreate(0, kCFNumberLongType, &v);
            CFStringRef s = CFStringCreateWithFormat(0, 0, CFSTR("%ld"), v);
            CFArrayAppendValue(a, s);
            CFDictionarySetValue(d, k, s);
            CFRelease(s);
            CFRelease(k);
        }
        {
            CFURLRef u = CFURLCreateWithFileSystemPath(0, CFArrayGetValueAtIndex(a, 0), 0, 0),
                     v = CFURLCopyAbsoluteURL(u);
            CFStringRef x = CFURLCopyFileSystemPath(v, 0);
            w += !CFStringHasSuffix(x, CFArrayGetValueAtIndex(a, 0));
            CFRelease(x);
            CFRelease(v);
            CFRelease(u);
        }
        for (i = 0; i < 100; i++) {
            long v = n + i;
            CFNumberRef k = CFNumberCreate(0, kCFNumberLongType, &v);
            CFStringRef s = CFArrayGetValueAtIndex(a, i);
            w += CFDictionaryGetValue(d, k) != s;
            w += CFStringGetIntValue(s) != v;
            CFRelease(k);
        }
        CFRelease(d);
        CFRelease(a);
        if (w) __sync_fetch_and_add(&bad, w);
        __sync_fetch_and_add(&rounds, 1);
    }
    __sync_fetch_and_sub(&live, 1);
    return 0;
}

@interface Go : NSObject
@end
@implementation Go

+ (void)go:(id)n {
    thr((void *)[n longValue]);
    __sync_fetch_and_sub(&live, 1);
}

@end

int main(int ac, char **av) {
    pthread_t t[8];
    long i, secs = ac > 1 ? atol(av[1]) : 10, nc = 0;
    double e;
    objc_startCollectorThread();
    shared = [NSMutableDictionary dictionary];
    setvbuf(stdout, 0, _IONBF, 0);
    live = getenv("NT") ? atoi(getenv("NT")) : 6;
    if (ac > 2)
        for (i = 0; i < live; i++) pthread_create(&t[i], 0, raw, (void *)(i + 1));
    else
        for (i = 0; i < live; i++)
            [NSThread detachNewThreadSelector:@selector(go:)
                                     toTarget:[Go class]
                                   withObject:[NSNumber numberWithLong:i + 1]];
    e = CFAbsoluteTimeGetCurrent() + secs;
    while (CFAbsoluteTimeGetCurrent() < e) {
        objc_collect((getenv("FULL")     ? OBJC_FULL_COLLECTION
                         : getenv("GEN") ? OBJC_GENERATIONAL_COLLECTION
                         : nc % 3        ? OBJC_GENERATIONAL_COLLECTION
                                         : OBJC_FULL_COLLECTION) |
                     OBJC_WAIT_UNTIL_DONE);
        nc++;
        usleep(1000);
    }
    stop = 1;
    while (live) usleep(10000);
    printf("%s\n", bad ? "WRONG" : "all ok");
    fprintf(stderr, "%d rounds, %ld collections, %d finalized, %d wrong\n", rounds, nc, fin, bad);
    return bad != 0;
}
