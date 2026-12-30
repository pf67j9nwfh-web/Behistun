/* how much memory a 64-bit program gets, and what it is told */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <CoreServices/CoreServices.h>

int main(void) {
    unsigned long long m = 0;
    size_t l = sizeof m;
    int i;
    void *p;
    vm_statistics_data_t v;
    mach_msg_type_number_t c = HOST_VM_INFO_COUNT;
    SInt32 g = 0;
    host_basic_info_data_t h;
    mach_msg_type_number_t hc = HOST_BASIC_INFO_COUNT;
    vm_address_t a;
    sysctlbyname("hw.memsize", &m, &l, 0, 0);
    fprintf(stderr, "hw.memsize %llu MB\n", m >> 20);
    host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&h, &hc);
    fprintf(stderr, "max_mem %llu MB\n", (unsigned long long)h.max_mem >> 20);
    Gestalt('ramm', &g);
    fprintf(stderr, "Gestalt ramm %d MB\n", g);
    Gestalt('ram ', &g);
    fprintf(stderr, "Gestalt ram %d\n", g);
    host_statistics(mach_host_self(), HOST_VM_INFO, (host_info_t)&v, &c);
    fprintf(stderr, "free pages %u\n", v.free_count);
    p = malloc(5ull << 30);
    fprintf(stderr, "malloc 5 GB: %p\n", p);
    p = mmap(0, 6ull << 30, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    fprintf(stderr, "mmap 6 GB: %p\n", p);
    a = 0;
    i = vm_allocate(mach_task_self(), &a, 5ull << 30, 1);
    fprintf(stderr, "vm_allocate 5 GB: %d\n", i);
    p = calloc(1ull << 20, 5000);
    fprintf(stderr, "calloc 5 GB: %p\n", p);
    p = malloc(3ull << 30);
    fprintf(stderr, "malloc 3 GB: %p\n", p);
    free(p);
    p = malloc(1ull << 31);
    fprintf(stderr, "malloc 2 GB: %p\n", p);
    if (p) {
        ((char *)p)[(1ull << 31) - 1] = 1;
        ((char *)p)[0] = 1;
    }
    free(p);
    for (i = 0; (p = malloc(64 << 20)); i++) memset(p, 1, 4096);
    fprintf(stderr, "64 MB blocks: %d = %d MB\n", i, i * 64);
    for (i = 0; (p = malloc(1 << 20)); i++);
    fprintf(stderr, "then 1 MB blocks: %d\n", i);
    p = malloc(100);
    printf("small ones still work: %s\n", p ? "yes" : "no");
    return 0;
}
