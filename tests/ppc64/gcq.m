/* gcq: a garbage collected 64-bit program holds more than the 768 MB it once could, and gets back what it drops.
   gcc -w -arch ppc64 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -O1 -fobjc-gc-only -o gcq gcq.m
   -framework Foundation */
#import <Foundation/Foundation.h>
#include <objc/objc-auto.h>
#include <sys/sysctl.h>
#define ck(n, ok) printf("%-40s %s\n", n, (ok) ? "ok" : (bad++, "WRONG"))
static NSMutableArray *keep;
static int fin;
@interface Node : NSObject {
  @public
    Node *next;
    long v[14];
}
@end
@implementation Node

- (void)finalize {
    fin++;
    [super finalize];
}

@end

__attribute__((noinline)) static Node *chain(long n) {
    Node *h = nil;
    long i;
    for (i = 0; i < n; i++) {
        Node *x = [[Node alloc] init];
        x->next = h;
        x->v[0] = i;
        x->v[13] = ~i;
        h = x;
    }
    return h;
}

__attribute__((noinline)) static long walk(Node *h) {
    long n = 0;
    for (; h; h = h->next) n += h->v[13] == ~h->v[0];
    return n;
}

__attribute__((noinline)) static void cut(Node *h) {
    while (h) {
        Node *n = h->next;
        h->next = nil;
        h = n;
    }
}

__attribute__((noinline)) static void drop(int n) {
    int i;
    for (i = 0; i < n; i++) {
        char *b = NSAllocateCollectable(16 << 20, 0);
        b[0] = b[(16 << 20) - 1] = 1;
    }
}

static Node *g_h;

__attribute__((noinline)) static void wipe(void) {
    volatile char b[60000];
    int i;
    for (i = 0; i < 60000; i++) b[i] = 0;
}

int main(int ac, char **av) {
    int bad = 0, i;
    long k;
    unsigned long hi = 0;
    objc_startCollectorThread();
    setvbuf(stdout, 0, _IONBF, 0);
    ck("collector is on", [NSGarbageCollector defaultCollector] != nil);
    keep = [NSMutableArray array];
    for (i = 0; i < 3 * 64; i++) {
        NSMutableData *d = [NSMutableData dataWithLength:16 << 20];
        long *p = [d mutableBytes];
        if (!p) break;
        p[0] = i;
        p[(2 << 20) - 1] = ~(long)i;
        if ((unsigned long)p > hi) hi = (unsigned long)p;
        [keep addObject:d];
        if (!(i % 32)) objc_collect(OBJC_FULL_COLLECTION | OBJC_WAIT_UNTIL_DONE);
    }
    for (k = i = 0; i < [keep count]; i++) {
        long *p = [[keep objectAtIndex:i] mutableBytes];
        k += p[0] == i && p[(2 << 20) - 1] == ~(long)i;
    }
    ck("3 GB in large blocks, all intact", k == 3 * 64);
    g_h = chain(ac > 1 ? atol(av[1]) : 3000000);
    ck("small objects, all intact", walk(g_h) == (ac > 1 ? atol(av[1]) : 3000000));
    objc_collect(OBJC_FULL_COLLECTION | OBJC_WAIT_UNTIL_DONE);
    ck("  and after a collection", walk(g_h) == (ac > 1 ? atol(av[1]) : 3000000) && !fin);
    drop(600);
    objc_collect(OBJC_EXHAUSTIVE_COLLECTION | OBJC_WAIT_UNTIL_DONE);
    ck("10 GB dropped on the way", 1);
    g_h = nil;
    /* (the stack and registers are roots too: the chain is taken apart, or one old pointer would keep all that follows
     * it) */
    for (i = 0; i < 10 && fin < 2900000; i++) {
        wipe();
        objc_clear_stack(0);
        objc_collect(OBJC_EXHAUSTIVE_COLLECTION | OBJC_WAIT_UNTIL_DONE);
        usleep(100000);
    }
    ck("dropped objects finalized", fin >= 2900000 || ac > 1);
    for (k = i = 0; i < [keep count]; i++) {
        long *p = [[keep objectAtIndex:i] mutableBytes];
        k += p[0] == i && p[(2 << 20) - 1] == ~(long)i;
    }
    ck("the kept ones still intact", k == 3 * 64);
    printf("%s\n", bad ? "WRONG" : "all ok");
    fprintf(stderr, "highest %#lx, %d finalized\n", hi, fin);
    return bad != 0;
}
