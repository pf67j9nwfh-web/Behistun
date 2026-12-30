/* csd: talks to coreservicesd (Gestalt, Folder Manager, Launch Services) then idles; "csd once" returns at once */
#include <CoreServices/CoreServices.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    SInt32 v = 0;
    FSRef r;
    CFURLRef u = 0;
    int i;
    Gestalt(gestaltSystemVersion, &v);
    FSFindFolder(kUserDomain, kPreferencesFolderType, false, &r);
    LSFindApplicationForInfo(kLSUnknownCreator, CFSTR("com.apple.TextEdit"), NULL, NULL, &u);
    printf("csd: gestalt %x, app %p\n", (unsigned)v, (void *)u);
    fflush(stdout);
    if (argc > 1 && !strcmp(argv[1], "once")) return 0;
    for (i = 0; i < 600; i++) {
        FSFindFolder(kUserDomain, kCachedDataFolderType, false, &r);
        usleep(10000);
    }
    return 0;
}
