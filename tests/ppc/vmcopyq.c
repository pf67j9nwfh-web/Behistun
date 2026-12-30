/* vmcopyq: vm_copy, vm_read_overwrite and vm_write into memory that a memory entry was already made of: the entry must
   see the new contents (10.5's ATS grows its shared glyph cache this way: Pages crashed on Macs with many fonts), later
   writes too, and the source must stay apart. A destination that is not writable is an error, not a crash.
   (.sl.txt: the i386 build on 10.6.8; Rosetta has no vm_write.) */
#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#define N (1024 * 1024)
static vm_address_t mem(int c) {
    vm_address_t a = 0;
    vm_allocate(mach_task_self(), &a, N, VM_FLAGS_ANYWHERE);
    memset((void *)a, c, N);
    return a;
}
static int all(vm_address_t a, int c) {
    int i;
    for (i = 0; i < N; i++)
        if (((unsigned char *)a)[i] != c) return 0;
    return 1;
}
int main(void) {
    int how;
    for (how = 0; how < 3; how++) {
        static const char *const n[] = {"vm_copy", "vm_read_overwrite", "vm_write"};
        vm_address_t src = mem('s'), dst = mem('d'), map = 0;
        memory_object_size_t len = N;
        vm_size_t got = 0;
        mach_port_t e = 0;
        kern_return_t k = mach_make_memory_entry_64(mach_task_self(), &len, dst, VM_PROT_READ | VM_PROT_WRITE, &e, 0);
        printf("%s: entry %d", n[how], k);
        k = how == 0   ? vm_copy(mach_task_self(), src, N, dst)
            : how == 1 ? vm_read_overwrite(mach_task_self(), src, N, dst, &got)
                       : vm_write(mach_task_self(), dst, src, N);
        printf(", copy %d", k);
        k = vm_map(mach_task_self(), &map, N, 0, VM_FLAGS_ANYWHERE, e, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
            VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
        printf(", map %d, copied %d, shared %d", k, all(dst, 's'), !k && all(map, 's'));
        memset((void *)dst, 'x', N);
        printf(", later writes shared %d, source apart %d\n", !k && all(map, 'x'), all(src, 's'));
    }
    {
        vm_address_t src = mem('s'), dst = mem('d');
        kern_return_t k;
        vm_protect(mach_task_self(), dst, N, FALSE, VM_PROT_READ);
        k = vm_copy(mach_task_self(), src, N, dst);
        printf("read-only destination: %d, unchanged %d\n", k, all(dst, 'd'));
    }
    return 0;
}
