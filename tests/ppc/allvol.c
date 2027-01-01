/* Every mounted file system (getfsstat) as CS4's Setup asks: root FSRef, volume, GetVolParms, name by vRefNum.
   A local volume without a name ends its list of drives ("Preparing to Install..." for ever). */
#include <CoreServices/CoreServices.h>
#include <sys/param.h>
#include <sys/ucred.h>
#include <sys/mount.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    static struct statfs m[64];
    int n = getfsstat(m, sizeof m, MNT_NOWAIT), i, bad = 0;
    for (i = 0; i < n; i++) {
        FSRef r; FSCatalogInfo ci; HParamBlockRec pb; GetVolParmsInfoBuffer b; HFSUniStr255 nm; FSVolumeInfo vi;
        OSStatus e = FSPathMakeRef((UInt8 *)m[i].f_mntonname, &r, NULL), e2 = 0, e3 = 0, e4 = 0, e5 = 0;
        int local = 0;
        memset(&b, 0, sizeof b); nm.length = 0; ci.volume = 0;
        if (!e) {
            e2 = FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, 0, 0, 0);
            memset(&pb, 0, sizeof pb);
            pb.ioParam.ioVRefNum = ci.volume; pb.ioParam.ioBuffer = (Ptr)&b; pb.ioParam.ioReqCount = sizeof b;
            e3 = PBHGetVolParmsSync(&pb);
            local = !e3 && b.vMServerAdr == 0;
            e4 = FSGetVolumeInfo(ci.volume, 0, 0, 0, 0, &nm, 0);
            e5 = FSGetVolumeInfo(ci.volume, 0, 0, kFSVolInfoFlags, &vi, 0, 0);
            if (local && (e4 || e5)) bad++;
        }
        printf("%-42.42s %-7s ref %d cat %d vol %d parms %d v%d attr %08lx srv %ld name %d(%d) info %d\n", m[i].f_mntonname,
               m[i].f_fstypename, (int)e, (int)e2, ci.volume, (int)e3, b.vMVersion, (long)b.vMAttrib, (long)b.vMServerAdr,
               (int)e4, nm.length, (int)e5);
    }
    printf("local without a name: %d\n%s\n", bad, bad ? "FAIL" : "PASS");
    return bad != 0;
}
