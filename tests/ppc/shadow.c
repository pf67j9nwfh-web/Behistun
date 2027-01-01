/* A file of /Library/Application Support that both this Mac and Behistun's own system copy have: after a program
   deletes, renames or replaces it, the other copy must not come to light (CS4's Setup could not replace a file).
   Build: gcc -arch ppc -o shadow shadow.c; run: shadow FOLDER, where FOLDER/a, FOLDER/b and FOLDER/c are in both;
   the Mac's hold "new", the copy's "old"; prints PASS or FAIL. (Prepare them with this Mac's own tools.) */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char p[4][1100];

static int is(const char *f, const char *t) {
    char b[9] = {0};
    int fd = open(f, O_RDONLY);
    if (fd < 0) return 0;
    read(fd, b, 8);
    close(fd);
    return !strncmp(b, t, strlen(t));
}

int main(int n, char **v) {
    struct stat st;
    int i, fd, ok = 1;
    if (n < 2) return 2;
    for (i = 0; i < 4; i++) snprintf(p[i], sizeof p[i], "%s/%c", v[1], 'a' + i);
#define T(x) do { int r = (x) != 0; printf("%s: %s\n", r ? "ok " : "BAD", #x); ok &= r; } while (0)
    T(!unlink(p[0]) && stat(p[0], &st));                                /* delete */
    T((fd = open(p[0], O_CREAT | O_EXCL | O_WRONLY, 0644)) >= 0);       /* and write anew */
    if (fd >= 0) write(fd, "abc", 3), close(fd);
    T(!rename(p[1], p[3]) && stat(p[1], &st) && is(p[3], "new"));       /* move aside */
    T(!rename(p[0], p[2]) && is(p[2], "abc"));                          /* replace */
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
