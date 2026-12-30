/* abimport FILE.vcf [--dry-run]: adds the vCards in FILE to the address book of the PowerPC side (run it
   under Behistun: ppcx keeps that book in ~/Library/Application Support/Behistun/AddressBook). A card whose
   person is already there (same first and last name, or same organization for a company card, and an e-mail
   address in common when both have one) is skipped. Prints counts only. */
#import <Foundation/Foundation.h>
#import <AddressBook/AddressBook.h>
#include <stdio.h>

static NSString *personString(ABRecord *r, NSString *p) {
    id v = [r valueForProperty:p];
    return [v isKindOfClass:[NSString class]] ? v : @"";
}

static NSSet *emails(ABRecord *r) {
    ABMultiValue *m = [r valueForProperty:kABEmailProperty];
    NSMutableSet *s = [NSMutableSet set];
    unsigned i;
    for (i = 0; m && i < [m count]; i++) {
        id v = [m valueAtIndex:i];
        if ([v isKindOfClass:[NSString class]]) [s addObject:[v lowercaseString]];
    }
    return s;
}

static NSString *personKey(ABRecord *r) {
    NSString *f = personString(r, kABFirstNameProperty), *l = personString(r, kABLastNameProperty);
    if (![f length] && ![l length])
        return [@"org:" stringByAppendingString:[personString(r, kABOrganizationProperty) lowercaseString]];
    return [[NSString stringWithFormat:@"%@|%@", f, l] lowercaseString];
}

// Adds the people of a vCard file to Mac OS X's address book, except those already there (same name and an address
// in common).
int main(int argc, char **argv) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    ABAddressBook *ab;
    NSData *all;
    NSString *text;
    NSArray *parts;
    NSMutableDictionary *have = [NSMutableDictionary dictionary];
    int added = 0, skipped = 0, bad = 0, dry = argc > 2 && !strcmp(argv[2], "--dry-run");
    NSUInteger i;
    if (argc < 2) {
        fprintf(stderr, "usage: abimport FILE.vcf [--dry-run]\n");
        return 1;
    }
    if (!(all = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:argv[1]]])) {
        fprintf(stderr, "abimport: cannot read the file\n");
        return 2;
    }
    text = [[[NSString alloc] initWithData:all encoding:NSUTF8StringEncoding] autorelease];
    if (!text) {
        fprintf(stderr, "abimport: not UTF-8\n");
        return 3;
    }
    ab = [ABAddressBook sharedAddressBook];
    if (!ab) {
        fprintf(stderr, "abimport: no address book\n");
        return 4;
    }
    for (ABPerson *p in [ab people]) {
        NSString *k = personKey(p);
        NSMutableArray *a = [have objectForKey:k];
        if (!a) [have setObject:(a = [NSMutableArray array]) forKey:k];
        [a addObject:emails(p)];
    }
    printf("address book before: %lu people\n", (unsigned long)[[ab people] count]);
    parts = [text componentsSeparatedByString:@"END:VCARD"];
    for (i = 0; i < [parts count]; i++) {
        NSString *one = [parts objectAtIndex:i];
        NSRange b = [one rangeOfString:@"BEGIN:VCARD"];
        ABPerson *p;
        NSString *k;
        NSSet *em;
        BOOL dup = NO, inbook;
        if (b.location == NSNotFound) continue;
        one = [[one substringFromIndex:b.location] stringByAppendingString:@"END:VCARD\r\n"];
        p = [[[ABPerson alloc] initWithVCardRepresentation:[one dataUsingEncoding:NSUTF8StringEncoding]] autorelease];
        if (!p) {
            bad++;
            continue;
        }
        /* (10.6's initWithVCardRepresentation: puts the person in the shared book already) */
        inbook = [ab recordForUniqueId:[p uniqueId]] != nil;
        k = personKey(p);
        em = emails(p);
        for (NSSet *e in [have objectForKey:k])
            if (![em count] || ![e count] || [em intersectsSet:e]) {
                dup = YES;
                break;
            }
        if (dup || dry) {
            if (inbook) [ab removeRecord:p];
            if (dup) {
                skipped++;
                continue;
            }
        } else if (!inbook && ![ab addRecord:p]) {
            bad++;
            continue;
        }
        {
            NSMutableArray *a = [have objectForKey:k];
            if (!a) [have setObject:(a = [NSMutableArray array]) forKey:k];
            [a addObject:em];
        }
        added++;
    }
    if (!dry && added && ![ab save]) {
        fprintf(stderr, "abimport: the address book was not saved\n");
        return 5;
    }
    printf("%s %d, already there %d, unreadable %d; address book now: %lu people\n", dry ? "would add" : "added", added,
        skipped, bad, (unsigned long)[[ab people] count]);
    [pool release];
    return 0;
}
