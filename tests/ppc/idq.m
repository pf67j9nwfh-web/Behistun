/* idq: who and where - user and group lookups (getpw*, getgr*, getgrouplist, NSFullUserName, CSCopyUserName),
   CSIdentity queries, machine names; system sounds found and loaded (nothing played). Facts only. */
#import <Cocoa/Cocoa.h>
#import <AudioToolbox/AudioToolbox.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <pwd.h>
#include <grp.h>
#include <unistd.h>
#include <stdio.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    struct passwd *pw = getpwuid(getuid());
    struct group *gr;
    int ng = 64;
    gid_t gs[64];
    CFStringRef s;
    char h[256];
    printf("getpwuid %d home matches %d shell %d\n", pw != NULL,
        pw && getenv("HOME") && !strcmp(pw->pw_dir, getenv("HOME")), pw && pw->pw_shell && pw->pw_shell[0] == '/');
    printf("getpwnam self %d root %d nobody %d\n", pw && getpwnam(pw->pw_name) != NULL, getpwnam("root") != NULL,
        getpwnam("nobody") != NULL);
    gr = getgrnam("staff");
    printf("getgrnam staff %d gid %d\n", gr != NULL, gr ? (int)gr->gr_gid : -1);
    gr = getgrgid(0);
    printf("getgrgid 0 %s\n", gr ? gr->gr_name : "NULL");
    printf("getgrouplist %d some %d\n", pw ? getgrouplist(pw->pw_name, pw->pw_gid, (int *)gs, &ng) : -9, ng > 1);
    printf("NSUserName matches %d full name %s\n",
        pw && [NSUserName() isEqual:[NSString stringWithUTF8String:pw->pw_name]],
        [NSFullUserName() length] ? "some" : "none");
    printf(
        "NSHomeDirectory matches %d\n", pw && [NSHomeDirectory() isEqual:[NSString stringWithUTF8String:pw->pw_dir]]);
    s = CSCopyUserName(false);
    printf("CSCopyUserName long %s", s ? "some" : "none");
    if (s) CFRelease(s);
    s = CSCopyUserName(true);
    printf(" short matches %d\n", s && pw && [(NSString *)s isEqual:[NSString stringWithUTF8String:pw->pw_name]]);
    if (s) CFRelease(s);
    s = CSCopyMachineName();
    printf("CSCopyMachineName %s\n", s ? "some" : "none");
    if (s) CFRelease(s);
    s = SCDynamicStoreCopyComputerName(NULL, NULL);
    printf("SC computer name %s\n", s ? "some" : "none");
    if (s) CFRelease(s);
    s = SCDynamicStoreCopyLocalHostName(NULL);
    printf("SC local host name %s\n", s ? "some" : "none");
    if (s) CFRelease(s);
    printf("gethostname %d\n", gethostname(h, sizeof h) == 0 && h[0]);
    {
        CSIdentityQueryRef q = CSIdentityQueryCreateForCurrentUser(NULL);
        CFArrayRef r;
        printf("identity query %d", q != NULL);
        if (q) {
            Boolean ok = CSIdentityQueryExecute(q, 0, NULL);
            r = CSIdentityQueryCopyResults(q);
            printf(" run %d results %ld", ok, r ? (long)CFArrayGetCount(r) : -1L);
            if (r && CFArrayGetCount(r)) {
                CSIdentityRef id = (CSIdentityRef)CFArrayGetValueAtIndex(r, 0);
                printf(" posix name matches %d",
                    pw && [(NSString *)CSIdentityGetPosixName(id) isEqual:[NSString stringWithUTF8String:pw->pw_name]]);
            }
            if (r) CFRelease(r);
            CFRelease(q);
        }
        printf("\n");
        q = CSIdentityQueryCreateForName(
            NULL, CFSTR("admin"), kCSIdentityQueryStringEquals, kCSIdentityClassGroup, CSGetDefaultIdentityAuthority());
        if (q) {
            CSIdentityQueryExecute(q, 0, NULL);
            r = CSIdentityQueryCopyResults(q);
            printf("admin group found %d\n", r && CFArrayGetCount(r) > 0);
            if (r) CFRelease(r);
            CFRelease(q);
        }
    }
    {
        NSSound *snd = [NSSound soundNamed:@"Ping"];
        SystemSoundID sid = 0;
        OSStatus e;
        printf("NSSound Ping %d duration %d\n", snd != nil, snd && [snd duration] > 0.1);
        e = AudioServicesCreateSystemSoundID(
            (CFURLRef)[NSURL fileURLWithPath:@"/System/Library/Sounds/Ping.aiff"], &sid);
        printf("system sound id %d\n", (int)e);
        if (!e) AudioServicesDisposeSystemSoundID(sid);
    }
    [pool release];
    return 0;
}
