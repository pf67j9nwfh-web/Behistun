/* vols.c - the File Manager's volume list (ppcx test) */
#include <CoreServices/CoreServices.h>
#include <stdio.h>

int main(void) {
    ItemCount i;
    HFSUniStr255 nm;
    FSVolumeRefNum v;
    OSErr e;
    for (i = 1; i < 64; i++) {
        char b[256] = "";
        CFStringRef s;
        e = FSGetVolumeInfo(kFSInvalidVolumeRefNum, i, &v, kFSVolInfoNone, NULL, &nm, NULL);
        if (e) break;
        s = CFStringCreateWithCharacters(NULL, nm.unicode, nm.length);
        CFStringGetCString(s, b, sizeof b, kCFStringEncodingUTF8);
        CFRelease(s);
        printf("%d: vref %d %s\n", (int)i, (int)v, b);
    }
    printf("%d volume(s)\n", (int)i - 1);
    return 0;
}
