/* svcperform.m: the Services menu's entries are this Mac's, one of them performed (simplified Chinese text to
   traditional; it needs no window), and the spelling server, which Leopard's AppKit finds in the same list.
   gcc-4.2 -arch ppc -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -o svcperform svcperform.m
   -framework Cocoa */
#include <Cocoa/Cocoa.h>
extern CFArrayRef CFServiceControllerCopyServicesEntries(void);

int main(void) {
    NSAutoreleasePool *p = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSEnumerator *e = [(NSArray *)CFServiceControllerCopyServicesEntries() objectEnumerator];
    NSDictionary *d;
    NSString *t = nil;
    while ((d = [e nextObject])) {
        NSString *x = [[d objectForKey:@"NSMenuItem"] objectForKey:@"default"];
        if ([[d objectForKey:@"NSPortName"] isEqual:@"ChineseTextConverterService"] &&
            [d objectForKey:@"NSReturnTypes"] && [x rangeOfString:@"Simplified"].length) {
            t = x;
            if (![x hasSuffix:@"File"]) break;
        }
    }
    printf("title %s\n", [t UTF8String]);
    /* simplified */
    unichar s[2] = {0x6c49, 0x8bed};
    NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
    [pb declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [pb setString:[NSString stringWithCharacters:s length:2] forType:NSStringPboardType];
    printf("performed %d\n", t ? NSPerformService(t, pb) : -1);
    NSString *r = [pb stringForType:NSStringPboardType];
    unsigned i;
    for (i = 0; i < [r length]; i++) printf("%04x ", [r characterAtIndex:i]);
    printf("\n");
    [pb releaseGlobally];
    NSRange sp = [[NSSpellChecker sharedSpellChecker] checkSpellingOfString:@"This sentense is wrong" startingAt:0];
    printf("misspelled %d %d\n", (int)sp.location, (int)sp.length);
    [p release];
    return 0;
}
