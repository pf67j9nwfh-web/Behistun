/* svcq: a system service called from a program (NSPerformService) on a pasteboard of its own - Convert Text
   to Full Width and back to Half Width, the result read from the pasteboard; a service that does not exist.
   gcc -arch ppc -O1 -o svcq svcq.m -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void run(NSString *svc, NSString *text) {
    NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
    [pb declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [pb setString:text forType:NSStringPboardType];
    BOOL ok = NSPerformService(svc, pb);
    NSString *r = [pb stringForType:NSStringPboardType];
    printf("%-28s ok %d -> '%s'\n", [svc UTF8String], ok, r ? [r UTF8String] : "(none)");
    [pb releaseGlobally];
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    run(@"Convert Text to Full Width", @"abc 123");
    run(@"Convert Text to Half Width", @"ａｂｃ　１２３");
    run(@"No Such Service Here", @"x");
    printf("done\n");
    [pool release];
    return 0;
}
