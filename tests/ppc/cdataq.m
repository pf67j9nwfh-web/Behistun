// cdataq: Core Data - a model built in code; in-memory, SQLite, XML and binary stores; fetches with
// predicates and sorting; to-many relationships; undo; migration-free reopen of the SQLite store.
#import <Foundation/Foundation.h>
#import <CoreData/CoreData.h>
#include <unistd.h>

static NSManagedObjectModel *model(void) {
    NSManagedObjectModel *m = [[[NSManagedObjectModel alloc] init] autorelease];
    NSEntityDescription *person = [[[NSEntityDescription alloc] init] autorelease];
    NSEntityDescription *book = [[[NSEntityDescription alloc] init] autorelease];
    [person setName:@"Person"];
    [person setManagedObjectClassName:@"NSManagedObject"];
    [book setName:@"Book"];
    [book setManagedObjectClassName:@"NSManagedObject"];
    NSAttributeDescription *pname = [[[NSAttributeDescription alloc] init] autorelease];
    [pname setName:@"name"];
    [pname setAttributeType:NSStringAttributeType];
    [pname setOptional:NO];
    NSAttributeDescription *age = [[[NSAttributeDescription alloc] init] autorelease];
    [age setName:@"age"];
    [age setAttributeType:NSInteger32AttributeType];
    [age setDefaultValue:[NSNumber numberWithInt:0]];
    NSAttributeDescription *born = [[[NSAttributeDescription alloc] init] autorelease];
    [born setName:@"born"];
    [born setAttributeType:NSDateAttributeType];
    [born setOptional:YES];
    NSAttributeDescription *score = [[[NSAttributeDescription alloc] init] autorelease];
    [score setName:@"score"];
    [score setAttributeType:NSDoubleAttributeType];
    [score setDefaultValue:[NSNumber numberWithDouble:0]];
    NSAttributeDescription *title = [[[NSAttributeDescription alloc] init] autorelease];
    [title setName:@"title"];
    [title setAttributeType:NSStringAttributeType];
    [title setOptional:NO];
    NSAttributeDescription *blob = [[[NSAttributeDescription alloc] init] autorelease];
    [blob setName:@"blob"];
    [blob setAttributeType:NSBinaryDataAttributeType];
    [blob setOptional:YES];
    NSRelationshipDescription *books = [[[NSRelationshipDescription alloc] init] autorelease];
    NSRelationshipDescription *owner = [[[NSRelationshipDescription alloc] init] autorelease];
    [books setName:@"books"];
    [books setDestinationEntity:book];
    [books setMinCount:0];
    [books setMaxCount:0];
    [books setDeleteRule:NSCascadeDeleteRule];
    [books setInverseRelationship:owner];
    [books setOptional:YES];
    [owner setName:@"owner"];
    [owner setDestinationEntity:person];
    [owner setMinCount:0];
    [owner setMaxCount:1];
    [owner setDeleteRule:NSNullifyDeleteRule];
    [owner setInverseRelationship:books];
    [owner setOptional:YES];
    [person setProperties:[NSArray arrayWithObjects:pname, age, born, score, books, nil]];
    [book setProperties:[NSArray arrayWithObjects:title, blob, owner, nil]];
    [m setEntities:[NSArray arrayWithObjects:person, book, nil]];
    return m;
}

static NSManagedObjectContext *ctx(NSManagedObjectModel *m, NSString *type, NSURL *url, NSError **err) {
    NSPersistentStoreCoordinator *psc =
        [[[NSPersistentStoreCoordinator alloc] initWithManagedObjectModel:m] autorelease];
    if (![psc addPersistentStoreWithType:type configuration:nil URL:url options:nil error:err]) return nil;
    NSManagedObjectContext *c = [[[NSManagedObjectContext alloc] init] autorelease];
    [c setPersistentStoreCoordinator:psc];
    return c;
}

static void fill(NSManagedObjectContext *c) {
    NSString *names[] = {@"Zoë", @"adam", @"Bea", @"Émile", @"carl"};
    int ages[] = {31, 45, 27, 60, 19};
    int i, k;
    for (i = 0; i < 5; i++) {
        NSManagedObject *p = [NSEntityDescription insertNewObjectForEntityForName:@"Person" inManagedObjectContext:c];
        [p setValue:names[i] forKey:@"name"];
        [p setValue:[NSNumber numberWithInt:ages[i]] forKey:@"age"];
        [p setValue:[NSNumber numberWithDouble:ages[i] / 7.0] forKey:@"score"];
        [p setValue:[NSDate dateWithTimeIntervalSinceReferenceDate:86400.0 * 365 * i] forKey:@"born"];
        for (k = 0; k < i; k++) {
            NSManagedObject *b = [NSEntityDescription insertNewObjectForEntityForName:@"Book" inManagedObjectContext:c];
            [b setValue:[NSString stringWithFormat:@"%@ book %d", names[i], k] forKey:@"title"];
            unsigned char bytes[8] = {(unsigned char)i, (unsigned char)k, 0xff, 0, 1, 2, 3, 4};
            [b setValue:[NSData dataWithBytes:bytes length:8] forKey:@"blob"];
            [b setValue:p forKey:@"owner"];
        }
    }
}

static NSArray *fetch(NSManagedObjectContext *c, NSString *ent, NSString *pred, NSString *sortKey, BOOL asc, SEL cmp) {
    NSFetchRequest *r = [[[NSFetchRequest alloc] init] autorelease];
    [r setEntity:[NSEntityDescription entityForName:ent inManagedObjectContext:c]];
    if (pred) [r setPredicate:[NSPredicate predicateWithFormat:pred]];
    if (sortKey)
        [r setSortDescriptors:[NSArray arrayWithObject:[[[NSSortDescriptor alloc] initWithKey:sortKey
                                                                                    ascending:asc
                                                                                     selector:cmp] autorelease]]];
    NSError *e = nil;
    NSArray *a = [c executeFetchRequest:r error:&e];
    if (!a) printf("  fetch error %ld\n", (long)[e code]);
    return a;
}

static void names(const char *label, NSArray *a) {
    NSMutableArray *n = [NSMutableArray array];
    for (NSManagedObject *o in a)
        [n addObject:[o valueForKey:[[o entity] name] == nil
                                        ? @"name"
                                        : ([[[o entity] name] isEqual:@"Book"] ? @"title" : @"name")]];
    printf("  %s: %s\n", label, [[n componentsJoinedByString:@", "] UTF8String]);
}

static void queries(NSManagedObjectContext *c) {
    names("by name (localized)", fetch(c, @"Person", nil, @"name", YES, @selector(localizedCaseInsensitiveCompare:)));
    names("age > 30, by age desc", fetch(c, @"Person", @"age > 30", @"age", NO, @selector(compare:)));
    names("name BEGINSWITH[cd] 'e'", fetch(c, @"Person", @"name BEGINSWITH[cd] 'e'", nil, YES, nil));
    names("books.@count >= 3", fetch(c, @"Person", @"books.@count >= 3", @"name", YES, @selector(compare:)));
    names("books of owners under 40", fetch(c, @"Book", @"owner.age < 40", @"title", YES, @selector(compare:)));
    NSArray *all = fetch(c, @"Person", nil, @"age", YES, @selector(compare:));
    printf("  sum of ages %d, avg score %.6f\n", [[all valueForKeyPath:@"@sum.age"] intValue],
        [[all valueForKeyPath:@"@avg.score"] doubleValue]);
    NSArray *bk = fetch(c, @"Book", @"title CONTAINS 'book 2'", @"title", YES, @selector(compare:));
    for (NSManagedObject *b in bk)
        printf("  %s: blob %s, owner born %.0f\n", [[b valueForKey:@"title"] UTF8String],
            [[[b valueForKey:@"blob"] description] UTF8String],
            [[[b valueForKey:@"owner"] valueForKey:@"born"] timeIntervalSinceReferenceDate]);
}

int main(void) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSManagedObjectModel *m = model();
    NSString *dir = [NSString stringWithFormat:@"/tmp/cdataq.%d", getpid()];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *types[] = {NSInMemoryStoreType, NSSQLiteStoreType, NSXMLStoreType, NSBinaryStoreType};
    NSString *files[] = {nil, @"s.sqlite", @"s.xml", @"s.bin"};
    int t;
    for (t = 0; t < 4; t++) {
        NSError *e = nil;
        NSURL *url = files[t] ? [NSURL fileURLWithPath:[dir stringByAppendingPathComponent:files[t]]] : nil;
        NSManagedObjectContext *c = ctx(m, types[t], url, &e);
        printf("%s store: %s\n", [types[t] UTF8String], c ? "open" : [[e description] UTF8String]);
        if (!c) continue;
        fill(c);
        printf("  inserted %lu, has changes %d\n", (unsigned long)[[c insertedObjects] count], [c hasChanges]);
        BOOL ok = [c save:&e];
        printf("  save %d%s\n", ok, ok ? "" : [[e description] UTF8String]);
        queries(c);
        // a missing required value fails validation
        NSManagedObject *bad = [NSEntityDescription insertNewObjectForEntityForName:@"Person" inManagedObjectContext:c];
        ok = [c save:&e];
        printf("  save without a name: %d (error %ld)\n", ok, ok ? 0L : (long)[e code]);
        [c deleteObject:bad];
        // cascade delete
        NSArray *ems = fetch(c, @"Person", @"name == 'carl'", nil, YES, nil);
        if ([ems count]) [c deleteObject:[ems objectAtIndex:0]];
        ok = [c save:&e];
        printf("  after deleting carl: save %d, people %lu, books %lu\n", ok,
            (unsigned long)[fetch(c, @"Person", nil, nil, YES, nil) count],
            (unsigned long)[fetch(c, @"Book", nil, nil, YES, nil) count]);
        if (url) {
            NSManagedObjectContext *c2 = ctx(m, types[t], url, &e);
            printf("  reopened: %s, people %lu, books %lu\n", c2 ? "yes" : "no",
                c2 ? (unsigned long)[fetch(c2, @"Person", nil, nil, YES, nil) count] : 0UL,
                c2 ? (unsigned long)[fetch(c2, @"Book", nil, nil, YES, nil) count] : 0UL);
            if (c2)
                names("reopened, by name",
                    fetch(c2, @"Person", nil, @"name", YES, @selector(localizedCaseInsensitiveCompare:)));
        }
    }
    // undo
    {
        NSError *e = nil;
        NSManagedObjectContext *c = ctx(m, NSInMemoryStoreType, nil, &e);
        NSUndoManager *u = [[[NSUndoManager alloc] init] autorelease];
        [c setUndoManager:u];
        NSManagedObject *p = [NSEntityDescription insertNewObjectForEntityForName:@"Person" inManagedObjectContext:c];
        [p setValue:@"first" forKey:@"name"];
        [c processPendingChanges];
        [u setGroupsByEvent:NO];
        [u beginUndoGrouping];
        [p setValue:@"second" forKey:@"name"];
        [c processPendingChanges];
        [u endUndoGrouping];
        printf("undo: %s", [[p valueForKey:@"name"] UTF8String]);
        [u undo];
        printf(" -> %s", [[p valueForKey:@"name"] UTF8String]);
        [u redo];
        printf(" -> %s\n", [[p valueForKey:@"name"] UTF8String]);
    }
    [[NSFileManager defaultManager] removeItemAtPath:dir error:nil];
    [pool drain];
    return 0;
}
