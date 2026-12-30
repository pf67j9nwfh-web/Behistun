/* setacl.c - PowerPC test for setattrlist / ACL attribute handling in BSD syscalls. */
#include <sys/attr.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>

/* copy one file's attributes (times, Finder info, flags, mode, ACL) onto another with setattrlist, the way
   NSDocument does when it saves over a document */
int main(void) {
    char a[] = "/tmp/setacl_a.txt", b[] = "/tmp/setacl_b.txt";
    struct attrlist al;
    char buf[2048];
    int r;
    close(open(a, O_CREAT | O_WRONLY | O_TRUNC, 0644));
    close(open(b, O_CREAT | O_WRONLY | O_TRUNC, 0600));
    memset(&al, 0, sizeof al);
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.commonattr = ATTR_CMN_FNDRINFO | ATTR_CMN_ACCESSMASK | ATTR_CMN_EXTENDED_SECURITY;
    r = getattrlist(a, &al, buf, sizeof buf, 0);
    printf("get: %d\n", r);
    if (r) return 1;
    {
        u_int32_t len = *(u_int32_t *)buf;
        char *p = buf + 4 + 32 + 4;
        attrreference_t *ar = (attrreference_t *)p;
        unsigned char *fs = (unsigned char *)p + ar->attr_dataoffset;
        u_int32_t mg, cnt;
        memcpy(&mg, fs, 4);
        memcpy(&cnt, fs + 36, 4);
        printf("filesec length %u magic ok %d acl %s\n", (unsigned)ar->attr_length, mg == 0x012cc16d,
            cnt == 0xffffffffu ? "none" : "some");
        r = setattrlist(b, &al, buf + 4, len - 4, 0);
        printf("set: %d errno %d\n", r, r ? errno : 0);
    }
    {
        struct stat st;
        stat(b, &st);
        printf("mode %o\n", st.st_mode & 07777);
    }
    unlink(a);
    unlink(b);
    return 0;
}
