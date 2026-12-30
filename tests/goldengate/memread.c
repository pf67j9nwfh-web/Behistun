// memread PID ADDR WORDS: big-endian words of another process's memory (needs root)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    task_t t;
    unsigned char b[4096];
    mach_vm_size_t got = 0;
    unsigned long long a = strtoull(argv[2], 0, 16);
    int n = atoi(argv[3]);
    if (task_for_pid(mach_task_self(), atoi(argv[1]), &t)) {
        printf("task_for_pid failed\n");
        return 1;
    }
    if (mach_vm_read_overwrite(t, a, n * 4, (mach_vm_address_t)b, &got)) {
        printf("read failed\n");
        return 1;
    }
    for (int i = 0; i < n; i++)
        printf("%08llx: %02x%02x%02x%02x\n", a + 4 * i, b[4 * i], b[4 * i + 1], b[4 * i + 2], b[4 * i + 3]);
    return 0;
}
