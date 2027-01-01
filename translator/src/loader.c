/* loader.c - load a 32-bit PowerPC Mach-O (ppcx64: a 64-bit one; or the PowerPC slice of a universal file) into guest
   memory, as the kernel does at exec: the program's segments, then its dynamic linker (dyld), and
   the initial stack dyld expects. */
#include "ppcx.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>

#undef CPU_TYPE_POWERPC
#ifdef PPCX64
#define CPU_TYPE_POWERPC 0x01000012u
#define MH_MAGIC_ 0xfeedfacfu
#define MH_SIZE 32
#define LC_SEGMENT 0x19 /* LC_SEGMENT_64 */
#define STATE_FLAVOR 5 /* PPC_THREAD_STATE64 */
#define SEGL(s, n)                                                                                     \
    ((u64)be32((s) + 24 + 8 * (n)) << 32 | be32((s) + 28 + 8 * (n))) /* vmaddr vmsize fileoff filesize \
                                                                      */
#define SEG_INITPROT 60
u32 g_exe_hi;
u64 g_exe_bits;
#else
#define CPU_TYPE_POWERPC 18
#define MH_MAGIC_ 0xfeedfaceu
#define MH_SIZE 28
#define LC_SEGMENT 0x1
#define STATE_FLAVOR 1 /* PPC_THREAD_STATE */
#define SEGL(s, n) be32((s) + 24 + 4 * (n))
#define SEG_INITPROT 44
#endif
#define LC_THREAD 0x4
#define LC_UNIXTHREAD 0x5
#define LC_LOAD_DYLINKER 0xe

static u32 be32(const u8 *p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/* the file offset and size of the PowerPC code in path (thin, or a slice of a fat file) */
static int ppc_slice(int fd, u32 *off, u32 *size) {
    u8 h[4096];
    ssize_t n = pread(fd, h, sizeof h, 0);
    if (n < 28) return -1;
    if (be32(h) == 0xcafebabe) {
        u32 k, nfat = be32(h + 4);
        for (k = 0; k < nfat && 8 + 20 * (k + 1) <= (u32)n; k++) {
            const u8 *a = h + 8 + 20 * k;
            if (be32(a) == CPU_TYPE_POWERPC) {
                *off = be32(a + 8);
                *size = be32(a + 12);
                return 0;
            }
        }
        return -1;
    }
    if (be32(h) == MH_MAGIC_ && be32(h + 4) == CPU_TYPE_POWERPC) {
        *off = 0;
        *size = (u32)lseek(fd, 0, SEEK_END);
        return 0;
    }
    return -1;
}

/* __UNIXSTACK (ld -stack_size): no segment to load but the main thread's stack, whose size it gives (Python 3 asks for
 * 16 MB) */
static u32 g_stack_size = 8u << 20;
#define IS_STACK(s) (!strncmp((const char *)(s) + 8, "__UNIXSTACK", 16))

/* Maps the PowerPC slice of the Mach-O file at path into guest memory (moved if its place is taken) and fills in
   img: entry point, addresses, stack. is_dylinker: it is dyld. Not 0: failed, with a message. */
int load_macho(const char *path, image_t *img, int is_dylinker) {
    int fd = open(path, O_RDONLY);
    u32 off, size, ncmds, sizeofcmds, k, p, slide = 0;
    int moved = 0;
    u8 *cmds;
    u8 mh[MH_SIZE];
    memset(img, 0, sizeof *img);
    if (fd < 0) {
        fprintf(stderr, "ppcx: %s: cannot open\n", path);
        return -1;
    }
    if (ppc_slice(fd, &off, &size) || pread(fd, mh, MH_SIZE, off) != MH_SIZE) {
        fprintf(stderr, "ppcx: %s: no PowerPC code\n", path);
        close(fd);
        return -1;
    }
    ncmds = be32(mh + 16);
    sizeofcmds = be32(mh + 20);
    cmds = malloc(sizeofcmds);
    if (!cmds || pread(fd, cmds, sizeofcmds, off + MH_SIZE) != (ssize_t)sizeofcmds) {
        close(fd);
        free(cmds);
        return -1;
    }
#ifdef PPCX64
    /* where the program lies (canon, ppcx.h): its segments' high word, one for all, and their end */
    if (!is_dylinker) {
        u64 lo = ~0ull, hi = 0;
        for (k = 0, p = 0; k < ncmds && p + 8 <= sizeofcmds; k++) {
            u8 *s = cmds + p;
            u32 len = be32(s + 4);
            if (len < 8 || p + len > sizeofcmds) break;
            /* Xcode 3.0's linker filled a low program up to 4 GB (__4GBFILL, no access), its symbols and relocations
               behind that: those, which dyld finds through the load commands only, go right after the program instead
               (Hex Fiend) */
            if (be32(s) == LC_SEGMENT && len >= 72 && !strncmp((char *)s + 8, "__4GBFILL", 16)) {
                memset(s + 32, 0, 8);
                moved = 1;
            } else if (moved && be32(s) == LC_SEGMENT && len >= 72 && !strncmp((char *)s + 8, "__LINKEDIT", 16)) {
                u64 a = __builtin_bswap64(hi);
                memcpy(s + 24, &a, 8);
            }
            if (be32(s) == LC_SEGMENT && len >= 72 && !IS_STACK(s) && SEGL(s, 1) &&
                !(SEGL(s, 0) == 0 && be32(s + SEG_INITPROT) == 0)) {
                if (SEGL(s, 0) < lo) lo = SEGL(s, 0);
                if (SEGL(s, 0) + SEGL(s, 1) > hi) hi = SEGL(s, 0) + SEGL(s, 1);
            }
            p += len;
        }
        if (hi <= lo || lo >> 32 != (hi - 1) >> 32 || (u32)(hi - 1) >= DYLD64_LO - 0x4000) {
            fprintf(stderr, "ppcx: %s: segments at %#llx-%#llx: not where a 64-bit program can be\n", path,
                (unsigned long long)lo, (unsigned long long)hi);
            close(fd);
            free(cmds);
            return -1;
        }
        g_exe_bits = lo >> 32 << 32;
        g_exe_hi = ((u32)(hi - 1) | 0x3fff) + 1;
    }
#endif
    for (k = 0, p = 0; k < ncmds && p + 8 <= sizeofcmds; k++) {
        u32 cmd = be32(cmds + p), len = be32(cmds + p + 4);
        if (len < 8 || p + len > sizeofcmds) break;
        if (cmd == LC_SEGMENT) {
            const u8 *s = cmds + p;
            u32 vmaddr = (u32)SEGL(s, 0) + slide, vmsize = (u32)SEGL(s, 1), fileoff = (u32)SEGL(s, 2),
                filesize = (u32)SEGL(s, 3), initprot = be32(s + SEG_INITPROT);
            if (IS_STACK(s)) {
                if (vmsize > g_stack_size && vmsize <= 256u << 20) g_stack_size = (vmsize + 0x3fff) & ~0x3fffu;
            } else if (vmsize && !(SEGL(s, 0) == 0 && initprot == 0)) { /* (__PAGEZERO stays unmapped) */
                /* (memory at 0: the Classic Environment; mem_alloc's result is that 0) */
                if (WSZ == 4 && vmaddr == 0) bb_program();
                if (!mem_alloc(vmaddr & ~(GPAGE - 1), vmsize + (vmaddr & (GPAGE - 1)), 1) &&
                    !(vmaddr == 0 && mem_mapped(0, vmsize))) {
                    fprintf(stderr, "ppcx: %s: cannot map segment %.16s at %08x\n", path, (const char *)s + 8, vmaddr);
                    close(fd);
                    free(cmds);
                    return -1;
                }
                if (filesize && pread(fd, GPTR(vmaddr), filesize, off + fileoff) != (ssize_t)filesize) {
                    fprintf(stderr, "ppcx: %s: short read\n", path);
                    close(fd);
                    free(cmds);
                    return -1;
                }
                if (fileoff == 0 && filesize) img->mh = vmaddr, img->has_mh = 1;
                TR(1, "[load] %s %.16s %08x-%08x\n", path, (const char *)s + 8, vmaddr, vmaddr + vmsize);
            }
        } else if (cmd == LC_UNIXTHREAD || (cmd == LC_THREAD && is_dylinker)) { /* (LC_THREAD: 10.4's dyld) */
            u32 flavor = be32(cmds + p + 8);
            if (flavor == STATE_FLAVOR) img->entry = be32(cmds + p + 12 + WSZ) + slide; /* srr0 (its low word) */
        } else if (cmd == LC_LOAD_DYLINKER) {
            u32 so = be32(cmds + p + 8);
            if (so < len)
                snprintf(img->dylinker, sizeof img->dylinker, "%.*s", (int)(len - so), (const char *)cmds + p + so);
        }
        p += len;
    }
    if (moved && img->has_mh) memcpy(GPTR(img->mh + MH_SIZE), cmds, sizeofcmds);
    img->slide = slide;
    if (is_dylinker && img->has_mh) hle_dyld(img->mh, fd, off);
    free(cmds);
    close(fd);
    return img->has_mh ? 0 : -1;
}

/* The initial stack for dyld (xnu exec_copyout_strings, PowerPC): at sp the main executable's
   mach_header, then argc, argv[], 0, envp[], 0, apple[], 0; the strings above. */
u32 setup_stack(int argc, char **argv, char **envp, const char *exec_path, u32 mh) {
    const u32 top = 0xc0000000u, size = g_stack_size;
    u32 sp, strp, envc = 0, i, nptr, *ptrs;
    if (!mem_alloc(top - size, size, 1) && !mem_alloc(top - (8u << 20), 8u << 20, 1)) {
        fprintf(stderr, "ppcx: no room for the stack\n");
        exit(70);
    }
    while (envp[envc]) envc++;
    nptr = 1 + 1 + (u32)argc + 1 + envc + 1 + 1 + 1;
    ptrs = calloc(nptr, sizeof *ptrs);
    strp = top - 64; /* strings grow down from the top */
#define PUTSTR(s)                    \
    ({                               \
        u32 l_ = (u32)strlen(s) + 1; \
        strp -= l_;                  \
        memcpy(GPTR(strp), (s), l_); \
        strp;                        \
    })
    u32 exec_str = PUTSTR(exec_path);
    u32 *envs = calloc(envc + 1, sizeof *envs), *args = calloc((u32)argc + 1, sizeof *args);
    for (i = envc; i-- > 0;) envs[i] = PUTSTR(envp[i]);
    for (i = (u32)argc; i-- > 0;) args[i] = PUTSTR(argv[i]);
#undef PUTSTR
    sp = (strp - nptr * WSZ) & ~15u;
    {
        u32 a = sp, k;
        stl(a, canon(mh));
        a += WSZ;
        /* (an int in both: 64-bit crt1 and dyld read the slot's first word) */
        st32(a, (u32)argc);
        a += WSZ;
        for (k = 0; k < (u32)argc; k++, a += WSZ) stp(a, args[k]);
        stp(a, 0);
        a += WSZ;
        for (k = 0; k < envc; k++, a += WSZ) stp(a, envs[k]);
        stp(a, 0);
        a += WSZ;
        /* apple[0]: the executable's path */
        stp(a, exec_str);
        a += WSZ;
        stp(a, 0);
    }
    free(ptrs);
    free(envs);
    free(args);
    return sp;
}
