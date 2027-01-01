/* ppcx.h - ppcx, Behistun's PowerPC translator: the declarations its files share.

   Runs 32-bit PowerPC Mac OS X programs (the Snow Leopard PowerPC userland: dyld, libSystem, the
   frameworks) as a native arm64 process: no Rosetta 1 (translate), no Rosetta 2, no 32-bit Intel
   libraries. See ../README.md.

   The guest's address space (4 GB; 256 GB in ppcx64) is one reservation in this process (g_mem); a guest
   address a is host address g_mem + a (ppcx64: goff(a)). Guest memory is big-endian: loads and stores swap.

   Words used in all files:
     guest, host   the PowerPC program with its Mac OS X 10.5 or 10.6 frameworks; this Mac (ppcx itself, macOS)
     root          the folder with the PowerPC system's files (/Library/Behistun; its Leopard folder for ppcx64)
     hook          a guest function whose entry goes to a function here first (guest.c); "fix" in its name: _fix_ runs
                   before the guest's function, _ret_ after it
     host call     an instruction no PowerPC program has, which runs a function here (cpu.c, H_... numbers)
     GTB           guest toolbox: the guest's own HIToolbox, QuickDraw and CoreGraphics run, and only their calls to
                   the window server are answered here (cgs.c). OAH_GTB=1, which the behistun script sets
     liboah, rhost Behistun's first engine, which ran Rosetta under Rosetta 2; not in this repository. Parts come from
   it PPCX_NO_...=1 turns a single fix off again, to see whether it is the cause of a fault (docs/ENVIRONMENT.md) */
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
extern u8 *g_mem; /* base of the reservation */
/* loader.c */
extern u32 g_exe_hi;
extern u64 g_exe_bits;
/* ga_t: a guest address (or a guest size) in ppcx's own hands. ppcx: 32 bits. ppcx64: 64, of which SPAN_BITS are used
   (256 GB); see "the two builds" below. goff: its place in the reservation. */
#ifdef PPCX64
#define SPAN_BITS 38
#define HI_LO 0x200000000ull /* data that needs no 32-bit address goes from here (8 GB) up */
typedef u64 ga_t;

static inline u64 goff(u64 a) {
    if (__builtin_expect(a < g_exe_hi, 0)) return g_exe_bits | a;
    return __builtin_expect(a >> SPAN_BITS != 0, 0) ? (u32)a : a;
}
#else
#define SPAN_BITS 32
typedef u32 ga_t;

static inline u32 goff(u32 a) {
    return a;
}
#endif
#define GPTR(a) ((void *)(g_mem + goff((ga_t)(a))))

static inline u32 ld32(ga_t a) {
    u32 v;
    memcpy(&v, GPTR(a), 4);
    return __builtin_bswap32(v);
}

static inline u16 ld16(ga_t a) {
    u16 v;
    memcpy(&v, GPTR(a), 2);
    return __builtin_bswap16(v);
}

static inline u8 ld8(ga_t a) {
    return *(u8 *)GPTR(a);
}

static inline u64 ld64(ga_t a) {
    u64 v;
    memcpy(&v, GPTR(a), 8);
    return __builtin_bswap64(v);
}

static inline void st32(ga_t a, u32 v) {
    v = __builtin_bswap32(v);
    memcpy(GPTR(a), &v, 4);
}

static inline void st16(ga_t a, u16 v) {
    v = __builtin_bswap16(v);
    memcpy(GPTR(a), &v, 2);
}

static inline void st8(ga_t a, u8 v) {
    *(u8 *)GPTR(a) = v;
}

static inline void st64(ga_t a, u64 v) {
    v = __builtin_bswap64(v);
    memcpy(GPTR(a), &v, 8);
}

#define GPAGE 4096u
/* ---- the two builds ----
   ppcx runs 32-bit PowerPC programs; the same sources built with PPCX64 make ppcx64, which runs 64-bit ones (the
   Leopard subsystem). There a register is 64 bits wide. Everything that holds code, or has a fixed place, lies apart in
   the low words of its addresses, so that a code address is known by its low word (cpu_t's pc, the JIT's tables) and
   the whole one can be made again from it (canon): the program at 0x1_0000_0000 (g_exe_bits, up to g_exe_hi), dyld at
   0x7fff_5fc0_0000, the commpage and libobjc's page at the very top, the libraries, the stacks and small data below 4
   GB. Data beyond that, and any large block, lies from HI_LO up (mem.c), and only its whole 64-bit address finds it: a
   variable, field or parameter that can hold the address of data is a ga_t, never a u32, and holds what ga_of() makes
   of a register: the low word for the parts above, the whole address from HI_LO up (so that two of them compare).
   reg_t: a register or a guest "long"; ldl / stl: one in memory; ldp / stp: a guest pointer in memory (0 stays 0);
   WSZ: their size. */
#define DYLD64_LO 0x5fc00000u /* (low word of 0x7fff5fc00000) */
#define DYLD64_HI 0x60000000u
#define TOP64_LO 0xfffe0000u
#ifdef PPCX64
typedef u64 reg_t;
typedef s64 sreg_t;
#define WSZ 8u

static inline u64 canon(u64 a64) {
    u32 a = (u32)a64;
    if (__builtin_expect(a64 >> 32 != 0, 0)) return a64;
    if (__builtin_expect(a - g_exe_hi < DYLD64_LO - g_exe_hi, 1)) return a;
    if (a < g_exe_hi) return g_exe_bits | a;
    if (a - DYLD64_LO < DYLD64_HI - DYLD64_LO) return 0x7fff00000000ull | a;
    return a >= TOP64_LO ? 0xffffffff00000000ull | a : a;
}

static inline ga_t ga_of(u64 a) {
    return a >= HI_LO && a >> SPAN_BITS == 0 ? a : (u32)a;
}

static inline reg_t ldl(ga_t a) {
    return ld64(a);
}

static inline void stl(ga_t a, reg_t v) {
    st64(a, v);
}
#else
typedef u32 reg_t;
typedef s32 sreg_t;
#define WSZ 4u

static inline u32 canon(u32 a) {
    return a;
}

static inline u32 ga_of(u32 a) {
    return a;
}

static inline reg_t ldl(ga_t a) {
    return ld32(a);
}

static inline void stl(ga_t a, reg_t v) {
    st32(a, v);
}
#endif
/* a host-side value as a register: small numbers and negative ones as they are, an address of the program's own part
   whole. (A number from 4096 up to the program's size
   would be taken for such an address: a length or the like is passed through gint, which notes it.) */
#ifdef PPCX64
extern __thread u32 t_gints[8];
extern __thread unsigned t_ngints;

static inline u32 gint(u32 n) {
    t_gints[t_ngints++ & 7] = n;
    return n;
}

static inline reg_t g2r(u64 v64) {
    int k;
    ga_t v = (u32)v64;
    if (v64 >> 32) return v64;
    if (v < GPAGE || v >= g_exe_hi) return v < GPAGE ? v : canon(v);
    for (k = 0; k < 8; k++)
        if (t_gints[k] == v) return v;
    return canon(v);
}
#else
static inline u32 gint(u32 n) {
    return n;
}

static inline reg_t g2r(u32 v) {
    return v;
}
#endif
#define O64(a, b) (WSZ == 8 ? (u32)(b) : (u32)(a)) /* a field's place in the 32-bit and in the 64-bit structure */

/* CGFloat: a float in 32-bit programs, a double in 64-bit ones - in memory, in a general register */
static inline double u2d(u64 u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static inline u64 d2u(double d) {
    u64 u;
    memcpy(&u, &d, 8);
    return u;
}

static inline double cgf_reg(reg_t r) {
    float f;
    u32 w = (u32)r;
    if (WSZ == 8) return u2d(r);
    memcpy(&f, &w, 4);
    return f;
}

static inline reg_t cgf_bits(double d) {
    float f = (float)d;
    u32 w;
    if (WSZ == 8) return (reg_t)d2u(d);
    memcpy(&w, &f, 4);
    return w;
}

static inline double ldf(ga_t a) {
    return cgf_reg(ldl(a));
}

static inline void stf(ga_t a, double d) {
    stl(a, cgf_bits(d));
}

static inline ga_t ldp(ga_t a) {
    return ga_of(ldl(a));
}

/* (0, and SIG_IGN and the like, stay) */
static inline void stp(ga_t a, ga_t p) {
    stl(a, p < GPAGE ? p : canon(p));
}

/* the last occurrence of n in h: the innermost bundle of a path (".app/Contents/MacOS/"), for an app inside
   another app's bundle (Adobe Help Center.app/Contents/MacOS/AhcRemind.app/...) */
static inline char *strrstr(const char *h, const char *n) {
    const char *r = 0, *p;
    size_t l = strlen(n);
    if (!l) return (char *)h;
    for (p = strstr(h, n); p; p = strstr(p + 1, n)) r = p;
    return (char *)r;
}

/* a guest address argument of a 64-bit program that no memory of its has (a library's preferred address over 4 GB) */
static inline int bad_addr(u64 a) {
    return WSZ == 8 && a != (u64)canon(ga_of(a));
}

/* an environment switch read once (diagnostics tested on hot paths: each window flush, timer arm, receive) */
#define ENV_ONCE(name)                         \
    ({                                         \
        static int v_ = -1;                    \
        if (v_ < 0) v_ = getenv(name) != NULL; \
        v_;                                    \
    })
void mem_init(void);

/* mem_alloc modes: mmap MAP_FIXED replaces, vm_allocate fixed does not; HPAGE: whole host pages (Mach vm_allocate);
 * LOW: anywhere below 4 GB (for code) */
enum { MEM_ANYWHERE = 0, MEM_FIXED = 1, MEM_FIXED_NOREPLACE = 2, MEM_ANYWHERE_HPAGE = 3, MEM_LOW = 4 };

#define REMOTE_LO 0xb0000000u /* mem.c: the remote arena */
#define REMOTE_HI 0xb8000000u
int mem_remote_arena(ga_t a);
/* allocate [addr, addr+len) (fixed) or anywhere at or above a hint: the guest address, or 0 */
ga_t mem_alloc(ga_t addr, ga_t len, int fixed);
ga_t mem_alloc_al(ga_t addr, ga_t len, ga_t al, int fixed); /* (at a multiple of al) */
ga_t mem_map_shm(int id, ga_t len, int rdonly);
int mem_unmap_shm(ga_t a);
void mem_free(ga_t addr, ga_t len);
int mem_mapped(ga_t addr, ga_t len); /* every 4 KB page of the range allocated */
int mem_region(ga_t addr, ga_t *start, ga_t *len); /* the allocated run at or above addr */
/* vm_map of a memory object: shared */
ga_t mem_map_object(u32 obj, ga_t addr, ga_t len, u64 off, int fixed);
u32 mem_strlen(ga_t a);
void mem_copyin(void *dst, ga_t a, size_t n);
void mem_copyout(ga_t a, const void *src, size_t n);
ga_t mem_take_host(void *src, ga_t len);
#define MEM_MAP_PRIVATE 0x100 /* (in prot: MAP_PRIVATE) */
ga_t mem_map_fd(ga_t addr, ga_t len, int prot, int fd, s64 off, int fixed);
int mem_protect(ga_t addr, ga_t len, int prot);
int mem_writable(ga_t addr, ga_t len);
/* (code made above 4 GB) */
u32 mem_code_enter(ga_t a);
void mem_code_changed(ga_t a, ga_t len), mem_code_high(ga_t a, ga_t len);
int mem_prot_fault(ga_t *pga, int guest_access, int is_write);
int mem_emu_allowed(ga_t a, u32 n, int wr, ga_t *bad);
int mem_prot_open(ga_t ga);

/* ---- the CPU (cpu.c) ---- */
typedef struct cpu {
    reg_t gpr[32];
    u64 fpr[32]; /* IEEE double bits */
    u8 vr[32][16]; /* AltiVec registers, big-endian byte order */
    reg_t lr, ctr;
    u32 cr, xer, fpscr, vscr, vrsave;
    u32 pc; /* (ppcx64: the low word, canon(pc) is the address) */
    /* lwarx reservation */
    reg_t resv_addr;
    reg_t resv_val;
    int resv;
    reg_t cthread; /* thread pointer (pthread_self) */
    u32 thread_port;
    /* leave the run loop (BB_KICK: an interrupt for Mac OS 9, bluebox.c) */
    volatile int stop;
    int exit_code;
    u64 ninsn;
    int nest; /* nested guest calls running (guest.c) */
    /* a nested call's r4 / f1 result */
    ga_t ret_r4;
    u64 ret_f1;
    u64 ret_f[6]; /* f1-f6 (64-bit: a CGRect, a CGAffineTransform) */
    reg_t ret_w3, ret_w4; /* r3, r4 whole (64-bit: a 64-bit integer, a CGPoint) */
    /* JIT: 1 + the FPR whose value gives FPSCR[FPRF], not folded in yet (0: none) */
    u32 fprf_pend;
    /* JIT: the host's rounding may follow FPSCR[RN] (not nearest): re-derived after C calls */
    u32 rnset;
    /* JIT: 1 = the host FPSR holds no scalar FP flags not yet folded (set by the fold; 0 by scalar FP code) */
    u32 fpclean;
    u64 pendp; /* JIT: &the pending-signals word (set on every entry) */
    /* JIT: the return stack (calls push the return pc and the code that goes on there) */
    u32 rs_idx;

    struct {
        u32 pc, pad;
        u64 host;
    } rs[64];

    /* waiting for the guest's exception server (gexc.c): thread_set_state applies */
    int exc_wait;
    /* JIT: a page-zero access's address (kept over the FPSCR fold) */
    reg_t pz_ea, pz_sv;
    volatile int sstep; /* a debugger's single step (dbg.h) */
    volatile int insc; /* in a system call (sys.c): its registers are all in here */
    struct bluebox *bb; /* a Classic thread (bluebox.c), else 0 */
    u32 msr, exc_srr1, exc_dar, exc_dsisr, exc_vec; /* the last exception, for the guest's exception server */
    /* from here on other threads write: guest_call's restore of the whole state stops before it */
    /* thread_set_state from another thread: setst_regs applied at its next check */
    volatile int setst;
    reg_t setst_regs[42]; /* (PPC_THREAD_STATE: srr0 srr1 r0-r31 cr xer lr ctr mq vrsave) */
    volatile int susp_req, parked, hsusp, susp_counted; /* thread_suspend from another guest thread (mach.c, sig.c) */
} cpu_t;

/* ---- the Classic Environment's kernel support (bluebox.c) ---- */
#define BB_KICK 2
extern int g_blue;
void bb_program(void);
void bb_main(cpu_t *c);
u32 bb_ba(u32 pc, u32 t);
int bb_stop(cpu_t *c);
void bb_rekick(cpu_t *c);
void bb_gone(cpu_t *c);
int bb_syscall(cpu_t *c, u32 num);
int bb_step(cpu_t *c, u32 insn);
void cpu_run(cpu_t *c);
/* the run loop while c->nest >= depth (0: until stop), signals delivered */
void cpu_run_until(cpu_t *c, int depth);
cpu_t *cpu_current(void); /* this thread's guest cpu (0 if none) */
int cpu_step(cpu_t *c); /* one instruction; 0 to go on */
const char *cpu_disasm_op(u32 insn); /* the instruction's mnemonic class (diagnostics) */
void cpu_dump(cpu_t *c, FILE *f);

/* ---- system calls and Mach (sys.c, mach.c) ---- */
void sys_call(cpu_t *c);
int sig_action(u32 sig, ga_t nsa, ga_t osa);
int sig_procmask(u32 how, ga_t set, ga_t oset);
int sig_altstack(ga_t ss, ga_t oss);
/* "sc": r0 = number */
int sig_return(cpu_t *c, ga_t uc, u32 style);
u32 sig_pending_mask(void);
u32 sig_get_mask(void);
void sig_set_mask(u32 m);
void sig_check(cpu_t *c);
void sig_park(cpu_t *c);
void sig_poke_state(void);
void sig_poke_susp(int d);
void sig_unpark(cpu_t *c);
int sig_susp_begin(cpu_t *c);
int sig_susp_end(cpu_t *c);
int sig_susp_begin(cpu_t *c);
int sig_susp_end(cpu_t *c);
int mach_trap(cpu_t *c, int n); /* negative r0; returns a kern_return_t */
void sys_init(const char *root);
u32 mach_new_port(void); /* a fresh port (receive + send right) */
void mach_note_cpu(cpu_t *c); /* the guest CPU running on a thread port (thread_get_state) */
u32 mach_thread_port(void); /* this host thread's port (remembered as ours) */
int attr_get(cpu_t *c, const char *hpath, int fd); /* getattrlist / fgetattrlist (attr.c) */
int attr_set(cpu_t *c, const char *hpath, int fd);
int attr_getdirentries(cpu_t *c, s64 *res); /* a fresh port name */
/* ---- semaphores and threads (sem.c, thread.c) ---- */
int mach_sem_signal(u32 name);
int mach_sem_trap(cpu_t *c, int n); /* traps -33..-39; -1 if n is not one */
int sys_semwait_signal(cpu_t *c); /* 0 or an errno */
void thr_register(u32 threadstart, u32 wqthread, ga_t pthsize);
ga_t thr_create(cpu_t *parent, ga_t func, reg_t farg, ga_t stack, ga_t upthread, ga_t flags);
int thr_workq(cpu_t *c, u32 op, reg_t item, u32 affinity, u32 prio); /* an errno, 0, or -1: registers set */
void thr_terminate(cpu_t *c, ga_t stackaddr, ga_t freesize, u32 port, u32 sem) __attribute__((noreturn));
/* a guest path as a host path: the PowerPC system's files come from the root folder */
const char *sys_path(const char *gpath, char *buf, size_t size);
const char *media_path(const char *g, char *t, size_t n); /* media.c */
void media_note_image(const char *name);
void media_fetch(const char *hpath);
const char *media_fetch_p(const char *hpath);
void media_attr(const char *hpath, unsigned cmn, unsigned vol, unsigned dir, unsigned file, unsigned fork);
u32 sys_brk_hint(void);
const char *sys_where(u32 addr, char *buf, size_t size); /* "image+offset" for a guest code address (diagnostics) */

/* ---- the commpage (commpage.c) ---- */
#define COMMPAGE_BASE 0xffff8000u
/* a patched guest function is one word, "host call | HC_RET", which returns to lr itself: the second word of the
   old two-word patch (blr) could fall on the next function (CGSAddButtonRegionInWindow is one instruction, and
   its blr overwrote CGSMoveWindowWithGroup's patch: Cocoa windows could not be moved) */
#define HC_RET 0x2000000u
void commpage_init(void);
void rtp_set_msgsend(u32 addr);
/* ---- library functions done natively (hle.c) ---- */
void hle_patch(const char *file, ga_t text_addr, u32 (*lookup)(void *ctx, const char *name), void *ctx);
void hle_dyld(ga_t dyld, int fd, u32 off);
int hle_call(cpu_t *c, u32 n); /* -1 if n is not one */
/* ---- guest library functions answered by the host (bridge.c) ---- */
int bridge_wants(const char *file);
void bridge_patch(const char *file, ga_t text_addr, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int bridge_call(cpu_t *c, u32 n);
/* ---- native code working with guest code (guest.c) ---- */
typedef void (*hook_fix_t)(cpu_t *c); /* at a hooked function's entry: may change arguments, hook_skip() */
typedef void (*hook_ret_t)(cpu_t *c, ga_t a0); /* at its return (a0: r3 at entry): may change the result */
void guest_init(void);
/* (the registers as they are: doubles in them, whole numbers) */
ga_t guest_callr(cpu_t *c, u32 fn, int n, const reg_t *args);
ga_t guest_call(cpu_t *c, u32 fn, int n, const ga_t *args); /* a nested call: r3 (r4 in c->ret_r4, f1 in c->ret_f1) */
u32 guest_sym(const char *lib, const char *sym); /* a loaded image's symbol (lib: its file name), 0 if none */
int guest_ncpu(void); /* processors the guest is told of (sys.c) */
u64 guest_memsize(void); /* bytes of memory the guest is told of (sys.c) */
void guest_note_image(const char *path, u32 text, u32 fileoff);
u32 guest_scratch(u32 n); /* per-thread guest memory, zeroed */
u32 guest_scratch_mark(void);
void guest_scratch_release(u32 mark);
void guest_thread_end(void);
u32 guest_strdup(const char *s); /* into scratch */
/* environ for a program to start, without this app's identity (ls.c; to be freed) */
char **env_without_identity(void);
/* a guest-callable address for a host function; 0 when all are used */
u32 guest_hostfn(void (*fn)(cpu_t *));
int guest_hostcall(cpu_t *c, u32 n); /* -1 if not one of guest.c's */
int hook_wants(const char *file);
void hook_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
void hook_skip64(u64 ret); /* (a 64-bit result) */
void hook_skip(ga_t ret); /* from a fix: return ret without running the function */
void hook_passthru(void); /* from a fix: no return callback for this call */
/* ---- the window server (cgs.c) ---- */
void cgs_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int cgs_call(cpu_t *c, u32 n);
int gl_wants(const char *file);
void gl_patch(const char *file, u32 text, u32 (*lookup)(void *ctx, const char *name), void *ctx);
int gl_call(cpu_t *c, u32 n);
int au_hostcall(cpu_t *c, u32 n);
/* CF objects across the boundary (guest.c) */
#include <CoreFoundation/CoreFoundation.h>
/* a new guest CF object (strings, numbers, booleans, arrays, dictionaries) */
ga_t guest_cf_from_native(cpu_t *c, CFTypeRef o);
CFStringRef guest_cfstring_native(cpu_t *c, ga_t gs);
ga_t guest_cfstring_from_utf16(cpu_t *c, CFStringRef s);
CFStringRef guest_cfstring_to_utf16(cpu_t *c, ga_t gs);
void guest_cf_release(cpu_t *c, ga_t o);
ga_t guest_cf_dict_new(cpu_t *c);
void guest_cf_dict_set(cpu_t *c, ga_t d, ga_t k, ga_t v);
ga_t guest_cf_str(cpu_t *c, const char *s);
ga_t guest_cf_bool(int v);
/* a symbol's image-relative value, 0 if none */
u32 sys_macho_sym(int fd, u32 fileoff, const char *sym);
int commpage_call(cpu_t *c, u32 n); /* opcode-1 host call n from a commpage routine */

/* ---- loading (loader.c) ---- */
typedef struct image {
    u32 mh; /* guest address of the mach_header */
    u32 entry; /* LC_UNIXTHREAD srr0, 0 if none */
    u32 slide;
    int has_mh;
    char dylinker[1024]; /* LC_LOAD_DYLINKER, "" if none */
} image_t;

int load_macho(const char *path, image_t *img, int is_dylinker);
u32 setup_stack(int argc, char **argv, char **envp, const char *exec_path, u32 mh);

/* ---- diagnostics ---- */
/* PPCX_FP=g4: architected FPSCR/NaN behaviour instead of SL Rosetta's */
extern int g_fp_g4;
extern char g_exe_path[1024]; /* the guest program (realpath) */
extern int g_trace; /* PPCX_TRACE: 1 syscalls, 2 + instructions */
/* (no lock: the GC suspends threads anywhere) */
void trace_out(const char *f, ...) __attribute__((format(printf, 1, 2)));
#define TR(lvl, ...)                                  \
    do {                                              \
        if (g_trace >= (lvl)) trace_out(__VA_ARGS__); \
    } while (0)
void fatal(cpu_t *c, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
/* e2e.c: what the end-to-end tests read (PPCX_E2E_DIR) */
void e2e_event_fetch(void);
void e2e_audio_out(int src, const float *lr, u32 n);
void e2e_audio_guest(int src, u32 frames, double rate);
void e2e_gl_swap(void);
void e2e_gl_frame(const unsigned char *rgba, int w, int h);

int guest_tiger(void), guest_leopard(void);
const char *guest_kversion(void);
const char *svc_prefix(void), *svc_name(const char *);
int svc_is_agent(const char *);
#endif
