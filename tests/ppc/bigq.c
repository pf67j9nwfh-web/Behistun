/* bigq: files past 4 GB - lseek/pwrite/pread with 64-bit offsets, ftruncate, fstat sizes, stdio fseeko/ftello,
   fcntl byte-range locks above 4 GB, mmap of a window past 4 GB, and the Carbon File Manager's 64-bit fork
   positions (FSOpenFork, FSSetForkPosition, FSWriteFork, FSGetForkSize, FSSetForkSize). The file is made in
   /tmp and removed. gcc -arch ppc -O1 -o bigq bigq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>

#define BIG 0x120000000LL /* 4.5 GB */

int main(void) {
    const char *path = "/tmp/bigq.dat";
    char buf[64];
    struct stat st;
    int fd;
    off_t o;
    ssize_t n;
    unlink(path);
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    o = lseek(fd, BIG, SEEK_SET);
    printf("lseek %llx\n", (unsigned long long)o);
    n = write(fd, "past four gigabytes", 19);
    fstat(fd, &st);
    printf("write %ld size %llx\n", (long)n, (unsigned long long)st.st_size);
    o = lseek(fd, 0, SEEK_CUR);
    printf("pos %llx\n", (unsigned long long)o);
    o = lseek(fd, -19, SEEK_END);
    printf("from end %llx\n", (unsigned long long)o);
    memset(buf, 0, sizeof buf);
    n = pread(fd, buf, 19, BIG);
    printf("pread %ld '%s'\n", (long)n, buf);
    n = pwrite(fd, "PAST", 4, BIG);
    memset(buf, 0, sizeof buf);
    pread(fd, buf, 8, BIG);
    printf("pwrite %ld '%s'\n", (long)n, buf);
    memset(buf, 1, 8);
    n = pread(fd, buf, 8, 0x100000000LL);
    printf("hole at 4 GB: %ld bytes, %d %d\n", (long)n, buf[0], buf[7]);
    {
        struct flock fl;
        int r1, r2;
        memset(&fl, 0, sizeof fl);
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = BIG + 100;
        fl.l_len = 10;
        r1 = fcntl(fd, F_SETLK, &fl);
        memset(&fl, 0, sizeof fl);
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = BIG + 105;
        fl.l_len = 1;
        r2 = fcntl(fd, F_GETLK, &fl);
        printf(
            "lock above 4 GB %d, getlk %d type %s\n", r1, r2, fl.l_type == F_UNLCK ? "unlocked (own lock)" : "locked");
    }
    {
        char *m = mmap(0, 16384, PROT_READ, MAP_SHARED, fd, BIG & ~16383LL);
        if (m == MAP_FAILED)
            printf("mmap past 4 GB failed\n");
        else {
            printf("mmap past 4 GB: '%.4s'\n", m + (BIG & 16383));
            munmap(m, 16384);
        }
    }
    ftruncate(fd, BIG + 0x40000000LL);
    fstat(fd, &st);
    printf("ftruncate size %llx\n", (unsigned long long)st.st_size);
    ftruncate(fd, BIG + 10);
    fstat(fd, &st);
    printf("shrink size %llx\n", (unsigned long long)st.st_size);
    close(fd);
    {
        FILE *f = fopen(path, "r+");
        int r;
        r = fseeko(f, BIG + 4, SEEK_SET);
        printf("fseeko %d ftello %llx\n", r, (unsigned long long)ftello(f));
        memset(buf, 0, sizeof buf);
        fread(buf, 1, 6, f);
        printf("fread '%s'\n", buf);
        r = fseeko(f, 0, SEEK_END);
        printf("end %llx\n", (unsigned long long)ftello(f));
        fclose(f);
    }
    {
        FSRef ref;
        FSIORefNum rn;
        HFSUniStr255 dn;
        OSErr e;
        SInt64 sz = 0, pos = 0;
        ByteCount got = 0;
        FSGetDataForkName(&dn);
        e = FSPathMakeRef((const UInt8 *)path, &ref, NULL);
        printf("FSPathMakeRef %d\n", e);
        e = FSOpenFork(&ref, dn.length, dn.unicode, fsRdWrPerm, &rn);
        printf("FSOpenFork %d\n", e);
        e = FSGetForkSize(rn, &sz);
        printf("FSGetForkSize %d %llx\n", e, (unsigned long long)sz);
        e = FSSetForkPosition(rn, fsFromStart, BIG + 0x1000);
        FSGetForkPosition(rn, &pos);
        printf("FSSetForkPosition %d %llx\n", e, (unsigned long long)pos);
        e = FSWriteFork(rn, fsAtMark, 0, 5, "carbo", &got);
        printf("FSWriteFork %d %lu\n", e, (unsigned long)got);
        e = FSGetForkSize(rn, &sz);
        printf("size %llx\n", (unsigned long long)sz);
        memset(buf, 0, sizeof buf);
        e = FSReadFork(rn, fsFromStart, BIG, 4, buf, &got);
        printf("FSReadFork %d '%s'\n", e, buf);
        e = FSSetForkSize(rn, fsFromStart, 0x180000000LL);
        FSGetForkSize(rn, &sz);
        printf("FSSetForkSize %d %llx\n", e, (unsigned long long)sz);
        e = FSReadFork(rn, fsFromStart, 0x17ffffff0LL, 32, buf, &got);
        printf("read across the end: %d got %lu\n", e, (unsigned long)got);
        {
            FSCatalogInfo ci;
            e = FSGetCatalogInfo(&ref, kFSCatInfoDataSizes, &ci, NULL, NULL, NULL);
            printf("catalog data logical %llx\n", (unsigned long long)ci.dataLogicalSize);
        }
        FSCloseFork(rn);
    }
    unlink(path);
    return 0;
}
