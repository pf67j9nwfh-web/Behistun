/* sysq: whether common system queries answer (Gestalt selectors, Mach host info, a few sysctls by number):
   one line each, "ok" or the error, and whether the value is set (values differ by Mac).
   gcc -arch ppc -o sysq sysq.c -framework CoreServices */
#include <CoreServices/CoreServices.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <stdio.h>

int main(void) {
    static const OSType sel[] = {'sysv', 'sys1', 'sys2', 'sys3', 'cput', 'cpuf', 'ram ', 'lram', 'pclk', 'bclk', 'pgsz',
        'mach', 'proc', 'ppcf', 'vers', 'qtim', 'cpuc', 'nsr ', 'sysa', 'fpu ', 'mmu ', 'atkv', 'qd  ', 'dsys', 'appr',
        'thds', 'tmgr', 'ostt', 'ldsp', 0};
    int i;
    host_basic_info_data_t hb;
    mach_msg_type_number_t n = HOST_BASIC_INFO_COUNT;
    vm_statistics_data_t vs;
    natural_t np;
    processor_info_array_t pa;
    mach_msg_type_number_t pc;
    host_sched_info_data_t hs;
    for (i = 0; sel[i]; i++) {
        SInt32 v = 0;
        OSErr e = Gestalt(sel[i], &v);
        printf("gestalt %c%c%c%c %s%s\n", (char)(sel[i] >> 24), (char)(sel[i] >> 16), (char)(sel[i] >> 8), (char)sel[i],
            e ? "error " : "ok", e ? (e == gestaltUndefSelectorErr ? "undefined" : "other") : (v ? " set" : " zero"));
    }
    printf("host_info basic %s\n", host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&hb, &n)
                                       ? "error"
                                       : (hb.max_cpus > 0 && hb.memory_size > 0 ? "ok set" : "ok zero"));
    n = HOST_SCHED_INFO_COUNT;
    printf("host_info sched %s\n", host_info(mach_host_self(), HOST_SCHED_INFO, (host_info_t)&hs, &n) ? "error" : "ok");
    n = HOST_VM_INFO_COUNT;
    printf("host_statistics vm %s\n", host_statistics(mach_host_self(), HOST_VM_INFO, (host_info_t)&vs, &n)
                                          ? "error"
                                          : (vs.free_count ? "ok set" : "ok zero"));
    printf("host_processor_info %s\n", host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &np, &pa, &pc)
                                           ? "error"
                                           : (np > 0 ? "ok set" : "ok zero"));
    {
        static const int mibs[][2] = {{CTL_HW, HW_MACHINE}, {CTL_HW, HW_MODEL}, {CTL_HW, HW_NCPU},
            {CTL_HW, HW_BYTEORDER}, {CTL_HW, HW_PHYSMEM}, {CTL_HW, HW_USERMEM}, {CTL_HW, HW_PAGESIZE},
            {CTL_HW, HW_EPOCH}, {CTL_HW, HW_FLOATINGPT}, {CTL_HW, HW_MACHINE_ARCH}, {CTL_HW, HW_VECTORUNIT},
            {CTL_HW, HW_BUS_FREQ}, {CTL_HW, HW_CPU_FREQ}, {CTL_HW, HW_CACHELINE}, {CTL_HW, HW_L1ICACHESIZE},
            {CTL_HW, HW_L1DCACHESIZE}, {CTL_HW, HW_L2SETTINGS}, {CTL_HW, HW_L2CACHESIZE}, {CTL_HW, HW_TB_FREQ},
            {CTL_HW, HW_MEMSIZE}, {CTL_HW, HW_AVAILCPU}, {CTL_KERN, KERN_OSTYPE}, {CTL_KERN, KERN_OSRELEASE},
            {CTL_KERN, KERN_OSREV}, {CTL_KERN, KERN_VERSION}, {CTL_KERN, KERN_MAXVNODES}, {CTL_KERN, KERN_MAXPROC},
            {CTL_KERN, KERN_MAXFILES}, {CTL_KERN, KERN_ARGMAX}, {CTL_KERN, KERN_HOSTNAME}, {CTL_KERN, KERN_CLOCKRATE},
            {CTL_KERN, KERN_BOOTTIME}, {CTL_KERN, KERN_NGROUPS}, {CTL_KERN, KERN_OSRELDATE}, {CTL_KERN, KERN_SAFEBOOT},
            {CTL_KERN, KERN_USRSTACK32}, {-1, -1}};
        for (i = 0; mibs[i][0] >= 0; i++) {
            char buf[512];
            size_t len = sizeof buf;
            int r = sysctl((int *)mibs[i], 2, buf, &len, 0, 0);
            printf("sysctl %d.%d %s len %d\n", mibs[i][0], mibs[i][1], r ? "error" : "ok", r ? 0 : (int)len);
        }
    }
    return 0;
}
