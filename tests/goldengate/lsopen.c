/* lsopen PATH: LSOpenCFURLRef on a path (what an updater does with its own package) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    CFURLRef u;
    OSStatus e;
    if (argc < 2) return 2;
    u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1], (CFIndex)strlen(argv[1]), true);
    e = LSOpenCFURLRef(u, NULL);
    printf("LSOpenCFURLRef %d\n", (int)e);
    return 0;
}
