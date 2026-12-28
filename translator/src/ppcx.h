/* ppcx.h - ppcx, Behistun's PowerPC translator: the declarations its files share.

   Runs 32-bit PowerPC Mac OS X programs (the Snow Leopard PowerPC userland: dyld, libSystem, the
   frameworks) as a native arm64 process: no Rosetta 1 (translate), no Rosetta 2, no 32-bit Intel
   libraries. See ../README.md.

   The guest's 4 GB address space is one reservation in this process (g_mem); a guest address a is
   host address g_mem + a. Guest memory is big-endian: loads and stores swap. */
#ifndef PPCX_H
#define PPCX_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>

typedef uint32_t u32;
typedef int32_t s32;
typedef int16_t s16;
typedef uint64_t u64;
typedef int64_t s64;
typedef uint16_t u16;
typedef uint8_t u8;

/* ---- guest memory (mem.c) ---- */
extern u8 *g_mem;                                  /* base of the 4 GB reservation */
#define GPTR(a) ((void *)(g_mem + (u32)(a)))
static inline u32 ld32(u32 a) { u32 v; memcpy(&v, g_mem + a, 4); return __builtin_bswap32(v); }
static inline u16 ld16(u32 a) { u16 v; memcpy(&v, g_mem + a, 2); return __builtin_bswap16(v); }
static inline u8 ld8(u32 a) { return g_mem[a]; }
static inline u64 ld64(u32 a) { u64 v; memcpy(&v, g_mem + a, 8); return __builtin_bswap64(v); }
static inline void st32(u32 a, u32 v) { v = __builtin_bswap32(v); memcpy(g_mem + a, &v, 4); }
static inline void st16(u32 a, u16 v) { v = __builtin_bswap16(v); memcpy(g_mem + a, &v, 2); }
static inline void st8(u32 a, u8 v) { g_mem[a] = v; }
static inline void st64(u32 a, u64 v) { v = __builtin_bswap64(v); memcpy(g_mem + a, &v, 8); }
/* the last occurrence of n in h: the innermost bundle of a path (".app/Contents/MacOS/"), for an app inside
   another app's bundle (Adobe Help Center.app/Contents/MacOS/AhcRemind.app/...) */
static inline char *strrstr(const char *h, const char *n) {
    const char *r = 0, *p; size_t l = strlen(n);
    if (!l) return (char *)h;
    for (p = strstr(h, n); p; p = strstr(p + 1, n)) r = p;
    return (char *)r;
}

/* an environment switch read once (diagnostics tested on hot paths: each window flush, timer arm, receive) */
#define ENV_ONCE(name) ({ static int v_ = -1; if (v_ < 0) v_ = getenv(name) != NULL; v_; })
#define GPAGE 4096u
void mem_init(void);
/* allocate [addr, addr+len) (fixed) or anywhere at or above a hint: the guest address, or 0 */
enum { MEM_ANYWHERE = 0, MEM_FIXED = 1, MEM_FIXED_NOREPLACE = 2, MEM_ANYWHERE_HPAGE = 3 };   /* mem_alloc modes: mmap MAP_FIXED replaces, vm_allocate fixed does not; HPAGE: whole host pages (Mach vm_allocate) */
#define REMOTE_LO 0xb0000000u   /* mem.c: the remote arena */
#define REMOTE_HI 0xb8000000u
int mem_remote_arena(u32 a);
u32 mem_alloc(u32 addr, u32 len, int fixed);
u32 mem_map_shm(int id, u32 len, int rdonly); int mem_unmap_shm(u32 a);
void mem_free(u32 addr, u32 len);
int mem_mapped(u32 addr, u32 len);
int mem_region(u32 addr, u32 *start, u32 *len);
u32 mem_map_object(u32 obj, u32 addr, u32 len, u64 off, int fixed);   /* vm_map of a memory object: shared */    /* the allocated run at or above addr */                 /* every 4 KB page of the range allocated */
u32 mem_strlen(u32 a);
void mem_copyin(void *dst, u32 a, size_t n);
void mem_copyout(u32 a, const void *src, size_t n);

/* ---- the CPU (cpu.c) ---- */
typedef struct cpu {
    u32 gpr[32];
    u64 fpr[32];                                   /* IEEE double bits */
    u8 vr[32][16];                                 /* AltiVec registers, big-endian byte order */
    u32 cr, lr, ctr, xer, fpscr, vscr, vrsave;
    u32 pc;
    u32 resv_addr, resv_val;                       /* lwarx reservation */
    int resv;
    u32 cthread;                                   /* thread pointer (pthread_self) */
    u32 thread_port;
    volatile int stop;                             /* leave the run loop (BB_KICK: an interrupt for Mac OS 9, bluebox.c) */
    int exit_code;
    u64 ninsn;
    int nest;                                      /* nested guest calls running (guest.c) */
    u32 ret_r4; u64 ret_f1;                        /* a nested call's r4 / f1 result */
    u32 fprf_pend;                                 /* JIT: 1 + the FPR whose value gives FPSCR[FPRF], not folded in yet (0: none) */
    u32 rnset;                                     /* JIT: the host's rounding may follow FPSCR[RN] (not nearest): re-derived after C calls */
    u32 fpclean;                                   /* JIT: 1 = the host FPSR holds no scalar FP flags not yet folded (set by the fold; 0 by scalar FP code) */
    u64 pendp;                                     /* JIT: &the pending-signals word (set on every entry) */
    u32 rs_idx;                                    /* JIT: the return stack (calls push the return pc and the code that goes on there) */
    struct { u32 pc, pad; u64 host; } rs[64];
    int exc_wait;                                  /* waiting for the guest's exception server (gexc.c): thread_set_state applies */
    u32 pz_ea;                                     /* JIT: a page-zero access's address (kept over the FPSCR fold) */
    volatile int setst;                            /* thread_set_state from another thread: setst_regs applied at its next check */
    u32 setst_regs[42];                            /* (PPC_THREAD_STATE: srr0 srr1 r0-r31 cr xer lr ctr mq vrsave) */
    volatile int insc;                             /* in a system call (sys.c): its registers are all in here */
    struct bluebox *bb;                            /* a Classic thread (bluebox.c), else 0 */
    u32 msr, exc_srr1, exc_dar, exc_dsisr, exc_vec;   /* the last exception, for the guest's exception server */
    volatile int susp_req, parked, hsusp, susp_counted;   /* thread_suspend from another guest thread (mach.c, sig.c) */
} cpu_t;

/* ---- the Classic Environment's kernel support (bluebox.c) ---- */
#define BB_KICK 2
extern int g_blue;
void bb_program(void); void bb_main(cpu_t *c); u32 bb_ba(u32 pc, u32 t); int bb_stop(cpu_t *c); void bb_rekick(cpu_t *c); void bb_gone(cpu_t *c);
int bb_syscall(cpu_t *c, u32 num); int bb_step(cpu_t *c, u32 insn);
void cpu_run(cpu_t *c);
void cpu_run_until(cpu_t *c, int depth);           /* the run loop while c->nest >= depth (0: until stop), signals delivered */
cpu_t *cpu_current(void);                          /* this thread's guest cpu (0 if none) */
int cpu_step(cpu_t *c);                            /* one instruction; 0 to go on */
const char *cpu_disasm_op(u32 insn);              /* the instruction's mnemonic class (diagnostics) */
void cpu_dump(cpu_t *c, FILE *f);

/* ---- system calls and Mach (sys.c, mach.c) ---- */
void sys_call(cpu_t *c);
int sig_action(u32 sig, u32 nsa, u32 osa); int sig_procmask(u32 how, u32 set, u32 oset); int sig_altstack(u32 ss, u32 oss);
int sig_return(cpu_t *c, u32 uc, u32 style); u32 sig_pending_mask(void); u32 sig_get_mask(void); void sig_set_mask(u32 m); void sig_check(cpu_t *c); void sig_poke_state(void); void sig_poke_susp(int d); void sig_unpark(cpu_t *c); int sig_susp_begin(cpu_t *c); int sig_susp_end(cpu_t *c); int sig_susp_begin(cpu_t *c); int sig_susp_end(cpu_t *c);                           /* "sc": r0 = number */
int mach_trap(cpu_t *c, int n);                    /* negative r0; returns a kern_return_t */
void sys_init(const char *root);
u32 mach_new_port(void);                           /* a fresh port (receive + send right) */
void mach_note_cpu(cpu_t *c);                      /* the guest CPU running on a thread port (thread_get_state) */
u32 mach_thread_port(void);                        /* this host thread's port (remembered as ours) */
int attr_get(cpu_t *c, const char *hpath, int fd);   /* getattrlist / fgetattrlist (attr.c) */
int attr_set(cpu_t *c, const char *hpath, int fd);
int attr_getdirentries(cpu_t *c, s64 *res);                           /* a fresh port name */
/* ---- semaphores and threads (sem.c, thread.c) ---- */
int mach_sem_signal(u32 name);
int mach_sem_trap(cpu_t *c, int n);                /* traps -33..-39; -1 if n is not one */
int sys_semwait_signal(cpu_t *c);                  /* 0 or an errno */
void thr_register(u32 threadstart, u32 wqthread, u32 pthsize);
u32 thr_create(cpu_t *parent, u32 func, u32 farg, u32 stack, u32 upthread, u32 flags);
int thr_workq(cpu_t *c, u32 op, u32 item, u32 affinity, u32 prio);   /* an errno, 0, or -1: registers set */
void thr_terminate(cpu_t *c, u32 stackaddr, u32 freesize, u32 port, u32 sem) __attribute__((noreturn));
/* a guest path as a host path: the PowerPC system's files come from the root folder */
const char *sys_path(const char *gpath, char *buf, size_t size);
const char *media_path(const char *g, char *t, size_t n);   /* media.c */
void media_note_image(const char *name);
void media_fetch(const char *hpath);
const char *media_fetch_p(const char *hpath);
void media_attr(const char *hpath, unsigned cmn, unsigned vol, unsigned dir, unsigned file, unsigned fork);
u32 sys_brk_hint(void);
const char *sys_where(u32 addr, char *buf, size_t size);   /* "image+offset" for a guest code address (diagnostics) */

/* ---- the commpage (commpage.c) ---- */
#define COMMPAGE_BASE 0xffff8000u
/* a patched guest function is one word, "host call | HC_RET", which returns to lr itself: the second word of the
   old two-word patch (blr) could fall on the next function (CGSAddButtonRegionInWindow is one instruction, and
   its blr overwrote CGSMoveWindowWithGroup's patch: Cocoa windows could not be moved) */
#define HC_RET 0x2000000u
void commpage_init(void);
void rtp_set_msgsend(u32 addr);
/* ---- library functions done natively (hle.c) ---- */
void hle_patch(const char *file, u32 text_addr, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int hle_call(cpu_t *c, u32 n);                     /* -1 if n is not one */
/* ---- guest library functions answered by the host (bridge.c) ---- */
int bridge_wants(const char *file);
void bridge_patch(const char *file, u32 text_addr, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int bridge_call(cpu_t *c, u32 n);
/* ---- native code working with guest code (guest.c) ---- */
typedef void (*hook_fix_t)(cpu_t *c);              /* at a hooked function's entry: may change arguments, hook_skip() */
typedef void (*hook_ret_t)(cpu_t *c, u32 a0);      /* at its return (a0: r3 at entry): may change the result */
void guest_init(void);
u32 guest_call(cpu_t *c, u32 fn, int n, const u32 *args);   /* a nested call: r3 (r4 in c->ret_r4, f1 in c->ret_f1) */
u32 guest_sym(const char *lib, const char *sym);   /* a loaded image's symbol (lib: its file name), 0 if none */
int guest_ncpu(void);                              /* processors the guest is told of (sys.c) */
void guest_note_image(const char *path, u32 text, u32 fileoff);
u32 guest_scratch(u32 n);                          /* per-thread guest memory, zeroed */
u32 guest_scratch_mark(void);
void guest_scratch_release(u32 mark);
u32 guest_strdup(const char *s);                   /* into scratch */
int guest_hostcall(cpu_t *c, u32 n);               /* -1 if not one of guest.c's */
int hook_wants(const char *file);
void hook_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
void hook_skip(u32 ret);                           /* from a fix: return ret without running the function */
void hook_passthru(void);                          /* from a fix: no return callback for this call */
/* ---- the window server (cgs.c) ---- */
void cgs_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int cgs_call(cpu_t *c, u32 n);
int gl_wants(const char *file);
void gl_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int gl_call(cpu_t *c, u32 n);
int au_hostcall(cpu_t *c, u32 n);
/* CF objects across the boundary (guest.c) */
#include <CoreFoundation/CoreFoundation.h>
u32 guest_cf_from_native(cpu_t *c, CFTypeRef o);  /* a new guest CF object (strings, numbers, booleans, arrays, dictionaries) */
CFStringRef guest_cfstring_native(cpu_t *c, u32 gs);
void guest_cf_release(cpu_t *c, u32 o);
u32 guest_cf_dict_new(cpu_t *c);
void guest_cf_dict_set(cpu_t *c, u32 d, u32 k, u32 v);
u32 guest_cf_str(cpu_t *c, const char *s);
u32 guest_cf_bool(int v);
u32 sys_macho_sym(int fd, u32 fileoff, const char *sym);   /* a symbol's image-relative value, 0 if none */                   /* the objc runtime page's objc_msgSend entry */
int commpage_call(cpu_t *c, u32 n);                /* opcode-1 host call n from a commpage routine */

/* ---- loading (loader.c) ---- */
typedef struct image {
    u32 mh;                                        /* guest address of the mach_header */
    u32 entry;                                     /* LC_UNIXTHREAD srr0, 0 if none */
    u32 slide;
    char dylinker[1024];                           /* LC_LOAD_DYLINKER, "" if none */
} image_t;
int load_macho(const char *path, image_t *img, int is_dylinker);
u32 setup_stack(int argc, char **argv, char **envp, const char *exec_path, u32 mh);

/* ---- diagnostics ---- */
extern int g_fp_g4;                                /* PPCX_FP=g4: architected FPSCR/NaN behaviour instead of SL Rosetta's */
extern char g_exe_path[1024];                      /* the guest program (realpath) */
extern int g_trace;                                /* PPCX_TRACE: 1 syscalls, 2 + instructions */
#define TR(lvl, ...) do { if (g_trace >= (lvl)) fprintf(stderr, __VA_ARGS__); } while (0)
void fatal(cpu_t *c, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
/* e2e.c: what the end-to-end tests read (PPCX_E2E_DIR) */
void e2e_event_fetch(void);
void e2e_audio_out(int src, const float *lr, u32 n);
void e2e_audio_guest(int src, u32 frames, double rate);
void e2e_gl_swap(void);
void e2e_gl_frame(const unsigned char *rgba, int w, int h);

int guest_tiger(void);
const char *svc_prefix(void), *svc_name(const char *); int svc_is_agent(const char *);
#endif
