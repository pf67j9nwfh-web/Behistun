// mbtest4.m: a Carbon-style process (TransformProcessType, its own CGS window) that only borrows AppKit for its
// menu bar: NSApplication + mainMenu + finishLaunching, never -run; the main thread just runs its CFRunLoop.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <objc/message.h>
typedef int CID;
extern CID CGSMainConnectionID(void);
extern int CGSNewRegionWithRect(const CGRect *, void **);
extern int CGSNewWindow(CID, int, float, float, void *, uint32_t *);
extern CGContextRef CGWindowContextCreate(CID, uint32_t, CFDictionaryRef);
extern int SLSOrderWindow(CID, uint32_t, int, uint32_t);

int main(int argc, char **argv) {
    @autoreleasepool {
        ProcessSerialNumber psn = {0, kCurrentProcess};
        printf("transform %d\n", TransformProcessType(&psn, kProcessTransformToForegroundApplication));
        CID c = CGSMainConnectionID();
        CGRect fr = CGRectMake(300, 300, 300, 200);
        void *r0;
        CGSNewRegionWithRect(&fr, &r0);
        uint32_t mw;
        CGSNewWindow(c, 2, 0, 0, r0, &mw);
        CGContextRef m = CGWindowContextCreate(c, mw, 0);
        CGContextSetRGBFillColor(m, 0.9, 0.5, 0.2, 1);
        CGContextFillRect(m, CGRectMake(0, 0, 300, 200));
        CGContextFlush(m);
        SLSOrderWindow(c, mw, 1, 0);
        if (!getenv("DELAYFRONT")) printf("front %d\n", SetFrontProcess(&psn));
        if (getenv("LATEAPP")) {
            if (getenv("POLL"))
                for (int i = 0; i < 75; i++) {
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
                    usleep(40000);
                }
            else
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 3, false);
        }
        NSApplication *app = [NSApplication sharedApplication];
        NSMenu *mm = [NSMenu new];
        for (NSString *t in @[ @"Guest", @"File", @"Edit", @"Search", @"Window" ]) {
            NSMenuItem *it = [mm addItemWithTitle:t action:0 keyEquivalent:@""];
            NSMenu *sub = [[NSMenu alloc] initWithTitle:t];
            [sub addItemWithTitle:@"Item" action:0 keyEquivalent:@""];
            [it setSubmenu:sub];
        }
        [app setMainMenu:mm];
        if (!getenv("NOFINISH")) [app finishLaunching];
        printf("appkit menu set\n");
        fflush(stdout);
        if (getenv("POLL")) {
            for (int i = 0; i < 250; i++) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
                usleep(40000);
            }
            printf("polled\n");
            fflush(stdout);
        }
        if (getenv("LATEAPP")) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, false);
            printf("front again %d\n", SetFrontProcess(&psn));
            fflush(stdout);
        }
        if (getenv("DELAYFRONT")) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 3, false);
            printf("front now %d\n", SetFrontProcess(&psn));
            fflush(stdout);
        }
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 12, false);
        return 0;
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.5, false);
        id impl = [mm performSelector:@selector(_menuBarImpl)];
        printf("impl %s\n", [[impl description] UTF8String]);
        id rep = nil;
        ((void (*)(id, SEL, unsigned int))objc_msgSend)(
            impl, @selector(ensureRepresentationViewForDisplayID:), CGMainDisplayID());
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
        id bv = ((id (*)(id, SEL, unsigned int))objc_msgSend)(
            impl, @selector(backingViewForDisplayIDIfExists:), CGMainDisplayID());
        printf("backing view %s\n", bv ? [[bv description] UTF8String] : "-");
        if ([impl respondsToSelector:@selector(activeRepresentationView)])
            rep = [impl performSelector:@selector(activeRepresentationView)];
        if (!rep && [impl respondsToSelector:@selector(_viewRepresentationForDisplayID:)])
            rep = ((id (*)(id, SEL, unsigned int))objc_msgSend)(
                impl, @selector(_viewRepresentationForDisplayID:), CGMainDisplayID());
        printf("rep class %s responds %d\n", rep ? object_getClassName(rep) : "-",
            [rep respondsToSelector:@selector(frameForViewAtMenuIndex:)]);
        if (![rep respondsToSelector:@selector(frameForViewAtMenuIndex:)]) rep = nil;
        printf("rep %s\n", [[rep description] UTF8String]);
        for (long i = 0; i < 6 && rep; i++) {
            NSRect r = ((NSRect (*)(id, SEL, long))objc_msgSend)(rep, @selector(frameForViewAtMenuIndex:), i);
            printf("menu %ld: %.1f %.1f %.1f %.1f\n", i, r.origin.x, r.origin.y, r.size.width, r.size.height);
        }
        fflush(stdout);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 10, false);
    }
    return 0;
}
