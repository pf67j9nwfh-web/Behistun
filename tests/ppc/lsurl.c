/* lsurl.c - LSOpenCFURLRef of a URL given on the command line (ppcx test) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

int main(int argc, char **argv) {
    CFURLRef u = CFURLCreateWithBytes(NULL, (const UInt8 *)argv[1], strlen(argv[1]), kCFStringEncodingUTF8, NULL);
    CFURLRef app = NULL;
    OSStatus e1 = LSGetApplicationForURL(u, kLSRolesAll, NULL, &app), e;
    char p[1024] = "";
    if (app) CFURLGetFileSystemRepresentation(app, true, (UInt8 *)p, sizeof p);
    printf("LSGetApplicationForURL -> %d %s\n", (int)e1, p);
    e = LSOpenCFURLRef(u, NULL);
    printf("LSOpenCFURLRef(%s) -> %d\n", argv[1], (int)e);
    return 0;
}
