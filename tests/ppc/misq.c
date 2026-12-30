/* misq: assorted system calls and libraries not covered elsewhere: forkpty with a child writing through the
   pty and termios on the master, getcontext/makecontext/swapcontext, lockf, exchangedata, getdirentriesattr,
   chflags (UF_HIDDEN), ACLs (acl_get_file / acl_set_file round trip), syslog/asl_log with no failure, uuid
   against DirectoryService). Facts only. */
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <util.h>
#include <termios.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/attr.h>
#include <sys/acl.h>
#include <syslog.h>
#include <asl.h>
#include <uuid/uuid.h>
#include <pwd.h>
#include <grp.h>
#include <membership.h>
#include <Security/Security.h>

static ucontext_t uc_main, uc_f;
static char stk[65536];
static int got;

static void f(int a, int b) {
    got = a * 10 + b;
    swapcontext(&uc_f, &uc_main);
    got += 1000;
}

int main(void) {
    int m;
    pid_t p;
    char buf[128];
    ssize_t n;
    int st;
    p = forkpty(&m, NULL, NULL, NULL);
    if (p == 0) {
        struct termios t;
        tcgetattr(0, &t);
        printf("child isatty %d echo %d\n", isatty(0), (t.c_lflag & ECHO) != 0);
        fflush(stdout);
        _exit(3);
    }
    printf("forkpty %d\n", p > 0);
    {
        int tot = 0;
        while (tot < (int)sizeof buf - 1 && (n = read(m, buf + tot, sizeof buf - 1 - tot)) > 0) {
            tot += n;
            if (memchr(buf, '\n', tot)) break;
        }
        buf[tot] = 0;
    }
    {
        char *r = strchr(buf, '\r');
        if (r) *r = 0;
    }
    printf("pty read '%s'\n", buf);
    waitpid(p, &st, 0);
    printf("child exit %d\n", WEXITSTATUS(st));
    struct termios t;
    printf("master tcgetattr %d\n", tcgetattr(m, &t) == 0);
    close(m);

    getcontext(&uc_f);
    uc_f.uc_stack.ss_sp = stk;
    uc_f.uc_stack.ss_size = sizeof stk;
    uc_f.uc_link = &uc_main;
    makecontext(&uc_f, (void (*)(void))f, 2, 4, 2);
    swapcontext(&uc_main, &uc_f);
    printf("context got %d\n", got);
    swapcontext(&uc_main, &uc_f);
    printf("context after resume %d\n", got);

    char path[64], path2[64];
    snprintf(path, sizeof path, "/tmp/misq%d.a", getpid());
    snprintf(path2, sizeof path2, "/tmp/misq%d.b", getpid());
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(fd, "AAAA", 4);
    printf("lockf lock %d test %d unlock %d\n", lockf(fd, F_LOCK, 0), lockf(fd, F_TEST, 0), lockf(fd, F_ULOCK, 0));
    close(fd);
    fd = open(path2, O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(fd, "BBBBBB", 6);
    close(fd);
    printf("exchangedata %d\n", exchangedata(path, path2, 0));
    struct stat sa, sb;
    stat(path, &sa);
    stat(path2, &sb);
    printf("after exchange sizes %lld %lld\n", (long long)sa.st_size, (long long)sb.st_size);
    printf("chflags hidden %d\n", chflags(path, UF_HIDDEN));
    stat(path, &sa);
    printf("flags hidden %d\n", (sa.st_flags & UF_HIDDEN) != 0);
    chflags(path, 0);

    acl_t acl = acl_init(1);
    acl_entry_t ent;
    acl_permset_t ps;
    acl_create_entry(&acl, &ent);
    acl_set_tag_type(ent, ACL_EXTENDED_DENY);
    uuid_t uu;
    mbr_uid_to_uuid(getuid(), uu);
    acl_set_qualifier(ent, uu);
    acl_get_permset(ent, &ps);
    acl_add_perm(ps, ACL_DELETE);
    acl_set_permset(ent, ps);
    int sr = acl_set_file(path, ACL_TYPE_EXTENDED, acl);
    acl_t back = acl_get_file(path, ACL_TYPE_EXTENDED);
    acl_entry_t e2;
    acl_tag_t tag = 0;
    acl_permset_t ps2;
    int del = 0;
    if (back && acl_get_entry(back, ACL_FIRST_ENTRY, &e2) == 0) {
        acl_get_tag_type(e2, &tag);
        acl_get_permset(e2, &ps2);
        del = acl_get_perm_np(ps2, ACL_DELETE);
    }
    printf("acl set %d get %d deny %d delete %d\n", sr, back != 0, tag == ACL_EXTENDED_DENY, del);
    printf("unlink with deny-delete ACL %d\n", unlink(path) == 0);
    acl_t empty = acl_init(0);
    acl_set_file(path, ACL_TYPE_EXTENDED, empty);
    printf("unlink after clearing %d\n", unlink(path) == 0);
    unlink(path2);

    openlog("misq", LOG_PID, LOG_USER);
    syslog(LOG_DEBUG, "misq test %d", 1);
    closelog();
    aslclient ac = asl_open("misq", "com.example", 0);
    printf("asl_log %d\n", asl_log(ac, NULL, ASL_LEVEL_DEBUG, "misq %d", 2));
    asl_close(ac);

    uuid_t u1, u2;
    char s1[37];
    uuid_generate(u1);
    uuid_unparse(u1, s1);
    uuid_parse(s1, u2);
    printf("uuid round trip %d length %d version %d\n", uuid_compare(u1, u2) == 0, (int)strlen(s1), (u1[6] >> 4));
    uuid_generate_time(u1);
    printf("uuid time version %d null %d\n", u1[6] >> 4, uuid_is_null(u1));

    struct passwd *pw = getpwuid(getuid());
    printf("getpwuid %d name same %d home %d\n", pw != 0,
        pw && !strcmp(pw->pw_name, getenv("USER") ? getenv("USER") : pw->pw_name), pw && pw->pw_dir[0] == '/');
    struct group *gr = getgrnam("staff");
    printf("getgrnam staff gid %d\n", gr ? (int)gr->gr_gid : -1);
    int member = 0;
    uuid_t gu;
    mbr_gid_to_uuid(20, gu);
    mbr_uid_to_uuid(getuid(), uu);
    mbr_check_membership(uu, gu, &member);
    printf("member of staff %d\n", member);
    gid_t gl[64];
    int ng = 64;
    getgrouplist(pw ? pw->pw_name : "nobody", 20, (int *)gl, &ng);
    printf("grouplist some %d\n", ng > 1);
    struct passwd *root = getpwnam("root");
    printf("root uid %d shell %d\n", root ? (int)root->pw_uid : -1, root && root->pw_shell[0] == '/');
    return 0;
}
