/* Spell checking through the subsystem's own server (same.sh); 10.5 has no checker without an NSApplication */
#import <Cocoa/Cocoa.h>

int main(void) {
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSSpellChecker *k = [NSSpellChecker sharedSpellChecker];
    NSRange r;
    int i;
    for (i = 0; i < 20; i++) {
        r = [k checkSpellingOfString:@"hello wrold"
                          startingAt:0
                            language:@"en"
                                wrap:NO
              inSpellDocumentWithTag:0
                           wordCount:NULL];
        if (r.length == 5) break;
        sleep(1);
    }
    printf("misspelled at %d, %d long, guess %d\n", (int)r.location, (int)r.length,
        [[k guessesForWord:@"wrold"] containsObject:@"world"]);
    return 0;
}
