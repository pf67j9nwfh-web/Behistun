/* vinfo.c - volume enumeration by index (PBHGetVInfo, PBXGetVolInfo) and device type (ppcx test) */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void) {
    short i;
    OSErr e;
    for (i = 1; i <= 8; i++) {
        HParamBlockRec pb;
        Str255 nm;
        XVolumeParam xp;
        memset(&pb, 0, sizeof pb);
        nm[0] = 0;
        pb.volumeParam.ioNamePtr = nm;
        pb.volumeParam.ioVolIndex = i;
        e = PBHGetVInfoSync(&pb);
        if (e) {
            printf("PBHGetVInfo %d: %d\n", i, (int)e);
            break;
        }
        memset(&xp, 0, sizeof xp);
        xp.ioVolIndex = i;
        {
            Str255 n2;
            n2[0] = 0;
            xp.ioNamePtr = n2;
            OSErr e2 = PBXGetVolInfoSync(&xp);
            printf("PBHGetVInfo %d: vref %d \"%.*s\" index back %d | PBXGetVolInfo %d vref %d \"%.*s\" blocks %s\n", i,
                pb.volumeParam.ioVRefNum, nm[0], nm + 1, pb.volumeParam.ioVolIndex, (int)e2, xp.ioVRefNum, n2[0],
                n2 + 1, xp.ioVTotalBytes > 0 ? "yes" : "no");
        }
    }
    return 0;
}
