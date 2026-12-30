// tlist PID: the threads of a process with run state and suspend count (needs root)
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    task_t t;
    thread_act_array_t th;
    mach_msg_type_number_t n;
    kern_return_t kr = task_for_pid(mach_task_self(), atoi(argv[1]), &t);
    if (kr) {
        printf("task_for_pid: %d\n", kr);
        return 1;
    }
    if (task_threads(t, &th, &n)) {
        printf("task_threads failed\n");
        return 1;
    }
    for (unsigned i = 0; i < n; i++) {
        thread_basic_info_data_t bi;
        mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
        thread_identifier_info_data_t ii;
        mach_msg_type_number_t ic = THREAD_IDENTIFIER_INFO_COUNT;
        thread_info(th[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &c);
        thread_info(th[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &ic);
        printf("tid %llu run_state %d suspend %d user %d.%06d\n", ii.thread_id, bi.run_state, bi.suspend_count,
            bi.user_time.seconds, bi.user_time.microseconds);
    }
    return 0;
}
