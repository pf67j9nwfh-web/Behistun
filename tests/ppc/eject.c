/* eject.c - PowerPC test for Carbon CoreServices volume unmount/eject APIs. */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    FSRef r;
    FSCatalogInfo ci;
    pid_t dis = 0;
    OSStatus e;
    if (argc < 3) {
        fprintf(stderr, "usage: eject unmount|eject /Volumes/X\n");
        return 2;
    }
    alarm(60);
    e = FSPathMakeRef((const UInt8 *)argv[2], &r, NULL);
    if (e) {
        printf("FSPathMakeRef %d\n", (int)e);
        return 1;
    }
    e = FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, NULL, NULL, NULL);
    if (e) {
        printf("FSGetCatalogInfo %d\n", (int)e);
        return 1;
    }
    if (argv[1][0] == 'r') {
        printf("ref ok vol %d\n", (int)ci.volume);
        return 0;
    }
    if (argv[1][0] == 'e')
        e = FSEjectVolumeSync(ci.volume, 0, &dis);
    else
        e = FSUnmountVolumeSync(ci.volume, 0, &dis);
    printf("%s -> %d dissenter %d\n", argv[1], (int)e, (int)dis);
    printf("still there: %s\n", access(argv[2], F_OK) == 0 ? "yes" : "no");
    return 0;
}
