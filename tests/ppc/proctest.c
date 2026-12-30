/* proctest: fork, wait, exec, posix_spawn, system, popen - a PowerPC program starting other programs.
   Build (10.6): gcc -arch ppc -o proctest proctest.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;

int main(int argc, char **argv) {
    pid_t p;
    int st = 0;
    char buf[256];
    if (argc > 1 && !strcmp(argv[1], "child")) {
        printf("child: argc %d arg2 %s\n", argc, argc > 2 ? argv[2] : "-");
        return 7;
    }
    fflush(stdout);
    p = fork();
    if (p == 0) _exit(3);
    waitpid(p, &st, 0);
    printf("fork: child exited %d (%s)\n", WEXITSTATUS(st), p > 0 ? "pid ok" : "no pid");
    fflush(stdout);
    p = fork();
    if (p == 0) {
        char *a[] = {argv[0], "child", "via-exec", 0};
        execv(argv[0], a);
        _exit(99);
    }
    waitpid(p, &st, 0);
    printf("fork+exec self: exit %d\n", WEXITSTATUS(st));
    fflush(stdout);
    {
        char *a[] = {argv[0], "child", "via-spawn", 0};
        int e = posix_spawn(&p, argv[0], 0, 0, a, environ);
        waitpid(p, &st, 0);
        printf("posix_spawn self: err %d exit %d\n", e, WEXITSTATUS(st));
    }
    fflush(stdout);
    {
        posix_spawn_file_actions_t fa;
        int pf[2];
        char *a[] = {"/bin/echo", "spawned-echo", 0};
        ssize_t n;
        pipe(pf);
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, pf[1], 1);
        posix_spawn_file_actions_addclose(&fa, pf[0]);
        int e = posix_spawn(&p, "/bin/echo", &fa, 0, a, environ);
        close(pf[1]);
        n = read(pf[0], buf, sizeof buf - 1);
        buf[n > 0 ? n : 0] = 0;
        waitpid(p, &st, 0);
        printf(
            "posix_spawn /bin/echo into a pipe: err %d exit %d output \"%s\"\n", e, WEXITSTATUS(st), strtok(buf, "\n"));
    }
    fflush(stdout);
    st = system("exit 5");
    printf("system: %d\n", WEXITSTATUS(st));
    {
        FILE *f = popen("echo popen-ok", "r");
        buf[0] = 0;
        if (f) {
            fgets(buf, sizeof buf, f);
            pclose(f);
        }
        printf("popen: %s", buf[0] ? buf : "(nothing)\n");
    }
    return 0;
}
