/* pbnest: a lazy NSPasteboard owner whose answer for one type reads another type it also promised.
   The native type is 20,000 bytes: 10.6 CoreFoundation puts a flavor of 8 KB or more into pboard's
   memory with mach_vm_allocate / mach_vm_write on pboard's task (Keynote's copies).
   Built on Snow Leopard: gcc -arch ppc -o pbnest pbnest.m -framework Cocoa -framework ApplicationServices */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
@interface Owner : NSObject
@end
@implementation Owner

- (void)pasteboard:(NSPasteboard *)pb provideDataForType:(NSString *)type {
    printf("provide %s\n", [type UTF8String]);
    if ([type isEqual:@"com.test.native"]) {
        [pb setData:[NSMutableData dataWithLength:20000] forType:type];
        return;
    }
    NSData *n = [pb dataForType:@"com.test.native"];
    printf("  native read back: %lu bytes\n", (unsigned long)[n length]);
    [pb setString:[NSString stringWithFormat:@"text from %lu", (unsigned long)[n length]] forType:type];
}

@end

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    setvbuf(stdout, 0, _IONBF, 0);
    [NSApplication sharedApplication];
    Owner *o = [Owner new];
    NSPasteboard *pb = [NSPasteboard pasteboardWithName:@"com.behistun.nesttest"];
    [pb declareTypes:[NSArray arrayWithObjects:@"com.test.native", NSStringPboardType, nil] owner:o];
    NSPasteboard *pb2 = [NSPasteboard pasteboardWithName:@"com.behistun.nesttest"];
    printf("same object %d\n", pb == pb2);
    NSString *s = [pb stringForType:NSStringPboardType];
    printf("string: %s\n", s ? [s UTF8String] : "(nil)");
    { /* the same through the Pasteboard Manager (a second CF instance) */
        PasteboardRef r;
        CFDataRef d = 0;
        OSStatus e;
        ItemCount n;
        PasteboardItemID id;
        [pb declareTypes:[NSArray arrayWithObjects:@"com.test.native", NSStringPboardType, nil] owner:o];
        PasteboardCreate(CFSTR("com.behistun.nesttest"), &r);
        PasteboardSynchronize(r);
        PasteboardGetItemCount(r, &n);
        PasteboardGetItemIdentifier(r, 1, &id);
        e = PasteboardCopyItemFlavorData(r, id, CFSTR("public.utf8-plain-text"), &d);
        printf("PM read -> %d len %ld: %.*s\n", (int)e, d ? (long)CFDataGetLength(d) : -1L,
            d ? (int)CFDataGetLength(d) : 0, d ? (const char *)CFDataGetBytePtr(d) : "");
    }
    [p release];
    return 0;
}
