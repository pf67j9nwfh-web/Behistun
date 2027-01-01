/* A folder of /Library/Application Support that only Behistun's own system copy has: the program sees it, so it can
   make, rename and delete in it. (Adobe CS4's Setup failed there.)
   Build: gcc -arch ppc -o rootonly rootonly.c; run: rootonly FOLDER (writable); prints PASS or FAIL. */
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int n, char **v) {
    char d[1024], a[1100], b[1100];
    struct stat st;
    int fd, ok;
    if (n < 2) return 2;
    snprintf(d, sizeof d, "%s/rootonly.%d", v[1], (int)getpid());
    snprintf(a, sizeof a, "%s/a", d);
    snprintf(b, sizeof b, "%s/b", d);
    ok = !mkdir(d, 0755) && !stat(d, &st) && S_ISDIR(st.st_mode);
    ok = ok && (fd = open(a, O_CREAT | O_WRONLY, 0644)) >= 0 && write(fd, "x", 1) == 1 && !close(fd);
    ok = ok && !rename(a, b) && stat(a, &st) && !stat(b, &st) && st.st_size == 1;
    ok = ok && !unlink(b) && !rmdir(d) && stat(d, &st);
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
