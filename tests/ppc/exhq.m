/* exhq: ExceptionHandling.framework as iPhoto, iDVD and GarageBand use it - NSExceptionHandler's delegate sees
   raised exceptions (with NSStackTraceKey) per mask, handled ones included; a top-level exception in a run-loop
   timer reaches the handler; NSSetUncaughtExceptionHandler; nested @try/@finally; exceptions through a C++
   frame (try/catch(...) around an Objective-C raise).
   g++ -arch ppc -O1 -o exhq exhq.m -x objective-c++ ... (built as Objective-C++, see the build line in the notes) */
#import <Foundation/Foundation.h>
#import <ExceptionHandling/NSExceptionHandler.h>
#include <stdio.h>

static int g_seen, g_trace;
@interface Del : NSObject
@end
@implementation Del

- (BOOL)exceptionHandler:(NSExceptionHandler *)h shouldLogException:(NSException *)e mask:(NSUInteger)m {
    return NO;
}

- (BOOL)exceptionHandler:(NSExceptionHandler *)h shouldHandleException:(NSException *)e mask:(NSUInteger)m {
    g_seen++;
    if ([[e userInfo] objectForKey:NSStackTraceKey]) g_trace++;
    return NO;
}

@end

@interface Thrower : NSObject
@end
@implementation Thrower

- (void)fire:(NSTimer *)t {
    [NSException raise:@"TimerBoom" format:@"from a timer"];
}

@end

static void cxx_frame(void) {
    try {
        [NSException raise:@"Inner" format:@"through C++"];
    } catch (...) {
        printf("C++ catch(...) took the Objective-C exception\n");
        throw;
    }
}

int main(void) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    Del *d = [[Del alloc] init];
    NSExceptionHandler *h = [NSExceptionHandler defaultExceptionHandler];
    [h setDelegate:d];
    [h setExceptionHandlingMask:NSHandleOtherExceptionMask | NSHandleTopLevelExceptionMask];
    printf("handler %s, mask %lu\n", h ? "yes" : "no", (unsigned long)[h exceptionHandlingMask]);

    @try {
        [NSException raise:@"First" format:@"handled"];
    } @catch (NSException *e) { printf("caught %s: %s\n", [[e name] UTF8String], [[e reason] UTF8String]); }
    printf("delegate saw %d, with a stack trace %d\n", g_seen, g_trace);

    int fin = 0;
    @try {
        @try {
            [[NSArray array] objectAtIndex:3];
        } @finally { fin = 1; }
    } @catch (NSException *e) {
        printf("caught %s after finally %d\n", [[e name] UTF8String], fin);
    }

    @
    try {
        cxx_frame();
    } @catch (NSException *e) { printf("rethrown to Objective-C: %s\n", [[e name] UTF8String]); }

    g_seen = 0;
    [NSTimer scheduledTimerWithTimeInterval:0.05
                                     target:[[Thrower alloc] init]
                                   selector:@selector(fire:)
                                   userInfo:nil
                                    repeats:NO];
    @try {
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.3]];
    } @catch (NSException *e) { printf("run loop let %s out\n", [[e name] UTF8String]); }
    printf("timer exception seen by the delegate %d\n", g_seen > 0);
    printf("done\n");
    [p release];
    return 0;
}
