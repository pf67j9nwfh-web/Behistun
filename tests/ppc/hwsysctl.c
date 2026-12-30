/* hwsysctl: the hardware sysctls PowerPC code asks about, by name and by number: each answer's length and whether it is
 * set (values differ by Mac). QuickTime's H.264 encoder aligns its buffers to HW_CACHELINE. gcc -arch ppc -o hwsysctl
 * hwsysctl.c */
#include <stdio.h>
#include <sys/types.h>
#include <sys/sysctl.h>

static void byname(const char *n) {
    unsigned long long v = 0;
    size_t len = sizeof v;
    int r = sysctlbyname(n, &v, &len, 0, 0);
    if (r) {
        printf("%-22s error\n", n);
        return;
    }
    printf("%-22s len %d %s\n", n, (int)len, (len == 4 ? *(unsigned int *)&v : v) ? "set" : "zero");
}

static void bymib(const char *name, int a, int b) {
    int mib[2] = {a, b};
    unsigned long long v = 0;
    size_t len = sizeof v;
    int r = sysctl(mib, 2, &v, &len, 0, 0);
    if (r) {
        printf("mib %-18s error\n", name);
        return;
    }
    printf("mib %-18s len %d %s\n", name, (int)len, (len == 4 ? *(unsigned int *)&v : v) ? "set" : "zero");
}

int main(void) {
    const char *n[] = {"hw.cachelinesize", "hw.l1dcachesize", "hw.l1icachesize", "hw.l2cachesize", "hw.l3cachesize",
        "hw.cpusubtype", "hw.cputype", "hw.activecpu", "hw.ncpu", "hw.vectorunit", "hw.optional.altivec", "hw.pagesize",
        "hw.cpufrequency_max", "hw.busfrequency", 0};
    int i;
    for (i = 0; n[i]; i++) byname(n[i]);
    bymib("HW_CACHELINE", CTL_HW, HW_CACHELINE);
    bymib("HW_L1DCACHESIZE", CTL_HW, HW_L1DCACHESIZE);
    bymib("HW_L2CACHESIZE", CTL_HW, HW_L2CACHESIZE);
    bymib("HW_VECTORUNIT", CTL_HW, HW_VECTORUNIT);
    bymib("HW_PAGESIZE", CTL_HW, HW_PAGESIZE);
    bymib("HW_NCPU", CTL_HW, HW_NCPU);
    return 0;
}
