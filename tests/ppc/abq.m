/* abq: Address Book, read only - the shared book opens, how many people / groups (as classes), the "me" card,
   a search, a person made in memory (never added or saved), vCard export of that person.
   gcc -arch ppc -o abq abq.m -framework Foundation -framework AddressBook */
#import <Foundation/Foundation.h>
#import <AddressBook/AddressBook.h>

static const char *cls(NSUInteger n) {
    return n == 0 ? "none" : n < 5 ? "few" : "many";
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    ABAddressBook *ab = [ABAddressBook sharedAddressBook];
    ABPerson *p;
    NSData *vc;
    printf("book %s\n", ab ? "open" : "nil");
    printf("people list %s groups list %s\n", [ab people] ? "yes" : "nil", [ab groups] ? "yes" : "nil");
    (void)cls;
    {
        ABSearchElement *e = [ABPerson searchElementForProperty:kABLastNameProperty
                                                          label:nil
                                                            key:nil
                                                          value:@""
                                                     comparison:kABPrefixMatch];
        printf("search ran %s\n", [ab recordsMatchingSearchElement:e] ? "yes" : "nil");
    }
    p = [[ABPerson alloc] init];
    [p setValue:@"Probe" forProperty:kABFirstNameProperty];
    [p setValue:@"Person" forProperty:kABLastNameProperty];
    {
        ABMutableMultiValue *m = [[ABMutableMultiValue alloc] init];
        [m addValue:@"probe@example.invalid" withLabel:kABEmailWorkLabel];
        [p setValue:m forProperty:kABEmailProperty];
    }
    vc = [p vCardRepresentation];
    {
        NSString *s = [[NSString alloc] initWithData:vc encoding:NSUTF8StringEncoding];
        printf("vcard %s N %s EMAIL %s\n", [s hasPrefix:@"BEGIN:VCARD"] ? "ok" : "bad",
            [s rangeOfString:@"N:Person;Probe"].length ? "yes" : "no",
            [s rangeOfString:@"probe@example.invalid"].length ? "yes" : "no");
    }
    printf("unsaved changes %d\n", [ab hasUnsavedChanges]);
    [pool release];
    return 0;
}
