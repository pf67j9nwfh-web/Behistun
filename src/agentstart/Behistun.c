/* native/Behistun PROGRAM ARGS: what launchd starts for each of Behistun's helper agents; it becomes PROGRAM.
   macOS says "can run in the background" for an agent it takes for new: one whose file or program changed, unless
   the program has the same code signature. PROGRAM (ppcx, the behistun script) changes in every release, this one
   doesn't. DON'T REBUILD bin/Behistun: a build that differs in one byte brings back a notification per agent. */
#include <unistd.h>
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc < 2) return 64;
    execv(argv[1], argv + 1);
    perror(argv[1]);
    return 126;
}
