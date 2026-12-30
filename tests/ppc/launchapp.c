/* launchapp.c - LaunchApplication of the app given (ppcx test) */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(int argc, char **argv) {
    FSRef r;
    FSSpec s;
    LaunchParamBlockRec pb;
    OSErr e;
    if (FSPathMakeRef((const UInt8 *)argv[1], &r, NULL) || FSGetCatalogInfo(&r, kFSCatInfoNone, NULL, NULL, &s, NULL)) {
        printf("no such app\n");
        return 1;
    }
    memset(&pb, 0, sizeof pb);
    pb.launchBlockID = extendedBlock;
    pb.launchEPBLength = extendedBlockLen;
    pb.launchControlFlags = launchContinue | launchNoFileFlags;
    pb.launchAppSpec = &s;
    e = LaunchApplication(&pb);
    printf("LaunchApplication -> %d psn %u.%u\n", (int)e, (unsigned)pb.launchProcessSN.highLongOfPSN,
        (unsigned)pb.launchProcessSN.lowLongOfPSN);
    return 0;
}
