/* fileq: file APIs with a scratch folder - aliases (create, resolve after a rename, minimal aliases from paths),
   FSRef catalog info and Finder info, resource forks, extended attributes, flock/fcntl locks, shared mmap,
   FSPathMakeRef / FSRefMakePath round trips, temporary folder lookup. gcc -arch ppc -o fileq fileq.c -framework
   CoreServices */
#include <CoreServices/CoreServices.h>
#include <sys/xattr.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    char dir[512], a[600], b[600], p[1024];
    FSRef ra, rd, rr;
    AliasHandle al = 0;
    Boolean ch = 0;
    OSErr e;
    int fd;
    snprintf(dir, sizeof dir, "/tmp/fileq.%d", (int)getpid());
    mkdir(dir, 0755);
    snprintf(a, sizeof a, "%s/one.txt", dir);
    snprintf(b, sizeof b, "%s/two.txt", dir);
    fd = open(a, O_CREAT | O_RDWR | O_TRUNC, 0644);
    write(fd, "hello alias\n", 12);
    close(fd);
    printf("FSPathMakeRef %d\n", FSPathMakeRef((UInt8 *)a, &ra, 0));
    printf("FSNewAlias %d\n", e = FSNewAlias(0, &ra, &al));
    rename(a, b);
    if (!e) {
        e = FSResolveAlias(0, al, &rr, &ch);
        FSRefMakePath(&rr, (UInt8 *)p, sizeof p);
        printf("FSResolveAlias after rename %d changed %s -> %s\n", e, ch ? "yes" : "no",
            strstr(p, "/two.txt") ? "two.txt" : p);
    }
    {
        AliasHandle m = 0;
        FSRef t;
        Boolean wf = 0;
        FSPathMakeRef((UInt8 *)dir, &rd, 0);
        {
            HFSUniStr255 nm;
            nm.length = 7;
            {
                const char *s = "two.txt";
                int k;
                for (k = 0; k < 7; k++) nm.unicode[k] = (UniChar)s[k];
            }
            e = FSNewAliasMinimalUnicode(&rd, nm.length, nm.unicode, &m, 0);
            printf("FSNewAliasMinimalUnicode %d", e);
            if (!e) {
                e = FSResolveAliasWithMountFlags(0, m, &t, &wf, kResolveAliasFileNoUI);
                printf(" resolve %d\n", e);
            } else
                printf("\n");
        }
    }
    {
        FSCatalogInfo ci;
        FileInfo *fi = (FileInfo *)&ci.finderInfo;
        FSPathMakeRef((UInt8 *)b, &rr, 0);
        e = FSGetCatalogInfo(&rr, kFSCatInfoFinderInfo | kFSCatInfoDataSizes | kFSCatInfoNodeFlags, &ci, 0, 0, 0);
        printf("FSGetCatalogInfo %d size %llu file %s\n", e, (unsigned long long)ci.dataLogicalSize,
            (ci.nodeFlags & kFSNodeIsDirectoryMask) ? "no" : "yes");
        fi->fileType = 'TEXT';
        fi->fileCreator = 'ttxt';
        fi->finderFlags = kHasCustomIcon;
        printf("FSSetCatalogInfo %d", FSSetCatalogInfo(&rr, kFSCatInfoFinderInfo, &ci));
        memset(&ci, 0, sizeof ci);
        FSGetCatalogInfo(&rr, kFSCatInfoFinderInfo, &ci, 0, 0, 0);
        printf(" -> %.4s/%.4s flags %#x\n", (char *)&((FileInfo *)&ci.finderInfo)->fileType,
            (char *)&((FileInfo *)&ci.finderInfo)->fileCreator, ((FileInfo *)&ci.finderInfo)->finderFlags);
    }
    {
        HFSUniStr255 rf;
        FSIORefNum ref;
        ByteCount n = 0;
        char buf[64] = "";
        FSGetResourceForkName(&rf);
        FSPathMakeRef((UInt8 *)b, &rr, 0);
        e = FSOpenFork(&rr, rf.length, rf.unicode, fsRdWrPerm, &ref);
        if (!e) {
            FSWriteFork(ref, fsFromStart, 0, 9, "rsrc data", 0);
            FSCloseFork(ref);
        }
        e = FSOpenFork(&rr, rf.length, rf.unicode, fsRdPerm, &ref);
        if (!e) {
            FSReadFork(ref, fsFromStart, 0, sizeof buf - 1, buf, &n);
            FSCloseFork(ref);
        }
        printf("resource fork %d '%.*s' xattr size %ld\n", e, (int)n, buf,
            (long)getxattr(b, "com.apple.ResourceFork", 0, 0, 0, 0));
    }
    {
        char v[32] = "";
        ssize_t n;
        setxattr(b, "org.test.attr", "value1", 6, 0, 0);
        n = getxattr(b, "org.test.attr", v, sizeof v, 0, 0);
        printf("xattr %.*s list has it %s\n", (int)(n > 0 ? n : 0), v, listxattr(b, 0, 0, 0) > 0 ? "yes" : "no");
    }
    {
        int f1 = open(b, O_RDWR), f2 = open(b, O_RDWR);
        struct flock lk;
        memset(&lk, 0, sizeof lk);
        lk.l_type = F_WRLCK;
        lk.l_whence = SEEK_SET;
        lk.l_len = 4;
        printf("flock %d second %d\n", flock(f1, LOCK_EX | LOCK_NB), flock(f2, LOCK_EX | LOCK_NB) ? -1 : 0);
        flock(f1, LOCK_UN);
        printf("fcntl setlk %d getlk type %s\n", fcntl(f1, F_SETLK, &lk),
            (fcntl(f2, F_GETLK, &lk), lk.l_type == F_UNLCK ? "unlocked(same process)" : "locked"));
        {
            char *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f1, 0),
                 *m2 = mmap(0, 4096, PROT_READ, MAP_SHARED, f2, 0);
            if (m != MAP_FAILED && m2 != MAP_FAILED) {
                m[0] = 'J';
                msync(m, 4096, MS_SYNC);
                printf("mmap shared %c\n", m2[0]);
                munmap(m, 4096);
                munmap(m2, 4096);
            } else
                printf("mmap failed\n");
        }
        close(f1);
        close(f2);
    }
    {
        FSRef tr;
        char tp[1024];
        e = FSFindFolder(kUserDomain, kTemporaryFolderType, kCreateFolder, &tr);
        FSRefMakePath(&tr, (UInt8 *)tp, sizeof tp);
        printf("FSFindFolder temporary %d %s\n", e, tp[0] == '/' ? "absolute" : "relative");
        e = FSFindFolder(kUserDomain, kPreferencesFolderType, kDontCreateFolder, &tr);
        FSRefMakePath(&tr, (UInt8 *)tp, sizeof tp);
        printf(
            "FSFindFolder preferences %d %s\n", e, strstr(tp, "/Library/Preferences") ? "~/Library/Preferences" : tp);
    }
    {
        char cmd[700];
        snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
        system(cmd);
    }
    return 0;
}
