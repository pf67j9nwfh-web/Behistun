/* dtdb: the desktop database of every volume, as Word 2008 asks for it (Leopard's coreservicesd blocked itself).
   gcc -arch ppc -o dtdb dtdb.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    ItemCount i;
    int n = 0, answered = 0;
    for (i = 1; i < 64; i++) {
        FSVolumeRefNum v;
        HFSUniStr255 nm;
        DTPBRec p;
        OSErr e;
        if (FSGetVolumeInfo(0, i, &v, 0, 0, &nm, 0)) break;
        n++;
        memset(&p, 0, sizeof p);
        p.ioVRefNum = v;
        e = PBDTGetPath(&p);
        fprintf(stderr, "volume %d: PBDTGetPath %d, reference %d\n", v, e, p.ioDTRefNum);
        answered++;
        if (!e) {
            Str255 s = "";
            p.ioNamePtr = s;
            p.ioIndex = 0;
            p.ioFileCreator = 'ttxt';
            e = PBDTGetAPPLSync(&p);
            fprintf(stderr, "  application for ttxt: %d\n", e);
        }
    }
    printf("every volume answered: %s\n", n && n == answered ? "yes" : "no");
    return 0;
}
