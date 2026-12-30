/* shscript: a PowerPC program running shell commands and a #!/bin/sh script, as Wireshark's launcher
   (ScriptExec) does. Snow Leopard: sw_vers says 10.6.8 to them; a PowerPC tool the script runs works. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

int main(int argc, char **argv) {
    char buf[256];
    FILE *f;
    int st;
    pid_t p;
    if (argc > 1 && !strcmp(argv[1], "child")) {
        printf("ppc child ran\n");
        return 3;
    }
    f = popen("/usr/bin/sw_vers -productVersion", "r");
    buf[0] = 0;
    if (f) {
        fgets(buf, sizeof buf, f);
        pclose(f);
    }
    printf("popen sw_vers: %s", buf[0] ? buf : "(nothing)\n");
    f = popen("sw_vers | grep ProductVersion | cut -f2 -d'.'", "r");
    buf[0] = 0;
    if (f) {
        fgets(buf, sizeof buf, f);
        pclose(f);
    }
    printf("minor (Wireshark's test): %s", buf[0] ? buf : "(nothing)\n");
    /* a #!/bin/sh script, executed directly (fork + execv), that prints sw_vers and runs this PowerPC program */
    snprintf(buf, sizeof buf, "/tmp/shscript-%d.sh", (int)getpid());
    f = fopen(buf, "w");
    fprintf(f,
        "#!/bin/sh\necho \"script sw_vers: $(sw_vers -productVersion)\"\n\"%s\" child\necho \"script: child exit $?\"\nexit 4\n",
        argv[0]);
    fclose(f);
    chmod(buf, 0755);
    fflush(stdout);
    p = fork();
    if (p == 0) {
        char *a[] = {buf, 0};
        execv(buf, a);
        _exit(99);
    }
    waitpid(p, &st, 0);
    printf("script exit %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    unlink(buf);
    return 0;
}
