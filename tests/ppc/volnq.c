/* volnq: a volume with a non-ASCII name (an HFS+ disk image "Café Ü 日本") as the File Manager lists it - found by
   index, its name, its vRefNum by FSPathMakeRef, FSMakeFSSpec of "name:" (an HFS path), and FSRefMakePath of its
   root. gcc -arch ppc -O1 -o volnq volnq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    const char *vn = "Caf\xc3\xa9 \xc3\x9c \xe6\x97\xa5\xe6\x9c\xac";
    char cmd[512], mp[256];
    int i, found = 0;
    FSVolumeRefNum want = 0, v;
    snprintf(cmd, sizeof cmd,
        "rm -f /tmp/volnq.dmg; hdiutil create -quiet -size 4m -fs HFS+ -volname '%s' /tmp/volnq.dmg >/dev/null 2>&1 && hdiutil attach -quiet /tmp/volnq.dmg >/dev/null 2>&1",
        vn);
    system(cmd);
    snprintf(mp, sizeof mp, "/Volumes/%s", vn);
    {
        FSRef r;
        FSCatalogInfo ci;
        OSErr e = FSPathMakeRef((const UInt8 *)mp, &r, NULL);
        printf("FSPathMakeRef of the mount point: %d\n", e);
        if (!e) {
            FSGetCatalogInfo(&r, kFSCatInfoVolume, &ci, NULL, NULL, NULL);
            want = ci.volume;
        }
    }
    for (i = 1; i < 30; i++) {
        HFSUniStr255 nm;
        CFStringRef s;
        char n8[128] = "";
        if (FSGetVolumeInfo(kFSInvalidVolumeRefNum, i, &v, kFSVolInfoNone, NULL, &nm, NULL)) break;
        s = CFStringCreateWithCharacters(0, nm.unicode, nm.length);
        CFStringGetCString(s, n8, sizeof n8, kCFStringEncodingUTF8);
        CFRelease(s);
        if (v == want) {
            CFStringRef a = CFStringCreateWithCString(0, n8, kCFStringEncodingUTF8),
                        b = CFStringCreateWithCString(0, vn, kCFStringEncodingUTF8);
            found = 1;
            printf("by index: found, name %s\n",
                CFStringCompare(a, b, kCFCompareNonliteral) == kCFCompareEqualTo ? "equal" : n8);
            CFRelease(a);
            CFRelease(b);
        }
    }
    if (!found) printf("by index: not found\n");
    {
        FSSpec sp;
        Str255 hp;
        CFStringRef s = CFStringCreateWithFormat(0, 0, CFSTR("%s:"), vn);
        OSErr e;
        CFStringGetPascalString(s, hp, sizeof hp, kCFStringEncodingMacRoman);
        CFRelease(s);
        e = FSMakeFSSpec(0, 0, hp, &sp);
        printf("FSMakeFSSpec of \"name:\" (MacRoman can't hold all of it): %s\n", e == noErr && sp.vRefNum == want
                                                                                      ? "this volume"
                                                                                  : e ? "error"
                                                                                      : "another volume");
    }
    {
        FSRef root;
        UInt8 p[512];
        FSVolumeInfo vi;
        OSErr e = FSGetVolumeInfo(want, 0, NULL, kFSVolInfoNone, &vi, NULL, &root);
        if (!e) {
            FSRefMakePath(&root, p, sizeof p);
            printf("root path %s\n", !strcmp((char *)p, mp) ? "is the mount point" : (char *)p);
        } else
            printf("by vRefNum: %d\n", e);
    }
    snprintf(cmd, sizeof cmd, "hdiutil detach -quiet '%s' >/dev/null 2>&1; rm -f /tmp/volnq.dmg", mp);
    system(cmd);
    return 0;
}
