/* The JIT (tier 1): guest code translated block by block into arm64 code.
     - a block is straight-line guest code up to a branch (at most JIT_MAXB instructions); it is called
       as block(cpu, guest memory base) and returns with cpu->pc set to the next guest pc.
     - x19 holds the cpu, x20 the guest memory base. Guest registers live in cpu_t (loaded and stored
       per instruction: no register allocation yet).
     - native: integer arithmetic and logic (with CR0 and XER CA where the instruction sets them),
       rotates and shifts, compares, loads and stores (byte-swapped, page zero checked), mfspr/mtspr of
       LR/CTR/XER, mfcr/mtcrf, and every branch form. Anything else (FP, AltiVec, sc, host calls, cr
       logic, OE forms...) runs in the interpreter for that instruction; the block ends after one that
       may move the pc itself.
     - a fault in a block's load or store: a side table gives the guest pc of the host instruction,
       and the fault goes to the guest as from the interpreter (cpu.c).
     - icbi and ppcx's own code patches drop the blocks of that code.
   PPCX_JIT=0 runs everything in the interpreter. PPCX_JITSTATS=1 prints counts at exit. */
#include "ppcx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <pthread.h>
#include <signal.h>
#include <sched.h>
#include <unistd.h>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>
#include <setjmp.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

#define JIT_MAXB 64
#define ARENA (1024u << 20)
/* The arena is filled part by part (blocks branch directly to the stubs, so each part has its own copy in reach). When
   all are full the oldest is emptied and filled again (evict): Mac OS 9's 68k emulator writes new code all the time,
   some 10 MB of translations each time a program starts, and what came after the arena was full used to stay with the
   interpreter. PPCX_JITMB=n: an arena of n MB. */
#define NPART 256 /* (many: a waiting thread keeps the parts its callers are in, and Classic has some 30 threads) */
typedef void (*block_fn)(cpu_t *, u8 *);

typedef struct {
    u32 pc;
    block_fn fn;
} jent_t;

#define HBITS 20
/* direct-mapped by pc (16-byte entries: read with one ldp) */
static jent_t g_block_cache[1 << HBITS] __attribute__((aligned(16)));
static pthread_mutex_t g_jit_lock = PTHREAD_MUTEX_INITIALIZER;

/* (the child may start without the right to execute the JIT's code, once in thousands of forks: SIGBUS at its first
 * return there) */
void jit_fork(int ph) {
    if (ph == 0)
        pthread_mutex_lock(&g_jit_lock);
    else if (ph == 1)
        pthread_mutex_unlock(&g_jit_lock);
    else {
        pthread_mutex_init(&g_jit_lock, 0);
        pthread_jit_write_protect_np(1);
    }
}

static u8 *g_arena;
static int g_jit_enabled = -1;
static u32 g_code_lo = 0xffffffffu, g_code_hi; /* the guest code translated so far */
static unsigned long g_nblocks, g_ninsn_native, g_ninsn_interp, g_lookups_miss, g_refound, g_invscans;
/* every block translated, by pc (open addressing; pc 1 marks a deleted slot): the direct-mapped table above
   is only a cache in front of it, so a block pushed out of the cache by another with the same hash is
   found again here instead of being translated anew (a big app has far more blocks than the cache) */
static jent_t *g_all_blocks;
static size_t g_all_blocks_cap, g_nall_blocks;
static u8 g_codepg[1u << 20 >> 3]; /* guest 4 KB pages that hold translated code */
/* the same for each 32-byte line (zero-fill memory, mostly never touched) */
static u8 g_codeln[1u << 24];

static size_t all_slot(u32 pc) {
    return (size_t)((pc >> 2) * 2654435761u) & (g_all_blocks_cap - 1);
}

static block_fn all_find(u32 pc) {
    size_t i;
    if (!g_all_blocks_cap) return 0;
    for (i = all_slot(pc); g_all_blocks[i].pc; i = (i + 1) & (g_all_blocks_cap - 1))
        if (g_all_blocks[i].pc == pc) return g_all_blocks[i].fn;
    return 0;
}

static void all_put(u32 pc, block_fn fn) {
    size_t i;
    if ((g_nall_blocks + 1) * 2 > g_all_blocks_cap) { /* grow (deleted slots dropped) */
        jent_t *o = g_all_blocks;
        size_t oc = g_all_blocks_cap, k, live = 0;
        for (k = 0; k < oc; k++) live += o[k].pc > 1;
        g_all_blocks_cap = !oc ? 1 << 16 : live * 4 > oc ? oc * 2 : oc;
        g_all_blocks = calloc(g_all_blocks_cap, sizeof *g_all_blocks);
        g_nall_blocks = 0;
        for (k = 0; k < oc; k++)
            if (o[k].pc > 1) {
                for (i = all_slot(o[k].pc); g_all_blocks[i].pc; i = (i + 1) & (g_all_blocks_cap - 1)) {}
                g_all_blocks[i] = o[k];
                g_nall_blocks++;
            }
        free(o);
    }
    for (i = all_slot(pc); g_all_blocks[i].pc > 1 && g_all_blocks[i].pc != pc; i = (i + 1) & (g_all_blocks_cap - 1));
    if (g_all_blocks[i].pc != pc) g_nall_blocks++;
    g_all_blocks[i].pc = pc;
    g_all_blocks[i].fn = fn;
}

static void all_del(u32 pc) {
    size_t i;
    if (!g_all_blocks_cap) return;
    for (i = all_slot(pc); g_all_blocks[i].pc; i = (i + 1) & (g_all_blocks_cap - 1))
        if (g_all_blocks[i].pc == pc) {
            g_all_blocks[i].pc = 1;
            return;
        }
}

/* the side table: host code ranges of loads and stores -> guest pc */
typedef struct {
    u32 hoff, gpc;
} fmap_t;

static struct {
    size_t used;
    fmap_t *fmap;
    size_t nfmap;
    /* bmap: each block's host offset -> its guest pc (in arena order), for the profiler */
    fmap_t *bmap;
    size_t nbmap;
} g_parts[NPART];

static size_t g_partsz = ARENA / NPART;
static int g_part, g_nparts = NPART;
static unsigned long g_evicted, g_pinned;
#define CAPFMAP (g_partsz / 16) /* (a load or store takes more than 16 bytes; the memory is only used when touched) */

/* Guest registers kept in host registers while guest code runs in the JIT (all blocks alike, so a chained
   jump needs no saving): r0 r1 r3-r10 r30 r31 in x21-x28, x13-x15, x17. The cpu_t copies are written at
   every way out to C (the exit stub, helper calls) and read back after; a fault copies them from the
   host context (jit_fault_pc). */
#define NMAP 12
static const u8 g_mapg[NMAP] = {1, 3, 4, 5, 6, 7, 8, 31, 0, 9, 10, 30};
static const u8 g_maph[NMAP] = {21, 22, 23, 24, 25, 26, 27, 28, 13, 14, 15, 17};
static signed char g_host[32]; /* guest register -> host register, or -1 */
/* the newest copy of enter that is finished (other threads use it while one is being made) */
static u32 *g_enter_ready;
static u32 *g_enter, *g_exit, *g_dyn, *g_pagezero_stub, *g_look, *g_link, *g_fold; /* the stubs */
/* fold with the host's rounding put back to nearest (before C); the rounding from RN again */
static u32 *g_foldc, *g_rnapply;
/* each copy of the stubs: where each begins (the profiler) */
static u32 *g_stub_starts[NPART][8];
/* FPSR flags (IOC DZC OFC UFC IXC) -> FPSCR exception bits */
static u32 *g_fptab, *g_fold_adr;
void jit_stats(void);
static void stats_sig(int s);

/* Is the JIT on? The first call sets it up: register map, code memory, the common ways out, and the cache of
   blocks. PPCX_JIT=0: everything in the interpreter. */
int jit_on(void) {
    if (g_jit_enabled < 0) {
        const char *e = getenv("PPCX_JIT");
        g_jit_enabled = !e || atoi(e) != 0;
        {
            int i;
            memset(g_host, -1, sizeof g_host);
            for (i = 0; i < NMAP; i++) g_host[g_mapg[i]] = (signed char)g_maph[i];
        }
        if (g_jit_enabled) {
            g_arena = mmap(0, ARENA, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (g_arena == MAP_FAILED) {
                fprintf(stderr, "ppcx: JIT code memory: off\n");
                g_arena = 0;
                g_jit_enabled = 0;
            }
            if (getenv("PPCX_JITMB")) {
                int mb = atoi(getenv("PPCX_JITMB"));
                if (mb >= 4 && mb <= 1024) {
                    g_nparts = mb * 4 < NPART ? mb * 4 : NPART;
                    g_partsz = ((size_t)mb << 20) / (size_t)g_nparts;
                }
            }
            /* (Classic goes round and round; in 128 MB every block can branch straight to every other) */
            else if (g_blue)
                g_partsz = (128u << 20) / NPART;
            if (getenv("PPCX_JITSTATS") || getenv("PPCX_JITMAP")) {
                atexit(jit_stats);
                signal(SIGTERM, stats_sig);
                signal(SIGALRM, stats_sig);
            }
        }
    }
    return g_jit_enabled;
}

/* ---------------- the arm64 emitter ---------------- */
/* what is known while one block is translated */
typedef struct {
    u32 *p, *start, *end; /* where the next host instruction goes; the block's room */
    u32 gpc; /* the block's first guest instruction */
    fmap_t fm[JIT_MAXB * 2]; /* which guest instruction each host load and store belongs to */
    int nfm;
    /* the CR field the host's flags still hold and whether that compare was signed: of this instruction (lcf, lsg) and
       of the one before (plcf, plsg); -1: none */
    int lcf, lsg, plcf, plsg;
    u32 ipc; /* the guest instruction being translated */
    int force; /* the way out checks for signals even if it is a forward branch */
    int fpok; /* the rounding mode is known to be right in this block (fp_guard_block) */
    u32 *fprf_at; /* the last note for FPRF (fprf_later), made nops by the next one */
    /* FPRs kept in d8-d15: the slot of each FPR and the FPR in each slot (-1: none), the slot to give up next, and a
       bit for each slot this instruction reads */
    signed char fslot[32];
    signed char sguest[8];
    int snext, spin;
    signed char sslot[32], sguest2[8]; /* the same for their single-precision copies in s16-s23 */
    int snext2, spin2;
    int vrun; /* in a run of vector float operations (vrun_close) */
    signed char vc[32], vcg[8]; /* the same as fslot and sguest for vector registers; vcn: the slot to give up next */
    int vcn;
    int fpmark; /* cpu->fpclean already cleared since the block's start or its last fold */
    int nopz; /* 64-bit: the address is at or above the stack pointer, no need to check it (pz_check) */
} em_t;

static void vrun_close(em_t *e);
static void fold_now(em_t *e);
static void fp_dirty(em_t *e);

/* Emits one arm64 instruction. */
static void E(em_t *e, u32 w) {
    if (e->p < e->end) *e->p++ = w;
}

static int rnjit_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_RNJIT");
    return on;
}

#define CPUOFF(f) ((u32)offsetof(cpu_t, f))
#define X_CPU 19
#define X_MEM 20

enum { W0 = 0, W1, W2, W3, W4, W5, W6, W7, W8, W9, W10, W11, W12 };

#define WZR 31

static void ldr_w(em_t *e, int rt, u32 off) {
    E(e, 0xB9400000u | ((off / 4) << 10) | (X_CPU << 5) | (u32)rt);
}

static void str_w(em_t *e, int rt, u32 off) {
    E(e, 0xB9000000u | ((off / 4) << 10) | (X_CPU << 5) | (u32)rt);
}

static void mov_w(em_t *e, int d, int m);
/* 64-bit programs (ppcx64): a guest register is a whole x register. The "_r" forms below work on a whole guest register
   in either build (in the 32-bit one they are the "_w" ones); an instruction that works on words uses "_w", whose
   result has a zero high half, as the PowerPC's has. An address stays in x8 whole for pz_check and is used by its low
   word (uxtw). */
#define SF (WSZ == 8 ? 0x80000000u : 0u)
#define GOFF(g) (CPUOFF(gpr) + WSZ * (u32)(g))

static void ldr_x(em_t *e, int rt, u32 off) {
    E(e, 0xF9400000u | ((off / 8) << 10) | (X_CPU << 5) | (u32)rt);
}

static void str_x(em_t *e, int rt, u32 off) {
    E(e, 0xF9000000u | ((off / 8) << 10) | (X_CPU << 5) | (u32)rt);
}

static void ldr_r(em_t *e, int rt, u32 off) {
    if (WSZ == 8)
        ldr_x(e, rt, off);
    else
        ldr_w(e, rt, off);
}

static void str_r(em_t *e, int rt, u32 off) {
    if (WSZ == 8)
        str_x(e, rt, off);
    else
        str_w(e, rt, off);
}

static void mov_r(em_t *e, int d, int m);

static void load_guest_reg(em_t *e, int rt, int g) {
    if (g_host[g] >= 0)
        mov_r(e, rt, g_host[g]);
    else
        ldr_r(e, rt, GOFF(g));
}

static void store_guest_reg(em_t *e, int rt, int g) {
    if (g_host[g] >= 0)
        mov_r(e, g_host[g], rt);
    else
        str_r(e, rt, GOFF(g));
}

static void fc_reset(em_t *e);
static void sc_reset(em_t *e);

static void flush(em_t *e, int clear) {
    int i;
    (void)clear;
    for (i = 0; i < NMAP; i++) str_r(e, g_maph[i], GOFF(g_mapg[i]));
    /* bl fold: the FPSCR brought up to date (see make_stubs) */
    if (g_fold) E(e, 0x94000000u | (u32)(((g_foldc ? g_foldc : g_fold) - e->p) & 0x3ffffff));
    e->fpmark = 0;
}

/* (the host FPSR is cleared too: its sticky flags then stand only for native FP ops since the guest's FPSCR was
   last in C's hands, so the FP ops need no msr each: they OR the flags so far into the FPSCR, as the PowerPC's
   own sticky bits) */
static void reload(em_t *e) {
    int i;
    for (i = 0; i < NMAP; i++) ldr_r(e, g_maph[i], GOFF(g_mapg[i]));
    E(e, 0xD51B443Fu);
    /* (bl rnapply: the guest's rounding again, when it is not nearest) */
    if (g_rnapply) E(e, 0x94000000u | (u32)((g_rnapply - e->p) & 0x3ffffff));
}

static void movi(em_t *e, int rd, u32 v) { /* w register = 32-bit constant */
    /* movn */
    if ((v & 0xffff0000u) == 0xffff0000u) {
        E(e, 0x12800000u | ((~v & 0xffff) << 5) | (u32)rd);
        return;
    }
    E(e, 0x52800000u | ((v & 0xffff) << 5) | (u32)rd);
    if (v >> 16) E(e, 0x72A00000u | ((v >> 16) << 5) | (u32)rd);
}

static void movx(em_t *e, int rd, u64 v) { /* x register = 64-bit constant */
    int k;
    E(e, 0xD2800000u | ((u32)(v & 0xffff) << 5) | (u32)rd);
    for (k = 1; k < 4; k++)
        if ((v >> (16 * k)) & 0xffff)
            E(e, 0xF2800000u | ((u32)k << 21) | ((u32)((v >> (16 * k)) & 0xffff) << 5) | (u32)rd);
}

#define R3(op, d, n, m) E(e, (op) | ((u32)(m) << 16) | ((u32)(n) << 5) | (u32)(d))

static void add_w(em_t *e, int d, int n, int m) {
    R3(0x0B000000u, d, n, m);
}

static void adds_w(em_t *e, int d, int n, int m) {
    R3(0x2B000000u, d, n, m);
}

static void adcs_w(em_t *e, int d, int n, int m) {
    R3(0x3A000000u, d, n, m);
}

static void sub_w(em_t *e, int d, int n, int m) {
    R3(0x4B000000u, d, n, m);
}

static void subs_w(em_t *e, int d, int n, int m) {
    R3(0x6B000000u, d, n, m);
}

static void and_w(em_t *e, int d, int n, int m) {
    R3(0x0A000000u, d, n, m);
}

static void orr_w(em_t *e, int d, int n, int m) {
    R3(0x2A000000u, d, n, m);
}

static void eor_w(em_t *e, int d, int n, int m) {
    R3(0x4A000000u, d, n, m);
}

static void bic_w(em_t *e, int d, int n, int m) {
    R3(0x0A200000u, d, n, m);
}

static void orn_w(em_t *e, int d, int n, int m) {
    R3(0x2A200000u, d, n, m);
}

static void eon_w(em_t *e, int d, int n, int m) {
    R3(0x4A200000u, d, n, m);
}

static void mov_w(em_t *e, int d, int m) {
    orr_w(e, d, WZR, m);
}

static void mul_w(em_t *e, int d, int n, int m) {
    E(e, 0x1B000000u | ((u32)m << 16) | (31u << 10) | ((u32)n << 5) | (u32)d);
}

static void smull(em_t *e, int d, int n, int m) {
    E(e, 0x9B200000u | ((u32)m << 16) | (31u << 10) | ((u32)n << 5) | (u32)d);
}

static void umull(em_t *e, int d, int n, int m) {
    E(e, 0x9BA00000u | ((u32)m << 16) | (31u << 10) | ((u32)n << 5) | (u32)d);
}

/* lsr xd, xn, #32 */
static void lsr_x32(em_t *e, int d, int n) {
    E(e, 0xD360FC00u | ((u32)n << 5) | (u32)d);
}

static void sdiv_w(em_t *e, int d, int n, int m) {
    R3(0x1AC00C00u, d, n, m);
}

static void udiv_w(em_t *e, int d, int n, int m) {
    R3(0x1AC00800u, d, n, m);
}

static void lslv_x(em_t *e, int d, int n, int m) {
    R3(0x9AC02000u, d, n, m);
}

static void lsrv_x(em_t *e, int d, int n, int m) {
    R3(0x9AC02400u, d, n, m);
}

static void asrv_x(em_t *e, int d, int n, int m) {
    R3(0x9AC02800u, d, n, m);
}

static void rorv_w(em_t *e, int d, int n, int m) {
    R3(0x1AC02C00u, d, n, m);
}

/* extr */
static void ror_w(em_t *e, int d, int n, int sh) {
    E(e, 0x13800000u | ((u32)n << 16) | ((u32)(sh & 31) << 10) | ((u32)n << 5) | (u32)d);
}

static void clz_w(em_t *e, int d, int n) {
    E(e, 0x5AC01000u | ((u32)n << 5) | (u32)d);
}

static void rev_w(em_t *e, int d, int n) {
    E(e, 0x5AC00800u | ((u32)n << 5) | (u32)d);
}

static void rev16_w(em_t *e, int d, int n) {
    E(e, 0x5AC00400u | ((u32)n << 5) | (u32)d);
}

static void sxtb_w(em_t *e, int d, int n) {
    E(e, 0x13001C00u | ((u32)n << 5) | (u32)d);
}

static void sxth_w(em_t *e, int d, int n) {
    E(e, 0x13003C00u | ((u32)n << 5) | (u32)d);
}

static void uxth_w(em_t *e, int d, int n) {
    E(e, 0x53003C00u | ((u32)n << 5) | (u32)d);
}

static void sxtw_x(em_t *e, int d, int n) {
    E(e, 0x93407C00u | ((u32)n << 5) | (u32)d);
}

static void cmp_w(em_t *e, int n, int m) {
    subs_w(e, WZR, n, m);
}

static void cmpi_w(em_t *e, int n, u32 imm12) {
    E(e, 0x7100001Fu | (imm12 << 10) | ((u32)n << 5));
}

static void addi_w(em_t *e, int d, int n, u32 imm12) {
    E(e, 0x11000000u | (imm12 << 10) | ((u32)n << 5) | (u32)d);
}

static void subi_w(em_t *e, int d, int n, u32 imm12) {
    E(e, 0x51000000u | (imm12 << 10) | ((u32)n << 5) | (u32)d);
}

static void add_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x0B000000u, d, n, m);
}

static void adds_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x2B000000u, d, n, m);
}

static void adcs_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x3A000000u, d, n, m);
}

static void sub_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x4B000000u, d, n, m);
}

static void subs_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x6B000000u, d, n, m);
}

static void and_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x0A000000u, d, n, m);
}

static void orr_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x2A000000u, d, n, m);
}

static void eor_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x4A000000u, d, n, m);
}

static void bic_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x0A200000u, d, n, m);
}

static void orn_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x2A200000u, d, n, m);
}

static void eon_r(em_t *e, int d, int n, int m) {
    R3(SF | 0x4A200000u, d, n, m);
}

static void mov_r(em_t *e, int d, int m) {
    orr_r(e, d, WZR, m);
}

static void mul_r(em_t *e, int d, int n, int m) {
    E(e, SF | 0x1B000000u | ((u32)m << 16) | (31u << 10) | ((u32)n << 5) | (u32)d);
}

static void movs_r(em_t *e, int rd, s32 v) { /* a guest register = a constant, sign-extended */
    if (WSZ == 4 || v >= 0) {
        movi(e, rd, (u32)v);
        return;
    }
    /* movn */
    if ((u32)v >> 16 == 0xffff) {
        E(e, 0x92800000u | ((~(u32)v & 0xffff) << 5) | (u32)rd);
        return;
    }
    E(e, 0x92A00000u | ((~(u32)v >> 16) << 5) | (u32)rd);
    E(e, 0xF2800000u | (((u32)v & 0xffff) << 5) | (u32)rd);
}

static void rev_x(em_t *e, int d, int n) {
    E(e, 0xDAC00C00u | ((u32)n << 5) | (u32)d);
}

static void ubfm_x(em_t *e, int d, int n, int r, int s) {
    E(e, 0xD3400000u | ((u32)r << 16) | ((u32)s << 10) | ((u32)n << 5) | (u32)d);
}

static void lsr_xi(em_t *e, int d, int n, int sh) {
    ubfm_x(e, d, n, sh, 63);
}

static void lsl_xi(em_t *e, int d, int n, int sh) {
    ubfm_x(e, d, n, (64 - sh) & 63, 63 - sh);
}

static void asr_xi(em_t *e, int d, int n, int sh) {
    E(e, 0x9340FC00u | ((u32)sh << 16) | ((u32)n << 5) | (u32)d);
}

static void ror_xi(em_t *e, int d, int n, int sh) {
    E(e, 0x93C00000u | ((u32)n << 16) | ((u32)(sh & 63) << 10) | ((u32)n << 5) | (u32)d);
}

static void csel_x(em_t *e, int d, int n, int m, int cond) {
    E(e, 0x9A800000u | ((u32)m << 16) | ((u32)cond << 12) | ((u32)n << 5) | (u32)d);
}

static void set_lr(em_t *e, u32 ret) {
    if (WSZ == 8)
        movx(e, W9, canon(ret));
    else
        movi(e, W9, ret);
    str_r(e, W9, CPUOFF(lr));
}

enum { EQ = 0, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE };

static void cset(em_t *e, int d, int cond) {
    E(e, 0x1A9F07E0u | ((u32)(cond ^ 1) << 12) | (u32)d);
}

static void bfi_w(em_t *e, int d, int n, int lsb, int width) {
    E(e, 0x33000000u | ((u32)((32 - lsb) & 31) << 16) | ((u32)(width - 1) << 10) | ((u32)n << 5) | (u32)d);
}

static void ubfx_w(em_t *e, int d, int n, int lsb, int width) {
    E(e, 0x53000000u | ((u32)lsb << 16) | ((u32)(lsb + width - 1) << 10) | ((u32)n << 5) | (u32)d);
}

static void lsl_wi(em_t *e, int d, int n, int sh) {
    E(e, 0x53000000u | ((u32)((32 - sh) & 31) << 16) | ((u32)(31 - sh) << 10) | ((u32)n << 5) | (u32)d);
}

static void lsr_wi(em_t *e, int d, int n, int sh) {
    ubfx_w(e, d, n, sh, 32 - sh);
}

/* patched later */
static u32 *bcond_here(em_t *e, int cond) {
    u32 *p = e->p;
    E(e, 0x54000000u | (u32)cond);
    return p;
}

static u32 *cbz_here(em_t *e, int rt, int nz) {
    u32 *p = e->p;
    E(e, (nz ? 0x35000000u : 0x34000000u) | (u32)rt);
    return p;
}

static u32 *cbz_r(em_t *e, int rt, int nz) {
    u32 *p = cbz_here(e, rt, nz);
    if (p < e->end) *p |= SF;
    return p;
}

static void patch19(u32 *at, u32 *to) {
    s32 d = (s32)(to - at);
    *at |= ((u32)d & 0x7ffff) << 5;
}

/* blr x16 */
static void call(em_t *e, void *fn) {
    movx(e, 16, (u64)(uintptr_t)fn);
    E(e, 0xD63F0200u);
}

static void restore_frame(em_t *e) {
    E(e, 0xA94153F3u);
    E(e, 0xA9425BF5u);
    E(e, 0xA94363F7u);
    E(e, 0xA9446BF9u);
    E(e, 0xA94573FBu);
    E(e, 0xA8C67BFDu);
}

static void b_to(em_t *e, u32 *to) {
    E(e, 0x14000000u | (u32)((to - e->p) & 0x3ffffff));
}

/* back to C: the exit stub writes the mapped registers */
static void epilogue(em_t *e) {
    b_to(e, g_exit);
}

static void set_pc(em_t *e, u32 pc) {
    movi(e, W9, pc);
    str_w(e, W9, CPUOFF(pc));
}

/* chaining: at an exit to a known pc, go straight into that block when the table has it (the entry
   read pc, fn, pc again: a translation of another pc into the same entry in between is seen), unless a
   signal is pending or the cpu is to stop. PPCX_NOCHAIN=1: always back to the dispatcher. */
volatile u32 *sig_pending_word(void);
static int g_chain = -1, g_dlink = -1, g_fuse = -1;

static int dlink_on(void) {
    if (g_chain < 0) g_chain = !getenv("PPCX_NOCHAIN");
    if (g_dlink < 0) g_dlink = !getenv("PPCX_NOLINK");
    return g_chain && g_dlink;
}

/* a pending signal or a stop: a branch to patch (to the way out) */
static u32 *attn_check(em_t *e) {
    E(e, 0xF9400000u | ((CPUOFF(pendp) / 8) << 10) | (X_CPU << 5) | 12); /* ldr x12, [x19, pendp] */
    E(e, 0xB940018Cu); /* ldr w12, [x12] */
    ldr_w(e, W11, CPUOFF(stop));
    orr_w(e, W12, W12, W11);
    return cbz_here(e, W12, 1);
}

/* Emits the end of a block that goes on at guest address pc: straight into that block if it is translated already
   (or is linked later, jit_link), else back to the dispatcher. */
static void exit_to(em_t *e, u32 pc) {
    u32 *nt[5];
    int n = 0, k;
    if (g_chain < 0) g_chain = !getenv("PPCX_NOCHAIN");
    if (g_dlink < 0) g_dlink = !getenv("PPCX_NOLINK");
    /* straight into the next block (its body), registers as they are: */
    if (g_chain) {
        /* a loop on this block: straight back to its start unless a signal or stop */
        if (pc == e->gpc) {
            movx(e, 12, (u64)(uintptr_t)sig_pending_word());
            E(e, 0xB940018Cu);
            nt[n++] = cbz_here(e, W12, 1);
            ldr_w(e, W12, CPUOFF(stop));
            nt[n++] = cbz_here(e, W12, 1);
            E(e, 0x14000000u | (u32)((e->start - e->p) & 0x3ffffff));
            for (k = 0; k < n; k++) patch19(nt[k], e->p);
            set_pc(e, pc);
            epilogue(e);
            return;
        }
        if (g_dlink) {
            /* a direct link: the signal and stop checks, then one branch that jit_link patches to go straight
               to the target block once it exists (until then to the linking stub). No table look-up: every
               block exit took a hashed look-up in a 16 MB table, the hottest code under Build-a-lot 2. */
            /* Only backward branches and the code a return comes back to check: every loop has one of
               those, and a forward branch skips the three loads. */
            u32 *site, *unl;
            if (pc <= e->ipc || e->force) nt[n++] = attn_check(e);
            /* b (patched below: to unl) */
            site = e->p;
            E(e, 0x14000000u);
            for (k = 0; k < n; k++) patch19(nt[k], e->p);
            /* a signal or stop: out */
            set_pc(e, pc);
            epilogue(e);
            unl = e->p;
            *site = 0x14000000u | (u32)((unl - site) & 0x3ffffff);
            /* adr x6, site */
            movi(e, W5, pc);
            E(e, 0x10000006u | ((u32)(((site - e->p) * 4) & 3) << 29) |
                     ((u32)((((site - e->p) * 4) >> 2) & 0x7ffff) << 5));
            b_to(e, g_link);
            return;
        }
        /* the look-up stub gives x16 = its code, or 0 (not there, a signal, stop) */
        movi(e, W5, pc);
        E(e, 0x94000000u | (u32)((g_look - e->p) & 0x3ffffff)); /* bl look */
        /* cbz x16 -> out */
        E(e, 0xB4000010u);
        nt[n++] = e->p - 1;
        E(e, 0xD61F0200u); /* br x16 (a branch site of its own: predicted per exit) */
        for (k = 0; k < n; k++) patch19(nt[k], e->p);
        str_w(e, W5, CPUOFF(pc));
        epilogue(e);
        return;
    }
    set_pc(e, pc);
    epilogue(e);
}

static void note_fault(em_t *e, u32 gpc) {
    if (e->nfm < JIT_MAXB * 2) {
        e->fm[e->nfm].hoff = (u32)(e->p - e->start);
        e->fm[e->nfm].gpc = gpc;
        e->nfm++;
    }
}

static void cr_from_flags(em_t *e, int f, int sgn);

static void crf_store(em_t *e, int f, int v) { /* cr field f = w(v) (4 bits), SO from XER */
    ldr_w(e, W12, CPUOFF(xer));
    lsr_wi(e, W12, W12, 31);
    orr_w(e, v, v, W12);
    ldr_w(e, W11, CPUOFF(cr));
    bfi_w(e, W11, v, 28 - 4 * f, 4);
    str_w(e, W11, CPUOFF(cr));
}

/* the CR field from the host flags of a compare: 8 (lt), 4 (gt) or 2 (eq), with SO */
static void cr_from_flags(em_t *e, int f, int sgn) {
    /* mov w10, #4; mov w11, #8 */
    E(e, 0x5280008Au);
    E(e, 0x5280010Bu);
    E(e, 0x1A8A016Au | ((u32)(sgn ? LT : CC) << 12)); /* csel w10, w11, w10, lt/lo */
    E(e, 0x5280004Bu); /* mov w11, #2 */
    E(e, 0x1A8A016Au | ((u32)EQ << 12)); /* csel w10, w11, w10, eq */
    crf_store(e, f, W10); /* (sets no flags: a bc right after tests the compare's) */
    e->lcf = f;
    e->lsg = sgn;
}

/* (sf: whole registers) */
static void cmpr_to_cr(em_t *e, int f, int n, int m, int sgn, u32 sf) {
    E(e, sf | 0x6B00001Fu | ((u32)m << 16) | ((u32)n << 5));
    cr_from_flags(e, f, sgn);
}

static void cmpimm_to_cr(em_t *e, int f, int n, s32 v, int sgn, u32 sf) { /* compare w(n) with an immediate */
    if (v >= 0 && v < 4096)
        E(e, sf | 0x7100001Fu | ((u32)v << 10) | ((u32)n << 5)); /* cmp w(n), #v */
    else if (v < 0 && v > -4096)
        E(e, sf | 0x3100001Fu | ((u32)-v << 10) | ((u32)n << 5)); /* cmn w(n), #-v */
    else {
        movs_r(e, W1, v);
        cmpr_to_cr(e, f, n, W1, sgn, sf);
        return;
    }
    cr_from_flags(e, f, sgn);
}

static void cr0_of(em_t *e, int r) {
    cmpr_to_cr(e, 0, r, WZR, 1, SF);
}

static void ca_from_carry(em_t *e) { /* XER CA = the host carry flag */
    cset(e, W10, CS);
    ldr_w(e, W11, CPUOFF(xer));
    bfi_w(e, W11, W10, 29, 1);
    str_w(e, W11, CPUOFF(xer));
}

static void carry_from_ca(em_t *e) { /* the host carry flag = XER CA */
    ldr_w(e, W10, CPUOFF(xer));
    ubfx_w(e, W10, W10, 29, 1);
    cmpi_w(e, W10, 1);
}

static void ra_or_zero(em_t *e, int d, int ra) {
    if (ra)
        load_guest_reg(e, d, ra);
    else
        mov_r(e, d, WZR);
}

static u32 rotate_mask(u32 mb, u32 me) {
    u32 m1 = 0xffffffffu >> mb, m2 = me == 31 ? 0xffffffffu : ~(0xffffffffu >> (me + 1));
    return mb <= me ? (m1 & m2) : (m1 | m2);
}

/* ---- guest registers straight in host registers (the mapped ones), no copies through w0/w1 ---- */
/* a host register holding guest g (tmp loaded if unmapped) */
static int guest_reg_src(em_t *e, int g, int tmp) {
    if (g_host[g] >= 0) return g_host[g];
    ldr_r(e, tmp, GOFF(g));
    return tmp;
}

/* where to compute guest g */
static int guest_reg_dst(int g, int tmp) {
    return g_host[g] >= 0 ? g_host[g] : tmp;
}

static void guest_reg_put(em_t *e, int g, int r) { /* guest g = w(r) (r from gdst: a store if unmapped) */
    if (g_host[g] < 0)
        str_r(e, r, GOFF(g));
    else if (g_host[g] != r)
        mov_r(e, g_host[g], r);
}

static void addimm(em_t *e, int d, int n, s32 v) { /* w(d) = w(n) + v (w1 may be used) */
    if (v == 0) {
        if (d != n) mov_r(e, d, n);
        return;
    }
    if (v > 0 && v < 4096) {
        E(e, SF | 0x11000000u | ((u32)v << 10) | ((u32)n << 5) | (u32)d);
        return;
    }
    if (v < 0 && v > -4096) {
        E(e, SF | 0x51000000u | ((u32)-v << 10) | ((u32)n << 5) | (u32)d);
        return;
    }
    /* add #, lsl 12 */
    if (v > 0 && !(v & 0xfff) && v < (1 << 24)) {
        E(e, SF | 0x11400000u | ((u32)(v >> 12) << 10) | ((u32)n << 5) | (u32)d);
        return;
    }
    /* sub #, lsl 12 */
    if (v < 0 && v > -(1 << 24) && !(-v & 0xfff)) {
        E(e, SF | 0x51400000u | ((u32)(-v >> 12) << 10) | ((u32)n << 5) | (u32)d);
        return;
    }
    movs_r(e, W1, v);
    add_r(e, d, n, W1);
}

/* a 32-bit logical immediate (a rotated run of ones): its N:immr:imms, or -1 */
static int logimm32(u32 m) {
    int r, len;
    if (m == 0 || m == 0xffffffffu) return -1;
    for (len = 1; len < 32; len++) {
        u32 run = (1u << len) - 1;
        for (r = 0; r < 32; r++) {
            u32 v = r ? (run >> r) | (run << (32 - r)) : run;
            if (v == m) return (r << 6) | (len - 1);
        }
    }
    return -1;
}

/* and/orr/eor w(d), w(n), #m: opc 0x12000000/0x32000000/0x52000000 */
static void logic_imm(em_t *e, u32 opc, int d, int n, u32 m) {
    int li = logimm32(m);
    if (WSZ == 8 && opc != 0x12000000u) { /* (or, xor: the high half stays) */
        int lsb = __builtin_ctz(m), len = __builtin_popcount(m);
        if (m >> lsb == (u32)((1ull << len) - 1)) {
            E(e,
                SF | opc | 1u << 22 | ((u32)((64 - lsb) & 63) << 16) | ((u32)(len - 1) << 10) | ((u32)n << 5) | (u32)d);
            return;
        }
        movi(e, W1, m);
        if (opc == 0x32000000u)
            orr_r(e, d, n, W1);
        else
            eor_r(e, d, n, W1);
        return;
    }
    if (li >= 0) {
        E(e, opc | ((u32)(li >> 6) << 16) | ((u32)(li & 63) << 10) | ((u32)n << 5) | (u32)d);
        return;
    }
    movi(e, W1, m);
    E(e, (opc == 0x12000000u      ? 0x0A000000u
             : opc == 0x32000000u ? 0x2A000000u
                                  : 0x4A000000u) |
             (W1 << 16) | ((u32)n << 5) | (u32)d);
}

/* guest memory: ea in w8 (page zero checked); a load into w(rt) of 1/2/4 bytes (sign-extended for lha) */
void jit_pz(cpu_t *c, reg_t ea); /* cpu.c: a page-zero access at c->pc */

static void ea_check(em_t *e, int x, int bits) { /* x16 = 0: x(x) is in [g_exe_hi, 2^bits + g_exe_hi) */
    u32 h = (g_exe_hi + 0xfff) >> 12;
    if (h < 0x1000)
        E(e, 0xD1400000u | (h << 10) | ((u32)x << 5) | 16); /* sub x16, x, #h, lsl #12 */
    else {
        movi(e, 16, h << 12);
        E(e, 0xCB100000u | ((u32)x << 5) | 16);
    }
    lsr_xi(e, 16, 16, bits);
}

#define MOP (WSZ == 8 ? 0x2000u : 0u) /* x8 whole (lsl) in place of its low word (uxtw) */

static void pz_check(em_t *e, u32 gpc) {
    u32 *b;
    if (g_blue) return; /* (memory at 0) */
    if (WSZ == 8) {
        /* the address must be one the program can have (canon): [g_exe_hi, 2^SPAN_BITS + g_exe_hi) at once - all but
           dyld's own and the commpage's, which the stub lets through - by x16 only. Not off the stack pointer. */
        /* and x8, x8, #2^SPAN_BITS - 1 */
        if (e->nopz) {
            e->nopz = 0;
            E(e, 0x92400108u | (SPAN_BITS - 1) << 10);
            return;
        }
        /* cbz x16: on */
        ea_check(e, W8, SPAN_BITS);
        b = e->p;
        E(e, 0xB4000010u);
        movi(e, 16, gpc);
        E(e, 0x94000000u | (u32)((g_pagezero_stub - e->p) & 0x3ffffff));
        patch19(b, e->p);
        return;
    }
    E(e, 0x7140041Fu | (W8 << 5)); /* cmp w8, #0x1000 (#1, lsl #12) */
    b = bcond_here(e, CS); /* ea >= 0x1000: on */
    /* bl the page-zero stub (w9 = pc, w8 = ea) */
    movi(e, W9, gpc);
    E(e, 0x94000000u | (u32)((g_pagezero_stub - e->p) & 0x3ffffff));
    patch19(b, e->p);
}

static void sxtb_r(em_t *e, int d, int n) {
    if (WSZ == 8)
        E(e, 0x93401C00u | ((u32)n << 5) | (u32)d);
    else
        sxtb_w(e, d, n);
}

static void sxth_r(em_t *e, int d, int n) {
    if (WSZ == 8)
        E(e, 0x93403C00u | ((u32)n << 5) | (u32)d);
    else
        sxth_w(e, d, n);
}

static void addi_r(em_t *e, int d, int n, u32 i) {
    E(e, SF | 0x11000000u | (i << 10) | ((u32)n << 5) | (u32)d);
}

static void load(em_t *e, int rt, int size, int sext, u32 gpc) {
    pz_check(e, gpc);
    note_fault(e, gpc);
    if (size == 8) {
        E(e, 0xF8604800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rt);
        rev_x(e, rt, rt);
    } else if (size == 4) {
        E(e, 0xB8604800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rt);
        rev_w(e, rt, rt);
        if (sext) sxtw_x(e, rt, rt);
    } else if (size == 2) {
        E(e, 0x78604800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rt);
        rev16_w(e, rt, rt);
        if (sext)
            sxth_r(e, rt, rt);
        else
            uxth_w(e, rt, rt);
    } else
        E(e, 0x38604800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rt);
}

static void store(em_t *e, int rs, int size, u32 gpc) { /* w(rs) is kept (swapped into w0) */
    pz_check(e, gpc);
    if (size == 8) {
        rev_x(e, W0, rs);
        rs = W0;
    } else if (size == 4) {
        rev_w(e, W0, rs);
        rs = W0;
    } else if (size == 2) {
        rev16_w(e, W0, rs);
        rs = W0;
    }
    note_fault(e, gpc);
    if (size == 8)
        E(e, 0xF8204800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rs);
    else if (size == 4)
        E(e, 0xB8204800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rs);
    else if (size == 2)
        E(e, 0x78204800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rs);
    else
        E(e, 0x38204800u | MOP | (W8 << 16) | (X_MEM << 5) | (u32)rs);
}

/* one instruction in the interpreter (pc stored first); returns 1 if the block must end after it */
void jit_interp_one(cpu_t *c);

static int interp(em_t *e, u32 pc, u32 insn) {
    u32 op = insn >> 26, xo = (insn >> 1) & 0x3ff;
    /* which instructions the interpreter runs */
    {
        static int lg = -1;
        if (lg < 0) lg = getenv("PPCX_JITINTERP") ? 1 : 0;
        if (lg) fprintf(stderr, "[jit] interpreted at %08x: %08x (op %u xo %u)\n", pc, insn, op, xo);
    }
    vrun_close(e);
    flush(e, 1);
    e->fpok = 0;
    e->fprf_at = 0;
    fc_reset(e);
    /* mov x0, x19 */
    set_pc(e, pc);
    E(e, 0xAA1303E0u);
    call(e, (void *)jit_interp_one);
    reload(e); /* (the interpreter may have changed any register) */
    g_ninsn_interp++;
    /* the pc may have moved: sc, host calls, branches, rfi-like, isync/icbi (code may have changed) */
    if (op == 17 || op == 1 || op == 16 || op == 18 || (op == 19 && (xo == 16 || xo == 528 || xo == 150)) ||
        (op == 31 && (xo == 982 || xo == 4 || xo == 68)) || op == 3 || op == 2)
        return 1;
    return 0;
}

/* the return stack: a call pushes its return pc and the address of the code in the calling block that goes on
   there (a linked exit); a blr whose target is the top entry's pc pops it and branches straight there, with
   no table look-up (any other blr, or a mismatch after longjmp or an exception: the table).
   PPCX_NORS=1 turns it off. */
static int g_return_stack_on = -1;

static int return_stack_on(void) {
    if (g_return_stack_on < 0) g_return_stack_on = !getenv("PPCX_NORS");
    return g_return_stack_on;
}

static void patch_adr(u32 *at, u32 *to) {
    s64 off = (s64)((u8 *)to - (u8 *)at);
    *at |= ((u32)(off & 3) << 29) | ((u32)((off >> 2) & 0x7ffff) << 5);
}

static u32 *rs_push(em_t *e, u32 ret) { /* returns the adr to patch to the continuation (w9-w12) */
    u32 *a;
    /* and w9, w9, #63 */
    ldr_w(e, W9, CPUOFF(rs_idx));
    addi_w(e, W9, W9, 1);
    E(e, 0x12001529u);
    str_w(e, W9, CPUOFF(rs_idx));
    E(e, 0x8B09126Au); /* add x10, x19, x9, lsl #4 */
    /* str w11, [x10, rs.pc] */
    movi(e, W11, ret);
    E(e, 0xB9000000u | ((CPUOFF(rs) / 4) << 10) | (10u << 5) | W11);
    /* adr x12, continuation */
    a = e->p;
    E(e, 0x10000000u | 12);
    E(e, 0xF9000000u | (((CPUOFF(rs) + 8) / 8) << 10) | (10u << 5) | 12); /* str x12, [x10, rs.host] */
    return a;
}

/* w5 = the target: straight to the top entry's code, else the table */
static void rs_pop(em_t *e, u32 pc) {
    u32 *miss;
    /* add x10, x19, x9, lsl #4 */
    ldr_w(e, W9, CPUOFF(rs_idx));
    E(e, 0x8B09126Au);
    E(e, 0xB9400000u | ((CPUOFF(rs) / 4) << 10) | (10u << 5) | W11); /* ldr w11, [x10, rs.pc] */
    cmp_w(e, W11, W5);
    miss = bcond_here(e, NE);
    E(e, 0xF9400000u | (((CPUOFF(rs) + 8) / 8) << 10) | (10u << 5) | 16); /* ldr x16, [x10, rs.host] */
    subi_w(e, W9, W9, 1);
    E(e, 0x12001529u);
    str_w(e, W9, CPUOFF(rs_idx));
    /* ret x16: the host's return predictor (calls are bl, see exit_call) */
    E(e, 0xD65F0200u);
    patch19(miss, e->p);
    if (WSZ == 8) movi(e, W6, pc); /* (dyn checks the address: the branch's pc, for a fault) */
    b_to(e, g_dyn);
}

/* a call (LK): the return pc pushed on the return stack, then the jump to the callee made with a host bl
   (direct: a linked site; indirect, kind 2: to the table stub), right before the code that goes on at the
   return pc - so that the callee's ret x16 is predicted by the host's return address stack */
static void exit_call(em_t *e, u32 target, u32 ret, int indirect) {
    u32 *cont = rs_push(e, ret), *nt[2], *site = 0, *slowp = 0;
    int n = 0, k;
    if (indirect && WSZ == 8) movi(e, W6, ret - 4);
    if (indirect)
        E(e, 0x94000000u | (u32)((g_dyn - e->p) & 0x3ffffff)); /* bl dyn (w5 = the target) */
    else {
        if (target <= e->ipc) nt[n++] = attn_check(e);
        /* bl (to unl below; jit_link patches it to the callee) */
        site = e->p;
        E(e, 0x94000000u);
    }
    patch_adr(cont, e->p);
    /* the return comes back here (unchecked: a cycle through a return also has a call or branch back) */
    exit_to(e, ret);
    if (!indirect) {
        slowp = e->p;
        for (k = 0; k < n; k++) patch19(nt[k], slowp);
        /* a signal or stop: out */
        set_pc(e, target);
        epilogue(e);
        *site |= (u32)((e->p - site) & 0x3ffffff); /* unl: */
        /* adr x6, site */
        movi(e, W5, target);
        E(e, 0x10000006u | ((u32)((site - e->p) & 0x7ffff) << 5));
        b_to(e, g_link);
    }
}

/* a branch's condition: returns the cond code for "taken" after setting flags, or -1 = always */
static void addimm(em_t *e, int d, int n, s32 v);

static void emit_bc(em_t *e, u32 insn, u32 pc, int kind) { /* kind 0 bc, 1 bclr, 2 bcctr */
    u32 bo = (insn >> 21) & 31, bi = (insn >> 16) & 31, lk = insn & 1, target = 0;
    u32 *nt[2];
    int nnt = 0;
    if (kind == 0) target = ((insn & 2) ? 0 : pc) + (u32)(s32)(int16_t)(insn & 0xfffc);
    /* the target register before LK changes LR */
    if (kind == 1) {
        ldr_r(e, W5, CPUOFF(lr));
    } else if (kind == 2) {
        ldr_r(e, W5, CPUOFF(ctr));
    }
    if (lk) set_lr(e, pc + 4);
    if (!(bo & 4) && kind != 2) { /* ctr-- and test */
        ldr_r(e, W6, CPUOFF(ctr));
        addimm(e, W6, W6, -1);
        str_r(e, W6, CPUOFF(ctr));
        nt[nnt++] = cbz_r(e, W6, (bo & 2) ? 1 : 0); /* ctr_ok fails: not taken */
    }
    if (!(bo & 16)) {
        if (e->plcf == (int)(bi >> 2) && (bi & 3) != 3 && g_fuse) {
            /* the instruction before compared into this field: its host flags decide (no CR read back) */
            int c = (bi & 3) == 0 ? (e->plsg ? LT : CC) : (bi & 3) == 1 ? (e->plsg ? GT : HI) : EQ;
            nt[nnt++] = bcond_here(e, (bo & 8) ? (c ^ 1) : c); /* not taken when the bit differs from bo&8 */
        } else {
            ldr_w(e, W7, CPUOFF(cr));
            ubfx_w(e, W7, W7, 31 - (int)bi, 1);
            nt[nnt++] = cbz_here(e, W7, (bo & 8) ? 0 : 1); /* bit must equal bo&8 */
        }
    }
    /* taken */
    if (kind != 0) E(e, (WSZ == 8 ? 0x927EF400u : 0x121E7400u) | (W5 << 5) | W5); /* and w5, w5, #~3 */
    if (lk && return_stack_on() && dlink_on() && kind != 1 && !(kind == 0 && target == pc + 4))
        exit_call(e, target, pc + 4, kind == 2); /* a call (not "bcl 20,31,$+4", the PIC idiom) */
    else if (kind == 0)
        exit_to(e, target);
    else if (kind == 1 && !lk && return_stack_on())
        rs_pop(e, pc); /* a return */
    /* to the target through the table */
    else {
        if (WSZ == 8) movi(e, W6, pc);
        b_to(e, g_dyn);
    }
    {
        int k;
        for (k = 0; k < nnt; k++) patch19(nt[k], e->p);
    }
    exit_to(e, pc + 4);
}

/* lmw / stmw: rd..r31 from / to ea, ea+4, ... */
static void addr_x9(em_t *e, int w);

/* Emits lmw or stmw (op 46, 47). 1: done. */
static int native_lmw(em_t *e, u32 pc, u32 insn) {
    u32 op = insn >> 26, rd = (insn >> 21) & 31, ra = (insn >> 16) & 31, k;
    s32 d = (s32)(int16_t)(insn & 0xffff);
    if (!ra)
        movs_r(e, W8, d);
    else
        addimm(e, W8, guest_reg_src(e, (int)ra, W8), d);
    pz_check(e, pc);
    if (op == 46 && ra >= rd) { /* (lmw over its own base: the base is read once, in w8) */
    }
    addr_x9(e, W8); /* x9 = the host address: each word at an immediate offset */
    for (k = rd; k < 32; k++) {
        u32 imm = ((k - rd) * 4 / 4) << 10;
        if (op == 46) {
            int t = guest_reg_dst((int)k, W0);
            note_fault(e, pc);
            E(e, 0xB9400000u | imm | (9u << 5) | (u32)t);
            rev_w(e, t, t);
            guest_reg_put(e, (int)k, t);
        } else {
            rev_w(e, W0, guest_reg_src(e, (int)k, W0));
            note_fault(e, pc);
            E(e, 0xB9000000u | imm | (9u << 5) | W0);
        }
    }
    return 1;
}

/* lvx / lvxl / stvx / stvxl: 16 bytes at ea & ~15 (the vector registers are big-endian byte arrays, as memory) */
static int native_vmem(em_t *e, u32 pc, u32 insn) {
    u32 xo = (insn >> 1) & 0x3ff, vd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31,
        off = CPUOFF(vr) + 16 * vd;
    if (off % 16) return 0;
    ra_or_zero(e, W8, (int)ra);
    load_guest_reg(e, W1, (int)rb);
    add_r(e, W8, W8, W1);
    /* lvewx / stvewx: the word at ea & ~3, element (ea & 12) / 4; lvewx zeroes the
       other elements, as SL Rosetta did (altivec.c) - 22 places in Photoshop, SimCity 4, Pages */
    if (xo == 71 || xo == 199) {
        movs_r(e, W9, ~3);
        and_r(e, W8, W8, W9);
        movi(e, W10, 12);
        and_w(e, W9, W8, W10);
        /* add x10, x19, w10, uxtw: &cpu->vr[vd] */
        movi(e, W10, off);
        E(e, 0x8B2A426Au);
        pz_check(e, pc);
        /* ldr w0, [x10, w9]; str w0, [mem + ea] */
        if (xo == 199) {
            E(e, 0xB8694940u);
            note_fault(e, pc);
            E(e, 0xB8204800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        }
        /* ldr w0, [mem + ea] */
        else {
            note_fault(e, pc);
            E(e, 0xB8604800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
            /* movi v0, #0; str q0, vr; str w0, [x10, w9] */
            E(e, 0x6F00E400u);
            E(e, 0x3D800000u | ((off / 16) << 10) | (X_CPU << 5) | 0);
            E(e, 0xB8294940u);
        }
        return 1;
    }
    E(e, WSZ == 8 ? 0x927CED08u : 0x121C6D08u); /* and x8 / w8, #~15 */
    pz_check(e, pc);
    note_fault(e, pc);
    /* ldr q0; str q0, vr */
    if (xo == 103 || xo == 359) {
        E(e, 0x3CE04800u | MOP | (W8 << 16) | (X_MEM << 5) | 0);
        E(e, 0x3D800000u | ((off / 16) << 10) | (X_CPU << 5) | 0);
    }
    /* ldr q0, vr; str q0 */
    else {
        E(e, 0x3DC00000u | ((off / 16) << 10) | (X_CPU << 5) | 0);
        note_fault(e, pc);
        E(e, 0x3CA04800u | MOP | (W8 << 16) | (X_MEM << 5) | 0);
    }
    return 1;
}

/* condition register logic: bit bt of CR = f(bit ba, bit bb); mcrf */
static int native_crlogic(em_t *e, u32 insn) {
    u32 xo = (insn >> 1) & 0x3ff, bt = (insn >> 21) & 31, ba = (insn >> 16) & 31, bb = (insn >> 11) & 31;
    if (xo == 0) { /* mcrf */
        u32 bf = (insn >> 23) & 7, bfa = (insn >> 18) & 7;
        ldr_w(e, W0, CPUOFF(cr));
        lsr_wi(e, W1, W0, 28 - 4 * (int)bfa);
        bfi_w(e, W0, W1, 28 - 4 * (int)bf, 4);
        str_w(e, W0, CPUOFF(cr));
        return 1;
    }
    if (xo != 257 && xo != 449 && xo != 193 && xo != 225 && xo != 33 && xo != 289 && xo != 129 && xo != 417) return 0;
    ldr_w(e, W0, CPUOFF(cr));
    ubfx_w(e, W1, W0, 31 - (int)ba, 1);
    ubfx_w(e, W2, W0, 31 - (int)bb, 1);
    switch (xo) {
    case 257: and_w(e, W1, W1, W2); break;
    case 449: orr_w(e, W1, W1, W2); break;
    case 193: eor_w(e, W1, W1, W2); break;
    /* nand: and, eor #1 */
    case 225:
        and_w(e, W1, W1, W2);
        E(e, 0x52000021u);
        break;
    /* nor */
    case 33:
        orr_w(e, W1, W1, W2);
        E(e, 0x52000021u);
        break;
    /* eqv */
    case 289:
        eor_w(e, W1, W1, W2);
        E(e, 0x52000021u);
        break;
    /* andc: w2 ^= 1 */
    case 129:
        E(e, 0x52000042u);
        and_w(e, W1, W1, W2);
        break;
    /* orc */
    case 417:
        E(e, 0x52000042u);
        orr_w(e, W1, W1, W2);
        break;
    }
    bfi_w(e, W0, W1, 31 - (int)bt, 1);
    str_w(e, W0, CPUOFF(cr));
    return 1;
}

/* lwarx / stwcx.: the reservation is kept in the cpu as the interpreter keeps it; the store is a CAS */
static int native_resv(em_t *e, u32 pc, u32 insn) {
    u32 xo = (insn >> 1) & 0x3ff, rd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31, *b1, *b2;
    ra_or_zero(e, W8, (int)ra);
    load_guest_reg(e, W1, (int)rb);
    add_r(e, W8, W8, W1);
    pz_check(e, pc);
    if (xo == 84) { /* ldarx */
        note_fault(e, pc);
        E(e, 0xF8604800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        rev_x(e, W0, W0);
        str_x(e, W0, CPUOFF(resv_val));
        str_r(e, W8, CPUOFF(resv_addr));
        movi(e, W1, 2);
        str_w(e, W1, CPUOFF(resv));
        store_guest_reg(e, W0, (int)rd);
        return 1;
    }
    if (xo == 20) {
        note_fault(e, pc);
        E(e, 0xB8604800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        rev_w(e, W0, W0);
        str_r(e, W0, CPUOFF(resv_val));
        str_r(e, W8, CPUOFF(resv_addr));
        movi(e, W1, 1);
        str_w(e, W1, CPUOFF(resv));
        store_guest_reg(e, W0, (int)rd);
        return 1;
    }
    mov_w(e, W3, WZR);
    ldr_w(e, W0, CPUOFF(resv));
    ldr_r(e, W1, CPUOFF(resv_addr));
    cmpi_w(e, W0, xo == 214 ? 2 : 1);
    b1 = bcond_here(e, NE);
    subs_r(e, WZR, W1, W8);
    b2 = bcond_here(e, NE);
    /* stdcx. */
    if (xo == 214) {
        ldr_x(e, W2, CPUOFF(resv_val));
        rev_x(e, W2, W2);
        mov_r(e, W4, W2);
        load_guest_reg(e, W5, (int)rd);
        rev_x(e, W5, W5);
    } else {
        ldr_w(e, W2, CPUOFF(resv_val));
        rev_w(e, W2, W2);
        mov_w(e, W4, W2);
        load_guest_reg(e, W5, (int)rd);
        rev_w(e, W5, W5);
    }
    E(e, 0x8B204000u | MOP | (W8 << 16) | (X_MEM << 5) | 9); /* add x9, x20, w8, uxtw */
    /* casal w2, w5, [x9] */
    note_fault(e, pc);
    E(e, (xo == 214 ? 0x40000000u : 0) | 0x88E0FC00u | (W2 << 16) | (9 << 5) | W5);
    if (xo == 214)
        subs_r(e, WZR, W2, W4);
    else
        cmp_w(e, W2, W4);
    cset(e, W3, EQ);
    lsl_wi(e, W3, W3, 1);
    patch19(b1, e->p);
    patch19(b2, e->p);
    str_w(e, WZR, CPUOFF(resv));
    crf_store(e, 0, W3);
    return 1;
}

/* AltiVec logic (byte-order neutral): vand vandc vor vxor vnor on cpu->vr with NEON */
static void ldq(em_t *e, int q, u32 vr) {
    E(e, 0x3DC00000u | (((CPUOFF(vr) + 16 * vr) / 16) << 10) | (X_CPU << 5) | (u32)q);
}

static void stq(em_t *e, int q, u32 vr) {
    E(e, 0x3D800000u | (((CPUOFF(vr) + 16 * vr) / 16) << 10) | (X_CPU << 5) | (u32)q);
}

/* AltiVec on NEON. The registers are kept big-endian (altivec.c): a float operation turns each word round
   (rev32) on the way in and out; permutes and splats work on the bytes as they are. Floating point here
   matches altivec.c with VSCR[NJ] off (SL Rosetta's, the default; PPCX_FP=g4 leaves it to the interpreter):
   fused multiply-add, IEEE denormals, round to nearest. The host FPSR is put back afterwards, so that no
   vector exception reaches the FPSCR (the interpreter's vector operations set none). QuartzCore's software
   renderer (_fe_fragment_texture_vector: Pages' 3D charts turned by their angle control) ran in the
   interpreter. PPCX_NO_VECJIT=1: only the logic operations, as before. */
static const u8 g_iota16[16] __attribute__((aligned(16))) = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static int vecjit_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_VECJIT");
    return on;
}

static int vecint2_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_VECINT2");
    return on;
}

static void rev32q(em_t *e, int q) {
    E(e, 0x6E200800u | ((u32)q << 5) | (u32)q);
}

static void rev16q(em_t *e, int q) {
    E(e, 0x4E201800u | ((u32)q << 5) | (u32)q);
}

/* a vector of floats, host order */
static void ldqf(em_t *e, int q, u32 vr) {
    ldq(e, q, vr);
    rev32q(e, q);
}

static void stqf(em_t *e, int q, u32 vr) {
    rev32q(e, q);
    stq(e, q, vr);
}

/* Vector float operands in host order, kept in v24-v31 within a run of AltiVec, integer, load and store
   instructions (none of them calls out; anything else - FP, a branch, sc, an interpreted instruction - forgets
   them all, at translation time; a vector load forgets its destination). A float operation's operand
   comes from there (a mov) instead of a load and a byte turn, and its result is kept there too, as well as
   written to the cpu. QuartzCore's per-pixel loops (Pages' 3D charts: _fe_fragment_texture_vector) reuse their
   last results and constants from one operation to the next. PPCX_NO_VCACHE=1: not. */
/* (on again by default, Dec 12: Build-a-lot 4's "stuck loading picture" after Build-a-lot 3, for which it was off for a
   morning, was the e2e test reading a window the game had ordered out. PPCX_VCACHE=0 or PPCX_NO_VCACHE=1: off.) */
static int vcache_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("PPCX_VCACHE") && !atoi(getenv("PPCX_VCACHE"))) && !getenv("PPCX_NO_VCACHE");
    return on;
}

/* (AltiVec instructions only, in a row) */
static int vcache_runonly(void) {
    static int on = -1;
    if (on < 0) on = getenv("PPCX_VCACHE_RUNONLY") != 0;
    return on;
}

static void vc_reset(em_t *e) {
    memset(e->vc, -1, sizeof e->vc);
    memset(e->vcg, -1, sizeof e->vcg);
}

static void vc_drop(em_t *e, u32 vr) {
    if (e->vc[vr] >= 0) {
        e->vcg[(int)e->vc[vr]] = -1;
        e->vc[vr] = -1;
    }
}

/* orr vd.16b, vn.16b, vn.16b */
static void vmovq(em_t *e, int d, int n) {
    E(e, 0x4EA01C00u | ((u32)n << 16) | ((u32)n << 5) | (u32)d);
}

static void vc_keep(em_t *e, u32 vr, int q) { /* host q (host order) is now guest vr's value */
    int k;
    if (!vcache_on()) return;
    if ((k = e->vc[vr]) < 0) {
        k = e->vcn;
        e->vcn = (e->vcn + 1) & 7;
        if (e->vcg[k] >= 0) e->vc[(int)e->vcg[k]] = -1;
        e->vcg[k] = (signed char)vr;
        e->vc[vr] = (signed char)k;
    }
    vmovq(e, 24 + k, q);
}

static void ldqfc(em_t *e, int q, u32 vr) { /* ldqf, from the cache when it has vr */
    if (vcache_on() && e->vc[vr] >= 0) {
        vmovq(e, q, 24 + e->vc[vr]);
        return;
    }
    ldqf(e, q, vr);
    vc_keep(e, vr, q);
}

static void stqfc(em_t *e, int q, u32 vr) {
    vc_keep(e, vr, q);
    stqf(e, q, vr);
}

static int vec_is_fp(u32 insn) { /* (the float operations native_vec_more keeps in host order) */
    u32 xo6 = insn & 0x3f, xo = insn & 0x7ff;
    if (xo6 == 46 || xo6 == 47) return 1;
    switch (xo) {
    case 10:
    case 74:
    case 1034:
    case 1098:
    case 266:
    case 522:
    case 586:
    case 650:
    case 714:
    case 778:
    case 842:
    case 906:
    case 970: return 1;
    }
    return 0;
}

/* a NaN result as altivec.c makes it: the first NaN operand (in pri's order: q registers), quieted, else the
   default NaN - where NEON would take another operand's, or keep vnmsubfp's negated sign. v0: the result */
static int vnanfast_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_VNANFAST");
    return on;
}

/* Emits what makes a vector float result's NaNs those of the PowerPC (above); pri: the operands' q registers in
   their order, n of them. fast: a result without a NaN needs nothing. */
static void vnan_fix_(em_t *e, const int *pri, int n, int fast) {
    int k;
    u32 *skip = 0;
    if (fast && vnanfast_on()) {
        /* (an operation whose result is a NaN whenever an operand is - add, subtract, multiply-add, reciprocal: no
           NaN in the result, nothing to fix. A branch over the fix: it was two thirds of each vector float
           operation, and Pages' 3D chart renderer is made of them. PPCX_NO_VNANFAST=1: always the full fix) */
        E(e, 0x4E20E407u); /* fcmeq v7.4s, v0.4s, v0.4s */
        /* uminv s6, v7.4s; fmov w9, s6 */
        E(e, 0x6EB1A8E6u);
        E(e, 0x1E2600C9u);
        skip = cbz_here(e, W9, 1); /* cbnz w9: no lane is a NaN */
    }
    /* v7 = v0 is NaN */
    E(e, 0x4E20E407u);
    E(e, 0x6E2058E7u);
    /* v6 = 0x7fc00000 (movi #0x7f lsl 24; orr #0xc0 lsl 16) */
    E(e, 0x4F0367E6u);
    E(e, 0x4F065406u);
    for (k = n - 1; k >= 0; k--) {
        u32 q = (u32)pri[k];
        /* v5 = q is NaN: fcmeq v5, q, q; mvn v5, v5 */
        E(e, 0x4E20E405u | (q << 16) | (q << 5));
        E(e, 0x6E2058A5u);
        /* v4 = q | 0x00400000 */
        E(e, 0x4EA01C04u | (q << 16) | (q << 5));
        E(e, 0x4F025404u);
        E(e, 0x6EA51C86u); /* bit v6, v4, v5 */
        /* orr v7, v7, v5: a NaN operand makes a NaN (vmaxfp's too) */
        E(e, 0x4EA51CE7u);
    }
    E(e, 0x6EA71CC0u); /* bit v0, v6, v7 */
    if (skip) patch19(skip, e->p);
}

static void vnan_fix(em_t *e, const int *pri, int n) {
    vnan_fix_(e, pri, n, 0);
}

/* msr fpsr, xzr; the guest's rounding back (AltiVec rounds to nearest) */
static void vrun_close(em_t *e) {
    if (e->vrun) {
        E(e, 0xD51B443Fu);
        e->vrun = 0;
        if (g_rnapply) E(e, 0x94000000u | (u32)((g_rnapply - e->p) & 0x3ffffff));
    }
}

static int vrun_keeps(u32 insn);

/* Emits an AltiVec instruction beyond the plain logic of native_vec: arithmetic, compares, shifts, merges, permutes,
   packs, conversions, float. 0: left to altivec.c. */
static int native_vec_more(em_t *e, u32 insn) {
    u32 xo6 = insn & 0x3f, xo = insn & 0x7ff, vd = (insn >> 21) & 31, va = (insn >> 16) & 31, vb = (insn >> 11) & 31,
        vc = (insn >> 6) & 31;
    int fp = 0;
    if (!vecjit_on()) return 0;
    if (xo6 == 43) { /* vperm: tbl {a, b}, c & 31 */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        ldq(e, 3, vc);
        E(e, 0x4F00E7E4u); /* movi v4.16b, #0x1f */
        E(e, 0x4E241C63u); /* and v3.16b, v3.16b, v4.16b */
        E(e, 0x4E032020u); /* tbl v0.16b, {v1.16b, v2.16b}, v3.16b */
        stq(e, 0, vd);
        return 1;
    }
    if (xo == 652) { /* vspltw: dup v0.4s, v1.s[uimm] */
        ldq(e, 1, vb);
        E(e, 0x4E000420u | ((((va & 3) << 3) | 4) << 16));
        stq(e, 0, vd);
        return 1;
    }
    if (vecint2_on()) {
        /* (Dec 12: QuartzCore's fragment code - Pages' 3D charts - ran these in the interpreter: vctsxs 61 places,
           vctuxs 33, vpkshus 20, vaddshs 16, vsplth 15, ... PPCX_NO_VECINT2=1: interpreted, as before) */
        /* vsplth: dup v0.8h, v1.h[uimm] (bytes as they are) */
        if (xo == 588) {
            ldq(e, 1, vb);
            E(e, 0x4E000420u | ((((va & 7) << 2) | 2) << 16));
            stq(e, 0, vd);
            return 1;
        }
        if (xo == 524) { /* vspltb: dup v0.16b, v1.b[uimm] */
            ldq(e, 1, vb);
            E(e, 0x4E000420u | ((((va & 15) << 1) | 1) << 16));
            stq(e, 0, vd);
            return 1;
        }
        { /* vavg[us][bhw]: (a + b + 1) >> 1 per element - urhadd / srhadd. (libJPEG's AltiVec IDCT: vavgsh ran 200,000
             times a JPEG in the interpreter, Pages' theme pictures) */
            int w = -1, sg = 0;
            switch (xo) {
            case 1026: w = 0; break;
            case 1090: w = 1; break;
            case 1154: w = 2; break;
            case 1282:
                w = 0;
                sg = 1;
                break;
            case 1346:
                w = 1;
                sg = 1;
                break;
            case 1410:
                w = 2;
                sg = 1;
                break;
            }
            if (w >= 0) {
                ldq(e, 1, va);
                ldq(e, 2, vb);
                if (w == 1) {
                    rev16q(e, 1);
                    rev16q(e, 2);
                } else if (w == 2) {
                    rev32q(e, 1);
                    rev32q(e, 2);
                }
                E(e, (sg ? 0x4E201400u : 0x6E201400u) | ((u32)w << 22) | (2u << 16) | (1u << 5));
                if (w == 1)
                    rev16q(e, 0);
                else if (w == 2)
                    rev32q(e, 0);
                stq(e, 0, vd);
                return 1;
            }
        }
        { /* vmule / vmulo [us][bh]: the even (odd) elements of a and b, multiplied to twice their width - uzp1 (uzp2),
             umull / smull. (libJPEG: vmuleub / vmuloub 165,000 times a JPEG) */
            int w = -1, sg = 0, odd = 0;
            switch (xo) {
            case 8:
                w = 0;
                odd = 1;
                break;
            case 72:
                w = 1;
                odd = 1;
                break;
            case 264:
                w = 0;
                odd = 1;
                sg = 1;
                break;
            case 328:
                w = 1;
                odd = 1;
                sg = 1;
                break;
            case 520: w = 0; break;
            case 584: w = 1; break;
            case 776:
                w = 0;
                sg = 1;
                break;
            case 840:
                w = 1;
                sg = 1;
                break;
            }
            if (w >= 0) {
                ldq(e, 1, va);
                ldq(e, 2, vb);
                if (w == 1) {
                    rev16q(e, 1);
                    rev16q(e, 2);
                }
                /* uzp1/uzp2 v3, v1, v1 */
                E(e, (odd ? 0x4E005800u : 0x4E001800u) | ((u32)w << 22) | (1u << 16) | (1u << 5) | 3);
                /* ... v4, v2, v2 */
                E(e, (odd ? 0x4E005800u : 0x4E001800u) | ((u32)w << 22) | (2u << 16) | (2u << 5) | 4);
                /* umull / smull v0, v3, v4 (the low halves) */
                E(e, (sg ? 0x0E20C000u : 0x2E20C000u) | ((u32)w << 22) | (4u << 16) | (3u << 5));
                if (w == 0)
                    rev16q(e, 0);
                else
                    rev32q(e, 0);
                stq(e, 0, vd);
                return 1;
            }
        }
        /* vsum4ubs: each word of b + its word's four bytes of a, unsigned saturating */
        if (xo == 1544) {
            /* (Photoshop's AltiVecCore: 18,000 runs a place) */
            u32 *sk;
            ldq(e, 1, va);
            ldq(e, 2, vb);
            rev32q(e, 2);
            /* uaddlp v3.8h, v1.16b; uaddlp v3.4s, v3.8h */
            E(e, 0x6E202800u | (1u << 5) | 3);
            E(e, 0x6E602800u | (3u << 5) | 3);
            E(e, 0x6EA00C00u | (3u << 16) | (2u << 5) | 0); /* uqadd v0.4s, v2, v3 */
            E(e, 0x4EA08400u | (3u << 16) | (2u << 5) | 4); /* add v4.4s: wrapped */
            E(e, 0x6EA08C00u | (4u << 16) | (0u << 5) | 4); /* cmeq v4.4s, v0, v4 */
            /* uminv s4; fmov w9, s4 */
            E(e, 0x6EB1A800u | (4u << 5) | 4);
            E(e, 0x1E260000u | (4u << 5) | W9);
            sk = cbz_here(e, W9, 1);
            ldr_w(e, W10, CPUOFF(vscr));
            movi(e, W11, 1);
            orr_w(e, W10, W10, W11);
            str_w(e, W10, CPUOFF(vscr));
            patch19(sk, e->p);
            rev32q(e, 0);
            stq(e, 0, vd);
            return 1;
        }
        /* vrlb / vrlh / vrlw: a rotated left by b's element mod width */
        if (xo == 4 || xo == 68 || xo == 132) {
            int w = xo == 4 ? 0 : xo == 68 ? 1 : 2;
            u32 sz = (u32)w << 22;
            ldq(e, 1, va);
            ldq(e, 2, vb);
            if (w == 1) {
                rev16q(e, 1);
                rev16q(e, 2);
            } else if (w == 2) {
                rev32q(e, 1);
                rev32q(e, 2);
            }
            /* movi v4: 7, 15 or 31 in each element */
            E(e, (w == 0 ? 0x4F00E4E4u : w == 1 ? 0x4F0085E4u : 0x4F0007E4u));
            E(e, 0x4E241C42u); /* and v2.16b, v2.16b, v4.16b */
            E(e, (w == 0 ? 0x4F00E506u : w == 1 ? 0x4F008606u : 0x4F010406u)); /* movi v6: 8, 16 or 32 */
            /* sub v5, v2, v6: the right shift, negative */
            E(e, 0x6E208400u | sz | (6u << 16) | (2u << 5) | 5);
            E(e, 0x6E204400u | sz | (2u << 16) | (1u << 5) | 0); /* ushl v0, v1, v2 */
            E(e, 0x6E204400u | sz | (5u << 16) | (1u << 5) | 3); /* ushl v3, v1, v5 */
            E(e, 0x4EA01C00u | (3u << 16) | (0u << 5) | 0); /* orr v0, v0, v3 */
            if (w == 1)
                rev16q(e, 0);
            else if (w == 2)
                rev32q(e, 0);
            stq(e, 0, vd);
            return 1;
        }
        if (xo == 1540) { /* mfvscr: (0, 0, 0, VSCR) */
            /* movi v0, #0 */
            E(e, 0x6F00E400u);
            ldr_w(e, W9, CPUOFF(vscr));
            rev_w(e, W9, W9);
            /* ins v0.s[3], w9 */
            E(e, 0x4E1C1C00u | (W9 << 5) | 0);
            stq(e, 0, vd);
            return 1;
        }
        /* mtvscr: VSCR = word 3 of b, SAT only (NJ stays off, as altivec.c: SL Rosetta's) */
        if (xo == 1604) {
            ldr_w(e, W9, CPUOFF(vr) + 16 * vb + 12);
            rev_w(e, W9, W9);
            movi(e, W10, 1);
            and_w(e, W9, W9, W10);
            str_w(e, W9, CPUOFF(vscr));
            return 1;
        }
        if (xo == 838) { /* vcmpgtsh (no record form): cmgt v0.8h */
            ldq(e, 1, va);
            ldq(e, 2, vb);
            rev16q(e, 1);
            rev16q(e, 2);
            /* (all ones or zeros: no turning back) */
            E(e, 0x4E603400u | (2u << 16) | (1u << 5));
            stq(e, 0, vd);
            return 1;
        }
        /* vaddshs / vsubshs: sqadd / sqsub, VSCR[SAT] if any element saturated */
        if (xo == 832 || xo == 1856) {
            u32 *sk;
            ldq(e, 1, va);
            ldq(e, 2, vb);
            rev16q(e, 1);
            rev16q(e, 2);
            /* sqadd / sqsub v0.8h, v1, v2 */
            E(e, (xo == 832 ? 0x4E600C00u : 0x4E602C00u) | (2u << 16) | (1u << 5));
            /* add / sub v3.8h: wrapped */
            E(e, (xo == 832 ? 0x4E608400u : 0x6E608400u) | (2u << 16) | (1u << 5) | 3);
            /* cmeq v4.8h, v0, v3 */
            E(e, 0x6E608C00u | (3u << 16) | (0u << 5) | 4);
            E(e, 0x6E71A800u | (4u << 5) | 4); /* uminv h4, v4.8h */
            E(e, 0x1E260000u | (4u << 5) | W9); /* fmov w9, s4 */
            sk = cbz_here(e, W9, 1);
            ldr_w(e, W10, CPUOFF(vscr));
            movi(e, W11, 1);
            orr_w(e, W10, W10, W11);
            str_w(e, W10, CPUOFF(vscr));
            patch19(sk, e->p);
            rev16q(e, 0);
            stq(e, 0, vd);
            return 1;
        }
        /* vpkshus: a's then b's halfwords to unsigned bytes, saturating */
        if (xo == 270) {
            u32 *sk;
            ldq(e, 1, va);
            ldq(e, 2, vb);
            rev16q(e, 1);
            rev16q(e, 2);
            E(e, 0x2E212820u); /* sqxtun v0.8b, v1.8h */
            E(e, 0x6E212840u); /* sqxtun2 v0.16b, v2.8h */
            E(e, 0x4F0787E5u); /* movi v5.8h, #255 */
            /* cmhi v3.8h, v1, v5 (negative ones too, as unsigned) */
            E(e, 0x6E603400u | (5u << 16) | (1u << 5) | 3);
            E(e, 0x6E603400u | (5u << 16) | (2u << 5) | 4); /* cmhi v4.8h, v2, v5 */
            E(e, 0x4EA01C00u | (4u << 16) | (3u << 5) | 3); /* orr v3, v3, v4 */
            E(e, 0x6E70A800u | (3u << 5) | 3); /* umaxv h3, v3.8h */
            E(e, 0x1E260000u | (3u << 5) | W9); /* fmov w9, s3 */
            sk = cbz_here(e, W9, 0);
            ldr_w(e, W10, CPUOFF(vscr));
            movi(e, W11, 1);
            orr_w(e, W10, W10, W11);
            str_w(e, W10, CPUOFF(vscr));
            patch19(sk, e->p);
            stq(e, 0, vd);
            return 1;
        }
    }
    if (xo6 == 42) { /* vsel: (a & ~c) | (b & c) */
        /* bsl v0, v2, v1 */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        ldq(e, 0, vc);
        E(e, 0x6E611C40u);
        stq(e, 0, vd);
        return 1;
    }
    if (xo6 == 44) { /* vsldoi: bytes sh.. of a:b */
        /* ext v0, v1, v2, #sh */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        E(e, 0x6E020020u | (((insn >> 6) & 15) << 11));
        stq(e, 0, vd);
        return 1;
    }
    if (xo6 == 34) { /* vmladduhm: a*b + c, halfwords */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        ldq(e, 0, vc);
        rev16q(e, 1);
        rev16q(e, 2);
        rev16q(e, 0);
        /* mla v0.8h, v1.8h, v2.8h */
        E(e, 0x4E629420u);
        rev16q(e, 0);
        stq(e, 0, vd);
        return 1;
    }
    /* vmhaddshs / vmhraddshs: ((a*b [+ 0x4000]) >> 15) + c, saturating */
    if ((xo6 == 32 || xo6 == 33) && vecint2_on()) {
        /* (124 places: Mission Control, the open panel, Pages' charts) */
        u32 *sk;
        ldq(e, 1, va);
        ldq(e, 2, vb);
        ldq(e, 3, vc);
        rev16q(e, 1);
        rev16q(e, 2);
        rev16q(e, 3);
        E(e, 0x0E60C000u | (2u << 16) | (1u << 5) | 4); /* smull v4.4s, v1.4h, v2.4h */
        E(e, 0x4E60C000u | (2u << 16) | (1u << 5) | 5); /* smull2 v5.4s, v1.8h, v2.8h */
        /* movi v6.4s, #0x4000 */
        if (xo6 == 33) {
            E(e, 0x4F022406u);
            /* add */
            E(e, 0x4EA08400u | (6u << 16) | (4u << 5) | 4);
            E(e, 0x4EA08400u | (6u << 16) | (5u << 5) | 5);
        }
        /* sshr v4/v5.4s, #15 */
        E(e, 0x4F310400u | (4u << 5) | 4);
        E(e, 0x4F310400u | (5u << 5) | 5);
        /* sxtl v7.4s, v3.4h; add v4 */
        E(e, 0x0F10A400u | (3u << 5) | 7);
        E(e, 0x4EA08400u | (7u << 16) | (4u << 5) | 4);
        /* sxtl2 v7.4s, v3.8h; add v5 */
        E(e, 0x4F10A400u | (3u << 5) | 7);
        E(e, 0x4EA08400u | (7u << 16) | (5u << 5) | 5);
        /* sqxtn v0.4h, v4.4s; sqxtn2 v0.8h, v5.4s */
        E(e, 0x0E614800u | (4u << 5) | 0);
        E(e, 0x4E614800u | (5u << 5) | 0);
        /* xtn / xtn2 v6: wrapped */
        E(e, 0x0E612800u | (4u << 5) | 6);
        E(e, 0x4E612800u | (5u << 5) | 6);
        E(e, 0x6E608C00u | (6u << 16) | (0u << 5) | 6); /* cmeq v6.8h, v0, v6 */
        /* uminv h6; fmov w9, s6 */
        E(e, 0x6E71A800u | (6u << 5) | 6);
        E(e, 0x1E260000u | (6u << 5) | W9);
        sk = cbz_here(e, W9, 1);
        ldr_w(e, W10, CPUOFF(vscr));
        movi(e, W11, 1);
        orr_w(e, W10, W10, W11);
        str_w(e, W10, CPUOFF(vscr));
        patch19(sk, e->p);
        rev16q(e, 0);
        stq(e, 0, vd);
        return 1;
    }
    if (xo6 >= 32 && xo6 <= 47 && xo6 != 46 && xo6 != 47) return 0;
    {
        u32 zip = 0;
        switch (xo) { /* merges: zip1 (high) / zip2 (low) */
        case 12: zip = 0x4E003800u; break;
        case 76: zip = 0x4E403800u; break;
        case 140: zip = 0x4E803800u; break;
        case 268: zip = 0x4E007800u; break;
        case 332: zip = 0x4E407800u; break;
        case 396: zip = 0x4E807800u; break;
        /* vpkuhum vpkuwum: uzp2 (the low halves) */
        case 14: zip = 0x4E005800u; break;
        case 78: zip = 0x4E405800u; break;
        }
        if (zip) {
            ldq(e, 1, va);
            ldq(e, 2, vb);
            E(e, zip | (2u << 16) | (1u << 5));
            stq(e, 0, vd);
            return 1;
        }
    }
    switch (xo) {
    /* vspltisb / h / w: the sign-extended immediate */
    case 780:
    case 844:
    case 908: {
        s32 v = (s32)(va << 27) >> 27;
        if (xo == 780) {
            movi(e, W0, (u32)v & 0xff);
            E(e, 0x4E010C00u);
        } else if (xo == 844) {
            movi(e, W0, (u32)__builtin_bswap16((u16)v));
            E(e, 0x4E020C00u);
        } else {
            movi(e, W0, __builtin_bswap32((u32)v));
            E(e, 0x4E040C00u);
        }
        stq(e, 0, vd);
        return 1;
    }
    case 0:
    case 1024: /* vaddubm vsububm */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        E(e, (xo ? 0x6E208400u : 0x4E208400u) | (2u << 16) | (1u << 5));
        stq(e, 0, vd);
        return 1;
    case 64:
    case 1088: /* vadduhm vsubuhm */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        rev16q(e, 1);
        rev16q(e, 2);
        E(e, (xo == 64 ? 0x4E608400u : 0x6E608400u) | (2u << 16) | (1u << 5));
        rev16q(e, 0);
        stq(e, 0, vd);
        return 1;
    case 128:
    case 1152: /* vadduwm vsubuwm */
        ldq(e, 1, va);
        ldq(e, 2, vb);
        rev32q(e, 1);
        rev32q(e, 2);
        E(e, (xo == 128 ? 0x4EA08400u : 0x6EA08400u) | (2u << 16) | (1u << 5));
        rev32q(e, 0);
        stq(e, 0, vd);
        return 1;
    /* shifts by b's element, modulo its width */
    case 260:
    case 516:
    case 772:
    case 324:
    case 580:
    case 836:
    case 388:
    case 644:
    case 900: {
        int w = (xo == 260 || xo == 516 || xo == 772) ? 0 : (xo == 324 || xo == 580 || xo == 836) ? 1 : 2;
        u32 sz = (u32)w << 22, left = xo == 260 || xo == 324 || xo == 388, arith = xo == 772 || xo == 836 || xo == 900;
        ldq(e, 1, va);
        ldq(e, 2, vb);
        if (w == 1) {
            rev16q(e, 1);
            rev16q(e, 2);
        } else if (w == 2) {
            rev32q(e, 1);
            rev32q(e, 2);
        }
        E(e, (w == 0 ? 0x4F00E4E4u : w == 1 ? 0x4F0085E4u : 0x4F0007E4u)); /* movi v4: 7, 15 or 31 in each element */
        E(e, 0x4E241C42u); /* and v2.16b, v2.16b, v4.16b */
        if (!left) E(e, 0x6E20B842u | sz); /* neg v2: a right shift */
        E(e, (arith ? 0x4E204400u : 0x6E204400u) | sz | (2u << 16) | (1u << 5)); /* sshl / ushl v0, v1, v2 */
        if (w == 1)
            rev16q(e, 0);
        else if (w == 2)
            rev32q(e, 0);
        stq(e, 0, vd);
        return 1;
    }
    case 526:
    case 654: /* vupkhsb vupklsb: bytes to halfwords */
        /* sxtl / sxtl2 v0.8h, v1 */
        ldq(e, 1, vb);
        E(e, (xo == 526 ? 0x0F08A420u : 0x4F08A420u));
        rev16q(e, 0);
        stq(e, 0, vd);
        return 1;
    case 590:
    case 718: /* vupkhsh vupklsh: halfwords to words */
        ldq(e, 1, vb);
        rev16q(e, 1);
        E(e, (xo == 590 ? 0x0F10A420u : 0x4F10A420u));
        rev32q(e, 0);
        stq(e, 0, vd);
        return 1;
    }
    if (g_fp_g4) return 0;
    switch (xo) {
    /* vcmpeqfp vcmpgefp vcmpgtfp (no record form) */
    case 198:
    case 454:
    case 710:
        ldqfc(e, 1, va);
        ldqfc(e, 2, vb);
        E(e, (xo == 198 ? 0x4E20E400u : xo == 454 ? 0x6E20E400u : 0x6EA0E400u) | (2u << 16) | (1u << 5));
        /* (all ones or zeros: no turning round) */
        stq(e, 0, vd);
        return 1;
    }
    switch (xo6 == 46 || xo6 == 47 ? xo6 : xo) {
    case 10:
    case 74:
    case 46:
    case 47:
    case 1034:
    case 1098:
    case 266:
    case 522:
    case 586:
    case 650:
    case 714:
    case 778:
    case 842: fp = 1; break;
    case 906:
    case 970:
        if (!vecint2_on()) return 0;
        fp = 1;
        break;
    default: return 0;
    }
    (void)fp;
    /* a run of vector float operations: the FPSR's flags folded into the FPSCR at its start, and whatever the run
       raised dropped at its end (vrun_close: before any instruction that is not integer or vector, a call or an
       exit). mrs/msr of the FPSR around each operation cost more than the operation */
    if (!e->vrun) {
        static int all = -1;
        if (all < 0) all = getenv("PPCX_NO_FPCLEAN") != 0;
        if (all) {
            E(e, 0x94000000u | (u32)((g_foldc - e->p) & 0x3ffffff));
            e->fpmark = 0;
        }
        /* (clean, rounding nearest: no fold) */
        else {
            u32 *sk;
            ldr_w(e, W9, CPUOFF(fpclean));
            ldr_w(e, W10, CPUOFF(rnset));
            bic_w(e, W9, W9, W10);
            sk = cbz_here(e, W9, 1);
            /* bl foldc: folded, rounding to nearest for the run */
            E(e, 0x94000000u | (u32)((g_foldc - e->p) & 0x3ffffff));
            e->fpmark = 0;
            patch19(sk, e->p);
        }
        e->vrun = 1;
    }
    switch (xo6 == 46 || xo6 == 47 ? xo6 : xo) {
    /* vaddfp vsubfp: v0 = v1 -/+ v2 */
    case 10:
    case 74: {
        static const int pri[] = {1, 2};
        ldqfc(e, 1, va);
        ldqfc(e, 2, vb);
        E(e, (xo == 10 ? 0x4E20D400u : 0x4EA0D400u) | (2u << 16) | (1u << 5) | 0);
        vnan_fix_(e, pri, 2, 1);
        break;
    }
    /* vmaddfp: b + a*c; vnmsubfp: -(a*c - b) */
    case 46:
    case 47: {
        static const int pri[] = {1, 2, 3};
        ldqfc(e, 1, va);
        ldqfc(e, 2, vc);
        ldqfc(e, 3, vb);
        E(e, 0x4EA31C60u); /* mov v0.16b, v3.16b */
        if (xo6 == 47) E(e, 0x6EA0F800u); /* fneg v0.4s, v0.4s */
        E(e, 0x4E22CC20u); /* fmla v0.4s, v1.4s, v2.4s */
        if (xo6 == 47) E(e, 0x6EA0F800u);
        vnan_fix_(e, pri, 3, 1);
        break;
    }
    /* vmaxfp vminfp (+0 is above -0) */
    case 1034:
    case 1098: {
        static const int pri[] = {1, 2};
        ldqfc(e, 1, va);
        ldqfc(e, 2, vb);
        E(e, xo == 1034 ? 0x4E22F420u : 0x4EA2F420u); /* fmax / fmin v0.4s, v1.4s, v2.4s */
        vnan_fix(e, pri, 2);
        break;
    }
    /* vrefp: 1 / b exactly, as altivec.c */
    case 266: {
        static const int pri[] = {2};
        /* fmov v1.4s, #1.0 */
        ldqfc(e, 2, vb);
        E(e, 0x4F03F601u);
        E(e, 0x6E22FC20u); /* fdiv v0.4s, v1.4s, v2.4s */
        vnan_fix_(e, pri, 1, 1);
        break;
    }
    /* vrfin: frintn */
    case 522:
        ldqfc(e, 1, vb);
        E(e, 0x4E218820u);
        break;
    /* vrfiz: frintz */
    case 586:
        ldqfc(e, 1, vb);
        E(e, 0x4EA19820u);
        break;
    /* vrfip: frintp */
    case 650:
        ldqfc(e, 1, vb);
        E(e, 0x4EA18820u);
        break;
    /* vrfim: frintm */
    case 714:
        ldqfc(e, 1, vb);
        E(e, 0x4E219820u);
        break;
    /* vctuxs vctsxs: trunc(b * 2^uimm), saturating (NaN: 0), VSCR[SAT] when out of range */
    case 906:
    case 970: {
        u32 *sk;
        int u = xo == 906;
        ldqfc(e, 1, vb);
        if (!va)
            E(e, (u ? 0x6EA1B800u : 0x4EA1B800u) | (1u << 5)); /* fcvtzu / fcvtzs v0.4s, v1.4s */
        else
            E(e, (u ? 0x6F00FC00u : 0x4F00FC00u) | ((64 - va) << 16) | (1u << 5)); /* ... #uimm fraction bits */
        /* v5 = b * 2^uimm */
        if (va) {
            movi(e, W9, (127u + va) << 23);
            E(e, 0x4E040C00u | (W9 << 5) | 4);
            E(e, 0x6E20DC00u | (4u << 16) | (1u << 5) | 5);
        } else
            E(e, 0x4EA11C25u); /* mov v5, v1 */
        /* v6: -1.0 / -2^31 */
        movi(e, W9, u ? 0xBF800000u : 0xCF000000u);
        E(e, 0x4E040C00u | (W9 << 5) | 6);
        /* v7: 2^32 / 2^31 */
        movi(e, W9, u ? 0x4F800000u : 0x4F000000u);
        E(e, 0x4E040C00u | (W9 << 5) | 7);
        if (u)
            E(e, 0x6EA0E400u | (6u << 16) | (5u << 5) | 6); /* fcmgt v6, v5, v6: above -1 */
        else
            E(e, 0x6E20E400u | (6u << 16) | (5u << 5) | 6); /* fcmge v6, v5, v6: at least -2^31 */
        E(e, 0x6EA0E400u | (5u << 16) | (7u << 5) | 7); /* fcmgt v7, v7, v5: below the top */
        E(e, 0x4E201C00u | (7u << 16) | (6u << 5) | 6); /* and v6, v6, v7 (a NaN: neither) */
        E(e, 0x6EB1A800u | (6u << 5) | 6); /* uminv s6, v6.4s */
        E(e, 0x1E260000u | (6u << 5) | W9); /* fmov w9, s6 */
        sk = cbz_here(e, W9, 1);
        ldr_w(e, W10, CPUOFF(vscr));
        movi(e, W11, 1);
        orr_w(e, W10, W10, W11);
        str_w(e, W10, CPUOFF(vscr));
        patch19(sk, e->p);
        break;
    }
    case 778:
    case 842:
        ldqfc(e, 1, vb); /* vcfux vcfsx: (int) / 2^uimm */
        if (!va)
            E(e, (xo == 778 ? 0x6E21D820u : 0x4E21D820u)); /* ucvtf / scvtf v0.4s, v1.4s */
        else
            E(e, (xo == 778 ? 0x6F00E420u : 0x4F00E420u) | ((64 - va) << 16)); /* ... #uimm fraction bits */
        break;
    }
    stqfc(e, 0, vd);
    return 1;
}

/* lvsl / lvsr: the permute control for an address: (ea & 15) + k, or 16 - (ea & 15) + k */
static int native_lvsl(em_t *e, u32 insn) {
    u32 xo = (insn >> 1) & 0x3ff, vd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31;
    if (!vecjit_on() || CPUOFF(vr) % 16) return 0;
    ra_or_zero(e, W8, (int)ra);
    load_guest_reg(e, W1, (int)rb);
    add_r(e, W8, W8, W1);
    E(e, 0x12000D08u); /* and w8, w8, #15 */
    if (xo == 38) {
        movi(e, W1, 16);
        sub_w(e, W8, W1, W8);
    }
    E(e, 0x4E010D00u | (W8 << 5)); /* dup v0.16b, w8 */
    /* ldr q1, [x9] */
    movx(e, 9, (u64)(uintptr_t)g_iota16);
    E(e, 0x3DC00121u);
    E(e, 0x4E218400u); /* add v0.16b, v0.16b, v1.16b */
    stq(e, 0, vd);
    return 1;
}

/* Emits an AltiVec logic instruction (vand, vandc, vor, vnor, vxor), or hands over to native_vec_more. 0: left to
   altivec.c. */
static int native_vec(em_t *e, u32 insn) {
    u32 xo = insn & 0x7ff, vd = (insn >> 21) & 31, va = (insn >> 16) & 31, vb = (insn >> 11) & 31, op;
    if (CPUOFF(vr) % 16) return 0;
    switch (xo) {
    /* vand  -> and */
    case 1028: op = 0x4E201C00u; break;
    /* vandc -> bic */
    case 1092: op = 0x4E601C00u; break;
    /* vor, vnor -> orr (+ not) */
    case 1156:
    case 1284: op = 0x4EA01C00u; break;
    /* vxor  -> eor */
    case 1220: op = 0x6E201C00u; break;
    default: return native_vec_more(e, insn);
    }
    /* eor v0, v0, v0: zero */
    if (xo == 1220 && va == vb) {
        E(e, 0x6E201C00u);
        stq(e, 0, vd);
        return 1;
    }
    ldq(e, 0, va);
    ldq(e, 1, vb);
    E(e, op | (1u << 16) | (0 << 5) | 0);
    if (xo == 1284) E(e, 0x6E205800u); /* not v0, v0 */
    stq(e, 0, vd);
    return 1;
}

/* PPCX_JITOFF=mask: groups left to the interpreter (bisecting a JIT bug): 1 loads 2 stores 4 immediate
   arithmetic 8 rotates 16 register arithmetic/logic 32 carry 64 compares 128 branches 256 spr/cr 512 shifts 1024
   mul/div 2048 FP */
static unsigned g_groups_off = ~0u;

/* The group of PPCX_JITOFF (above) an instruction belongs to. */
static int insn_group(u32 insn) {
    u32 op = insn >> 26, xo = (insn >> 1) & 0x3ff, xo9 = (insn >> 1) & 0x1ff;
    if (op >= 32 && op <= 35) return 1;
    if (op >= 40 && op <= 43) return 1;
    if (op >= 36 && op <= 39) return 2;
    if (op == 44 || op == 45) return 2;
    if (op == 59 || op == 63 || (op >= 48 && op <= 55)) return 2048;
    if (op == 7) return 1024;
    if (op == 8 || op == 12 || op == 13) return 32;
    if (op == 10 || op == 11) return 64;
    if (op == 14 || op == 15 || (op >= 24 && op <= 29)) return 4;
    if (op == 16 || op == 18 || op == 19) return 128;
    if (op == 20 || op == 21 || op == 23) return 8;
    if (op == 31) {
        if (xo == 23 || xo == 55 || xo == 87 || xo == 119 || xo == 279 || xo == 311 || xo == 343 || xo == 375 ||
            xo == 534 || xo == 790)
            return 1;
        if (xo == 151 || xo == 183 || xo == 215 || xo == 247 || xo == 407 || xo == 439 || xo == 662 || xo == 918 ||
            xo == 1014)
            return 2;
        if (xo9 == 10 || xo9 == 138 || xo9 == 202 || xo9 == 234 || xo9 == 136 || xo9 == 200 || xo9 == 232 || xo9 == 8)
            return 32;
        if (xo9 == 235 || xo9 == 75 || xo9 == 11 || xo9 == 491 || xo9 == 459) return 1024;
        if (xo == 0 || xo == 32) return 64;
        if (xo == 19 || xo == 144 || xo == 339 || xo == 467) return 256;
        if (xo == 24 || xo == 536 || xo == 792 || xo == 824) return 512;
        return 16;
    }
    return 0;
}

static int native1(em_t *e, u32 pc, u32 insn);

/* instructions a run of vector float operations goes on over: integer arithmetic, logic, compares, loads and
   stores (none touches the FPSR), and vector ones (an untranslated one closes it in interp) */
static int vrun_keeps(u32 insn) {
    u32 op = insn >> 26;
    int g;
    if (op == 4) return 1;
    if (op == 1 || op == 17) return 0; /* host calls, sc */
    g = insn_group(insn);
    return g == 1 || g == 2 || g == 4 || g == 8 || g == 16 || g == 32 || g == 64 || g == 512 || g == 1024;
}

static int native(em_t *e, u32 pc, u32 insn) {
    int r;
    if (e->vrun && !vrun_keeps(insn)) vrun_close(e);
    /* (the vector cache: over AltiVec, integer, load and store
       instructions - none of them calls out - not FP, branches, sc) */
    if (vcache_runonly() ? (insn >> 26) != 4 : !vrun_keeps(insn)) vc_reset(e);
    if (g_groups_off == ~0u) {
        const char *v = getenv("PPCX_JITOFF");
        g_groups_off = v ? (unsigned)strtoul(v, 0, 0) : 0;
    }
    if (g_groups_off & (unsigned)insn_group(insn)) {
        vc_reset(e);
        return 0;
    }
    r = native1(e, pc, insn);
    if (!r)
        vc_reset(e); /* (the interpreter: a call) */
    else if ((insn >> 26) == 4 && !vec_is_fp(insn))
        vc_drop(e, (insn >> 21) & 31); /* (written as it is, not kept) */
    else if ((insn >> 26) == 31) { /* the vector loads: lvsl lvebx lvsr lvehx lvewx lvx lvxl */
        u32 xo = (insn >> 1) & 0x3ff;
        if (xo == 6 || xo == 7 || xo == 38 || xo == 39 || xo == 71 || xo == 103 || xo == 359)
            vc_drop(e, (insn >> 21) & 31);
    }
    return r;
}

static int native_fp(em_t *e, u32 pc, u32 insn, int single);
static int native_fpmem(em_t *e, u32 pc, u32 insn);

/* the commpage's hottest routines inline (each is "host call; blr" there; malloc alone takes and drops a spin
   lock and reads thread-specific data on every call): spin locks, pthread_getspecific, pthread_self,
   OSAtomicCompareAndSwap32, barriers. The ids are commpage.c's.
   A thread waiting for a lock counts as in a system call: thread_suspend stops it there at once, not at a check it will
   not reach (the garbage collector suspends threads that wait for it: 0.25 s each time). */
void jit_spinlock_slow(cpu_t *c, reg_t a) {
    unsigned long n = 0;
    c->insc++;
    for (;;) {
        u32 z = 0;
        if (__atomic_compare_exchange_n((u32 *)GPTR(a), &z, 0xffffffffu, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        if (++n == 2000000 && getenv("PPCX_SPINLOG")) {
            fprintf(stderr, "[spin] lock %#llx stuck (lr %#llx)\n", (u64)a, (u64)c->lr);
            fflush(stderr);
        }
        sched_yield();
    }
    c->insc--;
}

/* add x9, x20, w, uxtw */
static void addr_x9(em_t *e, int w) {
    E(e, 0x8B204000u | MOP | ((u32)w << 16) | (X_MEM << 5) | 9);
}

/* Emits host call id in place: locks, compare-and-swap, thread data and barriers as instructions, the others as a
   direct call. Always 1. */
static int native_hc(em_t *e, u32 pc, u32 id) {
    u32 *b;
    switch (id) {
    /* barrier, flush the data cache: dmb ish */
    case 5:
    case 14: E(e, 0xD5033BBFu); return 1;
    /* pthread_self */
    case 16:
        ldr_r(e, W0, CPUOFF(cthread));
        store_guest_reg(e, W0, 3);
        return 1;
    case 12: /* getspecific(key, tsd offset) */
        ldr_r(e, W0, CPUOFF(cthread));
        load_guest_reg(e, W1, 4);
        add_r(e, W0, W0, W1);
        if (WSZ == 8) {
            /* add x0, x0, x1, lsl #3 */
            load_guest_reg(e, W1, 3);
            E(e, 0x8B010C00u);
            note_fault(e, pc);
            E(e, 0xF8604800u | (W0 << 16) | (X_MEM << 5) | W0);
            rev_x(e, W0, W0);
            store_guest_reg(e, W0, 3);
            return 1;
        }
        /* add w0, w0, w1, lsl #2 */
        load_guest_reg(e, W1, 3);
        E(e, 0x0B010800u);
        note_fault(e, pc);
        E(e, 0xB8604800u | (W0 << 16) | (X_MEM << 5) | W0);
        rev_w(e, W0, W0);
        store_guest_reg(e, W0, 3);
        return 1;
    /* spin unlock: stlr wzr */
    case 11:
        load_guest_reg(e, W8, 3);
        pz_check(e, pc);
        addr_x9(e, W8);
        note_fault(e, pc);
        E(e, 0x889FFD3Fu);
        return 1;
    case 9:
    case 10: /* spin try / lock: 0 -> -1 */
        load_guest_reg(e, W5, 3);
        load_guest_reg(e, W8, 3);
        pz_check(e, pc);
        addr_x9(e, W8);
        mov_w(e, W2, WZR);
        movi(e, W4, 0xffffffffu);
        /* casa w2, w4, [x9] */
        note_fault(e, pc);
        E(e, 0x88E07C00u | (W2 << 16) | (9 << 5) | W4);
        cmp_w(e, W2, WZR);
        cset(e, W0, EQ);
        if (id == 9) {
            store_guest_reg(e, W0, 3);
            return 1;
        }
        b = cbz_here(e, W0, 1); /* got it: on */
        flush(e, 0);
        mov_r(e, 1, W5);
        E(e, 0xAA1303E0u);
        call(e, (void *)jit_spinlock_slow);
        reload(e);
        sc_reset(e);
        patch19(b, e->p);
        return 1;
    case 1: /* CAS32(old, new, addr) -> swapped */
        load_guest_reg(e, W2, 3);
        rev_w(e, W2, W2);
        mov_w(e, W6, W2);
        load_guest_reg(e, W4, 4);
        rev_w(e, W4, W4);
        load_guest_reg(e, W8, 5);
        pz_check(e, pc);
        addr_x9(e, W8);
        /* casal w2, w4, [x9] */
        note_fault(e, pc);
        E(e, 0x88E0FC00u | (W2 << 16) | (9 << 5) | W4);
        cmp_w(e, W2, W6);
        cset(e, W0, EQ);
        store_guest_reg(e, W0, 3);
        return 1;
    }
    { /* the rest (memcpy, bzero, atomics, time, ...): commpage.c's routine called straight from the block, which
         goes on after it (the interpreter's way would end the block) */
        int commpage_call(cpu_t * c, u32 n);
        /* (the pc: a fault in it reaches the guest there) */
        flush(e, 0);
        set_pc(e, pc);
        E(e, 0xAA1303E0u);
        movi(e, 1, id);
        call(e, (void *)commpage_call);
        reload(e);
        sc_reset(e);
        return 1;
    }
}

/* an update form's new ra. (64-bit: added again, w8 may be the low word by now - pz_check's stub) */
static void upd_ra(em_t *e, u32 insn) {
    int op = (int)(insn >> 26), ra = (insn >> 16) & 31, rb = (insn >> 11) & 31, d;
    if (WSZ == 4) {
        guest_reg_put(e, ra, W8);
        return;
    }
    d = guest_reg_dst(ra, W8);
    if (op == 31)
        add_r(e, d, guest_reg_src(e, ra, W8), guest_reg_src(e, rb, W1));
    else
        addimm(e, d, guest_reg_src(e, ra, W8), (s32)(int16_t)(insn & 0xffff) & (op >= 58 ? ~3 : ~0));
    guest_reg_put(e, ra, d);
}

/* translate one instruction natively: 1 handled, 2 handled and the block ends, 0 not handled */
static int native1(em_t *e, u32 pc, u32 insn) {
    u32 op = insn >> 26, rd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31, rc = insn & 1;
    s32 simm = (s32)(int16_t)(insn & 0xffff);
    u32 uimm = insn & 0xffff;
    if (op == 59 || op == 63) return native_fp(e, pc, insn, op == 59);
    /* the commpage */
    if (op == 1 && (insn & 0x3ffffffu) < 32 && pc >= 0xffdf8000u && native_hc(e, pc, insn & 0x3ffffffu)) return 1;
    if (op == 46 || op == 47) return native_lmw(e, pc, insn);
    if (op == 4) return native_vec(e, insn);
    if (op == 31 && (insn == (insn & ~0x7feu) + (20u << 1) || (((insn >> 1) & 0x3ff) == 150 && (insn & 1)) ||
                        (WSZ == 8 && (((insn >> 1) & 0x3ff) == 84 || (((insn >> 1) & 0x3ff) == 214 && (insn & 1))))))
        return native_resv(e, pc, insn);
    if (op == 31 && (((insn >> 1) & 0x3ff) == 6 || ((insn >> 1) & 0x3ff) == 38)) return native_lvsl(e, insn);
    if (op == 31 && (((insn >> 1) & 0x3ff) == 103 || ((insn >> 1) & 0x3ff) == 359 || ((insn >> 1) & 0x3ff) == 231 ||
                        ((insn >> 1) & 0x3ff) == 487 ||
                        ((((insn >> 1) & 0x3ff) == 71 || ((insn >> 1) & 0x3ff) == 199) && vecint2_on())))
        return native_vmem(e, pc, insn);
    if ((op >= 48 && op <= 55) || (op == 31 && (((insn >> 1) & 0x3ff) == 983 ||
                                                   ((((insn >> 1) & 0x3ff) >= 535) && (((insn >> 1) & 0x3ff) <= 759) &&
                                                       ((((insn >> 1) & 0x3ff) - 535) % 32 == 0)))))
        return native_fpmem(e, pc, insn);
    const u32 csf = (insn & 0x00200000u) ? SF : 0; /* a compare of whole registers (L) */
    /* (a non-negative displacement off the stack pointer; stdu / stwu check) */
    e->nopz = WSZ == 8 && ra == 1 && op >= 32 && !(insn & 0x8000u);
    switch (op) {
    /* mulli */
    case 7:
        load_guest_reg(e, W0, (int)ra);
        movs_r(e, W1, simm);
        mul_r(e, W0, W0, W1);
        store_guest_reg(e, W0, (int)rd);
        return 1;
    /* subfic */
    case 8:
        load_guest_reg(e, W0, (int)ra);
        movs_r(e, W1, simm);
        subs_r(e, W2, W1, W0);
        store_guest_reg(e, W2, (int)rd);
        ca_from_carry(e);
        return 1;
    /* cmpli */
    case 10: {
        int a = guest_reg_src(e, (int)ra, W0);
        if (uimm < 4096)
            cmpimm_to_cr(e, (int)(rd >> 2), a, (s32)uimm, 0, csf);
        else {
            movi(e, W1, uimm);
            cmpr_to_cr(e, (int)(rd >> 2), a, W1, 0, csf);
        }
        return 1;
    }
    /* cmpi */
    case 11: cmpimm_to_cr(e, (int)(rd >> 2), guest_reg_src(e, (int)ra, W0), simm, 1, csf); return 1;
    case 12:
    case 13:
        load_guest_reg(e, W0, (int)ra);
        movs_r(e, W1, simm);
        adds_r(e, W2, W0, W1);
        store_guest_reg(e, W2, (int)rd);
        ca_from_carry(e);
        /* addic(.) */
        if (op == 13) cr0_of(e, W2);
        return 1;
    /* addi addis */
    case 14:
    case 15: {
        int d = guest_reg_dst((int)rd, W0);
        s32 v = op == 14 ? simm : (s32)(uimm << 16);
        if (!ra)
            movs_r(e, d, v);
        else
            addimm(e, d, guest_reg_src(e, (int)ra, W0), v);
        guest_reg_put(e, (int)rd, d);
        return 1;
    }
    /* bc */
    case 16: emit_bc(e, insn, pc, 0); return 2;
    /* b */
    case 18: {
        s32 li = (s32)(insn & 0x03fffffc);
        if (li & 0x02000000) li -= 0x04000000;
        if (insn & 1) {
            u32 t = (insn & 2) ? bb_ba(pc, (u32)li) : pc + (u32)li;
            set_lr(e, pc + 4);
            if (return_stack_on() && dlink_on() && t != pc + 4)
                exit_call(e, t, pc + 4, 0);
            else
                exit_to(e, t);
            return 2;
        }
        exit_to(e, (insn & 2) ? bb_ba(pc, (u32)li) : pc + (u32)li);
        return 2;
    }
    case 19: {
        u32 xo = (insn >> 1) & 0x3ff;
        /* bclr */
        if (xo == 16) {
            emit_bc(e, insn, pc, 1);
            return 2;
        }
        /* bcctr */
        if (xo == 528) {
            emit_bc(e, insn, pc, 2);
            return 2;
        }
        /* isync: dmb ish (a lock taken: the acquire side) */
        if (xo == 150) {
            E(e, 0xD5033BBFu);
            return 1;
        }
        return native_crlogic(e, insn);
    }
    /* rlwimi / rlwinm */
    case 20:
    case 21: {
        u32 sh = rb, mb = (insn >> 6) & 31, me = (insn >> 1) & 31, m = rotate_mask(mb, me);
        /* the word rotated is in both halves; a mask that wraps takes the high one whole */
        if (WSZ == 8 && (op == 20 || mb > me)) {
            u64 mm = (mb > me ? 0xffffffff00000000ull : 0) | m;
            load_guest_reg(e, W0, (int)rd);
            if (sh)
                ror_w(e, W0, W0, (int)(32 - sh));
            else
                mov_w(e, W0, W0);
            if (mb > me) E(e, 0xAA008000u); /* orr x0, x0, x0, lsl #32 */
            movx(e, W1, mm);
            and_r(e, W0, W0, W1);
            if (op == 20) {
                load_guest_reg(e, W2, (int)ra);
                bic_r(e, W2, W2, W1);
                orr_r(e, W0, W0, W2);
            }
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        }
        if (op == 21) {
            int sv = guest_reg_src(e, (int)rd, W0), d = guest_reg_dst((int)ra, W0);
            if (m == 0xffffffffu) {
                if (sh)
                    ror_w(e, d, sv, (int)(32 - sh));
                else if (WSZ == 8 || d != sv)
                    mov_w(e, d, sv);
            } else if (sh && mb == 0 && me == 31 - sh)
                lsl_wi(e, d, sv, (int)sh); /* slwi */
            else if (sh && me == 31 && sh == 32 - mb)
                lsr_wi(e, d, sv, (int)mb); /* srwi */
            else {
                if (sh) ror_w(e, d, sv, (int)(32 - sh));
                logic_imm(e, 0x12000000u, d, sh ? d : sv, m);
            }
            guest_reg_put(e, (int)ra, d);
            if (rc) cr0_of(e, d);
            return 1;
        }
        load_guest_reg(e, W0, (int)rd);
        if (sh) ror_w(e, W0, W0, (int)(32 - sh));
        movi(e, W1, m);
        and_w(e, W0, W0, W1);
        if (op == 20) {
            load_guest_reg(e, W2, (int)ra);
            bic_w(e, W2, W2, W1);
            orr_w(e, W0, W0, W2);
        }
        store_guest_reg(e, W0, (int)ra);
        if (rc) cr0_of(e, W0);
        return 1;
    }
    /* rlwnm */
    case 23: {
        u32 mb = (insn >> 6) & 31, me = (insn >> 1) & 31;
        if (WSZ == 8 && mb > me) return 0;
        load_guest_reg(e, W0, (int)rd);
        load_guest_reg(e, W1, (int)rb);
        sub_w(e, W1, WZR, W1);
        rorv_w(e, W0, W0, W1);
        movi(e, W1, rotate_mask(mb, me));
        and_w(e, W0, W0, W1);
        store_guest_reg(e, W0, (int)ra);
        if (rc) cr0_of(e, W0);
        return 1;
    }
    /* ori oris xori xoris andi. andis. */
    case 24:
    case 25:
    case 26:
    case 27:
    case 28:
    case 29: {
        u32 v = (op & 1) ? uimm << 16 : uimm;
        /* nop */
        if (op == 24 && rd == 0 && ra == 0 && uimm == 0) return 1;
        {
            int a = guest_reg_src(e, (int)rd, W0), d = guest_reg_dst((int)ra, W0);
            if (v == 0 && op <= 27) {
                if (d != a) mov_r(e, d, a);
            } else
                logic_imm(e, op <= 25 ? 0x32000000u : op <= 27 ? 0x52000000u : 0x12000000u, d, a, v);
            guest_reg_put(e, (int)ra, d);
            if (op >= 28) cr0_of(e, d);
            return 1;
        }
    }
    /* lwz lwzu lbz lbzu lhz lhzu lha lhau */
    case 32:
    case 33:
    case 34:
    case 35:
    case 40:
    case 41:
    case 42:
    case 43: {
        int upd = op & 1, size = (op == 32 || op == 33) ? 4 : (op == 34 || op == 35) ? 1 : 2, sx = op >= 42;
        if (upd && (ra == 0 || ra == rd)) return 0;
        if (!ra)
            movs_r(e, W8, simm);
        else
            addimm(e, W8, guest_reg_src(e, (int)ra, W8), simm);
        {
            int d = guest_reg_dst((int)rd, W0);
            load(e, d, size, sx, pc);
            guest_reg_put(e, (int)rd, d);
        }
        if (upd) upd_ra(e, insn);
        return 1;
    }
    /* stw stwu stb stbu sth sthu */
    case 36:
    case 37:
    case 38:
    case 39:
    case 44:
    case 45: {
        int upd = op & 1, size = op <= 37 ? 4 : op <= 39 ? 1 : 2;
        if (upd && ra == 0) return 0;
        if (!ra)
            movs_r(e, W8, simm);
        else
            addimm(e, W8, guest_reg_src(e, (int)ra, W8), simm);
        store(e, guest_reg_src(e, (int)rd, W2), size, pc);
        if (upd) upd_ra(e, insn);
        return 1;
    }
    case 31: {
        u32 xo = (insn >> 1) & 0x3ff, xo9 = (insn >> 1) & 0x1ff, oe = (insn >> 10) & 1;
        if (!oe) switch (xo9) {
            /* add subf */
            case 266:
            case 40: {
                int a = guest_reg_src(e, (int)ra, W0), b = guest_reg_src(e, (int)rb, W1),
                    d = guest_reg_dst((int)rd, W0);
                if (xo9 == 266)
                    add_r(e, d, a, b);
                else
                    sub_r(e, d, b, a);
                guest_reg_put(e, (int)rd, d);
                if (rc) cr0_of(e, d);
                return 1;
            }
            /* addc */
            case 10:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                adds_r(e, W0, W0, W1);
                store_guest_reg(e, W0, (int)rd);
                ca_from_carry(e);
                if (rc) cr0_of(e, W0);
                return 1;
            /* adde addze addme subfe subfze subfme */
            case 138:
            case 202:
            case 234:
            case 136:
            case 200:
            case 232: {
                int sub = xo9 == 136 || xo9 == 200 || xo9 == 232;
                load_guest_reg(e, W0, (int)ra);
                if (sub) orn_r(e, W0, WZR, W0);
                if (xo9 == 138 || xo9 == 136)
                    load_guest_reg(e, W1, (int)rb);
                else if (xo9 == 202 || xo9 == 200)
                    mov_w(e, W1, WZR);
                else
                    movs_r(e, W1, -1);
                carry_from_ca(e);
                adcs_r(e, W0, W0, W1);
                store_guest_reg(e, W0, (int)rd);
                ca_from_carry(e);
                if (rc) cr0_of(e, W0);
                return 1;
            }

            /* subfc */
            case 8:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                subs_r(e, W0, W1, W0);
                store_guest_reg(e, W0, (int)rd);
                ca_from_carry(e);
                if (rc) cr0_of(e, W0);
                return 1;
            /* neg */
            case 104:
                load_guest_reg(e, W0, (int)ra);
                sub_r(e, W0, WZR, W0);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            /* mullw */
            case 235: {
                int a = guest_reg_src(e, (int)ra, W0), b = guest_reg_src(e, (int)rb, W1),
                    d = guest_reg_dst((int)rd, W0);
                if (WSZ == 8)
                    smull(e, d, a, b);
                else
                    mul_w(e, d, a, b);
                guest_reg_put(e, (int)rd, d);
                if (rc) cr0_of(e, d);
                return 1;
            }
            /* mulhw mulhwu */
            case 75:
            case 11:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                if (xo9 == 75)
                    smull(e, W0, W0, W1);
                else
                    umull(e, W0, W0, W1);
                if (WSZ == 8 && xo9 == 75)
                    asr_xi(e, W0, W0, 32);
                else
                    lsr_x32(e, W0, W0);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            /* divw: x/0 = 0, INT_MIN/-1 = -1 (SL Rosetta) */
            case 491: {
                u32 *z, *ov, *done1, *done2;
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                z = cbz_here(e, W1, 0);
                movi(e, W2, 0x80000000u);
                cmp_w(e, W0, W2);
                ov = bcond_here(e, NE);
                E(e, 0x3100043Fu | (W1 << 5)); /* cmn w1, #1 */
                done1 = bcond_here(e, NE);
                /* b out */
                movi(e, W0, 0xffffffffu);
                done2 = (u32 *)e->p;
                E(e, 0x14000000u);
                patch19(ov, e->p);
                patch19(done1, e->p);
                sdiv_w(e, W0, W0, W1);
                {
                    u32 *out = (u32 *)e->p;
                    E(e, 0x14000000u);
                    patch19(z, e->p);
                    mov_w(e, W0, WZR);
                    *done2 |= (u32)((e->p - done2) & 0x3ffffff);
                    *out |= (u32)((e->p - out) & 0x3ffffff);
                }
                if (WSZ == 8) sxtw_x(e, W0, W0);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            }
#ifdef PPCX64
            /* mulld */
            case 233:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                mul_r(e, W0, W0, W1);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            /* mulhd mulhdu: smulh / umulh x0, x0, x1 */
            case 73:
            case 9:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                E(e, xo9 == 73 ? 0x9B417C00u : 0x9BC17C00u);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            /* divd: x/0 = 0, INT64_MIN/-1 = 0, as the interpreter */
            case 489:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                R3(0x9AC00C00u, W3, W0, W1);
                movx(e, W2, 1ull << 63);
                subs_r(e, WZR, W0, W2);
                E(e, 0xBA410820u); /* ccmn x1, #1, #0, eq */
                csel_x(e, W0, WZR, W3, EQ);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            /* divdu */
            case 457:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                R3(0x9AC00800u, W0, W0, W1);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
#endif
            /* divwu (x/0 = 0 on arm64) */
            case 459:
                load_guest_reg(e, W0, (int)ra);
                load_guest_reg(e, W1, (int)rb);
                udiv_w(e, W0, W0, W1);
                store_guest_reg(e, W0, (int)rd);
                if (rc) cr0_of(e, W0);
                return 1;
            }
        switch (xo) {
        /* cmp cmpl */
        case 0:
        case 32:
            cmpr_to_cr(e, (int)(rd >> 2), guest_reg_src(e, (int)ra, W0), guest_reg_src(e, (int)rb, W1), xo == 0, csf);
            return 1;
        /* mfcr */
        case 19:
            ldr_w(e, W0, CPUOFF(cr));
            store_guest_reg(e, W0, (int)rd);
            return 1;
        /* mtcrf */
        case 144: {
            u32 crm = (insn >> 12) & 0xff, m = 0;
            int k;
            for (k = 0; k < 8; k++)
                if (crm & (0x80 >> k)) m |= 0xf0000000u >> (4 * k);
            ldr_w(e, W0, CPUOFF(cr));
            load_guest_reg(e, W1, (int)rd);
            movi(e, W2, m);
            and_w(e, W1, W1, W2);
            bic_w(e, W0, W0, W2);
            orr_w(e, W0, W0, W1);
            str_w(e, W0, CPUOFF(cr));
            return 1;
        }
        /* mfspr mtspr: XER LR CTR */
        case 339:
        case 467: {
            /* (SPRG3: the thread pointer, read only) */
            u32 spr = ((insn >> 16) & 31) | ((insn >> 6) & 0x3e0), off = spr == 8     ? CPUOFF(lr)
                                                                         : spr == 9   ? CPUOFF(ctr)
                                                                         : spr == 1   ? CPUOFF(xer)
                                                                         : spr == 256 ? CPUOFF(vrsave)
                                                                         : (spr == 259 || spr == 275) && xo == 339
                                                                             ? CPUOFF(cthread)
                                                                             : 0;
            if (!off && spr != 1) return 0;
            /* (whole registers) */
            if (WSZ == 8 && (off == CPUOFF(lr) || off == CPUOFF(ctr) || off == CPUOFF(cthread))) {
                if (xo == 339) {
                    ldr_x(e, W0, off);
                    store_guest_reg(e, W0, (int)rd);
                } else
                    str_x(e, guest_reg_src(e, (int)rd, W0), off);
                return 1;
            }
            if (xo == 339) {
                ldr_w(e, W0, spr == 1 ? CPUOFF(xer) : off);
                store_guest_reg(e, W0, (int)rd);
            } else {
                load_guest_reg(e, W0, (int)rd);
                if (spr == 1) {
                    movi(e, W1, 0xe000007fu);
                    and_w(e, W0, W0, W1);
                }
                str_w(e, W0, spr == 1 ? CPUOFF(xer) : off);
            }
            return 1;
        }
        /* and andc or orc xor nand nor eqv */
        case 28:
        case 60:
        case 444:
        case 412:
        case 316:
        case 476:
        case 124:
        case 284: {
            /* mr */
            if (xo == 444 && rd == rb) {
                int sv = guest_reg_src(e, (int)rd, W0), d = guest_reg_dst((int)ra, W0);
                if (d != sv) mov_r(e, d, sv);
                guest_reg_put(e, (int)ra, d);
                if (rc) cr0_of(e, d);
                return 1;
            }
            {
                int a = guest_reg_src(e, (int)rd, W0), b = guest_reg_src(e, (int)rb, W1),
                    d = guest_reg_dst((int)ra, W0);
                switch (xo) {
                case 28: and_r(e, d, a, b); break;
                case 60: bic_r(e, d, a, b); break;
                case 444: orr_r(e, d, a, b); break;
                case 412: orn_r(e, d, a, b); break;
                case 316: eor_r(e, d, a, b); break;
                case 476:
                    and_r(e, d, a, b);
                    orn_r(e, d, WZR, d);
                    break;
                case 124:
                    orr_r(e, d, a, b);
                    orn_r(e, d, WZR, d);
                    break;
                case 284: eon_r(e, d, a, b); break;
                }
                guest_reg_put(e, (int)ra, d);
                if (rc) cr0_of(e, d);
                return 1;
            }
        }
        /* extsb */
        case 954:
            load_guest_reg(e, W0, (int)rd);
            sxtb_r(e, W0, W0);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        /* extsh */
        case 922:
            load_guest_reg(e, W0, (int)rd);
            sxth_r(e, W0, W0);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        /* cntlzw */
        case 26:
            load_guest_reg(e, W0, (int)rd);
            clz_w(e, W0, W0);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
#ifdef PPCX64
        /* extsw */
        case 986: {
            int d = guest_reg_dst((int)ra, W0);
            sxtw_x(e, d, guest_reg_src(e, (int)rd, W0));
            guest_reg_put(e, (int)ra, d);
            if (rc) cr0_of(e, d);
            return 1;
        }
        /* cntlzd */
        case 58:
            load_guest_reg(e, W0, (int)rd);
            E(e, 0xDAC01000u);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        /* sld srd: 64 and more: 0 */
        case 27:
        case 539:
            load_guest_reg(e, W0, (int)rd);
            load_guest_reg(e, W1, (int)rb);
            if (xo == 27)
                lslv_x(e, W2, W0, W1);
            else
                lsrv_x(e, W2, W0, W1);
            /* tst w1, #0x40 */
            E(e, 0x721A003Fu);
            csel_x(e, W0, WZR, W2, NE);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        /* sradi: CA = negative and a 1 bit shifted out */
        case 826:
        case 827: {
            u32 n = rb | (insn & 2) << 4;
            load_guest_reg(e, W0, (int)rd);
            if (n) {
                lsl_xi(e, W4, W0, 64 - (int)n);
                subs_r(e, WZR, W4, WZR);
                cset(e, W4, NE);
                lsr_xi(e, W5, W0, 63);
                and_w(e, W4, W4, W5);
                asr_xi(e, W0, W0, (int)n);
            } else
                mov_w(e, W4, WZR);
            ldr_w(e, W5, CPUOFF(xer));
            bfi_w(e, W5, W4, 29, 1);
            str_w(e, W5, CPUOFF(xer));
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        }
        /* ldx ldux lwax lwaux stdx stdux */
        case 21:
        case 53:
        case 341:
        case 373:
        case 149:
        case 181: {
            int upd = xo == 53 || xo == 373 || xo == 181;
            if (upd && (ra == 0 || (ra == rd && xo != 181))) return 0;
            if (!ra)
                mov_r(e, W8, guest_reg_src(e, (int)rb, W8));
            else
                add_r(e, W8, guest_reg_src(e, (int)ra, W8), guest_reg_src(e, (int)rb, W1));
            if (xo == 149 || xo == 181)
                store(e, guest_reg_src(e, (int)rd, W2), 8, pc);
            else {
                int d = guest_reg_dst((int)rd, W0);
                load(e, d, xo >= 341 ? 4 : 8, xo >= 341, pc);
                guest_reg_put(e, (int)rd, d);
            }
            if (upd) upd_ra(e, insn);
            return 1;
        }
#endif
        /* slw srw: and x1, x1, #0x3f */
        case 24:
        case 536:
            load_guest_reg(e, W0, (int)rd);
            load_guest_reg(e, W1, (int)rb);
            E(e, 0x92401421u);
            mov_w(e, W0, W0);
            if (xo == 24)
                lslv_x(e, W0, W0, W1);
            else
                lsrv_x(e, W0, W0, W1);
            mov_w(e, W0, W0);
            store_guest_reg(e, W0, (int)ra);
            if (rc) cr0_of(e, W0);
            return 1;
        /* sraw srawi */
        case 792:
        case 824: {
            load_guest_reg(e, W0, (int)rd);
            /* n (0..63) */
            if (xo == 792) {
                load_guest_reg(e, W1, (int)rb);
                E(e, 0x92401421u);
            } else
                movi(e, W1, rb);
            sxtw_x(e, W2, W0);
            asrv_x(e, W3, W2, W1);
            /* CA = negative and a 1 bit shifted out: rs & ~(-1 << n) (64-bit, low half) */
            /* sxtw x4, w4 (= -1) */
            movi(e, W4, 0xffffffffu);
            E(e, 0x93407C84u);
            lslv_x(e, W4, W4, W1);
            bic_w(e, W4, W0, W4);
            cmp_w(e, W4, WZR);
            cset(e, W4, NE);
            lsr_wi(e, W5, W0, 31);
            and_w(e, W4, W4, W5);
            ldr_w(e, W5, CPUOFF(xer));
            bfi_w(e, W5, W4, 29, 1);
            str_w(e, W5, CPUOFF(xer));
            store_guest_reg(e, W3, (int)ra);
            if (rc) cr0_of(e, W3);
            return 1;
        }
        /* lwzx lwzux lbzx lbzux lhzx lhzux lhax lhaux lwbrx lhbrx */
        case 23:
        case 55:
        case 87:
        case 119:
        case 279:
        case 311:
        case 343:
        case 375:
        case 534:
        case 790: {
            int upd = xo == 55 || xo == 119 || xo == 311 || xo == 375, size = (xo == 23 || xo == 55 || xo == 534) ? 4
                                                                              : (xo == 87 || xo == 119)           ? 1
                                                                                                                  : 2;
            if (upd && (ra == 0 || ra == rd)) return 0;
            if (!ra)
                mov_r(e, W8, guest_reg_src(e, (int)rb, W8));
            else
                add_r(e, W8, guest_reg_src(e, (int)ra, W8), guest_reg_src(e, (int)rb, W1));
            {
                int d = guest_reg_dst((int)rd, W0);
                load(e, d, size, xo == 343 || xo == 375, pc);
                if (xo == 534) rev_w(e, d, d);
                /* (QuartzCore's pixel code: 34 places, each a trip to the interpreter) */
                if (xo == 790) {
                    rev16_w(e, d, d);
                    uxth_w(e, d, d);
                }
                guest_reg_put(e, (int)rd, d);
            }
            if (upd) upd_ra(e, insn);
            return 1;
        }
        /* stwx stwux stbx stbux sthx sthux stwbrx sthbrx */
        case 151:
        case 183:
        case 215:
        case 247:
        case 407:
        case 439:
        case 662:
        case 918: {
            int upd = xo == 183 || xo == 247 || xo == 439, size = (xo == 151 || xo == 183 || xo == 662) ? 4
                                                                  : (xo == 215 || xo == 247)            ? 1
                                                                                                        : 2;
            if (upd && ra == 0) return 0;
            if (!ra)
                mov_r(e, W8, guest_reg_src(e, (int)rb, W8));
            else
                add_r(e, W8, guest_reg_src(e, (int)ra, W8), guest_reg_src(e, (int)rb, W1));
            {
                int v = guest_reg_src(e, (int)rd, W2);
                if (xo == 662) {
                    rev_w(e, W2, v);
                    v = W2;
                }
                if (xo == 918) {
                    rev16_w(e, W2, v);
                    v = W2;
                }
                store(e, v, size, pc);
            }
            if (upd) upd_ra(e, insn);
            return 1;
        }
        case 86:
        case 278:
            return 1; /* dcbf dcbt: nothing to do */
        /* dst dstst dss (AltiVec data stream hints): nothing either */
        case 342:
        case 374:
        case 822: return 1;
        /* lswi / stswi: nb bytes (0: 32) at (ra|0), four to a register from rd up, wrapping to r0;
           a last partial register filled from its high byte, the rest zero. CodeWarrior's struct
           copies (Bejeweled 2, Zoo Tycoon 2: ~100 places each) */
        case 597:
        case 725: {
            u32 nb = rb ? rb : 32, r = rd, k, j, nreg = (nb + 3) / 4;
            /* (ra overwritten: the interpreter) */
            if (xo == 597 && ra) {
                for (k = 0; k < nreg; k++)
                    if (((rd + k) & 31) == ra) return 0;
            }
            ra_or_zero(e, W8, (int)ra);
            pz_check(e, pc);
            for (k = 0; k < nb; k += 4, r = (r + 1) & 31) {
                u32 left = nb - k < 4 ? nb - k : 4;
                if (xo == 597) {
                    if (left == 4) {
                        addi_r(e, W9, W8, k);
                        note_fault(e, pc);
                        E(e, 0xB8604800u | MOP | (W9 << 16) | (X_MEM << 5) | W0);
                        rev_w(e, W0, W0);
                    } else {
                        mov_w(e, W0, WZR);
                        for (j = 0; j < left; j++) {
                            addi_r(e, W9, W8, k + j);
                            note_fault(e, pc);
                            E(e, 0x38604800u | MOP | (W9 << 16) | (X_MEM << 5) | W1);
                            lsl_wi(e, W1, W1, 24 - 8 * (int)j);
                            orr_w(e, W0, W0, W1);
                        }
                    }
                    store_guest_reg(e, W0, (int)r);
                } else {
                    load_guest_reg(e, W0, (int)r);
                    if (left == 4) {
                        rev_w(e, W1, W0);
                        addi_r(e, W9, W8, k);
                        note_fault(e, pc);
                        E(e, 0xB8204800u | MOP | (W9 << 16) | (X_MEM << 5) | W1);
                    } else
                        for (j = 0; j < left; j++) {
                            lsr_wi(e, W1, W0, 24 - 8 * (int)j);
                            addi_r(e, W9, W8, k + j);
                            note_fault(e, pc);
                            E(e, 0x38204800u | MOP | (W9 << 16) | (X_MEM << 5) | W1);
                        }
                }
            }
            return 1;
        }
        /* dcbz: 32 bytes (a G4's line) zeroed at (ra|0 + rb) & ~31 */
        case 1014: {
            if (!ra)
                mov_r(e, W8, guest_reg_src(e, (int)rb, W8));
            else
                add_r(e, W8, guest_reg_src(e, (int)ra, W8), guest_reg_src(e, (int)rb, W1));
            u32 line = WSZ == 8 && (insn & 0x00200000u) ? 128 : 32, k; /* (dcbzl: a G5's 128) */
            movs_r(e, W9, (s32)-line);
            and_r(e, W8, W8, W9);
            pz_check(e, pc);
            E(e, 0x8B284289u | MOP); /* add x9, x20, w8, uxtw */
            /* stp xzr, xzr, [x9, #k] */
            for (k = 0; k < line; k += 16) {
                note_fault(e, pc);
                E(e, 0xA9007D3Fu | (k / 8) << 15);
            }
            return 1;
        }
        /* sync / lwsync, eieio: dmb ish. (They were nothing: on this
           weakly ordered core a lock's release could be seen
           before the stores it protected - QuickTime's read
           requests, CarbonCore's semaphores, malloc) */
        case 598:
        case 854: E(e, 0xD5033BBFu); return 1;
        }
        return 0;
    }
#ifdef PPCX64
    /* the 64-bit rotates */
    case 30: {
        u32 xo = (insn >> 2) & 7, sh = rb | (insn & 2) << 4, mb = ((insn >> 6) & 31) | (insn & 32);
        u64 m;
        int sv, d;
        if (xo > 3) return 0; /* (rldcl, rldcr) */
        sv = guest_reg_src(e, (int)rd, W0);
        d = guest_reg_dst((int)ra, W0);
        /* clrldi */
        if (xo == 0 && sh == 0 && mb) ubfm_x(e, d, sv, 0, 63 - (int)mb);
        /* srdi, extrdi */
        else if (xo == 0 && mb >= 64 - sh && sh)
            ubfm_x(e, d, sv, 64 - (int)sh, 64 - (int)sh + 63 - (int)mb);
        /* sldi */
        else if (xo == 1 && mb == 63 - sh)
            lsl_xi(e, d, sv, (int)sh);
        else {
            u32 lo = xo == 1 ? 0 : mb, hi = xo == 0 ? 63 : xo == 1 ? mb : 63 - sh;
            u64 m1 = ~0ull >> lo, m2 = hi == 63 ? ~0ull : ~(~0ull >> (hi + 1));
            m = lo <= hi ? m1 & m2 : m1 | m2;
            if (sh)
                ror_xi(e, W0, sv, 64 - (int)sh);
            else if (sv != W0)
                mov_r(e, W0, sv);
            /* and x0, x0, #m (a run of ones, perhaps round the ends: always an immediate) */
            if (~m) {
                int len = __builtin_popcountll(m), lsb = 63 - (int)hi;
                u32 im = 1u << 22 | (u32)((64 - lsb) & 63) << 16 | (u32)(len - 1) << 10;
                E(e, 0x92000000u | im | W0 << 5 | W0);
                /* rldimi */
                if (xo == 3) {
                    load_guest_reg(e, W2, (int)ra);
                    movx(e, W1, ~m);
                    and_r(e, W2, W2, W1);
                    orr_r(e, W0, W0, W2);
                }
            }
            d = W0;
        }
        guest_reg_put(e, (int)ra, d);
        if (rc) cr0_of(e, d);
        return 1;
    }
    /* ld ldu lwa std stdu */
    case 58:
    case 62: {
        int k = insn & 3, upd = k == 1;
        if (k == 3 || (op == 62 && k > 1) || (upd && (ra == 0 || (ra == rd && op == 58)))) return 0;
        if (!ra)
            movs_r(e, W8, simm & ~3);
        else
            addimm(e, W8, guest_reg_src(e, (int)ra, W8), simm & ~3);
        if (op == 62)
            store(e, guest_reg_src(e, (int)rd, W2), 8, pc);
        else {
            int d = guest_reg_dst((int)rd, W0);
            load(e, d, k == 2 ? 4 : 8, k == 2, pc);
            guest_reg_put(e, (int)rd, d);
        }
        if (upd) upd_ra(e, insn);
        return 1;
    }
#endif
    }
    return 0;
}

/* ---------------- floating point (SL Rosetta's FPSCR rules, cpu.c fpu_exec) ----------------
   Native when FPSCR rounds to nearest (the host's FPCR always does here) and the result is not a NaN; a
   NaN result, an fdiv by zero or NaN, a conversion out of range: the interpreter redoes the instruction
   (nothing is written before those checks). FPSCR: OX UX ZX XX from the host's FPSR flags (FX when one
   is new; FI and FR cleared when exact), FPRF = the condition code. */
extern int g_fp_g4;
#define FOFF(n) (CPUOFF(fpr) + 8 * (u32)(n))

static void ldr_d(em_t *e, int dt, u32 off) {
    E(e, 0xFD400000u | ((off / 8) << 10) | (X_CPU << 5) | (u32)dt);
}

static void str_d(em_t *e, int dt, u32 off) {
    E(e, 0xFD000000u | ((off / 8) << 10) | (X_CPU << 5) | (u32)dt);
}

#define F3(op, d, n, m) E(e, (op) | ((u32)(m) << 16) | ((u32)(n) << 5) | (u32)(d))

static void fcmp_d(em_t *e, int n, int m) {
    E(e, 0x1E602000u | ((u32)m << 16) | ((u32)n << 5));
}

static void fcmp0_d(em_t *e, int n) {
    E(e, 0x1E602008u | ((u32)n << 5));
}

/* s <- d */
static void fcvt_sd(em_t *e, int d, int n) {
    E(e, 0x1E624000u | ((u32)n << 5) | (u32)d);
}

/* d <- s */
static void fcvt_ds(em_t *e, int d, int n) {
    E(e, 0x1E22C000u | ((u32)n << 5) | (u32)d);
}

/* mrs x, fpsr */
static void fpsr_read(em_t *e, int x) {
    E(e, 0xD53B4420u | (u32)x);
}

static void fpsr_keep(em_t *e) { /* after stfs's conversion: its flags undone (stfs sets none) */
    /* cmp x11, x12 */
    fpsr_read(e, 12);
    E(e, 0xEB0C017Fu);
    E(e, 0x54000040u); /* b.eq +8 */
    E(e, 0xD51B442Bu); /* msr fpsr, x11 */
}

static u32 *b_here(em_t *e) {
    u32 *p = e->p;
    E(e, 0x14000000u);
    return p;
}

static void patch26(u32 *at, u32 *to) {
    *at |= (u32)((to - at) & 0x3ffffff);
}

static void adr_x(em_t *e, int rd, const void *to);

static void rn_guard(em_t *e, u32 **slow, int *ns) { /* FPSCR RN != nearest: slow */
    /* tst w9, #3 */
    ldr_w(e, W9, CPUOFF(fpscr));
    E(e, 0x7200041Fu | (W9 << 5));
    slow[(*ns)++] = bcond_here(e, NE);
}

void jit_interp_one(cpu_t *c);

/* RN != nearest, or FI / FR set (only a program's own mtfsf can: SL Rosetta never sets them; an exact op
   would clear them), checked once per block (only an interpreted mtfsf and the like change RN, FI or FR,
   and they reset fpok):
   when it fails, this instruction runs in the interpreter and the block is left */
static void fp_guard_block(em_t *e, u32 pc) {
    u32 *ok;
    fp_dirty(e);
    if (e->fpok) return;
    /* tst w9, w10 */
    ldr_w(e, W9, CPUOFF(fpscr));
    movi(e, W10, rnjit_on() ? 0x60000u : 0x60003u);
    E(e, 0x6A0A013Fu);
    ok = bcond_here(e, EQ);
    flush(e, 0);
    set_pc(e, pc);
    E(e, 0xAA1303E0u);
    call(e, (void *)jit_interp_one);
    reload(e);
    epilogue(e);
    patch19(ok, e->p);
    if (rnjit_on()) {
        /* RN not nearest: the host's rounding set to it (ARM FPCR.RMode: PPC RN 1 toward zero -> 3, 2 +inf -> 1, 3 -inf
           -> 2), cpu->rnset noted: every way out to C puts nearest back (foldc), every way back in (reload, the end of
           a vector run) sets RN's again (rnapply). Photoshop's CoolType and CoreGraphics ran their FP code in the
           interpreter under another rounding, an instruction at a time. PPCX_NO_RNJIT=1: the interpreter, as before. */
        u32 *nn;
        movi(e, W10, 3);
        and_w(e, W10, W9, W10);
        nn = cbz_here(e, W10, 0);
        /* lsrv w11, w11, w10 */
        lsl_wi(e, W10, W10, 1);
        movi(e, W11, 0x9C);
        E(e, 0x1AC02400u | (W10 << 16) | (W11 << 5) | W11);
        movi(e, W10, 3);
        and_w(e, W11, W11, W10);
        /* mrs x12, fpcr; rmode; msr fpcr, x12 */
        E(e, 0xD53B440Cu);
        bfi_w(e, W12, W11, 22, 2);
        E(e, 0xD51B440Cu);
        movi(e, W10, 1);
        str_w(e, W10, CPUOFF(rnset));
        str_w(e, WZR, CPUOFF(fpclean));
        {
            u32 *dn = b_here(e), *sk;
            /* RN nearest: put the host's back if an earlier RN had changed it (mtfsf* in this block) */
            patch19(nn, e->p);
            ldr_w(e, W11, CPUOFF(rnset));
            sk = cbz_here(e, W11, 0);
            E(e, 0xD53B440Cu);
            movi(e, W11, 0xC00000u);
            bic_w(e, W12, W12, W11);
            E(e, 0xD51B440Cu);
            str_w(e, WZR, CPUOFF(rnset));
            patch19(sk, e->p);
            patch26(dn, e->p);
        }
    }
    e->fpok = 1;
}

/* FPSCR from the host flags in x10 (FPSR) and FPRF from d(r) vs 0; the FPSCR is in w9 (fp_guard_block) */
__attribute__((unused)) static void fpscr_update(em_t *e, int r, int set_fprf) {
    E(e, 0x1200114Cu); /* and w12, w10, #0x1f */
    adr_x(e, 11, g_fptab);
    E(e, 0xB8605800u | (W12 << 16) | (11u << 5) | W11); /* ldr w11, [x11, w12, uxtw #2] */
    bic_w(e, W12, W11, W9);
    cmp_w(e, W12, WZR);
    cset(e, W12, NE);
    E(e, 0x2A0C7D29u); /* orr w9, w9, w12, lsl #31 (FX: a new exception) */
    orr_w(e, W9, W9, W11);
    if (set_fprf) {
        fcmp0_d(e, r);
        /* csel w10, w12, w10, mi */
        movi(e, W10, 4);
        movi(e, W12, 8);
        E(e, 0x1A8A418Au);
        /* csel w10, w12, w10, eq */
        movi(e, W12, 2);
        E(e, 0x1A8A018Au);
        bfi_w(e, W9, W10, 12, 5);
    }
    str_w(e, W9, CPUOFF(fpscr));
}

/* (the block's earlier note, if any, made nops: only the last one counts) */
static void fprf_later(em_t *e, u32 frt) {
    if (e->fprf_at && e->fprf_at[0] == 0x52800009u + ((e->fprf_at[0] >> 5 & 0xffff) << 5)) {
        e->fprf_at[0] = 0xD503201Fu;
        e->fprf_at[1] = 0xD503201Fu;
    }
    /* mov w9, #frt+1 */
    e->fprf_at = e->p;
    E(e, 0x52800009u | ((frt + 1) << 5));
    str_w(e, W9, CPUOFF(fprf_pend));
}

/* The FPSCR's exception bits and FPRF are brought up to date lazily: an arithmetic instruction leaves its
   exceptions in the host FPSR (sticky) and notes which FPR holds its result; the fold stub turns them into
   FPSCR bits at every way out to C (flush), before a record form's CR1 and before fctiw. Reading the FPSR
   after every instruction (mrs is slow) took three quarters of the time of float code. */
static void fold_now(em_t *e) {
    E(e, 0x94000000u | (u32)((g_fold - e->p) & 0x3ffffff));
    e->fpmark = 0;
}

/* scalar FP code that may leave flags in the host FPSR: cpu->fpclean = 0 (once until the next fold). A run of vector
   float operations folds at its start only when it is 0: Pages' 3D charts (QuartzCore's AltiVec fragment loops)
   spent 13% of the drag in the fold's mrs, once per loop turn. PPCX_NO_FPCLEAN=1: a fold at every run. */
static void fp_dirty(em_t *e) {
    if (!e->fpmark) {
        str_w(e, WZR, CPUOFF(fpclean));
        e->fpmark = 1;
    }
}

static void cr1_from_fpscr(em_t *e) {
    fold_now(e);
    ldr_w(e, W9, CPUOFF(fpscr));
    lsr_wi(e, W9, W9, 28);
    ldr_w(e, W11, CPUOFF(cr));
    bfi_w(e, W11, W9, 24, 4);
    str_w(e, W11, CPUOFF(cr));
}

/* FPRs cached in d8-d15 within a block (callee-saved: they survive the C calls; the enter stub saves the
   caller's). Written through: the cpu's copy is always current, so a way out stores nothing, and a slot is
   dropped freely. A result read again by the next instruction no longer waits on a store and a load. */
static void sc_reset(em_t *e) {
    memset(e->sslot, -1, sizeof e->sslot);
    memset(e->sguest2, -1, sizeof e->sguest2);
}

static void sc_drop(em_t *e, u32 fr) {
    if (e->sslot[fr] >= 0) {
        e->sguest2[e->sslot[fr]] = -1;
        e->sslot[fr] = -1;
    }
}

static void fc_reset(em_t *e) {
    memset(e->fslot, -1, sizeof e->fslot);
    memset(e->sguest, -1, sizeof e->sguest);
    sc_reset(e);
}

static void fc_drop(em_t *e, u32 fr) {
    if (e->fslot[fr] >= 0) {
        e->sguest[e->fslot[fr]] = -1;
        e->fslot[fr] = -1;
    }
    sc_drop(e, fr);
}

/* single copies, in s16-s23 (caller-saved: dropped at every C call). A chain of single-precision
   arithmetic then runs in single precision with no conversion on the chain (fcvt there and back took six
   cycles a link); a value is kept only when it is exactly a single (lfs, a single result). */
static void sc_set(em_t *e, u32 fr, int sreg) { /* fr's single copy = s(sreg) */
    int k = e->sslot[fr];
    if (k < 0) {
        int n;
        k = e->snext2;
        for (n = 0; n < 8 && (e->spin2 >> k & 1); n++) k = (k + 1) & 7;
        e->snext2 = (k + 1) & 7;
        if (e->sguest2[k] >= 0) e->sslot[(int)e->sguest2[k]] = -1;
        e->sguest2[k] = (signed char)fr;
        e->sslot[fr] = (signed char)k;
    }
    if (16 + k != sreg) E(e, 0x1E204000u | ((u32)sreg << 5) | (u32)(16 + k)); /* fmov s(16+k), s(sreg) */
}

static int sc_src(em_t *e, u32 fr) {
    if (e->sslot[fr] < 0) return -1;
    e->spin2 |= 1 << e->sslot[fr];
    return 16 + e->sslot[fr];
}

/* a slot for fr (the round-robin victim dropped; not one this instruction reads) */
static int fc_slot(em_t *e, u32 fr) {
    int k = e->snext, n;
    for (n = 0; n < 8 && (e->spin >> k & 1); n++) k = (k + 1) & 7;
    e->snext = (k + 1) & 7;
    if (e->sguest[k] >= 0) e->fslot[(int)e->sguest[k]] = -1;
    e->sguest[k] = (signed char)fr;
    e->fslot[fr] = (signed char)k;
    return k;
}

static int fpr_src(em_t *e, u32 fr) { /* the host d register holding FPR fr */
    int k;
    if (e->fslot[fr] >= 0) {
        e->spin |= 1 << e->fslot[fr];
        return 8 + e->fslot[fr];
    }
    k = fc_slot(e, fr);
    ldr_d(e, 8 + k, FOFF(fr));
    e->spin |= 1 << k;
    return 8 + k;
}

static void fpr_set(em_t *e, u32 fr, int d) { /* FPR fr = d(d): stored, and kept (its single copy dropped) */
    int k;
    sc_drop(e, fr);
    str_d(e, d, FOFF(fr));
    k = e->fslot[fr] >= 0 ? e->fslot[fr] : fc_slot(e, fr);
    E(e, 0x1E604000u | ((u32)d << 5) | (u32)(8 + k)); /* fmov d(8+k), d(d) */
}

/* the slow labels: the interpreter redoes this instruction, then on to done */
static void fp_tail(em_t *e, u32 pc, u32 insn, u32 **slow, int ns, u32 *done) {
    int k;
    u32 frt = (insn >> 21) & 31;
    for (k = 0; k < ns; k++) patch19(slow[k], e->p);
    flush(e, 0);
    set_pc(e, pc);
    E(e, 0xAA1303E0u);
    call(e, (void *)jit_interp_one);
    reload(e);
    /* the cached copy of what the interpreter wrote */
    if (e->fslot[frt] >= 0) ldr_d(e, 8 + e->fslot[frt], FOFF(frt));
    for (k = 0; k < 8; k++)
        if (e->sguest2[k] >= 0) { /* the single copies, lost in the call, made again */
            u32 g = (u32)e->sguest2[k];
            if (e->fslot[g] >= 0)
                fcvt_sd(e, 16 + k, 8 + e->fslot[g]);
            else {
                ldr_d(e, 0, FOFF(g));
                fcvt_sd(e, 16 + k, 0);
            }
        }
    patch26(done, e->p);
}

static int fctiw_fast_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("PPCX_NO_FCTIWFAST");
    return on;
}

/* Emits an instruction of opcode 63 or 59 (single): the usual case in place, NaNs and other rare operands in the
   interpreter at the block's end. 0: the interpreter for all of it. */
static int native_fp(em_t *e, u32 pc, u32 insn, int single) {
    u32 xo10 = (insn >> 1) & 0x3ff, xo5 = (insn >> 1) & 31, frt = (insn >> 21) & 31, fra = (insn >> 16) & 31,
        frb = (insn >> 11) & 31, frc = (insn >> 6) & 31, rc = insn & 1;
    u32 *slow[8];
    int ns = 0;
    u32 *done;
    /* mffs / mtfsfi / mtfsf (no Rc) here, not in the interpreter: compiled code converts a float to an int as
       mffs, mtfsfi 7,0, fctiw, mtfsf 255 (Pages' 3D charts: QuartzCore's software renderer spent ~10% in the
       interpreter and its host FP-flag calls on them). The FPSCR is brought up to date first (fold); a changed
       RN is checked again by the next FP op (fpok), and the host rounds to nearest, as the JIT's FP ops
       expect (the interpreter sets the host's rounding for its own). PPCX_NO_FPSCRJIT=1: interpreted. */
    if (!single && !rc && (xo10 == 70 || (xo10 == 38 && frt >= 29)) && !getenv("PPCX_NO_FPSCRJIT")) {
        /* mtfsb0 (any bit), mtfsb1 of NI or RN (no exception bit, so no FX): QuartzCore sets the rounding this way
           around its conversions (4 places, each a trip to the interpreter) */
        u32 bit = 0x80000000u >> frt;
        if (bit != 0x40000000u && bit != 0x20000000u) { /* (FEX and VX are summaries: the interpreter) */
            vrun_close(e);
            fold_now(e);
            e->fprf_at = 0;
            ldr_w(e, W9, CPUOFF(fpscr));
            movi(e, W10, bit);
            if (xo10 == 38)
                orr_w(e, W9, W9, W10);
            else
                bic_w(e, W9, W9, W10);
            /* tst w9, w10 */
            movi(e, W10, 0x01f80700u /* VXALL */);
            E(e, 0x6A0A013Fu);
            /* VX */
            cset(e, W10, NE);
            bfi_w(e, W9, W10, 29, 1);
            str_w(e, W9, CPUOFF(fpscr));
            e->fpok = 0;
            return 1;
        }
    }
    if (!single && !rc && (xo10 == 583 || xo10 == 134 || xo10 == 711)) {
        static int off = -1;
        if (off < 0) off = getenv("PPCX_NO_FPSCRJIT") != 0;
        if (!off) {
            vrun_close(e);
            fold_now(e);
            e->fprf_at = 0;
            ldr_w(e, W9, CPUOFF(fpscr));
            if (xo10 == 583) { /* frt = 0xfff80000:FPSCR */
                movx(e, 1, 0xfff8000000000000ull);
                E(e, 0xAA090020u); /* orr x0, x1, x9 */
                E(e, 0xF9000000u | ((FOFF(frt) / 8) << 10) | (X_CPU << 5) | W0);
                fc_drop(e, frt);
                return 1;
            }
            if (xo10 == 134) { /* mtfsfi bf, imm */
                u32 bf = (insn >> 23) & 7, imm = (insn >> 12) & 0xf, sh = 28 - 4 * bf;
                movi(e, W10, 0xfu << sh);
                bic_w(e, W9, W9, W10);
                if (imm) {
                    movi(e, W10, imm << sh);
                    orr_w(e, W9, W9, W10);
                }
            } else { /* mtfsf fm, frb */
                u32 fm = (insn >> 17) & 0xff, m = 0;
                int k, d;
                for (k = 0; k < 8; k++)
                    if (fm & (0x80 >> k)) m |= 0xf0000000u >> (4 * k);
                d = fpr_src(e, frb);
                E(e, 0x9E660000u | ((u32)d << 5) | W0); /* fmov x0, d */
                /* w11 = frb & m */
                movi(e, W10, ~m);
                bic_w(e, W11, W0, W10);
                movi(e, W10, m);
                bic_w(e, W9, W9, W10);
                orr_w(e, W9, W9, W11);
            }
            /* tst w9, w10 */
            movi(e, W10, 0x01f80700u /* VXALL */);
            E(e, 0x6A0A013Fu);
            /* VX */
            cset(e, W10, NE);
            bfi_w(e, W9, W10, 29, 1);
            str_w(e, W9, CPUOFF(fpscr));
            /* fpcr: round to nearest */
            E(e, 0xD53B440Au);
            movi(e, W11, 0xc00000u);
            bic_w(e, W10, W10, W11);
            E(e, 0xD51B440Au);
            e->fpok = 0;
            return 1;
        }
    }
    if (g_fp_g4) return 0;
    if (!single) switch (xo10) {
        case 40:
        case 72:
        case 136:
        case 264: /* fneg fmr fnabs fabs */
            E(e, 0xF9400000u | ((FOFF(frb) / 8) << 10) | (X_CPU << 5) | W0); /* ldr x0, fpr[b] */
            movx(e, 1, 0x8000000000000000ull);
            if (xo10 == 40)
                E(e, 0xCA010000u); /* eor x0, x0, x1 */
            else if (xo10 == 136)
                E(e, 0xAA010000u); /* orr */
            else if (xo10 == 264)
                E(e, 0x8A210000u); /* bic */
            E(e, 0xF9000000u | ((FOFF(frt) / 8) << 10) | (X_CPU << 5) | W0);
            fc_drop(e, frt);
            if (rc) cr1_from_fpscr(e);
            return 1;
        case 0:
        case 32: { /* fcmpu, fcmpo (a NaN: the slow path, as fcmpu's) */
            u32 f = (insn >> 23) & 7;
            fcmp_d(e, fpr_src(e, fra), fpr_src(e, frb));
            slow[ns++] = bcond_here(e, VS);
            cset(e, W10, MI);
            cset(e, W11, GT);
            cset(e, W12, EQ);
            lsl_wi(e, W10, W10, 3);
            lsl_wi(e, W11, W11, 2);
            lsl_wi(e, W12, W12, 1);
            orr_w(e, W10, W10, W11);
            orr_w(e, W10, W10, W12);
            ldr_w(e, W11, CPUOFF(cr));
            bfi_w(e, W11, W10, 28 - 4 * (int)f, 4);
            str_w(e, W11, CPUOFF(cr));
            ldr_w(e, W9, CPUOFF(fpscr));
            bfi_w(e, W9, W10, 12, 4);
            str_w(e, W9, CPUOFF(fpscr));
            str_w(e, WZR, CPUOFF(fprf_pend));
            done = b_here(e);
            fp_tail(e, pc, insn, slow, ns, done);
            return 1;
        }
        case 12: /* frsp */
            fp_guard_block(e, pc);
            {
                int b = fpr_src(e, frb);
                fcmp_d(e, b, b);
                slow[ns++] = bcond_here(e, VS);
                fcvt_sd(e, 4, b);
            }
            fcvt_ds(e, 3, 4);
            fpr_set(e, frt, 3);
            sc_set(e, frt, 4);
            fprf_later(e, frt);
            if (rc) cr1_from_fpscr(e);
            done = b_here(e);
            fp_tail(e, pc, insn, slow, ns, done);
            return 1;
        case 14:
        case 15: /* fctiw fctiwz */
            if (!rc && fctiw_fast_on()) {
                /* without a fold: a NaN or a result at either end of the range (out of range, or the exact end value)
                   goes to the interpreter; otherwise the conversion's inexact flag stays in the host FPSR with the
                   earlier operations', and the next fold makes it XX (FX if new) - the FPSCR every reader sees is the
                   same. FPRF is set here and a pending one dropped (it would land after). Photoshop's Radial Blur
                   converts four floats a pixel: the fold and the FPSR read around each took 10% of the Retouch
                   Artists Speed Test. PPCX_NO_FCTIWFAST=1: as before. */
                int b = fpr_src(e, frb);
                if (xo10 == 14) rn_guard(e, slow, &ns);
                fcmp_d(e, b, b);
                slow[ns++] = bcond_here(e, VS);
                E(e, (xo10 == 15 ? 0x1E780000u : 0x1E600000u) | ((u32)b << 5) | W0); /* fcvtzs / fcvtns w0, d(b) */
                E(e, 0x4A807C0Cu); /* eor w12, w0, w0, asr #31: INT_MAX and INT_MIN both 0x7fffffff */
                E(e, 0x12B0000Bu); /* mov w11, #0x7fffffff (movn w11, #0x8000, lsl #16) */
                cmp_w(e, W12, W11);
                slow[ns++] = bcond_here(e, EQ);
                /* fpr = (u64)res */
                mov_w(e, W0, W0);
                E(e, 0xF9000000u | ((FOFF(frt) / 8) << 10) | (X_CPU << 5) | W0);
                fc_drop(e, frt);
                ldr_w(e, W9, CPUOFF(fpscr));
                cmp_w(e, W0, WZR);
                cset(e, W10, NE);
                movi(e, W11, 2);
                /* res ? 4 : 2 */
                add_w(e, W10, W10, W10);
                add_w(e, W10, W10, W11);
                movi(e, W11, 0x1f000u);
                bic_w(e, W9, W9, W11);
                lsl_wi(e, W10, W10, 12);
                orr_w(e, W9, W9, W10);
                str_w(e, W9, CPUOFF(fpscr));
                str_w(e, WZR, CPUOFF(fprf_pend));
                e->fprf_at = 0;
                fp_dirty(e);
                done = b_here(e);
                fp_tail(e, pc, insn, slow, ns, done);
                return 1;
            }
            /* (its own exception logic reads a clean FPSR) */
            fold_now(e);
            fp_dirty(e);
            { /* (b loaded before the rounding check: loaded after it, a slow path that came back - fp_tail goes on in
                 the block - left b's cache slot unloaded, and the next use of that FPR read garbage: fctiwz after fctiw
                 of the same value gave 0 under RN toward zero, ~/utit/rnbug) */
                int b = fpr_src(e, frb);
                if (xo10 == 14) rn_guard(e, slow, &ns);
                E(e, (xo10 == 15 ? 0x1E780000u : 0x1E600000u) | ((u32)b << 5) | W0);
            } /* fcvtzs / fcvtns w0, d(b) */
            fpsr_read(e, W10);
            /* IOC: NaN or out of range */
            ubfx_w(e, W12, W10, 0, 1);
            slow[ns++] = cbz_here(e, W12, 1);
            /* fpr = (u64)res */
            mov_w(e, W0, W0);
            E(e, 0xF9000000u | ((FOFF(frt) / 8) << 10) | (X_CPU << 5) | W0);
            fc_drop(e, frt);
            ldr_w(e, W9, CPUOFF(fpscr));
            /* XX if inexact */
            ubfx_w(e, W12, W10, 4, 1);
            lsl_wi(e, W12, W12, 25);
            bic_w(e, W11, W12, W9);
            cmp_w(e, W11, WZR);
            cset(e, W11, NE);
            lsl_wi(e, W11, W11, 31);
            orr_w(e, W12, W12, W11);
            orr_w(e, W9, W9, W12);
            cmp_w(e, W0, WZR);
            cset(e, W10, NE);
            movi(e, W11, 2);
            /* res ? 4 : 2 */
            add_w(e, W10, W10, W10);
            add_w(e, W10, W10, W11);
            movi(e, W11, 0x1f000u);
            bic_w(e, W9, W9, W11);
            lsl_wi(e, W10, W10, 12);
            orr_w(e, W9, W9, W10);
            str_w(e, W9, CPUOFF(fpscr));
            if (rc) cr1_from_fpscr(e);
            done = b_here(e);
            fp_tail(e, pc, insn, slow, ns, done);
            return 1;
        }
    if (xo5 == 23 && !single && !getenv("PPCX_NO_FSELJIT")) { /* fsel: a >= 0 ? c : b (a NaN: b) */
        int a = fpr_src(e, fra), b = fpr_src(e, frb), cc = fpr_src(e, frc);
        /* (unordered: GE false; a signalling NaN's flag dropped: fsel sets none) */
        E(e, 0xD53B442Au);
        fcmp0_d(e, a);
        E(e, 0xD51B442Au);
        E(e, 0x1E600C00u | ((u32)b << 16) | ((u32)GE << 12) | ((u32)cc << 5) | 3); /* fcsel d3, d(c), d(b), ge */
        fpr_set(e, frt, 3);
        /* (fsel sets no FPSCR bits: CR1 from it as it is) */
        if (rc) cr1_from_fpscr(e);
        return 1;
    }
    /* fsqrt, fsqrts (of a single) */
    if (xo5 == 22 && (!single || sc_src(e, frb) >= 0) && !getenv("PPCX_NO_FSQRTJIT")) {
        /* a negative or NaN operand (VXSQRT, the NaN rules): the interpreter. Core Image's CPU kernels (Pages'
           3D charts) had fsqrt at every turn of their loops: each one ended a translated stretch */
        fp_guard_block(e, pc);
        if (single) {
            int sb = sc_src(e, frb);
            /* fcmp s(b), #0 */
            E(e, 0x1E202008u | ((u32)sb << 5));
            slow[ns++] = bcond_here(e, MI);
            slow[ns++] = bcond_here(e, VS);
            E(e, 0x1E21C000u | ((u32)sb << 5) | 4); /* fsqrt s4, s(b) */
            fcvt_ds(e, 3, 4);
            fpr_set(e, frt, 3);
            sc_set(e, frt, 4);
        } else {
            int b = fpr_src(e, frb);
            fcmp0_d(e, b);
            slow[ns++] = bcond_here(e, MI);
            slow[ns++] = bcond_here(e, VS);
            E(e, 0x1E61C000u | ((u32)b << 5) | 3); /* fsqrt d3, d(b) */
            fpr_set(e, frt, 3);
        }
        fprf_later(e, frt);
        if (rc) cr1_from_fpscr(e);
        done = b_here(e);
        fp_tail(e, pc, insn, slow, ns, done);
        return 1;
    }
    /* fres (1/b, rounded to single) and frsqrte (1/sqrt(b)), as the interpreter computes them (the exact value, not a
       G4's estimate): zero, negative or NaN operands go to the interpreter. QuartzCore's software renderer
       (_fe_jit_compute_attribs: Pages' 3D charts) has three fres in its per-vertex loop; each ended a translated
       stretch, ~10% of the drag's samples outside the JIT. PPCX_NO_FRESJIT=1: interpreted. */
    if (((xo5 == 24 && single) || (xo5 == 26 && !single)) && !getenv("PPCX_NO_FRESJIT")) {
        int b;
        fp_guard_block(e, pc);
        b = fpr_src(e, frb);
        fcmp0_d(e, b);
        slow[ns++] = bcond_here(e, VS);
        if (xo5 == 26)
            slow[ns++] = bcond_here(e, LE);
        else
            slow[ns++] = bcond_here(e, EQ);
        E(e, 0x1E6E1000u | 4); /* fmov d4, #1.0 */
        /* fsqrt d3, d(b); fdiv d3, d4, d3 */
        if (xo5 == 26) {
            E(e, 0x1E61C000u | ((u32)b << 5) | 3);
            F3(0x1E601800u, 3, 4, 3);
        } else
            F3(0x1E601800u, 3, 4, b); /* fdiv d3, d4, d(b) */
        if (single) {
            fcvt_sd(e, 4, 3);
            fcvt_ds(e, 3, 4);
        }
        fpr_set(e, frt, 3);
        if (single) sc_set(e, frt, 4);
        fprf_later(e, frt);
        if (rc) cr1_from_fpscr(e);
        done = b_here(e);
        fp_tail(e, pc, insn, slow, ns, done);
        return 1;
    }
#ifdef PPCX64
    if (!single && xo10 == 846) { /* fcfid */
        int b;
        fp_guard_block(e, pc);
        b = fpr_src(e, frb);
        E(e, 0x5E61D800u | ((u32)b << 5) | 3); /* scvtf d3, d(b) */
        fpr_set(e, frt, 3);
        fprf_later(e, frt);
        if (rc) cr1_from_fpscr(e);
        return 1;
    }
    if (!single && xo10 == 815) { /* fctidz: a NaN or out of range: the interpreter */
        int b;
        fp_guard_block(e, pc);
        b = fpr_src(e, frb);
        fcmp_d(e, b, b);
        slow[ns++] = bcond_here(e, VS);
        E(e, 0x9E780000u | ((u32)b << 5) | W0); /* fcvtzs x0, d(b) */
        /* eor x12, x0, x0, asr #63: INT64_MAX and INT64_MIN both 0x7fff... */
        E(e, 0xCA80FC0Cu);
        /* mov x11, #0x7fffffffffffffff */
        E(e, 0x92F0000Bu);
        subs_r(e, WZR, W12, W11);
        slow[ns++] = bcond_here(e, EQ);
        str_x(e, W0, FOFF(frt));
        fc_drop(e, frt);
        if (rc) cr1_from_fpscr(e);
        done = b_here(e);
        fp_tail(e, pc, insn, slow, ns, done);
        return 1;
    }
#endif
    if (!single && xo10 != 0 && (xo5 < 18 || xo5 == 22 || xo5 == 23 || xo5 == 24 || xo5 == 26)) return 0;
    if (single && (xo5 == 22 || xo5 == 24 || xo5 == 26 || xo5 < 18 || xo5 == 23)) return 0;
    switch (xo5) {
    case 18:
    case 20:
    case 21:
    case 25:
    case 28:
    case 29:
    case 30:
    case 31: {
        fp_guard_block(e, pc);
        if (single) { /* all its operands exact singles: in single precision */
            int sa = sc_src(e, fra), sb = xo5 == 25 ? 0 : sc_src(e, frb),
                scc = (xo5 == 18 || xo5 == 20 || xo5 == 21) ? 0 : sc_src(e, frc);
            if (sa >= 0 && sb >= 0 && scc >= 0) {
                /* fcmp s(b), #0 */
                if (xo5 == 18) {
                    E(e, 0x1E202008u | ((u32)sb << 5));
                    slow[ns++] = bcond_here(e, EQ);
                    slow[ns++] = bcond_here(e, VS);
                }
                switch (xo5) {
                case 18: F3(0x1E201800u, 4, sa, sb); break;
                case 20: F3(0x1E203800u, 4, sa, sb); break;
                case 21: F3(0x1E202800u, 4, sa, sb); break;
                case 25: F3(0x1E200800u, 4, sa, scc); break;
                case 29: E(e, 0x1F000000u | ((u32)scc << 16) | ((u32)sb << 10) | ((u32)sa << 5) | 4); break;
                case 28: E(e, 0x1F208000u | ((u32)scc << 16) | ((u32)sb << 10) | ((u32)sa << 5) | 4); break;
                case 30: E(e, 0x1F008000u | ((u32)scc << 16) | ((u32)sb << 10) | ((u32)sa << 5) | 4); break;
                case 31:
                    E(e, 0x1F000000u | ((u32)scc << 16) | ((u32)sb << 10) | ((u32)sa << 5) | 4);
                    E(e, 0x1E214000u | (4u << 5) | 4);
                    break;
                }
                /* fcmp s4, s4: a NaN */
                E(e, 0x1E202000u | (4u << 16) | (4u << 5));
                slow[ns++] = bcond_here(e, VS);
                fcvt_ds(e, 3, 4);
                fpr_set(e, frt, 3);
                sc_set(e, frt, 4);
                fprf_later(e, frt);
                if (rc) cr1_from_fpscr(e);
                done = b_here(e);
                fp_tail(e, pc, insn, slow, ns, done);
                return 1;
            }
        }
        {
            int a = 0, b = 0, cc = 0;
            /* (only the operands the instruction reads) */
            if (xo5 != 18 && xo5 != 20 && xo5 != 21) cc = fpr_src(e, frc);
            a = fpr_src(e, fra);
            if (xo5 != 25) b = fpr_src(e, frb);
            /* fdiv by 0 or NaN: Rosetta's ZX/VX rules */
            if (xo5 == 18) {
                fcmp0_d(e, b);
                slow[ns++] = bcond_here(e, EQ);
                slow[ns++] = bcond_here(e, VS);
            }
            switch (xo5) {
            /* fdiv */
            case 18: F3(0x1E601800u, 3, a, b); break;
            /* fsub */
            case 20: F3(0x1E603800u, 3, a, b); break;
            /* fadd */
            case 21: F3(0x1E602800u, 3, a, b); break;
            /* fmul a*c */
            case 25: F3(0x1E600800u, 3, a, cc); break;
            /* fmadd: a*c + b */
            case 29: E(e, 0x1F400000u | ((u32)cc << 16) | ((u32)b << 10) | ((u32)a << 5) | 3); break;
            /* fmsub: a*c - b (fnmsub) */
            case 28: E(e, 0x1F608000u | ((u32)cc << 16) | ((u32)b << 10) | ((u32)a << 5) | 3); break;
            /* fnmsub: b - a*c (fmsub) */
            case 30: E(e, 0x1F408000u | ((u32)cc << 16) | ((u32)b << 10) | ((u32)a << 5) | 3); break;
            /* fnmadd: -(a*c + b), the sign flipped after (a zero is -0, as Rosetta's) */
            case 31:
                E(e, 0x1F400000u | ((u32)cc << 16) | ((u32)b << 10) | ((u32)a << 5) | 3);
                E(e, 0x1E614000u | (3u << 5) | 3);
                break;
            }
        }
        if (single) {
            fcvt_sd(e, 4, 3);
            fcvt_ds(e, 3, 4);
        }
        /* a NaN result: the PowerPC's NaN rules */
        fcmp_d(e, 3, 3);
        slow[ns++] = bcond_here(e, VS);
        fpr_set(e, frt, 3);
        if (single) sc_set(e, frt, 4);
        fprf_later(e, frt);
        if (rc) cr1_from_fpscr(e);
        done = b_here(e);
        fp_tail(e, pc, insn, slow, ns, done);
        return 1;
    }
    }
    return 0;
}

/* FP loads and stores; ea already in w8 (page zero checked by load()/store()-like code here) */
static void fp_load(em_t *e, u32 frt, int single, u32 pc, u32 **slow, int *ns) {
    pz_check(e, pc);
    note_fault(e, pc);
    if (single) {
        E(e, 0xB8604800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        rev_w(e, W0, W0);
        E(e, 0x1E270000u | (W0 << 5) | 0); /* fmov s0, w0 */
        E(e, 0x1E202000u | (0u << 16) | (0u << 5)); /* fcmp s0, s0 */
        slow[(*ns)++] = bcond_here(e, VS); /* a single NaN: its payload kept bit for bit by the interpreter */
        fcvt_ds(e, 1, 0);
        fpr_set(e, frt, 1);
        sc_set(e, frt, 0);
    } else {
        /* ldr x0; rev x0 */
        E(e, 0xF8604800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        E(e, 0xDAC00C00u | (W0 << 5) | W0);
        E(e, 0xF9000000u | ((FOFF(frt) / 8) << 10) | (X_CPU << 5) | W0);
        fc_drop(e, frt);
    }
}

/* kind 0 double, 1 single, 2 stfiwx */
static void fp_store(em_t *e, u32 frs, int kind, u32 pc, u32 **slow, int *ns) {
    if (kind == 1 && e->sslot[frs] >= 0) { /* its single copy: stored as it is (no conversion, no flags) */
        u32 sr = (u32)(16 + e->sslot[frs]);
        /* (a NaN: the interpreter, its payload exact) */
        E(e, 0x1E202000u | (sr << 16) | (sr << 5));
        slow[(*ns)++] = bcond_here(e, VS);
        pz_check(e, pc);
        E(e, 0x1E260000u | (sr << 5) | W0);
        rev_w(e, W0, W0);
        note_fault(e, pc);
        E(e, 0xB8204800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
        return;
    }
    /* fmov d0, the cached copy */
    /* (NaN payloads: the interpreter) */
    if (kind == 1) {
        E(e, 0x1E604000u | ((u32)fpr_src(e, frs) << 5) | 0);
        fcmp_d(e, 0, 0);
        slow[(*ns)++] = bcond_here(e, VS);
    }
    pz_check(e, pc);
    if (kind == 0) {
        E(e, 0xF9400000u | ((FOFF(frs) / 8) << 10) | (X_CPU << 5) | W0);
        E(e, 0xDAC00C00u | (W0 << 5) | W0);
        note_fault(e, pc);
        E(e, 0xF8204800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
    } else if (kind == 1) {
        fpsr_read(e, 11);
        fcvt_sd(e, 0, 0);
        fpsr_keep(e);
        E(e, 0x1E260000u | (0u << 5) | W0);
        rev_w(e, W0, W0);
        note_fault(e, pc);
        E(e, 0xB8204800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
    } else {
        ldr_w(e, W0, FOFF(frs));
        rev_w(e, W0, W0);
        note_fault(e, pc);
        E(e, 0xB8204800u | MOP | (W8 << 16) | (X_MEM << 5) | W0);
    }
}

/* Emits a floating-point load or store (lfs ... stfdux, stfiwx). 0: left to the interpreter. */
static int native_fpmem(em_t *e, u32 pc, u32 insn) {
    u32 op = insn >> 26, rd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31,
        xo = (insn >> 1) & 0x3ff;
    int load = 0, single = 0, upd = 0, idx = 0, kind = 0;
    u32 *slow[4];
    int ns = 0;
    u32 *done;
    if (op >= 48 && op <= 55) {
        load = op <= 51;
        single = op == 48 || op == 49 || op == 52 || op == 53;
        upd = op & 1;
    } else if (op == 31) {
        idx = 1;
        switch (xo) {
        case 535:
            load = 1;
            single = 1;
            break;
        case 567:
            load = 1;
            single = 1;
            upd = 1;
            break;
        case 599: load = 1; break;
        case 631:
            load = 1;
            upd = 1;
            break;
        case 663: single = 1; break;
        case 695:
            single = 1;
            upd = 1;
            break;
        case 727: break;
        case 759: upd = 1; break;
        case 983: kind = 2; break;
        default: return 0;
        }
    } else
        return 0;
    if (upd && ra == 0) return 0;
    if (upd)
        load_guest_reg(e, W8, (int)ra);
    else
        ra_or_zero(e, W8, (int)ra);
    e->nopz = WSZ == 8 && !idx && ra == 1 && !(insn & 0x8000u);
    if (idx) {
        load_guest_reg(e, W1, (int)rb);
        add_r(e, W8, W8, W1);
    } else {
        movs_r(e, W1, (s32)(int16_t)(insn & 0xffff));
        add_r(e, W8, W8, W1);
    }
    if (load)
        fp_load(e, rd, single, pc, slow, &ns);
    else
        fp_store(e, rd, kind ? kind : single, pc, slow, &ns);
    if (upd) upd_ra(e, insn);
    if (!ns) return 1;
    done = b_here(e);
    fp_tail(e, pc, insn, slow, ns, done);
    return 1;
}

/* direct links: each patched exit branch, to undo when its target's code is dropped. In lists by the target's address
   (256 bytes each): one icbi looked through all of them, and Mac OS 9's 68k emulator, which does many, spent nine
   tenths of its time there */
/* next: index of the next one in the list, 0 at its end (entry 0 is unused) */
typedef struct {
    u32 *site, orig, pc, next;
} link_t;

static link_t *g_links;
static u32 g_nlinks = 1, g_caplinks, g_freelink, g_linkhead[1 << 14];
#define LINKB(a) ((a) >> 8 & ((1 << 14) - 1))
static block_fn translate(u32 pc0);

/* Called by a block's exit whose target wasn't translated yet: translates it and makes the exit (site) branch there
   directly from now on. The target's code, or 0. */
static void *jit_link(cpu_t *c, u32 *site) {
    u32 pc = c->pc;
    block_fn f;
    s64 d;
    pthread_mutex_lock(&g_jit_lock);
    f = all_find(pc);
    pthread_mutex_unlock(&g_jit_lock);
    if (!f && !(f = translate(pc))) return 0;
    d = ((u8 *)(void *)f - (u8 *)site) / 4;
    if (d > -(1 << 25) && d < (1 << 25) && ((*site >> 26) == 5 || (*site >> 26) == 37)) {
        pthread_mutex_lock(&g_jit_lock);
        if (all_find(pc) == f) { /* (not dropped meanwhile) */
            u32 cur = __atomic_load_n(site, __ATOMIC_ACQUIRE), pat = (cur & 0xfc000000u) | (u32)(d & 0x3ffffff);
            if (cur != pat) {
                u32 n = g_freelink;
                if (n)
                    g_freelink = g_links[n].next;
                else {
                    if (g_nlinks >= g_caplinks) {
                        g_caplinks = g_caplinks * 2 + 4096;
                        g_links = realloc(g_links, g_caplinks * sizeof *g_links);
                    }
                    n = g_nlinks++;
                }
                g_links[n].site = site;
                g_links[n].orig = cur;
                g_links[n].pc = pc;
                g_links[n].next = g_linkhead[LINKB(pc)];
                g_linkhead[LINKB(pc)] = n;
                pthread_jit_write_protect_np(0);
                __atomic_store_n(site, pat, __ATOMIC_RELEASE); /* (b or bl) */
                pthread_jit_write_protect_np(1);
                sys_icache_invalidate(site, 4);
            }
        }
        pthread_mutex_unlock(&g_jit_lock);
    }
    return (void *)f;
}

/* g_jit_lock held: the links into [lo, hi) go back to the linking stub */
static void unlink_range(u32 lo, u32 hi) {
    u32 b, nb = ((hi - 1) >> 8) - (lo >> 8) + 1, i, *pp;
    int w = 0;
    if (nb > 1 << 14) nb = 1 << 14;
    for (b = 0; b < nb; b++)
        for (pp = &g_linkhead[LINKB(lo + (b << 8))]; (i = *pp);) {
            link_t *l = &g_links[i];
            if (l->pc < lo || l->pc >= hi) {
                pp = &l->next;
                continue;
            }
            if (!w) {
                pthread_jit_write_protect_np(0);
                w = 1;
            }
            __atomic_store_n(l->site, l->orig, __ATOMIC_RELEASE);
            sys_icache_invalidate(l->site, 4);
            *pp = l->next;
            l->next = g_freelink;
            g_freelink = i;
        }
    if (w) pthread_jit_write_protect_np(1);
}

/* which parts may a thread still be in, or come back to? All threads stop and their registers and stacks are looked
   through for addresses in the arena (a stale one only means that the part is left alone this time). With part >= 0
   also: nobody in that one, no return is expected to go there any more. g_jit_lock held; no allocation or lock while
   they are stopped. */
static u8 g_inuse[NPART];

/* (a part's very start is only ever seen in the variables here: it is the fold stub, called from inside) */
static void in_use(u64 v) {
    v -= (u64)(uintptr_t)g_arena;
    if (v < g_partsz * NPART && v % g_partsz) g_inuse[v / g_partsz] = 1;
}

static void stack_uses(u64 a, u64 end) {
    for (a = (a + 7) & ~7ull; a + 8 <= end; a += 8) in_use(*(u64 *)(uintptr_t)a);
}

/* Finds the parts of the code arena that a thread is running in or will return to (g_inuse above). Not 0: the part
   asked for is in use, or the threads could not be looked at. */
static __attribute__((noinline)) int parts_in_use(int part) {
    int mach_cpu_list_held(cpu_t **, u32 *, int);
    void mach_cpus_hold(int);
    thread_act_array_t th;
    mach_msg_type_number_t n, i, k;
    thread_t me = pthread_mach_thread_np(pthread_self());
    int nc, ci, ri, bad = 0;
    static u64 top[1024], bot[1024];
    static u8 held[1024];
    static cpu_t *cs[1024];
    static u32 ps[1024];
    jmp_buf regs;
    memset(g_inuse, 0, sizeof g_inuse);
    setjmp(regs); /* (this thread's own registers, onto its stack) */
    stack_uses((u64)(uintptr_t)&regs, (u64)(uintptr_t)pthread_get_stackaddr_np(pthread_self()));
    if (task_threads(mach_task_self(), &th, &n)) return 1;
    if (n > 1024) bad = 1;
    for (i = 0; i < n && !bad; i++) {
        pthread_t p = pthread_from_mach_thread_np(th[i]);
        top[i] = p ? (u64)(uintptr_t)pthread_get_stackaddr_np(p) : 0;
        bot[i] = p ? top[i] - pthread_get_stacksize_np(p) : 0;
    }
    mach_cpus_hold(1); /* (none of them is freed, and nobody is stopped with that lock) */
    nc = mach_cpu_list_held(cs, ps, 1024);
    for (i = 0; i < n && !bad; i++) held[i] = th[i] != me && thread_suspend(th[i]) == KERN_SUCCESS;
    for (k = 0; k < i && !bad; k++)
        if (held[k]) {
            arm_thread_state64_t st;
            mach_msg_type_number_t c = ARM_THREAD_STATE64_COUNT;
            int j;
            u64 sp;
            if (thread_get_state(th[k], ARM_THREAD_STATE64, (thread_state_t)&st, &c)) {
                bad = 1;
                break;
            }
            for (j = 0; j < 29; j++) in_use(st.__x[j]);
            sp = arm_thread_state64_get_sp(st);
            in_use(arm_thread_state64_get_pc(st));
            in_use(arm_thread_state64_get_lr(st));
            if (!top[k]) continue; /* (not one that runs guest code) */
            if (sp < bot[k] || sp >= top[k])
                bad = 1;
            else
                stack_uses(sp, top[k]);
        }
    if (part >= 0 && !bad && !g_inuse[part])
        for (ci = 0; ci < nc; ci++)
            for (ri = 0; ri < 64; ri++)
                if ((cs[ci]->rs[ri].host - (u64)(uintptr_t)g_arena) / g_partsz == (u64)part) cs[ci]->rs[ri].pc = 0;
    for (k = 0; k < i; k++)
        if (held[k]) {
            thread_resume(th[k]);
            held[k] = 0;
        }
    mach_cpus_hold(0);
    for (k = 0; k < n; k++) mach_port_deallocate(mach_task_self(), th[k]);
    vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof *th);
    return bad || (part >= 0 && g_inuse[part]);
}

/* (the loops over addresses are functions of their own, so that none stays in a register or on the stack for
 * part_in_use to find) */
static __attribute__((noinline)) void forget_part(int part) {
    u8 *lo = g_arena + g_partsz * (size_t)part, *hi = lo + g_partsz;
    size_t i;
    for (i = 0; i < 1u << HBITS; i++) {
        u8 *f = (u8 *)(void *)g_block_cache[i].fn;
        if (f >= lo && f < hi) g_block_cache[i].pc = 0;
    }
    for (i = 0; i < g_all_blocks_cap; i++) {
        u8 *f = (u8 *)(void *)g_all_blocks[i].fn;
        if (g_all_blocks[i].pc > 1 && f >= lo && f < hi) g_all_blocks[i].pc = 1;
    }
}

/* out 0: undo the links into it; 1: forget those out of it */
static __attribute__((noinline)) void unlink_part(int part, int out) {
    u8 *lo = g_arena + g_partsz * (size_t)part, *hi = lo + g_partsz;
    u32 b, x, *pp;
    if (!out) pthread_jit_write_protect_np(0);
    for (b = 0; b < 1u << 14; b++)
        for (pp = &g_linkhead[b]; (x = *pp);) {
            link_t *l = &g_links[x];
            u8 *at = (u8 *)l->site;
            if (!out) at += (s64)((s32)(*l->site << 6) >> 6) * 4;
            if (at < lo || at >= hi) {
                pp = &l->next;
                continue;
            }
            if (!out) {
                __atomic_store_n(l->site, l->orig, __ATOMIC_RELEASE);
                sys_icache_invalidate(l->site, 4);
            }
            *pp = l->next;
            l->next = g_freelink;
            g_freelink = x;
        }
    if (!out) pthread_jit_write_protect_np(1);
}

static int next_part(void) { /* go on in another part, emptied: 0 if none can be had now */
    static u64 failed;
    u64 t = mach_absolute_time();
    int k, p, looked = 0;
    if (failed && t - failed < 24000000) return 0; /* (a second) */
    for (k = 1; k < g_nparts; k++) {
        p = (g_part + k) % g_nparts;
        if (g_parts[p].used) {
            if (!looked++ && parts_in_use(-1)) break;
            if (g_inuse[p]) {
                g_pinned++;
                continue;
            }
            /* no way in any more */
            forget_part(p);
            unlink_part(p, 0);
            if (parts_in_use(p)) {
                g_pinned++;
                continue;
            }
            unlink_part(p, 1);
            g_parts[p].used = g_parts[p].nfmap = g_parts[p].nbmap = 0;
            g_evicted++;
        }
        g_part = p;
        failed = 0;
        return 1;
    }
    failed = t;
    return 0;
}

/* the stubs, once at each part's start:
     enter(cpu, mem, body): save the callee-saved registers, x19 = cpu, x20 = mem, load the mapped
       guest registers, jump to the body;
     exit: write the mapped guest registers, restore, return to C;
     dyn: the target pc in w5 (bclr/bcctr): straight into its block if the table has it, else c->pc = w5, exit. */
static void make_stubs(em_t *e) {
    u32 *nt[5], *site = 0;
    int n = 0, k;
    { /* fold: FPSCR |= the host FPSR's exceptions (FX if new), FPRF from the noted FPR; FPSR cleared.
         Uses w9-w12, d0 and the flags only (callers keep w5, x6 and the guest registers). */
        u32 *quick, *noexc, *nofprf;
        u32 *tab = g_fptab; /* (the table of this copy is emitted below: patched after) */
        (void)tab;
        g_fold = e->p;
        E(e, 0xD53B442Au); /* mrs x10, fpsr */
        ldr_w(e, W11, CPUOFF(fprf_pend));
        E(e, 0x1200114Cu); /* and w12, w10, #0x1f */
        orr_w(e, W9, W12, W11);
        quick = cbz_here(e, W9, 0); /* nothing: ret */
        ldr_w(e, W9, CPUOFF(fpscr));
        noexc = cbz_here(e, W12, 0);
        /* adr x11, fptab (patched) */
        g_fold_adr = e->p;
        E(e, 0x90000000u | 11);
        E(e, 0x91000000u | (11u << 5) | 11);
        E(e, 0xB8605800u | (W12 << 16) | (11u << 5) | W11); /* ldr w11, [x11, w12, uxtw #2] */
        bic_w(e, W12, W11, W9);
        cmp_w(e, W12, WZR);
        cset(e, W12, NE);
        E(e, 0x2A0C7D29u); /* orr w9, w9, w12, lsl #31 */
        orr_w(e, W9, W9, W11);
        patch19(noexc, e->p);
        ldr_w(e, W11, CPUOFF(fprf_pend));
        nofprf = cbz_here(e, W11, 0);
        subi_w(e, W11, W11, 1);
        E(e, 0x8B204C00u | (11u << 16) | (X_CPU << 5) | 12); /* add x12, x19, w11, uxtw #3 */
        E(e, 0xFD400000u | ((CPUOFF(fpr) / 8) << 10) | (12u << 5) | 0); /* ldr d0, [x12, fpr] */
        fcmp0_d(e, 0);
        /* csel w10, w12, w10, mi */
        movi(e, W10, 4);
        movi(e, W12, 8);
        E(e, 0x1A8A418Au);
        /* csel w10, w12, w10, eq */
        movi(e, W12, 2);
        E(e, 0x1A8A018Au);
        bfi_w(e, W9, W10, 12, 5);
        str_w(e, WZR, CPUOFF(fprf_pend));
        patch19(nofprf, e->p);
        str_w(e, W9, CPUOFF(fpscr));
        E(e, 0xD51B443Fu); /* msr fpsr, xzr */
        patch19(quick, e->p);
        /* (nothing left in the FPSR) */
        movi(e, W9, 1);
        str_w(e, W9, CPUOFF(fpclean));
        E(e, 0xD65F03C0u); /* ret */
        while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
    }
    { /* foldc: before C code (and a vector run): the host's rounding back to nearest when RN had set it, then fold */
        u32 *sk;
        g_foldc = e->p;
        ldr_w(e, W9, CPUOFF(rnset));
        sk = cbz_here(e, W9, 0);
        /* mrs x10, fpcr; RMode 0; msr */
        E(e, 0xD53B440Au);
        movi(e, W11, 0xC00000u);
        bic_w(e, W10, W10, W11);
        E(e, 0xD51B440Au);
        patch19(sk, e->p);
        E(e, 0x14000000u | (u32)((g_fold - e->p) & 0x3ffffff)); /* b fold (its ret returns to our caller) */
        while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
        /* rnapply: after C code (and a vector run): the host's rounding from FPSCR[RN] again, when RN had set it */
        g_rnapply = e->p;
        ldr_w(e, W9, CPUOFF(rnset));
        sk = cbz_here(e, W9, 0);
        ldr_w(e, W9, CPUOFF(fpscr));
        movi(e, W10, 3);
        and_w(e, W9, W9, W10);
        lsl_wi(e, W9, W9, 1);
        /* lsrv w10, w10, w9 */
        movi(e, W10, 0x9C);
        E(e, 0x1AC02400u | (W9 << 16) | (W10 << 5) | W10);
        movi(e, W11, 3);
        and_w(e, W10, W10, W11);
        /* mrs x11, fpcr; rmode; msr fpcr, x11 */
        E(e, 0xD53B440Bu);
        bfi_w(e, W11, W10, 22, 2);
        E(e, 0xD51B440Bu);
        patch19(sk, e->p);
        E(e, 0xD65F03C0u); /* ret */
        while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
    }
    g_enter = e->p;
    E(e, 0xA9BA7BFDu);
    E(e, 0x910003FDu);
    E(e, 0xA90153F3u);
    E(e, 0xA9025BF5u);
    E(e, 0xA90363F7u);
    E(e, 0xA9046BF9u);
    E(e, 0xA90573FBu);
    /* stp d8, d9, [sp, #-64]!; d10-d15 (the FPR cache) */
    E(e, 0x6DBC27E8u);
    E(e, 0x6D012FEAu);
    E(e, 0x6D0237ECu);
    E(e, 0x6D033FEEu);
    /* mov x19, x0; mov x20, x1 */
    E(e, 0xAA0003F3u);
    E(e, 0xAA0103F4u);
    /* cpu->pendp */
    movx(e, 9, (u64)(uintptr_t)sig_pending_word());
    E(e, 0xF9000000u | ((CPUOFF(pendp) / 8) << 10) | (X_CPU << 5) | 9);
    reload(e);
    E(e, 0xD61F0040u); /* br x2 */
    g_exit = e->p;
    flush(e, 0);
    /* ldp d10..d15; ldp d8, d9, [sp], #64 */
    E(e, 0x6D412FEAu);
    E(e, 0x6D4237ECu);
    E(e, 0x6D433FEEu);
    E(e, 0x6CC427E8u);
    restore_frame(e);
    E(e, 0xD65F03C0u);
    g_dyn = e->p;
    /* x5 = the target, w6 = the branch's pc: an address the program can have? */
    if (WSZ == 8) {
        u32 *ok;
        ea_check(e, W5, 32);
        ok = e->p;
        E(e, 0xB4000010u);
        /* bl pzs (patched below) */
        mov_r(e, W8, W5);
        mov_w(e, 16, W6);
        site = e->p;
        E(e, 0x94000000u);
        patch19(ok, e->p);
    }
    /* x9 = &g_block_cache[(w5 >> 2) & mask] */
    lsr_wi(e, W9, W5, 2);
    movi(e, W10, (1u << HBITS) - 1);
    and_w(e, W9, W9, W10);
    /* add x9, x10, x9, lsl #4 */
    movx(e, 10, (u64)(uintptr_t)g_block_cache);
    E(e, 0x8B091149u);
    /* pc and code in one ldp (single-copy atomic for an aligned 16 bytes with FEAT_LSE2, which every Apple
       arm64 core has): no barrier and second read of the pc */
    E(e, 0xA940412Au); /* ldp x10, x16, [x9] */
    cmp_w(e, W10, W5);
    nt[n++] = bcond_here(e, NE);
    E(e, 0xB4000010u);
    nt[n++] = e->p - 1;
    movx(e, 12, (u64)(uintptr_t)sig_pending_word());
    E(e, 0xB940018Cu);
    nt[n++] = cbz_here(e, W12, 1);
    ldr_w(e, W12, CPUOFF(stop));
    nt[n++] = cbz_here(e, W12, 1);
    E(e, 0xD61F0200u);
    for (k = 0; k < n; k++) patch19(nt[k], e->p);
    str_w(e, W5, CPUOFF(pc));
    b_to(e, g_exit);
    while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu); /* nop */
    /* w5 = a pc: x16 = its block's code if it may be entered now, else 0; ret */
    g_look = e->p;
    n = 0;
    lsr_wi(e, W9, W5, 2);
    movi(e, W10, (1u << HBITS) - 1);
    and_w(e, W9, W9, W10);
    /* add x9, x10, x9, lsl #4 */
    movx(e, 10, (u64)(uintptr_t)g_block_cache);
    E(e, 0x8B091149u);
    E(e, 0xA940412Au); /* ldp x10, x16, [x9] (as in dyn) */
    cmp_w(e, W10, W5);
    nt[n++] = bcond_here(e, NE);
    movx(e, 12, (u64)(uintptr_t)sig_pending_word());
    E(e, 0xB940018Cu);
    nt[n++] = cbz_here(e, W12, 1);
    ldr_w(e, W12, CPUOFF(stop));
    nt[n++] = cbz_here(e, W12, 1);
    E(e, 0xD65F03C0u); /* ret */
    for (k = 0; k < n; k++) patch19(nt[k], e->p);
    /* mov x16, #0; ret */
    E(e, 0xD2800010u);
    E(e, 0xD65F03C0u);
    while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
    /* w5 = a pc, x6 = an exit's branch: link it (jit_link), into the block or out */
    g_link = e->p;
    /* mov x0, x19; mov x1, x6 */
    flush(e, 0);
    str_w(e, W5, CPUOFF(pc));
    E(e, 0xAA1303E0u);
    E(e, 0xAA0603E1u);
    call(e, (void *)jit_link);
    /* mov x16, x0 */
    E(e, 0xAA0003F0u);
    reload(e);
    /* cbz x16, +2; br x16 */
    E(e, 0xB4000010u | (2u << 5));
    E(e, 0xD61F0200u);
    b_to(e, g_exit);
    while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
    /* a page-zero access: w9 = its pc, w8 = the address (does not return) */
    g_pagezero_stub = e->p;
    /* w16 = the pc, x8 = an address beyond the usual ones: back if dyld's, the commpage's or the program's own (x16
     * only) */
    if (WSZ == 8) {
        u32 *y[3];
        int ny = 0;
        patch26(site, e->p);
        str_w(e, 16, CPUOFF(pc));
        str_x(e, W8, CPUOFF(pz_ea));
        /* sub x16, x8, x16; cbz x16 */
        movx(e, 16, 0x7fff00000000ull | DYLD64_LO);
        E(e, 0xCB100110u);
        lsr_xi(e, 16, 16, 22);
        y[ny++] = e->p;
        E(e, 0xB4000010u);
        /* cmn x16, #1: from TOP64_LO on */
        asr_xi(e, 16, W8, 17);
        E(e, 0xB100061Fu);
        y[ny++] = bcond_here(e, EQ);
        /* cmp x16, x9 */
        movx(e, 16, g_exe_bits);
        E(e, 0xCB100110u);
        str_x(e, W9, CPUOFF(pz_sv));
        movi(e, W9, g_exe_hi);
        E(e, 0xEB09021Fu);
        ldr_x(e, W9, CPUOFF(pz_sv));
        y[ny++] = bcond_here(e, CC);
        /* ret */
        k = 0;
        {
            u32 *over = b_here(e);
            for (; k < ny; k++) patch19(y[k], e->p);
            E(e, 0x2A0803E8u);
            E(e, 0xD65F03C0u);
            patch26(over, e->p);
        }
        flush(e, 0);
        ldr_x(e, 1, CPUOFF(pz_ea));
    } else {
        str_w(e, W9, CPUOFF(pc));
        str_w(e, W8, CPUOFF(pz_ea));
        flush(e, 0);
        ldr_w(e, 1, CPUOFF(pz_ea));
    }
    /* (pc and address stored first: the FPSCR fold in flush uses w8, w9) */
    E(e, 0xAA1303E0u);
    call(e, (void *)jit_pz);
    while (((uintptr_t)e->p & 15)) E(e, 0xD503201Fu);
    g_fptab = e->p;
    for (k = 0; k < 32; k++)
        E(e, ((k & 4) ? 0x10000000u : 0) | ((k & 8) ? 0x08000000u : 0) | ((k & 2) ? 0x04000000u : 0) |
                 ((k & 16) ? 0x02000000u : 0));
    {
        u32 *save = e->p;
        e->p = g_fold_adr;
        adr_x(e, 11, g_fptab);
        e->p = save;
    }
    {
        u32 **v = g_stub_starts[g_part];
        v[0] = g_fold;
        v[1] = g_enter;
        v[2] = g_exit;
        v[3] = g_dyn;
        v[4] = g_look;
        v[5] = g_link;
        v[6] = g_pagezero_stub;
        v[7] = e->p;
    }
}

/* the profiler's name for a host pc in a copy of the stubs, or 0 */
const char *jit_stub_name(u64 hp) {
    static const char *nm[7] = {"JIT stub: FPSCR fold", "JIT stub: enter", "JIT stub: exit",
        "JIT stub: indirect branch (dyn)", "JIT stub: look-up", "JIT stub: link", "JIT stub: page zero"};
    u32 *p = (u32 *)(uintptr_t)hp;
    int i, k;
    for (i = 0; i < NPART; i++)
        if (p >= g_stub_starts[i][0] && p < g_stub_starts[i][7]) {
            for (k = 6; k > 0 && p < g_stub_starts[i][k]; k--) continue;
            return nm[k];
        }
    return 0;
}

/* x(rd) = an address in the arena (adrp + add) */
static void adr_x(em_t *e, int rd, const void *to) {
    u64 pcp = (u64)(uintptr_t)e->p & ~0xfffull, tp = (u64)(uintptr_t)to & ~0xfffull;
    s64 pages = (s64)(tp - pcp) >> 12;
    E(e, 0x90000000u | ((u32)(pages & 3) << 29) | ((u32)((pages >> 2) & 0x7ffff) << 5) | (u32)rd);
    E(e, 0x91000000u | ((u32)((uintptr_t)to & 0xfff) << 10) | ((u32)rd << 5) | (u32)rd);
}

/* ---------------- blocks ---------------- */

/* The compiler runtime's 64-bit division loop (__udivdi3 and kin, linked into 181 PowerPC binaries on GG: Photoshop
   CS2's filters, AltiVecCore, Office 2004, SimCity 4): {r7,r8,r3,r4} shifted left a bit a turn through XER[CA]
   (adde x4), the divisor r5:r6 subtracted when it fits (subfc, subfe., blt), the quotient bit set by addic r0,r10,1,
   bdnz - ctr turns, up to 64 a division. Translated, each turn went through CA in memory eleven times; Photoshop's
   Ocean Ripple (Filter Gallery) spent half its time here. Found at translation by its eleven words and run here in
   C, turn for turn: the same registers, ctr, CA and CR0 afterwards (tests/ppc/divloopq). PPCX_NO_DIVLOOP=1: off. */
static const u32 g_divloop[11] = {0x7c842114u, 0x7c631914u, 0x7d084114u, 0x7ce73914u, 0x7c064010u, 0x7d253911u,
    0x41800010u, 0x7c080378u, 0x7d274b78u, 0x300a0001u, 0x4200ffd8u};

static int divloop_on(void) {
    static int on = -1;
    if (on < 0) on = WSZ == 4 && !getenv("PPCX_NO_DIVLOOP");
    return on;
}

static int divloop_at(u32 pc) {
    int k;
    if (!mem_mapped(pc + 40, 4)) return 0;
    for (k = 0; k < 11; k++)
        if (ld32(pc + 4 * (u32)k) != g_divloop[k]) return 0;
    return 1;
}

/* Runs the division loop of g_divloop to its end. */
void jit_divloop(cpu_t *c) {
    u32 r0 = c->gpr[0], r3 = c->gpr[3], r4 = c->gpr[4], r5 = c->gpr[5], r6 = c->gpr[6], r7 = c->gpr[7], r8 = c->gpr[8];
    u32 r9 = c->gpr[9], r10 = c->gpr[10], ctr = c->ctr, ca = (c->xer >> 29) & 1, cr0 = 0;
    u64 t;
    do {
        /* adde r4,r4,r4 */
        t = (u64)r4 + r4 + ca;
        r4 = (u32)t;
        ca = (u32)(t >> 32);
        /* adde r3,r3,r3 */
        t = (u64)r3 + r3 + ca;
        r3 = (u32)t;
        ca = (u32)(t >> 32);
        /* adde r8,r8,r8 */
        t = (u64)r8 + r8 + ca;
        r8 = (u32)t;
        ca = (u32)(t >> 32);
        /* adde r7,r7,r7 */
        t = (u64)r7 + r7 + ca;
        r7 = (u32)t;
        ca = (u32)(t >> 32);
        /* subfc r0,r6,r8 */
        t = (u64)(u32)~r6 + r8 + 1;
        r0 = (u32)t;
        ca = (u32)(t >> 32);
        /* subfe. r9,r5,r7 */
        t = (u64)(u32)~r5 + r7 + ca;
        r9 = (u32)t;
        ca = (u32)(t >> 32);
        cr0 = (s32)r9 < 0 ? 8 : (s32)r9 > 0 ? 4 : 2;
        if (!((s32)r9 < 0)) { /* blt: not taken */
            /* mr r8,r0; mr r7,r9 */
            r8 = r0;
            r7 = r9;
            /* addic r0,r10,1 */
            t = (u64)r10 + 1;
            r0 = (u32)t;
            ca = (u32)(t >> 32);
        }
    } while (--ctr); /* bdnz */
    c->gpr[0] = r0;
    c->gpr[3] = r3;
    c->gpr[4] = r4;
    c->gpr[7] = r7;
    c->gpr[8] = r8;
    c->gpr[9] = r9;
    c->ctr = 0;
    c->xer = (c->xer & ~0x20000000u) | (ca << 29);
    c->cr = (c->cr & 0x0fffffffu) | ((cr0 | (c->xer >> 31)) << 28);
}

/* Translates the guest code from pc0 to the end of its block and enters it in the cache. 0: nothing there can be
   translated. */
static block_fn translate(u32 pc0) {
    em_t e;
    u32 pc = pc0, n = 0;
    int end = 0;
    size_t room, base0;
    memset(&e, 0, sizeof e);
    e.lcf = e.plcf = -1;
    fc_reset(&e);
    vc_reset(&e);
    if (g_fuse < 0) g_fuse = !getenv("PPCX_NOFUSE");
    pthread_mutex_lock(&g_jit_lock);
    /* (another thread was faster) */
    {
        block_fn f = all_find(pc0);
        if (f) {
            pthread_mutex_unlock(&g_jit_lock);
            return f;
        }
    }
    room = g_partsz - g_parts[g_part].used;
    /* full: the interpreter for now */
    if (room < 80 * 1024 && !next_part()) {
        pthread_mutex_unlock(&g_jit_lock);
        return 0;
    }
    base0 = (size_t)g_part * g_partsz;
    pthread_jit_write_protect_np(0);
    u32 *stubs = 0;
    e.start = e.p = (u32 *)(g_arena + base0 + g_parts[g_part].used);
    e.end = e.start + 16384;
    e.gpc = pc0;
    /* (this part's copy of the stubs) */
    if (!g_parts[g_part].used) {
        stubs = e.p;
        make_stubs(&e);
    }
    while (((uintptr_t)e.p & 15)) E(&e, 0xD503201Fu);
    e.start = e.p;
    while (!end && n < JIT_MAXB) {
        u32 insn;
        if ((pc < (WSZ == 8 ? 4 : 0x1000) && !g_blue) || !mem_mapped(pc, 4)) break;
        insn = ld32(pc);
        e.plcf = e.lcf;
        e.plsg = e.lsg;
        e.lcf = -1;
        e.ipc = pc;
        e.spin = 0;
        e.spin2 = 0;
        /* the division loop: in C */
        if (insn == 0x7c842114u && n + 11 <= JIT_MAXB && divloop_on() && divloop_at(pc)) {
            vrun_close(&e);
            flush(&e, 1);
            e.fpok = 0;
            e.fprf_at = 0;
            fc_reset(&e);
            /* mov x0, x19 */
            set_pc(&e, pc);
            E(&e, 0xAA1303E0u);
            call(&e, (void *)jit_divloop);
            reload(&e);
            pc += 44;
            n += 11;
            g_ninsn_native += 11;
            continue;
        }
        {
            int r = native(&e, pc, insn);
            if (r) {
                g_ninsn_native++;
                if (r == 2) end = 1;
            } else if ((end = interp(&e, pc, insn)))
                epilogue(&e); /* (the interpreter set the pc) */
        }
        pc += 4;
        n++;
    }
    if (!end) {
        vrun_close(&e);
        exit_to(&e, pc);
    }
    if (e.p >= e.end) { /* too big: the interpreter here (stubs made now are kept) */
        if (stubs) g_parts[g_part].used = (size_t)((u8 *)e.start - g_arena) - base0;
        pthread_jit_write_protect_np(1);
        if (stubs) {
            sys_icache_invalidate(stubs, (size_t)((u8 *)e.start - (u8 *)stubs));
            __atomic_store_n(&g_enter_ready, g_enter, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&g_jit_lock);
        return 0;
    }
    {
        size_t bytes = (size_t)(e.p - e.start) * 4;
        int k;
        u32 base = (u32)((u8 *)e.start - g_arena);
        fmap_t *fm = g_parts[g_part].fmap, *bm = g_parts[g_part].bmap;
        size_t nf = g_parts[g_part].nfmap, nb = g_parts[g_part].nbmap;
        if (!fm) {
            fm = mmap(0, CAPFMAP * 2 * sizeof *fm, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (fm == MAP_FAILED)
                fm = 0;
            else {
                g_parts[g_part].fmap = fm;
                g_parts[g_part].bmap = bm = fm + CAPFMAP;
            }
        }
        if (fm && nf + (size_t)e.nfm <= CAPFMAP) {
            for (k = 0; k < e.nfm; k++) {
                fm[nf + (size_t)k].hoff = base + e.fm[k].hoff * 4;
                fm[nf + (size_t)k].gpc = e.fm[k].gpc;
            }
            __atomic_store_n(&g_parts[g_part].nfmap, nf + (size_t)e.nfm, __ATOMIC_RELEASE);
        }
        if (bm && nb < CAPFMAP) {
            bm[nb].hoff = base;
            bm[nb].gpc = pc0;
            __atomic_store_n(&g_parts[g_part].nbmap, nb + 1, __ATOMIC_RELEASE);
        }
        /* PPCX_JITDUMPPC=lo-hi (hex): those blocks' code in /tmp/jitblk-<pc>.bin */
        {
            static int lo = -1;
            static u32 dlo, dhi;
            if (lo < 0) {
                const char *d = getenv("PPCX_JITDUMPPC");
                lo = 0;
                if (d) {
                    dlo = (u32)strtoul(d, 0, 16);
                    dhi = strchr(d, '-') ? (u32)strtoul(strchr(d, '-') + 1, 0, 16) : dlo + 4;
                    lo = 1;
                }
            }
            if (lo && pc0 >= dlo && pc0 < dhi) {
                char fn[64];
                FILE *f;
                snprintf(fn, sizeof fn, "/tmp/jitblk-%08x.bin", pc0);
                if ((f = fopen(fn, "wb"))) {
                    fwrite(e.start, 1, bytes, f);
                    fclose(f);
                }
            }
        }
        /* PPCX_JITDUMP=file: the code of each block (raw arm64) */
        {
            static FILE *df;
            static int tried;
            if (!tried) {
                const char *d = getenv("PPCX_JITDUMP");
                tried = 1;
                if (d) df = fopen(d, "wb");
            }
            if (df) {
                fwrite(e.start, 1, bytes, df);
                fflush(df);
            }
        }
        /* (past the stubs too, when made here) */
        g_parts[g_part].used = (size_t)((u8 *)e.start - g_arena) - base0 + ((bytes + 15) & ~(size_t)15);
        pthread_jit_write_protect_np(1);
        if (stubs) {
            sys_icache_invalidate(stubs, (size_t)((u8 *)e.start - (u8 *)stubs));
            __atomic_store_n(&g_enter_ready, g_enter, __ATOMIC_RELEASE);
        }
        sys_icache_invalidate(e.start, bytes);
    }
    g_nblocks++;
    if (pc0 < g_code_lo) g_code_lo = pc0;
    if (pc > g_code_hi) g_code_hi = pc;
    {
        jent_t *t = &g_block_cache[(pc0 >> 2) & ((1 << HBITS) - 1)];
        u32 pg;
        t->pc = 0;
        __sync_synchronize();
        t->fn = (block_fn)(void *)e.start;
        __sync_synchronize();
        t->pc = pc0;
        all_put(pc0, (block_fn)(void *)e.start);
        for (pg = pc0 >> 12; pg <= (pc - 1) >> 12; pg++) g_codepg[pg >> 3] |= (u8)(1 << (pg & 7));
        for (pg = pc0 >> 5; pg <= (pc - 1) >> 5; pg++) g_codeln[pg >> 3] |= (u8)(1 << (pg & 7));
    }
    pthread_mutex_unlock(&g_jit_lock);
    return (block_fn)(void *)e.start;
}

/* run one block at c->pc: 1 if one ran, 0 if this pc stays with the interpreter */
int jit_step(cpu_t *c) {
    jent_t *t = &g_block_cache[(c->pc >> 2) & ((1 << HBITS) - 1)];
    block_fn f;
    if (t->pc == c->pc && (f = t->fn)) {
        __sync_synchronize();
        if (t->pc == c->pc) {
            ((void (*)(cpu_t *, u8 *, block_fn))(void *)g_enter_ready)(c, g_mem, f);
            return 1;
        }
    }
    g_lookups_miss++;
    pthread_mutex_lock(&g_jit_lock);
    if ((f = all_find(c->pc))) { /* translated before: back into the cache */
        t->pc = 0;
        __sync_synchronize();
        t->fn = f;
        __sync_synchronize();
        t->pc = c->pc;
        g_refound++;
    }
    pthread_mutex_unlock(&g_jit_lock);
    if (!f && !(f = translate(c->pc))) return 0;
    ((void (*)(cpu_t *, u8 *, block_fn))(void *)g_enter_ready)(c, g_mem, f);
    return 1;
}

/* code changed (icbi, ppcx's patches): forget the blocks that start in [a, a+len) or may contain it */
/* (only where code was translated: a page bitmap first, so the guest's many vm_deallocates of data cost nothing) */
void jit_invalidate(u32 a, u32 len) {
    u32 k, lo = a >= 4 * JIT_MAXB ? a - 4 * JIT_MAXB : 0, hi = (u64)a + len > 0xffffffffull ? 0xffffffffu : a + len, pg,
           any = 0;
    if (g_jit_enabled <= 0 || !len || hi <= g_code_lo || lo >= g_code_hi) return;
    for (pg = lo >> 12; pg <= (hi - 1) >> 12 && !any; pg++) any = (g_codepg[pg >> 3] >> (pg & 7)) & 1;
    if (!any) return;
    /* one cache line (icbi): nothing was translated from it since it was last dropped? Mac OS 9's 68k emulator writes
       code all the time, beside code in use (half of its time went here) */
    if (len == 32 && !((g_codeln[a >> 8] >> (a >> 5 & 7)) & 1)) return;
    pthread_mutex_lock(&g_jit_lock);
    g_invscans++;
    if ((hi - lo) / 4 <= (1u << HBITS)) {
        u32 pc;
        for (pc = lo & ~3u; pc < hi; pc += 4) {
            jent_t *t = &g_block_cache[(pc >> 2) & ((1 << HBITS) - 1)];
            if (t->pc == pc) t->pc = 0;
            all_del(pc);
        }
    } else {
        size_t i;
        for (k = 0; k < (1u << HBITS); k++)
            if (g_block_cache[k].pc >= lo && g_block_cache[k].pc < hi) g_block_cache[k].pc = 0;
        for (i = 0; i < g_all_blocks_cap; i++)
            if (g_all_blocks[i].pc > 1 && g_all_blocks[i].pc >= lo && g_all_blocks[i].pc < hi) g_all_blocks[i].pc = 1;
    }
    unlink_range(lo, hi);
    /* (g_jit_lock held) */
    {
        int mach_cpu_list_held(cpu_t **, u32 *, int);
        void mach_cpus_hold(int);
        static cpu_t *cs[1024];
        static u32 ps[1024];
        int nc, ci, ri;
        mach_cpus_hold(1);
        nc = mach_cpu_list_held(cs, ps, 1024);
        for (ci = 0; ci < nc; ci++)
            for (ri = 0; ri < 64; ri++)
                if (cs[ci]->rs[ri].pc >= lo && cs[ci]->rs[ri].pc < hi)
                    __atomic_store_n(&cs[ci]->rs[ri].pc, 0, __ATOMIC_RELEASE);
        mach_cpus_hold(0);
    }
    if (len == 32) g_codeln[a >> 8] &= (u8) ~(1 << (a >> 5 & 7)); /* (every block with a word of it is gone) */
    /* pages wholly freed */
    for (pg = (a + 4095) >> 12; pg < hi >> 12; pg++) g_codepg[pg >> 3] &= (u8) ~(1 << (pg & 7));
    pthread_mutex_unlock(&g_jit_lock);
}

/* a host fault at host pc hp inside a block: the guest pc of that load or store (1 if found) */
/* ...and the guest registers held only in host registers there (x[21..28] of the faulting context) back into the cpu */
int jit_fault_pc(u64 hp, u32 *gpc, const u64 *x, cpu_t *c) {
    u8 *p = (u8 *)(uintptr_t)hp;
    u32 off;
    size_t lo = 0, hi;
    fmap_t *g_fmap;
    size_t g_nfmap;
    int part;
    if (!g_arena || p < g_arena || p >= g_arena + g_partsz * NPART) return 0;
    off = (u32)(p - g_arena);
    part = (int)(off / g_partsz);
    g_fmap = g_parts[part].fmap;
    hi = g_nfmap = __atomic_load_n(&g_parts[part].nfmap, __ATOMIC_ACQUIRE);
    if (!g_fmap) return 0;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (g_fmap[m].hoff < off)
            lo = m + 1;
        else
            hi = m;
    }
    if (lo < g_nfmap && g_fmap[lo].hoff == off) {
        int i;
        *gpc = g_fmap[lo].gpc;
        if (x && c)
            for (i = 0; i < NMAP; i++) c->gpr[g_mapg[i]] = (reg_t)x[g_maph[i]];
        return 1;
    }
    return 0;
}

void jit_stats(void) {
    int k;
    size_t g_used = 0;
    for (k = 0; k < NPART; k++) g_used += g_parts[k].used;
    /* PPCX_JITMAP=file: "host-address guest-pc" of every block, for sample(1) */
    if (getenv("PPCX_JITMAP")) {
        FILE *f = fopen(getenv("PPCX_JITMAP"), "w");
        size_t i;
        if (f) {
            fprintf(f, "%p stubs\n", (void *)g_arena);
            for (k = 0; k < NPART; k++)
                for (i = 0; i < g_parts[k].nbmap; i++)
                    fprintf(f, "%p %08x\n", (void *)(g_arena + g_parts[k].bmap[i].hoff), g_parts[k].bmap[i].gpc);
            fclose(f);
        }
    }
    if (getenv("PPCX_JITSTATS"))
        fprintf(stderr,
            "[jit] %lu blocks, %lu instructions native, %lu by the interpreter, %lu lookups missed (%lu found again), %lu invalidation scans, %zu KB of code, %lu parts emptied (%lu times one was in use)\n",
            g_nblocks, g_ninsn_native, g_ninsn_interp, g_lookups_miss, g_refound, g_invscans, g_used / 1024, g_evicted,
            g_pinned);
}

static void stats_sig(int s) {
    (void)s;
    jit_stats();
    _exit(143);
}

/* the guest pc of the block holding host pc hp (0 if hp is not block code) */
u32 jit_block_at(u64 hp) {
    u8 *p = (u8 *)(uintptr_t)hp;
    u32 off;
    size_t lo = 0, hi;
    u32 r;
    fmap_t *g_bmap;
    size_t g_nbmap;
    int part;
    if (!g_arena || p < g_arena || p >= g_arena + g_partsz * NPART) return 0;
    part = (int)((size_t)(p - g_arena) / g_partsz);
    g_bmap = g_parts[part].bmap;
    g_nbmap = g_parts[part].nbmap;
    if (!g_nbmap) return 0;
    if (pthread_mutex_trylock(&g_jit_lock)) return 1; /* (a thread stopped while translating: 1, "in the JIT") */
    off = (u32)(p - g_arena);
    hi = g_nbmap;
    while (hi - lo > 1) {
        size_t m = (lo + hi) / 2;
        if (g_bmap[m].hoff <= off)
            lo = m;
        else
            hi = m;
    }
    r = g_bmap[lo].hoff <= off ? g_bmap[lo].gpc : 0;
    pthread_mutex_unlock(&g_jit_lock);
    return r;
}

_Static_assert(offsetof(cpu_t, fpclean) < 16384, "fpclean: out of ldr reach");
