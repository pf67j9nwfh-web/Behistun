// abexport FILE: this Mac's Contacts as one vCard file (for the PowerPC address book import, tools/abimport).
// Asks for the Contacts permission. Prints only the number of contacts; the file is made readable by its owner only.
#import <Foundation/Foundation.h>
#import <Contacts/Contacts.h>
#include <sys/stat.h>

// Writes all of this Mac's contacts to a vCard file.
int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) {
            fprintf(stderr, "usage: abexport FILE.vcf\n");
            return 1;
        }
        CNContactStore *store = [CNContactStore new];
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block BOOL granted = NO;
        [store requestAccessForEntityType:CNEntityTypeContacts
                        completionHandler:^(BOOL g, NSError *e) {
                          granted = g;
                          dispatch_semaphore_signal(sem);
                        }];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
        if (!granted) {
            fprintf(stderr, "abexport: no access to Contacts\n");
            return 2;
        }
        CNContactFetchRequest *req = [[CNContactFetchRequest alloc]
            initWithKeysToFetch:@[ [CNContactVCardSerialization descriptorForRequiredKeys] ]];
        NSMutableArray *all = [NSMutableArray array];
        NSError *err = nil;
        [store enumerateContactsWithFetchRequest:req
                                           error:&err
                                      usingBlock:^(CNContact *c, BOOL *stop) { [all addObject:c]; }];
        NSData *d = all.count ? [CNContactVCardSerialization dataWithContacts:all error:&err] : [NSData data];
        if (!d) {
            fprintf(stderr, "abexport: %s\n", err.localizedDescription.UTF8String);
            return 3;
        }
        int fd = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || write(fd, d.bytes, d.length) != (ssize_t)d.length) {
            perror("abexport");
            return 4;
        }
        close(fd);
        printf("%lu contacts exported\n", (unsigned long)all.count);
    }
    return 0;
}
