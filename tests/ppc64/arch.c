/* Says how it runs: 32 or 64 bit, the system version it sees, its arguments and input (cli.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <CoreServices/CoreServices.h>

int main(int c, char **v) {
    int i;
    char b[256];
    SInt32 s = 0;
    Gestalt(gestaltSystemVersion, &s);
    printf("%d-bit sys %x argv0=%s", (int)sizeof(void *) * 8, (int)s, v[0]);
    for (i = 1; i < c; i++) printf(" [%s]", v[i]);
    printf(
        " tty=%d%d%d E=%s cwd=%s\n", isatty(0), isatty(1), isatty(2), getenv("E") ? getenv("E") : "-", getcwd(b, 256));
    {
        struct winsize w;
        if (!ioctl(1, TIOCGWINSZ, &w)) printf("win %dx%d\n", w.ws_col, w.ws_row);
    }
    if (c > 1 && !strcmp(v[1], "cat")) {
        size_t n;
        while ((n = fread(b, 1, 256, stdin)) > 0) fwrite(b, 1, n, stdout);
    }
    if (c > 1 && !strcmp(v[1], "exit")) return atoi(v[2]);
    if (c > 1 && !strcmp(v[1], "kill")) {
        fflush(stdout);
        kill(getpid(), atoi(v[2]));
        sleep(2);
    }
    if (c > 1 && !strcmp(v[1], "err")) fprintf(stderr, "to stderr\n");
    if (c > 1 && !strcmp(v[1], "run")) {
        fflush(stdout);
        return system(v[2]) >> 8;
    }
    if (c > 1 && !strcmp(v[1], "yes")) {
        for (;;)
            if (puts("y") < 0) break;
    }
    return 0;
}
