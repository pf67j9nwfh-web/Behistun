/* trq: moving the probe's own files to the Trash (FSMoveObjectToTrashSync, NSWorkspace recycle), the Trash
   folder (FSFindFolder kTrashFolderType), and putting them back (out of the Trash into /tmp). Facts only. */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <unistd.h>

static void mk(const char *p) {
    FILE *f = fopen(p, "w");
    if (f) {
        fputs("trash me\n", f);
        fclose(f);
    }
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    char home[1024], a[1200], b[1200], out[2048];
    FSRef r, tr, tf;
    OSStatus e;
    NSInteger tag = 0;
    BOOL ok;
    snprintf(home, sizeof home, "%s/Library/Caches", getenv("HOME"));
    snprintf(a, sizeof a, "%s/bh-trq-a-%d.txt", home, getpid());
    snprintf(b, sizeof b, "%s/bh-trq-b-%d.txt", home, getpid());
    mk(a);
    mk(b);
    e = FSFindFolder(kUserDomain, kTrashFolderType, kCreateFolder, &tf);
    printf("trash folder %d", (int)e);
    if (!e && !FSRefMakePath(&tf, (UInt8 *)out, sizeof out))
        printf(" ends %s", strstr(out, "/.Trash") ? ".Trash" : "other");
    printf("\n");
    e = FSPathMakeRef((UInt8 *)a, &r, NULL);
    if (!e) e = FSMoveObjectToTrashSync(&r, &tr, kFSFileOperationDefaultOptions);
    printf("FSMoveObjectToTrashSync %d\n", (int)e);
    if (!e && !FSRefMakePath(&tr, (UInt8 *)out, sizeof out)) {
        printf("  in trash %d, original gone %d\n", strstr(out, "/.Trash/") != NULL, access(a, F_OK) != 0);
        char back[1200];
        snprintf(back, sizeof back, "/tmp/bh-trq-a-%d.txt", getpid());
        printf("  put back %d\n", rename(out, back) == 0);
        unlink(back);
    }
    ok = [[NSWorkspace sharedWorkspace]
        performFileOperation:NSWorkspaceRecycleOperation
                      source:[NSString stringWithUTF8String:home]
                 destination:@""
                       files:[NSArray arrayWithObject:[[NSString stringWithUTF8String:b] lastPathComponent]]
                         tag:&tag];
    printf("NSWorkspace recycle %d tag %ld, original gone %d\n", ok, (long)tag, access(b, F_OK) != 0);
    if (!e) { /* the recycled one: in the Trash folder under its name (or a variant) */
        char t[1200], back[1200];
        const char *bn = strrchr(b, '/') + 1;
        FSRefMakePath(&tf, (UInt8 *)out, sizeof out);
        snprintf(t, sizeof t, "%s/%s", out, bn);
        snprintf(back, sizeof back, "/tmp/%s", bn);
        printf("  found in trash %d\n", access(t, F_OK) == 0);
        if (!access(t, F_OK)) {
            rename(t, back);
            unlink(back);
        }
    }
    unlink(a);
    unlink(b);
    [pool release];
    return 0;
}
