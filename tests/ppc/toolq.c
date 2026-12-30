/* toolq: a PowerPC program running this Mac's command-line tools, as installers and StuffIt do - hdiutil (create,
   attach, detach a disk image), ditto, tar, gzip, sw_vers' product name, plutil, and a shell pipeline; exit codes
   and short results. gcc -arch ppc -O1 -o toolq toolq.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

static void run(const char *what, const char *cmd) {
    FILE *p = popen(cmd, "r");
    char buf[256] = "";
    int st;
    if (p) {
        if (!fgets(buf, sizeof buf, p)) buf[0] = 0;
        while (fgetc(p) != EOF);
        st = pclose(p);
    } else
        st = -1;
    buf[strcspn(buf, "\n")] = 0;
    printf("%-10s exit %d '%s'\n", what, WIFEXITED(st) ? WEXITSTATUS(st) : -1, buf);
}

int main(void) {
    system(
        "rm -rf /tmp/toolq.d /tmp/toolq.dmg /tmp/toolq.tgz; mkdir -p /tmp/toolq.d/sub; echo hello > /tmp/toolq.d/sub/a.txt");
    run("hdiutil",
        "/usr/bin/hdiutil create -quiet -srcfolder /tmp/toolq.d -volname TOOLQ /tmp/toolq.dmg 2>/dev/null; echo $?");
    run("attach",
        "/usr/bin/hdiutil attach -quiet -nobrowse -mountpoint /tmp/toolq.mnt /tmp/toolq.dmg 2>/dev/null; cat /tmp/toolq.mnt/sub/a.txt");
    run("detach", "/usr/bin/hdiutil detach -quiet /tmp/toolq.mnt 2>/dev/null; echo $?");
    run("ditto", "/usr/bin/ditto /tmp/toolq.d /tmp/toolq.d2 && cat /tmp/toolq.d2/sub/a.txt");
    run("tar+gzip", "cd /tmp && /usr/bin/tar czf toolq.tgz toolq.d && /usr/bin/tar tzf toolq.tgz | grep -c a.txt");
    run("plutil",
        "printf '<plist><dict><key>k</key><string>v</string></dict></plist>' > /tmp/toolq.plist; /usr/bin/plutil -lint /tmp/toolq.plist | sed 's/.*: //'");
    run("pipeline", "printf 'b\\na\\nc\\n' | sort | head -1");
    run("sw_vers", "/usr/bin/sw_vers -productName");
    system("rm -rf /tmp/toolq.d /tmp/toolq.d2 /tmp/toolq.dmg /tmp/toolq.tgz /tmp/toolq.plist");
    return 0;
}
