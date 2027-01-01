/* A file without a resource fork, copied fork by fork as Adobe CS4's Setup does (FSIterateForks, FSOpenFork): every
   fork listed must open. Setup deleted its copy of the product data otherwise and rejected every serial number.
   Build: gcc -arch ppc -o nofork nofork.c -framework CoreServices; run: nofork [dir]; prints PASS or FAIL. */
#include <CoreServices/CoreServices.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int main(int n, char **v) {
    char p[1024], q[1100];
    FSRef r;
    CatPositionRec it;
    HFSUniStr255 nm;
    SInt64 sz;
    UInt64 ph;
    OSErr e;
    SInt16 f;
    int fd, bad = 0, k;
    snprintf(p, sizeof p, "%s/nofork.%d", n > 1 ? v[1] : "/tmp", (int)getpid());
    fd = open(p, O_CREAT | O_RDWR, 0644);
    write(fd, "data", 4);
    close(fd);
    if ((e = FSPathMakeRef((UInt8 *)p, &r, 0))) bad = 1;
    it.initialize = 0;
    for (k = 0; !e && k < 5; k++) {
        OSErr o;
        if ((e = FSIterateForks(&r, &it, &nm, &sz, &ph))) break;
        o = FSOpenFork(&r, nm.length, nm.unicode, fsRdPerm, &f);
        printf("fork of %d letters, size %d: open %d\n", nm.length, (int)sz, o);
        if (o) bad = 1;
        else FSCloseFork(f);
    }
    printf("end %d\n", e);
    FSGetResourceForkName(&nm);
    if (!(e = FSOpenFork(&r, nm.length, nm.unicode, fsRdPerm, &f))) FSCloseFork(f);
    snprintf(q, sizeof q, "%s/..namedfork/rsrc", p);
    printf("resource fork, read: %d; ..namedfork/rsrc: %d\n", e, open(q, O_RDONLY) < 0 ? -1 : 0);
    unlink(p);
    puts(bad ? "FAIL" : "PASS");
    return bad;
}
