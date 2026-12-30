/* quiet PROG ARGS...: runs a test without macOS's "quit unexpectedly" dialog and crash report. Some tests crash, on a
   real Mac too (10.5 lacks calls of 10.6). The process and its children get no handler for the crash exception; the
   exit status stays. cc -O2 -o quiet quiet.c (difftest.sh and ppc64/run.sh do it) */
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <stdio.h>
#include <unistd.h>

int main(int c, char **v) {
    if (c < 2) return 64;
    kern_return_t k = task_set_exception_ports(mach_task_self(), EXC_MASK_CRASH | EXC_MASK_CORPSE_NOTIFY,
        MACH_PORT_NULL, EXCEPTION_DEFAULT, THREAD_STATE_NONE);
    if (k) fprintf(stderr, "quiet: %s\n", mach_error_string(k));
    execvp(v[1], v + 1);
    perror(v[1]);
    return 127;
}
