/* commpage.c - the PowerPC commpage at 0xffff8000 (layout: xnu-1228 osfmk/ppc/cpu_capabilities.h).

   libSystem calls fixed addresses here for atomics, spinlocks, time, bcopy/bzero/memcpy and
   pthread_self/getspecific. Each routine slot holds a host call (primary opcode 1, never valid
   PowerPC code) followed by blr: the routine runs here, natively, with the guest's arguments in
   r3..r7. The data fields (version, capabilities, constants) are filled as on a single-CPU G4
   (a 7400 with AltiVec). */
#include "ppcx.h"
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <sched.h>
#include <sys/time.h>
static pthread_mutex_t g_osq_mu = PTHREAD_MUTEX_INITIALIZER; /* (OSAtomicEnqueue/Dequeue, below) */
void jit_invalidate(u32 a, u32 len);
int cvl_hostcall(cpu_t *c, u32 n);
int snd_hostcall(cpu_t *c, u32 n);
int midi_hostcall(cpu_t *c, u32 n);
int speech_hostcall(cpu_t *c, u32 n);
int fse_hostcall(cpu_t *c, u32 n);
int clip_hostcall(cpu_t *c, u32 n);

#define CP(off) (COMMPAGE_BASE + (off))

enum {
    H_CAS32 = 1,
    H_CAS64,
    H_ENQUEUE,
    H_DEQUEUE,
    H_BARRIER,
    H_ADD32,
    H_ADD64,
    H_ABSTIME,
    H_SPINTRY,
    H_SPINLOCK,
    H_SPINUNLOCK,
    H_GETSPECIFIC,
    H_GETTIMEOFDAY,
    H_FLUSHD,
    H_FLUSHI,
    H_SELF,
    H_RELINQUISH,
    H_BZERO,
    H_BCOPY,
    H_MEMCPY,
    H_MEMSET_PATTERN,
    H_BIGCOPY,
};

static const struct {
    u32 off, call;
} g_slots[] = {
    {0x080, H_CAS32},
    {0x0c0, H_CAS64},
    {0x100, H_ENQUEUE},
    {0x140, H_DEQUEUE},
    {0x180, H_BARRIER},
    {0x1a0, H_ADD32},
    {0x1c0, H_ADD64},
    {0x200, H_ABSTIME},
    {0x220, H_SPINTRY},
    {0x260, H_SPINLOCK},
    {0x2a0, H_SPINUNLOCK},
    {0x2c0, H_GETSPECIFIC},
    {0x2e0, H_GETTIMEOFDAY},
    {0x4e0, H_FLUSHD},
    {0x520, H_FLUSHI},
    {0x580, H_SELF},
    {0x5c0, H_RELINQUISH},
    {0x600, H_BZERO},
    {0x780, H_BCOPY},
    {0x7a0, H_MEMCPY},
    {0xf80, H_CAS32},
    {0xfc0, H_CAS64},
    {0x1000, H_MEMSET_PATTERN},
    {0x1140, H_BIGCOPY},
};

static void commpage_at(u32 base);
#ifndef PPCX64
/* The Objective-C runtime page. The 10.6 PowerPC libobjc and frameworks call fixed addresses for
   objc_msgSend and the GC write barriers (objc4's "runtime pages": 0xfffefXXX on a PowerPC Mac, moved
   down 2 MB, as the commpage is, for Rosetta), and libobjc's rtp_init does not fill them on 10.6 ("no rtp
   implementation for this platform"): Rosetta did. Without GC the barriers are plain stores; objc_msgSend
   jumps to libobjc's own once libobjc is mapped (rtp_set_msgsend). */
static u32 g_rtp = 0xffdef000u;
#define RTP_PAGE g_rtp

static void rtp_init(void) {
    /* stw r3,0(r4); blr */
    static const u32 strongcast[] = {0x90640000, 0x4e800020};
    /* stwx r3,r4,r5; blr */
    static const u32 ivar[] = {0x7c64292e, 0x4e800020};
    u32 k;
    if (!mem_alloc(RTP_PAGE, 0x1000, 1)) return;
    for (k = 0; k < 2; k++) {
        st32(RTP_PAGE + 0xea0 + 4 * k, strongcast[k]);
        st32(RTP_PAGE + 0xeb0 + 4 * k, strongcast[k]);
        st32(RTP_PAGE + 0xec0 + 4 * k, ivar[k]);
    }
    st32(RTP_PAGE + 0xf00, 0x7fe00008); /* trap until libobjc is mapped */
}

void rtp_set_msgsend(u32 a) {
    st32(RTP_PAGE + 0xf00, 0x3d600000 | (a >> 16)); /* lis r11,hi */
    st32(RTP_PAGE + 0xf04, 0x616b0000 | (a & 0xffff)); /* ori r11,r11,lo */
    st32(RTP_PAGE + 0xf08, 0x7d6903a6); /* mtctr r11 */
    st32(RTP_PAGE + 0xf0c, 0x4e800420); /* bctr */
    TR(1, "[rtp] objc_msgSend at %08x\n", a);
}

/* libobjc has turned garbage collection on (it makes the collector's zone): the three write barriers go to its own
   functions, which tell the collector about the store. With plain stores it freed what only a global, an instance
   variable or a collection held: Icon Composer 2 stopped at launch (NSRecursiveLock finalized while in use). */
void rtp_gc_on(cpu_t *c, ga_t a0) {
    static const struct {
        u32 at;
        const char *fn;
    } b[] = {{0xea0, "_objc_assign_strongCast_generic"}, {0xeb0, "_objc_assign_global_generic"},
        {0xec0, "_objc_assign_ivar_generic"}};

    u32 k, a, guest_sym(const char *lib, const char *sym);
    (void)c;
    (void)a0;
    if (guest_leopard() || guest_tiger()) return; /* (their libobjc fills the page itself) */
    for (k = 0; k < 3; k++) {
        if (!(a = guest_sym("libobjc.A.dylib", b[k].fn))) continue;
        st32(RTP_PAGE + b[k].at + 4, 0x616b0000 | (a & 0xffff));
        st32(RTP_PAGE + b[k].at + 8, 0x7d6903a6);
        st32(RTP_PAGE + b[k].at + 12, 0x4e800420);
        st32(RTP_PAGE + b[k].at, 0x3d600000 | (a >> 16));
    }
    jit_invalidate(RTP_PAGE, 0x1000);
    TR(1, "[rtp] garbage collection is on\n");
}

/* Programs built for 10.4 and 10.5 use the architectural address, 0xffff8000; the 10.6 PowerPC
   userland (built for Rosetta) branches to the same routines 2 MB lower, at 0xffdf8000 (Rosetta
   kept its PowerPC commpage below the Intel one). Both get a copy. */
void commpage_init(void) {
    commpage_at(COMMPAGE_BASE);
    commpage_at(0xffdf8000u);
    rtp_init();
}

/* (bluebox.c) */
void rtp_move(u32 a) {
    g_rtp = a;
    rtp_init();
}
#else
/* (64-bit: one commpage, at 0xffffffffffff8000; 10.5's libobjc fills its runtime pages itself) */
void rtp_set_msgsend(u32 a) {
    (void)a;
}

void rtp_move(u32 a) {
    (void)a;
}

void rtp_gc_on(cpu_t *c, ga_t a0) {
    (void)c;
    (void)a0;
}

void commpage_init(void) {
    commpage_at(COMMPAGE_BASE);
}
#endif
#undef CP
#define CP(off) (base + (off))

/* Fills in the commpage at base: signature, version, this Mac's processors, cache line, and the time values that
   gettimeofday reads. */
static void commpage_at(u32 base) {
    u32 k;
    const char *sig = WSZ == 8 ? "commpage 64-bit" : "commpage 32-bit";
    if (!mem_alloc(base, 0x2000, 1)) {
        fprintf(stderr, "ppcx: cannot map the commpage at %08x\n", base);
        return;
    }
    mem_copyout(CP(0), sig, 16);
    st16(CP(0x1e), 2); /* _COMM_PAGE_THIS_VERSION */
    /* kHasAltivec | kCache32 | kHasGraphicsOps | kHasStfiwx | kHasFsqrt (a G4), this Mac's processors (guest_ncpu;
       kUP with one: MPProcessors said 1 where Rosetta said 4) */
    {
        u32 n = (u32)guest_ncpu();
        st32(CP(0x20), (getenv("PPCX_NO_ALTIVEC") ? 0 : 0x00000001u) |
                           (WSZ == 8 ? 0x00000012u /* k64Bit | kCache128 */ : 0x00000004u) |
                           (n == 1 ? 0x00008000u : 0) | (n << 16) | 0x08000000u | 0x10000000u | 0x20000000u);
    }
    /* _COMM_PAGE_ALTIVEC (PPCX_NO_ALTIVEC=1: a G3, for tests) */
    st8(CP(0x24), getenv("PPCX_NO_ALTIVEC") ? 0 : 1);
    st8(CP(0x25), WSZ == 8); /* _COMM_PAGE_64_BIT */
    st16(CP(0x26), WSZ == 8 ? 128 : 32); /* cache line size */
    st64(CP(0x40), 0x4330000000000000ull); /* 2**52 */
    st64(CP(0x48), 0x412e848000000000ull); /* 10**6 */
    st64(CP(0x50), 0xfefefefefefefeffull);
    st64(CP(0x58), 0x8080808080808080ull);
    for (k = 0; k < sizeof g_slots / sizeof *g_slots; k++) {
        st32(CP(g_slots[k].off), 0x04000000u | g_slots[k].call);
        st32(CP(g_slots[k].off) + 4, 0x4e800020u); /* blr */
    }
}

static u64 abstime(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

/* Host call n made by a commpage routine or one of the other fixed stubs: the atomic operations, spin locks, time,
   memory copies, and then the parts of ppcx with host calls of their own. */
int commpage_call(cpu_t *c, u32 n) {
    reg_t *r = c->gpr;
    switch (n) {
    case H_CAS32: { /* (old, new, addr) -> 1 if swapped */
        u32 expect = __builtin_bswap32(r[3]);
        r[3] = __atomic_compare_exchange_n(
                   (u32 *)GPTR(r[5]), &expect, __builtin_bswap32(r[4]), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
                   ? 1
                   : 0;
        break;
    }
    case H_CAS64: { /* (old r3:r4, new r5:r6, addr r7) */
        /* (64-bit: old r3, new r4, addr r5) */
        u64 expect = __builtin_bswap64(WSZ == 8 ? (u64)r[3] : (u64)r[3] << 32 | r[4]),
            nv = __builtin_bswap64(WSZ == 8 ? (u64)r[4] : (u64)r[5] << 32 | (u32)r[6]);
        r[3] = __atomic_compare_exchange_n(
                   (u64 *)GPTR(r[WSZ == 8 ? 5 : 7]), &expect, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
                   ? 1
                   : 0;
        break;
    }
    case H_ADD32: { /* (amount, addr) -> new value */
        u32 *p = (u32 *)GPTR(r[4]);
        u32 o, nv;
        do {
            o = __atomic_load_n(p, __ATOMIC_SEQ_CST);
            nv = __builtin_bswap32(__builtin_bswap32(o) + (u32)r[3]);
        } while (!__atomic_compare_exchange_n(p, &o, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        r[3] = (reg_t)(s32)__builtin_bswap32(nv);
        break;
    }
    case H_ADD64: { /* (amount, addr) -> new value; 64-bit programs only */
        u64 *p = (u64 *)GPTR(r[4]), o, nv;
        do {
            o = __atomic_load_n(p, __ATOMIC_SEQ_CST);
            nv = __builtin_bswap64(__builtin_bswap64(o) + r[3]);
        } while (!__atomic_compare_exchange_n(p, &o, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        r[3] = (reg_t)__builtin_bswap64(nv);
        break;
    }
    /* OSAtomicEnqueue / OSAtomicDequeue: under one lock. A compare-and-swap on the head alone has the ABA
       race the PowerPC's lwarx/stwcx. had not (a dequeue that read head A and next B, while others took A
       and B and pushed A back, set the head to B - gone): QuickTime's read scheduler lost a request and
       Mactracker's launch waited for ever on its completion. (Both go through here: one lock suffices.) */
    case H_ENQUEUE: { /* (list, new, offset): push */
        u32 *head = (u32 *)GPTR(r[3]);
        u32 o;
        if (WSZ == 8) {
            pthread_mutex_lock(&g_osq_mu);
            st64(ga_of(r[4] + r[5]), ld64(ga_of(r[3])));
            __atomic_store_n((u64 *)GPTR(r[3]), __builtin_bswap64((u64)r[4]), __ATOMIC_SEQ_CST);
            pthread_mutex_unlock(&g_osq_mu);
            break;
        }
        pthread_mutex_lock(&g_osq_mu);
        o = __atomic_load_n(head, __ATOMIC_SEQ_CST);
        st32(r[4] + r[5], __builtin_bswap32(o));
        __atomic_store_n(head, __builtin_bswap32(r[4]), __ATOMIC_SEQ_CST);
        pthread_mutex_unlock(&g_osq_mu);
        break;
    }
    case H_DEQUEUE: { /* (list, offset) -> popped or 0 */
        u32 *head = (u32 *)GPTR(r[3]);
        u32 item;
        if (WSZ == 8) {
            pthread_mutex_lock(&g_osq_mu);
            reg_t it = ldl(ga_of(r[3]));
            if (it) __atomic_store_n((u64 *)GPTR(r[3]), __builtin_bswap64(ld64(ga_of(it + r[4]))), __ATOMIC_SEQ_CST);
            pthread_mutex_unlock(&g_osq_mu);
            r[3] = it;
            break;
        }
        pthread_mutex_lock(&g_osq_mu);
        item = __builtin_bswap32(__atomic_load_n(head, __ATOMIC_SEQ_CST));
        if (item) __atomic_store_n(head, __builtin_bswap32(ld32(item + r[4])), __ATOMIC_SEQ_CST);
        pthread_mutex_unlock(&g_osq_mu);
        r[3] = item;
        break;
    }
    case H_BARRIER:
    case H_FLUSHD: __atomic_thread_fence(__ATOMIC_SEQ_CST); break;
    /* (addr, len): the program has written code there: forget its translation, by whole cache lines, as icbi */
    case H_FLUSHI: {
        ga_t a = ga_of(r[3]) & ~(ga_t)31;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (r[4]) mem_code_changed(a, (ga_of(r[3]) + (ga_t)r[4] - a + 31) & ~(ga_t)31);
        break;
    }
    case H_ABSTIME: {
        u64 t = abstime();
        if (WSZ == 8) {
            r[3] = (reg_t)t;
            break;
        }
        r[3] = (u32)(t >> 32);
        r[4] = (u32)t;
        break;
    }
    case H_SPINTRY: {
        u32 z = 0;
        r[3] = __atomic_compare_exchange_n((u32 *)GPTR(r[3]), &z, 0xffffffffu /* locked == -1, as xnu spinlocks.s */, 0,
                   __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)
                   ? 1
                   : 0;
        break;
    }
    /* (locked == -1, as xnu spinlocks.s) */
    case H_SPINLOCK: {
        void jit_spinlock_slow(cpu_t *, reg_t);
        jit_spinlock_slow(c, r[3]);
        break;
    }
    case H_SPINUNLOCK: __atomic_store_n((u32 *)GPTR(r[3]), 0, __ATOMIC_RELEASE); break;
    /* (key, tsd offset) */
    case H_GETSPECIFIC: r[3] = ldl(c->cthread + r[4] + WSZ * r[3]); break;
    case H_SELF: r[3] = c->cthread; break;
    case H_GETTIMEOFDAY: {
        struct timeval tv;
        gettimeofday(&tv, 0);
        stl(r[3], (reg_t)tv.tv_sec);
        st32(r[3] + WSZ, (u32)tv.tv_usec);
        r[3] = 0;
        break;
    }
    case H_RELINQUISH: sched_yield(); break;
    case H_BZERO: { /* (ptr, len) */
        /* =N: from N bytes */
        static int lg = -1;
        if (lg < 0)
            lg = getenv("PPCX_BZLOG") ? (atoi(getenv("PPCX_BZLOG")) > 1 ? atoi(getenv("PPCX_BZLOG")) : 65536) : 0;
        if (lg && r[4] >= (u32)lg) {
            static int n;
            if (n++ < 5000) {
                const char *guest_where(u32 a, char *buf, int n);
                char w1[96], w2[96];
                u32 sp = ld32(c->gpr[1]), l2 = sp ? ld32(sp + 8) : 0, l3 = 0;
                if (sp && ld32(sp)) l3 = ld32(ld32(sp) + 8);
                fprintf(stderr, "[bzero] %08llx %llu bytes (lr %s < %s < %08x)\n", (u64)r[3], (u64)r[4],
                    guest_where(c->lr, w1, sizeof w1), guest_where(l2, w2, sizeof w2), l3);
            }
        }
        memset(GPTR(r[3]), 0, r[4]);
        break;
    }
    /* (src, dst, len) */
    case H_BCOPY: memmove(GPTR(r[4]), GPTR(r[3]), r[5]); break;
    /* (dst, src, len) -> dst */
    case H_MEMCPY: memmove(GPTR(r[3]), GPTR(r[4]), r[5]); break;
    /* xnu memset_g4.s: r8 = 16-aligned dst, r9 = 16-byte pattern, r4 = count;
       out: r8 past the stores, r4 the rest (< 16 here; < 32 promised) */
    case H_MEMSET_PATTERN: {
        u8 pat[16];
        reg_t k, n = r[4] & ~(reg_t)15;
        memcpy(pat, GPTR(r[9]), 16);
        for (k = 0; k < n; k += 16) memcpy(GPTR(r[8] + k), pat, 16);
        r[8] += n;
        r[4] -= n;
        break;
    }
    default:
        if (hle_call(c, n) < 0 && bridge_call(c, n) < 0 && guest_hostcall(c, n) < 0 && cgs_call(c, n) < 0 &&
            gl_call(c, n) < 0 && au_hostcall(c, n) < 0 && cvl_hostcall(c, n) < 0 && snd_hostcall(c, n) < 0 &&
            midi_hostcall(c, n) < 0 && fse_hostcall(c, n) < 0 && clip_hostcall(c, n) < 0 && speech_hostcall(c, n) < 0)
            fatal(c, "host call %u is not implemented", n);
    }
    return 0;
}
