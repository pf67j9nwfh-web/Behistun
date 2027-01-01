/* A file in /Library that this user may read but not write: opening it for writing is refused, and it is still read.
   (Behistun gave a new, empty file instead: Adobe CS4's apps found no serial number.) A new file there still works or
   is refused, but never hides the one that is there.
   Build: gcc -arch ppc -o libro libro.c; run: libro FILE (such a file, not empty); prints PASS or FAIL. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(int n, char **v) {
    char b[1];
    int w, e, r;
    if (n < 2) return 2;
    w = open(v[1], O_RDWR | O_CREAT, 0644);
    e = errno;
    r = open(v[1], O_RDONLY);
    r = w < 0 && e == EACCES && r >= 0 && read(r, b, 1) == 1;
    puts(r ? "PASS" : "FAIL");
    return !r;
}
