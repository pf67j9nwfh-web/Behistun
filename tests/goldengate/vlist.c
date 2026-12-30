/* vlist [secs]: once a second, the File Manager's volume list (FSGetVolumeInfo by index), printed when it changes */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void list(char *out, size_t n) {
    ItemCount i;
    out[0] = 0;
    for (i = 1; i < 64; i++) {
        FSVolumeRefNum vr;
        HFSUniStr255 nm;
        FSRef root;
        char name[256] = "", path[1024] = "";
        OSErr e = FSGetVolumeInfo(kFSInvalidVolumeRefNum, i, &vr, kFSVolInfoNone, NULL, &nm, &root);
        if (e) break;
        {
            CFStringRef s = CFStringCreateWithCharacters(NULL, nm.unicode, nm.length);
            if (s) {
                CFStringGetCString(s, name, sizeof name, kCFStringEncodingUTF8);
                CFRelease(s);
            }
        }
        FSRefMakePath(&root, (UInt8 *)path, sizeof path);
        if (!strncmp(path, "/Volumes/BhT", 12) || !strncmp(path, "/Volumes/Hex", 12)) {
            char t[1400];
            snprintf(t, sizeof t, " [%s %s]", name, path);
            strncat(out, t, n - strlen(out) - 1);
        }
    }
}

int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 20, k;
    char prev[4096] = "?", cur[4096];
    for (k = 0; k < secs; k++) {
        list(cur, sizeof cur);
        if (strcmp(cur, prev)) {
            printf("t%d:%s\n", k, cur[0] ? cur : " (none)");
            fflush(stdout);
            strcpy(prev, cur);
        }
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
    }
    return 0;
}
