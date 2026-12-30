/* fontact.c: activate the fonts of a folder (default /Library/Fonts) in the global context with
   ATSFontActivateFromFileReference, then stay SECS seconds (default 0). An experiment for the
   translated font registry, which leaves /Library/Fonts out of its database.
   gcc -arch ppc -o fontact fontact.c -framework ApplicationServices      (fontact [DIR [SECS]]) */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/Library/Fonts";
    FSRef r;
    ATSFontContainerRef c = 0;
    OSStatus e;
    if ((e = FSPathMakeRef((const UInt8 *)dir, &r, 0))) {
        printf("FSPathMakeRef %s: %d\n", dir, (int)e);
        return 1;
    }
    e = ATSFontActivateFromFileReference(
        &r, kATSFontContextGlobal, kATSFontFormatUnspecified, 0, kATSOptionFlagsProcessSubdirectories, &c);
    printf("activate %s: %d (container %#lx)\n", dir, (int)e, (unsigned long)c);
    if (argc > 2) sleep(atoi(argv[2]));
    return e != 0;
}
