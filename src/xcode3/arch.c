/* arch for Xcode 3 in the 32-bit PowerPC subsystem: "ppc", or a program run with one architecture (the PowerPC one
   here). PowerPC code and not a script: gdb starts programs with it and counts the program starts it sees. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int c, char **v) {
    int i = 1;
    if (c < 2) {
        puts("ppc");
        return 0;
    }
    while (i < c && v[i][0] == '-') i += !strcmp(v[i], "-arch") ? 2 : 1;
    if (i >= c) {
        fprintf(stderr, "usage: arch [-arch name | -name] program [arguments]\n");
        return 1;
    }
    execvp(v[i], v + i);
    fprintf(stderr, "arch: ");
    perror(v[i]);
    return 1;
}
