/* sysctl kern.proc: this process and its parent, by pid and in the list; a buffer that is too small */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/sysctl.h>

int main(void) {
    struct kinfo_proc k, *a;
    size_t l = sizeof k, n, i;
    int me = getpid(), mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, me}, r, found = 0;
    r = sysctl(mib, 4, &k, &l, 0, 0);
    printf("me: %d, %lu of %lu, pid %d parent %d uid %d %d start %d login %d\n", r, (unsigned long)l,
        (unsigned long)sizeof k, k.kp_proc.p_pid == me, k.kp_eproc.e_ppid == getppid(),
        k.kp_eproc.e_ucred.cr_uid == geteuid(), k.kp_eproc.e_pcred.p_ruid == getuid(),
        labs(time(0) - k.kp_proc.p_starttime.tv_sec) < 60, k.kp_eproc.e_pgid == getpgrp());
    mib[3] = 1;
    l = sizeof k;
    r = sysctl(mib, 4, &k, &l, 0, 0);
    printf("1: %d %lu '%s' uid %d\n", r, (unsigned long)l, k.kp_proc.p_comm, (int)k.kp_eproc.e_ucred.cr_uid);
    mib[3] = 99999;
    l = sizeof k;
    r = sysctl(mib, 4, &k, &l, 0, 0);
    printf("none: %d %lu\n", r, (unsigned long)l);
    mib[2] = KERN_PROC_ALL;
    mib[3] = 0;
    r = sysctl(mib, 4, 0, &l, 0, 0);
    printf("size: %d %d\n", r, l % sizeof k == 0 && l > 20 * sizeof k);
    a = malloc(l);
    r = sysctl(mib, 4, a, &l, 0, 0);
    n = l / sizeof k;
    for (i = 0; i < n; i++)
        if (a[i].kp_proc.p_pid == me) found++;
    printf("all: %d %d found %d\n", r, l % sizeof k == 0, found);
    l = sizeof k;
    r = sysctl(mib, 4, a, &l, 0, 0);
    printf("small: %d %s %lu\n", r, r ? strerror(errno) : "", (unsigned long)l);
    return 0;
}
