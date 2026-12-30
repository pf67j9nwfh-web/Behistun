/* nfdq: Unicode file names as 10.6 handed them out - a name created precomposed (NFC "café", "Ä") is read back
   decomposed (NFD) on HFS+: readdir, getattrlist's name, FSGetCatalogInfo, CFURL, FSRefMakePath; and lookups
   by either form find the file. gcc -arch ppc -O1 -o nfdq nfdq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/attr.h>

static void hex(const char *what, const unsigned char *s) {
    printf("%s:", what);
    for (; *s; s++) printf(" %02x", *s);
    printf("\n");
}

int main(void) {
    const char *dir = "/tmp/nfdq.d", *nfc = "caf\xc3\xa9 \xc3\x84", *nfd = "cafe\xcc\x81 A\xcc\x88";
    char p[256];
    struct stat st;
    DIR *d;
    struct dirent *e;
    mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/%s", dir, nfc);
    close(open(p, O_CREAT | O_WRONLY, 0644));
    d = opendir(dir);
    while ((e = readdir(d)))
        if (e->d_name[0] != '.') hex("readdir", (unsigned char *)e->d_name);
    closedir(d);
    snprintf(p, sizeof p, "%s/%s", dir, nfd);
    printf("stat by NFD: %d\n", stat(p, &st));
    snprintf(p, sizeof p, "%s/%s", dir, nfc);
    printf("stat by NFC: %d\n", stat(p, &st));
    {
        struct attrlist al;

        struct {
            u_int32_t len;
            attrreference_t r;
            char n[256];
        } ab;

        memset(&al, 0, sizeof al);
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_NAME;
        if (!getattrlist(p, &al, &ab, sizeof ab, 0))
            hex("getattrlist name", (unsigned char *)&ab.r + ab.r.attr_dataoffset);
    }
    {
        FSRef r;
        HFSUniStr255 u;
        UInt8 path[512];
        int i;
        if (!FSPathMakeRef((UInt8 *)p, &r, NULL)) {
            FSGetCatalogInfo(&r, kFSCatInfoNone, NULL, &u, NULL, NULL);
            printf("FSGetCatalogInfo name: %d units:", u.length);
            for (i = 0; i < u.length; i++) printf(" %04x", u.unicode[i]);
            printf("\n");
            FSRefMakePath(&r, path, sizeof path);
            hex("FSRefMakePath", path);
            {
                CFURLRef url = CFURLCreateFromFSRef(NULL, &r);
                CFStringRef nm = CFURLCopyLastPathComponent(url);
                printf("CFURL last component length %ld\n", (long)CFStringGetLength(nm));
                CFRelease(nm);
                CFRelease(url);
            }
        } else
            printf("FSPathMakeRef failed\n");
    }
    unlink(p);
    rmdir(dir);
    return 0;
}
