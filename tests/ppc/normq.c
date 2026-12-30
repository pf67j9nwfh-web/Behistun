/* normq: Unicode file names - a name created precomposed (NFC) and one decomposed (NFD): what readdir, getattrlist
   and FSGetCatalogInfo give back, whether either spelling opens the other, and a case-insensitive open.
   gcc -arch ppc -o normq normq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static void hex(const char *s) {
    for (; *s; s++) printf("%02x", (unsigned char)*s);
}

int main(void) {
    char dir[128], p[256];
    DIR *d;
    struct dirent *e;
    int fd;
    snprintf(dir, sizeof dir, "/tmp/normq.%d", (int)getpid());
    mkdir(dir, 0755);
    /* NFC */
    snprintf(p, sizeof p, "%s/caf\xc3\xa9.txt", dir);
    fd = open(p, O_CREAT | O_WRONLY, 0644);
    close(fd);
    /* NFD */
    snprintf(p, sizeof p, "%s/nai\xcc\x88ve.txt", dir);
    fd = open(p, O_CREAT | O_WRONLY, 0644);
    close(fd);
    d = opendir(dir);
    while ((e = readdir(d)))
        if (e->d_name[0] != '.') {
            printf("readdir ");
            hex(e->d_name);
            printf(" namlen %d\n", e->d_namlen);
        }
    closedir(d);
    snprintf(p, sizeof p, "%s/cafe\xcc\x81.txt", dir);
    printf("open NFD spelling of NFC file %d\n", (fd = open(p, O_RDONLY)) >= 0);
    if (fd >= 0) close(fd);
    snprintf(p, sizeof p, "%s/na\xc3\xafve.txt", dir);
    printf("open NFC spelling of NFD file %d\n", (fd = open(p, O_RDONLY)) >= 0);
    if (fd >= 0) close(fd);
    snprintf(p, sizeof p, "%s/CAF\xc3\x89.TXT", dir);
    printf("open upper case %d\n", (fd = open(p, O_RDONLY)) >= 0);
    if (fd >= 0) close(fd);
    {
        FSRef r;
        HFSUniStr255 n;
        snprintf(p, sizeof p, "%s/caf\xc3\xa9.txt", dir);
        if (!FSPathMakeRef((UInt8 *)p, &r, 0) && !FSGetCatalogInfo(&r, kFSCatInfoNone, 0, &n, 0, 0)) {
            int i;
            printf("FSGetCatalogInfo name length %d units", n.length);
            for (i = 0; i < n.length; i++) printf(" %04x", n.unicode[i]);
            printf("\n");
        }
        {
            UInt8 out[256];
            if (!FSRefMakePath(&r, out, sizeof out)) {
                printf("FSRefMakePath tail ");
                hex(strrchr((char *)out, '/') + 1);
                printf("\n");
            }
        }
    }
    {
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)p, strlen(p), false);
        CFStringRef s = CFURLCopyLastPathComponent(u);
        printf("CFURL last component length %ld\n", (long)CFStringGetLength(s));
    }
    d = opendir(dir);
    while ((e = readdir(d)))
        if (e->d_name[0] != '.') {
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            unlink(p);
        }
    closedir(d);
    rmdir(dir);
    return 0;
}
