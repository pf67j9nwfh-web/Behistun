/* objcq: the Objective-C runtime paths a translator must get right - @try/@catch/@finally across frames and
   rethrow, NSInvocation with struct (stret), float/double (fpret), long long, char and BOOL returns and mixed
   arguments, forwardInvocation: through an NSProxy, objc_msgSend_stret / _fpret directly, KVC of struct
   properties, @synchronized, blocks capturing doubles and structs, performSelector:afterDelay: on the run loop.
   gcc -arch ppc -O1 -o objcq objcq.m -framework Foundation */
#import <Foundation/Foundation.h>
#import <objc/message.h>
#include <stdio.h>

typedef struct {
    double a, b, c;
} Trip;

@interface T : NSObject {
    NSRect frame;
    double scale;
}
- (int)addInt:(int)a to:(int)b;
- (double)mix:(double)a f:(float)b i:(int)c d:(double)d;
- (float)half:(float)x;
- (long long)big:(long long)x;
- (char)letter:(int)i;
- (BOOL)isOdd:(int)i;
- (NSRect)rectAt:(NSPoint)p size:(NSSize)s;
- (NSPoint)pointX:(float)x y:(double)y;
- (Trip)trip:(Trip)t times:(double)k;
- (double)many:(int)
             a:(double)b
              :(int)c
              :(double)d
              :(int)e
              :(double)f
              :(int)g
              :(double)h
              :(int)i
              :(double)j
              :(int)k
              :(double)l
              :(int)m
              :(double)n
              :(float)o;
- (void)setFrame:(NSRect)r;
- (NSRect)frame;
- (void)setScale:(double)s;
- (double)scale;
- (void)tick:(id)o;
@end
@implementation T

- (int)addInt:(int)a to:(int)b {
    return a + b;
}

- (double)mix:(double)a f:(float)b i:(int)c d:(double)d {
    return a * b + c - d;
}

- (float)half:(float)x {
    return x / 2;
}

- (long long)big:(long long)x {
    return x * 3 + 0x100000001LL;
}

- (char)letter:(int)i {
    return (char)('a' + i);
}

- (BOOL)isOdd:(int)i {
    return (i & 1) != 0;
}

- (NSRect)rectAt:(NSPoint)p size:(NSSize)s {
    return NSMakeRect(p.x, p.y, s.width, s.height);
}

- (NSPoint)pointX:(float)x y:(double)y {
    return NSMakePoint(x * 2, y / 2);
}

- (Trip)trip:(Trip)t times:(double)k {
    Trip r = {t.a * k, t.b * k, t.c * k};
    return r;
}

- (double)many:(int)
             a:(double)b
              :(int)c
              :(double)d
              :(int)e
              :(double)f
              :(int)g
              :(double)h
              :(int)i
              :(double)j
              :(int)k
              :(double)l
              :(int)m
              :(double)n
              :(float)o {
    return a + b + c + d + e + f + g + h + i + j + k + l + m + n + o;
}

- (void)setFrame:(NSRect)r {
    frame = r;
}

- (NSRect)frame {
    return frame;
}

- (void)setScale:(double)s {
    scale = s;
}

- (double)scale {
    return scale;
}

- (void)tick:(id)o {
    printf("afterDelay fired with %s\n", [[o description] UTF8String]);
    CFRunLoopStop(CFRunLoopGetCurrent());
}

- (void)thrower:(int)depth {
    if (depth == 0) [NSException raise:@"Deep" format:@"depth %d", 7];
    [self thrower:depth - 1];
}

@end

@interface P : NSProxy {
    id target;
    int forwarded;
}
- (id)initWith:(id)t;
- (int)forwarded;
@end
@implementation P

- (id)initWith:(id)t {
    target = [t retain];
    return self;
}

- (int)forwarded {
    return forwarded;
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)s {
    return [target methodSignatureForSelector:s];
}

- (void)forwardInvocation:(NSInvocation *)inv {
    forwarded++;
    [inv invokeWithTarget:target];
}

@end

static void inv_report(T *t) {
    NSInvocation *inv;
    double d;
    float f;
    long long ll;
    char ch;
    BOOL b;
    NSRect r;
    NSPoint pt;
    Trip tr;
    int i;
    SEL s;
#define MK(sel)                                                                                               \
    (s = @selector(sel), inv = [NSInvocation invocationWithMethodSignature:[t methodSignatureForSelector:s]], \
        [inv setTarget:t], [inv setSelector:s])
    MK(addInt:to:);
    {
        int a = 40, c = 2;
        [inv setArgument:&a atIndex:2];
        [inv setArgument:&c atIndex:3];
    }
    [inv invoke];
    [inv getReturnValue:&i];
    printf("inv int %d\n", i);
    MK(mix:f:i:d:);
    {
        double a = 1.5, dd = 0.25;
        float bf = 4.0f;
        int c = 3;
        [inv setArgument:&a atIndex:2];
        [inv setArgument:&bf atIndex:3];
        [inv setArgument:&c atIndex:4];
        [inv setArgument:&dd atIndex:5];
    }
    [inv invoke];
    [inv getReturnValue:&d];
    printf("inv double %.4f\n", d);
    MK(half:);
    {
        float x = 7.0f;
        [inv setArgument:&x atIndex:2];
    }
    [inv invoke];
    [inv getReturnValue:&f];
    printf("inv float %.2f\n", f);
    MK(big:);
    {
        long long x = 0x200000000LL;
        [inv setArgument:&x atIndex:2];
    }
    [inv invoke];
    [inv getReturnValue:&ll];
    printf("inv long long %llx\n", ll);
    MK(letter:);
    {
        int x = 5;
        [inv setArgument:&x atIndex:2];
    }
    [inv invoke];
    [inv getReturnValue:&ch];
    printf("inv char %c\n", ch);
    MK(isOdd:);
    {
        int x = 9;
        [inv setArgument:&x atIndex:2];
    }
    [inv invoke];
    [inv getReturnValue:&b];
    printf("inv BOOL %d\n", (int)b);
    MK(rectAt:size:);
    {
        NSPoint p = {1.5, 2.5};
        NSSize z = {30, 40};
        [inv setArgument:&p atIndex:2];
        [inv setArgument:&z atIndex:3];
    }
    [inv invoke];
    [inv getReturnValue:&r];
    printf("inv NSRect %s\n", [NSStringFromRect(r) UTF8String]);
    MK(pointX:y:);
    {
        float x = 1.25f;
        double y = 9;
        [inv setArgument:&x atIndex:2];
        [inv setArgument:&y atIndex:3];
    }
    [inv invoke];
    [inv getReturnValue:&pt];
    printf("inv NSPoint %s\n", [NSStringFromPoint(pt) UTF8String]);
    MK(trip:times:);
    {
        Trip a = {1, 2, 3};
        double k = 1.5;
        [inv setArgument:&a atIndex:2];
        [inv setArgument:&k atIndex:3];
    }
    [inv invoke];
    [inv getReturnValue:&tr];
    printf("inv struct of 3 doubles %.2f %.2f %.2f\n", tr.a, tr.b, tr.c);
    MK(many:: :: :: :: :: :: :: :);
    {
        int a = 1;
        double bb = 2;
        float o = 15;
        int k;
        for (k = 0; k < 14; k++) {
            if (k % 2 == 0) {
                a = k + 1;
                [inv setArgument:&a atIndex:2 + k];
            } else {
                bb = k + 1;
                [inv setArgument:&bb atIndex:2 + k];
            }
        }
        [inv setArgument:&o atIndex:16];
    }
    [inv invoke];
    [inv getReturnValue:&d];
    printf("inv 15 mixed arguments %.1f\n", d);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    T *t = [[T alloc] init];
    /* exceptions */
    @try {
        [t thrower:5];
    } @catch (NSException *e) { printf("caught %s: %s\n", [[e name] UTF8String], [[e reason] UTF8String]); } @finally {
        printf("finally 1\n");
    } @
    try {
        @try {
            [t thrower:2];
        } @finally { printf("inner finally\n"); }
    } @catch (NSException *e) { printf("outer caught %s\n", [[e name] UTF8String]); } @
    try {
        @try {
            [NSException raise:@"First" format:@"x"];
        } @catch (NSException *e) {
            printf("rethrowing %s\n", [[e name] UTF8String]);
            @throw;
        }
    } @catch (NSException *e) { printf("rethrown caught %s\n", [[e name] UTF8String]); } @
    try {
        [[NSArray array] objectAtIndex:3];
    } @catch (NSException *e) { printf("range: %s\n", [[e name] UTF8String]); } @
    try {
        @throw @"a string";
    } @catch (NSString *s) { printf("caught a string object: %s\n", [s UTF8String]); }
    /* NSInvocation */
    inv_report(t);
    /* forwarding through a proxy */
    {
        P *p = [[P alloc] initWith:t];
        NSRect r;
        double d;
        Trip tr = {2, 4, 6};
        r = [(id)p rectAt:NSMakePoint(3, 4) size:NSMakeSize(5, 6)];
        d = [(id)p mix:2.0 f:0.5f i:10 d:1.0];
        tr = [(id)p trip:tr times:0.5];
        printf("proxy NSRect %s double %.3f trip %.1f %.1f %.1f, %d forwarded\n", [NSStringFromRect(r) UTF8String], d,
            tr.a, tr.b, tr.c, [p forwarded]);
        [p release];
    }
    /* objc_msgSend_stret / fpret directly */
    {
        NSRect r;
        double d;
        r = ((NSRect (*)(id, SEL, NSPoint, NSSize))objc_msgSend_stret)(
            t, @selector(rectAt:size:), NSMakePoint(7, 8), NSMakeSize(9, 10));
        d = ((double (*)(id, SEL, double, float, int, double))objc_msgSend)(
            t, @selector(mix:f:i:d:), 3.0, 2.0f, 1, 0.5);
        printf("msgSend_stret %s double %.2f\n", [NSStringFromRect(r) UTF8String], d);
    }
    /* KVC of struct and double properties */
    {
        NSValue *v;
        [t setValue:[NSValue valueWithRect:NSMakeRect(1, 2, 3, 4)] forKey:@"frame"];
        [t setValue:[NSNumber numberWithDouble:2.5] forKey:@"scale"];
        v = [t valueForKey:@"frame"];
        printf("KVC frame %s scale %s\n", [NSStringFromRect([v rectValue]) UTF8String],
            [[[t valueForKey:@"scale"] description] UTF8String]);
    }
    /* @synchronized and blocks */
    {
        __block double acc = 0;
        NSPoint base = {0.5, 0.25};
        int i;
        double (^addp)(double) = ^(double x) { return x + base.x + base.y; };
        @synchronized(t) {
            for (i = 0; i < 4; i++) acc = addp(acc);
        }
        {
            double (^cp)(double) = [addp copy];
            acc = cp(acc);
            [cp release];
        }
        printf("blocks %.2f\n", acc);
        {
            NSMutableArray *a = [NSMutableArray array];
            for (i = 5; i > 0; i--) [a addObject:[NSNumber numberWithInt:i * 7 % 11]];
            [a sortUsingComparator:^NSComparisonResult(id x, id y) { return [x compare:y]; }];
            printf("block sort %s\n", [[[a componentsJoinedByString:@","] description] UTF8String]);
            __block int sum = 0;
            [a enumerateObjectsUsingBlock:^(
                id o, NSUInteger idx, BOOL *stop) { sum += [o intValue] * (int)(idx + 1); }];
            printf("block enumerate %d\n", sum);
        }
    }
    /* afterDelay */
    [t performSelector:@selector(tick:) withObject:@"later" afterDelay:0.05];
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.0, false);
    [t release];
    [pool release];
    return 0;
}
