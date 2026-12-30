/* cdq: Core Data - a model built in code, an SQLite store and a binary store in /tmp: insert, save, refetch in a
   new context, fetch with predicate and sort, relationship, faulting, delete propagation, undo.
   gcc -arch ppc -o cdq cdq.m -framework Foundation -framework CoreData */
#import <Foundation/Foundation.h>
#import <CoreData/CoreData.h>

static NSManagedObjectModel *model(void) {
    NSManagedObjectModel *m = [[NSManagedObjectModel alloc] init];
    NSEntityDescription *p = [[NSEntityDescription alloc] init], *b = [[NSEntityDescription alloc] init];
    NSAttributeDescription *n = [[NSAttributeDescription alloc] init], *a = [[NSAttributeDescription alloc] init],
                           *t = [[NSAttributeDescription alloc] init];
    NSRelationshipDescription *books = [[NSRelationshipDescription alloc] init],
                              *owner = [[NSRelationshipDescription alloc] init];
    [p setName:@"Person"];
    [p setManagedObjectClassName:@"NSManagedObject"];
    [b setName:@"Book"];
    [b setManagedObjectClassName:@"NSManagedObject"];
    [n setName:@"name"];
    [n setAttributeType:NSStringAttributeType];
    [a setName:@"age"];
    [a setAttributeType:NSInteger32AttributeType];
    [t setName:@"title"];
    [t setAttributeType:NSStringAttributeType];
    [books setName:@"books"];
    [books setDestinationEntity:b];
    [books setMinCount:0];
    [books setMaxCount:0];
    [books setDeleteRule:NSCascadeDeleteRule];
    [owner setName:@"owner"];
    [owner setDestinationEntity:p];
    [owner setMaxCount:1];
    [owner setDeleteRule:NSNullifyDeleteRule];
    [books setInverseRelationship:owner];
    [owner setInverseRelationship:books];
    [p setProperties:[NSArray arrayWithObjects:n, a, books, nil]];
    [b setProperties:[NSArray arrayWithObjects:t, owner, nil]];
    [m setEntities:[NSArray arrayWithObjects:p, b, nil]];
    return m;
}

static NSManagedObjectContext *ctx(NSManagedObjectModel *m, NSString *type, NSURL *u) {
    NSPersistentStoreCoordinator *c = [[NSPersistentStoreCoordinator alloc] initWithManagedObjectModel:m];
    NSError *e = nil;
    NSManagedObjectContext *x = [[NSManagedObjectContext alloc] init];
    if (![c addPersistentStoreWithType:type configuration:nil URL:u options:nil error:&e])
        printf("store %s error %s\n", [type UTF8String], [[e description] UTF8String]);
    [x setPersistentStoreCoordinator:c];
    return x;
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSManagedObjectModel *m = model();
    NSString *types[2] = {NSSQLiteStoreType, NSBinaryStoreType};
    int k;
    for (k = 0; k < 2; k++) {
        NSString *path = [NSString stringWithFormat:@"/tmp/cdq.%d.%d", getpid(), k];
        NSURL *u = [NSURL fileURLWithPath:path];
        NSManagedObjectContext *a = ctx(m, types[k], u), *b;
        NSError *e = nil;
        int i;
        for (i = 0; i < 20; i++) {
            NSManagedObject *p = [NSEntityDescription insertNewObjectForEntityForName:@"Person"
                                                               inManagedObjectContext:a];
            int j;
            [p setValue:[NSString stringWithFormat:@"P%02d", i] forKey:@"name"];
            [p setValue:[NSNumber numberWithInt:20 + i] forKey:@"age"];
            for (j = 0; j < i % 3; j++) {
                NSManagedObject *bk = [NSEntityDescription insertNewObjectForEntityForName:@"Book"
                                                                    inManagedObjectContext:a];
                [bk setValue:[NSString stringWithFormat:@"B%d-%d", i, j] forKey:@"title"];
                [bk setValue:p forKey:@"owner"];
            }
        }
        printf("%s save %d\n", k ? "binary" : "sqlite", [a save:&e]);
        b = ctx(m, types[k], u);
        {
            NSFetchRequest *f = [[NSFetchRequest alloc] init];
            NSArray *r;
            NSManagedObject *first;
            [f setEntity:[NSEntityDescription entityForName:@"Person" inManagedObjectContext:b]];
            [f setPredicate:[NSPredicate predicateWithFormat:@"age >= 30 AND books.@count > 0"]];
            [f setSortDescriptors:[NSArray arrayWithObject:[[NSSortDescriptor alloc] initWithKey:@"age" ascending:NO]]];
            r = [b executeFetchRequest:f error:&e];
            first = [r count] ? [r objectAtIndex:0] : nil;
            printf("  fetch %lu first %s books %lu\n", (unsigned long)[r count],
                [[first valueForKey:@"name"] UTF8String], (unsigned long)[[first valueForKey:@"books"] count]);
            [b deleteObject:first];
            [b save:&e];
            [f setEntity:[NSEntityDescription entityForName:@"Book" inManagedObjectContext:b]];
            [f setPredicate:nil];
            [f setSortDescriptors:nil];
            printf("  books after cascade delete %lu\n", (unsigned long)[[b executeFetchRequest:f error:&e] count]);
        }
        {
            NSUndoManager *um = [[NSUndoManager alloc] init];
            NSManagedObject *p;
            [b setUndoManager:um];
            p = [NSEntityDescription insertNewObjectForEntityForName:@"Person" inManagedObjectContext:b];
            [p setValue:@"Undo" forKey:@"name"];
            [b processPendingChanges];
            [um undo];
            printf("  undo inserted %lu\n", (unsigned long)[[b insertedObjects] count]);
        }
        [[NSFileManager defaultManager] removeItemAtPath:path error:0];
    }
    [pool release];
    return 0;
}
