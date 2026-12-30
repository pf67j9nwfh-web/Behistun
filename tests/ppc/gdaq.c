/* gdaq: getdirentriesattr (CarbonCore's bulk catalog reads use it): a directory of 7 entries read in batches of
   3 with names, object types, sizes and modification times; the state and the new-state flag; a second read
   after the end; then FSGetCatalogInfoBulk over the same directory. Facts only. */
#include <CoreServices/CoreServices.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct ent {
    u_int32_t len;
    attrreference_t name;
    fsobj_type_t type;
    off_t size;
} __attribute__((packed));

static int cmp(const void *a, const void *b) {
    return strcmp(*(char **)a, *(char **)b);
}

int main(void) {
    char dir[64], p[128];
    int i, fd;
    snprintf(dir, sizeof dir, "/tmp/gdaq%d", getpid());
    mkdir(dir, 0755);
    for (i = 0; i < 5; i++) {
        snprintf(p, sizeof p, "%s/f%d", dir, i);
        fd = open(p, O_CREAT | O_WRONLY, 0644);
        write(fd, "xxxxxxxxxx", (size_t)i * 2);
        close(fd);
    }
    snprintf(p, sizeof p, "%s/sub", dir);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/é-name", dir);
    close(open(p, O_CREAT | O_WRONLY, 0644));
    struct attrlist al;
    memset(&al, 0, sizeof al);
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.commonattr = ATTR_CMN_NAME | ATTR_CMN_OBJTYPE;
    al.fileattr = ATTR_FILE_DATALENGTH;
    fd = open(dir, O_RDONLY);
    char buf[4096];
    unsigned long count, base, state, total = 0;
    int r, batches = 0, newst = 0;
    char *names[16];
    int nn = 0;
    long sizes = 0;
    int dirs = 0;
    do {
        count = 3;
        r = getdirentriesattr(fd, &al, buf, sizeof buf, &count, &base, &state, 0);
        if (r < 0) {
            perror("getdirentriesattr");
            break;
        }
        batches++;
        total += count;
        char *q = buf;
        unsigned long k;
        for (k = 0; k < count; k++) {
            u_int32_t len = *(u_int32_t *)q;
            attrreference_t *nr = (attrreference_t *)(q + 4);
            fsobj_type_t t = *(fsobj_type_t *)(q + 12);
            names[nn++] = strdup((char *)nr + nr->attr_dataoffset);
            if (t == 2 /* VDIR */)
                dirs++;
            else
                sizes += (long)*(off_t *)(q + 16);
            q += len;
        }
    } while (r == 0 && nn < 16);
    qsort(names, nn, sizeof *names, cmp);
    printf("entries %lu batches %d dirs %d file bytes %ld end %d\n", total, batches, dirs, sizes, r);
    for (i = 0; i < nn; i++) printf("  %s\n", names[i]);
    count = 3;
    r = getdirentriesattr(fd, &al, buf, sizeof buf, &count, &base, &state, 0);
    printf("after end r %d count %lu\n", r, count);
    lseek(fd, 0, SEEK_SET);
    count = 10;
    r = getdirentriesattr(fd, &al, buf, sizeof buf, &count, &base, &state, 0);
    printf("rewound r %d count %lu\n", r, count);
    close(fd);

    FSRef ref;
    FSIterator it;
    ItemCount got = 0, all = 0;
    FSCatalogInfo ci[4];
    HFSUniStr255 nm[4];
    OSErr e;
    FSPathMakeRef((const UInt8 *)dir, &ref, NULL);
    FSOpenIterator(&ref, kFSIterateFlat, &it);
    do {
        e = FSGetCatalogInfoBulk(it, 4, &got, NULL, kFSCatInfoNodeFlags | kFSCatInfoDataSizes, ci, NULL, NULL, nm);
        all += got;
    } while (e == noErr);
    printf("FSGetCatalogInfoBulk total %lu last %d\n", (unsigned long)all, e);
    FSCloseIterator(it);
    for (i = 0; i < nn; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (!strcmp(names[i], "sub"))
            rmdir(p);
        else
            unlink(p);
    }
    rmdir(dir);
    return 0;
}
