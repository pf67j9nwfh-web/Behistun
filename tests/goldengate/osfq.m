/* osfq: frameworks no other probe touches - CalendarStore, CoreWLAN, Kerberos, OpenDirectory, Collaboration
   (CBIdentity), ScreenSaver defaults, SecurityInterface. Each line says whether the call answered sensibly; values
   that differ between Macs (calendar counts, interface names) are not printed. */
#import <Cocoa/Cocoa.h>
#import <CalendarStore/CalendarStore.h>
#import <CoreWLAN/CoreWLAN.h>
#import <OpenDirectory/OpenDirectory.h>
#import <Collaboration/Collaboration.h>
#import <ScreenSaver/ScreenSaver.h>
#import <SecurityInterface/SFCertificatePanel.h>
#include <Kerberos/krb5.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, 0, _IOLBF, 0);
    alarm(60);
    {
        CalCalendarStore *s = [CalCalendarStore defaultCalendarStore];
        NSArray *c = [s calendars];
        printf("CalendarStore: store %s, calendars %s\n", s ? "yes" : "nil", c ? "answered" : "nil");
        if (s) {
            NSPredicate *p = [CalCalendarStore eventPredicateWithStartDate:[NSDate date]
                                                                   endDate:[NSDate dateWithTimeIntervalSinceNow:86400]
                                                                 calendars:c ? c : [NSArray array]];
            NSArray *ev = [s eventsWithPredicate:p];
            printf("CalendarStore: events query %s\n", ev ? "answered" : "nil");
        }
    }
    if (getenv("OSFQ_WLAN")) { /* (Rosetta cannot run CoreWLAN: an ioctl it does not translate) */
        NSArray *ifs = [CWInterface supportedInterfaces];
        printf("CoreWLAN: supported interfaces %s\n", ifs ? "answered" : "nil");
        if ([ifs count]) {
            CWInterface *i = [CWInterface interfaceWithName:[ifs objectAtIndex:0]];
            printf("CoreWLAN: interface %s, power answered %d\n", i ? "made" : "nil",
                i ? ([i power] == YES || [i power] == NO) : 0);
        }
    }
    {
        krb5_context k = 0;
        krb5_error_code e = krb5_init_context(&k);
        char *realm = 0;
        printf("Kerberos: init_context %d\n", (int)e);
        if (!e) {
            e = krb5_get_default_realm(k, &realm);
            printf("Kerberos: default realm %s\n", e ? "none (error)" : "set");
            if (!e) krb5_free_default_realm(k, realm);
            krb5_free_context(k);
        }
    }
    {
        NSError *err = nil;
        ODSession *s = [ODSession defaultSession];
        ODNode *n = [ODNode nodeWithSession:s name:@"/Local/Default" error:&err];
        ODRecord *r = n ? [n recordWithRecordType:kODRecordTypeUsers
                                             name:NSUserName()
                                       attributes:[NSArray arrayWithObject:kODAttributeTypeUniqueID]
                                            error:&err]
                        : nil;
        NSArray *uid = r ? [r valuesForAttribute:kODAttributeTypeUniqueID error:&err] : nil;
        printf("OpenDirectory: session %s, local node %s, my record %s, uid %s\n", s ? "yes" : "nil", n ? "yes" : "nil",
            r ? "found" : "missing",
            ([uid count] && [[uid objectAtIndex:0] intValue] == (int)getuid()) ? "matches" : "differs");
    }
    {
        CBIdentity *me = [CBIdentity identityWithName:NSUserName()
                                            authority:[CBIdentityAuthority localIdentityAuthority]];
        printf("Collaboration: me %s, posix uid %s, full name %s\n", me ? "found" : "nil",
            me && [(CBUserIdentity *)me posixUID] == getuid() ? "matches" : "differs",
            [[me fullName] length] ? "set" : "empty");
        CBGroupIdentity *staff = [CBGroupIdentity identityWithName:@"staff"
                                                         authority:[CBIdentityAuthority localIdentityAuthority]];
        printf("Collaboration: staff %s, I am a member %d\n", staff ? "found" : "nil",
            me && staff ? [(CBUserIdentity *)me isMemberOfGroup:staff] : -1);
    }
    {
        ScreenSaverDefaults *d = [ScreenSaverDefaults defaultsForModuleWithName:@"com.behistun.osfq"];
        [d setInteger:42 forKey:@"answer"];
        [d synchronize];
        printf("ScreenSaver: defaults %s, value back %ld\n", d ? "yes" : "nil", (long)[d integerForKey:@"answer"]);
        [d removeObjectForKey:@"answer"];
        [d synchronize];
    }
    printf("SecurityInterface: SFCertificatePanel %s\n", [SFCertificatePanel sharedCertificatePanel] ? "made" : "nil");
    printf("done\n");
    [pool release];
    return 0;
}
