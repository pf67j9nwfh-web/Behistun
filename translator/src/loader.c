/* loader.c - load a 32-bit PowerPC Mach-O (or the PowerPC slice of a universal file) into guest
   memory, as the kernel does at exec: the program's segments, then its dynamic linker (dyld), and
   the initial stack dyld expects. */
#include "ppcx.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>

#undef CPU_TYPE_POWERPC
#define CPU_TYPE_POWERPC 18
#define LC_SEGMENT 0x1
#define LC_THREAD 0x4
#define LC_UNIXTHREAD 0x5
#define LC_LOAD_DYLINKER 0xe

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

/* the file offset and size of the PowerPC code in path (thin, or a slice of a fat file) */
static int ppc_slice(int fd, u32 *off, u32 *size) {
    u8 h[4096];
    ssize_t n = pread(fd, h, sizeof h, 0);
    if (n < 28) return -1;
    if (be32(h) == 0xcafebabe) {
        u32 k, nfat = be32(h + 4);
        for (k = 0; k < nfat && 8 + 20 * (k + 1) <= (u32)n; k++) {
            const u8 *a = h + 8 + 20 * k;
            if (be32(a) == CPU_TYPE_POWERPC) { *off = be32(a + 8); *size = be32(a + 12); return 0; }
        }
        return -1;
    }
    if (be32(h) == 0xfeedface && be32(h + 4) == CPU_TYPE_POWERPC) { *off = 0; *size = (u32)lseek(fd, 0, SEEK_END); return 0; }
    return -1;
}

int load_macho(const char *path, image_t *img, int is_dylinker) {
    int fd = open(path, O_RDONLY);
    u32 off, size, ncmds, sizeofcmds, k, p, slide = 0;
    u8 *cmds;
    u8 mh[28];
    memset(img, 0, sizeof *img);
    if (fd < 0) { fprintf(stderr, "ppcx: %s: cannot open\n", path); return -1; }
    if (ppc_slice(fd, &off, &size) || pread(fd, mh, 28, off) != 28) { fprintf(stderr, "ppcx: %s: no PowerPC code\n", path); close(fd); return -1; }
    ncmds = be32(mh + 16); sizeofcmds = be32(mh + 20);
    cmds = malloc(sizeofcmds);
    if (!cmds || pread(fd, cmds, sizeofcmds, off + 28) != (ssize_t)sizeofcmds) { close(fd); free(cmds); return -1; }
    for (k = 0, p = 0; k < ncmds && p + 8 <= sizeofcmds; k++) {
        u32 cmd = be32(cmds + p), len = be32(cmds + p + 4);
        if (len < 8 || p + len > sizeofcmds) break;
        if (cmd == LC_SEGMENT) {
            const u8 *s = cmds + p;
            u32 vmaddr = be32(s + 24) + slide, vmsize = be32(s + 28), fileoff = be32(s + 32), filesize = be32(s + 36), initprot = be32(s + 44);
            if (vmsize && !(vmaddr == 0 && initprot == 0)) {   /* (__PAGEZERO stays unmapped) */
                if (vmaddr == 0) bb_program();       /* (memory at 0: the Classic Environment; mem_alloc's result is that 0) */
                if (!mem_alloc(vmaddr & ~(GPAGE - 1), vmsize + (vmaddr & (GPAGE - 1)), 1) && !(vmaddr == 0 && mem_mapped(0, vmsize))) {
                    fprintf(stderr, "ppcx: %s: cannot map segment %.16s at %08x\n", path, (const char *)s + 8, vmaddr); close(fd); free(cmds); return -1; }
                if (filesize && pread(fd, GPTR(vmaddr), filesize, off + fileoff) != (ssize_t)filesize) {
                    fprintf(stderr, "ppcx: %s: short read\n", path); close(fd); free(cmds); return -1; }
                if (fileoff == 0 && filesize) img->mh = vmaddr;
                TR(1, "[load] %s %.16s %08x-%08x\n", path, (const char *)s + 8, vmaddr, vmaddr + vmsize);
            }
        } else if (cmd == LC_UNIXTHREAD || (cmd == LC_THREAD && is_dylinker)) {     /* (LC_THREAD: 10.4's dyld) */
            u32 flavor = be32(cmds + p + 8);
            if (flavor == 1 /* PPC_THREAD_STATE */) img->entry = be32(cmds + p + 16) + slide;   /* srr0 */
        } else if (cmd == LC_LOAD_DYLINKER) {
            u32 so = be32(cmds + p + 8);
            if (so < len) snprintf(img->dylinker, sizeof img->dylinker, "%.*s", (int)(len - so), (const char *)cmds + p + so);
        }
        p += len;
    }
    img->slide = slide;
    free(cmds); close(fd);
    return img->mh ? 0 : -1;
}

/* The initial stack for dyld (xnu exec_copyout_strings, PowerPC): at sp the main executable's
   mach_header, then argc, argv[], 0, envp[], 0, apple[], 0; the strings above. */
u32 setup_stack(int argc, char **argv, char **envp, const char *exec_path, u32 mh) {
    const u32 top = 0xc0000000u, size = 8u << 20;
    u32 sp, strp, envc = 0, i, nptr, *ptrs;
    if (!mem_alloc(top - size, size, 1)) { fprintf(stderr, "ppcx: no room for the stack\n"); exit(70); }
    while (envp[envc]) envc++;
    nptr = 1 + 1 + (u32)argc + 1 + envc + 1 + 1 + 1;
    ptrs = calloc(nptr, sizeof *ptrs);
    strp = top - 64;                                /* strings grow down from the top */
#define PUTSTR(s) ({ u32 l_ = (u32)strlen(s) + 1; strp -= l_; memcpy(GPTR(strp), (s), l_); strp; })
    u32 exec_str = PUTSTR(exec_path);
    u32 *envs = calloc(envc + 1, sizeof *envs), *args = calloc((u32)argc + 1, sizeof *args);
    for (i = envc; i-- > 0; ) envs[i] = PUTSTR(envp[i]);
    for (i = (u32)argc; i-- > 0; ) args[i] = PUTSTR(argv[i]);
#undef PUTSTR
    sp = (strp - nptr * 4) & ~15u;
    {   u32 a = sp, k;
        st32(a, mh); a += 4;
        st32(a, (u32)argc); a += 4;
        for (k = 0; k < (u32)argc; k++, a += 4) st32(a, args[k]);
        st32(a, 0); a += 4;
        for (k = 0; k < envc; k++, a += 4) st32(a, envs[k]);
        st32(a, 0); a += 4;
        st32(a, exec_str); a += 4;               /* apple[0]: the executable's path */
        st32(a, 0);
    }
    free(ptrs); free(envs); free(args);
    return sp;
}
