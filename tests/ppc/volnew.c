/* A folder made with the File Manager (FSCreateDirectoryUnicode, by the parent's id) in a folder that both this Mac
   and Behistun's own system copy have, such as /Library/Application Support, must be this Mac's: CS2's installer made
   Adobe's folder in the 32-bit subsystem, where the 64-bit one does not see it.
   Build: gcc -arch ppc -o volnew volnew.c -framework Carbon; run: volnew ROOT FOLDER (ROOT: the subsystem's folder,
   such as /Library/Behistun; FOLDER is writable and in both); prints PASS or FAIL. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int n, char **v) {
    char name[64], a[1100], b[1100], c[1100];
    UniChar u[64];
    FSRef par, dir, sub;
    struct stat st;
    int i, l, ok;
    if (n < 3) return 2;
    l = snprintf(name, sizeof name, "volnew.%d", (int)getpid());
    for (i = 0; i < l; i++) u[i] = name[i];
    snprintf(a, sizeof a, "%s/%s", v[2], name);
    snprintf(b, sizeof b, "%s%s/%s", v[1], v[2], name);
    ok = !FSPathMakeRef((UInt8 *)v[2], &par, 0) && !FSCreateDirectoryUnicode(&par, l, u, 0, 0, &dir, 0, 0);
    printf("made: %s\n", ok ? "yes" : "no");
    printf("seen: %s\n", !stat(a, &st) ? "yes" : "no");
    printf("in the subsystem's copy: %s\n", !stat(b, &st) ? "yes" : "no");
    ok = ok && !stat(a, &st) && stat(b, &st);
    ok = ok && !FSCreateDirectoryUnicode(&dir, l, u, 0, 0, &sub, 0, 0); /* and in the new folder */
    snprintf(c, sizeof c, "%s/%s", a, name);
    ok = ok && !stat(c, &st) && !FSDeleteObject(&sub) && !FSDeleteObject(&dir) && stat(a, &st);
    rmdir(c);
    rmdir(a);
    rmdir(b);
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
