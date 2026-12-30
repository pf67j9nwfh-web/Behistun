/* fsreplace.c - FSExchangeObjects and FSReplaceObject over a file with an extended attribute, as Cocoa saves (it was
 * refused, -36) */
#include <CoreServices/CoreServices.h>
#include <sys/xattr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

static void wr(const char *p, const char *t) {
    int f = open(p, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    write(f, t, strlen(t));
    close(f);
}

int main(int c, char **v) {
    char b[600], buf[50];
    FSRef a, t, d, r;
    int e, f, n;
    struct stat s0, s1;
    mkdir("/tmp/rpx", 0755);
    mkdir("/tmp/rpx/T", 0755);
    int k;
    for (k = 0; k < 4; k++) {
        const char *orig = "/tmp/rpx/main.m";
        char tmp[200];
        sprintf(tmp, "%s/main.m", c > 1 ? v[1] : "/tmp/rpx/T");
        wr(orig, "old");
        setxattr(orig, "com.apple.TextEncoding", "utf-8;134217984", 15, 0, 0);
        wr(tmp, "new text");
        stat(orig, &s0);
        e = FSPathMakeRef((UInt8 *)orig, &a, 0);
        if (!e) e = FSPathMakeRef((UInt8 *)tmp, &t, 0);
        if (e) return printf("ref %d\n", e);
        FSPathMakeRef((UInt8 *)(c > 1 ? v[1] : "/tmp/rpx/T"), &d, 0);
        if (k == 0)
            e = FSExchangeObjects(&t, &a);
        else
            e = FSReplaceObject(&a, &t, 0, k == 2 ? CFSTR("bak") : 0, k == 3 ? &d : 0,
                k == 1 ? kFSReplaceObjectDoNotCheckObjectWriteAccess : 0, &r);
        f = open(orig, 0);
        n = read(f, buf, 49);
        buf[n < 0 ? 0 : n] = 0;
        stat(orig, &s1);
        printf("%d: err %d, now \"%s\", same file number %d\n", k, e, buf, s0.st_ino == s1.st_ino);
    }
    return system("rm -r /tmp/rpx") != 0;
}
